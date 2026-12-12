#!/usr/bin/env bash
# Run only on cache miss. The input directory contains the exact Arduino
# sdkconfig and the board's DIO/QSPI header with one change each.
set -euo pipefail
image=espressif/idf@sha256:4c82181be901738f266dd2d831957455472adaee93177ad58f427a5732179d60
docker run --rm -i --network none -v "$PWD/bt-sdk:/out" "$image" bash -s <<'BUILD'
set -eo pipefail
export IDF_COMPONENT_MANAGER=0 IDF_CCACHE_ENABLE=0 IDF_TARGET=esp32
test "$(git -C "$IDF_PATH" rev-parse HEAD)" = 38eeba213aa695aabfd6d89aa9f5078dbe5a94c3
test "$(xtensa-esp32-elf-gcc -dumpfullversion)" = 8.4.0
xtensa-esp32-elf-gcc --version
mkdir -p /tmp/awc/main
cd /tmp/awc
cat >CMakeLists.txt <<'PROJECT'
cmake_minimum_required(VERSION 3.5)
set(COMPONENTS bt main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(awc_bt)
configure_file(/out/sdkconfig.h "${CMAKE_BINARY_DIR}/config/sdkconfig.h" COPYONLY)
PROJECT
echo 'idf_component_register(REQUIRES bt)' >main/CMakeLists.txt
cp /out/sdkconfig sdkconfig
idf.py reconfigure
grep -qx CONFIG_BT_ALLOCATION_FROM_SPIRAM_FIRST=y sdkconfig
# IDF alone doesn't know Arduino-specific Kconfig symbols. Use the complete
# board header, never install a regenerated generic IDF header in Arduino.
cmp /out/sdkconfig.h build/config/sdkconfig.h
ninja -C build -j 3 esp-idf/bt/libbt.a
cmp /out/sdkconfig.h build/config/sdkconfig.h
cp build/esp-idf/bt/libbt.a /out/libbt.a
cd /out
sha256sum libbt.a sdkconfig sdkconfig.h > SHA256SUMS
chmod 644 libbt.a SHA256SUMS
BUILD
