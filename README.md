# SolveSpace for RISC OS

[SolveSpace](https://solvespace.com/) is a parametric 2D and 3D CAD program.
This is a port to the RISC OS desktop, with a native Wimp interface, built
with [riscos-crossdev](https://github.com/adyoull/riscos-crossdev) and drawn
with OpenGL ES 2 through [riscos-mesa](https://github.com/adyoull/riscos-mesa).
RISC3D decides at run time whether that is the GPU or software.

**State: test build 4 (28 Nov 2026). It runs on a Raspberry Pi 4 under RISC OS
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
The program is static, about 33 MB, most of it Mesa: the software renderer
and the Pi 4 GPU driver (`libMesaGPU`). `-DRISCOS_NO_GPU=ON` leaves the GPU
driver out (about 15 MB less; software only on a Pi 4 under native RISC OS).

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
- The icon is a scaled-down line drawing and is hard to see on the icon bar.

## Known gaps

- Saved files keep the filetype UnixLib gives them; there is no SolveSpace
  filetype, so files don't open by double-click.
- No tooltips, full screen, 3D mouse support or command-line interface.
- A save into another application (rather than a directory display) is
  refused.
- Menu titles are cut at 12 characters.

## Licences

SolveSpace is GPL v3 or later (`COPYING.txt` in its source). The port's own
files are MIT (`LICENSE`). The packaged application carries the licences of
everything linked into it in its `Licences` directory.
