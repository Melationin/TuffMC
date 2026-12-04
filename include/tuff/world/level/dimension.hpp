#pragma once
// 维度类型规格、维度标识解析与原版 26.1 维度目录布局工具。
// 用于统一描述 Overworld / Nether / End 及自定义维度的高度范围、环境规则与磁盘存储路径。
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

inline constexpr int kDimensionMinHeight = 16;
inline constexpr int kDimensionYSize = (1 << 12) - 32; // 对应 BlockPos.PACKED_Y_LENGTH = 12 位的最大 Y 跨度
inline constexpr int kDimensionMaxY = (kDimensionYSize >> 1) - 1;
inline constexpr int kDimensionMinY = kDimensionMaxY - kDimensionYSize + 1;

// 对应 26.1 `DimensionType.MonsterSettings#monsterSpawnLightTest` 的 `IntProvider` 取值。
// 26.1 数据里该字段只有两种形态：
//   * `UniformInt(min_inclusive, max_inclusive)` —— 主世界 / overworld_caves：0..7
//   * `ConstantInt(value)`                     —— 下界：7；末地：15
// 之所以只建模这两种形态而不引入通用 `IntProvider` 抽象，是因为
// `DimensionType.MonsterSettings.CODEC` 的取值空间就是 `IntProviders.codec(0, 15)`，
// 而 26.1 的全部内置维度都只用这两个 provider。
struct MonsterSpawnLightTest {
  // true 表示 `UniformInt`，false 表示 `ConstantInt`。
  bool uniform = false;
  int minInclusive = 0;
  int maxInclusive = 0;

  static constexpr MonsterSpawnLightTest uniformBetween(int minInclusive,
                                                        int maxInclusive) {
    return MonsterSpawnLightTest{true, minInclusive, maxInclusive};
  }
  static constexpr MonsterSpawnLightTest constant(int value) {
    return MonsterSpawnLightTest{false, value, value};
  }

  // 对应 `IntProvider.sample(RandomSource)`：
  // `UniformInt.sample` = `Mth.randomBetweenInclusive` = `nextInt(max - min + 1) + min`，
  // `ConstantInt.sample` 恒为常量。以模板参数接收随机源，避免 dimension.hpp
  // 反向依赖 engine_types.hpp 中的 `Random`。
  template <class RandomT> int sample(RandomT &random) const {
    if (!uniform || maxInclusive <= minInclusive)
      return minInclusive;
    return random.nextInt(maxInclusive - minInclusive + 1) + minInclusive;
  }

  // 对应 `IntProvider.maxInclusive()`：`UniformInt` 返回 `max_inclusive`，
  // `ConstantInt` 返回其常量值（此处 `minInclusive == maxInclusive == value`）。
  constexpr int maxValue() const noexcept {
    return uniform ? maxInclusive : minInclusive;
  }
  friend bool operator==(const MonsterSpawnLightTest &,
                         const MonsterSpawnLightTest &) = default;
};

// 对应 26.1 `DimensionType.MonsterSettings`：
//   * `monsterSpawnLightTest`        —— 局部原始亮度上界（`Monster.isDarkEnoughToSpawn`）
//   * `monsterSpawnBlockLightLimit`  —— 方块光硬上限（`< 15` 时才参与判定）
// 26.1 内置值：主世界 `UniformInt(0, 7)/0`、下界 `ConstantInt(7)/15`、末地 `ConstantInt(15)/0`。
struct MonsterSettings {
  MonsterSpawnLightTest monsterSpawnLightTest;
  int monsterSpawnBlockLightLimit = 0;

  friend bool operator==(const MonsterSettings &,
                         const MonsterSettings &) = default;
};

// 对应 26.1 `net.minecraft.world.attribute.BedRule`。
enum class BedRuleCondition : std::uint8_t {
  Always = 0,
  WhenDark = 1,
  Never = 2,
};

struct BedRuleSpec {
  BedRuleCondition canSleep = BedRuleCondition::WhenDark;
  BedRuleCondition canSetSpawn = BedRuleCondition::Always;
  bool explodes = false;

  static constexpr BedRuleSpec canSleepWhenDark() noexcept {
    return BedRuleSpec{BedRuleCondition::WhenDark, BedRuleCondition::Always,
                       false};
  }
  static constexpr BedRuleSpec explodeRule() noexcept {
    return BedRuleSpec{BedRuleCondition::Never, BedRuleCondition::Never, true};
  }
  friend bool operator==(const BedRuleSpec &, const BedRuleSpec &) = default;
};

// 对齐原版 26.1 `net.minecraft.world.level.dimension.DimensionType`。
// 集中保存维度的纵向边界、光照与环境规则，使核心模拟、存档读写与传送逻辑无需硬编码维度分支。
struct DimensionTypeSpec {
  std::string id = "minecraft:overworld";
  bool hasFixedTime = false;
  bool hasSkyLight = true;
  bool hasCeiling = false;
  bool hasEnderDragonFight = false;
  double coordinateScale = 1.0;
  int minY = -64;
  int height = 384;
  int logicalHeight = 384;
  float ambientLight = 0.0f;
  bool waterEvaporates = false;
  bool fastLava = false;
  std::string defaultClock = "minecraft:overworld";
  std::string infiniburn = "minecraft:infiniburn_overworld";
  int defaultSeaLevel = 63;
  float defaultBaseSkyLightLevel = 15.0f;
  bool hasWeather = true;
  bool customSpawnersEnabled = true;
  bool netherPortalSpawnsPiglins = true;
  bool bedWorks = true;
  // 26.1 `DimensionType.monsterSettings`。`DimensionType.MonsterSettings.CODEC` 是
  // `dimension_type` JSON 的 `monster_spawn_light_level` / `monster_spawn_block_light_limit`
  // 两个必填字段；本仓库尚无 `dimension_type` JSON 解析器（见 docs/spawn/
  // mob_spawning_implementation.md 的 TODO），因此内置维度直接在下面四个
  // `*DimensionType()` 常量里给出，自定义维度只能由调用方显式设置。
  MonsterSettings monsterSettings;
  // 26.1 `EnvironmentAttributes`（`DimensionTypes.java` & `EnvironmentAttributes.java`）。
  BedRuleSpec bedRule = BedRuleSpec::canSleepWhenDark();
  bool respawnAnchorWorks = false;
  bool canStartRaid = true;
  float skyLightFactor = 1.0f;
  bool increasedFireBurnout = false;
  bool snowGolemMelts = false;
  bool piglinsZombify = true;
  std::optional<bool> eyeblossomOpen = std::nullopt;

  constexpr int maxY() const noexcept { return minY + height; }
  constexpr int sectionCount() const noexcept { return height >> 4; }
  bool operator==(const DimensionTypeSpec &) const = default;
};

// 26.1 `net.minecraft.world.attribute.EnvironmentAttributes` 查询辅助：
// 合并维度级默认属性、时钟时间线（Overworld）与原版生物群系覆写。
namespace EnvironmentAttributes {

bool increasedFireBurnout(const DimensionTypeSpec &dim,
                          std::string_view biomeId) noexcept;
bool snowGolemMelts(const DimensionTypeSpec &dim,
                    std::string_view biomeId) noexcept;
constexpr bool piglinsZombify(const DimensionTypeSpec &dim) noexcept {
  return dim.piglinsZombify;
}
std::optional<bool> eyeblossomOpen(const DimensionTypeSpec &dim,
                                   std::int64_t dayTime) noexcept;
float turtleEggHatchChance(const DimensionTypeSpec &dim,
                           std::int64_t dayTime) noexcept;

} // namespace EnvironmentAttributes

// 拆分为命名空间与路径后的维度标识符（如 `minecraft` / `overworld`）。
struct DimensionId {
  std::string ns;
  std::string path;
};

// 维度注册项：将维度实例 ID 与其引用的维度类型 ID 及解析后的规格绑定在一起。
struct DimensionStem {
  std::string id;
  std::string typeId;
  DimensionTypeSpec type;

  bool operator==(const DimensionStem &) const = default;
};

// 内置原版 26.1 `DimensionTypes` 定义。
const DimensionTypeSpec &overworldDimensionType();
const DimensionTypeSpec &overworldCavesDimensionType();
const DimensionTypeSpec &netherDimensionType();
const DimensionTypeSpec &endDimensionType();
std::optional<DimensionTypeSpec> findBuiltinDimensionType(std::string_view id);

// 原版 26.1 `DimensionType` 合法性校验（Y 边界、16 的倍数约束以及坐标缩放比例）。
void validateDimensionType(const DimensionTypeSpec &spec);
// 引擎容量约束校验：在原版规则基础上额外校验区段数不超过 `World` 固定区段容量上限，防止内联存储越界。
void validateEngineDimensionType(const DimensionTypeSpec &spec, int maxSections = 24);

// 计算跨维度传送时的水平坐标缩放比例（`from.coordinateScale / to.coordinateScale`）。
double teleportationScale(const DimensionTypeSpec &from,
                          const DimensionTypeSpec &to) noexcept;

// 将 `"<ns>:<path>"` 或裸 `"<path>"` 规范化为 `"<ns>:<path>"`（默认补全 `minecraft:`），
// 校验字符合法性并禁止 `"."` / `".."` 路径穿越片段。
std::string normalizeDimensionId(std::string_view raw);
DimensionId parseDimensionId(std::string_view raw);

// 原版 26.1 三大默认维度的标准注册表顺序（`overworld`、`the_nether`、`the_end`）。
std::vector<DimensionStem> defaultDimensionStems();
// 按确定性顺序排列维度注册项：依次为 `overworld`、`the_nether`、`the_end`，其余按字典序排列。
void sortDimensionStems(std::vector<DimensionStem> &stems);

// 原版 26.1 标准维度存储目录（`<worldDir>/dimensions/<ns>/<path>`）。
std::filesystem::path dimensionStorageDirectory(const std::filesystem::path &worldDir,
                                                std::string_view dimensionId);
// 解析维度根目录：优先检查标准的 `dimensions/<ns>/<path>`，若旧版位置（`<worldDir>`、`DIM-1` 或 `DIM1`）存在 `region/` 则回退兼容。
std::filesystem::path dimensionRootDirectory(const std::filesystem::path &worldDir,
                                             std::string_view dimensionId);
std::filesystem::path dimensionRegionDirectory(const std::filesystem::path &worldDir,
                                               std::string_view dimensionId);
// 给定区域目录（`.../region`），反推其所属维度的数据根目录。
std::filesystem::path
resolveDimensionDataDirectory(const std::filesystem::path &regionDirectory);

} // namespace tuff
