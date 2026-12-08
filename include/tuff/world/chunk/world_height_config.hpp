#pragma once
// 编译期最大世界高度配置（默认 384 格 = 24 区段，对应原版主世界 -64..320）。
// 可通过 CMake `-DTUFF_MAX_WORLD_HEIGHT=<height>`（16 的正整数倍，上限 1024）调整；
// 区块区段数组、高度图位打包存储、雕刻掩码与生成期后处理表均据此采用编译期定长布局，
// 消除运行期高度维度的堆 `std::vector`。
//
// TODO(S4D-P1-11): TuffMC currently constrains runtime dimension height to the
// compile-time `TUFF_MAX_WORLD_HEIGHT` cap (default 384 blocks / 24 sections,
// hard compile-time ceiling 1024 blocks / 64 sections) because chunk sections,
// heightmaps, carving masks, 64-bit section dirty/random-tick bitmasks, and
// light storage use fixed-size inline arrays. In contrast, Java 26.1
// (`net.minecraft.world.level.dimension.DimensionType`, lines 48-52, 79-88,
// 109-120) dynamically allocates per-dimension section storage and accepts
// custom datapack dimensions across the full 12-bit packed-Y span:
// `MIN_Y = -2032` .. `MAX_Y = 2031` (`min_y` in [-2032, 2016] multiple of 16,
// `height` in [16, 4064] multiple of 16, `min_y + height <= 2032`, e.g. custom
// worlds up to 2032/4064 blocks tall). Supporting arbitrary 26.1 custom heights
// at runtime requires replacing fixed `kSectionCapacity` storage and 64-bit
// section masks with dynamic per-dimension section sizing.

#include <bit>
#include <cstddef>

#ifndef TUFF_MAX_WORLD_HEIGHT
#define TUFF_MAX_WORLD_HEIGHT 384
#endif

namespace tuff {

inline constexpr int kMaxWorldHeight = TUFF_MAX_WORLD_HEIGHT;
static_assert(kMaxWorldHeight >= 16 && (kMaxWorldHeight % 16) == 0,
              "TUFF_MAX_WORLD_HEIGHT must be a positive multiple of 16");
inline constexpr int kSectionCapacity = kMaxWorldHeight / 16;
static_assert(kSectionCapacity <= 64,
              "TUFF_MAX_WORLD_HEIGHT supports at most 64 sections (1024 blocks)");

constexpr int maxWorldHeightmapBits() noexcept {
  return static_cast<int>(std::bit_width(static_cast<unsigned>(kMaxWorldHeight)));
}

inline constexpr int kMaxHeightmapBits = maxWorldHeightmapBits();
inline constexpr std::size_t kMaxCarvingMaskWords =
    (static_cast<std::size_t>(256) * static_cast<std::size_t>(kMaxWorldHeight) +
     63u) >>
    6u;

} // namespace tuff
