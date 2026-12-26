#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "piglin_ai_tests failed at line %d: %s\n", line, expr);
    std::abort();
  }
}

#define P_CHECK(cond) require((cond), #cond, __LINE__)

void loadArea(World &world, int minX, int maxX, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void fillFloor(World &world, const BlockState &state, int minX, int maxX, int y,
               int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, state, 18);
    }
  }
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          bool creative = false,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = creative;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  return player;
}

template <typename MobT>
std::shared_ptr<MobT> spawnMobTyped(World &world, const char *typeId, Vec3 pos) {
  auto mob = createMob(world, typeId);
  P_CHECK(mob != nullptr);
  auto typed = std::dynamic_pointer_cast<MobT>(mob);
  P_CHECK(typed != nullptr);
  typed->setPos(pos);
  typed->onGround = true;
  typed->setYHeadRot(typed->yaw);
  world.addEntity(typed);
  return typed;
}

std::vector<ItemEntity *> findItemEntities(World &world) {
  std::vector<ItemEntity *> out;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->isItemEntity()) {
      out.push_back(static_cast<ItemEntity *>(e.get()));
    }
  }
  return out;
}

void testBarterLootTableAndTags() {
  Random rng(2601);
  std::map<std::string, int> counts;
  bool sawWaterPotion = false;
  bool sawFireResPotion = false;
  bool sawFireResSplash = false;
  bool sawSoulSpeedBook = false;
  bool sawSoulSpeedBoots = false;

  for (int i = 0; i < 4690; ++i) {
    ItemStack s = rollPiglinBarterLoot(rng);
    P_CHECK(!s.empty());
    ++counts[std::string(s.id())];

    if (s.id() == "minecraft:enchanted_book") {
      P_CHECK(s.count == 1);
      P_CHECK(s.components != nullptr);
      const auto *se = s.components->get<ComponentId::StoredEnchantments>();
      P_CHECK(se != nullptr);
      const auto it = se->find("minecraft:soul_speed");
      P_CHECK(it != se->end());
      P_CHECK(it->second >= 1 && it->second <= 3);
      sawSoulSpeedBook = true;
    } else if (s.id() == "minecraft:iron_boots") {
      P_CHECK(s.count == 1);
      const int lvl = s.enchantmentLevel("minecraft:soul_speed");
      P_CHECK(lvl >= 1 && lvl <= 3);
      sawSoulSpeedBoots = true;
    } else if (s.id() == "minecraft:potion") {
      P_CHECK(s.count == 1 && s.components != nullptr);
      const auto *pc = s.components->get<ComponentId::PotionContents>();
      if (pc && pc->potionId == "minecraft:fire_resistance")
        sawFireResPotion = true;
      else if (pc && pc->potionId == "minecraft:water")
        sawWaterPotion = true;
      else
        P_CHECK(false);
    } else if (s.id() == "minecraft:splash_potion") {
      P_CHECK(s.count == 1 && s.components != nullptr);
      P_CHECK(s.components->get<ComponentId::PotionContents>() && s.components->get<ComponentId::PotionContents>()->potionId == "minecraft:fire_resistance");
      sawFireResSplash = true;
    } else if (s.id() == "minecraft:iron_nugget") {
      P_CHECK(s.count >= 10 && s.count <= 36);
    } else if (s.id() == "minecraft:ender_pearl") {
      P_CHECK(s.count >= 2 && s.count <= 4);
    } else if (s.id() == "minecraft:dried_ghast") {
      P_CHECK(s.count == 1);
    } else if (s.id() == "minecraft:string") {
      P_CHECK(s.count >= 3 && s.count <= 9);
    } else if (s.id() == "minecraft:quartz") {
      P_CHECK(s.count >= 5 && s.count <= 12);
    } else if (s.id() == "minecraft:obsidian") {
      P_CHECK(s.count == 1);
    } else if (s.id() == "minecraft:crying_obsidian") {
      P_CHECK(s.count >= 1 && s.count <= 3);
    } else if (s.id() == "minecraft:fire_charge") {
      P_CHECK(s.count == 1);
    } else if (s.id() == "minecraft:leather") {
      P_CHECK(s.count >= 2 && s.count <= 4);
    } else if (s.id() == "minecraft:soul_sand") {
      P_CHECK(s.count >= 2 && s.count <= 8);
    } else if (s.id() == "minecraft:nether_brick") {
      P_CHECK(s.count >= 2 && s.count <= 8);
    } else if (s.id() == "minecraft:spectral_arrow") {
      P_CHECK(s.count >= 6 && s.count <= 12);
    } else if (s.id() == "minecraft:gravel") {
      P_CHECK(s.count >= 8 && s.count <= 16);
    } else if (s.id() == "minecraft:blackstone") {
      P_CHECK(s.count >= 8 && s.count <= 16);
    } else {
      P_CHECK(false);
    }
  }

  P_CHECK(counts.size() == 18); // 18 distinct item IDs (potion has 2 variants, total 19 entries)
  P_CHECK(sawSoulSpeedBook && sawSoulSpeedBoots && sawFireResPotion &&
          sawFireResSplash && sawWaterPotion);
  P_CHECK(counts["minecraft:dried_ghast"] > 0);
  P_CHECK(counts["minecraft:obsidian"] > 0);
  P_CHECK(counts["minecraft:crying_obsidian"] > 0);
  P_CHECK(counts["minecraft:spectral_arrow"] > 0);
  P_CHECK(counts["minecraft:ender_pearl"] > 0);

  P_CHECK(isPiglinBarterCurrency(itemStack("minecraft:gold_ingot", 1)));
  P_CHECK(!isPiglinBarterCurrency(itemStack("minecraft:gold_block", 1)));
  P_CHECK(isPiglinLoved(itemStack("minecraft:gold_ingot", 1)));
  P_CHECK(isPiglinLoved(itemStack("minecraft:gilded_blackstone", 1)));
  P_CHECK(isPiglinLoved(itemStack("minecraft:golden_apple", 1)));
  P_CHECK(isPiglinFood(itemStack("minecraft:porkchop", 1)));
  P_CHECK(isPiglinFood(itemStack("minecraft:cooked_porkchop", 1)));
  P_CHECK(isPiglinSafeArmor(itemStack("minecraft:golden_boots", 1)));
  P_CHECK(!isPiglinSafeArmor(itemStack("minecraft:iron_boots", 1)));
  P_CHECK(isPiglinRepellent(Blocks::SOUL_TORCH.defaultState()));
  P_CHECK(isPiglinRepellent(Blocks::SOUL_FIRE.defaultState()));
  P_CHECK(isPiglinRepellent(Blocks::SOUL_LANTERN.defaultState()));
  P_CHECK(isGuardedByPiglins(Blocks::GOLD_ORE.defaultState()));
  P_CHECK(isGuardedByPiglins(Blocks::CHEST.defaultState()));
  P_CHECK(isGuardedByPiglins(Blocks::BARREL.defaultState()));
  P_CHECK(isGuardedByPiglins(Blocks::ENDER_CHEST.defaultState()));
  P_CHECK(isGuardedByPiglins(Blocks::SHULKER_BOX.defaultState()));
}

void testRightClickBartering() {
  World world(netherDimensionType(), 1000000, "minecraft:the_nether");
  world.setSeed(101);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

  auto piglin = spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 0.5});
  piglin->setImmuneToZombification(true);
  auto player = spawnPlayer(world, {3.5, 64.0, 0.5}, false, "Barterer");
  player->setItemSlot(EquipmentSlot::Feet, itemStack("minecraft:golden_boots", 1));
  player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:gold_ingot", 3));

  P_CHECK(piglin->interact(world, *player));
  P_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).count == 2);
  P_CHECK(piglin->getItemBySlot(EquipmentSlot::OffHand).id() == "minecraft:gold_ingot");
  P_CHECK(piglin->isAdmiringItem());
  P_CHECK(piglin->getArmPose() == PiglinArmPose::AdmiringItem);
  P_CHECK(piglin->brain().isActive(Activity::AdmireItem));

  for (int t = 0; t < 119; ++t) {
    world.tick();
    P_CHECK(piglin->isAdmiringItem());
  }
  world.tick(); // tick 120 expires AdmiringItem -> rolls barter loot
  P_CHECK(!piglin->isAdmiringItem());
  P_CHECK(piglin->getItemBySlot(EquipmentSlot::OffHand).empty());
  const auto items = findItemEntities(world);
  P_CHECK(items.size() == 1);
  P_CHECK(!items[0]->item.empty());
  P_CHECK(items[0]->item.id() != "minecraft:gold_ingot");
  P_CHECK(items[0]->pickupDelay == 10);
}

void testGroundItemBartering() {
  World world(netherDimensionType(), 1000000, "minecraft:the_nether");
  world.setSeed(202);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

  auto piglin = spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 0.5});
  auto drop = std::make_shared<ItemEntity>(
      world, Vec3{4.5, 64.0, 0.5}, itemStack("minecraft:gold_ingot", 2), Vec3{});
  drop->pickupDelay = 0;
  world.addEntity(drop);

  bool pickedUp = false;
  for (int t = 0; t < 80; ++t) {
    world.tick();
    if (piglin->getItemBySlot(EquipmentSlot::OffHand).id() == "minecraft:gold_ingot") {
      pickedUp = true;
      break;
    }
  }
  P_CHECK(pickedUp);
  P_CHECK(!drop->isRemoved() && drop->item.count == 1);
  P_CHECK(piglin->isAdmiringItem());

  for (int t = 0; t < 125; ++t) {
    world.tick();
  }
  // Finish second ingot if Piglin picked it up immediately after the first barter.
  for (int t = 0; t < 125 && !piglin->getItemBySlot(EquipmentSlot::OffHand).empty(); ++t) {
    world.tick();
  }
  P_CHECK(piglin->getItemBySlot(EquipmentSlot::OffHand).empty());
  const auto items = findItemEntities(world);
  // Original remaining 1 gold_ingot (unless also picked up and bartered) + barter output(s)
  bool foundNonGoldOutput = false;
  for (ItemEntity *ie : items) {
    if (ie->item.id() != "minecraft:gold_ingot") {
      foundNonGoldOutput = true;
    }
  }
  P_CHECK(foundNonGoldOutput);
}

void testHurtCancelsBarteringAndDeathDrops() {
  World world(netherDimensionType(), 1000000, "minecraft:the_nether");
  world.setSeed(303);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

  auto piglin1 = spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 0.5});
  auto piglin2 = spawnMobTyped<Piglin>(world, "minecraft:piglin", {4.5, 64.0, 0.5});
  auto player = spawnPlayer(world, {2.5, 64.0, 2.5}, false, "Attacker");
  player->setItemSlot(EquipmentSlot::Feet, itemStack("minecraft:golden_boots", 1));
  ItemComponentData name;
  name.setCustomName("Interrupted barter");
  const auto gold = withItemComponents(ItemStack(Items::GOLD_INGOT, 1), name);
  player->setItemSlot(EquipmentSlot::MainHand, gold);

  // Tick 10 ticks so staggered sensors populate NearbyAdultPiglins.
  for (int t = 0; t < 10; ++t)
    world.tick();
  P_CHECK(piglin1->interact(world, *player));
  P_CHECK(piglin1->isAdmiringItem());

  // Hurt piglin1 mid-admire.
  P_CHECK(piglin1->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      2.0f));
  P_CHECK(!piglin1->isAdmiringItem());
  P_CHECK(piglin1->brain().hasMemoryValue(MemoryModuleType::AdmiringDisabled));
  P_CHECK(piglin1->brain().getTimeUntilExpiry(
              MemoryModuleType::AdmiringDisabled) == 400);
  for (const auto &slot : piglin1->inventory())
    P_CHECK(slot.empty());
  P_CHECK(piglin1->getItemBySlot(EquipmentSlot::OffHand).empty());
  P_CHECK(piglin1->brain().hasMemoryValue(MemoryModuleType::AngryAt));
  P_CHECK(piglin1->getTarget() != nullptr);
  P_CHECK(piglin2->brain().hasMemoryValue(MemoryModuleType::AngryAt));

  for (int t = 0; t < 130; ++t) {
    world.tick();
  }
  // No barter loot should have been rolled.
  P_CHECK(findItemEntities(world).empty());

  // Existing inventory still drops, but the interrupted payment was consumed.
  P_CHECK(piglin1->addToInventory(ItemStack(Items::GOLD_NUGGET, 3)).empty());
  piglin1->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      100.0f);
  P_CHECK(piglin1->isDeadOrDying());
  bool foundNuggets = false;
  for (const auto *ie : findItemEntities(world)) {
    P_CHECK(!ie->item.isSameItemSameComponents(gold));
    if (ie->item.is(Items::GOLD_NUGGET) && ie->item.count == 3)
      foundNuggets = true;
  }
  P_CHECK(foundNuggets);
}

void testAdmiringDisabledByPlayerOnly() {
  World world(netherDimensionType(), 1000000, "minecraft:the_nether");
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -8, 8, 63, -8, 8);
  auto player = spawnPlayer(world, {2.5, 64.0, 0.5});
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::GOLD_INGOT, 2));
  auto piglin = spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64, 0.5});
  auto hoglin = spawnMobTyped<Hoglin>(world, "minecraft:hoglin", {0.5, 64, 2.5});
  constexpr auto disabled = MemoryModuleType::AdmiringDisabled;
  P_CHECK(piglin->interact(world, *player));
  P_CHECK(piglin->hurtServer(
      world, DamageSource::fromKind(DamageKind::MobAttack, hoglin.get()), 2.0f));
  P_CHECK(!piglin->isAdmiringItem() && !piglin->brain().hasMemoryValue(disabled));
  P_CHECK(piglin->getItemBySlot(EquipmentSlot::OffHand).empty());
  P_CHECK(piglin->interact(world, *player));

  // Isolate the timer from combat. Keep the victim in a one-block pen.
  hoglin->discard();
  for (const Pos pos : {Pos{-1, 64, 0}, Pos{1, 64, 0}, Pos{0, 64, -1},
                        Pos{0, 64, 1}}) {
    world.setBlock(pos, Blocks::STONE.defaultState(), 18);
    world.setBlock(pos.relative(Direction::Up), Blocks::STONE.defaultState(), 18);
  }
  for (int t = 0; t < 20; ++t)
    world.tick();
  P_CHECK(piglin->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()), 2.0f));
  player->creative = true;
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::GOLD_INGOT, 1));
  for (int t = 0; t < 210; ++t)
    world.tick();
  P_CHECK(piglin->brain().getTimeUntilExpiry(disabled) == 190);
  P_CHECK(!piglin->interact(world, *player));
  for (int t = 210; t < 400; ++t)
    world.tick();
  // 26.1 MemorySlot checks expiry before decrementing the remaining TTL.
  P_CHECK(piglin->brain().getTimeUntilExpiry(disabled) == 0);
  P_CHECK(!piglin->interact(world, *player));
  world.tick();
  P_CHECK(!piglin->brain().hasMemoryValue(disabled));
  P_CHECK(piglin->interact(world, *player));
}

void testGoldArmorNeutralityAndAngerNearby() {
  World world(netherDimensionType(), 1000000, "minecraft:the_nether");
  world.setSeed(404);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

  auto piglin = spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 0.5});
  auto player = spawnPlayer(world, {5.5, 64.0, 0.5}, false, "Miner");
  player->setItemSlot(EquipmentSlot::Feet, itemStack("minecraft:golden_boots", 1));

  for (int t = 0; t < 20; ++t) {
    world.tick();
  }
  P_CHECK(piglin->getTarget() == nullptr);
  P_CHECK(!piglin->isAggressive());

  // Guarded block break / chest open triggers PiglinAi::angerNearbyPiglins.
  PiglinAi::angerNearbyPiglins(world, *player, true);
  P_CHECK(piglin->brain().hasMemoryValue(MemoryModuleType::AngryAt));
  P_CHECK(piglin->getTarget().get() == player.get());
  P_CHECK(piglin->isAggressive());

  // Unarmored survival player is attacked on sight.
  auto piglin2 = spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 12.5});
  auto unarmored = spawnPlayer(world, {5.5, 64.0, 12.5}, false, "Unarmored");
  for (int t = 0; t < 15; ++t) {
    world.tick();
  }
  P_CHECK(piglin2->getTarget().get() == unarmored.get());
}

void testCrossbowAndMeleeCombat() {
  // Crossbow Piglin charges and fires Arrow.
  {
    World world(netherDimensionType(), 1000000, "minecraft:the_nether");
    world.setSeed(505);
    fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

    auto crossbowPiglin =
        spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 0.5});
    crossbowPiglin->setItemSlot(EquipmentSlot::MainHand,
                                itemStack("minecraft:crossbow", 1));
    auto target = spawnPlayer(world, {6.5, 64.0, 0.5}, false, "Target");

    bool sawCharging = false;
    bool sawArrow = false;
    for (int t = 0; t < 90; ++t) {
      world.tick();
      if (crossbowPiglin->isChargingCrossbow())
        sawCharging = true;
      for (const auto &e : world.entities) {
        if (e && !e->isRemoved() && e->typeName() == "minecraft:arrow") {
          sawArrow = true;
          break;
        }
      }
      if (sawArrow)
        break;
    }
    P_CHECK(sawCharging);
    P_CHECK(sawArrow);
  }

  // Melee Piglin with golden_sword chases and hits target.
  {
    World world(netherDimensionType(), 1000000, "minecraft:the_nether");
    world.setSeed(506);
    fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

    auto meleePiglin =
        spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 0.5});
    meleePiglin->setItemSlot(EquipmentSlot::MainHand,
                             itemStack("minecraft:golden_sword", 1));
    auto target = spawnPlayer(world, {3.5, 64.0, 0.5}, false, "MeleeTarget");
    const float startHp = target->health();

    for (int t = 0; t < 80; ++t) {
      world.tick();
      if (target->health() < startHp)
        break;
    }
    P_CHECK(target->health() < startHp);
  }
}

void testRepellentAndZombifiedAvoidance() {
  World world(netherDimensionType(), 1000000, "minecraft:the_nether");
  world.setSeed(606);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -20, 20, 63, -20, 20);

  auto piglin = spawnMobTyped<Piglin>(world, "minecraft:piglin", {0.5, 64.0, 0.5});
  world.setBlock(Pos{2, 64, 0}, Blocks::SOUL_TORCH.defaultState(), 3);
  const double startDist =
      std::hypot(piglin->position.x - 2.5, piglin->position.z - 0.5);

  for (int t = 0; t < 40; ++t) {
    world.tick();
  }
  P_CHECK(piglin->brain().hasMemoryValue(MemoryModuleType::NearestRepellent));
  const double afterDist =
      std::hypot(piglin->position.x - 2.5, piglin->position.z - 0.5);
  P_CHECK(afterDist > startDist + 0.5);

  // Clear soul torch, spawn ZombifiedPiglin nearby -> Activity::Avoid.
  world.removeBlock(Pos{2, 64, 0});
  auto zp = spawnMobTyped<ZombifiedPiglin>(
      world, "minecraft:zombified_piglin",
      {piglin->position.x + 2.0, 64.0, piglin->position.z});
  (void)zp;
  for (int t = 0; t < 15; ++t) {
    world.tick();
  }
  P_CHECK(piglin->brain().hasMemoryValue(MemoryModuleType::NearestVisibleZombified));
  P_CHECK(piglin->brain().hasMemoryValue(MemoryModuleType::AvoidTarget));
  P_CHECK(piglin->brain().isActive(Activity::Avoid));
}

void testOverworldZombificationAndNbtRoundtrip() {
  // Overworld conversion after 300 ticks for Piglin & PiglinBrute.
  {
    World overworld(overworldDimensionType(), 1000000, "minecraft:overworld");
    overworld.setSeed(707);
    fillFloor(overworld, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

    auto piglin = spawnMobTyped<Piglin>(overworld, "minecraft:piglin", {0.5, 64.0, 0.5});
    piglin->setBaby(true);
    piglin->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:golden_helmet", 1));
    piglin->setTimeInOverworld(299);

    auto brute = spawnMobTyped<PiglinBrute>(overworld, "minecraft:piglin_brute", {3.5, 64.0, 0.5});
    brute->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:golden_axe", 1));
    brute->setTimeInOverworld(299);

    auto immune = spawnMobTyped<Piglin>(overworld, "minecraft:piglin", {6.5, 64.0, 0.5});
    immune->setImmuneToZombification(true);
    immune->setTimeInOverworld(299);

    overworld.tick(); // 300 -> not > 300 yet
    P_CHECK(!piglin->isRemoved());
    P_CHECK(!brute->isRemoved());

    overworld.tick(); // 301 > 300 -> converts!
    P_CHECK(piglin->isRemoved());
    P_CHECK(brute->isRemoved());
    P_CHECK(!immune->isRemoved());
    P_CHECK(immune->timeInOverworld() == 0);

    int convertedCount = 0;
    bool sawBabyHelmetZombified = false;
    bool sawAxeZombified = false;
    for (const auto &e : overworld.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:zombified_piglin") {
        auto *zp = dynamic_cast<ZombifiedPiglin *>(e.get());
        P_CHECK(zp != nullptr);
        P_CHECK(zp->hasEffect(MobEffectId::Nausea));
        const auto *nausea = zp->getEffect(MobEffectId::Nausea);
        P_CHECK(nausea != nullptr && nausea->duration >= 198);
        ++convertedCount;
        if (zp->isBaby() &&
            zp->getItemBySlot(EquipmentSlot::Head).id() == "minecraft:golden_helmet") {
          sawBabyHelmetZombified = true;
        }
        if (zp->getItemBySlot(EquipmentSlot::MainHand).id() == "minecraft:golden_axe") {
          sawAxeZombified = true;
        }
      }
    }
    P_CHECK(convertedCount == 2);
    P_CHECK(sawBabyHelmetZombified);
    P_CHECK(sawAxeZombified);
  }

  // NBT roundtrip.
  {
    World world;
    auto piglin = spawnMobTyped<Piglin>(world, "minecraft:piglin", {1.5, 64.0, 2.5});
    piglin->setImmuneToZombification(true);
    piglin->setTimeInOverworld(123);
    piglin->setCannotHunt(true);
    piglin->setBaby(true);
    piglin->addToInventory(itemStack("minecraft:obsidian", 3));

    std::string err;
    const nbt::Tag encoded = entity_codec::encodeEntityNbt(*piglin, err);
    P_CHECK(err.empty());
    const auto decodedResult = entity_codec::decodeEntityNbt(world, encoded);
    P_CHECK(decodedResult.status == entity_codec::DecodeStatus::Ok);
    P_CHECK(decodedResult.entity != nullptr);
    auto decoded = std::dynamic_pointer_cast<Piglin>(decodedResult.entity);
    P_CHECK(decoded != nullptr);
    P_CHECK(decoded->isImmuneToZombification());
    P_CHECK(decoded->timeInOverworld() == 123);
    P_CHECK(decoded->cannotHunt());
    P_CHECK(decoded->isBaby());
    P_CHECK(!decoded->inventory().empty());
    P_CHECK(decoded->inventory()[0].id() == "minecraft:obsidian" &&
            decoded->inventory()[0].count == 3);
  }
}

void testPiglinBruteBehavior() {
  World world(netherDimensionType(), 1000000, "minecraft:the_nether");
  world.setSeed(808);
  fillFloor(world, Blocks::NETHERRACK.defaultState(), -16, 16, 63, -16, 16);

  auto brute =
      spawnMobTyped<PiglinBrute>(world, "minecraft:piglin_brute", {0.5, 64.0, 0.5});
  brute->finalizeSpawn(world, EntitySpawnReason::Structure);
  P_CHECK(brute->getItemBySlot(EquipmentSlot::MainHand).id() == "minecraft:golden_axe");
  P_CHECK(brute->brain().hasMemoryValue(MemoryModuleType::Home));

  auto goldPlayer = spawnPlayer(world, {5.5, 64.0, 0.5}, false, "FullGold");
  goldPlayer->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:golden_helmet", 1));
  goldPlayer->setItemSlot(EquipmentSlot::Chest, itemStack("minecraft:golden_chestplate", 1));
  goldPlayer->setItemSlot(EquipmentSlot::Legs, itemStack("minecraft:golden_leggings", 1));
  goldPlayer->setItemSlot(EquipmentSlot::Feet, itemStack("minecraft:golden_boots", 1));
  goldPlayer->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:gold_ingot", 1));

  // Refuses bartering.
  P_CHECK(!brute->interact(world, *goldPlayer));
  P_CHECK(goldPlayer->getItemBySlot(EquipmentSlot::MainHand).count == 1);

  // Attacks player wearing full gold armor on sight.
  for (int t = 0; t < 15; ++t) {
    world.tick();
  }
  P_CHECK(brute->getTarget().get() == goldPlayer.get());
  P_CHECK(brute->isAggressive());
  P_CHECK(brute->getArmPose() == PiglinArmPose::AttackingWithMeleeWeapon);
  P_CHECK(brute->brain().isActive(Activity::Fight));
}

} // namespace

int main() {
  testBarterLootTableAndTags();
  testRightClickBartering();
  testGroundItemBartering();
  testHurtCancelsBarteringAndDeathDrops();
  testAdmiringDisabledByPlayerOnly();
  testGoldArmorNeutralityAndAngerNearby();
  testCrossbowAndMeleeCombat();
  testRepellentAndZombifiedAvoidance();
  testOverworldZombificationAndNbtRoundtrip();
  testPiglinBruteBehavior();
  std::cout << "piglin_ai_tests ok\n";
  return 0;
}
