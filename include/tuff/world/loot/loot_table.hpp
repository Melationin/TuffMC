#pragma once
/// @file loot_table.hpp
/// @brief 26.1 战利品表紧凑运行时 IR：`LootTable`、`LootPool`、`LootEntry`、
/// `LootConditionNode` 与 `LootFunctionNode`。
///
/// 源码对照：`net.minecraft.world.level.storage.loot.{LootTable,LootPool}`、
/// `entries/*.java`、`predicates/*.java`、`functions/*.java`。

#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/entity_data.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/number_provider.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff {

class Block;
struct ContainerBlockEntity;
class Item;

/// 整数范围匹配器（对应 `net.minecraft.advancements.criterion.MinMaxBounds.Ints`）。
struct IntBoundsIR {
  std::optional<int> min;
  std::optional<int> max;

  bool isAny() const noexcept { return !min.has_value() && !max.has_value(); }
  bool matches(int value) const noexcept {
    if (min.has_value() && value < *min)
      return false;
    if (max.has_value() && value > *max)
      return false;
    return true;
  }
};

/// 浮点范围匹配器（对应 `net.minecraft.advancements.criterion.MinMaxBounds.Doubles`）。
struct DoubleBoundsIR {
  std::optional<double> min;
  std::optional<double> max;

  bool isAny() const noexcept { return !min.has_value() && !max.has_value(); }
  bool matches(double value) const noexcept {
    if (min.has_value() && value < *min)
      return false;
    if (max.has_value() && value > *max)
      return false;
    return true;
  }
};

/// 26.1 `LevelBasedValue` IR（用于 `random_chance_with_enchanted_bonus`）。
struct LevelBasedValueIR {
  enum class Kind : std::uint8_t {
    Constant = 0,
    Linear,
    Lookup,
    Clamped,
    Fraction,
    LevelsSquared,
    Exponent,
  };

  Kind kind = Kind::Constant;
  float a = 0.0f; // Constant: value; Linear: base; Clamped: min; LevelsSquared: added
  float b = 0.0f; // Linear: per_level_above_first; Clamped: max
  std::vector<float> lookupValues;
  std::shared_ptr<const LevelBasedValueIR> first;
  std::shared_ptr<const LevelBasedValueIR> second;

  float calculate(int level) const noexcept;
};

/// 26.1 `StatePropertiesPredicate.PropertyMatcher` IR（支持精确值与 min/max 区间）。
struct StatePropertyMatcher {
  std::string name;
  std::optional<std::string> exact;
  std::optional<std::string> minValue;
  std::optional<std::string> maxValue;
};

/// 26.1 `EnchantmentPredicate` IR。
struct EnchantmentPredicateIR {
  std::optional<std::string> enchantmentTag;
  std::vector<std::string> enchantmentIds;
  IntBoundsIR levels;
};

/// 26.1 `ItemPredicate` IR（用于 `match_tool` 与 `entity_properties.equipment`）。
struct ItemPredicateIR {
  std::optional<std::string> itemTag;
  std::vector<std::string> itemIds;
  IntBoundsIR count;
  std::vector<EnchantmentPredicateIR> enchantments;
  std::vector<EnchantmentPredicateIR> storedEnchantments;
  std::optional<IntBoundsIR> damage;
  std::optional<IntBoundsIR> durability;
  std::optional<std::string> exactCustomName;
  std::optional<std::string> exactPotionId;
  bool hasUnsupportedMatcher = false;
};

/// 26.1 `LocationPredicate` IR（用于 `location_check` 与 `entity_properties` 位置子句）。
struct LocationPredicateIR {
  std::optional<DoubleBoundsIR> posX;
  std::optional<DoubleBoundsIR> posY;
  std::optional<DoubleBoundsIR> posZ;
  std::optional<std::string> biomeTag;
  std::vector<std::string> biomes;
  std::optional<std::string> dimension;
  std::optional<bool> canSeeSky;
  std::optional<bool> smokey;
  std::optional<IntBoundsIR> light;
  bool hasBlock = false;
  std::optional<std::string> blockTag;
  std::vector<std::string> blockIds;
  std::vector<StatePropertyMatcher> blockState;
  bool hasFluid = false;
  std::optional<std::string> fluidTag;
  std::vector<std::string> fluidIds;
  std::vector<StatePropertyMatcher> fluidState;
  bool hasUnsupported = false;
};

/// 实体装备槽位键（与 `EquipmentSlot` 顺序对齐）。
enum class LootEquipSlot : std::uint8_t {
  MainHand = 0,
  OffHand = 1,
  Feet = 2,
  Legs = 3,
  Chest = 4,
  Head = 5,
  Body = 6,
  Saddle = 7,
};

/// 26.1 `LootContext.EntityTarget`。
enum class LootEntityTarget : std::uint8_t {
  This = 0,
  Attacker = 1,
  DirectAttacker = 2,
  AttackingPlayer = 3,
};

/// 26.1 `DataComponentExactPredicate` 单条期望值（保留 JSON 原始类型与结构，不经有损字符串化）。
struct EntityComponentValueIR {
  enum class Kind : std::uint8_t {
    String = 0,
    Bool,
    Number,
    JsonObject,
    JsonArray,
    Null,
  };

  Kind kind = Kind::String;
  std::string stringValue;
  bool boolValue = false;
  double numberValue = 0.0;
  bool isInteger = false;
  std::int64_t integerValue = 0;
  std::string textComponentPlain;
  std::string rawJson;
  std::optional<nbt::Tag> nbtValue;
};

/// 26.1 `EntityPredicate` IR（用于 `entity_properties` 与 `damage_source_properties`）。
struct EntityPredicateIR {
  std::optional<std::string> entityTypeTag;
  std::vector<std::string> entityTypes;
  std::optional<bool> isOnFire;
  std::optional<bool> isSneaking;
  std::optional<bool> isSprinting;
  std::optional<bool> isSwimming;
  std::optional<bool> isBaby;
  std::optional<bool> isOnGround;
  std::optional<bool> isFlying;
  std::optional<bool> isInWater;
  std::vector<std::pair<LootEquipSlot, ItemPredicateIR>> equipment;
  std::optional<LocationPredicateIR> location;
  std::optional<LocationPredicateIR> steppingOn;
  std::optional<LocationPredicateIR> movementAffectedBy;
  std::optional<int> periodicTick;
  std::shared_ptr<const EntityPredicateIR> vehicle;
  std::shared_ptr<const EntityPredicateIR> passenger;
  std::shared_ptr<const EntityPredicateIR> targetedEntity;
  std::string typeSpecificType;
  IntBoundsIR slimeSize;
  std::optional<bool> sheepSheared;
  std::optional<bool> raiderIsCaptain;
  std::optional<bool> raiderHasRaid;
  std::optional<bool> fishingInOpenWater;
  std::vector<std::pair<std::string, EntityComponentValueIR>> exactComponents;
  bool hasUnsupported = false;
};

/// 26.1 `DamageSourcePredicate` IR。
struct DamageSourcePredicateIR {
  std::vector<std::pair<std::string, bool>> tags;
  std::shared_ptr<const EntityPredicateIR> directEntity;
  std::shared_ptr<const EntityPredicateIR> sourceEntity;
  std::optional<bool> isDirect;
};

/// 战利品条件节点（LT-2 接入全部 12 种原版 26.1 条件 + `all_of` 求值）。
struct LootConditionNode {
  enum class Kind : std::uint8_t {
    SurvivesExplosion = 0,
    BlockStateProperty,
    MatchTool,
    EntityProperties,
    AnyOf,
    TableBonus,
    KilledByPlayer,
    Inverted,
    RandomChance,
    RandomChanceWithEnchantedBonus,
    DamageSourceProperties,
    LocationCheck,
    AllOf,
    EnvironmentAttributeCheck,
    WeatherCheck,
    TimeCheck,
    ValueCheck,
    EntityScores,
    EnchantmentActiveCheck,
    Unknown,
  };

  Kind kind = Kind::Unknown;
  std::string type;
  std::vector<LootConditionNode> children;

  // BlockStateProperty
  std::string blockName;
  const Block *resolvedBlock = nullptr;
  std::vector<StatePropertyMatcher> stateProperties;

  // MatchTool
  std::optional<ItemPredicateIR> itemPredicate;

  // EntityProperties
  LootEntityTarget entityTarget = LootEntityTarget::This;
  std::shared_ptr<const EntityPredicateIR> entityPredicate;

  // TableBonus / RandomChanceWithEnchantedBonus
  std::string enchantment;
  std::vector<float> chances;
  float unenchantedChance = 0.0f;
  LevelBasedValueIR enchantedChance;

  // RandomChance
  NumberProvider chance = NumberProvider::constant(0.0f);

  // DamageSourceProperties
  std::optional<DamageSourcePredicateIR> damageSourcePredicate;

  // LocationCheck
  int offsetX = 0;
  int offsetY = 0;
  int offsetZ = 0;
  std::optional<LocationPredicateIR> locationPredicate;

  // EnvironmentAttributeCheck
  std::string attributeId;
  nbt::Tag attributeValue;

  // WeatherCheck
  std::optional<bool> raining;
  std::optional<bool> thundering;

  // TimeCheck
  std::string clockId = "minecraft:overworld";
  std::optional<std::int64_t> timePeriod;
  IntRange timeRange;

  // ValueCheck
  NumberProvider checkValue = NumberProvider::constant(0.0f);
  IntRange valueRange;

  // EntityScores
  std::vector<std::pair<std::string, IntRange>> entityScores;

  // EnchantmentActiveCheck
  bool enchantmentActive = true;

  std::string rawJson;
};

/// 战利品修饰函数节点（LT-1 基础 5 种 + LT-2 高频 8 种；LT-5 长尾 6 种保持显式 `// TODO(LT-5)`）。
struct LootEntry;
struct LootFunctionNode {
  enum class Kind : std::uint8_t {
    // LT-1 implemented:
    SetCount = 0,
    SetPotion,
    EnchantRandomly,
    SetEnchantments,
    SetDamage,
    // LT-2 implemented:
    ExplosionDecay,
    EnchantedCountIncrease,
    CopyComponents,
    EnchantWithLevels,
    ApplyBonus,
    FurnaceSmelt,
    CopyState,
    LimitCount,
    // LT-5 implemented:
    SetStewEffect,
    ExplorationMap,
    SetName,
    SetOminousBottleAmplifier,
    SetInstrument,
    SetComponents,
    SetItem,
    CopyName,
    SetLore,
    SetAttributes,
    SetContents,
    SetLootTable,
    SetFireworks,
    FillPlayerHead,
    SetCustomData,
    Unknown,
  };

  enum class BonusFormula : std::uint8_t {
    OreDrops = 0,
    UniformBonusCount = 1,
    BinomialWithBonusCount = 2,
  };

  enum class CopySource : std::uint8_t {
    BlockEntity = 0,
    This,
    AttackingEntity,
    DirectAttackingEntity,
    LastDamagePlayer,
    Tool,
    Unsupported,
  };

  struct StewEffectEntry {
    std::string effectId;
    NumberProvider duration;
  };
  enum class NameTarget : std::uint8_t { CustomName = 0, ItemName = 1 };
  enum class ListOpMode : std::uint8_t {
    Append = 0,
    ReplaceAll = 1,
    Insert = 2,
    ReplaceSection = 3,
  };
  struct ListOpSpec {
    ListOpMode mode = ListOpMode::Append;
    int offset = 0;
    std::optional<int> size;
  };
  struct AttributeModSpec {
    std::string id;
    std::string attribute;
    std::string operation;
    NumberProvider amount;
    std::vector<std::string> slots;
  };

  Kind kind = Kind::Unknown;
  std::string type;
  std::vector<LootConditionNode> conditions;

  // SetCount / SetDamage / EnchantWithLevels / EnchantedCountIncrease / SetOminousBottleAmplifier
  NumberProvider numberValue;
  bool add = false;
  int limit = 0;

  // SetPotion / EnchantedCountIncrease.enchantment / ApplyBonus.enchantment / CopyState.block
  std::string id;

  // EnchantRandomly / EnchantWithLevels / SetInstrument
  std::optional<std::string> optionTag;
  std::vector<std::string> optionIds;
  bool onlyCompatible = true;
  bool includeAdditionalCostComponent = false;
  bool hasEnchantOptions = false;

  // SetEnchantments
  std::vector<std::pair<std::string, NumberProvider>> enchantments;

  // ApplyBonus
  BonusFormula bonusFormula = BonusFormula::OreDrops;
  int bonusMultiplier = 1;
  int bonusExtra = 0;
  float bonusProbability = 0.0f;

  // CopyComponents
  CopySource copySource = CopySource::BlockEntity;
  std::vector<std::string> includeComponents;
  std::vector<std::string> excludeComponents;

  // CopyState
  std::vector<std::string> copyProperties;

  // LimitCount
  IntRange limitRange;

  // FurnaceSmelt
  bool useInputCount = true;

  // SetStewEffect
  std::vector<StewEffectEntry> stewEffects;

  // ExplorationMap
  std::string mapDestination = "#minecraft:on_treasure_maps";
  std::string mapDecoration = "minecraft:red_x";
  int mapZoom = 2;
  int mapSearchRadius = 50;
  bool mapSkipExistingChunks = true;

  // SetName
  std::optional<std::string> setNameText;
  NameTarget nameTarget = NameTarget::CustomName;

  // SetComponents
  std::vector<std::pair<std::string, nbt::Tag>> componentsToSet;
  std::vector<std::string> componentsToRemove;

  // SetLore
  std::vector<std::string> loreLines;
  ListOpSpec loreOp;

  // SetAttributes
  std::vector<AttributeModSpec> attributeModifiers;
  bool replaceAttributes = true;

  // SetContents
  std::string contentsComponent = "minecraft:container";
  std::shared_ptr<std::vector<LootEntry>> contentEntries;

  // SetLootTable
  std::int64_t lootTableSeed = 0;

  // SetFireworks
  std::optional<int> flightDuration;
  std::vector<FireworkExplosionData> fireworkExplosions;
  bool hasFireworkExplosions = false;
  ListOpSpec fireworksOp;

  // FillPlayerHead
  LootEntityTarget entityTarget = LootEntityTarget::This;

  // SetCustomData
  nbt::Tag customDataTag;

  // Preserved raw JSON
  std::string rawJson;
};

struct LootEntry;
struct LootTable;

/// 战利品池条目（覆盖 26.1 全部 6 种条目类型）。
struct LootEntry {
  enum class Type : std::uint8_t {
    Item = 0,
    Alternatives = 1,
    LootTable = 2,
    Empty = 3,
    Tag = 4,
    Dynamic = 5,
    Group = 6,
    Sequence = 7,
  };

  Type type = Type::Empty;
  int weight = 1;
  int quality = 0;
  std::vector<LootConditionNode> conditions;
  std::vector<LootFunctionNode> functions;

  // Type::Item
  std::string itemName;
  const Item *resolvedItem = nullptr;

  // Type::LootTable
  std::optional<std::string> tableId;
  std::shared_ptr<const LootTable> inlineTable;

  // Type::Tag
  std::string tagName;
  bool expand = false;
  std::vector<const Item *> resolvedTagItems;

  // Type::Dynamic
  std::string dynamicName;

  // Type::Alternatives
  std::vector<LootEntry> children;

  int effectiveWeight(float luck) const noexcept;
};

/// 战利品池（对应 `net.minecraft.world.level.storage.loot.LootPool`）。
struct LootPool {
  std::vector<LootEntry> entries;
  std::vector<LootConditionNode> conditions;
  std::vector<LootFunctionNode> functions;
  NumberProvider rolls = NumberProvider::constant(1.0f);
  NumberProvider bonusRolls = NumberProvider::constant(0.0f);

  void addRandomItems(LootContext &context, const LootStackSink &output) const;
};

/// 战利品表（对应 `net.minecraft.world.level.storage.loot.LootTable`）。
struct LootTable {
  std::string id;
  std::string paramSet = "minecraft:generic";
  std::optional<std::string> randomSequence;
  std::vector<LootPool> pools;
  std::vector<LootFunctionNode> functions;

  /// 对应 `LootTable.createStackSplitter`：按物品堆叠上限拆分超堆叠结果。
  static void splitAndEmit(ItemStack stack, const LootStackSink &output);

  void getRandomItemsRaw(const LootParams &params,
                         const LootStackSink &output) const;
  void getRandomItemsRaw(LootContext &context,
                         const LootStackSink &output) const;

  void getRandomItems(const LootParams &params,
                      const LootStackSink &output) const;
  void getRandomItems(const LootParams &params, std::int64_t optionalSeed,
                      const LootStackSink &output) const;
  void getRandomItems(LootContext &context, const LootStackSink &output) const;

  std::vector<ItemStack> getRandomItems(const LootParams &params) const;
  std::vector<ItemStack> getRandomItems(const LootParams &params,
                                        std::int64_t optionalSeed) const;
  std::vector<ItemStack> getRandomItems(LootContext &context) const;

  /// 对应 `LootTable.fill(Container, LootParams, long)`：打乱空闲槽位并拆分填充容器。
  void fill(ContainerBlockEntity &container, const LootParams &params,
            std::int64_t optionalRandomSeed = 0) const;
};

/// 判断条件节点是否在当前阶段受支持（LT-2 覆盖全部 12 种原版条件 + `all_of`）。
bool isConditionSupported(LootConditionNode::Kind kind) noexcept;

/// 判断函数节点是否在当前阶段已实现求值（LT-1 5 种 + LT-2 8 种）。
bool isFunctionSupported(LootFunctionNode::Kind kind) noexcept;

/// LT-1 兼容别名。
bool isConditionSupportedInLt1(LootConditionNode::Kind kind) noexcept;
bool isFunctionSupportedInLt1(LootFunctionNode::Kind kind) noexcept;

/// 对单个条件求值；未知条件记录诊断并返回 false（绝不静默放行）。
bool evaluateLootCondition(const LootConditionNode &cond, LootContext &context);

/// 对条件列表执行全称与语义（对应 `Util.allOf`）。
bool evaluateLootConditions(const std::vector<LootConditionNode> &conditions,
                            LootContext &context);

/// 应用单个修饰函数；未实现的 LT-5 长尾函数保持 `// TODO(LT-5)` 并记录诊断。
ItemStack applyLootFunction(const LootFunctionNode &fn, ItemStack stack,
                            LootContext &context);

/// 顺序应用修饰函数列表。
ItemStack applyLootFunctions(const std::vector<LootFunctionNode> &functions,
                             ItemStack stack, LootContext &context);

/// 在 `World` 中定位满足结构标签或 ID 的最近结构位置（优先查询 `NoiseBasedChunkGenerator`，
/// 回退检查已加载区块挂载的 `ChunkStructureData`），对应 26.1 `ServerLevel::findNearestMapStructure`。
std::optional<Pos> findNearestMapStructure(World &world,
                                           std::string_view structureTagOrId,
                                           Pos origin, int searchRadiusChunks,
                                           bool skipKnownStructures);

/// 分配真实 `MapItemSavedData` 并生成带地图装饰（`minecraft:map_decorations` / `minecraft:map_id`）的探索地图。
ItemStack createExplorationMapItem(World &world, ItemStack baseMap, Pos targetPos,
                                   std::uint8_t zoom,
                                   std::string_view decorationTypeId);

/// 计算 26.1 `EnvironmentAttributes` 数值与条件匹配（供 `environment_attribute` 提供器与条件共用）。
std::optional<float> evaluateEnvironmentAttributeFloat(
    const World &world, std::optional<Pos> pos, std::string_view attributeId);
bool testEnvironmentAttributeValue(const World &world, std::optional<Pos> pos,
                                   std::string_view attributeId,
                                   const nbt::Tag &expected);

// Block.popResource samples the spawn position even when emission is disabled.
void popLootBlockResource(World &world, Pos pos, const ItemStack &stack,
                          bool emit);

} // namespace tuff
