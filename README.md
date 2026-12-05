# SolveSpace for RISC OS

[SolveSpace](https://solvespace.com/) is a parametric 2D and 3D CAD program.
This is a port to the RISC OS desktop, with a native Wimp interface, built
with [riscos-crossdev](https://github.com/adyoull/riscos-crossdev) and drawn
with OpenGL ES 2 through [riscos-mesa](https://github.com/adyoull/riscos-mesa).
RISC3D decides at run time whether that is the GPU or software.

**State: test build 6 (30 Nov 2026). It runs on a Raspberry Pi 4 under RISC OS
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

## Test 6: linking STEP files (30 Nov to 5 Dec 2026)

A STEP file (from FreeCAD, say) can be linked into a sketch: dropped on the
drawing window, or through New Group > Link / Assemble. A dropped STL file is
linked too, instead of being refused.

- **`stepconv/`: StepConv**, a separate program built on OpenCASCADE 7.9.3
  (its STEP reader, shape healing and mesher; `stepconv/build.sh`,
  `patches/occt-riscos.patch`). It reads the file, converts every face to a
  rational Bezier patch of degree 3 or less trimmed by Bezier curves of
  degree 3 or less (which is what SolveSpace's own surfaces are), and writes
  them in a plain text form, with the corners, straight edges, circles, arcs
  and flat faces to dimension against, and a triangle mesh. `-s` writes a
  binary STL file instead (CuraSlice uses that).
- **`src/importstep.cpp`** reads that into a shell (`SShell`), entities and
  face entities for the linked group. The exact shell is used if it
  triangulates into a closed solid of the mesh's volume; otherwise the mesh
  is used and a message says so, once.
- **`guiriscos.cpp`** runs the converter with Wimp_StartTask (the desktop
  waits, hourglass on) and keeps the result in
  `<Wimp$ScrapDir>.SolveSpace.Step`, named by a hash of the file's name,
  size and date.
- **`srf/surface.cpp`** (in the patch): a triangle corner that is a point of
  a trim curve is put where the curve is, not where the surface is at its
  (u, v). Our own curves lie in their surfaces, so nothing changes for
  them; a linked curve can be a little off, and the mesh cracked there.
- **Colours:** the file's styled items are read with STEPConstruct_Styles
  (in the STEP toolkit; no XCAF needed), turned into a colour for each face,
  and carried through the conversion (NurbsConvert's ModifiedShape, face
  order through the degree reduction, the Bezier split's ReShape context).
  Each surface and each mesh triangle gets its colour. 51 of the 54 FreeCAD
  test files have colours; the other 3 have none in the file.
- OpenCASCADE is LGPL 2.1 with Open CASCADE's exception; StepConv is linked
  statically, and the tag, patch, `stepconv.cpp` and build script here are
  what is needed to relink it.

**Checked on Linux** (the converter built with the host's OpenCASCADE 7.6.3,
SolveSpace's side in the Linux test build, `tests/step/`): 9 made-up parts
(box, plate with a hole, cylinder, cones, sphere, torus, bracket, filleted
plate) and 54 STEP files exported by FreeCAD (from FreeCAD-library). All
converted; 60 of the 63 came in as exact surfaces (volumes within 2% of
OpenCASCADE's mesh), 3 as meshes. Cutting a block out of each exact one with
SolveSpace's own Boolean gave a closed solid for all 9 made-up parts and for
36 of the 51 FreeCAD ones; the other 15 need "force NURBS surfaces to
triangle mesh". One was linked in the whole program on the fake desktop.

**Checked under emulation:** StepConv built for ARM Linux with the same
OpenCASCADE 7.9.3 and the RISC OS build's flags, run on all 63 files under
riscos-crossdev's `qemu-arm-aligntrap` (a Cortex-A8 that faults unaligned
loads, as RISC OS does). All 63 ran to the end, and SolveSpace's side gave
the same answers as with the host's converter. Two differences between
OpenCASCADE 7.6 and 7.9 were found this way and are handled in
`stepconv.cpp` (7.9's NURBS conversion leaves a face that is already a
B-spline with no surface, and its Bezier conversion leaves single-span
B-splines as they are).

**Run on a Pi (30 Nov):** three files dropped on the drawing window
(bracket: exact, a few seconds; FreeCAD NEMA 17: exact with colours, 34 s the
first time, about 2 s after; FreeCAD sprocket: mesh, with the message, 35 s).

**Not checked on RISC OS:** error paths; adding to and cutting a linked part
by hand; saving and reopening a sketch that links one; anything below.

### Test 6c (1 Dec 2026): a real file from a user, and what it showed

`Griff6.step` (a user's part, 6 MB, written by FreeCAD 0.16 / OpenCASCADE 6.8) never
finished converting. Five things, all in `stepconv.cpp` unless said:

- **Surfaces of high degree one way only** (here degree 2 by 7 to 14: an arc
  of changing angle along a spline, 118 faces). The general degree reduction
  refits both ways, loses the arc, makes some ten times the patches, and at
  the old tolerance didn't finish. `ReduceOneWay` refits only the high way:
  each row of poles (times its weights, and the weights) is fitted with a
  C1 cubic, the cubics are put on common knots, and the surface rebuilt with
  the low way untouched. Checked against the original at 13 x 41 points
  before it is used. The edges' curves in the surface are moved over to the
  new surface (they are kept under the surface they belong to).
- **Tolerance of the refit:** a hundred-thousandth of the part's size, at
  most a micron (was a ten-millionth, at most 0.1 micron). At the old one
  the edges of this part came out in 12,800 pieces and one face in 1661
  failed to triangulate; the 61 other test files give the same answers with
  fewer curves.
- **Loose wires** (FreeCAD exports sketches along with solids): only the
  edges of faces are written. Before, an edge of no face made every such
  file fall back to the mesh ("surfaces don't join up in pairs").
- **Edges too short to see** (0.35 micron here): shorter than a
  hundred-thousandth of the part's size, an edge is left out and its two
  corners made one.
- **OpenCASCADE 7.9 only:** a face that was a B-spline already not only lost
  its surface in the NURBS conversion (known), its edges lost their curves
  in it as well. They are made again (`ShapeFix_Edge::FixAddPCurve`). Without
  this the Bezier split silently gave such a face only its first patch
  (SolveSpace's check then rejected the part: no wrong geometry got through).
- More than 6000 patches: the mesh is used.
- **`importstep.cpp`:** the chord tolerance while a part is read is a
  thousandth of its size (or the sketch's, if coarser). A new sketch's own
  tolerance is next to nothing, and checking this part at it took over
  280 s on the PC; now 12 s. (This will also have been most of the 23 s the
  NEMA 17 took on the Pi.)
- **Solids on top of one another:** the file has 21 solids, one for every
  step of the part's history (pad, six pockets, fillets, chamfers), because
  the whole FreeCAD document was exported; the first, a plain block, hides
  the finished part. The converter writes how many solids there are and how
  many are stacked (boxes sharing 80% of the larger, volumes within a factor
  of two: `T` line), and SolveSpace says so once, with what to do in
  FreeCAD. All of them are still linked, as FreeCAD itself does on import.

Griff6 now: converted in 8 s on the PC (7.6.3), 1661 patches, linked as exact
surfaces, colours kept; 20 s to link in the whole program the first time,
6 s after. Under emulation with 7.9.3: 180 s, exact. The test cut of it
fails (a block cut from 21 solids at once). 62 files in the set now: 60
exact, 46 clean cuts. **None of test 6c has run on RISC OS.**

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
- A linked STEP file: no names of an assembly's parts (it comes in as one
  part), and the desktop waits while it is converted.
- A save into another application (rather than a directory display) is
  refused.
- Menu titles are cut at 12 characters.

## Licences

SolveSpace is GPL v3 or later (`COPYING.txt` in its source). The port's own
files are MIT (`LICENSE`). The packaged application carries the licences of
everything linked into it in its `Licences` directory.

### Test 6d (5 Dec 2026): cutting linked parts, zoom to fit, CuraSlice's warning

- **Booleans on a linked STEP part** (`groupmesh.cpp`, `sketch.h`,
  `textscreens.cpp` in the patch; `importstep.cpp`). SolveSpace's exact
  Booleans go wrong on spline surfaces from other programs, and don't always
  say so (Griff6's finished part: `booleanFailed` 0, result with holes). In a
  sketch whose solid holds a STEP-linked part, each group's exact result is
  now checked (does it triangulate closed?); if it failed or isn't closed,
  the group is done again as meshes, `forceToMesh` is set and the group's
  page says why. Unticking the box by hand stops that for the group.
  For the mesh Boolean the part's triangles are the converter's
  (OpenCASCADE's, kept aside by `LinkStep`), not SolveSpace's own
  triangulation of the surfaces: with those the result had cracks (68 open
  edges on the test cut), with the converter's none.
- **Zoom to fit:** an arc or circle whose centre is more than a quarter of
  the part's size outside its box gets no entity (its centre point was
  being fitted too).
- **Stacked solids in CuraSlice:** StepConv's last status line is now
  `100 done SOLIDS STACKED`; CuraSlice (test 6) reads it and warns.
- The mesh-fallback message no longer says a cutting group needs the tick.

Checked on Linux: a sketch that links the finished Griff6 part and cuts a
hole through it (a circle on XY, extruded as a difference), opened in the
whole program: exact Boolean
rejected, mesh Boolean closed (0 open edges), hole visible, view fitted. The
check's cut on all 63 files: exact good for 46; of the other 15, the mesh
cut is closed for 12 and not for 3 (Griff6 as exported with its 21 stacked
solids, and two assemblies whose bodies touch).

**Run on a Pi 4, 5 Dec (test 6d):** a sketch that links the finished Griff6
part and cuts a hole through it opened in 22 s (conversion not cached): the
exact Boolean was rejected, the mesh one used, the note shown on the
group's page; unticking the box left the exact result (with holes) and
ticking it again brought the mesh one back. Zoom to fit filled the window.
Griff6 as exported (21 stacked solids) took 5.5 minutes to link as exact
surfaces, with the message about stacked solids after 2.5. So:

- **A file with stacked solids is linked as a mesh straight away** (the
  converter writes `X 0 it holds solids on top of one another`; the one
  message covers both facts). Exact surfaces of solids inside one another
  are no use, and cost those minutes.

With that build on the Pi: Griff6 as exported linked as a mesh in about a
minute (46 s to the message, 15 s more to the picture); the cutting sketch
again in 18 s; the FreeCAD NEMA 17, not cached, in 6 s (34 s in the first
test 6: the chord tolerance while reading was the difference). CuraSlice
test 6 given Griff6 showed its warning after 22 s and then loaded the model.
