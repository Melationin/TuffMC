#pragma once
// 栈上临时区段窗口缓存：编译期固定 (NX, NY, NZ) 区段窗口，按起点一次性抓取覆盖到的
// BlockSection* 指针，供热点（爆炸、seenPercent、碰撞、射线等）零哈希、可内联地判空与
// 读取方块；零堆分配、平凡析构、不污染 World 成员。
// 生命周期约束：
//   - 逐格读（getStateId / getBlock / sectionAt）与 isAllAir* 都在每次调用时现读区段
//     （storage 指针、nonEmpty 计数），因此同一线程内可以跨 setBlock、调色板扩容、
//     removeBlock 使用；
//   - 不得跨区块卸载/重载存活：chunk 释放后窗口里的 BlockSection* 会悬空。

#include "redstone/world/chunk/chunk_section.hpp"
#include "redstone/world/level/engine.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace redstone {

template <int NX, int NY, int NZ>
class LocalSectionCache {
  static_assert(NX > 0 && NY > 0 && NZ > 0, "LocalSectionCache dimensions must be positive");

public:
  static constexpr int kNX = NX;
  static constexpr int kNY = NY;
  static constexpr int kNZ = NZ;
  static constexpr std::size_t kTotal =
      static_cast<std::size_t>(NX) * static_cast<std::size_t>(NY) *
      static_cast<std::size_t>(NZ);

  // 以包含 (minX, minY, minZ) 的区段为原点，抓取 [sx0..sx0+NX), [sy0..sy0+NY), [sz0..sz0+NZ)。
  LocalSectionCache(const World &world, int minX, int minY, int minZ)
      : world_(&world),
        worldMinY_(world.minY()),
        worldMaxY_(world.maxY()),
        sx0_(minX >> 4),
        sy0_((minY - worldMinY_) >> 4),
        sz0_(minZ >> 4) {
    const int sy1 = sy0_ + NY - 1;
    for (int lx = 0; lx < NX; ++lx) {
      for (int lz = 0; lz < NZ; ++lz) {
        const std::size_t base =
            (static_cast<std::size_t>(lx) * static_cast<std::size_t>(NZ) +
             static_cast<std::size_t>(lz)) *
            static_cast<std::size_t>(NY);
        world.fillSectionColumn(sx0_ + lx, sz0_ + lz, sy0_, sy1,
                                sections_.data() + base);
        if constexpr (kTotal <= 64u) {
          // 只记录“构造时已知非空气”的提示位，不是权威状态：查询时仍会现读
          // 被覆盖区段的 nonEmpty，见 isAllAirInBox。
          for (int ly = 0; ly < NY; ++ly) {
            const BlockSection *sec =
                sections_[base + static_cast<std::size_t>(ly)];
            if (sec && !sec->hasOnlyAir())
              nonAirAtBuildMask_ |=
                  (std::uint64_t{1} << (base + static_cast<std::size_t>(ly)));
          }
        }
      }
    }
  }

  // 以给定方块中心居中对齐区段窗口（适合爆炸等以某点为中心对称扩散的查询）。
  static LocalSectionCache centeredAt(const World &world, int centerX,
                                      int centerY, int centerZ) {
    const int sx0 = (centerX >> 4) - (NX / 2);
    const int sy0 = ((centerY - world.minY()) >> 4) - (NY / 2);
    const int sz0 = (centerZ >> 4) - (NZ / 2);
    return LocalSectionCache(world, sx0 << 4, world.minY() + (sy0 << 4),
                             sz0 << 4);
  }

  // 从浮点包围盒最小角构造（适合实体移动/碰撞等查询）。
  static LocalSectionCache fromBox(const World &world, const Aabb &box) {
    return LocalSectionCache(world, static_cast<int>(std::floor(box.minX)),
                             static_cast<int>(std::floor(box.minY)),
                             static_cast<int>(std::floor(box.minZ)));
  }

  // 窗口当前是否全空气：每次调用现读各区段的 nonEmpty，因此写入/删除都能立即反映。
  bool isAllAir() const noexcept {
    for (const BlockSection *sec : sections_)
      if (sec && !sec->hasOnlyAir())
        return false;
    return true;
  }

  bool isAllAirInBox(int x0, int y0, int z0, int x1, int y1,
                     int z1) const noexcept {
    if (x0 > x1 || y0 > y1 || z0 > z1)
      return true;
    const int lx0 = (x0 >> 4) - sx0_;
    const int lx1 = (x1 >> 4) - sx0_;
    const int ly0 = ((y0 - worldMinY_) >> 4) - sy0_;
    const int ly1 = ((y1 - worldMinY_) >> 4) - sy0_;
    const int lz0 = (z0 >> 4) - sz0_;
    const int lz1 = (z1 >> 4) - sz0_;
    if (lx0 < 0 || lx1 >= NX || ly0 < 0 || ly1 >= NY || lz0 < 0 || lz1 >= NZ)
      return false;
    // 快路径：被覆盖区段在构造时就已知非空气 -> 直接 false（O(区段数) 的位与）。
    if (boxHitsKnownNonAir(lx0, ly0, lz0, lx1, ly1, lz1))
      return false;
    // 慢路径：这些区段在构造时都是空气，必须现读 nonEmpty，覆盖构造之后的写入。
    for (int lx = lx0; lx <= lx1; ++lx) {
      for (int lz = lz0; lz <= lz1; ++lz) {
        const std::size_t base =
            (static_cast<std::size_t>(lx) * static_cast<std::size_t>(NZ) +
             static_cast<std::size_t>(lz)) *
            static_cast<std::size_t>(NY);
        for (int ly = ly0; ly <= ly1; ++ly) {
          const BlockSection *sec =
              sections_[base + static_cast<std::size_t>(ly)];
          if (sec && !sec->hasOnlyAir())
            return false;
        }
      }
    }
    return true;
  }

  bool contains(int x, int y, int z) const noexcept {
    const int lx = (x >> 4) - sx0_;
    const int ly = ((y - worldMinY_) >> 4) - sy0_;
    const int lz = (z >> 4) - sz0_;
    return static_cast<unsigned>(lx) < static_cast<unsigned>(NX) &&
           static_cast<unsigned>(ly) < static_cast<unsigned>(NY) &&
           static_cast<unsigned>(lz) < static_cast<unsigned>(NZ);
  }

  const BlockSection *sectionAt(int x, int y, int z) const noexcept {
    if (y < worldMinY_ || y >= worldMaxY_)
      return nullptr;
    const int lx = (x >> 4) - sx0_;
    const int ly = ((y - worldMinY_) >> 4) - sy0_;
    const int lz = (z >> 4) - sz0_;
    if (static_cast<unsigned>(lx) < static_cast<unsigned>(NX) &&
        static_cast<unsigned>(ly) < static_cast<unsigned>(NY) &&
        static_cast<unsigned>(lz) < static_cast<unsigned>(NZ)) {
      return sections_[(static_cast<std::size_t>(lx) *
                            static_cast<std::size_t>(NZ) +
                        static_cast<std::size_t>(lz)) *
                           static_cast<std::size_t>(NY) +
                       static_cast<std::size_t>(ly)];
    }
    return world_->loadedSectionAt({x, y, z});
  }

  bool isLoaded(int x, int y, int z) const noexcept {
    return sectionAt(x, y, z) != nullptr;
  }

  BlockState::Id getStateId(int x, int y, int z) const noexcept {
    const BlockSection *sec = sectionAt(x, y, z);
    if (!sec || sec->hasOnlyAir())
      return 0;
    return sec->get(((y & 15) << 8) | ((z & 15) << 4) | (x & 15));
  }

  BlockState getBlock(int x, int y, int z) const noexcept {
    return BlockState::fromId(getStateId(x, y, z));
  }

  const World &world() const noexcept { return *world_; }

private:
  const World *world_ = nullptr;
  int worldMinY_ = 0;
  int worldMaxY_ = 0;
  int sx0_ = 0, sy0_ = 0, sz0_ = 0;
  // 被查询盒覆盖的区段里，是否有构造时就已知非空气的（仅 kTotal <= 64 时有位掩码）。
  bool boxHitsKnownNonAir(int lx0, int ly0, int lz0, int lx1, int ly1,
                          int lz1) const noexcept {
    if constexpr (kTotal > 64u) {
      (void)lx0;
      (void)ly0;
      (void)lz0;
      (void)lx1;
      (void)ly1;
      (void)lz1;
      return false;
    } else {
      if (nonAirAtBuildMask_ == 0u)
        return false;
      const int yWidth = ly1 - ly0 + 1;
      const std::uint64_t yBits =
          (yWidth >= 64 ? ~std::uint64_t{0}
                        : ((std::uint64_t{1} << yWidth) - 1u))
          << ly0;
      for (int lx = lx0; lx <= lx1; ++lx) {
        for (int lz = lz0; lz <= lz1; ++lz) {
          const std::size_t colBit =
              (static_cast<std::size_t>(lx) * static_cast<std::size_t>(NZ) +
               static_cast<std::size_t>(lz)) *
              static_cast<std::size_t>(NY);
          if ((nonAirAtBuildMask_ & (yBits << colBit)) != 0u)
            return true;
        }
      }
      return false;
    }
  }

  // 构造时的“已知非空气区段”提示位（仅 kTotal <= 64 时维护）：位为 1 只说明
  // 构造时该区段非空气，查询据此保守返回 false（哪怕之后被删空，只是多走慢路径）；
  // 位为 0 的区段一律现读 nonEmpty，因此构造之后的写入也能被看到。
  std::uint64_t nonAirAtBuildMask_ = 0;
  std::array<const BlockSection *, kTotal> sections_{};
};

} // namespace redstone
