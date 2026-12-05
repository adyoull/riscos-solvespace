#!/bin/sh
# package.sh BUILD_DIR SOLVESPACE_SRC VERSION: makes dist/SolveSpace-VERSION.zip
# from a finished RISC OS build (see build.sh). Needs RCD_DIR, RISCOS_TOOLCHAIN
# and RISCOS_DEVKIT, as riscos-crossdev's env.sh sets them.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
B=$(cd "$1" && pwd); S=$(cd "$2" && pwd); V=$3
: "${RCD_DIR:?}" "${RISCOS_TOOLCHAIN:?}" "${RISCOS_DEVKIT:?}" "${V:?}"
OUT=$HERE/dist
APP="$OUT/!SolveSpace"
rm -rf "$APP" "$OUT/SolveSpace-$V.zip"
mkdir -p "$APP/Licences"

# The program: checked and stripped. Mixed (the default), it stays an ELF
# file that !SharedLibs runs, and loads OpenGL from !MesaLibs; with MIXED=0
# everything is linked in and it's made an Absolute (AIF) file.
MIXED=${MIXED:-1}
"$RCD_DIR/checks/check-all.sh" "$B/bin/solvespace"
if [ "$MIXED" = 1 ]; then
    "$RCD_DIR/checks/check-mixed-package.sh" "$B/bin/solvespace" "$RISCOS_DEVKIT/riscos/!MesaLibs/lib"
    PROG="$APP/solvespace,e1f"
    "$RISCOS_TOOLCHAIN/bin/arm-riscos-gnueabihf-strip" -o "$PROG" "$B/bin/solvespace"
else
    PROG="$APP/!RunImage,ff8"
    "$RISCOS_TOOLCHAIN/bin/arm-riscos-gnueabihf-strip" -o "$OUT/solvespace.stripped" "$B/bin/solvespace"
    "$RISCOS_TOOLCHAIN/bin/elf2aif" -e "$OUT/solvespace.stripped" "$PROG"
    rm "$OUT/solvespace.stripped"
fi

cp "$HERE/app/!SolveSpace/!Run,feb" "$HERE/app/!SolveSpace/!Boot,feb" "$HERE/app/!SolveSpace/!Help,fff" "$APP/"
[ "$MIXED" = 1 ] || cp "$HERE/app/Run-static,feb" "$APP/!Run,feb"
# Sprite names hold 12 characters, so the small one is "sm!solvespac".
python3 "$RCD_DIR/package/png2sprite.py" "$APP/!Sprites,ff9" \
    '!solvespace='"$HERE/app/icon-34.png" 'sm!solvespac='"$HERE/app/icon-17.png"
cp "$RISCOS_TOOLCHAIN/riscos/PThrTicker,ffa" "$APP/"

# The resources SolveSpace loads at run time (res/ in the build directory,
# without CMake's own files or the Linux desktop files).
mkdir "$APP/res"
for d in banner.txt locales.txt fonts icons locales shaders threejs; do
    cp -r "$B/res/$d" "$APP/res/"
done

cp "$S/COPYING.txt" "$APP/COPYING,fff"
cp "$S/THIRD_PARTIES.txt" "$APP/Licences/SolveSpace-ThirdParties,fff"
cp "$RISCOS_DEVKIT/LICENCES.txt" "$APP/Licences/riscos-mesa-devkit,fff"
cp "$RISCOS_TOOLCHAIN/riscos/PThreadTicker-Licence,fff" "$APP/Licences/"
cp "$S/extlib/libpng/LICENSE" "$APP/Licences/libpng,fff"
cp "$S/extlib/freetype/LICENSE.TXT" "$APP/Licences/FreeType,fff"
cp "$S/extlib/freetype/docs/FTL.TXT" "$APP/Licences/FreeType-FTL,fff"
cp "$S/extlib/libdxfrw/COPYING" "$APP/Licences/libdxfrw,fff" 2>/dev/null || true
cp "$HERE/LICENSE" "$APP/Licences/RISCOS-port,fff"

# StepConv, the STEP file converter (stepconv/build.sh makes it). Without it
# the application still works; linking a STEP file says the converter is
# missing.
STEPCONV=${STEPCONV:-$HERE/work/stepconv/StepConv,ff8}
OCCT_SRC=${OCCT_SRC:-$HERE/work/occt}
if [ -f "$STEPCONV" ]; then
    cp "$STEPCONV" "$APP/StepConv,ff8"
    slot=$(( ($(stat -c %s "$STEPCONV") / 1024 + 2048 + 1023) / 1024 * 1024 ))
    sed "s/@SLOT@/$slot/g" "$HERE/app/!SolveSpace/StepRun,feb" > "$APP/StepRun,feb"
    cp "$OCCT_SRC/LICENSE_LGPL_21.txt" "$APP/Licences/OpenCASCADE-LGPL-2.1,fff"
    cp "$OCCT_SRC/OCCT_LGPL_EXCEPTION.txt" "$APP/Licences/OpenCASCADE-Exception,fff"
    cp "$HERE/stepconv/stepconv.cpp" "$APP/Licences/StepConv-source,fff"
else
    echo "package.sh: no StepConv ($STEPCONV): packaging without STEP linking" >&2
    rm -f "$APP/StepRun,feb"
fi

# The WimpSlot in !Run must hold the whole program.
need=$(( ($(stat -c %s "$PROG") + $("$RISCOS_TOOLCHAIN/bin/arm-riscos-gnueabihf-size" "$B/bin/solvespace" | awk 'NR==2 {print $3}')) / 1024 + 512 ))
slot=$(sed -n 's/^WimpSlot -min \([0-9]*\)K.*/\1/p' "$APP/!Run,feb")
if [ "$slot" -lt "$need" ]; then
    echo "!Run's WimpSlot (${slot}K) is too small: the program needs ${need}K" >&2
    exit 1
fi

python3 "$RCD_DIR/package/rozip.py" "$OUT/SolveSpace-$V.zip" -C "$OUT" '!SolveSpace'
ls -l "$OUT/SolveSpace-$V.zip"
