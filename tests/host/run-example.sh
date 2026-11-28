#!/bin/sh
# host/run.sh OUT [SCRIPT]: runs the host test build on the fake desktop.
cd "$(dirname "$0")/.."
O=/opt/hm/src/mesa-20.3.5/build/src/mesa/drivers/osmesa
OUT=$1 SCRIPT=$2 SOLVESPACE_DIR=$PWD/b-host LD_LIBRARY_PATH=$O timeout 20 b-host/bin/solvespace 2>&1
for f in $1-*.ppm; do [ -f "$f" ] && python3 -c "from PIL import Image; import sys; Image.open(sys.argv[1]).save(sys.argv[1][:-4]+'.png')" "$f"; done
