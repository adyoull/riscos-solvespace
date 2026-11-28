#!/bin/sh
# Builds the fake desktop library the Linux test build links as "libEGL.a":
# riscos-mesa's real EGL, its fake RISC OS, our extra SWIs and the runner.
#   MESA_REPO  a riscos-mesa checkout (egl/, osmesa/, tests/host-harness/)
#   MESA_SRC   its patched Mesa 20.3.5 source, with the host build in build/
#              (riscos-mesa's tests/host-setup.sh makes both)
#   OUT        where to put libEGL.a
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
: "${MESA_REPO:?}" "${MESA_SRC:?}" "${OUT:?}"
T=$MESA_REPO/tests/host-harness/egl
mkdir -p "$OUT" && cd "$OUT"
# One change to the fake, in a copy: a click goes to the window under the
# pointer, not always to the newest window (SolveSpace has two).
sed 's/block\[3\] = wimp_last_window; block\[4\] = -1;/block[3] = window_at_pointer(); block[4] = -1;/' \
    "$T/fake_riscos.c" > fake_riscos_clicks.c
grep -q 'block\[3\] = window_at_pointer()' fake_riscos_clicks.c
F="-no-pie -O1 -w -std=gnu99 -DEGL_RISCOS_HOST -I$T/fake -I$T -I$MESA_REPO/egl/include -I$MESA_SRC/include -I$MESA_REPO/dispmanx/include -I$MESA_REPO/dispmanx"
for f in fake_riscos_clicks.c "$MESA_REPO/egl/egl_riscos.c" "$MESA_REPO/osmesa/pick.c" \
         "$HERE/extra_swis.c" "$HERE/runfake.c"; do
    gcc $F -c "$f" -o "$(basename "$f" .c).o"
done
rm -f libEGL.a
ar rcs libEGL.a fake_riscos_clicks.o egl_riscos.o pick.o extra_swis.o runfake.o
