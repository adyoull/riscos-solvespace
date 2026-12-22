#!/bin/sh
# Builds SolveSpace for RISC OS with riscos-crossdev.
#
#   . $RCD_DIR/env.sh         (sets RCD_DIR, RISCOS_TOOLCHAIN, RISCOS_DEVKIT)
#   ./build.sh [VERSION]      -> dist/SolveSpace-VERSION.zip
#
# Needs: git, cmake, ninja, python3, and Eigen 3 headers (EIGEN_DIR, default
# /usr/include/eigen3: Ubuntu's libeigen3-dev; SolveSpace's own copy is a
# submodule on gitlab.com, which some build machines can't reach).
# WORK (default ./work) holds the SolveSpace checkout and the build.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
: "${RCD_DIR:?}" "${RISCOS_TOOLCHAIN:?}" "${RISCOS_DEVKIT:?}"
V=${1:-$(cat "$HERE/VERSION")}
WORK=${WORK:-$HERE/work}
EIGEN_DIR=${EIGEN_DIR:-/usr/include/eigen3}
. "$HERE/UPSTREAM"
S=$WORK/solvespace

fetch() {   # directory url commit
    if [ ! -d "$1/.git" ]; then
        rm -rf "$1"; mkdir -p "$1"; git -C "$1" init -q; git -C "$1" remote add origin "$2"
    fi
    if [ "$(git -C "$1" rev-parse -q --verify HEAD 2>/dev/null)" != "$3" ]; then
        git -C "$1" fetch -q --depth 1 origin "$3"
        git -C "$1" checkout -q -f FETCH_HEAD
    fi
}

if [ ! -f "$S/.riscos-patched" ]; then
    fetch "$S" https://github.com/solvespace/solvespace.git "$SOLVESPACE_COMMIT"
    fetch "$S/extlib/libdxfrw" https://github.com/solvespace/libdxfrw.git "$LIBDXFRW_COMMIT"
    fetch "$S/extlib/libpng" https://github.com/glennrp/libpng "$LIBPNG_COMMIT"
    fetch "$S/extlib/freetype" https://github.com/freetype/freetype.git "$FREETYPE_COMMIT"
    git -C "$S" apply "$HERE/patches/solvespace-riscos.patch"
    cp "$HERE/src/guiriscos.cpp" "$HERE/src/riscos_compat.h" "$S/src/platform/"
    cp "$HERE/src/importstep.cpp" "$HERE/src/importfcstd.cpp" "$S/src/"
    : > "$S/.riscos-patched"
else
    # The port's own files are copied every time, so they can be edited here.
    cp "$HERE/src/guiriscos.cpp" "$HERE/src/riscos_compat.h" "$S/src/platform/"
    cp "$HERE/src/importstep.cpp" "$HERE/src/importfcstd.cpp" "$S/src/"
fi

# MIXED=1 (the default): a "mixed" program, which loads OpenGL from
# !MesaLibs (riscos-crossdev's docs/MIXED.md). MIXED=0: everything linked in.
MIXED=${MIXED:-1}; export MIXED
# OpenMP: the Boolean and mesh loops run in parallel, on MWC's worker cores
# when MWC is loaded (riscos-crossdev 1.15 or later has libgomp). OPENMP=OFF
# builds without.
OPENMP=${OPENMP:-ON}
B=$WORK/build-riscos$([ "$MIXED" = 1 ] && echo -mixed)
configure() {
    cmake -S "$S" -B "$B" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$RCD_DIR/cmake/riscos.cmake" -DCMAKE_BUILD_TYPE=Release \
        -DENABLE_CLI=OFF -DENABLE_TESTS=OFF -DENABLE_OPENMP="$OPENMP" \
        -DEIGEN3_INCLUDE_DIRS="$EIGEN_DIR" -DGIT_COMMIT_HASH="$SOLVESPACE_COMMIT" "$@"
}
if [ ! -f "$B/build.ninja" ]; then
    # Configured static first: the linker crashes on CMake's compiler tests
    # when they are linked -rdynamic with no shared library.
    configure
    if [ "$MIXED" = 1 ]; then
        STUBS=$("$RISCOS_TOOLCHAIN/bin/arm-riscos-gnueabihf-gcc" -print-file-name=mixed-stubs)
        SHARED=$RISCOS_DEVKIT/lib/shared
        configure "-DCMAKE_EXE_LINKER_FLAGS=-rdynamic -Wl,-rpath-link=$STUBS -L$SHARED" \
            -DRISCOS_EGL_LIBRARY="$SHARED/libEGL.so" -DRISCOS_OSMESA_LIBRARY="$SHARED/libOSMesa.so" \
            -DRISCOS_MESAGPU_LIBRARY="$SHARED/libMesaGPU.so"
    fi
fi
ninja -C "$B" solvespace
"$HERE/package.sh" "$B" "$S" "$V"
