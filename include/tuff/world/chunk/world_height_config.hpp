#pragma once
// 编译期最大世界高度配置（默认 384 格 = 24 区段，对应原版主世界 -64..320）。
// 可通过 CMake `-DTUFF_MAX_WORLD_HEIGHT=<height>`（16 的正整数倍，上限 1024）调整；
// 区块区段数组、高度图位打包存储、雕刻掩码与生成期后处理表均据此采用编译期定长布局，
// 消除运行期高度维度的堆 `std::vector`。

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
