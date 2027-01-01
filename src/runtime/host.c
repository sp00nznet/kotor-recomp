/*
 * Star Wars: Knights of the Old Republic - static recompilation host.
 *
 * A 32-bit host on pcrecomp's runtime/native32 (the native bridge, callbacks
 * and machine lock; see its header). Every import goes to the real DLL --
 * OpenGL, Miles, Bink, DirectInput -- so what is here is only what is specific
 * to this game: where the image goes, the command line, the few calls that
 * would reach outside the game's own window, muting, and the fault report.
 * docs/architecture.md has the reasoning.
 *
 * Linked at /BASE:0x60000000 (CMakeLists.txt) so the guest's
 * 0x00400000..0x00836000 is free when main() maps the image.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shlwapi.h>

#include "native32.h"
#include "recomp_trace.h"
#include "oracle.h"
#include "input.h"
#include "remaster.h"

extern const uint32_t kotor_entry_va;  /* recomp_dispatch.c */

#define KOTOR_IMAGE_BASE 0x00400000u
#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static DWORD g_watchdog_s;
static int   g_modeswitch;   /* --modeswitch: let ChangeDisplaySettingsA through */
static int   g_gamma;        /* --gamma: let SetDeviceGammaRamp through */
static int   g_original;     /* --original: the shipping machine code (oracle.c) */
static int   g_private_ini_opt;   /* --private-ini: as headless does */

/* ---- calls that reach outside the window -----------------------------------
 * ChangeDisplaySettingsA changes the mode of the primary display, not of the
 * monitor the window is on: under offstage it pulled the virtual monitor out
 * from under the recording, and on a desktop it resizes the user's real
 * screen. SetDeviceGammaRamp changes the real monitor's gamma and outlives a
 * crash. Both are answered "done" without doing it unless asked for. */
static void shim_ChangeDisplaySettingsA(void) {
    DEVMODEA* dm = (DEVMODEA*)(uintptr_t)ARG(0);
    if (g_modeswitch) {
        g_eax = (uint32_t)ChangeDisplaySettingsA(dm, ARG(1));
    } else {
        if (dm)
            fprintf(stderr, "[host] ChangeDisplaySettingsA %lux%lu %lubpp: skipped (--modeswitch)\n",
                    dm->dmPelsWidth, dm->dmPelsHeight, dm->dmBitsPerPel);
        g_eax = DISP_CHANGE_SUCCESSFUL;
    }
    g_esp += 4 + 2 * 4;
}

static void shim_SetDeviceGammaRamp(void) {
    g_eax = g_gamma ? SetDeviceGammaRamp((HDC)(uintptr_t)ARG(0), (LPVOID)(uintptr_t)ARG(1)) : TRUE;
    g_esp += 4 + 2 * 4;
}

/* ---- the process is the host, the module is the guest ----------------------
 * GetModuleHandleA(NULL) and GetModuleFileNameA(NULL) would name the host;
 * the game finds its own folder and resources through them. */
static char g_guest_exe[MAX_PATH], g_guest_cmdline[MAX_PATH + 8];

static void shim_GetModuleHandleA(void) {
    g_eax = ARG(0) ? (uint32_t)(uintptr_t)GetModuleHandleA((LPCSTR)(uintptr_t)ARG(0))
                   : KOTOR_IMAGE_BASE;
    g_esp += 4 + 1 * 4;
}

static void shim_GetModuleFileNameA(void) {
    uint32_t h = ARG(0), size = ARG(2);
    char* out = (char*)(uintptr_t)ARG(1);
    if (h == 0 || h == KOTOR_IMAGE_BASE) {
        uint32_t n = (uint32_t)strlen(g_guest_exe);
        if (size) {
            uint32_t k = n < size ? n : size - 1;
            memcpy(out, g_guest_exe, k);
            out[k] = 0;
            n = k;
        }
        g_eax = n;
    } else {
        g_eax = GetModuleFileNameA((HMODULE)(uintptr_t)h, out, size);
    }
    g_esp += 4 + 3 * 4;
}

static void shim_GetCommandLineA(void) {
    g_eax = (uint32_t)(uintptr_t)g_guest_cmdline;
    g_esp += 4;
}

/* The game's own media opens, logged as milestones (tools/conformance.py):
 * each intro movie through Bink, then the main menu's music as a Miles stream.
 * Pass-through; muting is done at the session, not here. */
/* The real function behind a shim, by name: these are not in the import
 * binding's own check (native32_bind counts a shimmed import as resolved), so
 * a missing DLL or export is reported here instead of calling address 0. */
static FARPROC native_proc(const char* dll, const char* name) {
    HMODULE m = GetModuleHandleA(dll);
    if (!m) m = LoadLibraryA(dll);
    FARPROC p = m ? GetProcAddress(m, name) : NULL;
    if (!p) {
        fprintf(stderr, "[host] %s %s (error %lu)\n", dll, m ? name : "cannot be loaded", GetLastError());
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 1);
    }
    return p;
}

typedef uint32_t (WINAPI *ail_open_stream_t)(uint32_t, const char*, int32_t);
typedef uint32_t (WINAPI *bink_open_t)(const char*, uint32_t);
static const char* g_record;              /* --record out.mp4 */
static volatile int g_record_armed;       /* set when the main menu appears */

static void shim_AIL_open_stream(void) {
    static ail_open_stream_t real;
    if (!real) real = (ail_open_stream_t)native_proc("mss32.dll", "_AIL_open_stream@12");
    const char* name = (const char*)(uintptr_t)ARG(1);
    g_eax = real(ARG(0), name, (int32_t)ARG(2));
    printf("[host] stream %s -> %s\n", name ? name : "(null)", g_eax ? "open" : "FAILED");
    if (g_eax) input_menu_up();           /* the script's clock starts at the menu */
    if (g_eax) g_record_armed = 1;        /* recording starts at the menu, not on a 640x480 movie */
    g_esp += 4 + 3 * 4;
}

/* Module archives (modules\*.rim, *.mod) are opened when an area loads: the
 * Endar Spire's are the milestone after a new game, and the first frame drawn
 * after one is logged too (shim_SwapBuffers). Every other open passes through
 * unlogged; the bulk of the game's reads go through handles to the BIFs it
 * opened once at startup. */
static volatile LONG g_module_opened;

/* swkotor.ini: the game rewrites it when it exits or when a setting changes,
 * and test runs had turned the player's sound off in it (Sound Init=0) and
 * marked the movies seen. Headless runs (and --private-ini) read and write a
 * fresh copy, work\swkotor.ini, taken from the game's at start, so every test
 * starts from the same settings and the player's file is never touched. */
static char g_private_ini[MAX_PATH];
/* Saves too: the game writes saves\<n> - <name>\ beside itself, and a test that
 * quicksaves must not add to the player's. Private runs keep theirs in
 * work\saves\, which is also what lets a test start from a save of its own. */
static char g_private_saves[MAX_PATH];

/* The path the game asked for, or its private stand-in. buf holds the result
 * when it is rebuilt, so each caller passes its own. */
static const char* redirect(const char* name, char* buf) {
    if (!name || !g_private_ini[0]) return name;
    const char* base = strrchr(name, '\\');
    base = base ? base + 1 : name;
    if (!_stricmp(base, "swkotor.ini")) return g_private_ini;
    const char* p = name;
    if (p[0] == '.' && (p[1] == '\\' || p[1] == '/')) p += 2;
    if (!_strnicmp(p, "saves", 5) && (p[5] == '\\' || p[5] == '/' || p[5] == 0)) {
        _snprintf(buf, MAX_PATH - 1, "%s%s", g_private_saves, p + 5);
        buf[MAX_PATH - 1] = 0;
        static LONG once;
        if (!InterlockedExchange(&once, 1)) printf("[host] saves -> %s (first: %s)\n", g_private_saves, name);
        return buf;
    }
    return name;
}

#define PATH_ARG(n, buf) redirect((const char*)(uintptr_t)ARG(n), buf)

static void shim_CreateDirectoryA(void) {
    char b[MAX_PATH];
    g_eax = CreateDirectoryA(PATH_ARG(0, b), (LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(1));
    g_esp += 4 + 2 * 4;
}
static void shim_RemoveDirectoryA(void) {
    char b[MAX_PATH];
    g_eax = RemoveDirectoryA(PATH_ARG(0, b));
    g_esp += 4 + 1 * 4;
}
static void shim_DeleteFileA(void) {
    char b[MAX_PATH];
    g_eax = DeleteFileA(PATH_ARG(0, b));
    g_esp += 4 + 1 * 4;
}
static void shim_GetFileAttributesA(void) {
    char b[MAX_PATH];
    g_eax = GetFileAttributesA(PATH_ARG(0, b));
    g_esp += 4 + 1 * 4;
}
static void shim_SetFileAttributesA(void) {
    char b[MAX_PATH];
    g_eax = SetFileAttributesA(PATH_ARG(0, b), ARG(1));
    g_esp += 4 + 2 * 4;
}
static void shim_FindFirstFileA(void) {
    char b[MAX_PATH];
    g_eax = (uint32_t)(uintptr_t)FindFirstFileA(PATH_ARG(0, b), (LPWIN32_FIND_DATAA)(uintptr_t)ARG(1));
    g_esp += 4 + 2 * 4;
}
static void shim_MoveFileA(void) {
    char a[MAX_PATH], b[MAX_PATH];
    g_eax = MoveFileA(PATH_ARG(0, a), PATH_ARG(1, b));
    g_esp += 4 + 2 * 4;
}
static void shim_CopyFileA(void) {
    char a[MAX_PATH], b[MAX_PATH];
    g_eax = CopyFileA(PATH_ARG(0, a), PATH_ARG(1, b), ARG(2));
    g_esp += 4 + 3 * 4;
}

static void shim_CreateFileA(void) {
    char rb[MAX_PATH];
    const char* name = PATH_ARG(0, rb);
    g_eax = (uint32_t)(uintptr_t)CreateFileA(name, ARG(1), ARG(2), (LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(3),
                                             ARG(4), ARG(5), (HANDLE)(uintptr_t)ARG(6));
    size_t n = name ? strlen(name) : 0;
    if (n > 4 && (!_stricmp(name + n - 4, ".rim") || !_stricmp(name + n - 4, ".mod"))) {
        int ok = g_eax != (uint32_t)(uintptr_t)INVALID_HANDLE_VALUE;
        printf("[host] module %s -> %s\n", name, ok ? "open" : "missing");
        if (ok) InterlockedExchange(&g_module_opened, StrStrIA(name, "modules\\") ? 2 : 1);   /* 2: an area */
    }
    g_esp += 4 + 7 * 4;
}

static void shim_BinkOpen(void) {
    static bink_open_t real;
    if (!real) real = (bink_open_t)native_proc("binkw32.dll", "_BinkOpen@8");
    const char* name = (const char*)(uintptr_t)ARG(0);
    g_eax = real(name, ARG(1));
    printf("[host] movie %s -> %s\n", name ? name : "(null)", g_eax ? "open" : "FAILED");
    g_esp += 4 + 2 * 4;
}

/* DirectInput8Create checks that its HINSTANCE is a module Windows loaded, and
 * the guest image is not one: it passes GetModuleHandleA(NULL), which is the
 * image base above. Refused, the game carried on with no input object, and
 * its input manager read through null (0x005E2F93, then 0x005E4053, in both
 * the lift and the original). The host's own instance stands in for it. */
typedef HRESULT (WINAPI *di8create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
static void shim_DirectInput8Create(void) {
    static di8create_t real;
    if (!real) real = (di8create_t)native_proc("dinput8.dll", "DirectInput8Create");
    HINSTANCE h = (HINSTANCE)(uintptr_t)ARG(0);
    if ((uint32_t)(uintptr_t)h == KOTOR_IMAGE_BASE) h = GetModuleHandleA(NULL);
    g_eax = (uint32_t)real(h, ARG(1), (REFIID)(uintptr_t)ARG(2), (LPVOID*)(uintptr_t)ARG(3),
                           (LPUNKNOWN)(uintptr_t)ARG(4));
    printf("[host] DirectInput8Create -> 0x%08X\n", g_eax);
    if (g_eax == 0 && ARG(3)) input_on_directinput(*(void**)(uintptr_t)ARG(3));   /* the keyboard hook */
    g_esp += 4 + 5 * 4;
}

/* ---- milestones and headless -------------------------------------------------
 * The conformance harness (tools/conformance.py) scores a run by these lines.
 * --headless keeps the game's window hidden and prints its message boxes, so a
 * run never lands on a screen (over RDP, a phone's); OpenGL still renders into
 * the hidden window. */
static int g_headless;
static volatile LONG g_frames;

/* A shim runs holding the machine, and a window call can wait on another
 * thread: creating, showing or moving a window sends that thread's windows
 * messages and blocks until they are answered. With a shown window, KotOR
 * creates one on a second thread (0x004053E0) while its main thread waits in a
 * Sleep loop (0x00405E50); the main thread came back from Sleep, waited for the
 * machine, and never answered. So the call runs with the machine let go, as
 * native32's bridge does for every unshimmed import. Arguments are read first;
 * esp and the last error are put back after. */
#define UNLOCKED(call) do { uint32_t esp_ = g_esp; \
    if (g_original) oracle_release(); else mach_leave(); \
    call; DWORD err_ = GetLastError(); \
    if (g_original) oracle_take(); else mach_enter(); \
    g_esp = esp_; SetLastError(err_); } while (0)

static void shim_CreateWindowExA(void) {
    uint32_t style = ARG(3);
    if (g_headless) style &= ~WS_VISIBLE;
    uint32_t a[12];
    for (int i = 0; i < 12; i++) a[i] = ARG(i);
    HWND h;
    UNLOCKED(h = CreateWindowExA(a[0], (LPCSTR)(uintptr_t)a[1], (LPCSTR)(uintptr_t)a[2], style,
                                 a[4], a[5], a[6], a[7], (HWND)(uintptr_t)a[8],
                                 (HMENU)(uintptr_t)a[9], (HINSTANCE)(uintptr_t)a[10], (LPVOID)(uintptr_t)a[11]));
    DWORD err = h ? 0 : GetLastError();
    printf("[host] CreateWindowExA(\"%s\", %dx%d) -> %p (error %lu)\n",
           ARG(2) ? (const char*)(uintptr_t)ARG(2) : "", (int)ARG(6), (int)ARG(7), (void*)h, err);
    if (h) UNLOCKED(remaster_on_window(h, (const char*)(uintptr_t)a[1]));
    SetLastError(err);
    g_eax = (uint32_t)(uintptr_t)h;
    g_esp += 4 + 12 * 4;
}

/* The cinematic backdrop (0x00401B37) paints its window black through GetDC
 * without checking that the window was created, and its class is not
 * registered when the first movies end: GetDC(NULL) is the whole screen, and
 * the player's desktop went black. It gets no DC instead. */
static void shim_GetDC(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    g_eax = w ? (uint32_t)(uintptr_t)GetDC(w) : 0;
    g_esp += 4 + 1 * 4;
}

static void shim_ShowWindow(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    int cmd = (int)ARG(1);
    g_eax = 0;
    if (!g_headless) UNLOCKED(g_eax = ShowWindow(w, cmd));
    g_esp += 4 + 2 * 4;
}

/* Headless means nothing on the player's screen: the game's own SetWindowPos
 * (HWND_TOPMOST) and SetWindowLongA (WS_VISIBLE, WS_EX_TOPMOST) put a black
 * window on top of everything that took the player's real clicks. They may
 * move and size the window, never show, raise or activate it. */
static void shim_SetWindowPos(void) {
    UINT flags = ARG(6);
    if (g_headless) flags = (flags | SWP_NOACTIVATE | SWP_NOZORDER) & ~SWP_SHOWWINDOW;
    uint32_t a[6];
    for (int i = 0; i < 6; i++) a[i] = ARG(i);
    if (remaster_owns((HWND)(uintptr_t)a[0])) { g_eax = TRUE; g_esp += 4 + 7 * 4; return; }
    if (g_remaster && (int)a[1] == -1) a[1] = 0;   /* the movie's window: over the game's, not over every other */
    BOOL r;
    UNLOCKED(r = SetWindowPos((HWND)(uintptr_t)a[0], (HWND)(uintptr_t)a[1], (int)a[2], (int)a[3],
                              (int)a[4], (int)a[5], flags));
    g_eax = r;
    g_esp += 4 + 7 * 4;
}

static void shim_SetWindowLongA(void) {
    LONG v = (LONG)ARG(2);
    if (g_headless && (int)ARG(1) == GWL_STYLE) v &= ~WS_VISIBLE;
    if (g_headless && (int)ARG(1) == GWL_EXSTYLE) v &= ~WS_EX_TOPMOST;
    HWND w = (HWND)(uintptr_t)ARG(0);
    int idx = (int)ARG(1);
    LONG r;
    if (remaster_owns(w) && (idx == GWL_STYLE || idx == GWL_EXSTYLE)) {
        g_eax = (uint32_t)GetWindowLongA(w, idx);
        g_esp += 4 + 3 * 4;
        return;
    }
    UNLOCKED(r = SetWindowLongA(w, idx, v));
    g_eax = (uint32_t)r;
    g_esp += 4 + 3 * 4;
}

static void shim_SetCursorPos(void) {
    int x = (int)ARG(0), y = (int)ARG(1);
    g_eax = input_set_cursor(x, y) ? TRUE : SetCursorPos(x, y);
    g_esp += 4 + 2 * 4;
}

static void shim_MessageBoxA(void) {
    const char* text = ARG(1) ? (const char*)(uintptr_t)ARG(1) : "";
    const char* cap = ARG(2) ? (const char*)(uintptr_t)ARG(2) : "";
    printf("[host] MessageBoxA \"%s\": %s\n", cap, text);
    if (g_headless) {
        uint32_t b = ARG(3) & MB_TYPEMASK;
        g_eax = (b == MB_YESNO || b == MB_YESNOCANCEL) ? IDNO : IDOK;
    } else {
        HWND w = (HWND)(uintptr_t)ARG(0);
        UINT type = ARG(3);
        int r;
        UNLOCKED(r = MessageBoxA(w, text, cap, type));
        g_eax = r;
    }
    g_esp += 4 + 4 * 4;
}

/* --record out.mp4: the back buffer, read with glReadPixels just before each
 * swap and piped to ffmpeg, so a run shows what it drew with no display at all
 * (REPO_RULES section 10/13). Sampled at 30 fps from the main menu on (the
 * intro movies are 640x480 and would fix the size); the size is fixed by the
 * first frame, and a frame of another size is skipped.
 * ponytail: a frame at another size is dropped, not scaled; scale it if the
 * movies need recording. */
#define GL_BGRA_EXT 0x80E1
#define GL_BACK_BUF 0x0405
static FILE* g_rec_pipe;
static SRWLOCK g_rec_lock = SRWLOCK_INIT;
static int g_rec_w, g_rec_h;
static uint8_t* g_rec_buf;
static DWORD g_rec_next;

static void record_frame(HDC dc) {
    typedef void (WINAPI *read_pixels_t)(int, int, int, int, unsigned, unsigned, void*);
    typedef void (WINAPI *read_buffer_t)(unsigned);
    static read_pixels_t read_pixels;
    static read_buffer_t read_buffer;
    RECT rc;
    DWORD now = GetTickCount();
    /* g_rec_next 0 is "not started": (int)GetTickCount() is negative after 24.8 days
     * of uptime, and comparing against 0 then skipped every frame. */
    if ((g_rec_next && (int)(now - g_rec_next) < 0) || !GetClientRect(WindowFromDC(dc), &rc)) return;
    g_rec_next = now + 33;
    int w = rc.right & ~1, h = rc.bottom & ~1;        /* yuv420p wants even sizes */
    if (w <= 0 || h <= 0) return;
    if (!g_rec_pipe) {
        HMODULE gl = GetModuleHandleA("opengl32.dll");
        read_pixels = (read_pixels_t)GetProcAddress(gl, "glReadPixels");
        read_buffer = (read_buffer_t)GetProcAddress(gl, "glReadBuffer");
        char cmd[MAX_PATH + 256];
        _snprintf(cmd, sizeof cmd - 1,
                  "ffmpeg -v error -y -f rawvideo -pix_fmt bgra -s %dx%d -r 30 -i - "
                  "-vf vflip -pix_fmt yuv420p \"%s\"", w, h, g_record);
        g_rec_pipe = _popen(cmd, "wb");
        g_rec_w = w, g_rec_h = h;
        g_rec_buf = (uint8_t*)malloc((size_t)w * h * 4);
        if (!g_rec_pipe || !g_rec_buf || !read_pixels) { fprintf(stderr, "[record] cannot start ffmpeg\n"); g_record = NULL; return; }
        printf("[record] %dx%d -> %s\n", w, h, g_record);
    }
    if (w != g_rec_w || h != g_rec_h) return;
    if (read_buffer) read_buffer(GL_BACK_BUF);
    read_pixels(0, 0, w, h, GL_BGRA_EXT, 0x1401 /* GL_UNSIGNED_BYTE */, g_rec_buf);
    AcquireSRWLockExclusive(&g_rec_lock);
    if (g_rec_pipe) fwrite(g_rec_buf, 4, (size_t)w * h, g_rec_pipe);
    ReleaseSRWLockExclusive(&g_rec_lock);
}

/* --remote's `shot`: the back buffer as a BMP. */
static void shot_frame(HDC dc, const char* file) {
    void (WINAPI *read_pixels)(int, int, int, int, unsigned, unsigned, void*);
    void (WINAPI *read_buffer)(unsigned);
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    RECT rc;
    *(FARPROC*)&read_pixels = GetProcAddress(gl, "glReadPixels");
    *(FARPROC*)&read_buffer = GetProcAddress(gl, "glReadBuffer");
    if (!GetClientRect(WindowFromDC(dc), &rc) || rc.right <= 0 || rc.bottom <= 0) return;
    DWORD n = (DWORD)rc.right * rc.bottom * 4;
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof(BITMAPINFOHEADER) + n, 0, 0, sizeof fh + sizeof(BITMAPINFOHEADER) };
    BITMAPINFOHEADER ih = { sizeof ih, rc.right, rc.bottom, 1, 32, BI_RGB };
    void* px = malloc(n);
    FILE* f = px ? fopen(file, "wb") : NULL;
    if (f) {
        read_buffer(GL_BACK_BUF);
        read_pixels(0, 0, rc.right, rc.bottom, GL_BGRA_EXT, 0x1401, px);
        /* The game leaves its blending in the alpha, which the screen ignores
         * and a picture viewer may not. */
        for (DWORD i = 3; i < n; i += 4) ((uint8_t*)px)[i] = 0xFF;
        fwrite(&fh, sizeof fh, 1, f), fwrite(&ih, sizeof ih, 1, f), fwrite(px, 1, n, f);
        fclose(f);
        printf("[host] shot %s at frame %ld\n", file, g_frames);
    }
    free(px);
}

/* --remote's `profile SECONDS FILE`: where the thread that draws is, about a
 * thousand times a second. A line for each place: how often, and the address
 * in kotor.exe (kotor.map names it) or the module with the import called last. */
static HANDLE g_draw_thread;
static DWORD g_draw_id;
void host_profile(int seconds, const char* file) {
    enum { N = 1 << 16 };
    typedef struct { uint32_t at, n; const char* import; } place_t;
    place_t* t = calloc(N, sizeof *t);
    FILE* f = t ? fopen(file, "w") : NULL;
    uint32_t lo = (uint32_t)(uintptr_t)GetModuleHandleA(NULL);
    uint32_t hi = lo + ((IMAGE_NT_HEADERS*)(uintptr_t)(lo + ((IMAGE_DOS_HEADER*)(uintptr_t)lo)->e_lfanew))->OptionalHeader.SizeOfImage;
    DWORD start = GetTickCount();
    LONG frames = g_frames, n = 0;
    FILETIME c, e, k0, u0, k1, u1;
    if (f && g_draw_thread) {
        GetThreadTimes(g_draw_thread, &c, &e, &k0, &u0);
        timeBeginPeriod(1);
        for (; GetTickCount() - start < (DWORD)seconds * 1000; Sleep(1)) {
            CONTEXT x = { CONTEXT_CONTROL };
            if (SuspendThread(g_draw_thread) == (DWORD)-1) break;
            const char* import = g_cur_import;
            BOOL ok = GetThreadContext(g_draw_thread, &x);
            ResumeThread(g_draw_thread);
            if (!ok) continue;
            uint32_t at = x.Eip, h;
            if (at >= lo && at < hi) at &= ~15u, import = NULL;
            else {
                MEMORY_BASIC_INFORMATION m;
                at = VirtualQuery((void*)(uintptr_t)at, &m, sizeof m) ? (uint32_t)(uintptr_t)m.AllocationBase : 0;
            }
            for (h = (at ^ (uint32_t)(uintptr_t)import * 31u) * 2654435761u >> 16; t[h].n && (t[h].at != at || t[h].import != import); h = (h + 1) % N) { }
            t[h].at = at, t[h].import = import, t[h].n++, n++;
        }
        timeEndPeriod(1);
        GetThreadTimes(g_draw_thread, &c, &e, &k1, &u1);
        DWORD ms = GetTickCount() - start;
        fprintf(f, "# %ld samples, %lu ms, %ld frames, processor: %lu ms user, %lu ms kernel, image at %08X\n", n, ms, g_frames - frames,
                (u1.dwLowDateTime - u0.dwLowDateTime) / 10000, (k1.dwLowDateTime - k0.dwLowDateTime) / 10000, lo);
        for (int i = 0; i < N; i++) {
            char m[MAX_PATH] = "?";
            if (!t[i].n) continue;
            if (!t[i].import && t[i].at >= lo && t[i].at < hi) { fprintf(f, "%u %08X\n", t[i].n, t[i].at); continue; }
            GetModuleFileNameA((HMODULE)(uintptr_t)t[i].at, m, sizeof m);
            fprintf(f, "%u %s %s\n", t[i].n, strrchr(m, '\\') ? strrchr(m, '\\') + 1 : m, t[i].import ? t[i].import : "?");
        }
    }
    if (f) fclose(f);
    free(t);
    printf("[host] profile %s: %ld samples\n", file, n);
}

/* From the watchdog's thread as well as the main one. Closing the pipe while
 * the render thread was inside fwrite on it made the CRT fail fast
 * (0xC0000409), which ended every long recorded run at its watchdog with no
 * report: the lock keeps them apart, and a closed recording stays closed. */
static void record_close(void) {
    AcquireSRWLockExclusive(&g_rec_lock);
    if (g_rec_pipe) { _pclose(g_rec_pipe); g_rec_pipe = NULL; }
    g_record = NULL;
    ReleaseSRWLockExclusive(&g_rec_lock);
}

/* The game ends itself with ExitProcess, which skips everything the host would
 * do on the way out: the code is printed, stdout flushed, the recording closed. */
/* The C runtime's abort path ends the process with TerminateProcess, not
 * ExitProcess; the same report, then the real call. */
static void shim_TerminateProcess(void) {
    HANDLE h = (HANDLE)(uintptr_t)ARG(0);
    UINT code = ARG(1);
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId()) {
        printf("[host] TerminateProcess(self, %u) from sub_%08X\n", code, g_cur_func);
        fflush(stdout);
        native32_dump_icalls(8);
        record_close();
    }
    g_eax = TerminateProcess(h, code);
    g_esp += 4 + 2 * 4;
}

static void shim_ExitProcess(void) {
    UINT code = ARG(0);
    printf("[host] ExitProcess(%u) from sub_%08X\n", code, g_cur_func);
    fflush(stdout);
    record_close();
    ExitProcess(code);
}

/* The GL the game got, once: a run on a machine without the vendor's driver gets
 * Windows' generic 1.1 renderer, and that explains most of what happens next.
 * With it, which of the extensions the game looks for (0x00436490) are not
 * there: that is what picks its drawing paths, so two machines can be compared
 * from their logs (#3). */
static void print_gl(void) {
    static const char* const asks[] = {
        "GL_ARB_depth_texture", "GL_ARB_multitexture", "GL_ARB_texture_compression", "GL_ARB_vertex_buffer_object",
        "GL_ARB_vertex_program", "GL_ATI_fragment_shader", "GL_ATI_pn_triangles", "GL_EXT_bgra",
        "GL_EXT_compiled_vertex_array", "GL_EXT_fog_coord", "GL_EXT_secondary_color", "GL_EXT_stencil_two_side",
        "GL_EXT_texture_compression_s3tc", "GL_EXT_texture_cube_map", "GL_EXT_texture_env_combine",
        "GL_EXT_texture_filter_anisotropic", "GL_NV_fence", "GL_NV_register_combiners", "GL_NV_register_combiners2",
        "GL_NV_texture_shader", "GL_NV_vertex_array_range", "GL_NV_vertex_array_range2", "GL_NV_vertex_program",
        "GL_SGIS_generate_mipmap" };
    typedef const char* (WINAPI *get_string_t)(unsigned);
    get_string_t gs = (get_string_t)GetProcAddress(GetModuleHandleA("opengl32.dll"), "glGetString");
    if (!gs) return;
    printf("[host] GL: %s / %s / %s\n", gs(0x1F00), gs(0x1F01), gs(0x1F02));   /* vendor, renderer, version */
    const char* ext = gs(0x1F03);
    printf("[host] GL extensions: %u characters; the game looks for these, missing here:", ext ? (unsigned)strlen(ext) : 0);
    for (size_t i = 0; i < sizeof asks / sizeof asks[0]; i++)
        if (!ext || !strstr(ext, asks[i])) printf(" %s", asks[i]);
    printf("\n");
    fflush(stdout);                       /* a crash right after must not lose it */
}

/* wglGetProcAddress: the game calls wglSwapIntervalEXT through what this
 * returns without checking it (0x0044E381, with V-Sync), so a driver without
 * the extension (the generic renderer on a GPU-less session) sent it to 0.
 * Missing swap-interval entry points get no-op stand-ins; everything else is
 * passed through, null included. Some drivers answer 1, 2, 3 or -1 for "no such
 * function"; the game only tests for null, so those become null here. */
static BOOL WINAPI no_swap_interval(int n) { (void)n; return TRUE; }
static int WINAPI no_get_swap_interval(void) { return 1; }

/* The game renders into pbuffers it makes in a single-buffered format
 * (0x00426560) with the context of its double-buffered window. WGL only
 * promises that to work with one format, and a strict driver (Mesa) refuses it
 * with ERROR_INVALID_PIXEL_FORMAT. That also left the thread with no context:
 * the shipping code then crashed in the first area on glGetString's null
 * (0x0047A2CE). A pbuffer the context refuses is made again in the window's
 * own format. */
static HANDLE (WINAPI *g_pb_create)(HDC, int, int, int, const int*);

static HANDLE WINAPI hk_CreatePbuffer(HDC dc, int fmt, int w, int h, const int* attr) {
    HDC (WINAPI *get_dc)(HANDLE) = (HDC (WINAPI*)(HANDLE))wglGetProcAddress("wglGetPbufferDCARB");
    int (WINAPI *release_dc)(HANDLE, HDC) = (int (WINAPI*)(HANDLE, HDC))wglGetProcAddress("wglReleasePbufferDCARB");
    BOOL (WINAPI *destroy)(HANDLE) = (BOOL (WINAPI*)(HANDLE))wglGetProcAddress("wglDestroyPbufferARB");
    HANDLE pb = g_pb_create(dc, fmt, w, h, attr), own;
    HDC cur = wglGetCurrentDC(), pd;
    HGLRC rc = wglGetCurrentContext();
    if (!pb || !rc || !get_dc || !release_dc || !destroy || !(pd = get_dc(pb))) return pb;
    BOOL ok = wglMakeCurrent(pd, rc);
    wglMakeCurrent(cur, rc);
    release_dc(pb, pd);
    if (ok) return pb;
    own = g_pb_create(dc, GetPixelFormat(cur), w, h, attr);
    printf("[host] pbuffer %dx%d: the context refuses format %d, the window's %d %s\n", w, h, fmt, GetPixelFormat(cur),
           own ? "instead" : "cannot be used either");
    if (!own) return pb;
    destroy(pb);
    return own;
}

/* The glow draws its pbuffers through this one, not wglMakeCurrent. */
static BOOL (WINAPI *g_make_context_current)(HDC, HDC, HGLRC);

static BOOL WINAPI hk_MakeContextCurrent(HDC draw, HDC read, HGLRC rc) {
    BOOL ok = g_make_context_current(draw, read, rc);
    if (ok) remaster_on_current(rc ? draw : NULL);
    return ok;
}

static void shim_wglGetProcAddress(void) {
    const char* name = (const char*)(uintptr_t)ARG(0);
    PROC p = wglGetProcAddress(name);
    if ((uintptr_t)p + 1 <= 4) p = NULL;      /* -1, 0, 1, 2, 3 */
    if (!p && name && !strcmp(name, "wglSwapIntervalEXT")) p = (PROC)no_swap_interval;
    if (!p && name && !strcmp(name, "wglGetSwapIntervalEXT")) p = (PROC)no_get_swap_interval;
    if (p && name && !strcmp(name, "wglCreatePbufferARB")) {
        *(PROC*)&g_pb_create = p;
        p = (PROC)hk_CreatePbuffer;
    }
    if (p && name && !strcmp(name, "wglMakeContextCurrentARB")) {
        *(PROC*)&g_make_context_current = p;
        p = (PROC)hk_MakeContextCurrent;
    }
    g_eax = (uint32_t)(uintptr_t)p;
    g_esp += 4 + 1 * 4;
}

/* A failure leaves no context current, and everything the game then draws or
 * loads is lost without a word: put the old one back and say so. */
static void shim_wglMakeCurrent(void) {
    static LONG printed, failed;
    HDC dc = wglGetCurrentDC();
    HGLRC rc = wglGetCurrentContext();
    g_eax = wglMakeCurrent((HDC)(uintptr_t)ARG(0), (HGLRC)(uintptr_t)ARG(1));
    if (!g_eax) {
        DWORD e = GetLastError();
        if (rc) wglMakeCurrent(dc, rc);
        if (InterlockedIncrement(&failed) <= 10)
            printf("[host] wglMakeCurrent failed (error %lu) at frame %ld\n", e, g_frames);
        SetLastError(e);
    }
    if (g_eax) remaster_on_current(ARG(1) ? (HDC)(uintptr_t)ARG(0) : NULL);
    if (g_eax && ARG(1) && !InterlockedExchange(&printed, 1)) print_gl();
    g_esp += 4 + 2 * 4;
}

static void shim_SwapBuffers(void) {
    LONG n = InterlockedIncrement(&g_frames);
    if (g_draw_id != GetCurrentThreadId()) {
        g_draw_id = GetCurrentThreadId();
        g_draw_thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_draw_id);
    }
    if (n == 1 || n == 60 || n % 1000 == 0) printf("[host] frame %ld presented\n", n);
    if (n == 60) {                        /* the menu is up: has the driver refused anything by now? */
        typedef unsigned (WINAPI *get_error_t)(void);
        get_error_t ge = (get_error_t)GetProcAddress(GetModuleHandleA("opengl32.dll"), "glGetError");
        unsigned e = ge ? ge() : 0;
        if (e) printf("[host] GL error 0x%04X pending at frame 60\n", e);
    }
    LONG mod = InterlockedExchange(&g_module_opened, 0);
    if (mod) printf("[host] frame %ld presented after a module load\n", n);
    if (mod == 2) input_area_up();
    HDC dc = (HDC)(uintptr_t)ARG(0);
    HWND w = WindowFromDC(dc);
    if (g_headless && w && IsWindowVisible(w)) {   /* the guarantee, whatever showed it */
        ShowWindow(w, SW_HIDE);
        printf("[host] headless window %p was visible: hidden\n", (void*)w);
    }
    input_on_frame(w);                    /* every frame: the game recreates its window */
    if (g_record && g_record_armed) record_frame(dc);
    const char* shot = input_shot_due();
    if (shot) shot_frame(dc, shot);
    g_eax = SwapBuffers(dc);
    remaster_after_swap();
    { uint32_t ok = g_eax; remaster_on_frame(w); g_eax = ok; }
    g_esp += 4 + 1 * 4;
}

static native32_shim_t g_shims[] = {
    { "CreateWindowExA", shim_CreateWindowExA },
    { "ShowWindow", shim_ShowWindow },
    { "GetDC", shim_GetDC },
    { "MessageBoxA", shim_MessageBoxA },
    { "SetCursorPos", shim_SetCursorPos },
    { "SetWindowPos", shim_SetWindowPos },
    { "SetWindowLongA", shim_SetWindowLongA },
    { "SwapBuffers", shim_SwapBuffers },
    { "wglGetProcAddress", shim_wglGetProcAddress },
    { "wglMakeCurrent", shim_wglMakeCurrent },
    { "ExitProcess", shim_ExitProcess },
    { "TerminateProcess", shim_TerminateProcess },
    { "ChangeDisplaySettingsA", shim_ChangeDisplaySettingsA },
    { "SetDeviceGammaRamp", shim_SetDeviceGammaRamp },
    { "GetModuleHandleA", shim_GetModuleHandleA },
    { "GetModuleFileNameA", shim_GetModuleFileNameA },
    { "GetCommandLineA", shim_GetCommandLineA },
    { "DirectInput8Create", shim_DirectInput8Create },
    { "_AIL_open_stream@12", shim_AIL_open_stream },
    { "_BinkOpen@8", shim_BinkOpen },
    { "CreateFileA", shim_CreateFileA },
    { "CreateDirectoryA", shim_CreateDirectoryA },
    { "RemoveDirectoryA", shim_RemoveDirectoryA },
    { "DeleteFileA", shim_DeleteFileA },
    { "GetFileAttributesA", shim_GetFileAttributesA },
    { "SetFileAttributesA", shim_SetFileAttributesA },
    { "FindFirstFileA", shim_FindFirstFileA },
    { "MoveFileA", shim_MoveFileA },
    { "CopyFileA", shim_CopyFileA },
};

/* ---- sound -------------------------------------------------------------------
 * On, as in our other titles; --mute, or --headless without --sound, silences
 * the run through the process's audio session (pcrecomp's native32, which
 * leaves the player's volume alone). Windows remembers that mute for the
 * program, so a run with sound takes it off again: v0.1.0 muted every run, and
 * --sound alone left it on (#7). PCRECOMP_MUTE in the environment wins, so a
 * test bench stays silent whatever the command line says.
 * 0 when a muted run could not be made silent and must not start. */
static int audio_setup(int mute) {
    char v[8] = "";
    if (GetEnvironmentVariableA("PCRECOMP_MUTE", v, sizeof v)) mute = v[0] != '0';
    int ok = native32_session_mute(mute);
    if (mute && !ok && waveOutGetNumDevs()) {
        fprintf(stderr, "cannot mute the process audio session; pass --sound to run with sound\n");
        return 0;
    }
    printf("  audio: %s\n", !mute ? "on (--mute to silence it)" : ok ? "muted" : "muted (no audio device)");
    return 1;
}

/* ---- reports ---------------------------------------------------------------- */
recomp_func_t recomp_lookup_manual(uint32_t va) {
    (void)va;
    return NULL;
}

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr,
        "\n[not-lifted] sub_%08X  (called from 0x%08X)\n"
        "  Widen the closure:  py -3 run_lift.py --roots 0x%08X  (or --max N, or --all)\n",
        va, g_cur_func, va);
    recomp_dump_trace("not-lifted");
    native32_dump_icalls(8);
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 2);
}

/* Added after native32's own handler, so callbacks are resolved first and only
 * real faults get here. The report goes out through WriteFile from a static
 * buffer, not stdio: a fault while another thread holds the CRT's stderr lock
 * otherwise ends with no report at all (The Movies). */
static char g_crash_buf[4096];
static int g_crash_len;
static void crash_emit(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(g_crash_buf + g_crash_len, sizeof g_crash_buf - 1 - g_crash_len, fmt, ap);
    va_end(ap);
    if (n > 0) g_crash_len += n;
}

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedExchange(&once, 1)) TerminateProcess(GetCurrentProcess(), 3);
    crash_emit("\n=== fault 0x%08lX at 0x%p, thread %lu ===\n", r->ExceptionCode,
               r->ExceptionAddress, GetCurrentThreadId());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        ULONG_PTR op = r->ExceptionInformation[0];
        uint32_t at = (uint32_t)r->ExceptionInformation[1];
        crash_emit("  %s of 0x%08X%s\n", op == 0 ? "read" : op == 1 ? "write" : "execute", at,
                   native32_in_guest(at) ? " (inside the guest image)" : at < 0x10000 ? " (null/low)" : "");
    }
    crash_emit("  in lifted sub_%08X, last native call %s\n", g_cur_func, g_cur_import);
    crash_emit("  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
               g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    crash_emit("last indirect calls (newest first):\n");
    for (int i = 1; i <= 12 && i <= (int)g_icall_trace_idx; i++) {
        uint32_t k = (g_icall_trace_idx - i) & (ICALL_TRACE_SIZE - 1);
        const char* nm = native32_name(g_icall_trace[k]);
        crash_emit("  0x%08X  from 0x%08X  %s\n", g_icall_trace[k], g_icall_from[k], nm ? nm : "");
    }
    DWORD w;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), g_crash_buf, (DWORD)g_crash_len, &w, NULL);
    recomp_trace_flush();
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X, last native call %s, %u indirect calls, %ld frames\n",
            g_watchdog_s, g_cur_func, g_cur_import, g_icall_count, g_frames);
    native32_dump_icalls(8);
    record_close();
    recomp_trace_flush();
    fflush(stdout);                     /* the milestone lines the harness reads */
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

int main(int argc, char** argv) {
    const char* exe = "work\\swkotor.exe";
    const char* game = "game";
    char exe_full[MAX_PATH], game_full[MAX_PATH];
    int run = 0, sound = -1;   /* --sound 1, --mute 0, neither -1: on unless headless */
    setvbuf(stdout, NULL, _IONBF, 0);   /* into a file it is block-buffered, and a crash lost the last lines */
    if (argc == 2 && !strcmp(argv[1], "--selftest-input")) return input_selftest();
    remaster_settings();
    for (int i = 1; i < argc; i++) {
        if (remaster_arg(argc, argv, &i)) continue;
        int n = recomp_trace_arg(argc, argv, i);
        if (!n) n = input_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--sound")) sound = 1;
        else if (!strcmp(argv[i], "--mute")) sound = 0;
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--modeswitch")) g_modeswitch = 1;
        else if (!strcmp(argv[i], "--gamma")) g_gamma = 1;
        else if (!strcmp(argv[i], "--original")) g_original = 1;
        else if (!strcmp(argv[i], "--private-ini")) g_private_ini_opt = 1;
        else if (!strcmp(argv[i], "--record") && i + 1 < argc) {
            static char rec_full[MAX_PATH];     /* the run chdirs into game\ */
            GetFullPathNameA(argv[++i], MAX_PATH, rec_full, NULL);
            g_record = rec_full;
        }
        else if (!strcmp(argv[i], "--exe") && i + 1 < argc) exe = argv[++i];
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(argv[i], "--callbacks")) native32_trace_callbacks = 1;
        else {
            printf("usage: kotor [--run] [--headless] [--sound | --mute] [--modeswitch] [--gamma] [--original] [--private-ini] [--record out.mp4] [--exe work\\swkotor.exe] [--game game]\n"
                   "             [--watchdog S] [--native-trace] [--callbacks]\n");
            input_help();
            remaster_help();
            recomp_trace_help();
            return argv[i][1] == 'h' || argv[i][2] == 'h' ? 0 : 1;
        }
    }
    if (g_original) g_remaster = 0;             /* the original code is the original game */
    remaster_init(g_headless);
    int mute = sound < 0 ? g_headless : !sound;
    GetFullPathNameA(exe, MAX_PATH, exe_full, NULL);
    GetFullPathNameA(game, MAX_PATH, game_full, NULL);
    if (g_headless || g_private_ini_opt) {      /* before the run chdirs into game\ */
        char src[MAX_PATH];
        CreateDirectoryA("work", NULL);
        GetFullPathNameA("work\\swkotor.ini", MAX_PATH, g_private_ini, NULL);
        _snprintf(src, sizeof src - 1, "%s\\swkotor.ini", game_full);
        if (!CopyFileA(src, g_private_ini, FALSE)) {
            fprintf(stderr, "cannot copy %s to %s\n", src, g_private_ini);
            return 1;
        }
        printf("  swkotor.ini: a fresh copy at %s\n", g_private_ini);
        GetFullPathNameA("work\\saves", MAX_PATH, g_private_saves, NULL);
        CreateDirectoryA(g_private_saves, NULL);   /* kept between runs: a test may load one */
        printf("  saves: %s\n", g_private_saves);
    }
    _snprintf(g_guest_exe, sizeof g_guest_exe - 1, "%s\\swkotor.exe", game_full);
    _snprintf(g_guest_cmdline, sizeof g_guest_cmdline - 1, "\"%s\"", g_guest_exe);
    /* mss32.dll and binkw32.dll ship in the game folder; imports bind from there. */
    SetDllDirectoryA(game_full);

    if (g_original) {
        /* The same shims, mute, folder and watchdog around the original code. */
        if (!SetCurrentDirectoryA(game_full)) { fprintf(stderr, "cannot enter %s\n", game_full); return 1; }
        CoInitialize(NULL);
        if (!audio_setup(mute)) return 1;
        if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
        input_start(g_headless);
        return oracle_run(exe_full, KOTOR_IMAGE_BASE, g_shims, (int)(sizeof g_shims / sizeof g_shims[0]), NULL, 0);
    }

    native32_init();
    native32_cached_lookup();
    AddVectoredExceptionHandler(0, crash);
    printf("KotOR recomp host\n  lifted functions in dispatch: %u\n", recomp_dispatch_count);

    uint32_t span = native32_map(exe_full, KOTOR_IMAGE_BASE);
    if (!span) { fprintf(stderr, "cannot map %s at 0x%08X\n", exe_full, KOTOR_IMAGE_BASE); return 1; }
    printf("  mapped %s: 0x%08X-0x%08X\n", exe, KOTOR_IMAGE_BASE, KOTOR_IMAGE_BASE + span);
    if (native32_bind(KOTOR_IMAGE_BASE, g_shims, (int)(sizeof g_shims / sizeof g_shims[0]))) return 1;
    printf("  guest exe %s\n", g_guest_exe);

    if (!run) {
        printf("\n(dry run: image mapped and bound; --run enters 0x%08X)\n", kotor_entry_va);
        return 0;
    }
    /* The game opens chitin.key, modules\ and swkotor.ini relative to its
     * working directory. */
    if (!SetCurrentDirectoryA(game_full)) { fprintf(stderr, "cannot enter %s\n", game_full); return 1; }
    CoInitialize(NULL);                 /* the game's own CoInitialize then answers S_FALSE */
    if (!audio_setup(mute)) return 1;  /* fail closed: a run is silent or it does not start */
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    input_start(g_headless);
    printf("  entering 0x%08X\n\n", kotor_entry_va);
    fflush(stdout);
    native32_call_guest(kotor_entry_va, 0, NULL);
    record_close();
    printf("\nentry returned eax=%08X\n", g_eax);
    return (int)g_eax;
}
