# Running the port on Linux, on a fake RISC OS desktop

The whole program (SolveSpace, `guiriscos.cpp`, riscos-mesa's real EGL and
a host-built Mesa 20.3.5 OSMesa) built as an x86-64 Linux program against
riscos-mesa's fake RISC OS (`tests/host-harness/egl/fake_riscos.c`): a
scripted Wimp task with a screen in memory. A script of clicks, keys and
menu choices drives it, and the fake screen is saved as PPM pictures.

It checks the Wimp layer's logic and that SolveSpace's OpenGL ES 2 renderer
draws correctly on Mesa's software renderer. It can't check what only RISC
OS does: icons and window furniture (the fake draws neither), the editor's
writable icon, file names (UnixLib's translation isn't in the Linux
build), the save box's drag, RISC3D and the GPU.

## What's here

- `runfake.c`: the runner (the program's `main` on Linux). Its comment
  lists the script commands. Positions are pixels from the top left of the
  drawing window; the property browser is to its right.
- `extra_swis.c`: the SWIs the Wimp layer calls that the fake doesn't
  answer (Wimp_ReportError, Wimp_CreateIcon, Wimp_SetExtent, OS_File...).
- `build-fake.sh`: builds those, the fake and the EGL into the `libEGL.a`
  the test build links.
- `host.cmake`: a CMake toolchain file: the host's compilers, CMake's
  system set to RISCOS, `-D__riscos__ -DRISCOS_HOST_TEST`.
- `configure-example.sh`, `run-example.sh`: the commands used on the
  machine this was written on (the paths are that machine's).

## Steps

1. riscos-mesa: `tests/host-setup.sh` (patched Mesa source and a host
   OSMesa, about 20 minutes).
2. `MESA_REPO=... MESA_SRC=.../src/mesa-20.3.5 OUT=<dir> ./build-fake.sh`
3. A directory of headers for `-isystem` (`host.cmake` names it):
   riscos-mesa's fake `kernel.h` wrapped in `extern "C"`, and
   riscos-crossdev's `fake/swis.h` and `fake/swinames.h`.
4. Configure SolveSpace (patched, as build.sh leaves it) with
   `host.cmake`, `-DRISCOS_HOST_TEST=ON`, `-DRISCOS_EGL_LIBRARY=<dir>/libEGL.a`,
   `-DRISCOS_OSMESA_LIBRARY=<host libOSMesa.so>`, `-DRISCOS_NO_GPU=ON`,
   the host's zlib, and `OPENGL_INCLUDE_DIR` = riscos-mesa's `egl/include`
   plus a copy of the devkit's `GLES2` and `KHR` headers.
5. Run it with `SOLVESPACE_DIR=<build dir>` (its `res/` is read from
   there), `OUT=<prefix>` and `SCRIPT=...`.

## What was run (27 Nov 2026)

| Script | Checks |
|---|---|
| (none) | starts, draws both windows, exits on the close request |
| `115,c400:300,u,m700:500,c700:500,u,27` | S then two clicks draws a line; Escape ends the tool |
| `c900:400:2,u,n,s3:0` | a Menu click opens the main menu on release; New Group > Sketch In 3d runs |
| `c600:600:1,u,n,s0` | an Adjust click opens SolveSpace's context menu (blocking); Select All runs |
| `c600:400:2,m700:450,m760:480,u` | a Menu drag rotates the view and opens no menu |
| `w3` | the scroll wheel is read |
| `108` then `13` | a long error message opens the message window; Return closes it |
| `c1716:83,u,n,13` | the property browser's "rename" link opens the editor; Return ends it |
| `s0:4` then `13`, `27` | Save As opens the save box; Save with no directory complains; Escape cancels |
| `r2400x1500` | a resize redraws at the new size |
| `EIG0=1` | a high resolution desktop draws at twice the size |
| close with unsaved work | the "save changes?" box; Don't Save quits |

Each ended with `app_main returned`, and the pictures were looked at.
