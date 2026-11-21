#pragma once
// 世界生成系统（World / Chunk Generation）顶层聚合头文件（阶段 G-0 起步）。
// 提供 26.1 12 阶段 `ChunkStatus` 状态机与 `ChunkPyramid` 依赖金字塔、
// `ProtoChunk` / `ImposterProtoChunk` 原型区块数据模型、以及 `WorldGenRegion` / `ChunkGenerator` 管线抽象。

#include "redstone/world/levelgen/aquifer.hpp"
#include "redstone/world/levelgen/biome_source.hpp"
#include "redstone/world/levelgen/carver.hpp"
#include "redstone/world/levelgen/chunk_generator.hpp"
#include "redstone/world/levelgen/chunk_status.hpp"
#include "redstone/world/levelgen/climate.hpp"
#include "redstone/world/levelgen/cubic_spline.hpp"
#include "redstone/world/levelgen/density_function.hpp"
#include "redstone/world/levelgen/feature.hpp"
#include "redstone/world/levelgen/jigsaw.hpp"
#include "redstone/world/levelgen/noise.hpp"
#include "redstone/world/levelgen/noise_chunk.hpp"
#include "redstone/world/levelgen/noise_chunk_generator.hpp"
#include "redstone/world/level/spawning/mobs_at.hpp"
#include "redstone/world/level/spawning/natural_spawner.hpp"
#include "redstone/world/levelgen/noise_router.hpp"
#include "redstone/world/levelgen/proto_chunk.hpp"
#include "redstone/world/levelgen/random_source.hpp"
#include "redstone/world/levelgen/structure.hpp"
#include "redstone/world/level/spawning/spawn_placement.hpp"
#include "redstone/world/levelgen/surface_rules.hpp"
#include "redstone/world/levelgen/value_providers.hpp"
#include "redstone/world/levelgen/worldgen_scheduler.hpp"
