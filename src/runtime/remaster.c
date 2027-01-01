/*
 * remaster.c - the display of the remaster (docs/remaster.md): any window size
 * and shape, Hor+ widescreen, and the window on pcrecomp's shared presenter.
 * --classic is the original: its five 4:3 modes and none of this.
 *
 * The engine lays everything out in its display mode's pixels: the 3D view's
 * shape is the viewport's, the GUI is placed from the mode's width and height,
 * the mouse is compared with both. So it is given a mode of the window's shape
 * and about 600 lines (1067x600 for 16:9), and only the last step changes:
 * where GL puts that mode's pixels in the window. The 3D view then is wider at
 * the original height (Hor+) with the engine's own culling and picking right,
 * it is drawn at the window's full resolution, and the GUI is as large as it
 * was at 800x600.
 *
 *   engine pixel (x, y from the bottom) --map--> window pixel
 *     glViewport, glScissor              mapped
 *     glGetIntegerv(GL_VIEWPORT)         answered in the engine's pixels
 *     glReadPixels, glCopyTex*Image2D    the window shrunk to the engine's size first
 * All of it only while the window is current; the pbuffers are the engine's.
 *
 * When the window changes shape the engine changes mode, through its own
 * function for that (0x005F1830) with the step that makes the window and the
 * context anew (0x00403800) left out.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "present/present.h"
#include "input.h"
#include "remaster.h"

#define SECTION "kotor"
#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

int g_remaster = 1;
static int g_widescreen = 1;     /* [kotor] widescreen: the window's shape, else 4:3 with bars */
static int g_lines = 600;        /* [kotor] interface_lines: the mode's height; fewer: a larger GUI */
static int g_cap = 60;           /* [kotor] frame_cap: 0 as it was, no limit */
static int g_win_w, g_win_h;     /* --window WxH */
static int g_headless;
static int g_trace;              /* --gltrace */
static int g_vp[4];              /* the engine's viewport in the window, in its pixels */
static uint32_t app_state(void);
static void pad_nav(int dir, int x, int y);

#define ENG_W MEM32(0x0078D1D4u)     /* the engine's mode */
#define ENG_H MEM32(0x0078D1D8u)

/* ---- the engine's mode ------------------------------------------------------- */

static int client(int* w, int* h) {
    RECT r;
    HWND wnd = (HWND)present_window();
    if (!wnd || !GetClientRect(wnd, &r) || r.right <= 0 || r.bottom <= 0) return 0;
    *w = r.right, *h = r.bottom;
    return 1;
}

/* The mode for the window as it is: g_lines high and as wide as the window's
 * shape; a window narrower than 4:3 keeps 4:3's width and gets more lines. */
static void wanted_mode(int* w, int* h) {
    int cw = 16, ch = 9;
    client(&cw, &ch);
    double a = g_widescreen ? (double)cw / ch : 4.0 / 3;
    if (a < 4.0 / 3) *w = g_lines * 4 / 3, *h = (int)lround(*w / a);
    else *h = g_lines, *w = (int)lround(g_lines * a);
    *w &= ~1, *h &= ~1;
    /* The HUD is picked by these very widths (0x0068C100), for their 4:3 modes. */
    if (*w == 1024 || *w == 1280 || *w == 1600) *w -= 2;
}

/* A conversation's picture is 7:3 of the mode's width, and its replies go in
 * what is left below: nearly nothing of a wide mode. It keeps the height it has
 * at 4:3 instead, and is wider. The two constants are the conversation's only. */
static void mode_shapes(int w, int h) {
    float f = 3.0f / 7;
    if (w * 3 > h * 4) f *= (float)h * 4 / 3 / w;
    *(float*)(uintptr_t)0x00755788u = f;
    *(float*)(uintptr_t)0x00755AE4u = -f;
}

/* The modes there are, as the engine sees them: the window's twice (the engine
 * ignores a change to the mode number it is in), then the movies' 640x480.
 * 0 Hz is "the display's own", which its search takes for any rate. */
static BOOL WINAPI host_EnumDisplaySettingsA(LPCSTR dev, DWORD i, DEVMODEA* dm) {
    int w = 640, h = 480;
    if (i == ENUM_CURRENT_SETTINGS || i == ENUM_REGISTRY_SETTINGS) return EnumDisplaySettingsA(dev, i, dm);
    if (i > 2) return FALSE;
    if (i < 2) wanted_mode(&w, &h);
    dm->dmPelsWidth = w, dm->dmPelsHeight = h;
    dm->dmBitsPerPel = 32, dm->dmDisplayFrequency = 0;
    dm->dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    return TRUE;
}

/* 0x005F0CE0(this; int* w, int* h, byte* bpp, int* hz): the mode swkotor.ini
 * asks for, one of five 4:3 ones. thiscall, 16 bytes. */
void lift_005F0CE0(void);
void sub_005F0CE0(void) {
    uint32_t w = ARG(0), h = ARG(1), hz = ARG(3);
    lift_005F0CE0();
    if (!g_remaster) return;
    int mw, mh;
    wanted_mode(&mw, &mh);
    MEM32(w) = mw, MEM32(h) = mh, MEM32(hz) = 60;
    mode_shapes(mw, mh);
}

/* 0x005F1830(this; mode number, 1 windowed / 2 fullscreen / other: as it is):
 * always a window, which the presenter makes as large as the screen. The
 * engine's own fullscreen also hides the taskbar, minimizes itself when it
 * loses the focus and covers mode changes with a black 1600x1200 window. */
void lift_005F1830(void);
void sub_005F1830(void) {
    if (g_remaster) ARG(1) = 1;
    lift_005F1830();
}

/* 0x00403800(w, h, bpp, fullscreen, ...): the window and the GL context made
 * anew for a mode. cdecl. At the start it is swkotor.ini's fullscreen, with
 * which the engine minimizes the window for good when it loses the focus. */
static int g_same_window;
void lift_00403800(void);
void sub_00403800(void) {
    if (g_same_window) { g_eax = 1; g_esp += 4; return; }
    if (g_trace) printf("[remaster] display %ux%ux%u fullscreen %u\n", ARG(0), ARG(1), ARG(2), ARG(3));
    if (g_remaster) ARG(3) = 0;
    lift_00403800();
}

/* 0x0040B360(char* font): adds "a" (small) or "b" to a font's name by the
 * mode's width, for 4:3 modes: a 1400x600 mode is no 1280x1024. cdecl-shaped
 * thiscall, 4 bytes. */
void lift_0040B360(void);
void sub_0040B360(void) {
    uint32_t w = ENG_W;
    if (g_remaster && ENG_H * 4 / 3 < w) ENG_W = ENG_H * 4 / 3;
    lift_0040B360();
    ENG_W = w;
}

/* 0x006277C0(gui): the tooltip's panel, by the exact width of the mode: one of
 * a wide width got 640x480's. thiscall, 4 bytes. */
void lift_006277C0(void);
void sub_006277C0(void) {
    uint32_t w = ENG_W;
    if (g_remaster && ENG_H * 4 / 3 < w) ENG_W = ENG_H * 4 / 3;
    lift_006277C0();
    ENG_W = w;
}

/* 0x00420F20(name, w, h, ...): the window into a picture file. A save's is
 * 256x256, shown 4:3: it gets the middle of a wider window, not all of it
 * squeezed. cdecl. */
static int g_save_picture;
void lift_00420F20(void);
void sub_00420F20(void) {
    g_save_picture = g_remaster && MEM32(g_esp + 8) == 256 && ENG_W * 3 > ENG_H * 4;
    lift_00420F20();
    g_save_picture = 0;
}

/* 0x00426230(vertices, 12, ..., count): draws a patch of grass, cdecl. Two of
 * its three callers, the ones for a driver without vertex programs, give the address of the object's field +0x40 for the vertices,
 * which are at the pointer in +0x38: streaks across the sky, or no grass. Those
 * two are known by the third argument, the address of the next field. */
static int g_grass = 1;                  /* [kotor] grass */
void lift_00426230(void);
void sub_00426230(void) {
    uint32_t field = ARG(0);
    if (g_trace) printf("[remaster] grass %08X %u %08X, %u\n", ARG(0), ARG(1), ARG(2), ARG(5));
    if (g_remaster && g_grass && ARG(2) == field + 4) ARG(0) = MEM32(field - 8);
    lift_00426230();
}

/* ---- GL's own functions, looked up where they are used ------------------------------ */

static void* gl(const char* name) { return (void*)GetProcAddress(GetModuleHandleA("opengl32.dll"), name); }
static void* glx(const char* name) { void* p = (void*)wglGetProcAddress(name); return (uintptr_t)p + 1 <= 4 ? NULL : p; }
#define GLF(ret, name, args) static ret (WINAPI *name) args; if (!name) *(void**)&name = gl(#name)
#define GLX(ret, name, args) static ret (WINAPI *name) args; if (!name) *(void**)&name = glx(#name)

/* ---- the HUD -------------------------------------------------------------------
 * 0x0068C100(this; GUI manager) makes the HUD from the .gui drawn for the
 * mode's width, and for a width it does not know from the 800x600 one. Its
 * controls are bound one at a time by 0x0040B930(panel; control, name, how):
 * each is then moved to the edge it was drawn against, the minimap and the
 * party left, the menu buttons and the actions right, the rest in the middle. */
static uint32_t g_hud, g_hud_panel;      /* while it is made; the last one made */
void lift_0068C100(void);
void sub_0068C100(void) {
    g_hud = g_remaster ? g_ecx : 0;
    g_hud_panel = g_ecx;
    lift_0068C100();
    g_hud = 0;
}

void lift_0040B930(void);
void sub_0040B930(void) {
    uint32_t panel = g_ecx, ctl = ARG(0);
    lift_0040B930();
    if (!g_hud || panel != g_hud) return;
    int dx = (int)ENG_W - 800, dy = (int)ENG_H - 600;
    MEM32(panel + 0xC) = ENG_W, MEM32(panel + 0x10) = ENG_H;     /* the panel takes the mouse where it is */
    static int r[4];
    memcpy(r, (void*)(uintptr_t)(ctl + 4), sizeof r);
    if (r[2] >= 700) r[2] += dx, r[3] += dy;                     /* LBL_ARROW_MARGIN: the whole view */
    else {
        r[0] += r[0] >= 547 ? dx : r[0] >= 198 ? dx / 2 : 0;
        r[1] += r[1] >= 462 ? dy : 0;
    }
    uint32_t eax = g_eax, arg = (uint32_t)(uintptr_t)r;
    g_ecx = ctl;
    native32_call_guest(MEM32(MEM32(ctl) + 4), 1, &arg);         /* the control's own "set extent" */
    g_eax = eax;
}

/* 0x0040AE80(this: the GUI manager; the renderer): the picture behind a menu, over the whole
 * mode. The menus and loading screens are drawn to meet it at 4:3, so it stays
 * that shape, and the sides are its own plain metal: what is between EDGE and
 * CUT of its 800 pixels is drawn out to fill them, its frame at the far edge. */
static void WINAPI host_glScissor(int x, int y, int w, int h);
void lift_0040AE80(void);
void sub_0040AE80(void) {
    enum { EDGE = 16, CUT = 40 };
    GLF(void, glEnable, (unsigned));
    GLF(void, glDisable, (unsigned));
    uint32_t gui = g_ecx, renderer = ARG(0);
    int w = (int)ENG_H * 4 / 3, side = ((int)ENG_W - w) / 2;
    if (!g_remaster || side <= 0) { lift_0040AE80(); return; }
    int edge = EDGE * (int)ENG_H / 600, cut = CUT * (int)ENG_H / 600;
    double out = (double)(side + cut - edge) / (cut - edge);
    struct { int clip, clip_w, x, w; } part[5] = {       /* from the left: frame, drawn out, as it is, drawn out, frame */
        { 0, edge, 0, w },
        { edge, side + cut - edge, (int)lround(edge - edge * out), (int)lround(w * out) },
        { side + cut, w - 2 * cut, side, w },
        { side + w - cut, side + cut - edge, (int)lround(side + w - cut - (w - cut) * out), (int)lround(w * out) },
        { (int)ENG_W - edge, edge, (int)ENG_W - w, w },
    };
    glEnable(0x0C11 /* GL_SCISSOR_TEST */);
    for (int i = 0; i < 5; i++) {
        static int r[4];
        uint32_t label = MEM32(gui + 0x7C), arg = (uint32_t)(uintptr_t)r;
        if (label) {                                     /* made by the first call */
            r[0] = part[i].x, r[1] = 0, r[2] = part[i].w, r[3] = ENG_H;
            g_ecx = label;
            native32_call_guest(MEM32(MEM32(label) + 4), 1, &arg);
        }
        host_glScissor(part[i].clip, 0, part[i].clip_w, ENG_H);
        g_ecx = gui;
        g_esp -= 8, MEM32(g_esp) = 0, MEM32(g_esp + 4) = renderer;
        lift_0040AE80();
    }
    g_esp += 8;
    glDisable(0x0C11);
}

/* The window has another shape (or a setting changed): the engine's mode
 * follows, on its own thread between two frames. */
static void follow_window(void) {
    static int mode;
    static DWORD since;
    static int last_w, last_h;
    int w, h;
    uint32_t app = app_state(), game;
    if (!app) return;
    /* A new mode builds the HUD and the conversation's panel anew. What the HUD
     * is showing, 1: the world, 2: menus, 3: a conversation, which would lose
     * its panel: it ends in the old mode, scaled. */
    if ((game = MEM32(app + 0x40)) && MEM32(game + 0x34) == 3) return;
    if (ENG_W == 640 && ENG_H == 480) return;          /* the credits: theirs until they end */
    wanted_mode(&w, &h);
    if (w == (int)ENG_W && h == (int)ENG_H) return;
    if (w != last_w || h != last_h) { last_w = w, last_h = h, since = GetTickCount(); return; }
    if (GetTickCount() - since < 150) return;          /* still being dragged */
    mode = MEM32(app + 0x1A0) == 0;
    printf("[remaster] the window's shape changed: the engine from %ux%u to %dx%d\n", ENG_W, ENG_H, w, h);
    uint32_t args[2] = { (uint32_t)mode, 1 };
    uint32_t ecx = g_ecx;
    mode_shapes(w, h);
    g_same_window = 1;
    g_ecx = app;
    native32_call_guest(0x005F1830u, 2, args);
    if (game && MEM32(game + 0x34) == 1) {             /* the new HUD isn't up yet: menus show it when they close */
        uint32_t show[2] = { 1, 0 };
        g_ecx = game;
        native32_call_guest(0x0062AA00u, 2, show);
    }
    g_ecx = ecx;
    g_same_window = 0;
}

/* ---- engine pixels to the window's --------------------------------------------- */

static int g_on_window;          /* the current context draws in the game's window */
typedef struct { double x, y, s; } map_t;

/* The largest picture of the engine's shape in the window, centred. 0: as it is. */
static int get_map(map_t* m) {
    int W, H, w = (int)ENG_W, h = (int)ENG_H;
    if (!g_remaster || w <= 0 || h <= 0 || !client(&W, &H) || (W == w && H == h)) return 0;
    m->s = fmin((double)W / w, (double)H / h);
    /* The window's shape to the pixel rounding of the mode: no hairline bars. */
    m->x = (W - w * m->s) / 2, m->y = (H - h * m->s) / 2;
    return 1;
}

static int map_rect(const int* in, int* out) {
    map_t m;
    int W, H;
    if (!g_on_window || !get_map(&m)) { memcpy(out, in, 4 * sizeof *in); return 0; }
    client(&W, &H);
    double sx = m.s, sy = m.s;
    if (m.x < 2 * m.s) sx = (double)W / ENG_W, m.x = 0;
    if (m.y < 2 * m.s) sy = (double)H / ENG_H, m.y = 0;
    int x0 = (int)lround(m.x + in[0] * sx), y0 = (int)lround(m.y + in[1] * sy);
    out[0] = x0, out[1] = y0;
    out[2] = (int)lround(m.x + (in[0] + in[2]) * sx) - x0;
    out[3] = (int)lround(m.y + (in[1] + in[3]) * sy) - y0;
    return 1;
}

void remaster_to_client(POINT* p) {
    map_t m;
    if (!get_map(&m)) return;
    p->x = (LONG)floor(m.x + (p->x + 0.5) * m.s), p->y = (LONG)floor(m.y + (p->y + 0.5) * m.s);
}

void remaster_from_client(POINT* p) {
    map_t m;
    if (!get_map(&m)) return;
    int x = (int)floor((p->x - m.x) / m.s), y = (int)floor((p->y - m.y) / m.s);
    p->x = x < 0 ? 0 : x >= (int)ENG_W ? ENG_W - 1 : x;      /* on a bar: the picture's edge */
    p->y = y < 0 ? 0 : y >= (int)ENG_H ? ENG_H - 1 : y;
}

/* ---- GL ------------------------------------------------------------------------- */

static void WINAPI host_glViewport(int x, int y, int w, int h) {
    GLF(void, glViewport, (int, int, int, int));
    int in[4] = { x, y, w, h }, r[4];
    if (g_on_window) memcpy(g_vp, in, sizeof in);
    map_rect(in, r);
    if (g_trace) printf("[gl] glViewport(%d, %d, %d, %d)%s\n", x, y, w, h, g_on_window ? "" : " pbuffer");
    glViewport(r[0], r[1], r[2], r[3]);
}

static void WINAPI host_glScissor(int x, int y, int w, int h) {
    GLF(void, glScissor, (int, int, int, int));
    int in[4] = { x, y, w, h }, r[4];
    map_rect(in, r);
    glScissor(r[0], r[1], r[2], r[3]);
}

static void WINAPI host_glGetIntegerv(unsigned what, int* v) {
    GLF(void, glGetIntegerv, (unsigned, int*));
    if (what != 0x0BA2 /* GL_VIEWPORT */ || !g_on_window) { glGetIntegerv(what, v); return; }
    if (!g_vp[2]) g_vp[2] = ENG_W, g_vp[3] = ENG_H;     /* a new context's is its window */
    memcpy(v, g_vp, sizeof g_vp);
}

/* The engine copies or reads what is in the window in its own pixels (the
 * screen effects, a save's picture): the window is shrunk to the engine's size
 * in a framebuffer of ours and read from there. In two steps, as a
 * multisampled window can only be resolved at its own size. Every use sets up
 * and restores the read framebuffer, which the engine, older than these, never
 * touches. 0: read the window as it is. */
#define GL_READ_FB 0x8CA8
#define GL_DRAW_FB 0x8CA9
static int shrunk(int depth) {
    static struct { HGLRC rc; unsigned fbo[2], rb[2][2]; int size[4]; } all_sets[8], *set;
    static int next;
    map_t m;
    int W, H, w = (int)ENG_W, h = (int)ENG_H, all[4] = { 0, 0, w, h }, r[4];
    if (!g_on_window || (!get_map(&m) && !g_save_picture)) return 0;
    GLX(void, glGenFramebuffers, (int, unsigned*));
    GLX(void, glGenRenderbuffers, (int, unsigned*));
    GLX(void, glBindFramebuffer, (unsigned, unsigned));
    GLX(void, glBindRenderbuffer, (unsigned, unsigned));
    GLX(void, glRenderbufferStorage, (unsigned, unsigned, int, int));
    GLX(void, glFramebufferRenderbuffer, (unsigned, unsigned, unsigned, unsigned));
    GLX(void, glBlitFramebuffer, (int, int, int, int, int, int, int, int, unsigned, unsigned));
    GLX(unsigned char, glIsFramebuffer, (unsigned));
    GLF(unsigned char, glIsEnabled, (unsigned));
    GLF(void, glDisable, (unsigned));
    GLF(void, glEnable, (unsigned));
    if (!glIsFramebuffer || !glGenFramebuffers || !glBlitFramebuffer || !glRenderbufferStorage) return 0;
    client(&W, &H);
    map_rect(all, r);
    if (g_save_picture) {                              /* read in columns of 4 */
        int mid = (int)((double)r[3] * 4 / 3 + 0.5);
        r[0] += (r[2] - mid) / 2, r[2] = mid;
        w = (w + 3) & ~3;
    }
    /* Framebuffers belong to a context, and the engine has several. */
    HGLRC rc = wglGetCurrentContext();
    set = NULL;
    for (int i = 0; i < 8; i++) if (all_sets[i].rc == rc) set = &all_sets[i];
    if (!set || !glIsFramebuffer(set->fbo[0])) {       /* or another context since, at the same address */
        if (!set) set = &all_sets[next++ % 8];
        memset(set, 0, sizeof *set);
        set->rc = rc;
        glGenFramebuffers(2, set->fbo), glGenRenderbuffers(4, set->rb[0]);
    }
    unsigned* fbo = set->fbo;
    int* size = set->size;
    if (size[0] != W || size[1] != H || size[2] != (int)ENG_W || size[3] != h) {
        for (int i = 0; i < 2; i++) {
            int fw = i ? (int)ENG_W + 4 : W, fh = i ? h : H;
            glBindRenderbuffer(0x8D41, set->rb[i][0]);
            glRenderbufferStorage(0x8D41, 0x8058 /* GL_RGBA8 */, fw, fh);
            glBindRenderbuffer(0x8D41, set->rb[i][1]);
            glRenderbufferStorage(0x8D41, 0x88F0 /* GL_DEPTH24_STENCIL8 */, fw, fh);
            glBindRenderbuffer(0x8D41, 0);
            glBindFramebuffer(0x8D40, fbo[i]);
            glFramebufferRenderbuffer(0x8D40, 0x8CE0, 0x8D41, set->rb[i][0]);
            glFramebufferRenderbuffer(0x8D40, 0x821A, 0x8D41, set->rb[i][1]);
        }
        size[0] = W, size[1] = H, size[2] = (int)ENG_W, size[3] = h;
    }
    unsigned bits = depth ? 0x0100 : 0x4000;           /* GL_DEPTH_BUFFER_BIT, GL_COLOR_BUFFER_BIT */
    int sc = glIsEnabled(0x0C11 /* GL_SCISSOR_TEST */);
    if (sc) glDisable(0x0C11);
    glBindFramebuffer(GL_READ_FB, 0);
    glBindFramebuffer(GL_DRAW_FB, fbo[0]);
    glBlitFramebuffer(0, 0, W, H, 0, 0, W, H, bits, 0x2600 /* GL_NEAREST */);
    glBindFramebuffer(GL_READ_FB, fbo[0]);
    glBindFramebuffer(GL_DRAW_FB, fbo[1]);
    glBlitFramebuffer(r[0], r[1], r[0] + r[2], r[1] + r[3], 0, 0, w, h, bits, depth ? 0x2600 : 0x2601 /* GL_LINEAR */);
    glBindFramebuffer(GL_DRAW_FB, 0);
    glBindFramebuffer(GL_READ_FB, fbo[1]);             /* the caller reads, then shrunk_end */
    if (sc) glEnable(0x0C11);
    return 1;
}

static void shrunk_end(void) {
    GLX(void, glBindFramebuffer, (unsigned, unsigned));
    glBindFramebuffer(GL_READ_FB, 0);
}

static int is_depth(unsigned f) { return f == 0x1902 || (f >= 0x81A5 && f <= 0x81A7); }

static void WINAPI host_glReadPixels(int x, int y, int w, int h, unsigned fmt, unsigned type, void* px) {
    GLF(void, glReadPixels, (int, int, int, int, unsigned, unsigned, void*));
    int on = shrunk(is_depth(fmt));
    glReadPixels(x, y, w, h, fmt, type, px);
    if (on) shrunk_end();
}

/* The glow and the other screen effects work on a copy of the whole picture,
 * in two textures the engine makes with the GL context for the mode of that
 * time: the next powers of two (the size at 0x007A6890), or the mode's own
 * size where the card has rectangle textures. A mode changed in the same
 * window keeps the context, so a larger picture was cut off and lost its glow
 * at the top and the right: both are made anew for the new mode. */
static const uint32_t k_screen_tex[2] = { 0x007A687Cu, 0x007A68F8u };
static unsigned g_screen_target[2];      /* GL_TEXTURE_2D or _RECTANGLE, 0: not made */
#define GL_TEX_2D   0x0DE1
#define GL_TEX_RECT 0x84F5

static unsigned bound_texture(unsigned target) {
    GLF(void, glGetIntegerv, (unsigned, int*));
    int id = 0;
    glGetIntegerv(target == GL_TEX_2D ? 0x8069 : 0x84F6, &id);
    return (unsigned)id;
}

static uint32_t power_of_two(uint32_t n) {
    uint32_t p = 1;
    while (p <= n) p *= 2;                            /* as the engine's: the next one, never n itself */
    return p;
}

static void warp(void);
static void screen_textures(void) {
    static uint32_t ew, eh;                            /* asked every frame: the engine sets its mode in five places */
    if (ew == ENG_W && eh == ENG_H) return;
    ew = ENG_W, eh = ENG_H;
    GLF(void, glBindTexture, (unsigned, unsigned));
    GLF(void, glTexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void*));
    uint32_t w = power_of_two(ENG_W), h = power_of_two(ENG_H);
    for (int i = 0; i < 2; i++) {
        unsigned t = g_screen_target[i], id = MEM32(k_screen_tex[i]), was;
        if (!t || !id) continue;
        was = bound_texture(t);
        glBindTexture(t, id);
        int rect = t == GL_TEX_RECT;
        glTexImage2D(t, 0, 0x8058 /* GL_RGBA8 */, rect ? (int)ENG_W : (int)w, rect ? (int)ENG_H : (int)h, 0,
                     0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, NULL);
        glBindTexture(t, was);
        if (g_trace) printf("[gl] screen texture %u (%X) for %ux%u\n", id, t, ENG_W, ENG_H);
    }
    if (MEM32(0x007A6890u)) MEM32(0x007A6890u) = w, MEM32(0x007A6894u) = h;
}

static void WINAPI host_glCopyTexImage2D(unsigned t, int lv, unsigned fmt, int x, int y, int w, int h, int b) {
    GLF(void, glCopyTexImage2D, (unsigned, int, unsigned, int, int, int, int, int));
    int on = shrunk(is_depth(fmt));
    glCopyTexImage2D(t, lv, fmt, x, y, w, h, b);
    if (g_remaster && !lv && (t == GL_TEX_2D || t == GL_TEX_RECT)) {
        unsigned id = bound_texture(t);
        for (int i = 0; i < 2; i++) if (id && id == MEM32(k_screen_tex[i])) g_screen_target[i] = t;
    }
    if (g_trace) printf("[gl] glCopyTexImage2D(%X, %d, %X, %d, %d, %d, %d)%s\n", t, lv, fmt, x, y, w, h, on ? " shrunk" : "");
    if (on) shrunk_end();
}

static void WINAPI host_glCopyTexSubImage2D(unsigned t, int lv, int xo, int yo, int x, int y, int w, int h) {
    GLF(void, glCopyTexSubImage2D, (unsigned, int, int, int, int, int, int, int));
    GLF(void, glGetTexLevelParameteriv, (unsigned, int, unsigned, int*));
    int fmt = 0;
    if (g_on_window) glGetTexLevelParameteriv(t, lv, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, &fmt);
    int on = shrunk(is_depth(fmt));
    glCopyTexSubImage2D(t, lv, xo, yo, x, y, w, h);
    if (g_trace) printf("[gl] glCopyTexSubImage2D(%X, %d, %d, %d, %d, %d, %d, %d)%s\n", t, lv, xo, yo, x, y, w, h, on ? " shrunk" : "");
    if (on) shrunk_end();
}

/* A pbuffer's DC has no window. Each target keeps its own viewport state only
 * in the context, which they share, so the window's is not remembered across. */
void remaster_on_current(HDC dc) {
    g_on_window = g_remaster && dc && WindowFromDC(dc) == (HWND)present_window();
    if (g_trace) printf("[gl] wglMakeCurrent %s\n", g_on_window ? "the window" : dc ? "a pbuffer" : "none");
}

/* After a swap the window is black, so the bars beside a picture of another
 * shape hold nothing of an older one. */
void remaster_after_swap(void) {
    map_t m;
    if (!g_remaster || !get_map(&m) || (m.x < 1 && m.y < 1)) return;
    GLF(void, glClear, (unsigned));
    GLF(void, glClearColor, (float, float, float, float));
    GLF(void, glGetFloatv, (unsigned, float*));
    float was[4];
    glGetFloatv(0x0C22 /* GL_COLOR_CLEAR_VALUE */, was);
    glClearColor(0, 0, 0, 1);
    glClear(0x4000);
    glClearColor(was[0], was[1], was[2], was[3]);
}

/* The engine pauses the game at WM_ACTIVATEAPP 0 and goes on at the next 1,
 * and Windows does not always send that one: a window minimized while a movie's
 * window (another thread's) closes, and put back, gets only WM_ACTIVATE. The
 * level then stood still for good. So where the two are seen to differ, the
 * game's window in front and the engine away (0x007A3A38), it is told again;
 * what it does then is its own, as starting a movie again that was cut off. */
static void still_away(HWND w) {
    static DWORD told;
    if (!g_remaster || MEM32(0x007A3A38u) || !MEM32(0x007A39E4u) || GetForegroundWindow() != w || IsIconic(w)) { told = 0; return; }
    DWORD now = GetTickCount() | 1;
    if (!told) told = now;                              /* its own message may be on the way */
    else if (now - told > 500) {
        told = now;
        printf("[remaster] the window is back and the game was not told: telling it\n");
        PostMessageA(w, WM_ACTIVATEAPP, TRUE, 0);
    }
}

void remaster_on_frame(HWND w) {
    (void)w;
    int x, y, dir;
    if (!g_remaster) return;
    /* The engine has a frame limiter (0x004048FD), but nothing that sets its
     * limit. Above 60 a fight can leave the player unable to move. */
    *(float*)(uintptr_t)0x007A3C64u = (float)g_cap;
    follow_window();
    screen_textures();
    still_away(w);
    warp();
    if (!(dir = input_nav_due(&x, &y))) return;
    if (g_trace) {
        uint32_t a = app_state(), gui = MEM32(0x007A39F4u);
        printf("[pad] class %u, HUD %08X, modal %u, panels:", MEM32(a + 0x144), MEM32(a + 0x40), MEM32(gui + 0x98));
        for (uint32_t i = 0; i < MEM32(gui + 0x8C); i++) { uint32_t p = MEM32(MEM32(gui + 0x88) + 4 * i); printf(" %08X vt %08X flags %X", p, MEM32(p), MEM32(p + 0x44)); }
        printf("\n");
    }
    if (remaster_in_menu()) pad_nav(dir, x, y);
}

/* ---- a pad in the menus -------------------------------------------------------------
 * The pad's directions go from button to button. What can be pressed is what
 * the GUI manager's own hit test (0x0040ABE0) finds, asked over a grid, so a
 * list's rows and a popup over a menu come out as the mouse would find them. */
static uint32_t app_state(void) {
    uint32_t app = MEM32(0x007A39FCu);
    return app && (app = MEM32(app + 4)) ? MEM32(app + 4) : 0;
}

/* The world is what there is when the HUD is up with no popup, a modal panel,
 * over it. +0x144 of the state is the class the key table is read by; 2 is the
 * in-game menus' (keymap.2da's icpcgui), which keep the HUD's panel. */
int remaster_in_menu(void) {
    uint32_t app = app_state(), gui = MEM32(0x007A39F4u);
    if (!app || !gui) return 0;
    if (MEM32(app + 0x144) == 2 || (int)MEM32(gui + 0x98) > 0) return 1;
    for (uint32_t i = 0, n = MEM32(gui + 0x8C), list = MEM32(gui + 0x88); list && i < n && i < 64; i++)
        if (MEM32(list + 4 * i) == g_hud_panel) return 0;
    return 1;
}

#define NO_NAVIGATION 0x0063E7F0u    /* "return 0": a control's vtable +0x4C when it takes no press */

/* A list box takes the press itself and finds the row in it. Its class's fields: */
#define LIST_VTABLE   0x0073E840u
#define SLIDER_VTABLE 0x0073E9D0u    /* left and right move it */
#define LIST_ROWS     0x29C          /* the rows' controls, and how many */
#define LIST_COUNT    0x2A0
#define LIST_SELECTED 0x2C6          /* int16, -1: text, nothing to select */
#define LIST_TOP      0x2C8
#define CTL_EVENT     0x3C           /* a control's vtable: an input event (event, pressed) */
#define CTL_X         4              /* x, y, w, h in the mode's pixels */
enum { EVENT_LEFT = 0x2F, EVENT_RIGHT, EVENT_UP, EVENT_DOWN };     /* the engine's numbers for a pad's directions */

static void control_event(uint32_t ctl, int event) {
    uint32_t args[2] = { (uint32_t)event, 1 };
    g_ecx = ctl;
    native32_call_guest(MEM32(MEM32(ctl) + CTL_EVENT), 2, args);
}

/* A list's text scrolls, or its selection moves. 0: it is at that end. */
static int list_event(uint32_t list, int event) {
    uint32_t was = MEM32(list + LIST_SELECTED);           /* and the top row, beside it */
    control_event(list, event);
    return MEM32(list + LIST_SELECTED) != was;
}

/* Where a press belongs on a control: its middle, or a list's selected row. */
static void pad_to(uint32_t ctl, const RECT* seen) {
    int x = (seen->left + seen->right) / 2, y = (seen->top + seen->bottom) / 2, row;
    if (MEM32(ctl) == LIST_VTABLE && (row = (int16_t)MEM16(ctl + LIST_SELECTED)) < (int)MEM32(ctl + LIST_COUNT)) {
        uint32_t r = MEM32(MEM32(ctl + LIST_ROWS) + 4 * max(row, 0));
        if (g_trace) printf("[pad] list %d of %u, top %d, row at %d,%d %dx%d\n", row, MEM32(ctl + LIST_COUNT), (int16_t)MEM16(ctl + LIST_TOP),
                            (int)MEM32(r + CTL_X), (int)MEM32(r + CTL_X + 4), (int)MEM32(r + CTL_X + 8), (int)MEM32(r + CTL_X + 12));
        y = min(seen->bottom, seen->top + (int)MEM32(r + CTL_X + 4) + (int)MEM32(r + CTL_X + 12) / 2);   /* its place is the list's */
    }
    input_nav_to(x, y);
}

static void pad_nav(int dir, int x, int y) {
    enum { STEP = 8, MAX = 128 };
    static RECT at[MAX];
    uint32_t seen[MAX], gui = MEM32(0x007A39F4u), ecx = g_ecx, eax = g_eax;
    int n = 0, best = -1, from = -1;
    double best_d = 1e9;
    if (!gui) return;
    for (int py = STEP / 2; py < (int)ENG_H; py += STEP)
        for (int px = STEP / 2; px < (int)ENG_W; px += STEP) {
            static uint32_t panel, ctl;
            uint32_t args[5] = { (uint32_t)px, (uint32_t)py, (uint32_t)(uintptr_t)&panel, (uint32_t)(uintptr_t)&ctl, 0 };
            panel = ctl = 0;
            g_ecx = gui;
            native32_call_guest(0x0040ABE0u, 5, args);
            if (!ctl || MEM32(MEM32(ctl) + 0x4C) == NO_NAVIGATION) continue;
            int i = 0;
            while (i < n && seen[i] != ctl) i++;
            if (i == MAX) continue;
            if (i == n) { seen[n++] = ctl; SetRect(&at[i], px, py, px, py); }
            at[i].left = min(at[i].left, px), at[i].right = max(at[i].right, px), at[i].bottom = max(at[i].bottom, py);
        }
    for (int i = 0; i < n; i++)                          /* a list of text has nothing to go to, but it scrolls */
        if (MEM32(seen[i]) == LIST_VTABLE && (int16_t)MEM16(seen[i] + LIST_SELECTED) < 0) {
            if (dir >= 5) list_event(seen[i], dir == 5 ? EVENT_UP : EVENT_DOWN);
            n--, seen[i] = seen[n], at[i] = at[n], i--;
        }
    if (dir >= 5) goto done;
    for (int i = 0; i < n; i++)
        if (x >= at[i].left - STEP && x <= at[i].right + STEP && y >= at[i].top - STEP && y <= at[i].bottom + STEP &&
            (from < 0 || at[i].right - at[i].left < at[from].right - at[from].left)) from = i;
    if (from >= 0 && dir > 2 && MEM32(seen[from]) == SLIDER_VTABLE) {
        control_event(seen[from], dir == 3 ? EVENT_LEFT : EVENT_RIGHT);
        goto done;
    }
    if (from >= 0 && dir <= 2 && MEM32(seen[from]) == LIST_VTABLE && list_event(seen[from], dir == 1 ? EVENT_UP : EVENT_DOWN)) {
        pad_to(seen[from], &at[from]);
        goto done;
    }
    for (int i = 0; i < n; i++) {
        if (i == from) continue;
        int cx = (at[i].left + at[i].right) / 2, cy = (at[i].top + at[i].bottom) / 2;
        int fx = from < 0 ? x : (at[from].left + at[from].right) / 2, fy = from < 0 ? y : (at[from].top + at[from].bottom) / 2;
        int dx = cx - fx, dy = cy - fy;
        int along = dir == 1 ? -dy : dir == 2 ? dy : dir == 3 ? -dx : dx;
        int off = dir <= 2 ? max(0, max(at[i].left - fx, fx - at[i].right)) : max(0, max(at[i].top - fy, fy - at[i].bottom));
        if (along < STEP || off > 2 * along + 40) continue;
        double d = along + 2.0 * off;
        if (d < best_d) best_d = d, best = i;
    }
    if (g_trace) {
        printf("[pad] direction %d from %d,%d (%d):", dir, x, y, from);
        for (int i = 0; i < n; i++) printf(" %08X vt %08X %ld,%ld-%ld,%ld%s", seen[i], MEM32(seen[i]), at[i].left, at[i].top, at[i].right, at[i].bottom, i == best ? "*" : "");
        printf("\n");
    }
    if (best >= 0) pad_to(seen[best], &at[best]);
done:
    g_ecx = ecx, g_eax = eax;
}

/* ---- the window ------------------------------------------------------------------ */

int remaster_owns(HWND w) { return g_remaster && w && w == (HWND)present_window(); }

/* A window past the screen (--window 2560x1080 on a test machine's 1024x768):
 * Windows holds a window to the screen's size unless asked. */
static WNDPROC g_proc;
static LRESULT CALLBACK big_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    LRESULT r = CallWindowProcA(g_proc, w, m, wp, lp);
    if (m == WM_GETMINMAXINFO) ((MINMAXINFO*)lp)->ptMaxTrackSize.x = ((MINMAXINFO*)lp)->ptMaxTrackSize.y = 16384;
    return r;
}

/* The engine makes its "Render Window" again at every mode change; each is the
 * presenter's from the start, in the last one's place. */
void remaster_on_window(HWND w, const char* cls) {
    RECT r, work;
    if (!g_remaster || !w || !cls || IsBadReadPtr(cls, 14) || strcmp(cls, "Render Window")) return;
    if (!present_window()) {                            /* the first: its size */
        int cw = g_win_w, ch = g_win_h;
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
        int aw = (work.right - work.left) * 85 / 100, ah = (work.bottom - work.top) * 85 / 100;
        if (!cw) {
            cw = 1280, ch = 720;
            double s = fmin((double)aw / cw, (double)ah / ch);
            cw = (int)(cw * s), ch = (int)(ch * s);
        }
        SetRect(&r, 0, 0, cw, ch);
    } else {
        GetClientRect((HWND)present_window(), &r);
    }
    SetWindowLongA(w, GWL_STYLE, WS_OVERLAPPEDWINDOW);
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(w, HWND_NOTOPMOST, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    present_attach(w);                                  /* its saved place, or fullscreen */
    if (g_win_w && !g_present.fullscreen) {             /* exactly as asked, past the screen or not */
        g_proc = (WNDPROC)SetWindowLongPtrA(w, GWLP_WNDPROC, (LONG_PTR)big_proc);
        SetRect(&r, 0, 0, g_win_w, g_win_h);
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        SetWindowPos(w, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    memset(g_vp, 0, sizeof g_vp);
    GetClientRect(w, &r);
    printf("[remaster] the game's window: %ldx%ld\n", r.right, r.bottom);
}

/* What Windows tells the game's window procedure, in the engine's pixels. */
static void from_windows(uint32_t* a) {
    HWND w = (HWND)(uintptr_t)a[0];
    if (!w || w != (HWND)present_window()) return;
    uint32_t m = a[1];
    if (m == WM_SIZE) {                                 /* it takes this for its mode */
        if (ENG_W && ENG_H) a[3] = MAKELPARAM(ENG_W, ENG_H);
    } else if (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST && m != WM_MOUSEWHEEL) {
        POINT p = { (short)LOWORD(a[3]), (short)HIWORD(a[3]) };
        remaster_from_client(&p);
        a[3] = MAKELPARAM(p.x, p.y);
    }
}

static BOOL WINAPI host_ClientToScreen(HWND w, POINT* p) {
    if (remaster_owns(w)) remaster_to_client(p);
    return ClientToScreen(w, p);
}

static BOOL WINAPI host_ScreenToClient(HWND w, POINT* p) {
    BOOL ok = ScreenToClient(w, p);
    if (ok && remaster_owns(w)) remaster_from_client(p);
    return ok;
}

/* The engine tells its window its mode as a WM_SIZE; the presenter reads the
 * same message for the window's real size. */
static LRESULT WINAPI host_SendMessageA(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    RECT r;
    if (m == WM_SIZE && remaster_owns(w) && GetClientRect(w, &r)) lp = MAKELPARAM(r.right, r.bottom);
    return SendMessageA(w, m, wp, lp);
}

/* ---- the movies -------------------------------------------------------------------
 * Bink draws a movie's own 640 pixels in the middle of a window of the
 * engine's over the game's. Here each frame is copied to memory instead, and
 * stretched into that window at its own shape. */
typedef int (WINAPI *bink_copy_t)(uint32_t* bnk, void* dst, int pitch, int h, int x, int y, uint32_t flags);
static uint8_t* g_movie;
static int g_movie_w, g_movie_h;

static int WINAPI host_BinkCopyToBuffer(uint32_t* bnk, void* dst, int pitch, int h, int x, int y, uint32_t flags) {
    static bink_copy_t real;
    if (!real) real = (bink_copy_t)GetProcAddress(GetModuleHandleA("binkw32.dll"), "_BinkCopyToBuffer@28");
    (void)dst, (void)pitch, (void)h, (void)x, (void)y, (void)flags;
    if (g_movie_w != (int)bnk[0] || g_movie_h != (int)bnk[1]) {
        g_movie_w = bnk[0], g_movie_h = bnk[1];
        g_movie = (uint8_t*)realloc(g_movie, (size_t)g_movie_w * g_movie_h * 4);
    }
    return g_movie ? real(bnk, g_movie, g_movie_w * 4, g_movie_h, 0, 0, 0x80000000u | 3 /* copy all, 32-bit */) : 0;
}

static void WINAPI host_BinkBufferBlit(void* buf, void* rects, int n) {
    HWND w = (HWND)(uintptr_t)MEM32(0x007A3CF8u), main = (HWND)present_window();   /* the movie's window */
    RECT r, c;
    POINT o = { 0, 0 };
    (void)buf, (void)rects, (void)n;
    if (!w || !g_movie || !GetClientRect(main, &c)) return;
    ClientToScreen(main, &o);
    GetWindowRect(w, &r);
    if (r.left != o.x || r.top != o.y || r.right - r.left != c.right || r.bottom - r.top != c.bottom)
        SetWindowPos(w, HWND_TOP, o.x, o.y, c.right, c.bottom, SWP_NOACTIVATE);   /* moved, or F11 */
    /* A movie is 640 wide for a 640x480 screen, its bars cut off. */
    double s = fmin((double)c.right / g_movie_w, (double)c.bottom / g_movie_h);
    int dw = (int)lround(g_movie_w * s), dh = (int)lround(g_movie_h * s), dx = (c.right - dw) / 2, dy = (c.bottom - dh) / 2;
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), g_movie_w, -g_movie_h, 1, 32, BI_RGB } };
    HDC dc = GetDC(w);
    SetStretchBltMode(dc, HALFTONE);
    StretchDIBits(dc, dx, dy, dw, dh, 0, 0, g_movie_w, g_movie_h, g_movie, &bi, DIB_RGB_COLORS, SRCCOPY);
    PatBlt(dc, 0, 0, c.right, dy, BLACKNESS), PatBlt(dc, 0, dy + dh, c.right, c.bottom - dy - dh, BLACKNESS);
    PatBlt(dc, 0, dy, dx, dh, BLACKNESS), PatBlt(dc, dx + dw, dy, c.right - dx - dw, dh, BLACKNESS);
    ReleaseDC(w, dc);
}

/* ---- settings: kotor.ini beside the program -------------------------------------- */

static const char k_ini_defaults[] =
    "; KotOR recomp settings (F10 in the game changes them). The command line wins.\r\n"
    "[kotor]\r\n"
    "; 1: a wide window shows more to the sides; 0: the 4:3 picture, with bars\r\n"
    "widescreen=1\r\n"
    "; the height the menus and the HUD are laid out for: 600 as large as at 800x600, 768 or 960 smaller\r\n"
    "interface_lines=600\r\n"
    "; frames a second at most, 0: no limit. Above 60 a fight can leave the player unable to move\r\n"
    "frame_cap=60\r\n"
    "; 1: grass with any driver; 0: as the original, none where the driver has no vertex programs\r\n"
    "grass=1\r\n"
    "; 1: borderless fullscreen (F11 and Alt+Enter switch)\r\n"
    "fullscreen=0\r\n"
    "\r\n"
    "; The gamepad's buttons: a key's name (A-Z, 0-9, F1-F10, SPACE, TAB, ESCAPE, ENTER, ...) or CLICK.\r\n"
    "; Take the ; off a line to use it. In menus the D-pad moves between buttons whatever it is here.\r\n"
    "[pad]\r\n"
    ";A=CLICK\r\n;B=ESCAPE\r\n;X=R\r\n;Y=SPACE\r\n;LB=Q\r\n;RB=E\r\n"
    ";LEFT=1\r\n;UP=2\r\n;RIGHT=3\r\n;DOWN=4\r\n;BACK=TAB\r\n;START=ESCAPE\r\n";

enum { ID_WIDESCREEN = 1, ID_LINES, ID_CAP = ID_LINES + 3 };      /* ID_LINES + n, ID_CAP + n */
static const struct { int lines; const char* name; } k_lines[] = {
    { 600, "Interface: as at 800x600" }, { 768, "Interface: as at 1024x768" }, { 960, "Interface: as at 1280x960" } };

static const int k_caps[] = { 60, 120, 0 };

static void title_menu(void* menu) {
    AppendMenuA((HMENU)menu, MF_STRING | (g_widescreen ? MF_CHECKED : 0), ID_WIDESCREEN, "Widescreen");
    for (int i = 0; i < 3; i++)
        AppendMenuA((HMENU)menu, MF_STRING | (g_lines == k_lines[i].lines ? MF_CHECKED : 0), ID_LINES + i, k_lines[i].name);
    for (int i = 0; i < 3; i++)
        AppendMenuA((HMENU)menu, MF_STRING | (g_cap == k_caps[i] ? MF_CHECKED : 0), ID_CAP + i,
                    i == 0 ? "Frames a second: 60" : i == 1 ? "Frames a second: 120" : "Frames a second: no limit");
}

static void title_command(int id) {
    if (id == ID_WIDESCREEN) present_ini_set_int(SECTION, "widescreen", g_widescreen ^= 1);
    else if (id >= ID_LINES && id < ID_LINES + 3) present_ini_set_int(SECTION, "interface_lines", g_lines = k_lines[id - ID_LINES].lines);
    else if (id >= ID_CAP && id < ID_CAP + 3) present_ini_set_int(SECTION, "frame_cap", g_cap = k_caps[id - ID_CAP]);
}

/* --remote's `warp MODULE`: the console's command (0x0060AF50, cdecl), which
 * does nothing unless swkotor.ini has EnableCheats=1. On the game's thread. */
static char g_warp[32];
static volatile LONG g_warp_due;
void remaster_warp(const char* module) {
    strncpy(g_warp, module, sizeof g_warp - 1);
    InterlockedExchange(&g_warp_due, 1);
}

static void warp(void) {
    uint32_t arg = (uint32_t)(uintptr_t)g_warp, ecx = g_ecx;
    if (!InterlockedExchange(&g_warp_due, 0)) return;
    native32_call_guest(0x0060AF50u, 1, &arg);
    g_ecx = ecx;
}

/* --remote: the window another size, a line of the settings menu. */
void remaster_test(const char* what, int a, int b) {
    RECT r = { 0, 0, a, b };
    if (!strcmp(what, "menu")) { title_command(a); return; }
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos((HWND)present_window(), NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
}

static void title_mute(int on) { native32_session_mute(on); }

present_hooks present_title = {
    .name = "Star Wars: Knights of the Old Republic", .ini = "kotor.ini", .section = SECTION, .shape_w = 16, .shape_h = 9,
    .game_keys = PRESENT_KEY_F9 | PRESENT_KEY_F12,
    .menu = title_menu, .command = title_command, .mute = title_mute,
};

void remaster_settings(void) {
    const char* ini = present_ini();
    if (GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = fopen(ini, "wb");
        if (f) fwrite(k_ini_defaults, 1, sizeof k_ini_defaults - 1, f), fclose(f);
    }
    present_load_settings();
    g_widescreen = present_ini_int(SECTION, "widescreen", 1) != 0;
    g_lines = present_ini_int(SECTION, "interface_lines", 600);
    g_cap = present_ini_int(SECTION, "frame_cap", 60);
    g_grass = present_ini_int(SECTION, "grass", 1) != 0;
}

int remaster_arg(int argc, char** argv, int* i) {
    const char* a = argv[*i];
    if (!strcmp(a, "--classic")) g_remaster = 0;
    else if (!strcmp(a, "--gltrace")) g_trace = 1;
    else if (!strcmp(a, "--window") && *i + 1 < argc) return sscanf(argv[++*i], "%dx%d", &g_win_w, &g_win_h) == 2;
    else if (!strcmp(a, "--widescreen") && *i + 1 < argc) g_widescreen = atoi(argv[++*i]) != 0;
    else if (!strcmp(a, "--interface") && *i + 1 < argc) g_lines = atoi(argv[++*i]);
    else if (!strcmp(a, "--frame-cap") && *i + 1 < argc) g_cap = atoi(argv[++*i]);
    else return present_arg(argc, argv, i);
    return 1;
}

void remaster_help(void) {
    printf("  display: [--classic] [--window WxH] [--fullscreen | --windowed] [--widescreen 0|1] [--interface 600|768|960] [--frame-cap N]\n"
           "           --classic is the original display: its own 4:3 modes, no settings menu (F10)\n");
}

void remaster_init(int headless) {
    g_headless = headless;
    if (g_cap < 0) g_cap = 60;
    if (g_lines < 480 || g_lines > 1200) g_lines = 600;
    if (!g_remaster) return;
    present_dpi_aware();
    native32_cb_in = from_windows;
    native32_redirect("EnumDisplaySettingsA", (void*)host_EnumDisplaySettingsA);
    native32_redirect("ClientToScreen", (void*)host_ClientToScreen);
    native32_redirect("ScreenToClient", (void*)host_ScreenToClient);
    native32_redirect("SendMessageA", (void*)host_SendMessageA);
    native32_redirect("glViewport", (void*)host_glViewport);
    native32_redirect("glScissor", (void*)host_glScissor);
    native32_redirect("glGetIntegerv", (void*)host_glGetIntegerv);
    native32_redirect("glReadPixels", (void*)host_glReadPixels);
    native32_redirect("glCopyTexImage2D", (void*)host_glCopyTexImage2D);
    native32_redirect("glCopyTexSubImage2D", (void*)host_glCopyTexSubImage2D);
    native32_redirect("_BinkCopyToBuffer@28", (void*)host_BinkCopyToBuffer);
    native32_redirect("_BinkBufferBlit@12", (void*)host_BinkBufferBlit);
    printf("[remaster] %s: widescreen %s, interface for %d lines\n", present_ini(), g_widescreen ? "on" : "off", g_lines);
}
