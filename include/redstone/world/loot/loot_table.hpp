#pragma once
/// @file loot_table.hpp
/// @brief 26.1 战利品表紧凑运行时 IR：`LootTable`、`LootPool`、`LootEntry`、
/// `LootConditionNode` 与 `LootFunctionNode`。
///
/// 源码对照：`net.minecraft.world.level.storage.loot.{LootTable,LootPool}`、
/// `entries/*.java`、`functions/*.java`。

#include "redstone/world/entity/entity_data.hpp"
#include "redstone/world/loot/loot_context.hpp"
#include "redstone/world/loot/number_provider.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace redstone {

class Item;

/// 战利品条件节点（LT-1 保留完整解析结构，LT-2 接入全 12 种条件求值）。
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
    Unknown,
  };

  Kind kind = Kind::Unknown;
  std::string type;
  std::vector<LootConditionNode> children;
  std::string rawJson;
};

/// 战利品修饰函数节点（LT-1 实现猪灵易物及基础函数 5 种，LT-2/LT-5 保留结构并显式 `// TODO`）。
struct LootFunctionNode {
  enum class Kind : std::uint8_t {
    // LT-1 implemented:
    SetCount = 0,
    SetPotion,
    EnchantRandomly,
    SetEnchantments,
    SetDamage,
    // TODO(LT-2): remaining frequent functions
    ExplosionDecay,
    EnchantedCountIncrease,
    CopyComponents,
    EnchantWithLevels,
    ApplyBonus,
    FurnaceSmelt,
    CopyState,
    LimitCount,
    // TODO(LT-5): long-tail functions
    SetStewEffect,
    ExplorationMap,
    SetName,
    SetOminousBottleAmplifier,
    SetInstrument,
    SetComponents,
    Unknown,
  };

  Kind kind = Kind::Unknown;
  std::string type;
  std::vector<LootConditionNode> conditions;

  // SetCount / SetDamage
  NumberProvider numberValue;
  bool add = false;

  // SetPotion
  std::string id;

  // EnchantRandomly
  std::optional<std::string> optionTag;
  std::vector<std::string> optionIds;
  bool onlyCompatible = true;
  bool includeAdditionalCostComponent = false;

  // SetEnchantments
  std::vector<std::pair<std::string, NumberProvider>> enchantments;

  // Preserved raw JSON for LT-2 / LT-5 expansion
  std::string rawJson;
};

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
};

/// 判断条件节点是否在 LT-1 中受支持（当前全 12 种条件均归属 LT-2）。
bool isConditionSupportedInLt1(LootConditionNode::Kind kind) noexcept;

/// 判断函数节点是否在 LT-1 中已实现求值。
bool isFunctionSupportedInLt1(LootFunctionNode::Kind kind) noexcept;

/// 对单个条件求值；LT-2 未实现条件记录诊断并返回 false（绝不静默放行）。
bool evaluateLootCondition(const LootConditionNode &cond, LootContext &context);

/// 对条件列表执行全称与语义（对应 `Util.allOf`）。
bool evaluateLootConditions(const std::vector<LootConditionNode> &conditions,
                            LootContext &context);

/// 应用单个修饰函数；未实现的 LT-2/LT-5 函数保持 `// TODO` 并记录诊断。
ItemStack applyLootFunction(const LootFunctionNode &fn, ItemStack stack,
                            LootContext &context);

/// 顺序应用修饰函数列表。
ItemStack applyLootFunctions(const std::vector<LootFunctionNode> &functions,
                             ItemStack stack, LootContext &context);

} // namespace redstone
