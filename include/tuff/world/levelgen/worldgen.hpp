#pragma once
// 世界生成系统（World / Chunk Generation）顶层聚合头文件（阶段 G-0 起步）。
// 提供 26.1 12 阶段 `ChunkStatus` 状态机与 `ChunkPyramid` 依赖金字塔、
// `ProtoChunk` / `ImposterProtoChunk` 原型区块数据模型、以及 `WorldGenRegion` / `ChunkGenerator` 管线抽象。

#include "tuff/world/levelgen/aquifer.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/carver.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/chunk_status.hpp"
#include "tuff/world/levelgen/climate.hpp"
#include "tuff/world/levelgen/cubic_spline.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/levelgen/feature.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise.hpp"
#include "tuff/world/levelgen/noise_chunk.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/level/spawning/mobs_at.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/levelgen/surface_rules.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include "tuff/world/levelgen/worldgen_scheduler.hpp"
