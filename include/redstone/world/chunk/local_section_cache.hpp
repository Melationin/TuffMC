#pragma once
// 栈上只读临时区段缓存：编译期固定 (NX, NY, NZ) 区段窗口，按起点一次性抓取覆盖到的
// BlockSection* 指针，供单次只读热点（爆炸、seenPercent、碰撞、射线等）零哈希、可内联地
// 判空与读取方块；零堆分配、平凡析构、不污染 World 成员。
// 生命周期约束：仅在地形只读阶段存活（期间不得调用 setBlock 或卸载区块）。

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
        for (int ly = 0; ly < NY; ++ly) {
          const BlockSection *sec =
              sections_[base + static_cast<std::size_t>(ly)];
          if (sec && !sec->hasOnlyAir()) {
            anyNonAir_ = true;
            if constexpr (kTotal <= 64u)
              nonAirMask_ |=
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

  bool isAllAir() const noexcept { return !anyNonAir_; }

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
    if (!anyNonAir_)
      return true;
    if constexpr (kTotal <= 64u) {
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
          if ((nonAirMask_ & (yBits << colBit)) != 0u)
            return false;
        }
      }
      return true;
    } else {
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
  bool anyNonAir_ = false;
  std::uint64_t nonAirMask_ = 0;
  std::array<const BlockSection *, kTotal> sections_{};
};

} // namespace redstone
