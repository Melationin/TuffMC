#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_context.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <string_view>
#include <vector>

namespace {
using namespace tuff;

void setupFlatFloor(World &world, const BlockState &block, int minX, int maxX,
                    int y, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz)
      world.loadChunk(cx, cz);
  }
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z)
      world.setBlock(Pos{x, y, z}, block, 18);
  }
}

void testRegistryAndCompatibility() {
  const auto specs = allEnchantments();
  assert(specs.size() == 43);
  std::array<bool, 43> seenRegId{};
  for (std::size_t i = 0; i < specs.size(); ++i) {
    assert(specs[i].registryId >= 0 && specs[i].registryId < 43);
    assert(!seenRegId[static_cast<std::size_t>(specs[i].registryId)]);
    seenRegId[static_cast<std::size_t>(specs[i].registryId)] = true;
    assert(findEnchantmentSpec(specs[i].id) == &specs[i]);
    assert(enchantmentRegistryId(specs[i].id) == specs[i].registryId);
  }
  assert(enchantmentRegistryId("aqua_affinity") == 0);
  assert(enchantmentRegistryId("minecraft:mending") == 23);
  assert(enchantmentRegistryId("minecraft:protection") == 28);
  assert(enchantmentRegistryId("minecraft:sharpness") == 33);
  assert(enchantmentRegistryId("minecraft:wind_burst") == 42);
  assert(findEnchantmentSpec("minecraft:nonexistent") == nullptr);

  const auto *prot = findEnchantmentSpec("minecraft:protection");
  const auto *blast = findEnchantmentSpec("minecraft:blast_protection");
  const auto *sharp = findEnchantmentSpec("minecraft:sharpness");
  const auto *smite = findEnchantmentSpec("minecraft:smite");
  const auto *fort = findEnchantmentSpec("minecraft:fortune");
  const auto *silk = findEnchantmentSpec("minecraft:silk_touch");
  const auto *mend = findEnchantmentSpec("minecraft:mending");
  const auto *inf = findEnchantmentSpec("minecraft:infinity");
  const auto *frost = findEnchantmentSpec("minecraft:frost_walker");
  const auto *depth = findEnchantmentSpec("minecraft:depth_strider");
  const auto *multi = findEnchantmentSpec("minecraft:multishot");
  const auto *pierce = findEnchantmentSpec("minecraft:piercing");
  const auto *loy = findEnchantmentSpec("minecraft:loyalty");
  const auto *rip = findEnchantmentSpec("minecraft:riptide");
  const auto *bind = findEnchantmentSpec("minecraft:binding_curse");
  assert(prot && blast && sharp && smite && fort && silk && mend && inf &&
         frost && depth && multi && pierce && loy && rip && bind);

  assert(!enchantmentsAreCompatible(*prot, *prot));
  assert(!enchantmentsAreCompatible(*prot, *blast));
  assert(enchantmentsAreCompatible(*prot, *mend));
  assert(!enchantmentsAreCompatible(*sharp, *smite));
  assert(!enchantmentsAreCompatible(*fort, *silk));
  assert(!enchantmentsAreCompatible(*mend, *inf));
  assert(!enchantmentsAreCompatible(*frost, *depth));
  assert(!enchantmentsAreCompatible(*multi, *pierce));
  assert(!enchantmentsAreCompatible(*loy, *rip));

  assert(!enchantmentInTag(*mend, "#minecraft:in_enchanting_table"));
  assert(enchantmentInTag(*mend, "#minecraft:treasure"));
  assert(!enchantmentInTag(*frost, "#minecraft:in_enchanting_table"));
  assert(!enchantmentInTag(*bind, "#minecraft:in_enchanting_table"));
  assert(enchantmentInTag(*bind, "#minecraft:curse"));
  assert(enchantmentInTag(*sharp, "#minecraft:in_enchanting_table"));

  const ItemStack sword = itemStack("minecraft:diamond_sword", 1);
  assert(enchantmentCanApplyToItem(*sharp, sword, true));
  assert(enchantmentCanApplyToItem(*mend, sword, false));
  assert(!enchantmentCanApplyToItem(*prot, sword, false));

  const ItemStack sharpSword = withItemEnchantment(sword, "minecraft:sharpness", 5);
  assert(!enchantmentCompatibleWithExisting(sharpSword, "minecraft:smite"));
  assert(!enchantmentCompatibleWithExisting(sharpSword, "minecraft:sharpness"));
  assert(enchantmentCompatibleWithExisting(sharpSword, "minecraft:unbreaking"));
}

void testBookshelfCountingAndEnchantItem() {
  World world;
  setupFlatFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
  const Pos tablePos{0, 64, 0};
  world.setBlock(tablePos, Blocks::ENCHANTING_TABLE.defaultState(), 3);
  assert(EnchantmentHelper::countEnchantingTableBookshelves(world, tablePos) == 0);

  // Place 15 bookshelves around the 5x2x5 ring.
  int placed = 0;
  for (int dx = -2; dx <= 2 && placed < 15; ++dx) {
    for (int dz = -2; dz <= 2 && placed < 15; ++dz) {
      if (std::abs(dx) != 2 && std::abs(dz) != 2)
        continue;
      world.setBlock(Pos{dx, 64, dz}, Blocks::BOOKSHELF.defaultState(), 3);
      ++placed;
    }
  }
  assert(EnchantmentHelper::countEnchantingTableBookshelves(world, tablePos) ==
         15);

  // Solid blocks AND torches in inner gap (-1, 64, -1) block the bookshelf at (-2, 64, -2) -> 14 shelves,
  // while #minecraft:enchantment_power_transmitter (e.g. short_grass / air) allows power through -> 15!
  world.setBlock(Pos{-1, 64, -1}, Blocks::STONE.defaultState(), 3);
  assert(EnchantmentHelper::countEnchantingTableBookshelves(world, tablePos) ==
         14);
  world.setBlock(Pos{-1, 64, -1}, Blocks::TORCH.defaultState(), 3);
  assert(EnchantmentHelper::countEnchantingTableBookshelves(world, tablePos) ==
         14);
  world.setBlock(Pos{-1, 64, -1}, Blocks::SHORT_GRASS.defaultState(), 3);
  assert(EnchantmentHelper::countEnchantingTableBookshelves(world, tablePos) ==
         15);

  // Adding a 16th bookshelf still caps the effective bookshelf power at 15.
  world.setBlock(Pos{2, 65, 2}, Blocks::BOOKSHELF.defaultState(), 3);
  assert(EnchantmentHelper::countEnchantingTableBookshelves(world, tablePos) ==
         15);

  Random rng(12345);
  const ItemStack book = itemStack("minecraft:book", 1);
  const ItemStack enchantedBook = EnchantmentHelper::enchantItem(
      rng, book, 30, [](const EnchantmentSpec &s) {
        return enchantmentInTag(s, "#minecraft:in_enchanting_table");
      });
  assert(enchantedBook.id() == "minecraft:enchanted_book");
  assert(enchantedBook.components &&
         enchantedBook.components->get<ComponentId::StoredEnchantments>() &&
         !enchantedBook.components->get<ComponentId::StoredEnchantments>()->empty());

  const ItemStack diaSword = itemStack("minecraft:diamond_sword", 1);
  int maxCost30 = 0;
  for (int trial = 0; trial < 20; ++trial) {
    Random cRng(trial + 77);
    maxCost30 = std::max(maxCost30,
                         EnchantmentHelper::getEnchantmentCost(cRng, 2, 15, diaSword));
  }
  assert(maxCost30 == 30);
}

void testLootEnchantItemAtMaximumLevel() {
  Random random(12345);
  LootRng lootRandom(&random);
  const ItemStack book = itemStack("minecraft:book");
  const ItemStack enchanted = EnchantmentHelper::enchantItem(
      lootRandom, book, std::numeric_limits<int>::max(),
      [](const EnchantmentSpec &spec) { return spec.id == "minecraft:sharpness"; });

  // The bonus wraps the cost below zero, so selection uses level one.
  assert(enchanted.is(Items::ENCHANTED_BOOK) && enchanted.components);
  const auto *enchPtr = enchanted.components->get<ComponentId::StoredEnchantments>();
  assert(enchPtr);
  const auto &enchantments = *enchPtr;
  assert(enchantments.size() == 1 && enchantments.at("minecraft:sharpness") == 1);
}

void testEffectiveEnchantingComponents() {
  using namespace EnchantmentHelper;
  const auto sword = itemStack(Items::DIAMOND_SWORD);
  Random random(12345);
  LootRng lootRandom(&random);
  const auto sharpness = [](const EnchantmentSpec &spec) {
    return spec.id == "minecraft:sharpness";
  };
  const int cost = std::numeric_limits<int>::max();

  assert(isEnchantable(sword) && canStoreEnchantments(sword));
  const auto noEnchantable = withRemovedItemComponent(sword, "enchantable");
  assert(!isEnchantable(noEnchantable));
  assert(getEnchantmentCost(random, 2, 15, noEnchantable) == 0);
  assert(selectEnchantment(lootRandom, noEnchantable, cost, sharpness).empty());

  const auto noEnchantments = withRemovedItemComponent(sword, "enchantments");
  assert(!isEnchantable(noEnchantments) && !canStoreEnchantments(noEnchantments));
  assert(getEnchantmentCost(random, 2, 15, noEnchantments) > 0);
  assert(enchantItem(lootRandom, noEnchantments, cost, sharpness) == noEnchantments);
  assert(!canStoreEnchantments(
      withRemovedItemComponent(itemStack(Items::ENCHANTED_BOOK), "stored_enchantments")));

  ItemComponentData custom;
  auto enchantable = nbt_util::compoundTag();
  enchantable.put("value", nbt_util::int32Tag(cost));
  custom.setExtra(ComponentId::Enchantable, std::move(enchantable));
  const auto stick = withItemComponents(itemStack(Items::STICK), custom);
  assert(isEnchantable(stick) && getEnchantmentCost(random, 2, 15, stick) > 0);
  const auto book = itemStack(Items::BOOK);
  const auto customBook = withItemComponents(book, std::move(custom));
  random.setSeed(12345);
  assert(!selectEnchantment(lootRandom, book, 1, sharpness).empty());
  random.setSeed(12345);
  assert(selectEnchantment(lootRandom, customBook, 1, sharpness).empty());

  const auto sharpV = withItemEnchantment(sword, "sharpness", 5);
  assert(enchantItem(lootRandom, sharpV, cost, sharpness) == sharpV);
}

void testSeededEnchantingAndUnbreaking() {
  using namespace EnchantmentHelper;
  Random costRng(12345);
  constexpr std::array expectedCosts{4, 9, 22};
  const ItemStack book = itemStack(Items::BOOK);
  for (int slot = 0; slot < 3; ++slot)
    assert(getEnchantmentCost(costRng, slot, 11, book) == expectedCosts[slot]);

  Random tableRng(42);
  const auto selected = selectEnchantment(tableRng, book, 23, [](const auto &spec) {
    return spec.id == "minecraft:breach" || spec.id == "minecraft:lunge";
  });
  assert(!selected.empty() && selected.front().spec->id == "minecraft:lunge" &&
         selected.front().level == 3);

  struct DurabilityCase {
    std::string_view item;
    int amount;
    int remaining;
    int nextDraw;
  };
  constexpr std::array cases{
      DurabilityCase{"minecraft:diamond_pickaxe", 5, 1, -287939186},
      DurabilityCase{"minecraft:diamond_chestplate", 5, 3, -287939186},
      DurabilityCase{"minecraft:diamond_pickaxe", 200, 52, -2134788337},
      DurabilityCase{"minecraft:diamond_chestplate", 200, 142, -2134788337},
  };
  for (const auto &test : cases) {
    Random random(20261);
    const ItemStack stack =
        withItemEnchantment(itemStack(test.item), "minecraft:unbreaking", 3);
    assert(processDurabilityChange(stack, test.amount, &random) == test.remaining);
    assert(random.nextInt() == test.nextDraw);
  }
}

void testOrderedCandidatesAndFreshBook() {
  using namespace EnchantmentHelper;
  const auto book = withItemCustomName(itemStack(Items::BOOK, 12), "Ordinary");
  const auto *sharpness = findEnchantmentSpec("sharpness");
  const auto *protection = findEnchantmentSpec("protection");
  assert(sharpness && protection && sharpness->weight == protection->weight);
  const int cost = std::numeric_limits<int>::max();
  std::array candidates{sharpness, protection};
  Random random(12345);
  LootRng lootRandom(&random);
  const auto first = selectEnchantment(lootRandom, book, cost, candidates);
  std::ranges::reverse(candidates);
  random.setSeed(12345);
  const auto reversed = selectEnchantment(lootRandom, book, cost, candidates);
  assert(!first.empty() && !reversed.empty() &&
         first.front().spec != reversed.front().spec);

  const auto result = enchantItem(lootRandom, book, cost,
                                  std::span<const EnchantmentSpec *const>(&sharpness, 1));
  assert(result.is(Items::ENCHANTED_BOOK) && result.count == 1 &&
         !itemHasComponent(result, "custom_name"));
  assert(result.components->get<ComponentId::StoredEnchantments>() &&
         result.components->get<ComponentId::StoredEnchantments>()->at("minecraft:sharpness") == 1);
  const auto empty = enchantItem(lootRandom, book, cost,
                                 std::span<const EnchantmentSpec *const>{});
  assert(empty.is(Items::ENCHANTED_BOOK) && empty.count == 1 &&
         !hasAnyEnchantments(empty));
  assert(hasAnyEnchantments(enchantItem(lootRandom, book, cost, {})));
}

void testDefensiveSlotGroupsAndProjectileBreach() {
  World world;
  Pig victim;
  const auto protection = withItemEnchantment(itemStack(Items::SADDLE), "protection", 4);
  for (const auto slot : {EquipmentSlot::MainHand, EquipmentSlot::Body,
                          EquipmentSlot::Saddle}) {
    victim.setItemSlot(slot, protection);
  }
  const auto generic = DamageSource::fromKind(DamageKind::Generic);
  assert(EnchantmentHelper::getDamageProtection(victim, generic) == 4.0f);
  victim.setItemSlot(EquipmentSlot::Body, {});
  assert(EnchantmentHelper::getDamageProtection(victim, generic) == 0.0f);
  assert(EnchantmentHelper::getEnchantmentLevel(victim, "protection") == 0);

  Zombie attacker("minecraft:zombie");
  const auto thorns = withItemEnchantment(itemStack(Items::IRON_SWORD), "thorns", 7);
  victim.setItemSlot(EquipmentSlot::OffHand, thorns);
  const auto melee = DamageSource::fromKind(DamageKind::MobAttack, &attacker);
  const float health = attacker.health();
  EnchantmentHelper::doPostAttackEffects(world, victim, melee);
  assert(attacker.health() < health);
  assert(victim.getItemBySlot(EquipmentSlot::OffHand).damageValue() == 2);
  victim.setItemSlot(EquipmentSlot::OffHand, {});

  Arrow arrow;
  arrow.setFiredFromWeapon(withItemEnchantment(itemStack(Items::BOW), "breach", 2));
  const auto hit = DamageSource::fromKind(DamageKind::Projectile, &attacker, &arrow);
  victim.attributes().setBaseValue(AttributeId::Armor, 10.0);
  const float before = victim.health();
  assert(victim.hurtServer(world, hit, 5.0f));
  assert(std::abs(victim.health() - (before - 5.0f)) < 1e-4f);
}

void testProtectionBurningBlastAndFalling() {
  World world;
  setupFlatFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  auto victim = std::make_shared<Zombie>("minecraft:zombie");
  victim->setPos({0.0, 64.0, 0.0});
  victim->attributes().setBaseValue(AttributeId::MaxHealth, 100.0);
  victim->setHealth(100.0f);

  // Full Protection IV (EPF = 16 -> 64% reduction after magic absorb).
  const ItemStack helmProt =
      withItemEnchantment(itemStack("minecraft:iron_helmet"), "minecraft:protection", 4);
  const ItemStack chestProt =
      withItemEnchantment(itemStack("minecraft:iron_chestplate"), "minecraft:protection", 4);
  const ItemStack legsProt =
      withItemEnchantment(itemStack("minecraft:iron_leggings"), "minecraft:protection", 4);
  const ItemStack bootsProt =
      withItemEnchantment(itemStack("minecraft:iron_boots"), "minecraft:protection", 4);
  victim->setItemSlot(EquipmentSlot::Head, helmProt);
  victim->setItemSlot(EquipmentSlot::Chest, chestProt);
  victim->setItemSlot(EquipmentSlot::Legs, legsProt);
  victim->setItemSlot(EquipmentSlot::Feet, bootsProt);

  const float epfAll = EnchantmentHelper::getDamageProtection(
      *victim, DamageSource::fromKind(DamageKind::PlayerAttack));
  assert(std::abs(epfAll - 16.0f) < 1e-4f);

  // Fire Protection IV: 2 * 4 = 8 EPF + BurningTime -60% (0.4x remaining fire ticks).
  victim->setItemSlot(
      EquipmentSlot::Chest,
      withItemEnchantment(itemStack("minecraft:iron_chestplate"), "minecraft:fire_protection", 4));
  const float epfFire = EnchantmentHelper::getDamageProtection(
      *victim, DamageSource::fromKind(DamageKind::Fire));
  // 3 * 4 (Protection IV) + 8 (Fire Prot IV) = 20 (capped at 20).
  assert(std::abs(epfFire - 20.0f) < 1e-4f);
  victim->igniteForSeconds(5.0f);
  assert(victim->remainingFireTicks == 40); // 100 * 0.40

  // Blast Protection IV: +0.60 ExplosionKnockbackResistance + 8 blast EPF.
  victim->setItemSlot(
      EquipmentSlot::Legs,
      withItemEnchantment(itemStack("minecraft:iron_leggings"), "minecraft:blast_protection", 4));
  assert(std::abs(victim->attributeValue(AttributeId::ExplosionKnockbackResistance) -
                  0.6) < 1e-6);
  const float epfBlast = EnchantmentHelper::getDamageProtection(
      *victim, DamageSource::fromKind(DamageKind::Explosion));
  // 2 * 4 + 2 * 4 = 16 EPF (fire_prot doesn't cover explosion).
  assert(std::abs(epfBlast - 16.0f) < 1e-4f);

  // Projectile Protection IV + Feather Falling IV.
  victim->setItemSlot(
      EquipmentSlot::Head,
      withItemEnchantment(itemStack("minecraft:iron_helmet"), "minecraft:projectile_protection", 4));
  victim->setItemSlot(
      EquipmentSlot::Feet,
      withItemEnchantment(itemStack("minecraft:iron_boots"), "minecraft:feather_falling", 4));
  assert(std::abs(EnchantmentHelper::getDamageProtection(
                      *victim, DamageSource::fromKind(DamageKind::Projectile)) -
                  8.0f) < 1e-4f);
  assert(std::abs(EnchantmentHelper::getDamageProtection(
                      *victim, DamageSource::fromKind(DamageKind::Fall)) -
                  12.0f) < 1e-4f);
}

void testOffensiveAndThornsAndUnbreaking() {
  World world;
  setupFlatFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);

  Zombie z("minecraft:zombie");
  Pig pig;
  Spider spider;
  Guardian guardian;
  const DamageSource src = DamageSource::fromKind(DamageKind::PlayerAttack);

  const ItemStack sharpV =
      withItemEnchantment(itemStack("minecraft:diamond_sword"), "minecraft:sharpness", 5);
  assert(std::abs(EnchantmentHelper::modifyDamage(sharpV, pig, src, 8.0f) - 11.0f) <
         1e-4f);

  const ItemStack smiteV =
      withItemEnchantment(itemStack("minecraft:diamond_sword"), "minecraft:smite", 5);
  assert(std::abs(EnchantmentHelper::modifyDamage(smiteV, z, src, 8.0f) - 20.5f) <
         1e-4f);
  assert(std::abs(EnchantmentHelper::modifyDamage(smiteV, pig, src, 8.0f) - 8.0f) <
         1e-4f);

  const ItemStack baneIII = withItemEnchantment(
      itemStack("minecraft:diamond_sword"), "minecraft:bane_of_arthropods", 3);
  assert(std::abs(EnchantmentHelper::modifyDamage(baneIII, spider, src, 8.0f) - 15.5f) <
         1e-4f);

  const ItemStack impV =
      withItemEnchantment(itemStack("minecraft:trident"), "minecraft:impaling", 5);
  assert(std::abs(EnchantmentHelper::modifyDamage(impV, guardian, src, 8.0f) - 20.5f) <
         1e-4f);

  const ItemStack densityIII =
      withItemEnchantment(itemStack("minecraft:mace"), "minecraft:density", 3);
  assert(std::abs(EnchantmentHelper::modifyFallBasedDamage(
                      densityIII, z, src, 4.0, 6.0f) -
                  12.0f) < 1e-4f);

  const ItemStack breachIV =
      withItemEnchantment(itemStack("minecraft:mace"), "minecraft:breach", 4);
  assert(std::abs(EnchantmentHelper::modifyArmorEffectiveness(breachIV, 0.8f) -
                  0.2f) < 1e-4f);

  const ItemStack kbII =
      withItemEnchantment(itemStack("minecraft:diamond_sword"), "minecraft:knockback", 2);
  assert(std::abs(EnchantmentHelper::modifyKnockback(kbII, 0.0f) - 2.0f) < 1e-4f);
  const ItemStack sweepIII = withItemEnchantment(
      itemStack("minecraft:diamond_sword"), "minecraft:sweeping_edge", 3);
  assert(std::abs(EnchantmentHelper::getSweepingDamageRatio(sweepIII) - 0.75f) <
         1e-4f);

  // Fire Aspect + Bane of Arthropods post-attack effects via LivingEntity::hurtServer.
  auto attacker = std::make_shared<Zombie>("minecraft:zombie");
  attacker->setPos({0.0, 64.0, 0.0});
  attacker->setItemSlot(
      EquipmentSlot::MainHand,
      withItemEnchantment(
          withItemEnchantment(itemStack("minecraft:diamond_sword"), "minecraft:fire_aspect", 2),
          "minecraft:bane_of_arthropods", 3));
  auto targetSpider = std::make_shared<Spider>();
  targetSpider->setPos({1.0, 64.0, 0.0});
  const DamageSource meleeSrc =
      DamageSource::fromKind(DamageKind::MobAttack, attacker.get(), attacker.get());
  assert(targetSpider->hurtServer(world, meleeSrc, 1.0f));
  assert(targetSpider->remainingFireTicks == 160);
  assert(targetSpider->hasEffect(MobEffectId::Slowness));

  // Thorns III mutual reflection must NOT cause infinite recursion, and wears durability by 2.
  auto v1 = std::make_shared<Zombie>("minecraft:zombie");
  auto v2 = std::make_shared<Zombie>("minecraft:zombie");
  v1->attributes().setBaseValue(AttributeId::MaxHealth, 100.0);
  v1->setHealth(100.0f);
  v2->attributes().setBaseValue(AttributeId::MaxHealth, 100.0);
  v2->setHealth(100.0f);
  const ItemStack thornsChest =
      withItemEnchantment(itemStack("minecraft:iron_chestplate"), "minecraft:thorns", 3);
  v1->setItemSlot(EquipmentSlot::Chest, thornsChest);
  v2->setItemSlot(EquipmentSlot::Chest, thornsChest);
  int procObs = 0;
  for (int i = 0; i < 40; ++i) {
    v1->invulnerableTime = 0;
    v2->invulnerableTime = 0;
    const float hpBefore = v1->health();
    v2->hurtServer(world, DamageSource::fromKind(DamageKind::MobAttack, v1.get(), v1.get()), 1.0f);
    if (v1->health() < hpBefore)
      ++procObs;
  }
  assert(procObs > 0);
  assert(v2->getItemBySlot(EquipmentSlot::Chest).damageValue() >= 2);

  // Unbreaking III statistical check on tool (25%) vs armor (~70%).
  Random uRng(20261);
  int toolDamageSum = 0;
  int armorDamageSum = 0;
  const ItemStack uPick =
      withItemEnchantment(itemStack("minecraft:diamond_pickaxe"), "minecraft:unbreaking", 3);
  const ItemStack uChest =
      withItemEnchantment(itemStack("minecraft:diamond_chestplate"), "minecraft:unbreaking", 3);
  for (int i = 0; i < 400; ++i) {
    toolDamageSum += EnchantmentHelper::processDurabilityChange(uPick, 1, &uRng);
    armorDamageSum += EnchantmentHelper::processDurabilityChange(uChest, 1, &uRng);
  }
  assert(toolDamageSum > 40 && toolDamageSum < 180);
  assert(armorDamageSum > 220 && armorDamageSum < 350);
}

void testFrostWalkerLocationChanges() {
  World world;
  setupFlatFloor(world, Blocks::STONE.defaultState(), -3, 3, 62, -3, 3);
  ServerPlayer player(world, {0.5, 64.0, 0.5}, "FrostWalker");
  player.onGround = true;
  const auto boots =
      withItemEnchantment(itemStack(Items::DIAMOND_BOOTS), "frost_walker", 1);
  player.setItemSlot(EquipmentSlot::Feet, boots);
  const Pos water{1, 63, 0};
  const auto setWater = [&] {
    world.setBlock(water, Blocks::WATER.defaultState(), 3);
  };
  setWater();
  player.updateLocationEnchantments(world);
  assert(world.getBlock(water).is(Blocks::FROSTED_ICE));

  setWater();
  player.setItemSlot(EquipmentSlot::Feet, boots);
  player.updateLocationEnchantments(world);
  assert(world.getBlock(water).is(Blocks::WATER));

  player.setItemSlot(EquipmentSlot::Feet, withItemDamage(boots, 1));
  player.updateLocationEnchantments(world);
  assert(world.getBlock(water).is(Blocks::FROSTED_ICE));

  setWater();
  player.setPos({0.5, 64.0, 1.5});
  player.updateLocationEnchantments(world);
  assert(world.getBlock(water).is(Blocks::FROSTED_ICE));
}

void testEffectiveWeaponDisablesShield() {
  const auto axe = itemStack(Items::IRON_AXE);
  const auto withWeapon = [](ItemStack stack, float seconds) {
    auto weapon = nbt::Tag::makeCompound();
    weapon.put("disable_blocking_for_seconds", nbt::Tag::makeFloat(seconds));
    ItemComponentData components;
    components.setExtra(ComponentId::Weapon, std::move(weapon));
    return withItemComponents(stack, std::move(components));
  };
  auto blocking = nbt::Tag::makeCompound();
  blocking.put("block_delay_seconds", nbt::Tag::makeFloat(0.0f));
  ItemComponentData components;
  components.setExtra(ComponentId::BlocksAttacks, std::move(blocking));
  const auto shield = withItemComponents(itemStack(Items::SHIELD), components);
  struct Case {
    ItemStack weapon;
    int cooldown;
    bool usingOffhand = false;
  };
  for (const auto &[weapon, cooldown, usingOffhand] :
       std::array{Case{axe, 100},
                  Case{withWeapon(axe, 0.0f), 0},
                  Case{withRemovedItemComponent(axe, "weapon"), 0},
                  Case{withWeapon(itemStack(Items::IRON_SWORD), 1.5f), 30},
                  Case{axe, 0, true}}) {
    World world;
    ServerPlayer defender(world, {0.5, 64.0, 0.5}, "Defender");
    defender.creative = false;
    defender.setItemSlot(EquipmentSlot::OffHand, shield);
    defender.startUsingItem(EquipmentSlot::OffHand, shield, 72000);
    assert(defender.isBlocking());
    defender.setYHeadRot(0.0f);

    LivingEntity attacker("minecraft:villager");
    attacker.setPos({0.5, 64.0, 2.5});
    attacker.setItemSlot(EquipmentSlot::MainHand, weapon);
    if (usingOffhand) {
      attacker.setItemSlot(EquipmentSlot::OffHand, axe);
      attacker.startUsingItem(EquipmentSlot::OffHand, axe, 72000);
    }
    const auto source =
        DamageSource::fromKind(DamageKind::MobAttack, &attacker, &attacker);
    assert(!defender.hurtServer(world, source, 6.0f));
    assert(defender.cooldowns.remainingTicks("minecraft:shield") == cooldown);
    assert(defender.isUsingItem() == (cooldown == 0));
  }
}

void testMendingRespirationFrostSoulSneakAndVanishing() {
  World world;
  setupFlatFloor(world, Blocks::STONE.defaultState(), -6, 6, 62, -6, 6);
  for (int x = -5; x <= 5; ++x) {
    for (int z = -5; z <= 5; ++z)
      world.setBlock(Pos{x, 63, z}, Blocks::WATER.defaultState(), 3);
  }

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "alex");
  player->onGround = true;

  // Mending repairs damaged pickaxe before adding player XP.
  ItemStack mendPick = withItemDamage(
      withItemEnchantment(itemStack("minecraft:diamond_pickaxe"), "minecraft:mending", 1),
      20);
  player->setItemSlot(EquipmentSlot::MainHand, mendPick);
  ExperienceOrb orb(world, Vec3{0.5, 64.0, 0.5}, 5); // up to 10 durability repaired -> 10 left
  player->takeXpDelay = 0;
  orb.playerTouch(world, *player);
  assert(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 10);
  assert(player->totalExperience == 0);

  ExperienceOrb bigOrb(world, Vec3{0.5, 64.0, 0.5}, 12); // repairs remaining 10 (5 xp), 7 xp left -> player!
  player->takeXpDelay = 0;
  bigOrb.playerTouch(world, *player);
  assert(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 0);
  assert(player->totalExperience == 7);

  // Respiration III, Depth Strider III, Swift Sneak III attribute updates.
  player->setItemSlot(
      EquipmentSlot::Head,
      withItemEnchantment(itemStack("minecraft:diamond_helmet"), "minecraft:respiration", 3));
  player->setItemSlot(
      EquipmentSlot::Legs,
      withItemEnchantment(itemStack("minecraft:diamond_leggings"), "minecraft:swift_sneak", 3));
  player->setItemSlot(
      EquipmentSlot::Feet,
      withItemEnchantment(
          withItemEnchantment(itemStack("minecraft:diamond_boots"), "minecraft:depth_strider", 3),
          "minecraft:frost_walker", 2));
  assert(std::abs(player->attributeValue(AttributeId::OxygenBonus) - 3.0) < 1e-6);
  assert(std::abs(player->attributeValue(AttributeId::WaterMovementEfficiency) - 1.0) <
         1e-6);
  assert(std::abs(player->attributeValue(AttributeId::SneakingSpeed) - 0.75) <
         1e-6);

  int iceEvents = 0;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                          const GameEventContext &ctx) {
    if (id != GameEventId::BlockPlace)
      return;
    assert(ctx.sourceEntity == player.get());
    const Pos blockPos{static_cast<int>(std::floor(pos.x)),
                       static_cast<int>(std::floor(pos.y)),
                       static_cast<int>(std::floor(pos.z))};
    assert(world.getBlock(blockPos).is(Blocks::FROSTED_ICE));
    ++iceEvents;
  };
  EnchantmentHelper::runLocationChangedEffects(world, *player, true);
  assert(iceEvents == 45);
  EnchantmentHelper::runLocationChangedEffects(world, *player, true);
  assert(iceEvents == 45);
  world.observers().gameEventObserver = {};
  assert(world.getBlock(Pos{0, 63, 0}).is(Blocks::FROSTED_ICE));
  assert(world.getBlock(Pos{2, 63, 0}).is(Blocks::FROSTED_ICE));

  // Frosted ice melts back into water over scheduled ticks.
  for (int i = 0; i < 600; ++i)
    world.tick();
  assert(world.getBlock(Pos{2, 63, 0}).is(Blocks::WATER));

  // Soul Speed III on soul_sand gives +0.0615 speed + movement efficiency 1.0; off resets to 0.
  const double baseSpeedBefore = player->attributeValue(AttributeId::MovementSpeed);
  world.setBlock(Pos{0, 63, 0}, Blocks::SOUL_SAND.defaultState(), 3);
  player->setPos({0.5, 64.0, 0.5});
  player->setItemSlot(
      EquipmentSlot::Feet,
      withItemEnchantment(itemStack("minecraft:diamond_boots"), "minecraft:soul_speed", 3));
  EnchantmentHelper::runLocationChangedEffects(world, *player, false);
  assert(std::abs(player->attributeValue(AttributeId::MovementEfficiency) - 1.0) <
         1e-6);
  assert(std::abs(player->attributeValue(AttributeId::MovementSpeed) -
                  (baseSpeedBefore + 0.0615)) < 1e-5);
  world.setBlock(Pos{0, 63, 0}, Blocks::STONE.defaultState(), 3);
  player->onGround = false;
  EnchantmentHelper::runLocationChangedEffects(world, *player, true);
  assert(player->attributeValue(AttributeId::MovementEfficiency) == 1.0);
  player->flying = true;
  EnchantmentHelper::runLocationChangedEffects(world, *player, false);
  assert(player->attributeValue(AttributeId::MovementEfficiency) == 0.0);
  world.setBlock(Pos{0, 63, 0}, Blocks::SOUL_SOIL.defaultState(), 3);
  EnchantmentHelper::runLocationChangedEffects(world, *player, false);
  assert(player->attributeValue(AttributeId::MovementEfficiency) == 0.0);
  assert(std::abs(player->attributeValue(AttributeId::MovementSpeed) -
                  baseSpeedBefore) < 1e-6);

  // Vanishing Curse drops nothing on death while normal items drop.
  World deathWorld;
  setupFlatFloor(deathWorld, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  auto deadPlayer = std::make_shared<ServerPlayer>(
      deathWorld, Vec3{1.5, 64.0, 1.5}, "cursed");
  deadPlayer->creative = false;
  deadPlayer->setItemSlot(
      EquipmentSlot::MainHand,
      withItemEnchantment(itemStack("minecraft:diamond_sword"),
                          "minecraft:vanishing_curse", 1));
  deadPlayer->setItemSlot(EquipmentSlot::OffHand,
                          itemStack("minecraft:apple", 1));
  deadPlayer->hurtServer(
      deathWorld, DamageSource::fromKind(DamageKind::PlayerAttack), 100.0f);
  assert(deadPlayer->isDeadOrDying());
  assert(deadPlayer->getItemBySlot(EquipmentSlot::MainHand).empty());
  assert(deadPlayer->getItemBySlot(EquipmentSlot::OffHand).id() ==
         "minecraft:apple");
}

void testWindBurstFollowsMaceSmashMotion() {
  World world;
  setupFlatFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 65.0, 0.5}, "alex");
  world.addEntity(player);
  player->fallDistance = 2.0;
  player->deltaMovement.y = 0.5;
  const Vec3 oldImpact{0.5, 64.5, 0.5};
  player->setIgnoreFallDamageFromCurrentImpulse(true, oldImpact);
  player->setItemSlot(EquipmentSlot::MainHand,
      withItemEnchantment(itemStack(Items::MACE), "minecraft:wind_burst", 1));
  auto target = std::make_shared<LivingEntity>("minecraft:zombie");
  target->setPos({0.5, 64.0, 2.0});
  target->onGround = true;
  world.addEntity(target);
  int bursts = 0;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &) {
    if (id != GameEventId::Explode)
      return;
    ++bursts;
    assert(std::abs(player->deltaMovement.y - 0.01) < 1e-6);
    assert(player->fallDistance == 2.0);
    assert(player->isIgnoringFallDamageFromCurrentImpulse());
    assert(player->currentImpulseImpactPos().y == oldImpact.y);
  };
  assert(player->attack(world, *target));
  assert(bursts == 1 && player->fallDistance == 0.0 && player->deltaMovement.y > 0.01);
}

void testBowCrossbowTridentEnchantments() {
  ItemUseParams params;
  params.eyePos = {0.5, 65.62, 0.5};
  params.yaw = 0.0f;
  params.pitch = 0.0f;
  params.findOrConsumeProjectile = [](bool) -> std::optional<ItemStack> {
    return itemStack("minecraft:arrow", 1);
  };

  // Bow: Power V + Flame + Punch II
  {
    World world;
    setupFlatFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    ItemStack bow = withItemEnchantment(
        withItemEnchantment(
            withItemEnchantment(itemStack("minecraft:bow"), "minecraft:power", 5),
            "minecraft:flame", 1),
        "minecraft:punch", 2);
    bow = withItemEnchantment(std::move(bow), "minecraft:knockback", 2);
    const auto bowRes = releaseUsingItem(world, bow, params, 20);
    assert(bowRes.outcome == InteractionOutcome::Success);
    assert(!world.entities.empty());
    auto *firedArrow = dynamic_cast<AbstractArrow *>(world.entities.back().get());
    assert(firedArrow && firedArrow->isOnFire());
    auto pig = std::make_shared<Pig>();
    pig->attributes().setBaseValue(AttributeId::MaxHealth, 50.0);
    pig->setHealth(50.0f);
    const DamageSource projSrc = DamageSource::fromKind(DamageKind::Projectile);
    assert(EnchantmentHelper::modifyDamage(*firedArrow->firedFromWeapon(), *pig,
                                           projSrc, 2.0f) == 5.0f);
    pig->setPos({0.5, 65.5, 2.0});
    pig->deltaMovement = {};
    firedArrow->setPos({0.5, 65.5, 1.5});
    firedArrow->setDeltaMovement(0.0, 0.0, 1.0);
    world.addEntity(pig);
    firedArrow->tick(world);
    assert(pig->health() < 45.0f && pig->deltaMovement.z > 2.0);
  }

  // Crossbow: Quick Charge III (10 ticks), Multishot (3 arrows), Piercing II (pierceLevel == 2).
  {
    World world;
    setupFlatFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    ItemStack xbow = withItemEnchantment(
        withItemEnchantment(itemStack("minecraft:crossbow"), "minecraft:quick_charge", 3),
        "minecraft:multishot", 1);
    xbow = withItemEnchantment(std::move(xbow), "minecraft:piercing", 2);
    int consumeCalls = 0;
    ItemUseParams xParams = params;
    xParams.findOrConsumeProjectile = [&](bool consume) -> std::optional<ItemStack> {
      if (consume)
        ++consumeCalls;
      return itemStack("minecraft:arrow", 1);
    };
    onUseTickItem(world, xbow, xParams, 72000 - 9);
    assert(releaseUsingItem(world, xbow, xParams, 9).outcome ==
           InteractionOutcome::Pass);
    assert(consumeCalls == 0);
    onUseTickItem(world, xbow, xParams, 72000 - 10);
    assert(releaseUsingItem(world, xbow, xParams, 10).outcome ==
           InteractionOutcome::Success);
    assert(consumeCalls == 1);
    assert(xbow.components &&
           xbow.components->get<ComponentId::ChargedProjectiles>() &&
           xbow.components->get<ComponentId::ChargedProjectiles>()->size() == 3);
    assert(useItemInAir(world, xbow, xParams).outcome ==
           InteractionOutcome::Consume);
    assert(world.entities.size() == 3);
    int creativeOnlyCount = 0;
    for (const auto &ent : world.entities) {
      auto *arr = dynamic_cast<AbstractArrow *>(ent.get());
      assert(arr && arr->pierceLevel() == 2);
      if (arr->pickup == AbstractArrow::Pickup::CreativeOnly)
        ++creativeOnlyCount;
    }
    assert(creativeOnlyCount == 2);
  }

  // Trident: Impaling V adds +12.5 on Guardian (8 + 12.5 = 20.5).
  {
    World world;
    setupFlatFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
    ItemStack trident =
        withItemEnchantment(itemStack("minecraft:trident"), "minecraft:impaling", 5);
    assert(releaseUsingItem(world, trident, params, 15).outcome ==
           InteractionOutcome::Success);
    assert(world.entities.size() == 1);
    auto *thrown = dynamic_cast<ThrownTrident *>(world.entities.back().get());
    assert(thrown && thrown->firedFromWeapon().has_value());
    auto g = std::make_shared<Guardian>();
    g->attributes().setBaseValue(AttributeId::MaxHealth, 30.0);
    g->setHealth(30.0f);
    g->setPos({0.5, 65.5, 2.0});
    thrown->setPos({0.5, 65.5, 1.5});
    thrown->setDeltaMovement({0.0, 0.0, 1.0});
    world.addEntity(g);
    thrown->tick(world);
    assert(g->health() <= 9.6f); // 30 - 20.5 = 9.5
  }
}
} // namespace

int main() {
  testRegistryAndCompatibility();
  testBookshelfCountingAndEnchantItem();
  testLootEnchantItemAtMaximumLevel();
  testEffectiveEnchantingComponents();
  testOrderedCandidatesAndFreshBook();
  testSeededEnchantingAndUnbreaking();
  testDefensiveSlotGroupsAndProjectileBreach();
  testProtectionBurningBlastAndFalling();
  testOffensiveAndThornsAndUnbreaking();
  testMendingRespirationFrostSoulSneakAndVanishing();
  testFrostWalkerLocationChanges();
  testEffectiveWeaponDisablesShield();
  testBowCrossbowTridentEnchantments();
  testWindBurstFollowsMaceSmashMotion();
  std::cout << "enchantment tests passed\n";
  return 0;
}
