# The remaster

What the port adds to the picture and the controls of the 2003 game. It is on by default and kept
to what does not change the game: the same view height, the same menus and the same rules.
`--classic` turns all of it off and gives the original display: its five 4:3 modes, 640x480 movies,
no limit on frames.

Everything here is code of this project, in `src/runtime/remaster.c`. No game file is changed, and
nothing comes from a patched exe or a widescreen mod.

## What it does

- **Any window size and shape.** The 3D view is Hor+: a wide window shows more to the sides and
  exactly as much up and down as 4:3. It is drawn at the window's own resolution.
- **The interface keeps its size and shape.** Menus are centred, the map, the portraits, the icons and
  the action bar sit in the window's corners, and nothing is stretched. The picture
  of a conversation is widened too, with room for the replies.
- **Movies** play inside the window, in their own shape, without a change of display mode.
- **Windowed, borderless fullscreen, resizing while it runs.** The window remembers its place.
- **Save pictures** are the middle 4:3 of the view, as the load screen shows them.
- **The glow** and the other screen effects cover the whole picture at any size.
- **A frame limit of 60.** Without one a fast card leaves the player unable to move after a fight.
- **Grass** grows on Dantooine with any driver. The original draws none, or streaks, where the driver has no
  vertex programs (`GL_ARB_vertex_program`); most have them.
- **Menus by gamepad** ([gamepad.md](gamepad.md)).

## Keys

| Key | |
|---|---|
| F11, Alt+Enter | borderless fullscreen and back |
| F10 | settings: fullscreen, mute, widescreen, the interface's size, the frame limit |

The game's own options stay where they are. Its list of resolutions no longer matters: the window
decides.

## Settings

`kotor.ini`, written beside the program on the first start. The command line wins over it.

| `[kotor]` | Default | Command line | |
|---|---|---|---|
| `widescreen` | 1 | `--widescreen 0` | 0: the 4:3 picture, with bars beside it |
| `interface_lines` | 600 | `--interface 768` | the height the interface is laid out for: 600, 768 or 960. 600 is as large as at 800x600; more makes it smaller |
| `frame_cap` | 60 | `--frame-cap 120` | frames a second at most; 0: no limit |
| `grass` | 1 | | 0: as the original, without grass where the driver has no vertex programs |
| `fullscreen` | 0 | `--fullscreen`, `--windowed` | borderless, the size of the screen |

`[pad]` gives the gamepad's buttons other keys. `--window 1920x1080` sets the size of the window.

With `interface_lines` at 960 the game's menus are small in the middle of the screen. That is what
the original does at 1280x960: it has no larger ones.

## How

The engine lays out everything in the pixels of its display mode, and decides what is in view and what
the mouse is on from the same numbers. So it is told of a mode of the window's shape,
about 600 lines high (1066x600 for 16:9), and only the last step is changed: where OpenGL puts that
mode's pixels in the window. The top of `remaster.c` has the details. When the window changes its shape
the engine changes its mode, by its own function for that. It waits until an open menu is closed or a
conversation has ended, and the picture is scaled until then.

The game's rules are not touched, and its clock does not depend on the frame rate.
