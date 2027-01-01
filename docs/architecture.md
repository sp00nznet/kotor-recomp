# Architecture

Three parts, two languages, one process at run time.

```
Steam install ──(junction)── game\           read in place: chitin.key, BIFs, modules, swkotor.ini
       │
       └─ swkotor.exe ──steamstub.py──► work\swkotor.exe ──vtable_scan + disasm32──► work\functions.json
                                                                                         │
                                                                     run_lift.py (lift32)│
                                                                                         ▼
                                                                         src\recomp\gen\*.c (gitignored)
                                                                                         │
                                       src\runtime\host.c + pcrecomp runtime/native32 ───┤ build.cmd (MSVC x86)
                                                                                         ▼
                                                                                 build\kotor.exe
```

## The pipeline (Python, pcrecomp)

- **`tools/drm/steamstub.py`** removes SteamStub 2.x without running anything.
  KotOR's Steam exe AES-encrypts its whole `.text`; the key is in the file
  (docs/RECON.md has the layers).
- **`tools/cpp/vtable_scan.py`** finds the vtables. KotOR has no RTTI, and a
  method reached only through a vtable is named by no `call`, so its slots seed
  the catalog.
- **`tools/disasm/disasm32.py`** catalogs the functions. No IDA or Ghidra is
  involved; Lane's Ghidra project for the GOG exe is a reference to score
  against, not an input (it has no licence).
- **`run_lift.py`** lifts the catalog with `lift32` into chunked C files plus a
  dispatch table. It is the same driver as Red Alert 2's and The Movies'.

## The host (C, 32-bit)

`build\kotor.exe` is a 32-bit process linked at 0x60000000, so the guest image
maps 1:1 at its own base, 0x00400000. pcrecomp's `native32` binds the guest's
IAT to the real DLLs: OpenGL, Miles (`mss32.dll` from the game folder), Bink,
DirectInput. A native call copies the guest's argument slots to the host stack
and measures the purge, so no per-import table is needed. Windows calling back
into the game (the window procedure, threads) faults on the non-executable
guest code and is redirected into the lifted body.

`src/runtime/host.c` holds only what is specific to KotOR:

- **The module is the guest, not the host**: `GetModuleHandleA(NULL)`,
  `GetModuleFileNameA` and `GetCommandLineA` answer for `game\swkotor.exe`.
- **Nothing outside the window.** `ChangeDisplaySettingsA` changes the primary
  display, not the one the window is on. It knocked an offstage virtual monitor
  out mid-recording and would resize a real screen. `SetDeviceGammaRamp`
  changes a real monitor's gamma and survives a crash. Both are answered
  "done" without doing anything unless `--modeswitch` / `--gamma` is given.
- **Sound is the process's audio session.** `--mute`, and `--headless` without `--sound`,
  mute it before the game starts, which covers Miles, Bink and anything else. If muting
  fails the run stops (fail closed). Windows remembers a mute per program, so a run with
  sound clears it, and leaves the volume alone. `PCRECOMP_MUTE=1` in the environment mutes
  every run, `PCRECOMP_MUTE=0` none.
- **Pbuffers the context accepts.** The game renders effects into pbuffers of a single-buffered
  pixel format with its double-buffered window's context. WGL only promises one format per
  context: it worked on NVIDIA's driver, but Mesa refuses, which left the thread with no context.
  A refused pbuffer is made again in the window's format. A `wglMakeCurrent` that still fails is
  logged and the old context stays current.
- **A PC without a mouse** gets a DirectInput one that never moves; the game crashes without.
- **The player's files stay theirs.** KotOR rewrites `swkotor.ini` by itself and writes saves
  beside itself. Headless runs (and `--private-ini`) redirect both. The ini goes to
  `work\swkotor.ini`, a fresh copy made at the start of each run, so a test never changes the
  player's settings and always starts from the same ones. Any `saves\` path goes to `work\saves\`,
  kept between runs. The redirect covers every file call the game imports that takes a path
  (`CreateFileA`, `FindFirstFileA`, `CreateDirectoryA`, `DeleteFileA`, `MoveFileA`, `CopyFileA`,
  the attribute calls).
- **Headless.** `--headless` keeps the window hidden and prints message boxes. Nothing may
  reach the player's screen: the game's `ShowWindow`, `SetWindowPos` (which raises it
  topmost and activates it) and `SetWindowLongA` (`WS_VISIBLE`, `WS_EX_TOPMOST`) can move and
  size the window but never show, raise or activate it. `GetDC(NULL)` fails, because the
  cinematic backdrop paints the screen through it (below). `SetCursorPos` posts the move a
  shown window would get instead of moving the real cursor. Each frame checks the window is
  still hidden and hides it if not, logging that it had to.
  OpenGL still renders into the hidden window, and `--record out.mp4` reads each frame
  back with `glReadPixels` before the swap (30 fps, the first frame's size) and pipes it
  to ffmpeg.
- **DirectInput gets a real HINSTANCE.** The game passes `GetModuleHandleA(NULL)`, which
  is the guest image here. `DirectInput8Create` refuses a module Windows didn't load,
  and the game then crashed in its input manager, the lift and the original alike.
- **`--original`** (`oracle.c`) runs the unwrapped exe's own code, natively, under the
  same shims. When the lift and the original fail the same way, the cause is the host
  or the environment, not the lift. That's how the DirectInput problem was found.
- **Input** (`input.c`). The game takes the mouse from window messages and the keyboard
  from a buffered DirectInput device. Clicks are posted to the window it renders into (taken
  from the `SwapBuffers` DC). Keys are appended to what the keyboard device's hooked
  `GetDeviceData` returns, so both reach the game with the window hidden. Scripts (`--click`,
  `--key`) and the gamepad ([gamepad.md](gamepad.md)) both go through this. A script's clock
  starts when the main menu music opens, or, for `a`-times, at the first frame after an area
  loads, because load times vary with machine load. [testing.md](testing.md) has the
  new-game script.
- **Reports.** Fault reports, a watchdog, and a not-lifted stub that names the
  next function to lift.
