#ifdef TUFF_CARPET
#include "mods/carpet/gameplay.hpp"
#endif
#include "tuff/world/item/item.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "world/item/items_internal.hpp"

#include <algorithm>
#include <cstdint>

namespace tuff {
namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;
} // namespace

float Item::destroySpeed(const BlockState &state,
                         const WorldTagBundle *tags) const {
  const WorldTagBundle &bundle = tags ? *tags : *vanillaTagBundle();
  for (const ToolRuleDef &rule : toolRules()) {
    if (!rule.hasSpeed)
      continue;
    const bool matches =
        rule.isTag
            ? bundle.blocks.contains(rule.target, state.block().index())
                  .value_or(false)
            : (state.name() == rule.target);
    if (matches)
      return rule.speed;
  }
  return 1.0f;
}

bool Item::isCorrectToolForDrops(const BlockState &state,
                                 const WorldTagBundle *tags) const {
  const WorldTagBundle &bundle = tags ? *tags : *vanillaTagBundle();
  for (const ToolRuleDef &rule : toolRules()) {
    if (rule.correctForDrops < 0)
      continue;
    const bool matches =
        rule.isTag
            ? bundle.blocks.contains(rule.target, state.block().index())
                  .value_or(false)
            : (state.name() == rule.target);
    if (matches)
      return rule.correctForDrops != 0;
  }
  return false;
}

bool Item::hasTag(std::string_view tag) const {
  return itemHasTag(*this, tag).value_or(false);
}

bool ItemStack::hurtAndBreak(int amount, bool instabuild) {
  return hurtAndBreak(amount, instabuild, nullptr);
}

bool ItemStack::hurtAndBreak(int amount, bool instabuild, Random *random) {
  if (instabuild || amount == 0 || !isDamageableItem())
    return false;
  if (amount > 0) {
    amount = EnchantmentHelper::processDurabilityChange(*this, amount, random);
    if (amount <= 0)
      return false;
  }
  const int limit = maxDamage();
  const auto nextDamage = static_cast<int>(std::clamp<std::int64_t>(
      static_cast<std::int64_t>(damageValue()) + amount, 0, limit));
  if (nextDamage == limit) {
    --count;
    if (count <= 0) {
      *this = {};
      return true;
    }
    *this = withItemDamage(std::move(*this), 0);
    return true;
  }
  *this = withItemDamage(std::move(*this), nextDamage);
  return false;
}

bool ItemStack::isValidRepairItem(const ItemStack &repairItem) const {
  if (empty() || repairItem.empty() || !item_)
    return false;
  if (components && components->isComponentRemoved("minecraft:repairable"))
    return false;
  const std::string_view mat = item_->repairMaterial();
  if (mat.empty())
    return false;
  if (mat.front() == '#')
    return itemHasTag(repairItem.id(), mat).value_or(false);
  return repairItem.is(mat);
}

float ItemStack::destroySpeed(const BlockState &state,
                              const WorldTagBundle *tags) const {
  return itemDestroySpeed(*this, state, tags);
}

bool ItemStack::isCorrectToolForDrops(const BlockState &state,
                                      const WorldTagBundle *tags) const {
  return itemIsCorrectToolForDrops(*this, state, tags);
}

namespace {

bool matchesToolRule(const nbt::Tag &rule, const BlockState &state,
                     const WorldTagBundle *tags) {
  const nbt::Tag *blocks = nbt_util::getField(rule, "blocks");
  if (!blocks)
    return false;
  const auto matchesBlock = [&state, tags](const nbt::Tag &idTag) {
    std::string_view id = idTag.asStringView();
    if (id.empty())
      return false;
    if (id.front() == '#') {
      id.remove_prefix(1);
      const WorldTagBundle &bundle = tags ? *tags : *vanillaTagBundle();
      return bundle.blocks.contains(id, state.block().index()).value_or(false);
    }
    if (id.find(':') == std::string_view::npos)
      return state.name().starts_with("minecraft:") &&
             state.name().substr(10) == id;
    return state.name() == id;
  };
  return blocks->isList()
             ? std::any_of(blocks->asList().begin(), blocks->asList().end(),
                           matchesBlock)
             : matchesBlock(*blocks);
}

template <typename ReadField>
auto firstToolRuleValue(const nbt::Tag &tool, const BlockState &state,
                        const WorldTagBundle *tags, ReadField readField) {
  using Result = decltype(readField(tool));
  if (const auto *rules = tool.get("rules"); rules && rules->isList()) {
    for (const auto &rule : rules->asList()) {
      if (const auto value = readField(rule);
          value && matchesToolRule(rule, state, tags)) {
        return value;
      }
    }
  }
  return Result{};
}

} // namespace

float itemDestroySpeed(const ItemStack &stack, const BlockState &state,
                       const WorldTagBundle *tags) {
#ifdef TUFF_CARPET
  // 26.1 Blocks.java SoundType.GLASS, including the legacy copy for tinted glass.
  if (carpet::missingTools && stack.item() &&
      (state.is(Blocks::GLASS) || state.is(Blocks::GLASS_PANE) ||
       state.is(Blocks::TINTED_GLASS) || state.name().ends_with("_stained_glass") ||
       state.name().ends_with("_stained_glass_pane") || state.is(Blocks::ICE) ||
       state.is(Blocks::PACKED_ICE) || state.is(Blocks::FROSTED_ICE) ||
       state.is(Blocks::BLUE_ICE) || state.is(Blocks::GLOWSTONE) ||
       state.is(Blocks::SEA_LANTERN) || state.is(Blocks::REDSTONE_LAMP) ||
       state.is(Blocks::END_PORTAL_FRAME) || state.is(Blocks::NETHER_PORTAL)) &&
      (tags ? *tags : *vanillaTagBundle()).items
          .contains("minecraft:pickaxes", stack.item()->index()).value_or(false))
    return itemDestroySpeed(stack, Blocks::STONE.defaultState(), tags);
#endif
  const auto tool = item_internal::resolveTool(stack);
  if (!tool.override)
    return tool.item ? tool.item->destroySpeed(state, tags) : 1.0f;
  const auto speed = firstToolRuleValue(
      *tool.override, state, tags, [](const nbt::Tag &rule) {
        return nbt_util::getReal(rule, "speed");
      });
  return speed ? static_cast<float>(*speed)
               : item_internal::toolDefaultSpeed(*tool.override);
}

bool itemIsCorrectToolForDrops(const ItemStack &stack, const BlockState &state,
                               const WorldTagBundle *tags) {
  const auto tool = item_internal::resolveTool(stack);
  if (!tool.override)
    return tool.item && tool.item->isCorrectToolForDrops(state, tags);
  return firstToolRuleValue(
             *tool.override, state, tags, [](const nbt::Tag &rule) {
               return nbt_util::getBool(rule, "correct_for_drops");
             }).value_or(false);
}

std::vector<ItemStack> blockDropsForTool(const BlockState &state,
                                         const ItemStack &tool) {
  if (state.isAir() || state.is(Blocks::WATER) || state.is(Blocks::LAVA) ||
      state.is(Blocks::MOVING_PISTON) || state.is(Blocks::PISTON_HEAD) ||
      state.is(Blocks::BEDROCK) || state.is(Blocks::FIRE) ||
      state.is(Blocks::SOUL_FIRE) || state.is(Blocks::NETHER_PORTAL) ||
      state.is(Blocks::END_PORTAL) || state.is(Blocks::END_GATEWAY))
    return {};
  if (state.is(Blocks::TNT) && unstableOf(state))
    return {};

  if (!blockCanHarvestWithTool(state, tool))
    return {};

  const LootTable *table = findBlockLootTable(state.name());
  if (!table)
    return {};
  Random fallbackRandom(0x4C4F4F54ULL);
  LootParams params;
  params.blockState = state;
  params.tool = &tool;
  params.legacyRandom = &fallbackRandom;
  return table->getRandomItems(params);
}

} // namespace tuff
