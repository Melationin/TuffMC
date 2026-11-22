#pragma once
/// @file path_type.hpp
/// @brief 26.1 `PathType` 枚举与生物寻路代价惩罚表（`PathfindingMalusTable`）。

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace redstone {

/// 对应 26.1 `net.minecraft.world.level.pathfinder.PathType`。
/// 枚举顺序与默认惩罚值严格对齐原版 `PathType.java:3-31`。
enum class PathType : std::uint8_t {
  BLOCKED = 0,
  OPEN,
  WALKABLE,
  WALKABLE_DOOR,
  TRAPDOOR,
  POWDER_SNOW,
  ON_TOP_OF_POWDER_SNOW,
  FENCE,
  LAVA,
  WATER,
  WATER_BORDER,
  RAIL,
  UNPASSABLE_RAIL,
  FIRE_IN_NEIGHBOR,
  FIRE,
  DAMAGING_IN_NEIGHBOR,
  DAMAGING,
  DOOR_OPEN,
  DOOR_WOOD_CLOSED,
  DOOR_IRON_CLOSED,
  BREACH,
  LEAVES,
  STICKY_HONEY,
  COCOA,
  DAMAGE_CAUTIOUS,
  ON_TOP_OF_TRAPDOOR,
  BIG_MOBS_CLOSE_TO_DANGER,
  Count
};

inline constexpr std::size_t kPathTypeCount =
    static_cast<std::size_t>(PathType::Count);

/// 返回 26.1 `PathType.getMalus()` 定义的默认通行代价惩罚（负值表示不可通行）。
constexpr float defaultPathTypeMalus(PathType type) noexcept {
  switch (type) {
  case PathType::BLOCKED:
    return -1.0f;
  case PathType::OPEN:
    return 0.0f;
  case PathType::WALKABLE:
    return 0.0f;
  case PathType::WALKABLE_DOOR:
    return 0.0f;
  case PathType::TRAPDOOR:
    return 0.0f;
  case PathType::POWDER_SNOW:
    return -1.0f;
  case PathType::ON_TOP_OF_POWDER_SNOW:
    return 0.0f;
  case PathType::FENCE:
    return -1.0f;
  case PathType::LAVA:
    return -1.0f;
  case PathType::WATER:
    return 8.0f;
  case PathType::WATER_BORDER:
    return 8.0f;
  case PathType::RAIL:
    return 0.0f;
  case PathType::UNPASSABLE_RAIL:
    return -1.0f;
  case PathType::FIRE_IN_NEIGHBOR:
    return 8.0f;
  case PathType::FIRE:
    return 16.0f;
  case PathType::DAMAGING_IN_NEIGHBOR:
    return 8.0f;
  case PathType::DAMAGING:
    return -1.0f;
  case PathType::DOOR_OPEN:
    return 0.0f;
  case PathType::DOOR_WOOD_CLOSED:
    return -1.0f;
  case PathType::DOOR_IRON_CLOSED:
    return -1.0f;
  case PathType::BREACH:
    return 4.0f;
  case PathType::LEAVES:
    return -1.0f;
  case PathType::STICKY_HONEY:
    return 8.0f;
  case PathType::COCOA:
    return 0.0f;
  case PathType::DAMAGE_CAUTIOUS:
    return 0.0f;
  case PathType::ON_TOP_OF_TRAPDOOR:
    return 0.0f;
  case PathType::BIG_MOBS_CLOSE_TO_DANGER:
    return 4.0f;
  case PathType::Count:
    return -1.0f;
  }
  return -1.0f;
}

/// 返回调试可读的 `PathType` 名称字符串。
std::string_view pathTypeName(PathType type) noexcept;

/// 生物可覆写的寻路惩罚表（对应 26.1 `Mob.pathfindingMalus` 映射）。
/// 默认使用 `defaultPathTypeMalus` 初始化，供各生物品种按需覆盖（如烈焰人/溺尸/炽足兽）。
class PathfindingMalusTable {
public:
  constexpr PathfindingMalusTable() noexcept { reset(); }

  constexpr void reset() noexcept {
    for (std::size_t i = 0; i < kPathTypeCount; ++i) {
      malus_[i] = defaultPathTypeMalus(static_cast<PathType>(i));
    }
  }

  constexpr float get(PathType type) const noexcept {
    const auto idx = static_cast<std::size_t>(type);
    return idx < kPathTypeCount ? malus_[idx] : -1.0f;
  }

  constexpr void set(PathType type, float value) noexcept {
    const auto idx = static_cast<std::size_t>(type);
    if (idx < kPathTypeCount) {
      malus_[idx] = value;
    }
  }

private:
  std::array<float, kPathTypeCount> malus_{};
};

/// 进程内共享的只读默认惩罚表实例。
const PathfindingMalusTable &defaultPathfindingMalusTable() noexcept;

} // namespace redstone
