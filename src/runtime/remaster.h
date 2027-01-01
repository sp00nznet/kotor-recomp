/* The remaster's display (remaster.c): any window, widescreen, the presenter.
 * --classic (and --original) leave every one of these a pass-through. */
#pragma once
#include <windows.h>

extern int g_remaster;                /* 0: --classic */

void remaster_settings(void);                          /* kotor.ini, before the command line */
int  remaster_arg(int argc, char** argv, int* i);      /* 1: argv[*i] was one of its options */
void remaster_help(void);
void remaster_init(int headless);                      /* before native32_bind */
void remaster_on_window(HWND w, const char* cls);      /* after the game's CreateWindowExA */
int  remaster_owns(HWND w);                            /* the presenter's window: not the game's to move or style */
void remaster_on_current(HDC dc);                      /* after a wglMakeCurrent */
void remaster_on_frame(HWND w);                        /* before each SwapBuffers */
void remaster_after_swap(void);
void remaster_to_client(POINT* p);                     /* the game's pixels (from the top) to the window's */
void remaster_from_client(POINT* p);                   /* and back */
/* A menu, a popup or a conversation, not the world. */
int remaster_in_menu(void);
void remaster_test(const char* what, int a, int b);    /* --remote's `size W H` and `menu N` */
void remaster_warp(const char* module);

