# SolveSpace for RISC OS

[SolveSpace](https://solvespace.com/) is a parametric 2D and 3D CAD program.
This is a port to the RISC OS desktop, with a native Wimp interface, built
with [riscos-crossdev](https://github.com/adyoull/riscos-crossdev) and drawn
with OpenGL ES 2 through [riscos-mesa](https://github.com/adyoull/riscos-mesa).
RISC3D decides at run time whether that is the GPU or software.

**State: test build 5 (28 Nov 2026). It runs on a Raspberry Pi 4 under RISC OS
5 with RISC3D's V3DRender driver (the GPU):** drawing, the menus, shortcuts,
the message and save boxes, saving a /slvs file and exporting an STL were
all checked there, driven remotely. See "Tested on the Pi" below.

## User guide

`docs/guide/index.html` is the user's guide, with pictures (also `SolveSpace-User-Guide.zip` on the release page).

## Screenshots

On a Raspberry Pi 4 (RISC OS 5, RISC3D with V3DRender):

![A block with a hole, extruded and rotated](docs/screenshots/solvespace-part.png)

![The main menu, with File > Slice...](docs/screenshots/solvespace-file-menu.png)

![After File > Slice: CuraSlice and its Printer settings over SolveSpace](docs/screenshots/solvespace-with-curaslice.png)

## What the port is

- `patches/solvespace-riscos.patch`: the changes to SolveSpace's own files.
  - The build files get a RISC OS branch: zlib from the devkit, libpng and
    FreeType built in-tree, EGL, OSMesa and the GPU library to link.
  - `gl3shader.h`: RISC OS uses the OpenGL ES 2 renderer (as Windows and the
    web build do).
  - `platform.cpp`: resources are read from `<SolveSpace$Dir>.res`.
  - `platformbase.cpp`: the temporary arena is built on `malloc`. mimalloc,
    which SolveSpace uses elsewhere, isn't built for RISC OS.
- `src/guiriscos.cpp`: the Wimp platform layer (windows, menus, the editor
  overlay, message and file dialogues, timers, settings). Its opening
  comment describes how each part maps on to the desktop.
- `src/riscos_compat.h`: a declaration UnixLib lacks (`fabsl`, for Eigen).
- `app/`: `!Run`, `!Boot`, `!Help` and the icon. `!Help` is the user's guide.
- `build.sh`, `package.sh`: fetch SolveSpace at the commit in `UPSTREAM`,
  patch, build, check and package.
- `tests/host/`: the Linux test build.

## Building

    . $RCD_DIR/env.sh                 # riscos-crossdev v1.14, devkit 20.3.5-24
    ./build.sh                        # -> dist/SolveSpace-<VERSION>.zip

It needs Eigen 3's headers (`EIGEN_DIR`, default `/usr/include/eigen3`).
From test 5 the program is "mixed" (riscos-crossdev's `docs/MIXED.md`):
UnixLib and libstdc++ are linked in, and libEGL, libOSMesa and libMesaGPU
are loaded from `!MesaLibs` through `!SharedLibs`. It is a 6.4 MB ELF file
(`!SolveSpace.solvespace`), and users need `!SharedLibs` and `!MesaLibs`
(20.3.5-24 or later) in `!Boot.Resources`.

`MIXED=0 ./build.sh` makes the static program of tests 1 to 4 instead: an
Absolute file of about 33 MB with Mesa inside, which needs neither
(`app/Run-static,feb` is its `!Run`). There, `-DRISCOS_NO_GPU=ON` leaves the
GPU driver out (about 15 MB less; software only on a Pi 4 under native
RISC OS).

## How it behaves on the desktop

`app/!SolveSpace/!Help,fff` has the full list. In short: Select is the left
button; a Menu click opens the main menu and a Menu drag rotates the view;
Adjust pans and opens SolveSpace's context menu; values are typed in a small
box opened as a menu; saving uses a save box with a file icon to drag.

## Tested on the Pi (27 Nov 2026, 1920x1200, V3DRender)

- Starts in about 7 s; both windows draw; the task uses about 84 MB.
- A line and a rectangle drawn with S / R and clicks; the toolbar; hover.
- The main menu from a Menu click, with its submenus and shortcuts.
- Shift+X (extrude), Tab, Escape, Ctrl+Q.
- The message window (a long error) and the Wimp's error box ("save
  changes?" with Cancel, Don't Save, Save).
- The save box: a typed full name saved `test1/slvs`; File > Export Triangle
  Mesh wrote `box/stl` (684 bytes, 12 triangles), which CuraEngine then sliced.

Found there and fixed in tests 2 and 3: the first frame was black until the
pointer moved (now a few frames are drawn after opening); the part of a
window a dialogue had covered could stay black (a redraw request now also
draws a new frame); the caret wasn't given back after a dialogue; Shift and
Ctrl shortcuts needed the keyboard scan to agree (now taken from the key code).

## Test 4: File > Slice (27 Nov 2026, on the Pi)

`Command::SLICE` (RISC OS only, after Export Surfaces in the File menu)
writes the active group's mesh to `<Wimp$ScrapDir>.SolveSpace.<name>/stl`
and broadcasts `Message_DataOpen` for it. If the message comes back
unclaimed, `Run <CuraSlice$Dir>.!Run <file>` is started; with no
`CuraSlice$Dir` an error box says where to look. (`!CuraSlice` is the
riscos-curaengine port.)

On the Pi: the menu entry; a box drawn and extruded was exported (684
bytes, typed &A58) and CuraSlice started with it as its model; chosen
again with CuraSlice running, CuraSlice took it, and sliced it. The first
try did nothing: the unclaimed message only comes back to a task that
lists `Message_DataOpen` at `Wimp_Initialise`. Not tried: the error box
when CuraSlice hasn't been seen, an empty mesh, a saved file's name.

## Test 5: mixed, tool tips, typing, the icon (28 Nov 2026, on the Pi)

- **Mixed program** (above). On the Pi with !MesaLibs 20.3.5-25: starts and
  draws; the task takes about 53 MB (the static one about 90 MB).
- **Tool tips:** a small window under the pointer after about half a second
  on a toolbar button or a Property Browser button. Seen on the Pi.
- **Typing replaces the old value** in the editor box and the save box's
  name (there the directory stays). The Wimp puts typed characters into a
  writable icon without telling the task, so the field is watched until its
  first change. On the Pi: 45 typed over 60.00 gave 45.00; Left then 1 gave
  45.01; `t5ext` typed over `...CAD.untitled/slvs` saved `...CAD.t5ext/slvs`.
- **A typed save name without an extension** now gets one: the dot in a
  disc name ("ePic.$") was being taken for an extension.
- **The icon** is redrawn with solid pixels on a white tile.
- **Frames on the GPU:** riscos-mesa 20.3.5-25 shows each frame one swap
  late (overlapped frames), so after a single change the toolbar highlight
  was a button behind. With RISC3D loaded SolveSpace now draws each changed
  frame twice. Seen fixed on the Pi. riscos-mesa has been asked for a way
  for such a program to show its last frame.

## Not yet tested

- Adjust (pan, context menu) and the wheel on the Pi (they work in the
  Linux test). Menu-drag rotation and the editor box for dimensions were
  seen working on the Pi on 28 Nov 2026 (the user guide's pictures).
- The property browser's scroll bar on the Pi.
- Dragging the save box's file icon to a directory display; the Open box;
  dropping a /slvs file on a window.
- Help > Language.
- Software rendering (`RISC3D$Disable`), RISC OS on Linux, EX0 EY0 modes on
  real hardware, large models.
- Typing in the Open box; the save box's kind-of-file line after typing.
- The mixed program with !MesaLibs 20.3.5-24, and on a machine without
  !MesaLibs (the error box).

## Known gaps

- Saved files keep the filetype UnixLib gives them; there is no SolveSpace
  filetype, so files don't open by double-click.
- No full screen, 3D mouse support or command-line interface.
- A save into another application (rather than a directory display) is
  refused.
- Menu titles are cut at 12 characters.

## Licences

SolveSpace is GPL v3 or later (`COPYING.txt` in its source). The port's own
files are MIT (`LICENSE`). The packaged application carries the licences of
everything linked into it in its `Licences` directory.
