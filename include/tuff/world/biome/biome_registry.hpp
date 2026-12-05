#pragma once
// 26.1 原版与自定义生物群系统一注册表（`BiomeRegistry` / `BiomeId`）及区段群系存储（`SectionBiomes`）。
// - 0..64 严格对齐原版 26.1 `assets/protocol775/biomes.tsv` 字典序编号，零锁 O(1) 名称回查；
// - 任意自定义/数据包群系经 `intern()` 动态分配 `>= 65` 的稳定 ID；
// - 所有均匀单群系区段共享全局单例 `SectionBiomes`，实现零堆分配；多群系区段调色板仅存 `BiomeId`（2 B/项）。

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tuff {

using BiomeId = std::uint16_t;

inline constexpr BiomeId kInvalidBiomeId = 0xFFFFu;
inline constexpr std::size_t kVanillaBiomeCount = 65u;

// 严格对齐 26.1 `assets/protocol775/biomes.tsv` 的 65 个原版生物群系编号。
enum class VanillaBiomeId : BiomeId {
  Badlands = 0,
  BambooJungle = 1,
  BasaltDeltas = 2,
  Beach = 3,
  BirchForest = 4,
  CherryGrove = 5,
  ColdOcean = 6,
  CrimsonForest = 7,
  DarkForest = 8,
  DeepColdOcean = 9,
  DeepDark = 10,
  DeepFrozenOcean = 11,
  DeepLukewarmOcean = 12,
  DeepOcean = 13,
  Desert = 14,
  DripstoneCaves = 15,
  EndBarrens = 16,
  EndHighlands = 17,
  EndMidlands = 18,
  ErodedBadlands = 19,
  FlowerForest = 20,
  Forest = 21,
  FrozenOcean = 22,
  FrozenPeaks = 23,
  FrozenRiver = 24,
  Grove = 25,
  IceSpikes = 26,
  JaggedPeaks = 27,
  Jungle = 28,
  LukewarmOcean = 29,
  LushCaves = 30,
  MangroveSwamp = 31,
  Meadow = 32,
  MushroomFields = 33,
  NetherWastes = 34,
  Ocean = 35,
  OldGrowthBirchForest = 36,
  OldGrowthPineTaiga = 37,
  OldGrowthSpruceTaiga = 38,
  PaleGarden = 39,
  Plains = 40,
  River = 41,
  Savanna = 42,
  SavannaPlateau = 43,
  SmallEndIslands = 44,
  SnowyBeach = 45,
  SnowyPlains = 46,
  SnowySlopes = 47,
  SnowyTaiga = 48,
  SoulSandValley = 49,
  SparseJungle = 50,
  StonyPeaks = 51,
  StonyShore = 52,
  SunflowerPlains = 53,
  Swamp = 54,
  Taiga = 55,
  TheEnd = 56,
  TheVoid = 57,
  WarmOcean = 58,
  WarpedForest = 59,
  WindsweptForest = 60,
  WindsweptGravellyHills = 61,
  WindsweptHills = 62,
  WindsweptSavanna = 63,
  WoodedBadlands = 64,
};

inline constexpr BiomeId kDefaultBiomeId =
    static_cast<BiomeId>(VanillaBiomeId::Plains);

// 静态只读 65 个原版群系名称表（按字典序排列，下标即 `BiomeId`）。
inline constexpr std::array<std::string_view, kVanillaBiomeCount>
    kVanillaBiomeNames = {
        "minecraft:badlands",
        "minecraft:bamboo_jungle",
        "minecraft:basalt_deltas",
        "minecraft:beach",
        "minecraft:birch_forest",
        "minecraft:cherry_grove",
        "minecraft:cold_ocean",
        "minecraft:crimson_forest",
        "minecraft:dark_forest",
        "minecraft:deep_cold_ocean",
        "minecraft:deep_dark",
        "minecraft:deep_frozen_ocean",
        "minecraft:deep_lukewarm_ocean",
        "minecraft:deep_ocean",
        "minecraft:desert",
        "minecraft:dripstone_caves",
        "minecraft:end_barrens",
        "minecraft:end_highlands",
        "minecraft:end_midlands",
        "minecraft:eroded_badlands",
        "minecraft:flower_forest",
        "minecraft:forest",
        "minecraft:frozen_ocean",
        "minecraft:frozen_peaks",
        "minecraft:frozen_river",
        "minecraft:grove",
        "minecraft:ice_spikes",
        "minecraft:jagged_peaks",
        "minecraft:jungle",
        "minecraft:lukewarm_ocean",
        "minecraft:lush_caves",
        "minecraft:mangrove_swamp",
        "minecraft:meadow",
        "minecraft:mushroom_fields",
        "minecraft:nether_wastes",
        "minecraft:ocean",
        "minecraft:old_growth_birch_forest",
        "minecraft:old_growth_pine_taiga",
        "minecraft:old_growth_spruce_taiga",
        "minecraft:pale_garden",
        "minecraft:plains",
        "minecraft:river",
        "minecraft:savanna",
        "minecraft:savanna_plateau",
        "minecraft:small_end_islands",
        "minecraft:snowy_beach",
        "minecraft:snowy_plains",
        "minecraft:snowy_slopes",
        "minecraft:snowy_taiga",
        "minecraft:soul_sand_valley",
        "minecraft:sparse_jungle",
        "minecraft:stony_peaks",
        "minecraft:stony_shore",
        "minecraft:sunflower_plains",
        "minecraft:swamp",
        "minecraft:taiga",
        "minecraft:the_end",
        "minecraft:the_void",
        "minecraft:warm_ocean",
        "minecraft:warped_forest",
        "minecraft:windswept_forest",
        "minecraft:windswept_gravelly_hills",
        "minecraft:windswept_hills",
        "minecraft:windswept_savanna",
        "minecraft:wooded_badlands",
};

// 区段 4x4x4 Quart 生物群系调色板容器（索引 `(qy * 4 + qz) * 4 + qx`，共 64 格）。
// - 调色板仅存 `BiomeId`（2 B/项），消除逐区段 `std::string` 堆分配；
// - `isSharedUniform == true` 表示该对象是 `BiomeRegistry::uniformSection()` 的不可变全局单例，
//   写入前必须由 `BiomePaletteContainer` 执行写时复制（CoW）。
struct SectionBiomes {
  std::vector<BiomeId> palette;
  std::array<std::uint8_t, 64> indices{};
  bool isSharedUniform = false;

  bool isUniform() const noexcept { return palette.size() <= 1u; }
  BiomeId biomeIdAt(std::size_t cell,
                    BiomeId fallback = kDefaultBiomeId) const noexcept {
    if (palette.empty())
      return fallback;
    if (palette.size() == 1u)
      return palette[0];
    const std::uint8_t pIdx = indices[cell & 63u];
    return pIdx < palette.size() ? palette[pIdx] : palette[0];
  }
};

// 线程安全的全局生物群系注册表：
// - 原版 0..64 查找与回查均无锁；
// - 自定义群系经 `intern()` 注册并长期保持 ID 与 `string_view` 地址稳定；
// - 缓存所有均匀单群系 `SectionBiomes` 单例供区块生成与运行态零拷贝共享。
class BiomeRegistry {
public:
  static BiomeRegistry &instance();

  // 无锁查找原版 0..64 群系（支持带或不带 `minecraft:` 前缀）；未命中返回 `kInvalidBiomeId`。
  static BiomeId findVanilla(std::string_view name) noexcept;

  // 查找已注册群系（含原版与自定义），不存在返回 `kInvalidBiomeId`。
  BiomeId find(std::string_view name) const noexcept;

  // 查找或注册群系并返回稳定 `BiomeId`；空字符串返回 `kDefaultBiomeId`（`minecraft:plains`）。
  BiomeId intern(std::string_view name);

  // 将 `BiomeId` 映射回规范化资源名（`id < 65` 完全无锁；非法 ID 回退 `minecraft:plains`）。
  std::string_view name(BiomeId id) const noexcept;

  // 返回当前已注册群系总数（至少为 `kVanillaBiomeCount = 65`）。
  std::size_t count() const noexcept;

  // 返回单群系不可变共享单例 `SectionBiomes`（原版 0..64 无锁、零堆分配）。
  std::shared_ptr<SectionBiomes> uniformSection(BiomeId id);
  std::shared_ptr<SectionBiomes> uniformSection(std::string_view name);

private:
  BiomeRegistry();

  struct TransparentStringHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view sv) const noexcept {
      return std::hash<std::string_view>{}(sv);
    }
    std::size_t operator()(const std::string &s) const noexcept {
      return std::hash<std::string_view>{}(s);
    }
  };

  struct TransparentStringEq {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept {
      return a == b;
    }
  };

  std::array<std::shared_ptr<SectionBiomes>, kVanillaBiomeCount>
      vanillaUniformSections_{};

  mutable std::shared_mutex customMutex_;
  std::vector<std::unique_ptr<std::string>> customNames_;
  std::vector<std::shared_ptr<SectionBiomes>> customUniformSections_;
  std::unordered_map<std::string_view, BiomeId, TransparentStringHash,
                     TransparentStringEq>
      customByName_;
};

// 便捷全局助手。
inline BiomeId internBiomeId(std::string_view name) {
  return BiomeRegistry::instance().intern(name);
}

inline BiomeId findBiomeId(std::string_view name) noexcept {
  return BiomeRegistry::instance().find(name);
}

inline std::string_view biomeName(BiomeId id) noexcept {
  return BiomeRegistry::instance().name(id);
}

inline std::shared_ptr<SectionBiomes> makeUniformSectionBiomes(BiomeId id) {
  return BiomeRegistry::instance().uniformSection(id);
}

inline std::shared_ptr<SectionBiomes>
makeUniformSectionBiomes(std::string_view name) {
  return BiomeRegistry::instance().uniformSection(name);
}

} // namespace tuff
