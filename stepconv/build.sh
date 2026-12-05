#!/bin/sh
# Builds StepConv, the STEP file converter that SolveSpace's STEP linker
# (src/importstep.cpp) runs: OpenCASCADE's STEP reader, shape healing and
# mesher, and stepconv.cpp, as one static RISC OS program.
#
#   . $RCD_DIR/env.sh          # riscos-crossdev v1.14, as for SolveSpace
#   stepconv/build.sh          # -> $WORK/stepconv/StepConv,ff8
#
# OpenCASCADE is fetched at the tag in UPSTREAM and patched with
# patches/occt-riscos.patch: only the toolkits a STEP reader needs are
# built (about 3,250 files; 50 minutes on two cores).
#
# Copyright (c) 2026 Andrew Youll
# Released under the MIT licence: see the LICENSE file.
# SPDX-License-Identifier: MIT
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
. "$HERE/UPSTREAM"
: "${RCD_DIR:?source riscos-crossdev's env.sh first}"
: "${RISCOS_TOOLCHAIN:?source riscos-crossdev's env.sh first}"
WORK=${WORK:-$HERE/work}
S=$WORK/occt
B=$WORK/occt-build
OUT=$WORK/stepconv
mkdir -p "$WORK" "$OUT"

if [ ! -d "$S/.git" ]; then
    git clone -q --depth 1 -b "$OCCT_TAG" https://github.com/Open-Cascade-SAS/OCCT.git "$S"
fi
[ "$(git -C "$S" rev-parse HEAD)" = "$OCCT_COMMIT" ] || { echo "OpenCASCADE isn't at $OCCT_COMMIT" >&2; exit 1; }
if [ ! -f "$S/.riscos-patched" ]; then
    git -C "$S" apply "$HERE/patches/occt-riscos.patch"
    : > "$S/.riscos-patched"
fi

# The toolkits, in link order (each before what it needs).
TOOLKITS="TKDESTEP TKXSBase TKShHealing TKMesh TKTopAlgo TKGeomAlgo TKBRep TKGeomBase TKG3d TKG2d TKMath TKernel"

if [ ! -f "$B/build.ninja" ]; then
    cmake -S "$S" -B "$B" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$RCD_DIR/cmake/riscos.cmake" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_LIBRARY_TYPE=Static \
        -DBUILD_MODULE_ApplicationFramework=OFF -DBUILD_MODULE_DataExchange=OFF \
        -DBUILD_MODULE_Draw=OFF -DBUILD_MODULE_FoundationClasses=OFF \
        -DBUILD_MODULE_ModelingAlgorithms=OFF -DBUILD_MODULE_ModelingData=OFF \
        -DBUILD_MODULE_Visualization=OFF -DBUILD_MODULE_DETools=OFF -DBUILD_DOC_Overview=OFF \
        "-DBUILD_ADDITIONAL_TOOLKITS=$TOOLKITS" \
        -DUSE_TK=OFF -DUSE_FREETYPE=OFF -DUSE_XLIB=OFF -DUSE_OPENGL=OFF -DUSE_GLES2=OFF \
        -DINSTALL_DIR="$WORK/occt-install"
    # One header from a toolkit that isn't built (the STEP reader's
    # parameters include it).
    cp "$S/src/DE/DE_ShapeFixParameters.hxx" "$B/include/opencascade/"
fi
ninja -C "$B"

LIBS=""
for t in $TOOLKITS; do LIBS="$LIBS $B/lin32/gcc/lib/lib$t.a"; done
CXX="$RISCOS_TOOLCHAIN/bin/arm-riscos-gnueabihf-g++"
# shellcheck disable=SC2086
"$CXX" -O2 -std=gnu++17 -DNDEBUG -DNo_Exception -mfpu=vfpv3 -mfloat-abi=hard -fstack-clash-protection \
    -I"$B/include/opencascade" "$HERE/stepconv/stepconv.cpp" -o "$OUT/stepconv" \
    -static -Wl,--start-group $LIBS -Wl,--end-group -lpthread -lm

"$RCD_DIR/checks/check-all.sh" "$OUT/stepconv"
"$RISCOS_TOOLCHAIN/bin/arm-riscos-gnueabihf-strip" -o "$OUT/stepconv.stripped" "$OUT/stepconv"
"$RISCOS_TOOLCHAIN/bin/elf2aif" -e "$OUT/stepconv.stripped" "$OUT/StepConv,ff8"
rm "$OUT/stepconv.stripped"
ls -l "$OUT/StepConv,ff8"
