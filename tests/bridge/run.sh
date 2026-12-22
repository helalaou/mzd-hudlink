#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 The HUDLink authors (see AUTHORS).
#
# Builds the bridge tests (bridge_test.cpp) with the build machine's own C++
# compiler and runs them, once for the metric build and once for the
# imperial one.
#
#   tests/bridge/run.sh [test name...]
#
# CXX names the compiler (default c++). The test programs are written to
# mazda/build/test/.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "${here}/../.." && pwd)
src="${repo}/mazda/patches/blmjcicarplay"
out="${repo}/mazda/build/test"
cxx=${CXX:-c++}

# The head unit's times, shortened so that the tests run quickly. The bridge
# sources are compiled as they are for the head unit otherwise, with debug
# logging into each test's log.
flags=(
  -std=c++11 -O1 -g -pthread
  -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-function
  -Wno-unused-const-variable
  -I"${src}"
  -DLOG_LEVEL=1 -DCARPLAY_VN_NORMALIZE=0
  -DHUDLINK_TICK_MS=10 -DHUDLINK_UNLISTED_CLEAR_MS=100
  -DHUDLINK_QUIET_CLEAR_MS=600 -DHUDLINK_CONNECT_RETRY_MS=5
  -DHUDLINK_DISTANCE_WAIT_MS=100
)

mkdir -p "$out"
status=0
for units in metric imperial; do
  unit_flags=()
  if [ "$units" = imperial ]; then unit_flags=(-DHUDLINK_IMPERIAL=1); fi
  bin="${out}/bridge_test_${units}"
  "$cxx" "${flags[@]}" ${unit_flags[@]+"${unit_flags[@]}"} \
    "${src}/nav.cpp" "${src}/hud/hud_send.cpp" "${here}/bridge_test.cpp" -o "$bin"
  echo "== bridge, ${units}"
  "$bin" "$@" || status=1
done
exit "$status"
