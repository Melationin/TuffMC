#include "redstone/world/loot/loot_table.hpp"

#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_tags.hpp"
#include "redstone/world/item/potion.hpp"
#include "redstone/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace redstone {
namespace {

struct EnchantmentSpec {
  std::string_view id;
  int maxLevel;
  std::string_view supportedItemsTag;
  bool treasure;
  bool curse;
  bool onRandomLoot;
};

// 对齐 26.1 `Enchantments.java` 与 `VanillaEnchantmentTagsProvider.java` 全部 43 种附魔元数据。
constexpr std::array<EnchantmentSpec, 43> kVanillaEnchantments{{
    {"minecraft:protection", 4, "minecraft:enchantable/armor", false, false, true},
    {"minecraft:fire_protection", 4, "minecraft:enchantable/armor", false, false, true},
    {"minecraft:feather_falling", 4, "minecraft:enchantable/foot_armor", false, false, true},
    {"minecraft:blast_protection", 4, "minecraft:enchantable/armor", false, false, true},
    {"minecraft:projectile_protection", 4, "minecraft:enchantable/armor", false, false, true},
    {"minecraft:respiration", 3, "minecraft:enchantable/head_armor", false, false, true},
    {"minecraft:aqua_affinity", 1, "minecraft:enchantable/head_armor", false, false, true},
    {"minecraft:thorns", 3, "minecraft:enchantable/armor", false, false, true},
    {"minecraft:depth_strider", 3, "minecraft:enchantable/foot_armor", false, false, true},
    {"minecraft:frost_walker", 2, "minecraft:enchantable/foot_armor", true, false, true},
    {"minecraft:binding_curse", 1, "minecraft:enchantable/equippable", true, true, true},
    {"minecraft:soul_speed", 3, "minecraft:enchantable/foot_armor", true, false, false},
    {"minecraft:swift_sneak", 3, "minecraft:enchantable/leg_armor", true, false, false},
    {"minecraft:sharpness", 5, "minecraft:enchantable/sharp_weapon", false, false, true},
    {"minecraft:smite", 5, "minecraft:enchantable/weapon", false, false, true},
    {"minecraft:bane_of_arthropods", 5, "minecraft:enchantable/weapon", false, false, true},
    {"minecraft:knockback", 2, "minecraft:enchantable/melee_weapon", false, false, true},
    {"minecraft:fire_aspect", 2, "minecraft:enchantable/fire_aspect", false, false, true},
    {"minecraft:looting", 3, "minecraft:enchantable/melee_weapon", false, false, true},
    {"minecraft:sweeping_edge", 3, "minecraft:enchantable/sweeping", false, false, true},
    {"minecraft:efficiency", 5, "minecraft:enchantable/mining", false, false, true},
    {"minecraft:silk_touch", 1, "minecraft:enchantable/mining_loot", false, false, true},
    {"minecraft:unbreaking", 3, "minecraft:enchantable/durability", false, false, true},
    {"minecraft:fortune", 3, "minecraft:enchantable/mining_loot", false, false, true},
    {"minecraft:power", 5, "minecraft:enchantable/bow", false, false, true},
    {"minecraft:punch", 2, "minecraft:enchantable/bow", false, false, true},
    {"minecraft:flame", 1, "minecraft:enchantable/bow", false, false, true},
    {"minecraft:infinity", 1, "minecraft:enchantable/bow", false, false, true},
    {"minecraft:luck_of_the_sea", 3, "minecraft:enchantable/fishing", false, false, true},
    {"minecraft:lure", 3, "minecraft:enchantable/fishing", false, false, true},
    {"minecraft:loyalty", 3, "minecraft:enchantable/trident", false, false, true},
    {"minecraft:impaling", 5, "minecraft:enchantable/trident", false, false, true},
    {"minecraft:riptide", 3, "minecraft:enchantable/trident", false, false, true},
    {"minecraft:lunge", 3, "minecraft:enchantable/lunge", false, false, true},
    {"minecraft:channeling", 1, "minecraft:enchantable/trident", false, false, true},
    {"minecraft:multishot", 1, "minecraft:enchantable/crossbow", false, false, true},
    {"minecraft:quick_charge", 3, "minecraft:enchantable/crossbow", false, false, true},
    {"minecraft:piercing", 4, "minecraft:enchantable/crossbow", false, false, true},
    {"minecraft:density", 5, "minecraft:enchantable/mace", false, false, true},
    {"minecraft:breach", 4, "minecraft:enchantable/mace", false, false, true},
    {"minecraft:wind_burst", 3, "minecraft:enchantable/mace", true, false, false},
    {"minecraft:mending", 1, "minecraft:enchantable/durability", true, false, true},
    {"minecraft:vanishing_curse", 1, "minecraft:enchantable/vanishing", true, true, true},
}};

const EnchantmentSpec *findEnchantmentSpec(std::string_view rawId) noexcept {
  const std::string id = canonicalName(std::string(rawId));
  for (const auto &spec : kVanillaEnchantments) {
    if (spec.id == id)
      return &spec;
  }
  return nullptr;
}

bool enchantmentInTag(const EnchantmentSpec &spec,
                      std::string_view tag) noexcept {
  std::string_view clean = tag;
  if (!clean.empty() && clean.front() == '#')
    clean.remove_prefix(1);
  if (clean == "minecraft:on_random_loot" || clean == "on_random_loot" ||
      clean == "minecraft:tradeable" || clean == "tradeable")
    return spec.onRandomLoot;
  if (clean == "minecraft:treasure" || clean == "treasure")
    return spec.treasure;
  if (clean == "minecraft:non_treasure" || clean == "non_treasure")
    return !spec.treasure;
  if (clean == "minecraft:curse" || clean == "curse")
    return spec.curse;
  if (clean == "minecraft:in_enchanting_table" ||
      clean == "in_enchanting_table" ||
      clean == "minecraft:on_mob_spawn_equipment" ||
      clean == "on_mob_spawn_equipment" ||
      clean == "minecraft:on_traded_equipment" ||
      clean == "on_traded_equipment")
    return !spec.treasure;
  return false;
}

ItemStack applyEnchantmentToStack(ItemStack stack, std::string_view enchId,
                                  int level) {
  if (stack.empty())
    return stack;
  ItemComponentData data =
      stack.components ? *stack.components : ItemComponentData{};
  const std::string canonical = canonicalName(std::string(enchId));
  auto &targetMap = (stack.id == "minecraft:enchanted_book")
                        ? data.storedEnchantments
                        : data.enchantments;
  if (level <= 0)
    targetMap.erase(canonical);
  else
    targetMap[canonical] = level;
  return withItemComponents(std::move(stack), std::move(data));
}

struct ExpandedChoice {
  const LootEntry *entry = nullptr;
  const Item *tagItem = nullptr;
  int weight = 0;
};

struct DecoratedEmitState {
  const std::vector<LootFunctionNode> *functions = nullptr;
  LootContext *context = nullptr;
  const LootStackSink *downstream = nullptr;
};

void emitWithFunctions(void *ctx, ItemStack stack) {
  auto *state = static_cast<DecoratedEmitState *>(ctx);
  if (state->functions && !state->functions->empty()) {
    stack =
        applyLootFunctions(*state->functions, std::move(stack), *state->context);
  }
  (*state->downstream)(std::move(stack));
}

void emitSplitterCallback(void *ctx, ItemStack stack) {
  const auto *downstream = static_cast<const LootStackSink *>(ctx);
  LootTable::splitAndEmit(std::move(stack), *downstream);
}

void emitCollectVector(void *ctx, ItemStack stack) {
  auto *vec = static_cast<std::vector<ItemStack> *>(ctx);
  vec->push_back(std::move(stack));
}

bool expandEntry(const LootEntry &entry, LootContext &context,
                 std::vector<ExpandedChoice> &out, int &totalWeight) {
  if (!evaluateLootConditions(entry.conditions, context))
    return false;

  switch (entry.type) {
  case LootEntry::Type::Alternatives: {
    for (const LootEntry &child : entry.children) {
      if (expandEntry(child, context, out, totalWeight))
        return true;
    }
    return false;
  }
  case LootEntry::Type::Tag: {
    if (entry.expand) {
      const int w = entry.effectiveWeight(context.luck());
      for (const Item *item : entry.resolvedTagItems) {
        if (!item)
          continue;
        if (w > 0) {
          out.push_back(ExpandedChoice{&entry, item, w});
          totalWeight += w;
        }
      }
      return true;
    }
    const int w = entry.effectiveWeight(context.luck());
    if (w > 0) {
      out.push_back(ExpandedChoice{&entry, nullptr, w});
      totalWeight += w;
    }
    return true;
  }
  case LootEntry::Type::Item:
  case LootEntry::Type::LootTable:
  case LootEntry::Type::Empty:
  case LootEntry::Type::Dynamic: {
    const int w = entry.effectiveWeight(context.luck());
    if (w > 0) {
      out.push_back(ExpandedChoice{&entry, nullptr, w});
      totalWeight += w;
    }
    return true;
  }
  }
  return false;
}

void createEntryItemStacks(const ExpandedChoice &choice, LootContext &context,
                           const LootStackSink &output) {
  const LootEntry &entry = *choice.entry;

  if (choice.tagItem != nullptr) {
    // 26.1 TagEntry.expandTag: 每个标签成员作为独立条目直接产出，不额外套用复合函数。
    output(itemStack(*choice.tagItem, 1));
    return;
  }

  DecoratedEmitState deco{&entry.functions, &context, &output};
  LootStackSink decorated{&deco, &emitWithFunctions};
  const LootStackSink &sink =
      entry.functions.empty() ? output : decorated;

  switch (entry.type) {
  case LootEntry::Type::Item: {
    if (entry.resolvedItem) {
      sink(itemStack(*entry.resolvedItem, 1));
    } else if (!entry.itemName.empty()) {
      sink(itemStack(entry.itemName, 1));
    }
    break;
  }
  case LootEntry::Type::Empty:
    break;
  case LootEntry::Type::Tag: {
    for (const Item *item : entry.resolvedTagItems) {
      if (item)
        sink(itemStack(*item, 1));
    }
    break;
  }
  case LootEntry::Type::Dynamic: {
    // 26.1 DynamicLoot: LootPoolSingletonContainer 在 createItemStack 外层套用函数。
    LootStackSink dynamicSink = sink;
    context.addDynamicDrops(entry.dynamicName, dynamicSink);
    break;
  }
  case LootEntry::Type::LootTable: {
    const LootTable *nested = entry.inlineTable.get();
    if (!nested && entry.tableId.has_value()) {
      const LootTableRegistry *reg =
          context.registry() ? context.registry() : &defaultLootTableRegistry();
      nested = reg->find(*entry.tableId);
    }
    if (nested) {
      nested->getRandomItemsRaw(context, sink);
    }
    break;
  }
  case LootEntry::Type::Alternatives:
    break;
  }
}

} // namespace

int LootEntry::effectiveWeight(float luck) const noexcept {
  // 26.1 LootPoolSingletonContainer.EntryBase.getWeight:
  // Math.max(Mth.floor(this.weight + this.quality * luck), 0)
  const double raw = static_cast<double>(weight) +
                     static_cast<double>(quality) * static_cast<double>(luck);
  return std::max(static_cast<int>(std::floor(raw)), 0);
}

void LootPool::addRandomItems(LootContext &context,
                              const LootStackSink &output) const {
  if (!evaluateLootConditions(conditions, context))
    return;

  DecoratedEmitState deco{&functions, &context, &output};
  LootStackSink decorated{&deco, &emitWithFunctions};
  const LootStackSink &sink = functions.empty() ? output : decorated;

  // 26.1 LootPool.java:100:
  // int count = this.rolls.getInt(context) + Mth.floor(this.bonusRolls.getFloat(context) * context.getLuck());
  const int rollCount =
      rolls.getInt(context) +
      static_cast<int>(std::floor(static_cast<double>(bonusRolls.getFloat(context)) *
                                  static_cast<double>(context.luck())));

  if (rollCount <= 0)
    return;

  std::vector<ExpandedChoice> validEntries;
  for (int i = 0; i < rollCount; ++i) {
    validEntries.clear();
    int totalWeight = 0;
    for (const LootEntry &entry : entries) {
      (void)expandEntry(entry, context, validEntries, totalWeight);
    }
    if (totalWeight <= 0 || validEntries.empty())
      continue;
    if (validEntries.size() == 1) {
      createEntryItemStacks(validEntries[0], context, sink);
    } else {
      int pick = context.random().nextInt(totalWeight);
      for (const ExpandedChoice &choice : validEntries) {
        pick -= choice.weight;
        if (pick < 0) {
          createEntryItemStacks(choice, context, sink);
          break;
        }
      }
    }
  }
}

void LootTable::splitAndEmit(ItemStack stack, const LootStackSink &output) {
  if (stack.empty())
    return;
  const int maxStack = std::max(1, stack.maxStackSize());
  if (stack.count < maxStack) {
    output(std::move(stack));
    return;
  }
  int remaining = stack.count;
  while (remaining > 0) {
    ItemStack copy = stack;
    copy.count = std::min(maxStack, remaining);
    remaining -= copy.count;
    output(std::move(copy));
  }
}

void LootTable::getRandomItemsRaw(const LootParams &params,
                                  const LootStackSink &output) const {
  LootContext context =
      LootContext::Builder(params).create(
          randomSequence.has_value()
              ? std::optional<std::string_view>(*randomSequence)
              : std::nullopt);
  getRandomItemsRaw(context, output);
}

void LootTable::getRandomItemsRaw(LootContext &context,
                                  const LootStackSink &output) const {
  if (!context.pushVisitedTable(this)) {
    context.recordCycleDetected();
    return;
  }

  DecoratedEmitState deco{&functions, &context, &output};
  LootStackSink decorated{&deco, &emitWithFunctions};
  const LootStackSink &sink = functions.empty() ? output : decorated;

  for (const LootPool &pool : pools) {
    pool.addRandomItems(context, sink);
  }

  context.popVisitedTable(this);
}

void LootTable::getRandomItems(const LootParams &params,
                               const LootStackSink &output) const {
  LootStackSink splitter{const_cast<LootStackSink *>(&output),
                         &emitSplitterCallback};
  getRandomItemsRaw(params, splitter);
}

void LootTable::getRandomItems(const LootParams &params,
                               std::int64_t optionalSeed,
                               const LootStackSink &output) const {
  LootContext context =
      LootContext::Builder(params)
          .withOptionalRandomSeed(optionalSeed)
          .create(randomSequence.has_value()
                      ? std::optional<std::string_view>(*randomSequence)
                      : std::nullopt);
  getRandomItems(context, output);
}

void LootTable::getRandomItems(LootContext &context,
                               const LootStackSink &output) const {
  LootStackSink splitter{const_cast<LootStackSink *>(&output),
                         &emitSplitterCallback};
  getRandomItemsRaw(context, splitter);
}

std::vector<ItemStack>
LootTable::getRandomItems(const LootParams &params) const {
  std::vector<ItemStack> out;
  LootStackSink sink{&out, &emitCollectVector};
  getRandomItems(params, sink);
  return out;
}

std::vector<ItemStack>
LootTable::getRandomItems(const LootParams &params,
                          std::int64_t optionalSeed) const {
  std::vector<ItemStack> out;
  LootStackSink sink{&out, &emitCollectVector};
  getRandomItems(params, optionalSeed, sink);
  return out;
}

std::vector<ItemStack> LootTable::getRandomItems(LootContext &context) const {
  std::vector<ItemStack> out;
  LootStackSink sink{&out, &emitCollectVector};
  getRandomItems(context, sink);
  return out;
}

bool isConditionSupportedInLt1(LootConditionNode::Kind) noexcept {
  // All 12 vanilla conditions are implemented in LT-2.
  return false;
}

bool isFunctionSupportedInLt1(LootFunctionNode::Kind kind) noexcept {
  switch (kind) {
  case LootFunctionNode::Kind::SetCount:
  case LootFunctionNode::Kind::SetPotion:
  case LootFunctionNode::Kind::EnchantRandomly:
  case LootFunctionNode::Kind::SetEnchantments:
  case LootFunctionNode::Kind::SetDamage:
    return true;
  default:
    return false;
  }
}

bool evaluateLootCondition(const LootConditionNode &cond,
                           LootContext &context) {
  (void)cond;
  // TODO(LT-2): implement all 12 vanilla 26.1 loot conditions:
  // survives_explosion, block_state_property, match_tool, entity_properties,
  // any_of, table_bonus, killed_by_player, inverted, random_chance,
  // random_chance_with_enchanted_bonus, damage_source_properties, location_check.
  context.recordUnsupportedCondition();
  return false;
}

bool evaluateLootConditions(const std::vector<LootConditionNode> &conditions,
                            LootContext &context) {
  for (const LootConditionNode &cond : conditions) {
    if (!evaluateLootCondition(cond, context))
      return false;
  }
  return true;
}

ItemStack applyLootFunction(const LootFunctionNode &fn, ItemStack stack,
                            LootContext &context) {
  if (!evaluateLootConditions(fn.conditions, context))
    return stack;

  switch (fn.kind) {
  case LootFunctionNode::Kind::SetCount: {
    const int base = fn.add ? stack.count : 0;
    const int newCount = base + fn.numberValue.getInt(context);
    if (newCount <= 0)
      return ItemStack{};
    stack.count = newCount;
    return stack;
  }
  case LootFunctionNode::Kind::SetPotion: {
    if (stack.empty())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    data.potionId = canonicalName(fn.id);
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::EnchantRandomly: {
    if (stack.empty())
      return stack;
    const bool targetIsBook = (stack.id == "minecraft:book");
    const bool checkCompat = !targetIsBook && fn.onlyCompatible;

    std::array<const EnchantmentSpec *, 43> compatible{};
    std::size_t compatibleCount = 0;
    auto consider = [&](const EnchantmentSpec &spec) {
      if (!checkCompat ||
          itemHasTag(stack.id, spec.supportedItemsTag).value_or(false)) {
        if (compatibleCount < compatible.size())
          compatible[compatibleCount++] = &spec;
      }
    };

    if (fn.optionTag.has_value()) {
      for (const auto &spec : kVanillaEnchantments) {
        if (enchantmentInTag(spec, *fn.optionTag))
          consider(spec);
      }
    } else if (!fn.optionIds.empty()) {
      for (const std::string &id : fn.optionIds) {
        if (const EnchantmentSpec *spec = findEnchantmentSpec(id))
          consider(*spec);
      }
    } else {
      for (const auto &spec : kVanillaEnchantments)
        consider(spec);
    }

    if (compatibleCount == 0)
      return stack;

    const EnchantmentSpec *chosen =
        compatible[static_cast<std::size_t>(context.random().nextInt(
            static_cast<std::int32_t>(compatibleCount)))];
    const int level =
        context.random().nextIntBetweenInclusive(1, chosen->maxLevel);
    if (targetIsBook) {
      stack = itemStack("minecraft:enchanted_book", stack.count);
    }
    return applyEnchantmentToStack(std::move(stack), chosen->id, level);
  }
  case LootFunctionNode::Kind::SetEnchantments: {
    if (stack.empty())
      return stack;
    if (stack.id == "minecraft:book") {
      ItemComponentData preserved =
          stack.components ? *stack.components : ItemComponentData{};
      stack = withItemComponents(
          itemStack("minecraft:enchanted_book", stack.count),
          std::move(preserved));
    }
    for (const auto &[enchId, provider] : fn.enchantments) {
      const std::string canonical = canonicalName(enchId);
      int current = 0;
      if (stack.components) {
        const auto &mapRef = (stack.id == "minecraft:enchanted_book")
                                 ? stack.components->storedEnchantments
                                 : stack.components->enchantments;
        if (auto it = mapRef.find(canonical); it != mapRef.end())
          current = it->second;
      }
      int nextLevel = provider.getInt(context);
      if (fn.add)
        nextLevel += current;
      nextLevel = std::clamp(nextLevel, 0, 255);
      stack = applyEnchantmentToStack(std::move(stack), canonical, nextLevel);
    }
    return stack;
  }
  case LootFunctionNode::Kind::SetDamage: {
    if (stack.isDamageableItem()) {
      const int maxDmg = stack.maxDamage();
      const float base =
          fn.add ? (1.0f - static_cast<float>(stack.damageValue()) /
                               static_cast<float>(maxDmg))
                 : 0.0f;
      const float pct =
          1.0f - std::clamp(fn.numberValue.getFloat(context) + base, 0.0f, 1.0f);
      const int newDmg =
          static_cast<int>(std::floor(pct * static_cast<float>(maxDmg)));
      stack = withItemDamage(std::move(stack), newDmg);
    }
    return stack;
  }
  case LootFunctionNode::Kind::ExplosionDecay:
  case LootFunctionNode::Kind::EnchantedCountIncrease:
  case LootFunctionNode::Kind::CopyComponents:
  case LootFunctionNode::Kind::EnchantWithLevels:
  case LootFunctionNode::Kind::ApplyBonus:
  case LootFunctionNode::Kind::FurnaceSmelt:
  case LootFunctionNode::Kind::CopyState:
  case LootFunctionNode::Kind::LimitCount:
    // TODO(LT-2): implement frequent loot functions (explosion_decay,
    // enchanted_count_increase, copy_components, enchant_with_levels,
    // apply_bonus, furnace_smelt, copy_state, limit_count).
    context.recordUnsupportedFunction();
    return stack;
  case LootFunctionNode::Kind::SetStewEffect:
  case LootFunctionNode::Kind::ExplorationMap:
  case LootFunctionNode::Kind::SetName:
  case LootFunctionNode::Kind::SetOminousBottleAmplifier:
  case LootFunctionNode::Kind::SetInstrument:
  case LootFunctionNode::Kind::SetComponents:
    // TODO(LT-5): implement long-tail loot functions (set_stew_effect,
    // exploration_map, set_name, set_ominous_bottle_amplifier, set_instrument,
    // set_components).
    context.recordUnsupportedFunction();
    return stack;
  case LootFunctionNode::Kind::Unknown:
    context.recordUnsupportedFunction();
    return stack;
  }
  return stack;
}

ItemStack applyLootFunctions(const std::vector<LootFunctionNode> &functions,
                             ItemStack stack, LootContext &context) {
  for (const LootFunctionNode &fn : functions) {
    stack = applyLootFunction(fn, std::move(stack), context);
  }
  return stack;
}

} // namespace redstone
