#!/bin/bash
set -eu
build=${1:-build-carpet}
if [ "$#" -gt 0 ]; then shift; fi
cmake -S "$(dirname "$0")/../.." -B "$build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DTUFF_BUILD_VANILLA_SERVER=ON \
  -DTUFF_UNITY_BUILD=OFF -DTUFF_MIXIN_TARGET=tuff_core \
  '-DTUFF_MIXIN_SOURCES=src/commands/command.cpp;src/world/block/entity/containers.cpp;src/world/entity/item/primed_tnt.cpp;src/world/entity/item/experience_orb.cpp;src/world/entity/explosion.cpp;src/world/block/blocks/mechanism_and_misc_blocks.cpp' \
  -DTUFF_MIXIN_MODS=mods/carpet "$@"
