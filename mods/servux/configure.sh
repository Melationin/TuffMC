#!/bin/bash
set -eu
build=${1:-build-servux}
if [ "$#" -gt 0 ]; then shift; fi
cmake -S "$(dirname "$0")/../.." -B "$build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DTUFF_BUILD_VANILLA_SERVER=ON \
  -DTUFF_UNITY_BUILD=OFF -DTUFF_MIXIN_TARGET=tuff_core \
  '-DTUFF_MIXIN_SOURCES=src/commands/command.cpp' \
  -DTUFF_MIXIN_MODS=mods/servux "$@"
