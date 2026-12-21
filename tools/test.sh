#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 The HUDLink authors (see AUTHORS).
#
# Runs all the tests: the bridge's (tests/bridge/run.sh), built with this
# machine's own C++ compiler, then the USB scripts' (tests/run.sh) in the test
# container (tests/Dockerfile).
#
#   tools/test.sh [--factory DIR]
#
# --factory DIR is passed on to tests/run.sh (see there); the folder is
# mounted read-only. HUDLINK_TEST_IMAGE names another image, and CXX another
# compiler.
set -euo pipefail

tools=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$tools")
image=${HUDLINK_TEST_IMAGE:-hudlink-test}

mounts=(-v "${repo}:/src:ro")
args=()
while [ $# -gt 0 ]; do
  case "$1" in
    --factory)
      dir=$(cd "${2:?--factory needs a folder}" && pwd)
      mounts+=(-v "${dir}:/factory:ro")
      args+=(--factory /factory)
      shift 2 ;;
    *) args+=("$1"); shift ;;
  esac
done

bash "${repo}/tests/bridge/run.sh"

if ! docker image inspect "$image" > /dev/null 2>&1; then
  echo "Building the ${image} image..."
  docker build --pull -t "$image" "${repo}/tests"
fi

docker run --rm "${mounts[@]}" -w /src \
  "$image" bash tests/run.sh ${args[@]+"${args[@]}"}
