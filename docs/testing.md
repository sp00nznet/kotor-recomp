# Testing

`tools/conformance.py` runs `kotor.exe --headless --run` (muted, hidden window) with a fixed
click script, and scores the run by the lines the host prints. It fails if any of these get
worse than `conformance.json`: the milestone count, lift errors, functions with no
terminator, or unresolvable tail-dispatch labels.

```
py -3 tools\conformance.py                          # build\kotor.exe, 330 s
py -3 tools\conformance.py --classic                # the original display; both must pass
py -3 tools\conformance.py --host D:\kotor.exe --seconds 300 --update
```

```
boot milestones: 11/11  (exit 4)
  [x] image mapped and imports bound
  [x] audio muted
  [x] entry point entered
  [x] window created
  [x] intro movies opened (LucasArts, BioWare, legal)
  [x] first frame presented
  [x] main menu music started
  [x] 1000 frames presented
  [x] Endar Spire module loaded
  [x] opening conversation started
  [x] in game: frames presented after the module loaded
  stopped: [watchdog] 330 s: in sub_0042B370, last native call (native), 1936342108 indirect calls, 7588 frames
lift: 33276 functions, 0 errors, 184 with no terminator, 0 unresolvable ITAIL labels
```

## Where the milestones come from

Each one is a line the host prints when the game does something it does on every start.

| Line | Printed by | What the game is doing |
|---|---|---|
| `[host] movie .\movies\legal.bik -> open` | `BinkOpen` shim | the third intro movie |
| `[host] stream \\N,1405913.mp3 -> open` | `AIL_open_stream` shim | the main menu's theme, a Miles stream out of an archive |
| `[host] module .\Modules\END_M01AA.rim -> open` | `CreateFileA` shim | the Endar Spire loading after Play |
| `[host] module .\lips\END_M01AA_loc.mod -> open` | `CreateFileA` shim | lip sync for the opening conversation (Trask) |
| `[host] frame N presented after a module load` | `SwapBuffers` shim | the first frame drawn after a module opened |

## The new-game script

Clicks are in client coordinates of the 800x600 window, top-left origin, the same as a
`--record` frame. Times are in seconds after the main menu appears: the host starts the clock
when the menu music opens, because the intro takes anywhere from 30 s to 90 s depending on
how busy the machine is. Each click is a move, then a press and a release 100 ms apart,
posted to the window the game renders into.

| `--click` | Screen | Button |
|---|---|---|
| `488,293@12` | main menu | New Game |
| `180,280@28` | Choose your class | Male Scoundrel (the first portrait) |
| `180,280@35`, `@42` | Choose your class | the same portrait again, to confirm |
| `536,186@50`, `@56` | Quick / Custom | Quick Character |
| `555,222@63` | Quick character steps | 1 Portrait |
| `264,485@75` | Portrait | OK |
| `555,252@88` | Quick character steps | 2 Name (the screen comes up with a random name) |
| `272,485@100` | Name | OK |
| `555,283@113`, `@133` | Quick character steps | 3 Play |

In its first seconds the menu can miss a click, and a slow machine can at any time. The next ones
then pick another class or stop at a menu, in the lifted run and `--original` alike. The repeated
clicks are harmless when the first one landed.

To find a button, record a run and pick the coordinates off a frame:

```
build\kotor.exe --run --headless --watchdog 120 --record out.mp4 --click 488,293@3
ffmpeg -i out.mp4 -vf "fps=1/3,scale=200:-1,tile=8x4" -frames:v 1 sheet.png
```

## Keys

A time can repeat: `--key 1@a60..330/6` presses 1 every 6 s from 60 s to 330 s, and
`--click 400,377@a63..333/12` clicks every 12 s.

`--key NAME@s[:hold_ms]` presses a key (100 ms unless a hold is given); names are A-Z, 0-9,
F1-F10, SPACE, ESC, TAB, ENTER, LSHIFT, LCTRL, DELETE and the arrows. A time written `a<s>`
counts from the first frame drawn after an area (`modules\*.rim`) loads, for keys meant for the
game rather than its menus. The keys reach the game through a hook on the DirectInput keyboard
device, so they work with the window hidden. The game's bindings are in `keymap.2da`:

```
py -3 tools\keymap.py game
```

`kotor.exe --selftest-input` checks the gamepad mapping and the `--key`/`--click` parser.

## In the game

Past Play, a script answers Trask with the dialogue keys and clears the tutorial popups.
These run on the area clock (`a` times), and the area takes 1-3 minutes to load on a
busy machine, so they are spaced generously:

```
--key 1@a60..700/6                    reply 1 to every line, every 6 s
--click 400,377@a250..310/10          OK on "The ACTIVE QUESTS screen..."
--click 400,315@a255..315/10          OK on "Journal Entry Added"
```

The OK clicks repeat because a slow lifted run can show a popup after a single click went
by. A click with no popup up lands in the room, and in both builds it did not get in the way.

That reaches Trask's footlocker tutorial (`docs/screenshots/in-game-hud.png` is the scene
just before it). Its "1. Okay." runs `k_pend_time01`, which ends the conversation and has Trask
repeat the hint 20 s later until the footlocker is opened. Both the lifted run and
`--original` answer it and loop that way, so a script ends with the conversation waiting on
its reply once the keys stop. Opening the footlocker is the next step to script.

A run can start from a quicksave instead (F4 in game saves to `work\saves`). Load Game is
at 485,323 on the main menu, and the load screen preselects the newest save with Load at
399,485:

```
--click 485,323@3 --click 399,485@8       load the quicksave; area times count from its load
```

In the footlocker room, `A` held 300 ms turns the camera about a tenth of a circle. `E`
(select next) picks the door first, and the first selection shows a tutorial popup whose OK
is at 400,351.

## Step by step: `--remote`

`--remote FILE` reads lines added to a text file while the game runs and does them one after the other, so a
run can be played by looking at each picture before the next step. Positions are in the
engine's pixels (1066x600 for a 16:9 window, 800x600 with `--classic`).

| Line | |
|---|---|
| `click X Y`, `rclick X Y`, `move X Y` | the mouse |
| `key NAME [ms]`, `pad NAME [ms]` | a key, a gamepad button (A, B, X, Y, LB, RB, LT, RT, UP, DOWN, LEFT, RIGHT, BACK, START) |
| `talk S` | gives reply 1 until the conversation is over, for S seconds at most |
| `wait MS` | |
| `shot FILE.bmp` | what the window shows |
| `size W H` | the window another size |
| `menu N` | a line of the settings menu |
| `profile S FILE` | where the drawing thread is, about 1000 times a second for S seconds: a count and an address (`build/kotor.map` names it) or the module and the import, after a line with frames and processor time |
| `warp MODULE` | the console's command, if `swkotor.ini` has `EnableCheats=1`: `danm14aa` is Dantooine's courtyard |

This way the Endar Spire has been played from the first room to the end of the fight on the bridge, with saves,
loads and a level-up, in a wide window. With `--classic` the first fight and the two last ones, from saves.

## Known gaps

- The Endar Spire after the bridge is not played by script yet, and no fight is scored by `conformance.py`.
