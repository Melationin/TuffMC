#pragma once
// 对齐 Minecraft Java Edition 26.1 `net.minecraft.world.entity.MobCategory`。
// 8 个生物类别既是 `EntityType` 的静态分类，也是运行期自然刷怪的全局/局域配额维度
//（`NaturalSpawner.SpawnState`、`LocalMobCapCalculator`、`Mob.checkDespawn`）。
// 之所以把类别表做成编译期常量而不是从资产加载，是因为原版该表同样硬编码在枚举构造器里，
// 资产目录（assets/worldgen26_1）只引用类别名，不定义数值。
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace redstone {

// 枚举顺序严格对齐 `MobCategory.java` 的声明顺序；该顺序同时决定
// `MobCategory.CODEC`（`StringRepresentable.fromEnum`）与 `Codec.simpleMap` 的序列化顺序，
// 因此群系 `spawners` 对象按此顺序遍历可与原版保持一致的稳定序。
enum class MobCategory : std::uint8_t {
  Monster = 0,
  Creature = 1,
  Ambient = 2,
  Axolotls = 3,
  UndergroundWaterCreature = 4,
  WaterCreature = 5,
  WaterAmbient = 6,
  Misc = 7,
};

inline constexpr std::size_t kMobCategoryCount = 8;

inline constexpr std::array<MobCategory, kMobCategoryCount> kMobCategories = {
    MobCategory::Monster,
    MobCategory::Creature,
    MobCategory::Ambient,
    MobCategory::Axolotls,
    MobCategory::UndergroundWaterCreature,
    MobCategory::WaterCreature,
    MobCategory::WaterAmbient,
    MobCategory::Misc,
};

// 单类别元数据，字段与取值严格取自 `MobCategory.java`：
//   MONSTER("monster", 70, false, false, 128)
//   CREATURE("creature", 10, true, true, 128)
//   AMBIENT("ambient", 15, true, false, 128)
//   AXOLOTLS("axolotls", 5, true, false, 128)
//   UNDERGROUND_WATER_CREATURE("underground_water_creature", 5, true, false, 128)
//   WATER_CREATURE("water_creature", 5, true, false, 128)
//   WATER_AMBIENT("water_ambient", 20, true, false, 64)
//   MISC("misc", -1, true, true, 128)
// `noDespawnDistance` 在原版是固定常量 32（构造器不接受该参数）。
struct MobCategorySettings {
  std::string_view name;
  int maxInstancesPerChunk;
  bool friendly;
  bool persistent;
  int despawnDistance;
  int noDespawnDistance;
};

inline constexpr std::array<MobCategorySettings, kMobCategoryCount>
    kMobCategorySettingsTable = {{
        {"monster", 70, false, false, 128, 32},
        {"creature", 10, true, true, 128, 32},
        {"ambient", 15, true, false, 128, 32},
        {"axolotls", 5, true, false, 128, 32},
        {"underground_water_creature", 5, true, false, 128, 32},
        {"water_creature", 5, true, false, 128, 32},
        {"water_ambient", 20, true, false, 64, 32},
        {"misc", -1, true, true, 128, 32},
    }};

constexpr std::size_t mobCategoryIndex(MobCategory category) noexcept {
  return static_cast<std::size_t>(category);
}

constexpr const MobCategorySettings &
mobCategorySettings(MobCategory category) noexcept {
  return kMobCategorySettingsTable[mobCategoryIndex(category)];
}

constexpr std::string_view mobCategoryName(MobCategory category) noexcept {
  return mobCategorySettings(category).name;
}

constexpr std::optional<MobCategory>
mobCategoryFromName(std::string_view name) noexcept {
  for (const MobCategory category : kMobCategories) {
    if (mobCategoryName(category) == name)
      return category;
  }
  return std::nullopt;
}

// 对应 `NaturalSpawner.MAGIC_NUMBER = (int)Math.pow(17.0, 2.0)`：
// 全局上限 = `max * spawnableChunkCount / 289`（整数除法，与原版一致向下取整）。
inline constexpr int kMobSpawnMagicNumber = 289;

// `NaturalSpawner.SpawnState.canSpawnForCategoryGlobal` 的纯函数形式：
// `mobCount + 1 <= maxInstancesPerChunk * spawnableChunkCount / 289`。
// `MISC` 的 `max` 为 -1，故 `MISC` 恒为 false；原版刷怪类别列表本身也排除 `MISC`
//（`SPAWNING_CATEGORIES` 过滤掉 `MobCategory.MISC`），此处保持同样的不可刷语义。
constexpr bool mobCategoryWithinGlobalCap(MobCategory category, int mobCount,
                                          int spawnableChunkCount) noexcept {
  const int cap = mobCategorySettings(category).maxInstancesPerChunk *
                  spawnableChunkCount / kMobSpawnMagicNumber;
  return mobCount + 1 <= cap;
}

} // namespace redstone

