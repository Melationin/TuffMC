#include "redstone/world/entity/mob/piglin_bartering.hpp"

#include "redstone/world/block/block.hpp"
#include "redstone/world/block/block_tags.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_tags.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <array>
#include <string_view>

namespace redstone {
namespace {

struct BarterEntry {
  int weight;
  ItemStack (*make)(Random &);
};

int uniformCount(Random &random, int minInclusive, int maxInclusive) {
  return minInclusive + random.nextInt(maxInclusive - minInclusive + 1);
}

ItemStack makeSoulSpeedBook(Random &random) {
  ItemComponentData data;
  data.storedEnchantments["minecraft:soul_speed"] = random.nextInt(3) + 1;
  return withItemComponents(itemStack("minecraft:enchanted_book", 1),
                            std::move(data));
}

ItemStack makeSoulSpeedBoots(Random &random) {
  return withItemEnchantment(itemStack("minecraft:iron_boots", 1),
                             "minecraft:soul_speed", random.nextInt(3) + 1);
}

ItemStack makePotion(std::string_view itemId, std::string_view potionId) {
  ItemComponentData data;
  data.potionId = std::string(potionId);
  return withItemComponents(itemStack(std::string(itemId), 1), std::move(data));
}

template <int MinCount, int MaxCount>
ItemStack makeSimpleItem(Random &random, std::string_view itemId) {
  const int count =
      (MinCount == MaxCount) ? MinCount : uniformCount(random, MinCount, MaxCount);
  return itemStack(std::string(itemId), count);
}

constexpr std::array<BarterEntry, 19> kBarterTable{{
    {5, &makeSoulSpeedBook},
    {8, &makeSoulSpeedBoots},
    {8, [](Random &) { return makePotion("minecraft:potion", "minecraft:fire_resistance"); }},
    {8, [](Random &) { return makePotion("minecraft:splash_potion", "minecraft:fire_resistance"); }},
    {10, [](Random &) { return makePotion("minecraft:potion", "minecraft:water"); }},
    {10, [](Random &r) { return makeSimpleItem<10, 36>(r, "minecraft:iron_nugget"); }},
    {10, [](Random &r) { return makeSimpleItem<2, 4>(r, "minecraft:ender_pearl"); }},
    {10, [](Random &r) { return makeSimpleItem<1, 1>(r, "minecraft:dried_ghast"); }},
    {20, [](Random &r) { return makeSimpleItem<3, 9>(r, "minecraft:string"); }},
    {20, [](Random &r) { return makeSimpleItem<5, 12>(r, "minecraft:quartz"); }},
    {40, [](Random &r) { return makeSimpleItem<1, 1>(r, "minecraft:obsidian"); }},
    {40, [](Random &r) { return makeSimpleItem<1, 3>(r, "minecraft:crying_obsidian"); }},
    {40, [](Random &r) { return makeSimpleItem<1, 1>(r, "minecraft:fire_charge"); }},
    {40, [](Random &r) { return makeSimpleItem<2, 4>(r, "minecraft:leather"); }},
    {40, [](Random &r) { return makeSimpleItem<2, 8>(r, "minecraft:soul_sand"); }},
    {40, [](Random &r) { return makeSimpleItem<2, 8>(r, "minecraft:nether_brick"); }},
    {40, [](Random &r) { return makeSimpleItem<6, 12>(r, "minecraft:spectral_arrow"); }},
    {40, [](Random &r) { return makeSimpleItem<8, 16>(r, "minecraft:gravel"); }},
    {40, [](Random &r) { return makeSimpleItem<8, 16>(r, "minecraft:blackstone"); }},
}};

constexpr int kTotalBarterWeight = 469;

} // namespace

ItemStack rollPiglinBarterLoot(Random &random) {
  int pick = random.nextInt(kTotalBarterWeight);
  for (const BarterEntry &entry : kBarterTable) {
    pick -= entry.weight;
    if (pick < 0)
      return entry.make(random);
  }
  return itemStack("minecraft:blackstone", 8);
}

bool isPiglinBarterCurrency(const ItemStack &stack) {
  return !stack.empty() && stack.id == "minecraft:gold_ingot";
}

bool isPiglinLoved(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id, "minecraft:piglin_loved").value_or(false);
}

bool isPiglinFood(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id, "minecraft:piglin_food").value_or(false);
}

bool isPiglinSafeArmor(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id, "minecraft:piglin_safe_armor").value_or(false);
}

bool isWearingGold(const LivingEntity &entity) {
  for (EquipmentSlot slot : {EquipmentSlot::Head, EquipmentSlot::Chest,
                             EquipmentSlot::Legs, EquipmentSlot::Feet}) {
    if (isPiglinSafeArmor(entity.getItemBySlot(slot)))
      return true;
  }
  return false;
}

bool isPiglinRepellent(const BlockState &state) {
  if (!blockHasTag(state, "minecraft:piglin_repellents").value_or(false))
    return false;
  if (state.is(Blocks::SOUL_CAMPFIRE))
    return litOf(state);
  return true;
}

bool isGuardedByPiglins(const BlockState &state) {
  return blockHasTag(state, "minecraft:guarded_by_piglins").value_or(false);
}

bool isPiglinWeaponItem(const Item &item) noexcept {
  switch (item.behavior()) {
  case ItemBehaviorKind::Sword:
  case ItemBehaviorKind::Axe:
  case ItemBehaviorKind::Crossbow:
  case ItemBehaviorKind::Bow:
  case ItemBehaviorKind::Trident:
  case ItemBehaviorKind::Spear:
  case ItemBehaviorKind::Mace:
    return true;
  default:
    return item.attackDamageBonus() > 0.0f;
  }
}

} // namespace redstone
