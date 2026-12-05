# Checking STEP linking on Linux

- `mkstep.cpp`: makes nine test parts as STEP files with the host's
  OpenCASCADE (`apt install libocct-data-exchange-dev
  libocct-modeling-algorithms-dev`).
- `../../stepconv/stepconv.cpp` builds against the same libraries
  (`-lTKSTEP -lTKSTEPBase -lTKSTEPAttr -lTKSTEP209 -lTKXSBase -lTKShHealing
  -lTKMesh -lTKTopAlgo -lTKGeomAlgo -lTKBRep -lTKGeomBase -lTKG3d -lTKG2d
  -lTKMath -lTKernel`).
- `runall.sh DIR` converts every STEP file in DIR and runs SolveSpace's own
  check on each (the paths in it are those of the machine it was written on).

SolveSpace's side is checked by the Linux test build (`../host/`) started
with `SOLVESPACE_STEPCHECK=<converted file>`: it reads the file as a link
would, says whether the exact surfaces were used and what volume they
enclose, then cuts a block out of the part with the Boolean code and says
whether the result is still a closed solid, and does the same cut on the
converter's triangles (`meshcut:`), as a group does when the exact one is
no good. `SOLVESPACE_STEPDEBUG=1` adds
detail; `SOLVESPACE_STEPLINK=<STEP file>` with `SOLVESPACE_STEPCONV=<program>`
links a file in the whole program on the fake desktop.

`STEPCONV_DEBUG=1` makes the converter list the kinds of face and edge after
each stage.
