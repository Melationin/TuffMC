#pragma once
// 轻量级三维整格坐标与六向方位公共值类型（零 World/Entity 依赖）：
// 提供 `Direction` 及其反向/字符串转换、`Pos` 与 `PosHash`/`PosMap`，以及 64 位区块键打包辅助。
#include "tuff/core/flat_hash_map.hpp"

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace tuff {

// 六向方位枚举：严格保持与 `Facing` 相同的 `Down..East` 顺序，使 `directionOf()`
// 可直接重解释属性位域值而不经过字符串解析。
enum class Direction { Down, Up, North, South, West, East };

inline constexpr Direction opposite(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return Direction::Up;
  case Direction::Up:
    return Direction::Down;
  case Direction::North:
    return Direction::South;
  case Direction::South:
    return Direction::North;
  case Direction::West:
    return Direction::East;
  case Direction::East:
    return Direction::West;
  }
  return Direction::Down;
}

inline constexpr Direction directionFromString(std::string_view s) noexcept {
  if (s == "up")
    return Direction::Up;
  if (s == "north")
    return Direction::North;
  if (s == "south")
    return Direction::South;
  if (s == "west")
    return Direction::West;
  if (s == "east")
    return Direction::East;
  return Direction::Down;
}

inline constexpr std::string_view directionNameView(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return "down";
  case Direction::Up:
    return "up";
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  }
  return "down";
}

inline std::string directionName(Direction d) {
  return std::string(directionNameView(d));
}

// 三维整格方块坐标（对应原版 `BlockPos`）。
struct Pos {
  int x = 0, y = 0, z = 0;
  auto operator<=>(const Pos &) const = default;

  constexpr Pos offset(int dx, int dy, int dz) const noexcept {
    return {x + dx, y + dy, z + dz};
  }

  // 相邻格（对应 BlockPos.relative）。红石/形状更新热路径每次更新都要调用多次，
  // 因此内联在头文件里，避免每 tick 上百万次跨 TU 调用。
  constexpr Pos relative(Direction d) const noexcept {
    switch (d) {
    case Direction::Down:
      return {x, y - 1, z};
    case Direction::Up:
      return {x, y + 1, z};
    case Direction::North:
      return {x, y, z - 1};
    case Direction::South:
      return {x, y, z + 1};
    case Direction::West:
      return {x - 1, y, z};
    case Direction::East:
      return {x + 1, y, z};
    }
    return *this;
  }
};

// 与计划刻哈希键保持一致的坐标混合哈希：低位直接决定哈希桶索引，
// 因此通过三路大素数乘法异或链与高低位折叠打散相邻方块坐标，减少桶碰撞。
struct PosHash {
  std::uint64_t operator()(const Pos &p) const noexcept {
    std::uint64_t hash =
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) *
        0x9E3779B97F4A7C15ull;
    hash ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.y)) *
            0xC2B2AE3D27D4EB4Full;
    hash ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.z)) *
            0x165667B19E3779F9ull;
    return hash ^ (hash >> 32);
  }
};

// 以 `Pos` 为键的扁平开放寻址哈希表：原版中 `LevelChunk.blockEntities` 与
// `tickersInLevel` 使用 `Object2ObjectOpenHashMap` 而非有序树映射，使用 `FlatHashMap`
// 可避免红黑树节点堆分配并提升热路径局部性。
template <class T> using PosMap = FlatHashMap<Pos, T, PosHash>;

inline constexpr std::uint64_t packChunkKey(int x, int z) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
         static_cast<std::uint32_t>(z);
}

inline constexpr std::uint64_t chunkKeyForPos(Pos pos) noexcept {
  return packChunkKey(pos.x >> 4, pos.z >> 4);
}

} // namespace tuff
