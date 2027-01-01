# Changelog

All notable changes to this project. Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/);
versions follow [SemVer](https://semver.org/).

## [Unreleased]

The remaster: on by default, `--classic` turns it off ([docs/remaster.md](docs/remaster.md)). To get it,
update as described for 0.1.1: the game is lifted and built again.

### Added
- Any window size and shape: the 3D view is Hor+ (as high as in 4:3, wider), drawn at the window's resolution; the
  interface, the conversations' picture and the save pictures are laid out for it and nothing is stretched.
- F11 or Alt+Enter for borderless fullscreen, F10 for a settings menu, and `kotor.ini` for both. The window can be
  resized while the game runs.
- Movies play in the window, in their own shape, without a change of display mode.
- The gamepad goes through menus, messages, containers and replies without a mouse, and `[pad]` in `kotor.ini`
  gives its buttons other keys.
- A limit of 60 frames a second, which can be changed or taken off: above it a fight can leave the player unable to move.
- `--remote FILE` plays a run step by step, and `tools/conformance.py --classic` checks the original display.

### Fixed
- The desktop no longer turns black when the first movies end: the game painted its backdrop on the screen itself.
- Losing the focus while the game starts no longer minimizes it for good.
- Grass on Dantooine where the driver has no vertex programs.
- Minimizing the game or switching to another window during the opening crawl no longer leaves the level standing still
  for good. The original game does this too, and `--classic` keeps it. The crawl starts again on return; Esc skips it.
- The pictures `--remote`'s `shot` writes are opaque; they kept what the game left in the alpha.

### Changed
- The game's own code runs faster: indirect calls and floating-point code cost less. Needs the pcrecomp with
  `native32_cached_lookup`.

## [0.1.1] - 2027-01-01

To update from 0.1.0, run the new installer and choose **Update to this version**. Without the
installer, update this folder and pcrecomp, then run `Setup.cmd -Force`: without `-Force` it keeps the
old build. It stops and says so if pcrecomp is too old.

### Added
- The log names the extensions the game looks for and the driver does not have, and a GL error
  pending at frame 60: what two machines need to compare when one draws a menu without buttons (#3).
- `--mute`, and `PCRECOMP_MUTE=1` or `0` in the environment, which wins over the command line.

### Changed
- The conformance baseline is for current pcrecomp, which finds 3,700 more functions in the game.
- Sound is on. Runs were muted unless `--sound` was given; now only `--headless` runs are, and `--mute`.

### Fixed
- A crash seconds after the main menu appears, when Windows has no mouse (none attached, or a run
  started over ssh). DirectInput refuses to open one, the game drops its whole input object and then
  polls the mouse through null (`0x005E3FAA`); the shipping code does the same. It now gets a mouse
  that never moves. Clicks come from window messages and the gamepad, and still work.
- A crash while the first area loads, on a driver that holds to WGL's rule of one pixel format per
  context (Mesa does; the shipping code crashes there too). The game's pbuffers have another format
  than its window; they are now made in the window's when the driver refuses. A context switch that
  still fails is logged and leaves the old context in place, not none.
- A muted run left the game muted: Windows remembers a mute per program, and `--sound` did not clear
  it. A run with sound now does, and leaves the volume alone. Reported by @Firestorm808 (#7).
- `wglGetProcAddress` answers of 1, 2, 3 and -1, which some drivers give for "no such function",
  reach the game as null. Reported by @Firestorm808 (#4).
- A missing `dinput8.dll`, `mss32.dll` or `binkw32.dll` export ends the run with its name, not with
  a call to address 0. Reported by @Firestorm808 (#5).
- Out of memory while starting a thread or binding the imports ends the run saying so (pcrecomp).
  Reported by @Firestorm808 (#6).

## [0.1.0] - 2026-10-24

### Added
- An installer: [recomp-launcher](https://github.com/sp00nznet/recomp-launcher) with
  `launcher/launcher.json`, built by `.github/workflows/installer.yml` on every push to main
  and attached to `v*` releases. `tools/setup.ps1` takes `-Yes` (answer yes to every install
  question) and `-GameDir` (`-Game` still works), and does not wait for Enter under the launcher.
- `tools/conformance.py` keeps the run's whole output in `work\conformance.log`.
- Saves from headless runs (and `--private-ini` runs) go to `work\saves\`, never into the
  install: every file call the game makes with a `saves\` path is redirected. They are kept
  between runs, so a test can quicksave once and later runs can load it.
- Repeating script times: `--key 1@a60..330/6` presses 1 every 6 s from 60 s to 330 s, and the
  same for `--click`. The script holds up to 1024 events.
- Headless runs tell the game's window it is active and focused (`WM_ACTIVATEAPP`, `WM_SETFOCUS`),
  as Windows would tell a shown, focused window; the game keys its world input off them.
- An `ExitProcess` shim prints the code and closes the recording when the game ends itself.
- Gamepad support (XInput), which KotOR on PC never had. The left stick moves and strafes,
  the triggers turn the camera, the right stick moves the cursor, and A clicks. B and Start send
  Escape; X, Y, LB, RB, the D-pad and Back send R, Space, Q, E, 1-4 and Tab: the game's own
  default keys (`keymap.2da`). It is on when the window is shown and off for `--headless`
  unless `--gamepad`. `docs/gamepad.md`; `kotor.exe --selftest-input` checks the mapping.
- Scripted keys: `--key NAME@s[:hold_ms]`. The keyboard device's `GetDeviceData` is hooked,
  so injected keys reach the game even with its window hidden or unfocused, where DirectInput
  gives it none. Times may be `a<seconds>`, counted from the first frame after an area loads.
- `tools/keymap.py`: the game's key bindings, read from `keymap.2da` in your install.
- A scripted new game reaches the Endar Spire. It runs character generation (Scoundrel, Quick
  Character, portrait, random name, Play), the area load and the opening conversation, all in
  lifted code. The conformance harness runs it: 11/11 milestones.
- `--click x,y@s`: a move, press and release posted to the game's window, timed from the main
  menu (its music opening), not from process start.
- Milestone lines for the game's own media and area loads: Bink movies, Miles streams, module
  archives, and the first frame after a module opens. Documented in `docs/testing.md`.
- The recompiled game boots through the intro movies to the main menu (6/6 boot milestones).
- `--original`: the unwrapped exe's own machine code under the same host and shims, the
  reference a lifted run is compared against (oracle.c, from Red Alert 2's host).
- `--headless --record out.mp4`: frames read back from the GL back buffer and piped to
  ffmpeg, so a run shows what it drew with no display.

### Fixed
- With a shown window, the game froze at startup ("not responding") in the lifted run, and
  `--original` could hang the same way. KotOR creates a window on a second thread (`0x004053E0`)
  while its main thread waits in a `Sleep` loop (`0x00405E50`). Creating a shown window sends the
  main thread's windows messages and waits for the answer, but the host's `CreateWindowExA` shim
  held the machine lock through the call, so the main thread, back from `Sleep`, waited for the
  lock and never answered. The window shims (`CreateWindowExA`, `ShowWindow`, `SetWindowPos`,
  `SetWindowLongA`, `MessageBoxA`) now let go of the lock while Windows runs them.
- Trask's footlocker conversation is answered: "1. Okay." ends it, and Trask repeats the
  hint every 20 s, in the lifted run as in the shipping code. The earlier stall was most likely input
  lost to the activation loop below. The scripted popup OK clicks repeat, for slow runs.
- Headless runs put a black, topmost area on the player's desktop. KotOR's cinematic
  backdrop (`0x00401B37`) creates its window from a class it never registers, so creation
  fails, and then paints `GetDC(NULL)` (the whole screen) black, 1600x1200 from the
  top-left. The game's `SetWindowPos` also raised and activated the hidden window.
  Headless now refuses the screen DC and never shows, raises or activates a window, and
  the game no longer moves the real cursor.
- Headless input no longer depends on the desktop. Activation was posted to every new game
  window; the game answers it by resetting its display, which makes a new window, so at the
  main menu it looped about once a second and clicks landed on windows about to go. It is
  posted once. The shipping code (`--original`) now takes the scripted New Game click every
  time (8 of 8, hidden), where before it took it only when Windows let its window take the
  foreground.
- The script's clock starts at the first frame after the menu music opens, not at the
  music: under `--original` the music opens over 12 s before anything is drawn, and clicks
  went to no window.
- The LICENSE note on what the MIT grant doesn't cover named the wrong game. It now names
  KotOR and says `game\` is a junction to the install, not a copy.
- Long recorded runs no longer die at their watchdog with `0xC0000409` and no report. The
  watchdog closed the ffmpeg pipe from its own thread while the render thread was writing to it,
  and the C runtime failed fast. The pipe is now locked, and a closed recording stays closed.
- `TerminateProcess` on the game's own process is logged with its caller, like `ExitProcess`.
- Test runs no longer change the player's settings. KotOR rewrites `swkotor.ini` by itself, and
  scripted runs had left it with `Sound Init=0`, `EAX=0` and the movies marked as seen. Headless
  runs (and `--private-ini`) now read and write `work\swkotor.ini`, a fresh copy of the game's
  taken at the start of every run, so tests also start from the same settings.
- `--record` starts at the main menu. It used to fix its frame size on a 640x480 intro movie
  and crop everything after it.
- Injected keys reach the game in the area as well as in the menus. The game creates a second
  keyboard device when an area loads; keys now go to whichever keyboard device reads next.
- A machine with no audio device runs (silent by construction) instead of stopping because the
  mute could not be applied. Any other mute failure still stops the run.
- `wglSwapIntervalEXT` gets a no-op stand-in when the driver has none. The game calls it unchecked
  (0x0044E381), so under Windows' generic OpenGL 1.1 it called address 0. The host prints the GL
  vendor, renderer and version when the game's context becomes current.
- `--record` started on every frame check again after 24.8 days of Windows uptime: the frame
  pacing compared a signed `GetTickCount()` against 0.
- `kotor.exe` links the C runtime statically; a machine with no 32-bit VC++ redistributable
  could not start it (STATUS_DLL_NOT_FOUND).
- The script VM no longer corrupts esi on its first engine command. The command table is filled
  by 7 KB of straight-line code that disasm32 cut at 4 KB, so 142 command functions were missing
  from the catalog and their dispatches came back without popping their arguments. Fixed in
  disasm32 (pcrecomp #50); the catalog is now 29,548 functions.
- DirectInput is created. `DirectInput8Create` refuses an HINSTANCE Windows didn't load, and
  the game passes the guest image's base. With no input object, its input manager read through
  null at 0x005E2F93 and 0x005E4053, in both the lift and the original. The host's instance
  stands in for it.
- The watchdog flushes stdout, so the milestone lines a killed run printed reach the harness.
- Survey of the Steam build (`docs/RECON.md`). It covers `swkotor.exe` 1.03, its SteamStub
  2.x wrapper layer by layer, the game data, the community material and the licence of each
  item, and the engine-level fix list.
- The Steam wrapper comes off with pcrecomp's `tools/drm/steamstub.py`, added for this game
  (pcrecomp #46): statically, with no Steam, in under a second.
- Pipeline: `run_lift.py` (lift32 over the `disasm32` catalog, with vtable-scan seeds since
  KotOR has no RTTI), `CMakeLists.txt` and `build.cmd` for the 32-bit native32 host, and
  `Setup.cmd` / `tools/setup.ps1` (Quick start: links the install as `game\`, unwraps,
  catalogs, lifts, builds).
- Host (`src/runtime/host.c`):
  - Muted by default (the process audio session), and the run stops if muting fails.
  - `--headless`.
  - `ChangeDisplaySettingsA` and `SetDeviceGammaRamp` answered without touching the
    real displays.
  - Milestone lines, fault report, watchdog.
- Needs pcrecomp #48 and #49 (native32): the bridge kept clobbering clang-cl's base register,
  and it lost the guest's last error, which hung the resource scan.
- Conformance harness (`tools/conformance.py`, `conformance.json`): boot milestones and
  lift health, failing on regression.

### Known issues
- Built with MSVC 19.51 (Visual Studio 2026) at `/O2`, the main menu shows no buttons, and
  more may be wrong in game (#1). The cause is a compiler miscompile of pcrecomp's sign-flag
  tests; the fix is pcrecomp #127. Visual Studio 2022 (MSVC 19.44) builds correctly.
- `--original` hung on entering the Endar Spire's escape pod; unconfirmed since the startup
  deadlock fix.
