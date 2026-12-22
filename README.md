# SolveSpace for RISC OS

[SolveSpace](https://solvespace.com/) is a parametric 2D and 3D CAD program.
This is a port to the RISC OS desktop, with a native Wimp interface, built
with [riscos-crossdev](https://github.com/adyoull/riscos-crossdev) and drawn
with OpenGL ES 2 through [riscos-mesa](https://github.com/adyoull/riscos-mesa).
RISC3D decides at run time whether that is the GPU or software.

**State: test build 9 (22 Dec 2026). It runs on a Raspberry Pi 4 under RISC OS
5 with RISC3D's V3DRender driver (the GPU) or in software, and on RISC OS on
Linux:** drawing, the menus, shortcuts, the message and save boxes, saving a
/slvs file and exporting an STL were all checked there, driven remotely. See
"Tested on the Pi" below. New in test 9: the solid modelling uses MWC's
worker cores when MWC is loaded, and the build uses UnixLib 5.0.3.16 (see
"Test 9" at the end). Test 8 made big meshes much faster in software, and
added text STL files and a compatibility mode for SolveSpace on other
systems.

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
- `src/importstep.cpp`: linking STEP files (with StepConv, `stepconv/`).
- `src/importfcstd.cpp`: opening FreeCAD documents (test 7).
- `src/riscos_compat.h`: a declaration UnixLib lacks (`fabsl`, for Eigen).
- `app/`: `!Run`, `!Boot`, `!Help` and the icon. `!Help` is the user's guide.
- `build.sh`, `package.sh`: fetch SolveSpace at the commit in `UPSTREAM`,
  patch, build, check and package.
- `tests/host/`: the Linux test build.

## Building

    . $RCD_DIR/env.sh                 # riscos-crossdev v1.18, devkit 20.3.5-24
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
- EX0 EY0 modes on real hardware. (Software drawing, `RISC3D$Disable` on the
  Pi, and RISC OS on Linux were tried for test 8: see "Test 8".)
- Typing in the Open box; the save box's kind-of-file line after typing.
- The mixed program with !MesaLibs 20.3.5-24, and on a machine without
  !MesaLibs (the error box).
- FreeCAD documents, on RISC OS: with test 7's own build, only through the
  check hook (no desktop), on six parts; dragging one to the drawing and
  File > Import were seen working with an earlier build of 6 Dec. Documents
  with several Bodies, construction geometry from FreeCAD 0.19 on, and the
  ten library parts added last: Linux only.

## Known gaps

- Saved files keep the filetype UnixLib gives them; there is no SolveSpace
  filetype, so files don't open by double-click.
- No full screen, 3D mouse support or command-line interface.
- A linked STEP file: no names of an assembly's parts (it comes in as one
  part), and the desktop waits while it is converted.
- A save into another application (rather than a directory display) is
  refused.
- Menu titles are cut at 12 characters.
- A FreeCAD document: features SolveSpace can't build (fillets, chamfers,
  holes, helices, lofts, "up to face" pads and pockets...) come in as
  FreeCAD's own shape, and a change to a feature before one of them doesn't
  reach past it. "Up to first" and "through all" are made as a long
  extrusion. The T8 flange nut's Groove still falls back (see below).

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

## Test 7: FreeCAD documents (6 to 7 Dec 2026)

A FreeCAD document (`part/FCStd`) dragged to the drawing window, or chosen
with File > Import, is built again in SolveSpace the way FreeCAD built it
(`src/importfcstd.cpp`). A document with sketches but no features lists its
sketches instead, to import one at a time into the active workplane, as
before.

### What is built again as SolveSpace groups

- **Each sketch:** a workplane at the sketch's own place (with the Body's
  placement), its lines, circles, arcs and points, and its constraints, with
  FreeCAD's lengths and angles as dimensions you can change. Construction
  geometry stays construction: FreeCAD 0.19 on marks it in the geometry's
  extension (`geometryModeFlags`), not with `<Construction>`, and internal
  alignment geometry counts as construction too. (Missing that made the
  ISO 606 plate wheel come out empty and the sprocket 2% too big.)
- **Pad and Pocket:** an extrusion, added or cut. One side, two sides
  (two lengths: two extrusions) and symmetric. "Through all" and "up to
  first" are made as an extrusion through the whole part, and the report
  says so.
- **Revolution and Groove:** a lathe at 360 degrees, a revolve otherwise,
  about FreeCAD's own axis.
- **PolarPattern and LinearPattern:** SolveSpace's step-and-repeat of the
  feature just before.
- **Mirrored:** the feature built again from a reflected copy of its sketch.
- **Several Bodies:** each visible Body is built in turn, starting the solid
  again; the last stays editable, and FreeCAD's shapes of the others are
  put alongside it at the end. Hidden Bodies (and Bodies in a hidden
  App::Part) are left out, and the report says how many features that was.

### What comes in as FreeCAD's own shape

FreeCAD keeps each feature's finished shape in the document
(`<Feature>.Shape.brp`). Where SolveSpace can't build a feature, the part
becomes FreeCAD's shape after it: a linked group that replaces what was
before it (`CombineAs::REPLACE`, new in the patch), read by StepConv (which
now reads `/brp` files too). Features after it are built on it as usual.

- Fillets, chamfers, holes, helices, lofts, sweeps and anything else
  SolveSpace has no feature for.
- Pads and pockets "up to a face" or "up to a shape": how far they go
  depends on a face that only FreeCAD's shape has.
- A pad or pocket whose profile isn't a sketch (a scripted 2D object, as
  FreeCAD's sprocket generator makes).
- A feature whose sketch makes no solid here, or that leaves nothing of the
  part.
- A feature SolveSpace's exact Boolean couldn't do: it is done as triangle
  meshes during the import, then the part goes on from FreeCAD's shape
  after it, because a mesh Boolean on curved faces leaves spikes.
- A feature FreeCAD made on something else (a Part workbench object, say),
  and a finished part that isn't a PartDesign feature.

The shapes are kept in a directory `<name>-FreeCAD` beside the document.
A change to a feature before one of them doesn't reach past it.

### The report

When it is done, a message lists what was built ("Rebuilt the FreeCAD part
from ...: N sketches, N extrusions..."), how many constraints were carried
across, and each place the part became FreeCAD's shape, and why.

### How close it is to FreeCAD

The finished part's exact surfaces, exported as STEP by SolveSpace after
saving and opening the file again, measured against FreeCAD's own shape with
OpenCASCADE (both ways, 800 points on each; on Linux, and the Pi's STEP files
gave the same):

| Part | Volume, SolveSpace / FreeCAD | Largest gap |
|---|---|---|
| Screwdriver bit (PartDesignExample), all native | 531.831 / 531.733 | 15.6 µm |
| Griff6 (12 fillets, 2 chamfers) | 7663.666 / 7663.695 | 0.19 µm |
| Servo horn | 607.370 / 607.370 | 0.09 µm |
| Servo shaft screw | 61.045 / 61.045 | 0 |
| T8 flange nut (helix thread) | 1403.553 / 1403.545 | 0.25 µm |
| L-bracket | 7607.887 / 7607.887 | 0 |

Where the finished part is FreeCAD's shape, it matches to well under a
micron. Where it is SolveSpace's own (the bit), its curved edges are
SolveSpace's polylines, within its chord tolerance: 15.6 µm here.

### SolveSpace's exact Booleans

To keep more features editable, SolveSpace's own cutting of curved surfaces
(the patch's `srf/` files) was made more robust. Every change is under
`__riscos__` and has an environment variable that turns it off, for
comparison. Features that fell back to triangles, on the first parts tried:

| Part | Before | After |
|---|---|---|
| Screwdriver bit | 6 | 0 |
| Griff6 | 3 | 0 |
| Servo horn | 1 | 0 |
| Servo shaft screw | 1 | 0 |
| T8 flange nut | 2 | 1 (Groove) |

The biggest cause wasn't the Booleans: a new group is generated once with
SolveSpace's default values before the importer sets FreeCAD's (an
extrusion of no length, a pattern of 30 degree steps), and that failure
used to stick. The rest were in the Booleans themselves: split points that
wandered off their curves, intersection curves that wandered off their
surfaces, the same point found twice a hair apart, curves of shapes from
other programs that are a hundredth of a millimetre off their faces, a
cone's point, edges lying in a face of the other solid, and faces lying on
the same surface (a shaft in a bore of its own radius).

The T8 nut's Groove cuts a chamfer whose inner cylinder is the very surface
of the thread's crests. An experimental fix (`SOLVESPACE_WELD`) builds it
without falling back but gives the wrong shape after the file is saved and
opened again, so it is off, and the Groove comes from FreeCAD's shape.

### Checked on Linux

17 FreeCAD documents: the 7 above (with a straight bracket) and 10 more from
the FreeCAD library (SK08, SHF08, SC8UU, LM8UU, the T8 housing bracket, two
corner brackets, a V-slot extrusion, an ISO 606 plate wheel, an ANSI
sprocket). Each was built, saved, opened again and compared with FreeCAD:
each feature's volume against FreeCAD's shape of that feature, and the
finished part's volume and surfaces. Every feature SolveSpace builds is
within 0.5% of FreeCAD (the mesh's own error; one part's curved features at
0.65%, as FreeCAD's own shape gives when meshed the same way). Besides the
T8 nut's Groove, only the toothed grooves of the plate wheel and the
sprocket come from FreeCAD's shape.

### Run on a Pi 4 (6 Dec)

An Obey file builds six of the parts (bit, Griff6, horn, shaft screw, T8
nut, L-bracket) through the check hook, saves each, opens it again and
exports its exact surfaces as STEP. With test 7's code, every feature's
volume was the same as on Linux, and only the T8 nut's Groove fell back;
the six took about three minutes in all. Earlier the same day (an earlier
build): Griff6 dragged from a Filer window to the drawing, and the T8 nut
through File > Import (about a minute and a half), both with the right
report.

### Also in test 7

- **StepConv** splits closed faces (a full cylinder, say) in two before
  converting them (`STEPCONV_SPLITCLOSED=0` turns it off): SolveSpace
  couldn't triangulate some of FreeCAD's groove shapes otherwise ("couldn't
  find an ear").
- **`!Run`:** WimpSlot 10240K (8192K gave "Insufficient memory for
  application" once the program passed 6.5 MB).

## Test 8: big meshes in software, text STL, compatibility mode (8 to 12 Dec 2026)

Built with riscos-crossdev v1.15 (UnixLib 5.0.3.13). StepConv is test 7's,
unchanged. It still needs !SharedLibs and !MesaLibs 20.3.5-24 or later.
Every change is under `__riscos__`.

### Drawing big meshes in software

On a machine without RISC3D's GPU driver (a Pinebook Pro, RISC OS on Linux,
or the Pi with `RISC3D$Disable` set), Mesa draws in software and a linked
mesh of tens of thousands of triangles was very slow.

- **Faster to link.** Merging a mesh's vertices and finding its outline
  edges used to compare every point with every other; they use hash tables
  now (`importmesh.cpp`, `polyline.cpp`, `mesh.cpp`). The outline edges are
  chosen on the CPU and only those are drawn (`gl3shader.cpp`).
- **Quick drawing while moving.** If a whole frame takes longer than 150 ms,
  then while the view is turned, panned or zoomed, or a point is dragged,
  big meshes are drawn from a coarser copy (vertex clustering) without
  their outlines; the full drawing comes back when the pointer stops.
  Configuration: "quick drawing while moving, if slow" (on by default; off
  always draws accurately). `SolveSpace$Draft` 0 or 1 overrides it.

On the Pi in software (`RISC3D$Disable`), with an 82,000-triangle test mesh
(smooth6) and a 330,000-triangle one (smooth7):

| | Test 7 | Test 8 |
|---|---|---|
| smooth6: link | 50.7 s | 8.7 s |
| smooth6: one step of turning the view | 10 to 20 s | 0.35 s quick, 0.9 s full |
| smooth7: link | | 32 s |
| smooth7: one step of turning the view | | 0.37 s quick, 2.25 s full |

### STL files

- **Text (ASCII) STL** files can be linked and imported (a text STL used to
  be read as binary and fail). "solid" may be in any case, after spaces;
  CRLF line ends are fine. A file that is neither gives a message.
- **Binary or text** is decided by the size the triangle count gives, not
  by the word "solid" at the start (some binary files start with it). A
  binary file that is cut short gives a message instead of a broken mesh.
- **Inside-out STLs** (triangles wound the wrong way, so the whole part was
  drawn in red as back faces) are turned round when their volume comes out
  negative.

Checked on Linux: an 81,920-triangle text file gives the same 81,920
triangles and 40,962 vertices as its binary twin; so does an upper-case
copy with CRLF line ends; Raik's three text STLs give exactly the triangles
of his own converter's binary files.

### After a failed link

When a linked file can't be read, no group is added and the message comes
once. (Before, an empty group was left and the message came back at every
regeneration.) The file is read before the group is made.

### Compatibility mode

SolveSpace on Windows, Linux and macOS can't read what this port links
(STEP files, FreeCAD shapes, text STL). With "compatibility mode" ticked in
the configuration, saving `part/slvs` also writes `part-compat/slvs` and a
directory `part-compat-parts` holding each linked STEP, FreeCAD shape or
text STL as a binary STL (`<name>-gNNN/stl`), which the copy links instead.
A group that replaces what was before it (a FreeCAD shape) becomes a union,
with the groups before it suppressed. Dimensions on points of a linked STEP
file may not come across, as the copy has only the mesh.

Checked with SolveSpace 3.1 on Linux (`solvespace-cli`): the 17 FreeCAD
library parts' copies open; 12 have the same volume, three are within
0.5%, one 1.3%, and one (pde) comes out wrong in 3.1's own Booleans.

### Tested

- **On the Pi (8 and 10 Dec, software):** the timings above; after a failed
  link no group was added and the message didn't come back; an inside-out
  STL was turned round and drawn blue; compatibility mode wrote its copy
  and parts directory, and SolveSpace 3.1 on Linux opened the Pi's copy.
- **On RISC OS on Linux (12 Dec), the release zip's program:** the two new
  configuration options; a text STL that isn't one (the message, and no
  group added); an 81,920-triangle text STL linked; quick and full frames
  while turning the view; a save in compatibility mode (`blob-compat/slvs`
  and `blob-compat-parts.asc6-g003/stl`, a binary STL of 81,920 triangles,
  which SolveSpace 3.1 opened); an inside-out STL turned round. The
  pictures in the release notes are from there.
- Text STL files have been read on RISC OS on Linux, not yet on the Pi.

## Test 9: other cores (MWC), UnixLib 5.0.3.16 (22 Dec 2026)

Built with riscos-crossdev v1.18 (UnixLib 5.0.3.16), and StepConv relinked
with it. It still needs !SharedLibs and !MesaLibs 20.3.5-24 or later. Every
change is under `__riscos__` (or in the port's own files).

### Other cores (MWC)

SolveSpace's own parallel loops (OpenMP: cutting and joining solids,
finding where surfaces meet, turning surfaces into triangles) are switched
on (`ENABLE_OPENMP`, `OPENMP=ON` in build.sh). riscos-crossdev's libgomp
runs the loops' threads on MWC's worker cores, and counts them with
MWC_Info: without MWC there is one thread, so SolveSpace runs on core 0 as
before. `*Set SolveSpace$MWC 0` keeps it on core 0 with MWC loaded.

- **The same result with any number of threads.** Upstream's loops added
  curves and triangles in the order the threads finished, and an
  intersection curve follows the line of an identical one found earlier, so
  the result could change from run to run (a plate wheel's tooth came out
  310.505 to 310.801 mm³). Now the loops work in parallel but add their
  results in order; intersection curves are found in parallel, recorded
  with their lines worked out from scratch, and added afterwards in the
  single-threaded order (`SDeferredCurve`, `FinishExactIntersectionCurve`).
- **The temporary arena** (the port's replacement for mimalloc) has one
  arena per thread; `FreeAllTemporary` frees them all.
- **Only loops worth it run in parallel** (`SParallelGate`). Starting the
  worker cores' threads costs a few milliseconds, and most loops are over
  a handful of small surfaces. Each loop learns how long an item takes, and
  runs in parallel when it expects to take 5 ms or more on one core
  (`SolveSpace$MWCMin`, in ms, changes that). The step-and-repeat copies
  stay on core 0.
- **StepConv** asks for MWC too (`pthread_mwc_default_np`) and lets
  OpenCASCADE mesh faces in parallel; `SolveSpace$MWC 0` keeps it on core
  0. Its output is the same either way.

Checked on Linux: all 17 FreeCAD library parts give the same groups and
volumes with 4 threads, 1 thread and OpenMP left out.

On a Pi 4 with MWC 1.18 (3 worker cores), timed from an Obey file:

| | Core 0 only (`SolveSpace$MWC 0`) | With the workers |
|---|---|---|
| The grip (FreeCAD, 20 groups) | 47 s | 39–40 s |
| PartDesignExample (21 groups) | 52 s | 51 s |
| StepConv: sprocket, NEMA 17 | 13 s, 3 s (the 1.17 build) | 13–14 s, 3 s |

Both parts' groups and volumes were the same both ways. With every loop
in parallel (no 5 ms limit, an earlier build), the grip took 37 s but
PartDesignExample 72 s.

### UnixLib 5.0.3.16

An earlier build of this test with UnixLib 5.0.3.15 (crossdev 1.17)
sometimes failed to convert the grip's FreeCAD shapes on the Pi ("Couldn't
use the STEP file"). With 5.0.3.16, which fixes 5.0.3.15's loss of a
thread's registers after a fault handler, four runs converted them all.

### Tested on the Pi (22 Dec)
- The timings above, with this release's program and StepConv.
- Started from the Filer, quit from the icon bar menu.
- Core 0 alone with `SolveSpace$MWC 0`. Without MWC, libgomp counts one
  core and SolveSpace runs on core 0 as before (MWC's rule: nothing needs
  MWC).

