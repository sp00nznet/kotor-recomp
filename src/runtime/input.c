/*
 * Input the host gives the game: scripted clicks and keys, and a gamepad.
 *
 * Mouse: the game takes buttons and positions from window messages (its window
 * procedure, around 0x00403000, flips y with the window height), so a click is
 * a move, press and release posted to the window it renders into. That works
 * with the window hidden.
 *
 * Keyboard: the game reads DirectInput, not messages: a buffered device,
 * GetDeviceData(cb = 0x14, 256 entries) every frame (0x005E3B60). Its window is
 * NONEXCLUSIVE | FOREGROUND, so a hidden or unfocused window gets no real keys
 * at all. The keyboard device's GetDeviceData is hooked: the real events, then
 * the injected ones, and DI_OK even when DirectInput refused (not acquired),
 * so a script drives the game headless.
 *
 * Gamepad: KotOR on PC has no controller support. An XInput pad is read at
 * 120 Hz and turned into the game's own keys (keymap.2da defaults, tools/
 * keymap.py) plus a cursor and clicks; the table is in docs/gamepad.md. It is
 * off in --headless runs unless asked for, so a test never reads a pad that
 * happens to be plugged in.
 *
 * Script times are seconds after the main menu appears (its music opens),
 * because how long the intro takes varies several-fold with machine load. A
 * time written `a<seconds>` counts from the first frame drawn after an area
 * (modules\*.rim) loads instead, for keys meant for the game itself.
 */
#define WIN32_LEAN_AND_MEAN
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"
#include "remaster.h"
#include "present/present.h"

/* ---- injected keys -----------------------------------------------------------
 * A real key press lands in the buffer of every keyboard device an application
 * has open, so an injected one does too: each device gets its own queue and a
 * key event goes into all of them. The game opens more keyboard devices when an
 * area loads (four by the Endar Spire) and reads more than one: handing each
 * event to only the first device that read let dialogue take keys while the
 * player never walked.
 * ponytail: released devices keep their queue (it fills and drops). A new
 * device at a reused address inherits it; harmless while the game reads only
 * keyboards with GetDeviceData (the mouse is GetDeviceState). Hook Release if
 * that changes. */
#define KEYQ 256
#define MAX_KBD 16
typedef struct {
    IDirectInputDevice8A* dev;
    struct { DWORD dik, down; } q[KEYQ];
    int head, tail;
} kbd_t;
static CRITICAL_SECTION g_kq_lock;
static kbd_t g_kbd[MAX_KBD];
static int g_nkbd;
static DWORD g_kq_seq = 0x10000000u;        /* clear of DirectInput's own sequence numbers */

static kbd_t* keyboard(IDirectInputDevice8A* dev) {
    for (int i = 0; i < g_nkbd; i++)
        if (g_kbd[i].dev == dev) return &g_kbd[i];
    return NULL;
}

static void key_event(DWORD dik, int down) {
    EnterCriticalSection(&g_kq_lock);
    for (int i = 0; i < g_nkbd; i++) {
        kbd_t* k = &g_kbd[i];
        int next = (k->tail + 1) % KEYQ;
        if (next == k->head) continue;        /* full: drop rather than block a pad thread */
        k->q[k->tail].dik = dik;
        k->q[k->tail].down = down;
        k->tail = next;
    }
    LeaveCriticalSection(&g_kq_lock);
}

typedef HRESULT (WINAPI *get_data_t)(IDirectInputDevice8A*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
typedef HRESULT (WINAPI *create_device_t)(IDirectInput8A*, REFGUID, LPDIRECTINPUTDEVICE8A*, LPUNKNOWN);
static get_data_t g_real_get_data;
static create_device_t g_real_create_device;

/* One vtable is shared by every device of a class (the mouse too), so the hook
 * checks which device it was called on. */
static HRESULT WINAPI hk_GetDeviceData(IDirectInputDevice8A* dev, DWORD cb, LPDIDEVICEOBJECTDATA data,
                                       LPDWORD inout, DWORD flags) {
    kbd_t* k = inout ? keyboard(dev) : NULL;
    if (!k) return g_real_get_data(dev, cb, data, inout, flags);
    DWORD cap = *inout;
    HRESULT hr = g_real_get_data(dev, cb, data, inout, flags);
    if (!data || cb != sizeof(DIDEVICEOBJECTDATA) || (flags & DIGDD_PEEK))
        return hr;                            /* a flush or a peek: leave the queue alone */
    DWORD n = SUCCEEDED(hr) ? *inout : 0;
    EnterCriticalSection(&g_kq_lock);
    while (n < cap && k->head != k->tail) {
        DIDEVICEOBJECTDATA* e = &data[n++];
        memset(e, 0, sizeof *e);
        e->dwOfs = k->q[k->head].dik;
        e->dwData = k->q[k->head].down ? 0x80 : 0;
        e->dwTimeStamp = GetTickCount();
        e->dwSequence = g_kq_seq++;
        k->head = (k->head + 1) % KEYQ;
    }
    LeaveCriticalSection(&g_kq_lock);
    *inout = n;
    return DI_OK;                             /* injected keys count even when DirectInput refused */
}

static void patch_slot(void** vt, int slot, void* fn, void** real) {
    DWORD old;
    if (*real) return;                        /* the class's vtable is patched once */
    VirtualProtect(&vt[slot], sizeof(void*), PAGE_READWRITE, &old);
    *real = vt[slot];
    vt[slot] = fn;
    VirtualProtect(&vt[slot], sizeof(void*), old, &old);
}

static int g_headless_input;

/* A mouse that never moves, for when Windows has none: no pointing device
 * attached, or a run started over ssh (session 0). CreateDevice then answers
 * REGDB_E_CLASSNOTREG, the game drops its whole input object (0x005E3DC0), and
 * its next mouse poll (0x005E4050) calls CreateDevice again through the null
 * it just stored: a crash at the main menu, in the shipping code and the lift
 * alike. Cursor and clicks come from window messages and do not need this
 * device. Only the methods the game calls are here (0x005E3080..0x005E40B5). */
static HRESULT WINAPI nm_0(void* d) { (void)d; return DI_OK; }                          /* Release, Acquire, Unacquire */
static HRESULT WINAPI nm_1(void* d, const void* a) { (void)d; (void)a; return DI_OK; }  /* SetDataFormat */
static HRESULT WINAPI nm_2(void* d, const void* a, DWORD b) { (void)d; (void)a; (void)b; return DI_OK; }   /* SetProperty, SetCooperativeLevel */
static HRESULT WINAPI nm_state(void* d, DWORD cb, void* state) { (void)d; memset(state, 0, cb); return DI_OK; }
static HRESULT WINAPI nm_data(void* d, DWORD cb, void* od, DWORD* n, DWORD f) { (void)d; (void)cb; (void)od; (void)f; *n = 0; return DI_OK; }
static void* const g_no_mouse_vt[32] = { [2] = nm_0, [6] = nm_2, [7] = nm_0, [8] = nm_0, [9] = nm_state, [10] = nm_data,
                                         [11] = nm_1, [13] = nm_2 };
static void* const* g_no_mouse = g_no_mouse_vt;

static HRESULT WINAPI hk_CreateDevice(IDirectInput8A* di, REFGUID g, LPDIRECTINPUTDEVICE8A* out, LPUNKNOWN u) {
    HRESULT hr = g_real_create_device(di, g, out, u);
    if (FAILED(hr) && out && IsEqualGUID(g, &GUID_SysMouse)) {
        printf("[input] no mouse (0x%08lX): the game gets one that never moves\n", hr);
        *out = (LPDIRECTINPUTDEVICE8A)&g_no_mouse;
        return DI_OK;
    }
    if (SUCCEEDED(hr) && out && *out && IsEqualGUID(g, &GUID_SysKeyboard)) {
        EnterCriticalSection(&g_kq_lock);
        kbd_t* k = keyboard(*out);            /* a reused address keeps its slot */
        if (!k && g_nkbd < MAX_KBD) k = &g_kbd[g_nkbd++];
        if (k) { k->dev = *out; k->head = k->tail = 0; }
        LeaveCriticalSection(&g_kq_lock);
        patch_slot(*(void***)*out, 10, (void*)hk_GetDeviceData, (void**)&g_real_get_data);   /* GetDeviceData */
        printf("[input] keyboard device %p hooked (%d)\n", (void*)*out, g_nkbd);
    }
    return hr;
}

static void lock_init(void) {                /* from whichever comes first */
    static volatile LONG state;               /* 0 none, 1 initialising, 2 ready */
    if (InterlockedCompareExchange(&state, 1, 0) == 0) { InitializeCriticalSection(&g_kq_lock); state = 2; }
    while (state != 2) Sleep(0);
}

void input_on_directinput(void* di8) {
    lock_init();
    if (di8) patch_slot(*(void***)di8, 3, (void*)hk_CreateDevice, (void**)&g_real_create_device);   /* CreateDevice */
}

/* ---- the window and the cursor ------------------------------------------------- */
static volatile HWND g_hwnd;
static POINT g_cursor = { 400, 300 };       /* the game's pixels, top-left origin */

/* A hidden window is never activated or focused, and the game keys its world
 * input off WM_SETFOCUS (0x004028C6 -> 0x005EDA10(1, 0)) and WM_ACTIVATEAPP
 * (0x00402951). In a headless run the game's first window is told once that it
 * is the active, focused one. Only once: the game answers an activation by
 * resetting its display, which makes a new window, and telling each new
 * window again looped that about once a second at the main menu, so clicks
 * landed on windows about to be destroyed. */

static HANDLE g_menu_up, g_area_up;
static volatile LONG g_menu_music;       /* the menu's music opened; its first frame starts the clock */

void input_on_frame(void* hwnd) {
    if (hwnd && InterlockedExchange(&g_menu_music, 0) && g_menu_up) SetEvent(g_menu_up);
    if (!hwnd || (HWND)hwnd == g_hwnd) return;
    g_hwnd = (HWND)hwnd;
    static int told;
    if (g_headless_input && !told++) {
        PostMessageA(g_hwnd, WM_ACTIVATEAPP, TRUE, 0);
        PostMessageA(g_hwnd, WM_SETFOCUS, 0, 0);
    }
}

/* When the game warps the cursor (0x005E0960: ClientToScreen, SetCursorPos)
 * it sets a flag (+0x384) to ignore the position of the WM_MOUSEMOVE that
 * follows. A hidden window never gets that move, so the flag stayed set until
 * the next scripted one, and a headless run moved the player's real cursor.
 * Headless, the host posts the move Windows would have sent instead, and the
 * real cursor stays where it is. */
int input_set_cursor(int x, int y) {
    HWND h = g_hwnd;
    POINT p = { x, y };
    if (!g_headless_input) return 0;
    if (h && ScreenToClient(h, &p)) {
        PostMessageA(h, WM_MOUSEMOVE, 0, MAKELPARAM(p.x, p.y));
        remaster_from_client(&p);
        g_cursor = p;
    }
    return 1;
}

static void mouse_move(int x, int y) {
    HWND h = g_hwnd;
    RECT rc;
    if (!h) return;
    if (GetClientRect(h, &rc)) {
        POINT end = { rc.right - 1, rc.bottom - 1 };
        remaster_from_client(&end);
        rc.right = end.x + 1, rc.bottom = end.y + 1;
        x = x < 0 ? 0 : x >= rc.right ? rc.right - 1 : x;
        y = y < 0 ? 0 : y >= rc.bottom ? rc.bottom - 1 : y;
    }
    g_cursor.x = x, g_cursor.y = y;
    POINT c = g_cursor;
    remaster_to_client(&c);
    PostMessageA(h, WM_MOUSEMOVE, 0, MAKELPARAM(c.x, c.y));
    if (IsWindowVisible(h) && GetForegroundWindow() == h) {   /* a shown window: the real cursor too */
        POINT p = c;
        ClientToScreen(h, &p);
        SetCursorPos(p.x, p.y);
    }
}

static void mouse_press(int right, int down) {
    HWND h = g_hwnd;
    POINT c = g_cursor;
    remaster_to_client(&c);
    UINT m = right ? (down ? WM_RBUTTONDOWN : WM_RBUTTONUP) : down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
    if (h) PostMessageA(h, m, !down ? 0 : right ? MK_RBUTTON : MK_LBUTTON, MAKELPARAM(c.x, c.y));
}

static void mouse_button(int down) { mouse_press(0, down); }

/* ---- the script ---------------------------------------------------------------- */
#define MAX_EVENTS 1024
typedef struct { int area; DWORD ms; int kind; int x, y; DWORD dik; } event_t;   /* kind: 0 click, 1 key down, 2 key up */
static event_t g_ev[MAX_EVENTS];
static int g_nev;

static const struct { const char* name; DWORD dik; } g_keys[] = {
    { "ESCAPE", DIK_ESCAPE }, { "ESC", DIK_ESCAPE }, { "SPACE", DIK_SPACE }, { "TAB", DIK_TAB },
    { "GRAVE", DIK_GRAVE }, { "ENTER", DIK_RETURN }, { "RETURN", DIK_RETURN }, { "LSHIFT", DIK_LSHIFT }, { "LCTRL", DIK_LCONTROL },
    { "DELETE", DIK_DELETE }, { "UP", DIK_UP }, { "DOWN", DIK_DOWN }, { "LEFT", DIK_LEFT }, { "RIGHT", DIK_RIGHT },
    { "A", DIK_A }, { "B", DIK_B }, { "C", DIK_C }, { "D", DIK_D }, { "E", DIK_E }, { "F", DIK_F },
    { "G", DIK_G }, { "H", DIK_H }, { "I", DIK_I }, { "J", DIK_J }, { "K", DIK_K }, { "L", DIK_L },
    { "M", DIK_M }, { "N", DIK_N }, { "O", DIK_O }, { "P", DIK_P }, { "Q", DIK_Q }, { "R", DIK_R },
    { "S", DIK_S }, { "T", DIK_T }, { "U", DIK_U }, { "V", DIK_V }, { "W", DIK_W }, { "X", DIK_X },
    { "Y", DIK_Y }, { "Z", DIK_Z }, { "1", DIK_1 }, { "2", DIK_2 }, { "3", DIK_3 }, { "4", DIK_4 },
    { "5", DIK_5 }, { "6", DIK_6 }, { "7", DIK_7 }, { "8", DIK_8 }, { "9", DIK_9 }, { "0", DIK_0 },
    { "F1", DIK_F1 }, { "F2", DIK_F2 }, { "F3", DIK_F3 }, { "F4", DIK_F4 }, { "F5", DIK_F5 },
    { "F6", DIK_F6 }, { "F7", DIK_F7 }, { "F8", DIK_F8 }, { "F9", DIK_F9 }, { "F10", DIK_F10 },
};

static DWORD dik_from_name(const char* s, size_t n) {
    for (size_t i = 0; i < sizeof g_keys / sizeof g_keys[0]; i++)
        if (strlen(g_keys[i].name) == n && !_strnicmp(g_keys[i].name, s, n)) return g_keys[i].dik;
    return 0;
}

static int cmp_event(const void* a, const void* b) {
    const event_t *x = a, *y = b;
    if (x->area != y->area) return x->area - y->area;   /* menu-timed first */
    return x->ms < y->ms ? -1 : x->ms > y->ms ? 1 : 0;
}


static DWORD WINAPI script_thread(LPVOID unused) {
    (void)unused;
    WaitForSingleObject(g_menu_up, INFINITE);
    DWORD t0 = GetTickCount();
    printf("[input] main menu up, script starts\n");
    fflush(stdout);
    qsort(g_ev, g_nev, sizeof g_ev[0], cmp_event);
    int anchor = 0;
    for (int i = 0; i < g_nev; i++) {
        if (g_ev[i].area && !anchor) {
            WaitForSingleObject(g_area_up, INFINITE);
            t0 = GetTickCount();
            anchor = 1;
            printf("[input] area up, the a-timed script starts\n");
        }
        DWORD now = GetTickCount() - t0;
        if (g_ev[i].ms > now) Sleep(g_ev[i].ms - now);
        if (g_ev[i].kind == 0) {
            printf("[input] click %d,%d at %.1f s -> %p\n", g_ev[i].x, g_ev[i].y,
                   (GetTickCount() - t0) / 1000.0, (void*)g_hwnd);
            mouse_move(g_ev[i].x, g_ev[i].y);
            Sleep(100);
            mouse_button(1);
            Sleep(100);
            mouse_button(0);
        } else {
            printf("[input] key 0x%02lX %s at %.1f s\n", g_ev[i].dik, g_ev[i].kind == 1 ? "down" : "up",
                   (GetTickCount() - t0) / 1000.0);
            key_event(g_ev[i].dik, g_ev[i].kind == 1);
        }
        fflush(stdout);
    }
    return 0;
}

typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } pad_t;   /* XINPUT_GAMEPAD */

/* --remote FILE: a run steered while it goes. Lines appended to FILE are done
 * in order as they come: `click X Y`, `rclick X Y`, `move X Y`, `key NAME [ms]`,
 * `pad NAME [ms]` (with --gamepad), `talk S` (reply 1 until the world is back),
 * `size W H` (the window), `menu N` (a line of the settings), `wait MS`, `shot FILE.bmp` (the next frame, the window as it is). */
static char g_remote[MAX_PATH];
static char g_shot[MAX_PATH];
static volatile LONG g_shot_due;

const char* input_shot_due(void) { return InterlockedExchange(&g_shot_due, 0) ? g_shot : NULL; }

static pad_t g_remote_pad;
static const struct { const char* name; WORD bit; } k_pad_names[] = {
    { "UP", 1 }, { "DOWN", 2 }, { "LEFT", 4 }, { "RIGHT", 8 }, { "START", 0x10 }, { "BACK", 0x20 },
    { "LB", 0x100 }, { "RB", 0x200 }, { "A", 0x1000 }, { "B", 0x2000 }, { "X", 0x4000 }, { "Y", 0x8000 } };

static void remote_pad(const char* name, int down) {
    short v = down ? 32767 : 0;
    for (size_t i = 0; i < sizeof k_pad_names / sizeof k_pad_names[0]; i++)
        if (!strcmp(name, k_pad_names[i].name)) g_remote_pad.buttons = down ? g_remote_pad.buttons | k_pad_names[i].bit : g_remote_pad.buttons & ~k_pad_names[i].bit;
    if (!strcmp(name, "LT")) g_remote_pad.lt = down ? 255 : 0;
    if (!strcmp(name, "RT")) g_remote_pad.rt = down ? 255 : 0;
    if (!strcmp(name, "LSUP")) g_remote_pad.ly = v;
    if (!strcmp(name, "LSDOWN")) g_remote_pad.ly = -v;
    if (!strcmp(name, "LSLEFT")) g_remote_pad.lx = -v;
    if (!strcmp(name, "LSRIGHT")) g_remote_pad.lx = v;
}

static DWORD WINAPI remote_thread(LPVOID unused) {
    (void)unused;
    long at = 0;
    for (;; Sleep(20)) {
        char line[MAX_PATH + 32], name[32];
        int x, y, n = 0;
        FILE* f = fopen(g_remote, "rb");
        if (!f) continue;
        fseek(f, at, SEEK_SET);
        int whole = fgets(line, sizeof line, f) && strchr(line, '\n');
        if (whole) at = ftell(f);
        fclose(f);
        if (!whole) continue;
        line[strcspn(line, "\r\n")] = 0;
        printf("[remote] %s\n", line);
        if (sscanf(line, "click %d %d", &x, &y) == 2 || sscanf(line, "rclick %d %d", &x, &y) == 2) {
            int right = line[0] == 'r';
            mouse_move(x, y);
            Sleep(120);
            mouse_press(right, 1);
            Sleep(120);
            mouse_press(right, 0);
        } else if (sscanf(line, "move %d %d", &x, &y) == 2) {
            mouse_move(x, y);
        } else if (sscanf(line, "key %31s %d", name, &x) >= 1) {
            DWORD dik = dik_from_name(name, strlen(name));
            if (sscanf(line, "key %*s %d", &x) != 1) x = 100;
            if (dik) key_event(dik, 1), Sleep(x), key_event(dik, 0);
        } else if (sscanf(line, "pad %31s %d", name, &x) >= 1) {
            if (sscanf(line, "pad %*s %d", &x) != 1) x = 100;
            remote_pad(name, 1), Sleep(x), remote_pad(name, 0);
        } else if (sscanf(line, "wait %d", &x) == 1) {
            Sleep(x);
        } else if (sscanf(line, "talk %d", &x) == 1) {          /* reply 1 until the dialogue is over, x s at most */
            for (DWORD end = GetTickCount() + x * 1000, calm = 0; GetTickCount() < end && calm < 3; Sleep(400))
                if (remaster_in_menu()) calm = 0, key_event(DIK_1, 1), Sleep(100), key_event(DIK_1, 0);
                else calm++;
            printf("[remote] %s\n", remaster_in_menu() ? "still talking" : "in the world");
        } else if (sscanf(line, "size %d %d", &x, &y) == 2) {
            remaster_test("size", x, y);
        } else if (sscanf(line, "menu %d", &x) == 1) {
            remaster_test("menu", x, 0);
        } else if (sscanf(line, "warp %31s", name) == 1) {
            remaster_warp(name);
        } else if (sscanf(line, "profile %d %n", &x, &n) == 1 && line[n]) {
            host_profile(x, line + n);
        } else if (!strncmp(line, "shot ", 5)) {
            strncpy(g_shot, line + 5, sizeof g_shot - 1);
            InterlockedExchange(&g_shot_due, 1);
            for (int i = 0; g_shot_due && i < 500; i++) Sleep(20);
        }
    }
}

/* The music opens before the menu is drawn: under --original by over 12 s,
 * and a click posted before the first frame has no window to go to. So the
 * clock starts at the first frame presented after the music (input_on_frame). */
void input_menu_up(void) {
    InterlockedExchange(&g_menu_music, 1);
}

void input_area_up(void) {
    if (g_area_up) SetEvent(g_area_up);
}

/* ---- the gamepad ----------------------------------------------------------------
 * Mapping: docs/gamepad.md. Keys are the game's defaults from keymap.2da. */
typedef DWORD (WINAPI *xinput_get_state_t)(DWORD, void*);

#define PAD_STICK_DEADZONE 9000      /* of 32767: a resting stick reads up to ~7800 */
#define PAD_TRIGGER_ON     60        /* of 255 */
#define PAD_CURSOR_SPEED   12.0      /* pixels per 120 Hz tick at full deflection */

static int g_gamepad = -1;           /* -1: default (on unless headless) */

static struct { const char* name; WORD mask; DWORD dik; int click; } g_pad_buttons[] = {
    { "A", 0x1000, 0, 1 },                 /* left click */
    { "B", 0x2000, DIK_ESCAPE, 0 },        /* back / close */
    { "X", 0x4000, DIK_R, 0 },             /* DefaultAction */
    { "Y", 0x8000, DIK_SPACE, 0 },         /* Pause */
    { "LB", 0x0100, DIK_Q, 0 },            /* SelectPrev (target) */
    { "RB", 0x0200, DIK_E, 0 },            /* SelectNext */
    { "LEFT", 0x0004, DIK_1, 0 },          /* TargetLeftAct / reply 1 */
    { "UP", 0x0001, DIK_2, 0 },            /* TargetMiddleAct / reply 2 */
    { "RIGHT", 0x0008, DIK_3, 0 },         /* TargetRightAct / reply 3 */
    { "DOWN", 0x0002, DIK_4, 0 },          /* PersonalPowerAct / reply 4 */
    { "BACK", 0x0020, DIK_TAB, 0 },        /* ChangeChar (party leader) */
    { "START", 0x0010, DIK_ESCAPE, 0 },    /* the game menu */
};

/* kotor.ini's [pad] gives a button another key: X=T, or CLICK. 0: no such key. */
static int pad_map(size_t i, const char* key) {
    int click = !_stricmp(key, "CLICK");
    DWORD dik = click ? 0 : dik_from_name(key, strlen(key));
    if (!click && !dik) return 0;
    g_pad_buttons[i].dik = dik, g_pad_buttons[i].click = click;
    return 1;
}

static void pad_settings(void) {
    char key[32];
    for (size_t i = 0; i < sizeof g_pad_buttons / sizeof g_pad_buttons[0]; i++) {
        present_ini_get("pad", g_pad_buttons[i].name, "", key, sizeof key);
        if (key[0] && !pad_map(i, key)) printf("[gamepad] kotor.ini: %s=%s is no key\n", g_pad_buttons[i].name, key);
    }
}

/* One poll's worth of the mapping, with no Windows in it, so input_selftest()
 * can drive it: the pad's state in, key / button / cursor events out. */
typedef struct { WORD prev; int held[6]; double cx, cy; int dir, wait; } pad_state_t;
typedef struct {
    void (*key)(DWORD dik, int down);
    void (*button)(int down);
    void (*move)(int dx, int dy);
    void (*nav)(int dir);                /* to the next button that way: 1 up, 2 down, 3 left, 4 right; 5, 6: text up, down */
} pad_out_t;

#define PAD_REPEAT_FIRST 45          /* ticks a direction is held before it repeats, and between repeats */
#define PAD_REPEAT       14

/* In a menu the D-pad and the left stick go from button to button. Returns the
 * pad without what that used. */
static pad_t pad_menu(const pad_t* in, pad_state_t* st, const pad_out_t* out) {
    pad_t p = *in;
    int big = abs(p.lx) > abs(p.ly) ? p.lx : p.ly, stick = abs(big) > 2 * PAD_STICK_DEADZONE;
    int dir = p.buttons & 1 ? 1 : p.buttons & 2 ? 2 : p.buttons & 4 ? 3 : p.buttons & 8 ? 4
            : p.lt > PAD_TRIGGER_ON ? 5 : p.rt > PAD_TRIGGER_ON ? 6 : !stick ? 0 : big == p.lx ? (big < 0 ? 3 : 4) : big > 0 ? 1 : 2;
    if (dir != st->dir) st->dir = dir, st->wait = 0;
    if (dir && (st->wait == 0 || (st->wait >= PAD_REPEAT_FIRST && (st->wait - PAD_REPEAT_FIRST) % PAD_REPEAT == 0))) out->nav(dir);
    st->wait++;
    p.buttons &= ~0xF;
    p.lx = p.ly = p.lt = p.rt = 0;
    return p;
}

static void pad_step(const pad_t* p, pad_state_t* st, const pad_out_t* out, int menu) {
    pad_t left;
    if (menu) left = pad_menu(p, st, out), p = &left;
    const struct { int want; DWORD dik; } axes[6] = {
        { p->ly > PAD_STICK_DEADZONE, DIK_W },     /* ActionUp */
        { p->ly < -PAD_STICK_DEADZONE, DIK_S },    /* ActionDown */
        { p->lx < -PAD_STICK_DEADZONE, DIK_Z },    /* ActionLeft: strafe */
        { p->lx > PAD_STICK_DEADZONE, DIK_C },     /* ActionRight: strafe */
        { p->lt > PAD_TRIGGER_ON, DIK_A },         /* CameraRotateLeft */
        { p->rt > PAD_TRIGGER_ON, DIK_D },         /* CameraRotateRight */
    };
    for (int i = 0; i < 6; i++)
        if (axes[i].want != st->held[i]) { out->key(axes[i].dik, axes[i].want); st->held[i] = axes[i].want; }
    for (size_t i = 0; i < sizeof g_pad_buttons / sizeof g_pad_buttons[0]; i++) {
        WORD m = g_pad_buttons[i].mask;
        if ((p->buttons & m) == (st->prev & m)) continue;
        int down = (p->buttons & m) != 0;
        if (g_pad_buttons[i].click) out->button(down);
        else out->key(g_pad_buttons[i].dik, down);
    }
    st->prev = p->buttons;
    /* Right stick: the cursor, squared so small pushes are fine and full ones fast. */
    double fx = abs(p->rx) > PAD_STICK_DEADZONE ? p->rx / 32767.0 : 0;
    double fy = abs(p->ry) > PAD_STICK_DEADZONE ? -p->ry / 32767.0 : 0;
    st->cx += fx * fabs(fx) * PAD_CURSOR_SPEED;
    st->cy += fy * fabs(fy) * PAD_CURSOR_SPEED;
    int dx = (int)st->cx, dy = (int)st->cy;
    st->cx -= dx, st->cy -= dy;
    if (dx || dy) out->move(dx, dy);
}

static void pad_move(int dx, int dy) { mouse_move(g_cursor.x + dx, g_cursor.y + dy); }
static volatile LONG g_nav;
static void pad_nav(int dir) { InterlockedExchange(&g_nav, dir); }
static const pad_out_t g_pad_out = { key_event, mouse_button, pad_move, pad_nav };

int input_nav_due(int* x, int* y) {
    *x = g_cursor.x, *y = g_cursor.y;
    return (int)InterlockedExchange(&g_nav, 0);
}
void input_nav_to(int x, int y) { mouse_move(x, y); }


static DWORD WINAPI gamepad_thread(LPVOID unused) {
    (void)unused;
    HMODULE x = LoadLibraryA("xinput1_4.dll");
    if (!x) x = LoadLibraryA("xinput9_1_0.dll");
    xinput_get_state_t get = x ? (xinput_get_state_t)GetProcAddress(x, "XInputGetState") : NULL;
    if (!get && !g_remote[0]) { printf("[gamepad] no XInput on this system\n"); return 0; }
    struct { DWORD packet; pad_t pad; } xs;
    pad_state_t st = { 0 };
    int connected = -1;
    if (g_remaster) pad_settings();
    for (;;) {
        Sleep(8);
        int ok = g_remote[0] || get(0, &xs) == ERROR_SUCCESS;
        if (ok != connected) { printf("[gamepad] %s\n", ok ? "connected" : "not connected"); fflush(stdout); connected = ok; }
        if (!ok) memset(&xs, 0, sizeof xs);       /* unplugged: everything is released */
        pad_step(g_remote[0] ? &g_remote_pad : &xs.pad, &st, &g_pad_out, g_remaster && remaster_in_menu());
    }
}

/* ---- selftest ---------------------------------------------------------------------
 * kotor.exe --selftest-input: the gamepad mapping and the --key/--click parser. */
static char g_log[512];
static void t_key(DWORD dik, int down) { _snprintf(g_log + strlen(g_log), 32, "k%02lX%c ", dik, down ? 'd' : 'u'); }
static void t_button(int down) { strcat(g_log, down ? "bd " : "bu "); }
static int g_mx, g_my;
static void t_move(int dx, int dy) { g_mx += dx, g_my += dy; }
static void t_nav(int dir) { _snprintf(g_log + strlen(g_log), 8, "n%d ", dir); }

int input_selftest(void) {
    pad_out_t o = { t_key, t_button, t_move, t_nav };
    pad_state_t st = { 0 };
    pad_t p = { 0 };
    int menu = 0;
#define STEP(expect) do { g_log[0] = 0; pad_step(&p, &st, &o, menu); \
        if (strcmp(g_log, expect)) { printf("input selftest: got \"%s\", want \"%s\" (line %d)\n", g_log, expect, __LINE__); return 1; } } while (0)
    STEP("");                                            /* at rest: nothing */
    p.ly = 7000; STEP("");                               /* inside the deadzone */
    p.ly = 32000; STEP("k11d ");                         /* push up: W down */
    STEP("");                                            /* held: no repeat */
    p.ly = 0; p.lx = -32000; STEP("k11u k2Cd ");         /* to the left: W up, Z down */
    p.lx = 0; p.rt = 255; STEP("k2Cu k20d ");            /* RT: D (camera right) */
    p.rt = 0; p.buttons = 0x1000; STEP("k20u bd ");      /* A: left button down */
    p.buttons = 0x1000 | 0x0004; STEP("k02d ");          /* + D-pad left: key 1 */
    p.buttons = 0; STEP("bu k02u ");
    p.buttons = 0x2000 | 0x0010; STEP("k01d k01d ");     /* B and Start are both Escape */
    p.buttons = 0; STEP("k01u k01u ");
    g_mx = g_my = 0; p.rx = 32767; p.ry = -32767;        /* right stick down-right, full */
    for (int i = 0; i < 10; i++) STEP("");
    if (g_mx < 110 || g_mx > 120 || g_my < 110 || g_my > 120) {
        printf("input selftest: cursor moved %d,%d in 10 ticks, want ~120,120\n", g_mx, g_my);
        return 1;
    }
    memset(&p, 0, sizeof p); menu = 1;
    p.buttons = 2; STEP("n2 "); STEP("");                /* in a menu, D-pad down: once */
    for (int i = 2; i < PAD_REPEAT_FIRST; i++) STEP("");
    STEP("n2 ");                                         /* held: again */
    p.buttons = 0x1000; p.lx = 32000; STEP("n4 bd ");    /* the stick does the same */
    p.buttons = 0; p.lx = 0; STEP("bu ");
    menu = 0;
    if (!pad_map(2, "t") || pad_map(2, "nokey") || !pad_map(3, "click")) { printf("input selftest: [pad]\n"); return 1; }
    p.buttons = 0x4000; STEP("k14d ");                   /* X is T now */
    p.buttons = 0x8000; STEP("k14u bd ");                /* and Y a click */
    p.buttons = 0; STEP("bu ");
    pad_map(2, "R"), pad_map(3, "SPACE");
#undef STEP
    char* a1[] = { "kotor", "--key", "W@a30:3000", "--click", "488,293@3", "--key", "Q@x", "--key", "1@a60..72/6" };
    int n0 = g_nev;
    if (input_arg(7, a1, 1) != 2 || input_arg(7, a1, 3) != 2 || input_arg(7, a1, 5) != 0 ||
        g_nev != n0 + 3 || g_ev[n0].area != 1 || g_ev[n0].ms != 30000 || g_ev[n0 + 1].ms != 33000 ||
        g_ev[n0 + 2].area != 0 || g_ev[n0 + 2].ms != 3000 || g_ev[n0 + 2].x != 488) {
        printf("input selftest: --key/--click parsing\n");
        return 1;
    }
    if (input_arg(9, a1, 7) != 2 || g_nev != n0 + 3 + 6 || g_ev[n0 + 3].ms != 60000 ||
        g_ev[n0 + 5].ms != 66000 || g_ev[n0 + 7].ms != 72000 || g_ev[n0 + 8].kind != 2) {
        printf("input selftest: --key range\n");
        return 1;
    }
    g_nev = n0;
    printf("input selftest: ok\n");
    return 0;
}

/* ---- options -------------------------------------------------------------------- */
/* A time: "12.5" (seconds after the main menu) or "a12.5" (after the area),
 * optionally a range "a60..330/6": every 6 s from 60 to 330 inclusive. */
typedef struct { int area; double from, to, step; } when_t;

static int parse_when(const char* s, when_t* w) {
    w->area = (*s == 'a' || *s == 'A');
    s += w->area;
    const char* dd = strstr(s, "..");         /* split here: %lf would read "60." of "60..72" */
    char from[32];
    size_t len = dd ? (size_t)(dd - s) : strlen(s);
    if (len == 0 || len >= sizeof from) return 0;
    memcpy(from, s, len);
    from[len] = 0;
    if (sscanf(from, "%lf", &w->from) != 1) return 0;
    if (!dd) { w->to = w->from; w->step = 1; return 1; }
    return sscanf(dd + 2, "%lf/%lf", &w->to, &w->step) == 2 && w->step > 0 && w->to >= w->from;
}

static int add_event(event_t e) {
    if (g_nev >= MAX_EVENTS) { fprintf(stderr, "input: more than %d scripted events\n", MAX_EVENTS); return 0; }
    g_ev[g_nev++] = e;
    return 1;
}

int input_arg(int argc, char** argv, int i) {
    const char* a = argv[i];
    if (!strcmp(a, "--gamepad")) { g_gamepad = 1; return 1; }
    if (!strcmp(a, "--no-gamepad")) { g_gamepad = 0; return 1; }
    if (!strcmp(a, "--remote") && i + 1 < argc) return GetFullPathNameA(argv[i + 1], MAX_PATH, g_remote, NULL) ? 2 : 0;
    if (i + 1 >= argc || (strcmp(a, "--click") && strcmp(a, "--key"))) return 0;
    const char* v = argv[i + 1];
    const char* at = strchr(v, '@');
    when_t w;
    if (!at || !parse_when(at + 1, &w)) return 0;
    if (!strcmp(a, "--click")) {
        int x, y;
        if (sscanf(v, "%d,%d", &x, &y) != 2) return 0;
        for (double t = w.from; t <= w.to + 1e-9; t += w.step)
            if (!add_event((event_t){ w.area, (DWORD)(t * 1000), 0, x, y, 0 })) return 0;
        return 2;
    }
    unsigned hold_ms = 100;
    DWORD dik = dik_from_name(v, (size_t)(at - v));
    const char* colon = strchr(at, ':');
    if (!dik || (colon && sscanf(colon + 1, "%u", &hold_ms) != 1)) return 0;
    for (double t = w.from; t <= w.to + 1e-9; t += w.step) {
        DWORD ms = (DWORD)(t * 1000);
        if (!add_event((event_t){ w.area, ms, 1, 0, 0, dik }) ||
            !add_event((event_t){ w.area, ms + hold_ms, 2, 0, 0, dik })) return 0;
    }
    return 2;
}

void input_help(void) {
    printf("  input: [--click x,y@s]... [--key NAME@s[:hold_ms]]... [--gamepad | --no-gamepad] [--remote FILE]\n"
           "         times are seconds after the main menu appears, or a<seconds> after an area loads;\n"
           "         a range repeats: 1@a60..330/6 presses 1 every 6 s from 60 to 330\n"
           "         keys: A-Z 0-9 F1-F10 SPACE ESC\n"
           "         TAB ENTER LSHIFT LCTRL DELETE UP DOWN LEFT RIGHT. The pad is on unless --headless.\n");
}

void input_start(int headless) {
    g_headless_input = headless;
    lock_init();
    g_menu_up = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_area_up = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (g_nev) CloseHandle(CreateThread(NULL, 0, script_thread, NULL, 0, NULL));
    if (g_remote[0]) CloseHandle(CreateThread(NULL, 0, remote_thread, NULL, 0, NULL));
    if (g_gamepad == 1 || (g_gamepad == -1 && !headless))
        CloseHandle(CreateThread(NULL, 0, gamepad_thread, NULL, 0, NULL));
}
