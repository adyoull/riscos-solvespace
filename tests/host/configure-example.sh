#!/bin/sh
# Configures the Linux-host test build in b-host (see port/tests/host/README.md).
set -e
cd "$(dirname "$0")/.."
export RCD_DIR=${RCD_DIR:-/opt/ref/riscos-crossdev}
O=/opt/hm/src/mesa-20.3.5/build/src/mesa/drivers/osmesa
rm -rf b-host
cmake -S src -B b-host -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PWD/host/host.cmake -DCMAKE_BUILD_TYPE=Release \
  -DENABLE_CLI=OFF -DENABLE_TESTS=OFF -DENABLE_OPENMP=OFF -DEIGEN3_INCLUDE_DIRS=/usr/include/eigen3 \
  -DRISCOS_HOST_TEST=ON -DRISCOS_EGL_LIBRARY=$PWD/host/lib/libEGL.a -DRISCOS_OSMESA_LIBRARY=$O/libOSMesa.so \
  -DRISCOS_NO_GPU=ON -DOPENGL_INCLUDE_DIR="/opt/hm/egl/include;$PWD/host/inc" \
  -DZLIB_LIBRARY=/usr/lib/x86_64-linux-gnu/libz.a -DZLIB_INCLUDE_DIR=/usr/include
