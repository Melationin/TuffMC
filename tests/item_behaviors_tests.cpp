#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#ifdef TUFF_HAVE_PROTOCOL
#include "tuff/network/session.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "item_behaviors_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define CHECK(cond) require((cond), #cond, __LINE__)

void loadFloor(World &world, int minCx = -1, int maxCx = 1, int minCz = -1,
               int maxCz = 1) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                         Blocks::STONE.defaultState(), 18);
        }
      }
    }
  }
}

std::shared_ptr<ServerPlayer> makePlayer(World &world, Vec3 pos,
                                         bool creative = false) {
  auto player = std::make_shared<ServerPlayer>(world, pos, "Tester");
  player->creative = creative;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  return player;
}

void testPotionRegistryAndPotions() {
  const auto potions = allPotions();
  CHECK(potions.size() == 46);
  CHECK(potions.front().registryId == 0);
  CHECK(potions.front().name == "minecraft:water");
  CHECK(potions.front().isWater());
  CHECK(potions.back().registryId == 45);
  CHECK(potions.back().name == "minecraft:infested");

  for (int id = 0; id < 46; ++id) {
    const PotionDef *byId = potionByRegistryId(id);
    CHECK(byId != nullptr);
    CHECK(byId->registryId == id);
    const PotionDef *byFull = potionByName(byId->name);
    CHECK(byFull == byId);
    const std::string_view shortName = byId->name.substr(10);
    CHECK(potionByName(shortName) == byId);
  }
  CHECK(potionByRegistryId(-1) == nullptr);
  CHECK(potionByRegistryId(46) == nullptr);
  CHECK(potionByName("minecraft:nonexistent") == nullptr);

  // Drinkable PotionItem + glass_bottle remainder
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  ItemStack swift = makePotionStack("minecraft:potion", "swiftness", 1);
  CHECK(swift.components && swift.components->get<ComponentId::PotionContents>() && swift.components->get<ComponentId::PotionContents>()->potionId == "minecraft:swiftness");
  ItemUseParams up;
  up.eyePos = {4.5, 65.62, 4.5};
  up.player = player.get();
  up.creative = false;
  auto res = useItemInAir(world, swift, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(swift.id() == "minecraft:glass_bottle");
  CHECK(swift.count == 1);
  CHECK(player->hasEffect(MobEffectId::Speed));

  // MilkBucketItem clears active effects and returns bucket
  ItemStack milk = itemStack(Items::MILK_BUCKET, 1);
  res = useItemInAir(world, milk, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(milk.id() == "minecraft:bucket");
  CHECK(!player->hasEffect(MobEffectId::Speed));

  // LingeringPotionItem throws ThrownLingeringPotion and spawns AreaEffectCloud
  ItemStack lingering =
      makePotionStack("minecraft:lingering_potion", "healing", 1);
  res = useItemInAir(world, lingering, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(lingering.empty());
  auto *thrownLingering =
      dynamic_cast<ThrownLingeringPotion *>(world.entities.back().get());
  CHECK(thrownLingering != nullptr);
  thrownLingering->setPos({4.5, 64.2, 5.5});
  thrownLingering->deltaMovement = {0.0, -0.5, 0.0};
  for (int t = 0; t < 5 && !thrownLingering->isRemoved(); ++t)
    world.tick();
  CHECK(thrownLingering->isRemoved());
  CHECK(dynamic_cast<AreaEffectCloud *>(world.entities.back().get()) != nullptr);

  // SplashPotionItem throw + splash (undead heal/harm inversion + water fire extinguish)
  player->setHealth(10.0f);
  auto zombie = createMob(world, "minecraft:zombie");
  CHECK(zombie != nullptr);
  zombie->setPos({4.5, 64.0, 6.5});
  zombie->setHealth(20.0f);
  world.addEntity(zombie);

  ItemStack splashHeal =
      makePotionStack("minecraft:splash_potion", "minecraft:healing", 1);
  up.pitch = 90.0f;
  res = useItemInAir(world, splashHeal, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(splashHeal.empty());
  auto *thrownHeal =
      dynamic_cast<ThrownPotion *>(world.entities.back().get());
  CHECK(thrownHeal != nullptr);
  CHECK(thrownHeal->effects().size() == 1);
  CHECK(thrownHeal->effects()[0].effect == MobEffectId::InstantHealth);
  // Move thrown potion directly near player & zombie and tick to hit ground
  thrownHeal->setPos({4.5, 64.2, 5.5});
  thrownHeal->deltaMovement = {0.0, -0.5, 0.0};
  for (int t = 0; t < 5 && !thrownHeal->isRemoved(); ++t)
    world.tick();
  CHECK(thrownHeal->isRemoved());
  CHECK(player->health() > 10.0f);
  CHECK(zombie->health() < 20.0f);

  // InstantDamage heals undead and hurts living
  const float zombieBeforeHarm = zombie->health();
  const float playerBeforeHarm = player->health();
  auto harmPotion = std::make_shared<ThrownPotion>(
      makePotionStack("minecraft:splash_potion", "minecraft:harming", 1));
  harmPotion->setPos({4.5, 64.2, 5.5});
  harmPotion->deltaMovement = {0.0, -0.5, 0.0};
  world.addEntity(harmPotion);
  for (int t = 0; t < 5 && !harmPotion->isRemoved(); ++t)
    world.tick();
  CHECK(harmPotion->isRemoved());
  CHECK(zombie->health() > zombieBeforeHarm);
  CHECK(player->health() < playerBeforeHarm);

  // Water splash potion extinguishes burning mob
  world.setBlock({4, 68, 6}, Blocks::STONE.defaultState(), 3);
  zombie->igniteForTicks(200);
  CHECK(zombie->isOnFire());
  auto waterPotion = std::make_shared<ThrownPotion>(
      makePotionStack("minecraft:splash_potion", "minecraft:water", 1));
  waterPotion->setPos({4.5, 64.2, 6.5});
  waterPotion->deltaMovement = {0.0, -0.5, 0.0};
  world.addEntity(waterPotion);
  for (int t = 0; t < 5 && !waterPotion->isRemoved(); ++t)
    world.tick();
  CHECK(waterPotion->isRemoved());
  CHECK(!zombie->isOnFire());
}

void testSpawnEggsAndMobBuckets() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {2.5, 64.0, 2.5}, false);

  // useOn block for multiple spawn egg varieties + customName transfer
  const std::pair<const Item *, std::string_view> eggs[] = {
      {&Items::PIG_SPAWN_EGG, "minecraft:pig"},
      {&Items::VILLAGER_SPAWN_EGG, "minecraft:villager"},
      {&Items::PIGLIN_SPAWN_EGG, "minecraft:piglin"},
      {&Items::ENDERMAN_SPAWN_EGG, "minecraft:enderman"},
      {&Items::SHULKER_SPAWN_EGG, "minecraft:shulker"},
  };
  ItemUseOnParams on;
  on.clickedFace = Direction::Up;
  on.creative = false;
  on.player = player.get();
  int xCursor = 4;
  for (const auto &[eggItem, expectedMob] : eggs) {
    ItemStack egg = withItemCustomName(itemStack(*eggItem, 2), "Pet");
    on.clickedPos = {xCursor, 63, 4};
    const std::size_t before = world.entities.size();
    const auto res = useItemOnBlock(world, egg, on);
    CHECK(res.outcome == InteractionOutcome::Success);
    CHECK(egg.count == 1);
    CHECK(world.entities.size() == before + 1);
    Entity *spawned = world.entities.back().get();
    CHECK(spawned->typeName() == expectedMob);
    CHECK(spawned->customName() && *spawned->customName() == "Pet");
    ++xCursor;
  }

  // EnderDragon spawn egg is now supported; unloaded target fails cleanly
  ItemStack dragonEgg = itemStack(Items::ENDER_DRAGON_SPAWN_EGG, 2);
  on.clickedPos = {10, 63, 4};
  CHECK(useItemOnBlock(world, dragonEgg, on).outcome ==
        InteractionOutcome::Success);
  CHECK(dragonEgg.count == 1);
  on.clickedPos = {1000, 63, 1000};
  CHECK(useItemOnBlock(world, dragonEgg, on).outcome ==
        InteractionOutcome::Fail);
  CHECK(dragonEgg.count == 1);

  // Spawn egg use on water
  world.setBlock({2, 63, 10}, Blocks::WATER.defaultState(), 3);
  ItemUseParams waterUp;
  waterUp.eyePos = {2.5, 65.62, 10.5};
  waterUp.pitch = 90.0f;
  waterUp.player = player.get();
  ItemStack codEgg = itemStack(Items::COD_SPAWN_EGG, 1);
  CHECK(useItemInAir(world, codEgg, waterUp).outcome ==
        InteractionOutcome::Success);
  CHECK(codEgg.empty());
  auto *spawnedCod = dynamic_cast<Cod *>(world.entities.back().get());
  CHECK(spawnedCod != nullptr);

  for (const auto &[eggItem, type] : {
           std::pair{&Items::PIG_SPAWN_EGG, "minecraft:pig"},
           std::pair{&Items::COW_SPAWN_EGG, "minecraft:cow"}}) {
    auto adult = createMob(world, type);
    CHECK(adult && !adult->isBaby());
    adult->setPos({6.5, 64.0, 10.5});
    world.addEntity(adult);
    ItemComponentData eggComponents;
    eggComponents.setCustomName("Baby");
    nbt::Tag entityData = nbt::Tag::makeCompound();
    entityData.put("id", nbt::Tag::makeString(type));
    entityData.put("Age", nbt::Tag::makeInt(0));
    eggComponents.setExtra("minecraft:entity_data", std::move(entityData));
    nbt::Tag customData = nbt::Tag::makeCompound();
    customData.put("calf_test", nbt::Tag::makeByte(1));
    eggComponents.setExtra("minecraft:custom_data", customData);
    ItemStack egg = withItemComponents(itemStack(*eggItem), std::move(eggComponents));
    const std::size_t before = world.entities.size();
    CHECK(interactItemOnLivingEntity(world, egg, *player, *adult).consumesAction());
    CHECK(egg.empty() && world.entities.size() == before + 1);
    auto *baby = dynamic_cast<Mob *>(world.entities.back().get());
    CHECK(baby && baby->typeName() == type && baby->isBaby());
    CHECK(baby->customName() == "Baby");
    CHECK(baby->extraNbt && baby->extraNbt->get("data") &&
          nbt_util::tagsEqual(*baby->extraNbt->get("data"), customData));
  }

  // MobBucketItem placing water + Cod(fromBucket == true) + bucket remainder
  world.setBlock({8, 63, 10}, Blocks::STONE.defaultState(), 3);
  world.setBlock({8, 64, 10}, Blocks::AIR.defaultState(), 3);
  waterUp.eyePos = {8.5, 66.0, 10.5};
  waterUp.pitch = 90.0f;
  ItemStack codBucket =
      withItemCustomName(itemStack(Items::COD_BUCKET, 1), "Nemo");
  CHECK(useItemInAir(world, codBucket, waterUp).outcome ==
        InteractionOutcome::Success);
  CHECK(codBucket.id() == "minecraft:bucket");
  CHECK(world.getBlock({8, 64, 10}).is(Blocks::WATER));
  auto *bucketedCod = dynamic_cast<Cod *>(world.entities.back().get());
  CHECK(bucketedCod != nullptr && bucketedCod->fromBucket());
  CHECK(bucketedCod->customName() && *bucketedCod->customName() == "Nemo");

  // AbstractFish::interact scooping Cod with water_bucket into cod_bucket
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack(Items::WATER_BUCKET, 1));
  CHECK(bucketedCod->interact(world, *player));
  CHECK(bucketedCod->isRemoved());
  const ItemStack &scooped = player->getItemBySlot(EquipmentSlot::MainHand);
  CHECK(scooped.id() == "minecraft:cod_bucket");
  CHECK(scooped.components && scooped.components->customNamePlain() == "Nemo");
}

void testCowDyeNameTagShearsAndCarvedPumpkin() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {3.5, 64.0, 3.5}, false);

  // Cow::interact milking
  auto cow = createMob(world, "minecraft:cow");
  CHECK(cow != nullptr);
  cow->setPos({4.5, 64.0, 3.5});
  world.addEntity(cow);
  player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::BUCKET, 1));
  CHECK(cow->interact(world, *player));
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).id() ==
        "minecraft:milk_bucket");

  // Mooshroom::interact stew
  auto mooshroom = createMob(world, "minecraft:mooshroom");
  CHECK(mooshroom != nullptr);
  mooshroom->setPos({5.5, 64.0, 3.5});
  world.addEntity(mooshroom);
  player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::BOWL, 1));
  CHECK(mooshroom->interact(world, *player));
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).id() ==
        "minecraft:mushroom_stew");

  // DyeItem dyeing Sheep & NameTagItem naming mob
  auto sheep =
      std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
  CHECK(sheep != nullptr);
  sheep->setPos({6.5, 64.0, 3.5});
  sheep->setColor(0); // white
  world.addEntity(sheep);

  ItemStack redDye = itemStack(Items::RED_DYE, 2);
  CHECK(interactItemOnLivingEntity(world, redDye, *player, *sheep, false)
            .outcome == InteractionOutcome::Success);
  CHECK(sheep->color() == 14);
  CHECK(redDye.count == 1);

  ItemStack tag = withItemCustomName(itemStack(Items::NAME_TAG, 2), "Woolly");
  CHECK(interactItemOnLivingEntity(world, tag, *player, *sheep, false).outcome ==
        InteractionOutcome::Success);
  CHECK(tag.count == 1);
  CHECK(sheep->customName() && *sheep->customName() == "Woolly");
  CHECK(sheep->isPersistenceRequired());

  // ShearsItem::useOn carving Pumpkin -> CarvedPumpkin + 4 pumpkin_seeds
  world.setBlock({10, 64, 4}, Blocks::PUMPKIN.defaultState(), 3);
  ItemStack shears = itemStack(Items::SHEARS, 1);
  ItemUseOnParams on;
  on.clickedPos = {10, 64, 4};
  on.clickedFace = Direction::North;
  on.player = player.get();
  const std::size_t beforeSeeds = world.entities.size();
  CHECK(useItemOnBlock(world, shears, on).outcome ==
        InteractionOutcome::Success);
  CHECK(world.getBlock({10, 64, 4}).is(Blocks::CARVED_PUMPKIN));
  CHECK(world.getBlock({10, 64, 4}).getView("facing") == "north");
  CHECK(shears.damageValue() == 1);
  CHECK(world.entities.size() == beforeSeeds + 1);
  auto *seedDrop = dynamic_cast<ItemEntity *>(world.entities.back().get());
  CHECK(seedDrop != nullptr && seedDrop->item.id() == "minecraft:pumpkin_seeds" &&
        seedDrop->item.count == 4);

  // CarvedPumpkin manual placement -> SnowGolem
  world.setBlock({0, 64, 0}, Blocks::SNOW_BLOCK.defaultState(), 3);
  world.setBlock({0, 65, 0}, Blocks::SNOW_BLOCK.defaultState(), 3);
  const std::size_t beforeSnowGolem = world.entities.size();
  world.setBlock({0, 66, 0}, Blocks::CARVED_PUMPKIN.defaultState(), 11);
  CHECK(world.entities.size() == beforeSnowGolem + 1);
  auto *snowGolem = dynamic_cast<SnowGolem *>(world.entities.back().get());
  CHECK(snowGolem != nullptr);
  CHECK(world.getBlock({0, 64, 0}).isAir());
  CHECK(world.getBlock({0, 65, 0}).isAir());
  CHECK(world.getBlock({0, 66, 0}).isAir());

  // CarvedPumpkin manual placement -> IronGolem (T-pattern)
  world.setBlock({-5, 64, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  world.setBlock({-5, 65, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  world.setBlock({-6, 65, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  world.setBlock({-4, 65, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  const std::size_t beforeIronGolem = world.entities.size();
  world.setBlock({-5, 66, 0}, Blocks::CARVED_PUMPKIN.defaultState(), 11);
  CHECK(world.entities.size() == beforeIronGolem + 1);
  auto *ironGolem = dynamic_cast<IronGolem *>(world.entities.back().get());
  CHECK(ironGolem != nullptr && ironGolem->isPlayerCreated());
  CHECK(world.getBlock({-5, 64, 0}).isAir());
  CHECK(world.getBlock({-5, 65, 0}).isAir());
  CHECK(world.getBlock({-6, 65, 0}).isAir());
  CHECK(world.getBlock({-4, 65, 0}).isAir());
  CHECK(world.getBlock({-5, 66, 0}).isAir());
}

void testBowCrossbowTridentAndArmorSwap() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {5.5, 64.0, 5.5}, false);

  ItemStack arrows = itemStack(Items::ARROW, 5);
  ItemUseParams up;
  up.eyePos = {5.5, 65.62, 5.5};
  up.yaw = 0.0f;
  up.pitch = 0.0f;
  up.creative = false;
  up.player = player.get();
  up.findOrConsumeProjectile = [&](bool consume) -> std::optional<ItemStack> {
    if (arrows.empty())
      return std::nullopt;
    ItemStack single = arrows;
    single.count = 1;
    if (consume) {
      --arrows.count;
      if (arrows.count <= 0)
        arrows = {};
    }
    return single;
  };

  // BowItem: partial vs full draw + arrow consumption + durability
  ItemStack bow = itemStack(Items::BOW, 1);
  CHECK(useItemInAir(world, bow, up).outcome == InteractionOutcome::Consume);

  // Too short draw (< 0.1 power) does not fire
  CHECK(releaseUsingItem(world, bow, up, 0).outcome == InteractionOutcome::Pass);
  CHECK(arrows.count == 5);

  // Short draw (4 ticks) -> non-crit arrow, slower than full draw
  CHECK(releaseUsingItem(world, bow, up, 4).outcome ==
        InteractionOutcome::Success);
  CHECK(arrows.count == 4);
  CHECK(bow.damageValue() == 1);
  auto *shortArrow = dynamic_cast<Arrow *>(world.entities.back().get());
  CHECK(shortArrow != nullptr && !shortArrow->isCritArrow());
  const double shortSpeed = shortArrow->deltaMovement.length();

  // Full draw (20 ticks) -> crit arrow, faster speed
  CHECK(releaseUsingItem(world, bow, up, 20).outcome ==
        InteractionOutcome::Success);
  CHECK(arrows.count == 3);
  CHECK(bow.damageValue() == 2);
  auto *critArrow = dynamic_cast<Arrow *>(world.entities.back().get());
  CHECK(critArrow != nullptr && critArrow->isCritArrow());
  CHECK(critArrow->deltaMovement.length() > shortSpeed * 2.0);

  // CrossbowItem: <25t does not charge; 25t charges; use fires 3.15 speed
  ItemStack crossbow = itemStack(Items::CROSSBOW, 1);
  CHECK(useItemInAir(world, crossbow, up).outcome == InteractionOutcome::Consume);
  onUseTickItem(world, crossbow, up, kCrossbowUseTicks - 24);
  CHECK(releaseUsingItem(world, crossbow, up, 25).outcome ==
        InteractionOutcome::Pass);
  CHECK(arrows.count == 3);
  onUseTickItem(world, crossbow, up, kCrossbowUseTicks - 25);
  CHECK(releaseUsingItem(world, crossbow, up, 25).outcome ==
        InteractionOutcome::Success);
  CHECK(arrows.count == 2);
  CHECK(crossbow.components && crossbow.components->get<ComponentId::ChargedProjectiles>() && crossbow.components->get<ComponentId::ChargedProjectiles>()->size() == 1);

  CHECK(useItemInAir(world, crossbow, up).outcome == InteractionOutcome::Consume);
  CHECK(!crossbow.components || !crossbow.components->get<ComponentId::ChargedProjectiles>() || crossbow.components->get<ComponentId::ChargedProjectiles>()->empty());
  CHECK(crossbow.damageValue() == 1);
  auto *cbArrow = dynamic_cast<Arrow *>(world.entities.back().get());
  CHECK(cbArrow != nullptr && cbArrow->isCritArrow());
  CHECK(std::abs(cbArrow->deltaMovement.length() - 3.15) < 0.15);

  player->setItemSlot(EquipmentSlot::OffHand, itemStack(Items::FIREWORK_ROCKET, 2));
  CHECK(useItemInAir(world, crossbow, up).useDurationTicks == kCrossbowUseTicks);
  onUseTickItem(world, crossbow, up, kCrossbowUseTicks - 25);
  onUseTickItem(world, crossbow, up, kCrossbowUseTicks - 26);
  CHECK(crossbow.components && crossbow.components->get<ComponentId::ChargedProjectiles>() && crossbow.components->get<ComponentId::ChargedProjectiles>()->size() == 1);
CHECK(crossbow.components->get<ComponentId::ChargedProjectiles>()->front().is(Items::FIREWORK_ROCKET));
  CHECK(player->getItemBySlot(EquipmentSlot::OffHand).count == 1 && arrows.count == 2);

  // TridentItem: <10t pass, >=10t throw ThrownTrident
  ItemStack trident = itemStack(Items::TRIDENT, 1);
  CHECK(useItemInAir(world, trident, up).outcome == InteractionOutcome::Consume);
  CHECK(releaseUsingItem(world, trident, up, 9).outcome ==
        InteractionOutcome::Pass);
  CHECK(releaseUsingItem(world, trident, up, 10).outcome ==
        InteractionOutcome::Success);
  CHECK(trident.empty());
  auto *thrownTrident =
      dynamic_cast<ThrownTrident *>(world.entities.back().get());
  CHECK(thrownTrident != nullptr);

  // Armor quick-swap on right-click
  ItemUseParams eqUp;
  eqUp.player = player.get();
  eqUp.creative = false;
  ItemStack helmet = itemStack(Items::IRON_HELMET, 1);
  CHECK(useItemInAir(world, helmet, eqUp).outcome ==
        InteractionOutcome::Success);
  CHECK(helmet.empty());
  CHECK(player->getItemBySlot(EquipmentSlot::Head).id() == "minecraft:iron_helmet");

  ItemStack chest = itemStack(Items::GOLDEN_CHESTPLATE, 1);
  CHECK(useItemInAir(world, chest, eqUp).outcome ==
        InteractionOutcome::Success);
  CHECK(chest.empty());
  CHECK(player->getItemBySlot(EquipmentSlot::Chest).id() ==
        "minecraft:golden_chestplate");

  ItemComponentData afterShot;
  afterShot.setExtra("minecraft:use_remainder",
nbt::Tag::makeString("minecraft:diamond"));
  bow = withItemComponents(itemStack(Items::BOW), std::move(afterShot));
  bow = withItemDamage(bow, bow.maxDamage() - 1);
  bow = withItemUseCooldown(std::move(bow), 0.5f, "minecraft:test_bow");
  CHECK(!releaseUsingItem(world, bow, up, 0).consumesAction());
  CHECK(bow.is(Items::BOW) && !player->cooldowns.isOnCooldown("minecraft:test_bow"));
  CHECK(releaseUsingItem(world, bow, up, 20).consumesAction());
  CHECK(bow == itemStack(Items::DIAMOND));
  CHECK(player->cooldowns.remainingTicks("minecraft:test_bow") == 10);
}

void testItemUseArithmeticBounds() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {5.5, 64.0, 5.5});
  ItemUseParams params;
  params.eyePos = player->eyePosition();
  params.player = player.get();
  params.creative = true;
  ItemStack crossbow = withItemEnchantment(
      itemStack(Items::CROSSBOW, 1), "minecraft:quick_charge",
      std::numeric_limits<int>::max());
  onUseTickItem(world, crossbow, params, kCrossbowUseTicks);
  CHECK(releaseUsingItem(world, crossbow, params, 0).outcome ==
        InteractionOutcome::Success);
  CHECK(crossbow.components && crossbow.components->get<ComponentId::ChargedProjectiles>() && crossbow.components->get<ComponentId::ChargedProjectiles>()->size() == 1);

  params.creative = false;
  ItemStack pearl = withItemUseCooldown(itemStack(Items::ENDER_PEARL, 2),
                                       std::numeric_limits<float>::max(),
                                       "minecraft:test_cooldown");
  player->cooldowns.tick();
  CHECK(useItemInAir(world, pearl, params).outcome == InteractionOutcome::Success);
  CHECK(player->cooldowns.remainingTicks("minecraft:test_cooldown") ==
        std::numeric_limits<int>::max());
  player->cooldowns.tick();
  CHECK(player->cooldowns.remainingTicks("minecraft:test_cooldown") ==
        std::numeric_limits<int>::max() - 1);

  ItemComponentData legacy;
  nbt::Tag cooldown = nbt::Tag::makeCompound();
  cooldown.put("seconds", nbt::Tag::makeDouble(std::numeric_limits<double>::max()));
  legacy.setExtra("minecraft:use_cooldown", std::move(cooldown));
  const ItemStack stick = withItemComponents(itemStack(Items::STICK, 1), legacy);
  applyItemUseCooldown(stick, player.get());
  CHECK(player->cooldowns.remainingTicks("minecraft:stick") ==
        std::numeric_limits<int>::max());
}

void testFilledContainersAndDisplacedArmorDrop() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {5.5, 64.0, 5.5});
  world.setBlock({5, 63, 5}, Blocks::WATER.defaultState(), 3);

  ItemUseParams params;
  params.player = player.get();
  params.eyePos = player->eyePosition();
  params.pitch = 90.0f;
  auto useAndCheckDrop = [&](ItemStack &stack, const ItemStack &expected) {
    const std::size_t before = world.entities.size();
    CHECK(useItemInAir(world, stack, params).outcome == InteractionOutcome::Success);
    CHECK(stack.count == 1);
    CHECK(world.entities.size() == before + 1);
    const auto *drop = dynamic_cast<ItemEntity *>(world.entities.back().get());
    CHECK(drop && drop->item == expected);
    CHECK((drop->position - player->position).lengthSqr() == 0.0);
  };

  ItemComponentData potionData;
  potionData.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:water";
  const ItemStack waterPotion =
      withItemComponents(itemStack(Items::POTION, 1), std::move(potionData));
  ItemStack bottles = itemStack(Items::GLASS_BOTTLE, 2);
  useAndCheckDrop(bottles, waterPotion);
  CHECK(bottles.is(Items::GLASS_BOTTLE));
  CHECK(world.getBlock({5, 63, 5}).is(Blocks::WATER));

  player->onItemPickup = [](const ItemStack &) { return 0; };
  ItemStack buckets = itemStack(Items::BUCKET, 2);
  useAndCheckDrop(buckets, itemStack(Items::WATER_BUCKET, 1));
  CHECK(buckets.is(Items::BUCKET));
  CHECK(world.getBlock({5, 63, 5}).is(Blocks::AIR));

  ItemComponentData armorData;
  armorData.setCustomName("Old helmet");
armorData.set<ComponentId::Damage>(5);
armorData.getOrEmplace<ComponentId::Enchantments>().emplace("minecraft:protection", 3);
  nbt::Tag trim = nbt::Tag::makeCompound();
  trim.put("material", nbt::Tag::makeString("minecraft:gold"));
  trim.put("pattern", nbt::Tag::makeString("minecraft:sentry"));
  armorData.setExtra("minecraft:trim", std::move(trim));
  const ItemStack oldHelmet =
      withItemComponents(itemStack(Items::IRON_HELMET, 1), std::move(armorData));
  player->setItemSlot(EquipmentSlot::Head, oldHelmet);
  ItemStack helmets = itemStack(Items::GOLDEN_HELMET, 2);
  useAndCheckDrop(helmets, oldHelmet);
  CHECK(helmets.is(Items::GOLDEN_HELMET));
  CHECK(player->getItemBySlot(EquipmentSlot::Head) == itemStack(Items::GOLDEN_HELMET, 1));
}

void testSpecialFoodsAndTotemOfUndying() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  ItemUseParams up;
  up.player = player.get();
  up.creative = false;

  // Golden apple
  ItemStack gapple = itemStack(Items::GOLDEN_APPLE, 1);
  CHECK(useItemInAir(world, gapple, up).outcome == InteractionOutcome::Consume);
  CHECK(player->hasEffect(MobEffectId::Regeneration));
  CHECK(player->hasEffect(MobEffectId::Absorption));
  CHECK(player->absorptionAmount() > 0.0f);

  // Enchanted golden apple
  player->removeAllEffects();
  ItemStack egapple = itemStack(Items::ENCHANTED_GOLDEN_APPLE, 1);
  CHECK(useItemInAir(world, egapple, up).outcome ==
        InteractionOutcome::Consume);
  CHECK(player->hasEffect(MobEffectId::Resistance));
  CHECK(player->hasEffect(MobEffectId::FireResistance));
  CHECK(player->absorptionAmount() >= 16.0f);

  // Pufferfish + Honey bottle Poison cure
  player->removeAllEffects();
  player->foodData.foodLevel = 5;
  ItemStack puffer = itemStack(Items::PUFFERFISH, 1);
  CHECK(useItemInAir(world, puffer, up).outcome == InteractionOutcome::Consume);
  CHECK(player->hasEffect(MobEffectId::Poison));
  CHECK(player->hasEffect(MobEffectId::Hunger));
  CHECK(player->hasEffect(MobEffectId::Nausea));

  ItemStack honey = itemStack(Items::HONEY_BOTTLE, 1);
  CHECK(useItemInAir(world, honey, up).outcome == InteractionOutcome::Consume);
  CHECK(!player->hasEffect(MobEffectId::Poison));
  CHECK(honey.id() == "minecraft:glass_bottle");

  // Chorus fruit random teleport + cooldown
  player->setPos({4.5, 64.0, 4.5});
  const Vec3 beforeChorus = player->position;
  ItemStack chorus = itemStack(Items::CHORUS_FRUIT, 1);
  CHECK(useItemInAir(world, chorus, up).outcome == InteractionOutcome::Consume);
  CHECK(player->cooldowns.isOnCooldown("minecraft:chorus_fruit"));
  CHECK((player->position - beforeChorus).lengthSqr() > 1.0e-6);

  // Totem of Undying death protection
  player->removeAllEffects();
  player->setHealth(4.0f);
  player->setAbsorptionAmount(0.0f);
  player->setItemSlot(EquipmentSlot::OffHand,
                      itemStack(Items::TOTEM_OF_UNDYING, 1));
  const bool hurt = player->hurtServer(
      world, DamageSource::fromKind(DamageKind::Generic), 50.0f);
  CHECK(hurt);
  CHECK(player->isAlive());
  CHECK(player->health() == 1.0f);
  CHECK(player->getItemBySlot(EquipmentSlot::OffHand).empty());
  CHECK(player->hasEffect(MobEffectId::Regeneration));
  CHECK(player->hasEffect(MobEffectId::Absorption));
  CHECK(player->hasEffect(MobEffectId::FireResistance));
}

struct RecordedGameEvent {
  GameEventId id = GameEventId::Step;
  Vec3 pos{};
  Entity *source = nullptr;
};

struct WorldEventCapture {
  std::vector<SoundBroadcast> sounds;
  std::vector<RecordedGameEvent> gameEvents;
  std::vector<LevelEventBroadcast> levelEvents;

  void attach(World &world) {
    world.observers().soundObserver = [this](const SoundBroadcast &s) {
      sounds.push_back(s);
    };
    world.observers().gameEventObserver = [this](GameEventId id, Vec3 pos,
                                                 const GameEventContext &ctx) {
      gameEvents.push_back({id, pos, ctx.sourceEntity});
    };
    world.observers().levelEventObserver = [this](const LevelEventBroadcast &e) {
      levelEvents.push_back(e);
    };
  }

  void clear() {
    sounds.clear();
    gameEvents.clear();
    levelEvents.clear();
  }

  const SoundBroadcast *findSound(std::string_view id) const {
    for (const auto &s : sounds) {
      if (s.soundId == id)
        return &s;
    }
    return nullptr;
  }

  int countGameEvents(GameEventId id) const {
    int count = 0;
    for (const auto &ge : gameEvents) {
      if (ge.id == id)
        ++count;
    }
    return count;
  }
};

void testBlockItemFeedback() {
  World world;
  loadFloor(world);
  WorldEventCapture cap;
  cap.attach(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5});
  ItemUseOnParams on;
  on.player = player.get();
  on.clickedPos = {8, 64, 8};

  const struct {
    const Block &before;
    const Item &tool;
    std::string_view sound;
  } soundCases[] = {
      {Blocks::OAK_LOG, Items::IRON_AXE, "minecraft:item.axe.strip"},
      {Blocks::GRASS_BLOCK, Items::IRON_SHOVEL, "minecraft:item.shovel.flatten"},
      {Blocks::DIRT, Items::IRON_HOE, "minecraft:item.hoe.till"},
  };
  for (const auto &[before, tool, sound] : soundCases) {
    world.setBlock(on.clickedPos, before.defaultState(), 3);
    cap.clear();
    ItemStack stack = itemStack(tool);
    CHECK(useItemOnBlock(world, stack, on).consumesAction());
    const auto *feedback = cap.findSound(sound);
    CHECK(feedback && feedback->source == SoundSource::Blocks);
    CHECK(feedback->excludeEntityId == player->id);
  }

  const Pos neighbor = on.clickedPos.relative(Direction::East);
  const auto chest = Blocks::EXPOSED_COPPER_CHEST.defaultState();
  world.setBlock(on.clickedPos, chestPlacementState(
      world, on.clickedPos, chest, Direction::South, Direction::Up, false), 3);
  world.setBlock(neighbor, chestPlacementState(
      world, neighbor, chest, Direction::South, Direction::West, false), 3);

  const struct {
    const Item &tool;
    const Block &after;
    int event;
    std::string_view sound;
  } chestCases[] = {
      {Items::HONEYCOMB, Blocks::WAXED_EXPOSED_COPPER_CHEST,
       LevelEvents::PARTICLES_AND_SOUND_WAX_ON, {}},
      {Items::IRON_AXE, Blocks::EXPOSED_COPPER_CHEST,
       LevelEvents::PARTICLES_WAX_OFF, "minecraft:item.axe.wax_off"},
      {Items::IRON_AXE, Blocks::COPPER_CHEST,
       LevelEvents::PARTICLES_SCRAPE, "minecraft:item.axe.scrape"},
  };
  for (const auto &[tool, after, event, sound] : chestCases) {
    cap.clear();
    ItemStack stack = itemStack(tool);
    CHECK(useItemOnBlock(world, stack, on).consumesAction());
    CHECK(world.getBlock(on.clickedPos).is(after) &&
          world.getBlock(neighbor).is(after));
    CHECK(sound.empty() ? cap.sounds.empty() : cap.findSound(sound) != nullptr);
    CHECK(cap.levelEvents.size() == 2);
    CHECK(cap.levelEvents[0].type == event &&
          cap.levelEvents[0].pos == on.clickedPos);
    CHECK(cap.levelEvents[1].type == event && cap.levelEvents[1].pos == neighbor);
  }

  on.clickedPos = {8, 63, 9};
  ItemStack bucket = itemStack(Items::POWDER_SNOW_BUCKET);
  const Pos powderPos = on.clickedPos.relative(Direction::Up);
  int placements = 0;
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3, const GameEventContext &ctx) {
        CHECK(id != GameEventId::FluidPlace);
        if (id == GameEventId::BlockPlace) {
          CHECK(ctx.sourceEntity == player.get());
          CHECK(ctx.affectedState && ctx.affectedState->is(Blocks::POWDER_SNOW));
          CHECK(bucket.is(Items::POWDER_SNOW_BUCKET));
          ++placements;
        }
      };
  CHECK(useItemOnBlock(world, bucket, on).placedPos == powderPos);
  CHECK(placements == 1 && bucket.is(Items::BUCKET));

  on.clickedPos = {8, 64, 10};
  world.setBlock(on.clickedPos, Blocks::OAK_FENCE.defaultState(), 3);
  auto cow = createMob(world, "minecraft:cow");
  CHECK(cow != nullptr);
  cow->setPos({8.5, 64.0, 10.5});
  world.addEntity(cow);
  cow->setLeashedTo(*player);
  ItemStack lead = itemStack(Items::LEAD);
  const auto tied = useItemOnBlock(world, lead, on);
  CHECK(tied.outcome == InteractionOutcome::Success && tied.serverSwing);
  const auto holder = cow->getLeashHolder();
  CHECK(holder && holder->typeName() == "minecraft:leash_knot");
}

void testEntityItemFeedbackAndBoatGuard() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5});
  auto golem = std::dynamic_pointer_cast<SnowGolem>(
      createMob(world, "minecraft:snow_golem"));
  CHECK(golem != nullptr);
  golem->setPos({6.5, 64.0, 4.5});
  world.addEntity(golem);
  WorldEventCapture cap;
  cap.attach(world);

  ItemStack tag = withItemCustomName(itemStack(Items::NAME_TAG), "");
  CHECK(!interactItemOnLivingEntity(world, tag, *player, *player).consumesAction());
  CHECK(!tag.empty() && cap.countGameEvents(GameEventId::EntityInteract) == 0);
  CHECK(interactItemOnLivingEntity(world, tag, *player, *golem).consumesAction());
  CHECK(tag.empty() && golem->customName() && golem->customName()->empty());
  CHECK(golem->isPersistenceRequired());
  CHECK(cap.countGameEvents(GameEventId::EntityInteract) == 1);

  std::vector<std::uint8_t> breakEvents;
  world.observers().entityEventObserver = [&](int id, std::uint8_t event) {
    if (id == player->id)
      breakEvents.push_back(event);
  };
  ItemStack shears = itemStack(Items::SHEARS);
  shears = withItemDamage(shears, shears.maxDamage() - 1);
  CHECK(interactItemOnLivingEntity(world, shears, *player, *golem, false, false)
            .consumesAction());
  CHECK(shears.empty() && !golem->hasPumpkin());
  CHECK(breakEvents == std::vector<std::uint8_t>{EntityEvent::OffhandBreak});

  ItemUseParams air;
  air.player = player.get();
  air.eyePos = player->eyePosition();
  air.pitch = 90.0f;
  world.setBlock({4, 64, 4}, Blocks::WATER.defaultState(), 3);
  auto projectile = std::make_shared<WindCharge>();
  projectile->setPos(air.eyePos + Vec3{0.65, 0.0, 0.0});
  world.addEntity(projectile);
  CHECK(projectile->isPickable() &&
        !projectile->boundingBox().contains(air.eyePos));
  ItemStack boat = itemStack(Items::OAK_BOAT);
  CHECK(useItemInAir(world, boat, air).outcome == InteractionOutcome::Pass);
  CHECK(!boat.empty());
  projectile->discard();
  CHECK(useItemInAir(world, boat, air).consumesAction() && boat.empty());
}

void testBottleAndJukeboxVibrations() {
  World world;
  loadFloor(world, 0, 0, 0, 0);
  auto player = makePlayer(world, {4.5, 64.0, 4.5});
  WorldEventCapture capture;
  capture.attach(world);
  const auto sawEvent = [&](GameEventId id, Pos pos) {
    const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    return std::ranges::any_of(capture.gameEvents, [&](const auto &event) {
      return event.id == id && event.source == player.get() &&
             (event.pos - center).lengthSqr() == 0;
    });
  };
  const Pos water{5, 64, 4};
  world.setBlock(water, Blocks::WATER.defaultState(), 3);
  ItemUseParams air;
  air.player = player.get();
  air.eyePos = {5.5, 66.0, 4.5};
  air.pitch = 90.0f;
  ItemStack bottle = itemStack(Items::GLASS_BOTTLE);
  CHECK(useItemInAir(world, bottle, air).consumesAction());
  CHECK(bottle.is(Items::POTION) && sawEvent(GameEventId::FluidPickup, water));

  const Pos jukebox{6, 64, 4};
  const BlockState state = Blocks::JUKEBOX.defaultState();
  world.setBlock(jukebox, state, 3);
  const ItemStack disc = itemStack(Items::MUSIC_DISC_13);
  BlockUseContext ctx;
  ctx.sourceEntity = player.get();
  ctx.heldItem = &disc;
  CHECK(state.block().useItemOn(world, jukebox, state, ctx));
  CHECK(sawEvent(GameEventId::BlockChange, jukebox));
}

void testProjectileOwnerResolution() {
  World world;
  world.loadChunk(0, 0);
  auto owner = makePlayer(world, {1.5, 64.0, 1.5});
  const auto uuid = owner->uuid;
  const int id = owner->id;
  ThrownEnderpearl pearl;
  pearl.setOwner(owner.get());
  CHECK(pearl.getOwner(world) == owner.get());
  owner->discard();
  auto unrelated = std::make_shared<Snowball>();
  CHECK(world.addEntityWithId(unrelated, id) != nullptr);
  CHECK(!pearl.getOwner(world));
  auto replacement = std::make_shared<Snowball>();
  replacement->uuid = uuid;
  CHECK(world.addEntity(replacement) != nullptr);
  CHECK(replacement->id != id);
  CHECK(pearl.getOwner(world) == replacement.get());
  CHECK(pearl.ownerId() == replacement->id);
  CHECK(world.detachEntityForDimensionTransfer(replacement));
  CHECK(!pearl.getOwner(world));
  World destination;
  destination.loadChunk(0, 0);
  CHECK(destination.addEntity(replacement) != nullptr);
  CHECK(pearl.getOwner(destination) == replacement.get());
  CHECK(!pearl.getOwner(world));
  pearl.setOwnerUuid(unrelated->uuid);
  CHECK(pearl.getOwner(world) == unrelated.get());
  pearl.setOwner(nullptr);
  CHECK(!pearl.getOwner(world));
}

void testThrowMotion() {
  for (bool grounded : {false, true}) {
    World world;
    loadFloor(world);
    auto player = makePlayer(world, {4.5, 64.0, 4.5});
    ItemUseParams params;
    params.player = player.get();
    params.eyePos = player->eyePosition();
    player->applyClientMovement(world, {4.75, 64.375, 4.375}, 0, 0, grounded);
    for (const auto *item : {&Items::EGG, &Items::ENDER_PEARL, &Items::SNOWBALL,
                            &Items::EXPERIENCE_BOTTLE, &Items::WIND_CHARGE,
                            &Items::SPLASH_POTION, &Items::LINGERING_POTION}) {
      ItemStack stack = itemStack(*item);
      CHECK(useItemInAir(world, stack, params).consumesAction());
      const auto *p = dynamic_cast<Projectile *>(world.entities.back().get());
      CHECK(p && p->getOwner(world) == player.get());
      Vec3 origin = player->eyePosition();
      if (item != &Items::WIND_CHARGE)
        origin.y -= 0.1f;
      CHECK((p->position - origin).lengthSqr() < 1e-12);
      const bool potion = item == &Items::SPLASH_POTION || item == &Items::LINGERING_POTION;
      const double speed = potion ? 0.5 : item == &Items::EXPERIENCE_BOTTLE ? 0.7 : 1.5;
      // At zero pitch the -20 degree offset affects Y before normalization.
      const double rise = speed < 1 ? 0.3420201433 : 0;
      const double z = speed / std::sqrt(1 + rise * rise);
      const Vec3 expected{0.25, rise * z + (grounded ? 0 : 0.375), z - 0.125};
      const Vec3 diff = p->deltaMovement - expected;
      const double bound = speed * 0.01723;
      CHECK(std::abs(diff.x) < bound && std::abs(diff.y) < bound &&
            std::abs(diff.z) < bound);
    }
  }
}

void testLaunchSounds() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5});
  WorldEventCapture cap;
  cap.attach(world);
  ItemUseParams air;
  air.player = player.get();
  air.eyePos = player->eyePosition();
  const struct {
    const Item &item;
    std::string_view sound;
    SoundSource source;
  } cases[] = {
      {Items::SNOWBALL, "minecraft:entity.snowball.throw", SoundSource::Neutral},
      {Items::EGG, "minecraft:entity.egg.throw", SoundSource::Players},
      {Items::ENDER_PEARL, "minecraft:entity.ender_pearl.throw", SoundSource::Neutral},
      {Items::WIND_CHARGE, "minecraft:entity.wind_charge.throw", SoundSource::Neutral},
      {Items::EXPERIENCE_BOTTLE, "minecraft:entity.experience_bottle.throw", SoundSource::Neutral},
      {Items::SPLASH_POTION, "minecraft:entity.splash_potion.throw", SoundSource::Players},
      {Items::LINGERING_POTION, "minecraft:entity.lingering_potion.throw", SoundSource::Neutral},
  };
  for (const auto &[item, soundId, source] : cases) {
    cap.clear();
    ItemStack stack = itemStack(item);
    CHECK(useItemInAir(world, stack, air).consumesAction());
    const auto *sound = cap.findSound(soundId);
    CHECK(sound && sound->source == source && sound->volume == 0.5f);
    CHECK(sound->pitch >= 0.4f / 1.2f && sound->pitch <= 0.5f);
    CHECK((sound->pos - player->position).lengthSqr() == 0.0);
  }
  cap.clear();
  ItemStack bow = itemStack(Items::BOW);
  air.creative = true;
  CHECK(!releaseUsingItem(world, bow, air, 1).consumesAction());
  CHECK(cap.sounds.empty());
  CHECK(releaseUsingItem(world, bow, air, 20).consumesAction());
  const auto *sound = cap.findSound("minecraft:entity.arrow.shoot");
  CHECK(sound && sound->source == SoundSource::Players && sound->volume == 1.0f);
  CHECK(sound->pitch >= 1.125f && sound->pitch <= 1.0f / 1.2f + 0.5f);
}

void testSignApplicatorEditLock() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5});
  const Pos pos{5, 64, 4};
  const auto state = Blocks::OAK_SIGN.defaultState();
  world.setBlock(pos, state, 3);
  auto sign = world.getBlockEntity<SignBlockEntity>(pos);
  CHECK(sign != nullptr);
  auto &signText = sign->text(signIsFacingFront(pos, state, player->position));
  signText.setLiteralMessages({"Text", "", "", ""});
  auto other = makePlayer(world, {5.5, 64.0, 5.5});
  BlockUseContext ctx;
  ctx.sourceEntity = player.get();
  ctx.playerYaw = player->yaw;
  for (const Item *item : {&Items::RED_DYE, &Items::GLOW_INK_SAC,
                          &Items::INK_SAC, &Items::HONEYCOMB}) {
    const ItemStack held = itemStack(*item);
    ctx.heldItem = &held;
    bool consume = false;
    ctx.consumeHeldItem = &consume;
    const bool wasGlowing = signText.hasGlowingText;
    const auto oldColor = signText.color;
    sign->playerWhoMayEdit = other->uuid;
    CHECK(!state.block().useItemOn(world, pos, state, ctx) && !consume);
    CHECK(!sign->isWaxed && signText.hasGlowingText == wasGlowing &&
          signText.color == oldColor);
    if (item == &Items::RED_DYE) {
      other->setPos({30.5, 64.0, 5.5});
    } else if (item == &Items::HONEYCOMB) {
      other->discard();
    } else {
      sign->playerWhoMayEdit = player->uuid;
    }
    CHECK(state.block().useItemOn(world, pos, state, ctx) && consume);
    if (item == &Items::RED_DYE) {
      CHECK(!sign->playerWhoMayEdit);
      other->setPos({5.5, 64.0, 5.5});
    }
  }
  CHECK(sign->isWaxed);
}

void testShieldBlockingAndAxeDisable() {
  World world;
  loadFloor(world);
  WorldEventCapture cap;
  cap.attach(world);

  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  player->yaw = 0.0f; // looking +Z
  player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::SHIELD, 1));

  ItemStack shield = player->getItemBySlot(EquipmentSlot::MainHand);
  ItemUseParams up;
  up.player = player.get();
  up.creative = false;
  CHECK(useItemInAir(world, shield, up).outcome == InteractionOutcome::Consume);
  CHECK(player->isUsingItem());
  CHECK(!player->isBlocking());

  // < 5 ticks does NOT block damage
  for (int t = 0; t < 4; ++t) {
    world.tick();
    CHECK(!player->isBlocking());
  }

  auto zombie = createMob(world, "minecraft:zombie");
  CHECK(zombie != nullptr);
  zombie->setPos({4.5, 64.0, 6.5}); // in front (+Z)
  zombie->onGround = true;
  world.addEntity(zombie);

  const float healthBeforeEarly = player->health();
  CHECK(player->hurtServer(
      world, DamageSource::fromKind(DamageKind::MobAttack, zombie.get(), zombie.get()),
      6.0f));
  CHECK(player->health() < healthBeforeEarly);
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 0);

  // Tick once more -> 5 ticks reached, isBlocking() becomes true
  player->setHealth(player->maxHealth());
  player->invulnerableTime = 0;
  player->lastHurt = 0.0f;
  world.tick();
  CHECK(player->ticksUsingItem() >= 5);
  CHECK(player->isBlocking());

  // Frontal melee attack blocked, shield takes 1 + floor(6) = 7 damage,
  // defender knocked back per LivingEntity.blockedByItem (LivingEntity.java:1364-1366).
  cap.clear();
  player->setDeltaMovement(0.0, 0.0, 0.0);
  zombie->setDeltaMovement(0.0, 0.0, 0.0);
  const bool frontalBlocked = !player->hurtServer(
      world, DamageSource::fromKind(DamageKind::MobAttack, zombie.get(), zombie.get()),
      6.0f);
  CHECK(frontalBlocked);
  CHECK(player->health() == player->maxHealth());
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 7);
  CHECK(player->deltaMovement.z < -0.1);
  CHECK(cap.findSound("minecraft:item.shield.block") != nullptr);

  // Frontal projectile attack blocked, shield takes 1 + floor(4) = 5 more damage
  cap.clear();
  player->invulnerableTime = 0;
  player->lastHurt = 0.0f;
  auto arrow = std::make_shared<Arrow>();
  arrow->setPos({4.5, 65.0, 6.5});
  world.addEntity(arrow);
  const bool projBlocked = !player->hurtServer(
      world, DamageSource::fromKind(DamageKind::Projectile, zombie.get(), arrow.get()),
      4.0f);
  CHECK(projBlocked);
  CHECK(player->health() == player->maxHealth());
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 12);
  CHECK(cap.findSound("minecraft:item.shield.block") != nullptr);

  // Frontal weak attack (< 3.0 damage) is blocked with 0 shield durability loss
  player->invulnerableTime = 0;
  player->lastHurt = 0.0f;
  CHECK(!player->hurtServer(
      world, DamageSource::fromKind(DamageKind::MobAttack, zombie.get(), zombie.get()),
      2.0f));
  CHECK(player->health() == player->maxHealth());
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 12);

  // Backstab attack (behind player, -Z) bypasses shield and deals full damage
  player->invulnerableTime = 0;
  player->lastHurt = 0.0f;
  auto backAttacker = createMob(world, "minecraft:zombie");
  CHECK(backAttacker != nullptr);
  backAttacker->setPos({4.5, 64.0, 2.5});
  world.addEntity(backAttacker);
  CHECK(player->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::MobAttack, backAttacker.get(),
                             backAttacker.get()),
      6.0f));
  CHECK(player->health() < player->maxHealth());
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 12);

  // Attacker holding minecraft:iron_axe disables shield (~100 ticks) and emits shield.break
  player->setHealth(player->maxHealth());
  player->invulnerableTime = 0;
  player->lastHurt = 0.0f;
  zombie->setPos({4.5, 64.0, 6.5});
  zombie->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::IRON_AXE, 1));
  cap.clear();
  CHECK(!player->hurtServer(
      world, DamageSource::fromKind(DamageKind::MobAttack, zombie.get(), zombie.get()),
      5.0f));
  CHECK(player->health() == player->maxHealth());
  CHECK(player->cooldowns.isOnCooldown("minecraft:shield"));
  CHECK(!player->isUsingItem());
  CHECK(!player->isBlocking());
  CHECK(cap.findSound("minecraft:item.shield.break") != nullptr);

  // Cannot immediately re-raise shield while on cooldown (~100 ticks)
  ItemStack shieldAfter = player->getItemBySlot(EquipmentSlot::MainHand);
  CHECK(useItemInAir(world, shieldAfter, up).outcome == InteractionOutcome::Fail);
  for (int t = 0; t < 99; ++t)
    player->cooldowns.tick();
  CHECK(player->cooldowns.isOnCooldown("minecraft:shield"));
  player->cooldowns.tick();
  CHECK(!player->cooldowns.isOnCooldown("minecraft:shield"));
  CHECK(useItemInAir(world, shieldAfter, up).outcome ==
        InteractionOutcome::Consume);
}

void testTridentRiptideLoyaltyAndChanneling() {
  // 1. Riptide: fails when dry & clear; succeeds in water and rain; spin attack hits mob
  {
    World world;
    loadFloor(world);
    WorldEventCapture cap;
    cap.attach(world);
    world.setWeatherParameters(6000, 0, false, false);
    world.prepareWeather();

    auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
    player->yaw = 0.0f;
    player->pitch = 0.0f;
    ItemStack riptide =
        withItemEnchantment(itemStack(Items::TRIDENT, 1), "minecraft:riptide", 3);
    ItemUseParams up;
    up.eyePos = player->eyePosition();
    up.yaw = player->yaw;
    up.pitch = player->pitch;
    up.player = player.get();
    up.creative = false;

    // Dry + clear -> Fail
    CHECK(useItemInAir(world, riptide, up).outcome == InteractionOutcome::Fail);

    // Water -> Consume + release launches player + spin attack damages mob
    world.setBlock({4, 64, 4}, Blocks::WATER.defaultState(), 3);
    player->setPos({4.5, 64.0, 4.5});
    player->setItemSlot(EquipmentSlot::MainHand, riptide);
    CHECK(useItemInAir(world, riptide, up).outcome ==
          InteractionOutcome::Consume);

    auto pig = createMob(world, "minecraft:pig");
    CHECK(pig != nullptr);
    pig->setPos({4.5, 65.0, 6.0});
    world.addEntity(pig);
    const std::size_t beforeEntities = world.entities.size();

    CHECK(releaseUsingItem(world, riptide, up, 15).outcome ==
          InteractionOutcome::Success);
    CHECK(riptide.damageValue() == 1);
    CHECK(world.entities.size() == beforeEntities); // no ThrownTrident spawned
    CHECK(player->isAutoSpinAttack());
    CHECK(player->deltaMovement.z > 1.0);
    CHECK(cap.findSound("minecraft:item.trident.riptide_3") != nullptr);

    const float pigHealthBefore = pig->health();
    for (int t = 0; t < 10 && pig->health() == pigHealthBefore; ++t)
      world.tick();
    CHECK(pig->health() < pigHealthBefore);

    // Rain also allows riptide
    world.setWeatherParameters(0, 6000, true, false);
    world.prepareWeather();
    auto rainPlayer = makePlayer(world, {10.5, 64.0, 10.5}, false);
    rainPlayer->yaw = 0.0f;
    rainPlayer->pitch = 0.0f;
    ItemStack rainTrident =
        withItemEnchantment(itemStack(Items::TRIDENT, 1), "minecraft:riptide", 1);
    ItemUseParams rainUp;
    rainUp.eyePos = rainPlayer->eyePosition();
    rainUp.yaw = 0.0f;
    rainUp.pitch = 0.0f;
    rainUp.player = rainPlayer.get();
    CHECK(useItemInAir(world, rainTrident, rainUp).outcome ==
          InteractionOutcome::Consume);
    CHECK(releaseUsingItem(world, rainTrident, rainUp, 12).outcome ==
          InteractionOutcome::Success);
    CHECK(rainPlayer->isAutoSpinAttack());
  }

  // 2. Loyalty 3: hits block, sets noPhysics, emits return sound, steers back and returns to owner
  {
    World world;
    loadFloor(world);
    WorldEventCapture cap;
    cap.attach(world);

    // Wall at z=9
    for (int y = 64; y <= 67; ++y) {
      for (int x = 2; x <= 6; ++x)
        world.setBlock({x, y, 9}, Blocks::STONE.defaultState(), 3);
    }

    auto player = makePlayer(world, {4.5, 64.0, 2.5}, false);
    player->yaw = 0.0f;
    player->pitch = 0.0f;
    std::vector<ItemStack> pickedUp;
    player->onItemPickup = [&](const ItemStack &picked) -> int {
      pickedUp.push_back(picked);
      return picked.count;
    };

    ItemStack loyaltyTrident =
        withItemEnchantment(itemStack(Items::TRIDENT, 1), "minecraft:loyalty", 3);
    ItemUseParams up;
    up.eyePos = player->eyePosition();
    up.yaw = 0.0f;
    up.pitch = 0.0f;
    up.player = player.get();
    CHECK(useItemInAir(world, loyaltyTrident, up).outcome ==
          InteractionOutcome::Consume);
    CHECK(releaseUsingItem(world, loyaltyTrident, up, 15).outcome ==
          InteractionOutcome::Success);
    CHECK(loyaltyTrident.empty());

    auto *thrown = dynamic_cast<ThrownTrident *>(world.entities.back().get());
    CHECK(thrown != nullptr);
    CHECK(thrown->loyalty == 3);

    bool sawNoPhysics = false;
    bool sawReturnSound = false;
    double maxZ = thrown->position.z;
    bool steeredCloser = false;
    for (int t = 0; t < 80 && !thrown->isRemoved(); ++t) {
      world.tick();
      if (thrown->position.z > maxZ)
        maxZ = thrown->position.z;
      if (thrown->noPhysics) {
        sawNoPhysics = true;
        if (thrown->position.z < maxZ - 0.1)
          steeredCloser = true;
      }
      if (cap.findSound("minecraft:item.trident.return") != nullptr)
        sawReturnSound = true;
    }
    CHECK(sawNoPhysics);
    CHECK(sawReturnSound);
    CHECK(steeredCloser);
    CHECK(thrown->isRemoved());
    CHECK(pickedUp.size() == 1);
    CHECK(pickedUp[0].is(Items::TRIDENT));
    CHECK(pickedUp[0].enchantmentLevel("minecraft:loyalty") == 3);

    // Loyalty 3 hitting an entity also sets noPhysics and returns to owner
    pickedUp.clear();
    cap.clear();
    auto targetCow = createMob(world, "minecraft:cow");
    CHECK(targetCow != nullptr);
    targetCow->setPos({4.5, 64.0, 6.5});
    world.addEntity(targetCow);
    ItemStack entLoyalty =
        withItemEnchantment(itemStack(Items::TRIDENT, 1), "minecraft:loyalty", 3);
    CHECK(useItemInAir(world, entLoyalty, up).outcome ==
          InteractionOutcome::Consume);
    CHECK(releaseUsingItem(world, entLoyalty, up, 15).outcome ==
          InteractionOutcome::Success);
    auto *entThrown = dynamic_cast<ThrownTrident *>(world.entities.back().get());
    CHECK(entThrown != nullptr);
    bool entSawNoPhysics = false;
    bool entSawReturn = false;
    for (int t = 0; t < 80 && !entThrown->isRemoved(); ++t) {
      world.tick();
      if (entThrown->noPhysics)
        entSawNoPhysics = true;
      if (cap.findSound("minecraft:item.trident.return") != nullptr)
        entSawReturn = true;
    }
    CHECK(entSawNoPhysics);
    CHECK(entSawReturn);
    CHECK(entThrown->isRemoved());
    CHECK(pickedUp.size() == 1);
  }

  // 3. Channeling: thunderstorm + open sky -> hitting entity & lightning_rod spawns LightningBolt
  {
    World world;
    loadFloor(world);
    WorldEventCapture cap;
    cap.attach(world);
    world.setWeatherParameters(0, 6000, true, true);
    world.prepareWeather();

    auto player = makePlayer(world, {4.5, 64.0, 2.5}, false);
    player->yaw = 0.0f;
    player->pitch = 5.0f;

    auto cow = createMob(world, "minecraft:cow");
    CHECK(cow != nullptr);
    cow->setPos({4.5, 64.0, 7.5});
    world.addEntity(cow);

    auto bystander = createMob(world, "minecraft:pig");
    CHECK(bystander != nullptr);
    bystander->setPos({5.5, 64.0, 7.5});
    world.addEntity(bystander);

    ItemStack chTrident = withItemEnchantment(
        itemStack(Items::TRIDENT, 1), "minecraft:channeling", 1);
    ItemUseParams up;
    up.eyePos = player->eyePosition();
    up.yaw = 0.0f;
    up.pitch = 5.0f;
    up.player = player.get();
    CHECK(useItemInAir(world, chTrident, up).outcome ==
          InteractionOutcome::Consume);
    CHECK(releaseUsingItem(world, chTrident, up, 15).outcome ==
          InteractionOutcome::Success);

    LightningBolt *spawnedBolt = nullptr;
    for (int t = 0; t < 20 && !spawnedBolt; ++t) {
      world.tick();
      for (const auto &e : world.entities) {
        if (auto *bolt = dynamic_cast<LightningBolt *>(e.get())) {
          spawnedBolt = bolt;
          break;
        }
      }
    }
    CHECK(spawnedBolt != nullptr);
    CHECK(cap.findSound("minecraft:item.trident.thunder") != nullptr);

    const float bystanderBefore = bystander->health();
    for (int t = 0; t < 4; ++t)
      world.tick();
    CHECK(cap.findSound("minecraft:entity.lightning_bolt.thunder") != nullptr);
    CHECK(cap.countGameEvents(GameEventId::LightningStrike) >= 1);
    CHECK(bystander->health() < bystanderBefore);

    // Channeling hitting minecraft:lightning_rod
    cap.clear();
    world.setBlock({10, 64, 7}, Blocks::LIGHTNING_ROD.defaultState(), 3);
    auto rodTrident = std::make_shared<ThrownTrident>();
    rodTrident->setOwner(player.get());
    rodTrident->setFiredFromWeapon(withItemEnchantment(
        itemStack(Items::TRIDENT, 1), "minecraft:channeling", 1));
    rodTrident->setPos({10.5, 65.5, 6.2});
    rodTrident->setDeltaMovement(0.0, -0.6, 0.8);
    world.addEntity(rodTrident);

    std::size_t boltCount = 0;
    for (int t = 0; t < 10; ++t) {
      world.tick();
      boltCount = 0;
      for (const auto &e : world.entities) {
        if (dynamic_cast<LightningBolt *>(e.get()))
          ++boltCount;
      }
      if (boltCount >= 2)
        break;
    }
    CHECK(boltCount >= 2);
    CHECK(cap.findSound("minecraft:item.trident.thunder") != nullptr);
  }
}

void testFishingRodAndHook() {
  World world;
  loadFloor(world);
  WorldEventCapture cap;
  cap.attach(world);

  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  player->yaw = 0.0f;
  player->pitch = 0.0f;
  ItemStack rod = itemStack(Items::FISHING_ROD, 1);
  player->setItemSlot(EquipmentSlot::MainHand, rod);

  ItemUseParams up;
  up.eyePos = player->eyePosition();
  up.yaw = player->yaw;
  up.pitch = player->pitch;
  up.player = player.get();
  up.creative = false;

  // 1. First use casts FishingHook
  CHECK(useItemInAir(world, rod, up).outcome == InteractionOutcome::Success);
  CHECK(player->fishingHookId.has_value());
  CHECK(cap.findSound("minecraft:entity.fishing_bobber.throw") != nullptr);
  auto *hook = dynamic_cast<FishingHook *>(world.entities.back().get());
  CHECK(hook != nullptr);
  CHECK(hook->id == *player->fishingHookId);

  // First tick emits ProjectileShoot from Projectile::tick
  world.tick();
  CHECK(cap.countGameEvents(GameEventId::ProjectileShoot) >= 1);

  // 2. Hooked entity reel-in pulls entity, deals durability, clears fishingHookId
  auto targetPig = createMob(world, "minecraft:pig");
  CHECK(targetPig != nullptr);
  targetPig->setPos({4.5, 64.0, 9.5});
  world.addEntity(targetPig);
  hook->setPos({4.5, 64.5, 9.5});
  hook->hookedInEntityId = targetPig->id;
  hook->currentState = FishingHook::State::HookedInEntity;
  targetPig->setDeltaMovement(0.0, 0.0, 0.0);

  cap.clear();
  CHECK(useItemInAir(world, rod, up).outcome == InteractionOutcome::Success);
  CHECK(targetPig->deltaMovement.z < -0.1);
  CHECK(rod.damageValue() == 5);
  CHECK(!player->fishingHookId.has_value());
  CHECK(hook->isRemoved());
  CHECK(cap.findSound("minecraft:entity.fishing_bobber.retrieve") != nullptr);

  // 3. Bobbing hook with nibble > 0 rolls minecraft:gameplay/fishing -> ItemEntity + ExperienceOrb
  for (int dx = 2; dx <= 7; ++dx) {
    for (int dz = 8; dz <= 13; ++dz) {
      world.setBlock({dx, 63, dz}, Blocks::WATER.defaultState(), 3);
    }
  }
  ItemStack rod2 = itemStack(Items::FISHING_ROD, 1);
  player->setItemSlot(EquipmentSlot::MainHand, rod2);
  cap.clear();
  CHECK(useItemInAir(world, rod2, up).outcome == InteractionOutcome::Success);
  CHECK(player->fishingHookId.has_value());
  auto *bobHook = dynamic_cast<FishingHook *>(world.entities.back().get());
  CHECK(bobHook != nullptr);
  bobHook->setPos({4.5, 63.8, 10.5});
  bobHook->setDeltaMovement(0.0, 0.0, 0.0);
  bobHook->currentState = FishingHook::State::Bobbing;
  bobHook->timeUntilLured = 0;
  bobHook->timeUntilHooked = 1;
  bobHook->nibble = 0;
  world.tick();
  CHECK(bobHook->nibble > 0);
  CHECK(bobHook->biting);

  const std::size_t beforeCatch = world.entities.size();
  cap.clear();
  CHECK(useItemInAir(world, rod2, up).outcome == InteractionOutcome::Success);
  CHECK(!player->fishingHookId.has_value());
  CHECK(bobHook->isRemoved());
  CHECK(rod2.damageValue() == 1);
  CHECK(cap.findSound("minecraft:entity.fishing_bobber.retrieve") != nullptr);

  bool sawItemDrop = false;
  bool sawXpOrb = false;
  for (std::size_t i = beforeCatch; i < world.entities.size(); ++i) {
    if (dynamic_cast<ItemEntity *>(world.entities[i].get()))
      sawItemDrop = true;
    if (dynamic_cast<ExperienceOrb *>(world.entities[i].get()))
      sawXpOrb = true;
  }
  CHECK(sawItemDrop);
  CHECK(sawXpOrb);
}

void testElytraGlidingAndFireworks() {
  World world;
  loadFloor(world);
  WorldEventCapture cap;
  cap.attach(world);

  auto player = makePlayer(world, {4.5, 110.0, 4.5}, false);
  player->onGround = false;
  player->yaw = 0.0f;
  player->pitch = 0.0f;
  player->setDeltaMovement(0.0, 0.0, 0.4);
  player->setItemSlot(EquipmentSlot::Chest, itemStack(Items::ELYTRA, 1));

  CHECK(player->tryToStartFallFlying(world));
  CHECK(player->isFallFlying());

  ItemStack rocket = itemStack(Items::FIREWORK_ROCKET, 2);
  ItemUseParams up;
  up.eyePos = player->eyePosition();
  up.yaw = 0.0f;
  up.pitch = 0.0f;
  up.player = player.get();
  up.creative = false;

  auto leashed = createMob(world, "minecraft:cow");
  CHECK(leashed != nullptr);
  leashed->setPos({5.5, 110.0, 4.5});
  world.addEntity(leashed);
  leashed->setLeashedTo(*player);
  CHECK(useItemInAir(world, rocket, up).outcome == InteractionOutcome::Success);
  CHECK(!leashed->isLeashed());
  CHECK(rocket.count == 1);
  CHECK(cap.findSound("minecraft:entity.firework_rocket.launch") != nullptr);
  auto *attachedRocket =
      dynamic_cast<FireworkRocketEntity *>(world.entities.back().get());
  CHECK(attachedRocket != nullptr);
  CHECK(attachedRocket->attachedToEntityId == player->id);

  const double speedBefore = player->deltaMovement.z;
  world.tick();
  CHECK(player->deltaMovement.z > speedBefore);

  // Tick to reach 20 fallFlyTicks -> ElytraGlide at 10 & 20, elytra damaged by 1 at tick 20
  for (int t = 1; t < 20; ++t) {
    player->onGround = false;
    world.tick();
  }
  CHECK(cap.countGameEvents(GameEventId::ElytraGlide) >= 2);
  CHECK(player->getItemBySlot(EquipmentSlot::Chest).damageValue() == 1);

  // Free-flight firework via fireworkRocketUseOn + explosion AoE damage on expiry
  auto bystander = createMob(world, "minecraft:zombie");
  CHECK(bystander != nullptr);
  bystander->setPos({10.5, 66.0, 10.5});
  bystander->setNoGravity(true);
  bystander->setNoAi(true);
  world.addEntity(bystander);

  FireworksData fw;
  fw.flightDuration = 0;
  fw.explosions.push_back(FireworkExplosionData{0, {0xFF0000}, {}, false, false});
  ItemStack boomRocket =
      withItemFireworks(itemStack(Items::FIREWORK_ROCKET, 2), fw);
  ItemUseOnParams on;
  on.clickedPos = {10, 63, 10};
  on.clickedFace = Direction::Up;
  on.clickLocation = {10.5, 64.0, 10.5};
  on.player = nullptr;
  on.creative = false;

  cap.clear();
  CHECK(useItemOnBlock(world, boomRocket, on).outcome ==
        InteractionOutcome::Success);
  CHECK(boomRocket.count == 1);
  CHECK(cap.findSound("minecraft:entity.firework_rocket.launch") != nullptr);
  auto *freeRocket =
      dynamic_cast<FireworkRocketEntity *>(world.entities.back().get());
  CHECK(freeRocket != nullptr);
  CHECK(!freeRocket->attachedToEntityId.has_value());

  const float healthBeforeBlast = bystander->health();
  for (int t = 0; t < 30 && !freeRocket->isRemoved(); ++t)
    world.tick();
  CHECK(freeRocket->isRemoved());
  CHECK(cap.findSound("minecraft:entity.firework_rocket.blast") != nullptr);
  CHECK(bystander->health() < healthBeforeBlast);
}

void testSpyglassAndGoatHorn() {
  World world;
  loadFloor(world);
  WorldEventCapture cap;
  cap.attach(world);

  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  ItemUseParams up;
  up.eyePos = player->eyePosition();
  up.player = player.get();

  // Spyglass
  ItemStack spyglass = itemStack(Items::SPYGLASS, 1);
  player->setItemSlot(EquipmentSlot::MainHand, spyglass);
  CHECK(useItemInAir(world, spyglass, up).outcome ==
        InteractionOutcome::Consume);
  CHECK(player->isUsingItem());
  CHECK(player->useItemRemainingTicks() == 1200);
  CHECK(cap.findSound("minecraft:item.spyglass.use") != nullptr);
  CHECK(cap.countGameEvents(GameEventId::ItemInteractStart) >= 1);

  CHECK(releaseUsingItem(world, spyglass, up, 10).outcome ==
        InteractionOutcome::Success);
  CHECK(cap.findSound("minecraft:item.spyglass.stop_using") != nullptr);
  player->stopUsingItem();

  // Goat Horn variants
  const std::pair<std::string_view, std::string_view> hornCases[] = {
      {"minecraft:ponder_goat_horn", "minecraft:item.goat_horn.sound.0"},
      {"minecraft:sing_goat_horn", "minecraft:item.goat_horn.sound.1"},
      {"minecraft:admire_goat_horn", "minecraft:item.goat_horn.sound.4"},
      {"minecraft:dream_goat_horn", "minecraft:item.goat_horn.sound.7"},
  };
  for (const auto &[variantId, expectedSound] : hornCases) {
    auto hornPlayer = makePlayer(world, {6.5, 64.0, 6.5}, false);
    ItemStack horn = withItemInstrument(itemStack(Items::GOAT_HORN, 1),
                                        std::string(variantId));
    hornPlayer->setItemSlot(EquipmentSlot::MainHand, horn);
    ItemUseParams hup;
    hup.eyePos = hornPlayer->eyePosition();
    hup.player = hornPlayer.get();

    cap.clear();
    CHECK(useItemInAir(world, horn, hup).outcome ==
          InteractionOutcome::Consume);
    const SoundBroadcast *sb = cap.findSound(expectedSound);
    CHECK(sb != nullptr);
    CHECK(std::abs(sb->volume - 16.0f) < 1.0e-4f);
    CHECK(sb->source == SoundSource::Records);
    CHECK(cap.countGameEvents(GameEventId::InstrumentPlay) == 1);
    CHECK(hornPlayer->cooldowns.isOnCooldown("minecraft:goat_horn"));

    // Immediate second use fails due to 140-tick cooldown
    CHECK(useItemInAir(world, horn, hup).outcome == InteractionOutcome::Fail);
  }

  // Verify 140-tick cooldown expiry
  auto cdPlayer = makePlayer(world, {8.5, 64.0, 8.5}, false);
  ItemStack horn = withItemInstrument(itemStack(Items::GOAT_HORN, 1),
                                      "minecraft:ponder_goat_horn");
  cdPlayer->setItemSlot(EquipmentSlot::MainHand, horn);
  ItemUseParams cdup;
  cdup.eyePos = cdPlayer->eyePosition();
  cdup.player = cdPlayer.get();
  CHECK(useItemInAir(world, horn, cdup).outcome == InteractionOutcome::Consume);
  for (int t = 0; t < 139; ++t)
    cdPlayer->cooldowns.tick();
  CHECK(cdPlayer->cooldowns.isOnCooldown("minecraft:goat_horn"));
  CHECK(useItemInAir(world, horn, cdup).outcome == InteractionOutcome::Fail);
  cdPlayer->cooldowns.tick();
  CHECK(!cdPlayer->cooldowns.isOnCooldown("minecraft:goat_horn"));
  CHECK(useItemInAir(world, horn, cdup).outcome == InteractionOutcome::Consume);
}

void testBrushArchaeologyAndReset() {
  World world;
  loadFloor(world);

  const Pos sandPos{4, 64, 4};
  world.setBlock(sandPos, Blocks::SUSPICIOUS_SAND.defaultState(), 3);
  auto be = std::make_shared<BrushableBlockEntity>(sandPos, world.getBlock(sandPos));
  be->item = itemStack(Items::DIAMOND, 1);
  world.setBlockEntity(be);

  auto player = makePlayer(world, {4.5, 64.0, 2.5}, false);
  ItemStack brush = itemStack(Items::BRUSH, 1);
  ItemUseOnParams on;
  on.clickedPos = sandPos;
  on.clickedFace = Direction::Up;
  on.player = player.get();
  on.creative = false;
  CHECK(useItemOnBlock(world, brush, on).outcome == InteractionOutcome::Consume);
  // Drive onUseTickItem explicitly so brush stack is updated directly
  player->stopUsingItem();

  ItemUseParams tickParams;
  tickParams.eyePos = player->eyePosition();
  tickParams.player = player.get();
  tickParams.creative = false;
  tickParams.pitch = 27.0f;
  bool stopped = false;
  tickParams.stopUsing = [&] { stopped = true; };

  bool sawDusted0 = world.getBlock(sandPos).getView("dusted") == "0";
  bool sawDusted1 = false;
  bool sawDusted2 = false;
  bool sawDusted3 = false;
  const std::size_t beforeDrop = world.entities.size();
  for (int t = 0; t < 100; ++t) {
    onUseTickItem(world, brush, tickParams, 200 - t);
    const BlockState st = world.getBlock(sandPos);
    if (st.is(Blocks::SUSPICIOUS_SAND)) {
      const std::string_view d = st.getView("dusted");
      if (d == "1")
        sawDusted1 = true;
      else if (d == "2")
        sawDusted2 = true;
      else if (d == "3")
        sawDusted3 = true;
    }
    world.tick();
    if (world.getBlock(sandPos).is(Blocks::SAND))
      break;
  }
  CHECK(sawDusted0);
  CHECK(sawDusted1);
  CHECK(sawDusted2);
  CHECK(sawDusted3);
  CHECK(world.getBlock(sandPos).is(Blocks::SAND));
  CHECK(brush.damageValue() == 1 && !stopped);
  tickParams.eyePos.x = 8.5;
  world.setBlock({8, 64, 4}, Blocks::STONE.defaultState(), 3);
  onUseTickItem(world, brush, tickParams, 96);
  CHECK(brush.damageValue() == 1 && !stopped);

  bool spawnedDiamond = false;
  for (std::size_t i = beforeDrop; i < world.entities.size(); ++i) {
    if (auto *drop = dynamic_cast<ItemEntity *>(world.entities[i].get())) {
      if (drop->item.is(Items::DIAMOND) && drop->item.count == 1)
        spawnedDiamond = true;
    }
  }
  CHECK(spawnedDiamond);

  // Partial brushing followed by advancing world.tick() decays dusted back to 0
  const Pos resetPos{6, 64, 4};
  world.setBlock(resetPos, Blocks::SUSPICIOUS_SAND.defaultState(), 3);
  auto be2 =
      std::make_shared<BrushableBlockEntity>(resetPos, world.getBlock(resetPos));
  be2->item = itemStack(Items::EMERALD, 1);
  world.setBlockEntity(be2);
  tickParams.eyePos.x = resetPos.x + 0.5;
  for (int t = 0; t < 30; ++t) {
    onUseTickItem(world, brush, tickParams, 200 - t);
    world.tick();
  }
  CHECK(world.getBlock(resetPos).is(Blocks::SUSPICIOUS_SAND));
  CHECK(be2->brushCount == 3);
  CHECK(world.getBlock(resetPos).getView("dusted") == "2");

  tickParams.yaw = 180.0f;
  tickParams.pitch = 0.0f;
  onUseTickItem(world, brush, tickParams, 170);
  CHECK(stopped);
  CHECK(be2->brushCount == 3);

  for (int t = 0; t < 60; ++t)
    world.tick();
  CHECK(be2->brushCount == 0);
  CHECK(world.getBlock(resetPos).getView("dusted") == "0");
}

void testBundleMechanics() {
  ItemStack oversized = withItemBundleContents(
      itemStack(Items::BUNDLE, 1),
      {itemStack(Items::DIAMOND_PICKAXE, std::numeric_limits<int>::max())});
  ItemStack extra = itemStack(Items::APPLE, 1);
  CHECK(bundleOccupancy(oversized) == kBundleMaxWeight);
  CHECK(bundleTryInsert(oversized, extra) == 0);
  CHECK(extra.count == 1);

  // Weight math
  CHECK(bundleItemWeight(itemStack(Items::DIRT, 1)) == 1);
  CHECK(bundleItemWeight(itemStack(Items::ENDER_PEARL, 1)) == 4);
  CHECK(bundleItemWeight(itemStack(Items::DIAMOND_SWORD, 1)) == 64);

  ItemStack inner = itemStack(Items::BUNDLE, 1);
  CHECK(bundleItemWeight(inner) == kBundleNestingWeight);
  ItemStack innerDirt = itemStack(Items::DIRT, 3);
  CHECK(bundleTryInsert(inner, innerDirt) == 3);
  CHECK(bundleOccupancy(inner) == 3);
  CHECK(bundleItemWeight(inner) == kBundleNestingWeight + 3);

  // Shulker box rejected
  ItemStack shulker = itemStack(Items::SHULKER_BOX, 1);
  CHECK(!bundleCanInsertItem(shulker));
  ItemStack bundle = itemStack(Items::BUNDLE, 1);
  CHECK(bundleTryInsert(bundle, shulker) == 0);

  // LIFO insert + merge + partial overflow
  ItemStack dirt10 = itemStack(Items::DIRT, 10);
  CHECK(bundleTryInsert(bundle, dirt10) == 10);
  CHECK(dirt10.empty());
  ItemStack pearls2 = itemStack(Items::ENDER_PEARL, 2);
  CHECK(bundleTryInsert(bundle, pearls2) == 2); // weight 8 -> total 18
  CHECK(bundleOccupancy(bundle) == 18);
  ItemStack dirt5 = itemStack(Items::DIRT, 5);
  CHECK(bundleTryInsert(bundle, dirt5) == 5); // merges with dirt -> moves to front
  CHECK(bundle.components && bundle.components->get<ComponentId::BundleContents>() && bundle.components->get<ComponentId::BundleContents>()->size() == 2);
CHECK((*bundle.components->get<ComponentId::BundleContents>())[0].is(Items::DIRT));
CHECK((*bundle.components->get<ComponentId::BundleContents>())[0].count == 15);
CHECK((*bundle.components->get<ComponentId::BundleContents>())[1].is(Items::ENDER_PEARL));
  CHECK(bundleOccupancy(bundle) == 23);

  // Nested bundle insert & selectedIndex removal
  ItemStack outer = itemStack(Items::BUNDLE, 1);
  ItemStack baseStone = itemStack(Items::STONE, 10);
  CHECK(bundleTryInsert(outer, baseStone) == 10);
  CHECK(bundleTryInsert(outer, inner) == 1);
  CHECK(inner.empty());
  // inner had 3 dirt -> nested weight = 4 + 3 = 7, plus 10 stone = 17
  CHECK(bundleOccupancy(outer) == 17);
  ItemStack extractedSelected = bundleRemoveOne(outer, 1);
  CHECK(extractedSelected.is(Items::STONE));
  CHECK(extractedSelected.count == 10);
  CHECK(bundleOccupancy(outer) == 7);

  // Capacity limit (64 - 23 = 41 remaining)
  ItemStack pearls12 = itemStack(Items::ENDER_PEARL, 12);
  CHECK(bundleTryInsert(bundle, pearls12) == 10); // 10 * 4 = 40 -> 63/64
  CHECK(pearls12.count == 2);
  CHECK(bundleOccupancy(bundle) == 63);

  ItemStack removed = bundleRemoveOne(bundle);
  CHECK(removed.is(Items::ENDER_PEARL));
  CHECK(removed.count == 12);
  CHECK(bundleOccupancy(bundle) == 15);

  // bundleHandleSlotClick (carried bundle & slot bundle)
  ItemStack carried = bundle;
  ItemStack slotStone = itemStack(Items::STONE, 8);
  CHECK(bundleHandleSlotClick(carried, slotStone, false));
  CHECK(slotStone.empty());
  CHECK(bundleOccupancy(carried) == 23);

  ItemStack emptySlot;
  CHECK(bundleHandleSlotClick(carried, emptySlot, true));
  CHECK(emptySlot.is(Items::STONE));
  CHECK(emptySlot.count == 8);

  ItemStack slotBundle = carried;
  ItemStack carriedEmpty;
  CHECK(bundleHandleSlotClick(carriedEmpty, slotBundle, true));
  CHECK(carriedEmpty.is(Items::DIRT));
  CHECK(carriedEmpty.count == 15);
  CHECK(bundleOccupancy(slotBundle) == 0);

  // bundleUse drops contents into world
  World world;
  loadFloor(world);
  WorldEventCapture cap;
  cap.attach(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  ItemStack dropBundle = itemStack(Items::BUNDLE, 1);
  ItemStack gold = itemStack(Items::GOLD_INGOT, 4);
  ItemStack apple = itemStack(Items::APPLE, 2);
  CHECK(bundleTryInsert(dropBundle, gold) == 4);
  CHECK(bundleTryInsert(dropBundle, apple) == 2);

  ItemUseParams up;
  up.eyePos = player->eyePosition();
  up.player = player.get();
  const std::size_t beforeDrop = world.entities.size();
  CHECK(useItemInAir(world, dropBundle, up).outcome ==
        InteractionOutcome::Success);
  CHECK(bundleOccupancy(dropBundle) == 6);
  CHECK(player->isUsingItem());
  CHECK(world.entities.size() == beforeDrop);
  up.bundleSelectedIndex = 1;
  onUseTickItem(world, dropBundle, up, kBundleUseTicks);
  CHECK(bundleOccupancy(dropBundle) == 2);
  const auto *firstDrop = dynamic_cast<const ItemEntity *>(world.entities.back().get());
  CHECK(firstDrop && firstDrop->item.is(Items::GOLD_INGOT));
  up.bundleSelectedIndex = -1;
  for (int ticks = 199; ticks >= 189; --ticks)
    onUseTickItem(world, dropBundle, up, ticks);
  CHECK(bundleOccupancy(dropBundle) == 2);
  onUseTickItem(world, dropBundle, up, 188);
  CHECK(bundleOccupancy(dropBundle) == 0);
  CHECK(cap.findSound("minecraft:item.bundle.drop_contents") != nullptr);
  int droppedStacks = 0;
  for (std::size_t i = beforeDrop; i < world.entities.size(); ++i) {
    if (dynamic_cast<ItemEntity *>(world.entities[i].get()))
      ++droppedStacks;
  }
  CHECK(droppedStacks == 2);
  player->stopUsingItem();
  CHECK(useItemInAir(world, dropBundle, up).useDurationTicks == kBundleUseTicks);
  CHECK(player->isUsingItem());
}

ItemStack patchComponent(ItemStack stack, std::string id, nbt::Tag value) {
  ItemComponentData components = stack.components ? *stack.components : ItemComponentData{};
  components.setExtra(id, std::move(value));
  return withItemComponents(std::move(stack), std::move(components));
}

void testEffectiveItemUseComponents() {
  World world;
  loadFloor(world, 0, 0, 0, 0);
  WorldEventCapture capture;
  capture.attach(world);
  auto player = makePlayer(world, {4.5, 64, 4.5});
  ItemUseParams air;
  air.player = player.get();
  air.eyePos = player->eyePosition();
  air.callerTicksUse = true;

  const ItemStack sword = itemStack(Items::IRON_SWORD);
  CHECK(!itemToolUse(sword).canDestroyInCreative && itemToolUse(sword).damagePerBlock == 2);
  const auto noTool = itemToolUse(withRemovedItemComponent(sword, "minecraft:tool"));
  CHECK(noTool.canDestroyInCreative && noTool.damagePerBlock == 0);
  nbt::Tag tool = nbt::Tag::makeCompound();
  tool.put("damage_per_block", nbt::Tag::makeInt(5));
  ItemStack customTool = patchComponent(sword, "minecraft:tool", std::move(tool));
  CHECK(itemToolUse(customTool).canDestroyInCreative && itemToolUse(customTool).damagePerBlock == 5);

  air.mainHand = false;
  ItemStack shield = withRemovedItemComponent(itemStack(Items::SHIELD), "minecraft:blocks_attacks");
  CHECK(useItemInAir(world, shield, air).outcome == InteractionOutcome::Pass);
  ItemStack blocker = patchComponent(itemStack(Items::STICK), "minecraft:blocks_attacks",
                                    nbt::Tag::makeCompound());
  CHECK(useItemInAir(world, blocker, air).useDurationTicks == 72000);
  CHECK(player->isUsingOffHand());
  player->stopUsingItem();
  air.mainHand = true;

  nbt::Tag equippable = nbt::Tag::makeCompound();
  equippable.put("slot", nbt::Tag::makeString("head"));
  const ItemStack hat = patchComponent(itemStack(Items::STICK), "minecraft:equippable", equippable);
  ItemStack held = hat;
  player->setItemSlot(EquipmentSlot::Head, hat);
  CHECK(useItemInAir(world, held, air).outcome == InteractionOutcome::Fail);
  player->setItemSlot(EquipmentSlot::Head,
      withItemEnchantment(itemStack(Items::IRON_HELMET), "minecraft:binding_curse", 1));
  CHECK(useItemInAir(world, held, air).outcome == InteractionOutcome::Fail);
  player->setItemSlot(EquipmentSlot::Head, {});
  CHECK(useItemInAir(world, held, air).consumesAction());
  CHECK(held.empty() && player->getItemBySlot(EquipmentSlot::Head) == hat);

  nbt::Tag consumable = nbt::Tag::makeCompound();
  consumable.put("animation", nbt::Tag::makeString("drink"));
  nbt::Tag effect = nbt::Tag::makeCompound();
  effect.put("type", nbt::Tag::makeString("minecraft:apply_effects"));
  effect.put("effects", nbt::Tag::makeList(
      10, {codec::NbtCodec<MobEffectInstance>::encode(
               MobEffectInstance{MobEffectId::Speed, 60, 0})}));
  consumable.put("on_consume_effects", nbt::Tag::makeList(10, {std::move(effect)}));
  for (const auto &[seconds, ticks] : {std::pair{0.0f, 0}, std::pair{0.129f, 2}}) {
    consumable.put("consume_seconds", nbt::Tag::makeFloat(seconds));
    held = patchComponent(itemStack(Items::GOLDEN_APPLE), "minecraft:consumable", consumable);
    held = patchComponent(std::move(held), "minecraft:use_remainder",
                          encodeItemStackNbt(withItemCustomName(itemStack(Items::BOWL, 2), "Cup")));
    held = withItemUseCooldown(std::move(held), 1.25f, "minecraft:test_drink");
    const auto result = useItemInAir(world, held, air);
    CHECK(result.consumesAction() && result.useDurationTicks == ticks);
    if (ticks > 0) {
      CHECK(held.is(Items::GOLDEN_APPLE));
      CHECK(!player->cooldowns.isOnCooldown("minecraft:test_drink"));
      CHECK(finishUsingItem(world, held, air).consumesAction());
    }
    CHECK(held.is(Items::BOWL) && held.count == 2 && held.components->customNamePlain() == "Cup");
    CHECK(!player->hasEffect(MobEffectId::Absorption));
    CHECK(player->hasEffect(MobEffectId::Speed));
    CHECK(player->cooldowns.remainingTicks("minecraft:test_drink") == 25);
    for (int i = 0; i < 25; ++i)
      player->cooldowns.tick();
  }
  CHECK(capture.countGameEvents(GameEventId::Drink) == 2);

  held = withRemovedItemComponent(itemStack(Items::OMINOUS_BOTTLE),
                                 "minecraft:ominous_bottle_amplifier");
  CHECK(finishUsingItem(world, held, air).consumesAction());
  CHECK(!player->hasEffect(MobEffectId::BadOmen));

  ItemStack pearl = withRemovedItemComponent(itemStack(Items::ENDER_PEARL),
                                            "minecraft:use_cooldown");
  CHECK(useItemInAir(world, pearl, air).consumesAction());
  CHECK(!player->cooldowns.isOnCooldown("minecraft:ender_pearl"));

  nbt::Tag instrument = nbt::Tag::makeCompound();
  instrument.put("sound_event", nbt::Tag::makeString("minecraft:item.goat_horn.sound.1"));
  instrument.put("use_duration", nbt::Tag::makeFloat(0.64f));
  instrument.put("range", nbt::Tag::makeFloat(32.0f));
  ItemStack horn = patchComponent(itemStack(Items::GOAT_HORN), "minecraft:instrument",
                                  std::move(instrument));
  ItemStack silentHorn = withRemovedItemComponent(horn, "minecraft:instrument");
  CHECK(useItemInAir(world, silentHorn, air).outcome == InteractionOutcome::Fail);
  CHECK(useItemInAir(world, horn, air).useDurationTicks == 12);
  CHECK(player->cooldowns.remainingTicks("minecraft:goat_horn") == 12);
  const auto *sound = capture.findSound("minecraft:item.goat_horn.sound.1");
  CHECK(sound && sound->volume == 2.0f);
}

void testWaterBucketsAndEntityPlacement() {
  World world(netherDimensionType());
  loadFloor(world, 0, 0, 0, 0);
  auto player = makePlayer(world, {4.5, 64, 4.5});
  ItemUseParams air;
  air.player = player.get();
  air.eyePos = player->eyePosition();
  air.pitch = 90.0f;
  const Pos aboveFloor{4, 64, 4};
  for (const auto *item : {&Items::WATER_BUCKET, &Items::COD_BUCKET}) {
    ItemStack bucket = itemStack(*item);
    CHECK(useItemInAir(world, bucket, air).consumesAction());
    CHECK(bucket.is(Items::BUCKET));
    CHECK(world.getBlock(aboveFloor).isAir());
  }
  CHECK(world.entities.back()->typeName() == "minecraft:cod");

  ItemUseOnParams on;
  on.clickedPos = {6, 64, 6};
  on.player = player.get();
  world.setBlock(on.clickedPos, Blocks::DIRT.defaultState(), 3);
  ItemStack water = withItemUseCooldown(makePotionStack("minecraft:potion", "water"), 2.0f);
  on.clickedFace = Direction::Down;
  CHECK(useItemOnBlock(world, water, on).outcome == InteractionOutcome::Pass);
  on.clickedFace = Direction::Up;
  CHECK(useItemOnBlock(world, water, on).consumesAction());
  CHECK(water.is(Items::GLASS_BOTTLE) && world.getBlock(on.clickedPos).is(Blocks::MUD));
  CHECK(!player->cooldowns.isOnCooldown("minecraft:potion"));

  ItemStack painting = patchComponent(itemStack(Items::PAINTING), "minecraft:painting/variant",
                                      nbt::Tag::makeString("minecraft:aztec"));
  CHECK(useItemOnBlock(world, painting, on).outcome == InteractionOutcome::Fail);
  on.clickedFace = Direction::North;
  CHECK(useItemOnBlock(world, painting, on).consumesAction());
  const auto *placed = dynamic_cast<const PaintingEntity *>(world.entities.back().get());
  CHECK(painting.empty() && placed && placed->variant() == "minecraft:aztec");

  nbt::Tag entityData = nbt::Tag::makeCompound();
  entityData.put("id", nbt::Tag::makeString("minecraft:armor_stand"));
  entityData.put("ShowArms", nbt::Tag::makeByte(1));
  ItemStack stand = patchComponent(withItemCustomName(itemStack(Items::ARMOR_STAND), "Stand"),
                                   "minecraft:entity_data", std::move(entityData));
  on.clickedPos = {9, 63, 9};
  on.clickedFace = Direction::Up;
  CHECK(useItemOnBlock(world, stand, on).consumesAction());
  const auto *placedStand = dynamic_cast<const ArmorStand *>(world.entities.back().get());
  CHECK(placedStand && placedStand->customName() == "Stand" && placedStand->showArms());

  entityData = nbt::Tag::makeCompound();
  entityData.put("id", nbt::Tag::makeString("minecraft:pig"));
  ItemStack egg = patchComponent(itemStack(Items::COW_SPAWN_EGG), "minecraft:entity_data", entityData);
  ItemStack removed = egg;
  auto removedData = std::make_shared<ItemComponentData>(*egg.components);
  removedData->markComponentRemoved("minecraft:entity_data");
  removed.components = std::move(removedData);
  on.clickedPos = {10, 63, 9};
  CHECK(useItemOnBlock(world, removed, on).outcome == InteractionOutcome::Fail);
  CHECK(useItemOnBlock(world, egg, on).consumesAction());
  CHECK(world.entities.back()->typeName() == "minecraft:pig");

  ItemStack shears = itemStack(Items::SHEARS);
  on.mainHand = false;
  on.clickedPos = {12, 64, 9};
  world.rawSetBlock(on.clickedPos.relative(Direction::Up), Blocks::STONE.defaultState());
  for (const Block *head : {&Blocks::KELP, &Blocks::WEEPING_VINES,
                           &Blocks::TWISTING_VINES, &Blocks::CAVE_VINES}) {
    world.rawSetBlock(on.clickedPos, head->defaultState().with("age", "10"));
    const int oldDamage = shears.damageValue();
    CHECK(useItemOnBlock(world, shears, on).consumesAction());
    CHECK(world.getBlock(on.clickedPos).getView("age") == "25");
    CHECK(useItemOnBlock(world, shears, on).outcome == InteractionOutcome::Pass);
    CHECK(shears.damageValue() == oldDamage + 1);
  }

  auto dragon = createEntityById(world, "minecraft:ender_dragon", {14, 100, 14});
  CHECK(dragon != nullptr);
  world.addEntity(dragon);
  auto cloud = std::make_shared<AreaEffectCloud>(player->position);
  cloud->setOwner(dragon.get());
  world.addEntity(cloud);
  ItemStack glass = itemStack(Items::GLASS_BOTTLE);
  CHECK(useItemInAir(world, glass, air).consumesAction());
  CHECK(glass.is(Items::DRAGON_BREATH) && cloud->radius() == 2.5f);
}

void testBooksMapsAndLodestoneCompass() {
  // 1. Writable Book & Written Book
  {
    ItemStack book = itemStack(Items::WRITABLE_BOOK, 1);
    std::vector<std::string> manyPages(105, "x");
    manyPages[0] = std::string(1100, 'a');
    CHECK(editBookItem(book, manyPages, std::nullopt, "Tester"));
    CHECK(book.is(Items::WRITABLE_BOOK));
    CHECK(book.components && book.components->get<ComponentId::WritableBookContent>() && book.components->get<ComponentId::WritableBookContent>()->pages.size() == 100);
CHECK(book.components->get<ComponentId::WritableBookContent>()->pages[0].size() == 1024);

    CHECK(editBookItem(book, {"Page 1", "Page 2"}, std::string("My Story"),
                       "Tester"));
    CHECK(book.is(Items::WRITTEN_BOOK));
    CHECK(book.components && book.components->has(ComponentId::WrittenBookContent));
CHECK(book.components->get<ComponentId::WrittenBookContent>()->generation == 0);
CHECK(book.components->get<ComponentId::WrittenBookContent>()->author == "Tester");
CHECK(book.components->get<ComponentId::WrittenBookContent>()->title == "My Story");
CHECK(book.components->get<ComponentId::WrittenBookContent>()->pages.size() == 2);
CHECK(!book.components->get<ComponentId::WrittenBookContent>()->resolved);

    World world;
    ItemUseParams up;
    CHECK(useItemInAir(world, book, up).outcome == InteractionOutcome::Success);
    CHECK(book.components->get<ComponentId::WrittenBookContent>()->resolved);
  }
  {
    const std::string han = "\xE6\xB1\x89";
    const std::string emoji = "\xF0\x9F\x98\x80";
    const auto repeat = [](const std::string &glyph, int count) {
      std::string text;
      for (int i = 0; i < count; ++i)
        text += glyph;
      return text;
    };
    for (const auto &[glyph, titleUnits, pageUnits] : {
             std::tuple{han, 32, 1024}, std::tuple{emoji, 16, 512}}) {
      const auto title = repeat(glyph, titleUnits);
      const auto page = repeat(glyph, pageUnits);
      CHECK(bookEditTextFits(title, kBookEditMaxTitleLength));
      CHECK(!bookEditTextFits(title + glyph, kBookEditMaxTitleLength));
      CHECK(bookEditTextFits(page, kBookEditMaxPageLength));
      CHECK(!bookEditTextFits(page + glyph, kBookEditMaxPageLength));
      ItemStack book = itemStack(Items::WRITABLE_BOOK);
      CHECK(editBookItem(book, {page, page + glyph}, title, "Tester"));
      const auto &content = *book.components->get<ComponentId::WrittenBookContent>();
      CHECK(content.title == title && content.pages.size() == 2);
      CHECK(content.pages[0] == page && content.pages[1] == page);
    }

    World world;
    loadFloor(world, 0, 0, 0, 0);
    auto player = makePlayer(world, {4.5, 64.0, 4.5});
    CHECK(world.scoreboard().addObjective("points", "dummy", "Points") != nullptr);
    CHECK(world.scoreboard().setScore(player->username, "points", 42) != nullptr);
    nbt::Tag selector = nbt::Tag::makeCompound();
    selector.put("selector", nbt::Tag::makeString("@s"));
    selector.put("bold", nbt::Tag::makeByte(1));
    nbt::Tag score = nbt::Tag::makeCompound();
    score.put("name", nbt::Tag::makeString("@s"));
    score.put("objective", nbt::Tag::makeString("points"));
    nbt::Tag scoreComponent = nbt::Tag::makeCompound();
    scoreComponent.put("score", std::move(score));
    WrittenBookContent content{"Read", "Author", 0, {"@s", ""}};
    content.rawPageTags = {selector, scoreComponent};
    content.filteredPageTags = {scoreComponent, selector};
    auto book = withItemWrittenBook(itemStack(Items::WRITTEN_BOOK), std::move(content));
    ItemUseParams use;
    use.player = player.get();
    CHECK(useItemInAir(world, book, use).consumesAction());
    const auto &opened = *book.components->get<ComponentId::WrittenBookContent>();
    CHECK(opened.resolved && opened.pages[0] == player->username && opened.pages[1] == "42");
    CHECK(opened.rawPageTags[0]->contains("bold") &&
          !opened.rawPageTags[0]->contains("selector"));
    CHECK(detail::itemTextComponentPlainText(*opened.filteredPageTags[0]) == "42");
    CHECK(detail::itemTextComponentPlainText(*opened.filteredPageTags[1]) == player->username);
  }

  // 2. Maps & Lodestone Compass
  {
    World world;
    loadFloor(world);
    WorldEventCapture cap;
    cap.attach(world);
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        world.setBlock({x, 63, z}, Blocks::GRASS_BLOCK.defaultState(), 3);
      }
    }

    auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
    ItemStack emptyMap = itemStack(Items::MAP, 1);
    ItemUseParams up;
    up.eyePos = player->eyePosition();
    up.player = player.get();
    up.creative = false;

    CHECK(useItemInAir(world, emptyMap, up).outcome ==
          InteractionOutcome::Success);
    CHECK(emptyMap.is(Items::FILLED_MAP));
    CHECK(emptyMap.components && emptyMap.components->has(ComponentId::MapId));
const MapItemSavedData *mapData =
world.getMapData(*emptyMap.components->get<ComponentId::MapId>());
    CHECK(mapData != nullptr);
    bool hasNonZeroColor = false;
    for (std::uint8_t c : mapData->colors) {
      if (c != 0) {
        hasNonZeroColor = true;
        break;
      }
    }
    CHECK(hasNonZeroColor);

    // updateHeldMap refreshes color after world terrain modification
    const int imgX = 4 - mapData->centerX + 64;
    const int imgZ = 4 - mapData->centerZ + 64;
    const int pixelIdx = imgX + imgZ * 128;
    const std::uint8_t beforeColor =
        mapData->colors[static_cast<std::size_t>(pixelIdx)];
    world.setBlock({4, 65, 4}, Blocks::GOLD_BLOCK.defaultState(), 3);
    CHECK(updateHeldMap(world, *player, emptyMap));
    CHECK(mapData->colors[static_cast<std::size_t>(pixelIdx)] != beforeColor);

    // Lodestone Compass (count == 1)
    const Pos lodePos{5, 64, 5};
    world.setBlock(lodePos, Blocks::LODESTONE.defaultState(), 3);
    ItemStack compass1 = itemStack(Items::COMPASS, 1);
    ItemUseOnParams on;
    on.clickedPos = lodePos;
    on.clickedFace = Direction::Up;
    on.player = player.get();
    on.creative = false;

    cap.clear();
    CHECK(useItemOnBlock(world, compass1, on).outcome ==
          InteractionOutcome::Success);
    CHECK(cap.findSound("minecraft:item.lodestone_compass.lock") != nullptr);
    CHECK(compass1.components && compass1.components->has(ComponentId::LodestoneTracker));
CHECK(compass1.components->get<ComponentId::LodestoneTracker>()->tracked);
CHECK(compass1.components->get<ComponentId::LodestoneTracker>()->target.has_value());
CHECK(compass1.components->get<ComponentId::LodestoneTracker>()->target->pos == lodePos);
CHECK(compass1.components->get<ComponentId::LodestoneTracker>()->target->dimension ==
          world.dimensionId());

    // Lodestone Compass (count > 1 split)
    std::vector<ItemStack> splitGiven;
    player->onItemPickup = [&](const ItemStack &picked) -> int {
      splitGiven.push_back(picked);
      return picked.count;
    };
    ItemStack compass3 = itemStack(Items::COMPASS, 3);
    CHECK(useItemOnBlock(world, compass3, on).outcome ==
          InteractionOutcome::Success);
    CHECK(compass3.count == 2);
    CHECK(!compass3.components || !compass3.components->has(ComponentId::LodestoneTracker));
    CHECK(splitGiven.size() == 1);
    CHECK(splitGiven[0].is(Items::COMPASS) && splitGiven[0].count == 1);
    CHECK(splitGiven[0].components && splitGiven[0].components->has(ComponentId::LodestoneTracker));
CHECK(splitGiven[0].components->get<ComponentId::LodestoneTracker>()->target->pos == lodePos);

    // Breaking lodestone and calling tickLodestoneCompass clears target
    world.setBlock(lodePos, Blocks::AIR.defaultState(), 3);
    tickLodestoneCompass(world, compass1);
    CHECK(compass1.components && compass1.components->has(ComponentId::LodestoneTracker));
CHECK(!compass1.components->get<ComponentId::LodestoneTracker>()->target.has_value());
  }
}

#ifdef TUFF_HAVE_PROTOCOL
struct CapturedPacket {
  int id = -1;
  net::Bytes payload;
};

std::vector<CapturedPacket> drainPackets(net::Session &session) {
  std::vector<CapturedPacket> packets;
  for (auto &bytes : session.takeOutput()) {
    auto body = net::popFrame(bytes);
    CHECK(body && bytes.empty());
    net::Reader in(*body);
    const int id = in.varInt();
    net::Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(in.pos),
                       body->end());
    packets.push_back({id, std::move(payload)});
  }
  return packets;
}

void joinSession(net::Session &session, const net::ProtocolData &data) {
  net::Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(net::frame(0, out.data));

  out = {};
  out.string("Tester");
  out.raw(net::Uuid{});
  session.receive(net::frame(0, out.data));
  (void)drainPackets(session);

  session.receive(net::frame(3, {}));
  (void)drainPackets(session);

  out = {};
  out.varInt(0);
  session.receive(net::frame(7, out.data));
  (void)drainPackets(session);

  session.receive(net::frame(3, {}));
  CHECK(session.phase() == net::Phase::Play);
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(net::frame(
      data.packet("play", "serverbound", "accept_teleportation"), out.data));
}

void testProtocolBlockFallbackSwingAndInventory(
    const std::filesystem::path &protoDir) {
  const net::ProtocolData data(protoDir);
  World world;
  loadFloor(world);
  net::ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.playerId = world.allocateEntityId();
  opts.spawnPlayerEntity = true;
  net::Session session(world, data, opts);
  joinSession(session, data);
  auto player = session.playerEntity();
  CHECK(player != nullptr);

  const int useOnId = data.packet("play", "serverbound", "use_item_on");
  const auto useOn = [&](Pos pos, int hand, int sequence) {
    net::Writer hit;
    hit.varInt(hand);
    hit.position(pos);
    hit.varInt(static_cast<int>(Direction::Up));
    hit.f32(0.5f);
    hit.f32(1.0f);
    hit.f32(0.5f);
    hit.bool_(false);
    hit.bool_(false);
    hit.varInt(sequence);
    session.receive(net::frame(useOnId, hit.data));
  };

  const Pos note{5, 64, 4};
  world.setBlock(note, Blocks::NOTE_BLOCK.defaultState(), 3);
  useOn(note, 1, 1);
  CHECK(world.getBlock(note).getView("note") == "0");
  useOn(note, 0, 2);
  CHECK(world.getBlock(note).getView("note") == "1");

  const Pos anchor{6, 64, 4};
  world.setBlock(anchor,
                 Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "1"), 3);
  player->setInventoryItem(40, itemStack(Items::GLOWSTONE));
  useOn(anchor, 0, 3);
  CHECK(world.getBlock(anchor).getView("charges") == "1");
  useOn(anchor, 1, 4);
  CHECK(world.getBlock(anchor).getView("charges") == "2");

  const Pos crop{5, 64, 5};
  world.setBlock(crop.relative(Direction::Down), Blocks::FARMLAND.defaultState(),
                 3);
  world.setBlock(crop, Blocks::WHEAT.defaultState(), 3);
  player->setInventoryItem(40, itemStack(Items::BONE_MEAL));
  (void)drainPackets(session);
  useOn(crop, 1, 5);
  CHECK(world.getBlock(crop).getView("age") != "0");
  const int animateId = data.packet("play", "clientbound", "animate");
  int swings = 0;
  for (const auto &packet : drainPackets(session)) {
    if (packet.id != animateId)
      continue;
    net::Reader animation(packet.payload);
    CHECK(animation.varInt() == player->id);
    CHECK(animation.u8() == 3 && animation.empty());
    ++swings;
  }
  CHECK(swings == 1);

  const LodestoneTracker::GlobalPos target{world.dimensionId(), {6, 64, 5}};
  const LodestoneTracker::GlobalPos otherDimension{"minecraft:the_nether",
                                                  target.pos};
  const ItemStack compass = itemStack(Items::COMPASS);
  player->setInventoryItem(9, withItemLodestoneTracker(compass, {target, true}));
  player->setInventoryItem(10, withItemLodestoneTracker(compass, {target, false}));
  player->setInventoryItem(
      11, withItemLodestoneTracker(compass, {otherDimension, true}));
  session.tick();
  CHECK(session.inventory()[9].components &&
        session.inventory()[9].components->get<ComponentId::LodestoneTracker>() &&
!session.inventory()[9].components->get<ComponentId::LodestoneTracker>()->target);
CHECK(session.inventory()[10].components->get<ComponentId::LodestoneTracker>()->target == target);
CHECK(session.inventory()[11].components->get<ComponentId::LodestoneTracker>()->target ==
        otherDimension);
}

void testProtocol775SessionItems(const std::filesystem::path &protoDir) {
  const net::ProtocolData data(protoDir);
  World world;
  loadFloor(world);

  net::ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.playerId = world.allocateEntityId();
  opts.spawnPlayerEntity = true;
  net::Session session(world, data, opts);
  joinSession(session, data);
  CHECK(session.playerEntity() != nullptr);

  const int setInvId = data.packet("play", "clientbound", "set_player_inventory");
  const int creativeSlotId =
      data.packet("play", "serverbound", "set_creative_mode_slot");
  const int useItemId = data.packet("play", "serverbound", "use_item");
  const int playerActionId = data.packet("play", "serverbound", "player_action");
  const int interactId = data.packet("play", "serverbound", "interact");
  const auto setCreativeItem = [&](int menuSlot, const ItemStack &stack) {
    net::Writer packet;
    packet.i16(static_cast<std::int16_t>(menuSlot));
    if (stack.empty()) {
      packet.varInt(0);
    } else {
      packet.varInt(stack.count);
      packet.varInt(data.registry.itemId(stack.item()));
      std::vector<std::pair<int, net::Writer>> encoded;
      if (stack.components)
        net::encodeItemComponents(data.registry, *stack.components, encoded);
      packet.varInt(static_cast<int>(encoded.size()));
      packet.varInt(0);
      for (const auto &[compId, payload] : encoded) {
        packet.varInt(compId);
        packet.varInt(static_cast<int>(payload.data.size()));
        packet.raw(payload.data);
      }
    }
    session.receive(net::frame(creativeSlotId, packet.data));
  };
  const auto selectHotbar = [&](int index) {
    net::Writer packet;
    packet.i16(static_cast<std::int16_t>(index));
    session.receive(net::frame(
        data.packet("play", "serverbound", "set_carried_item"), packet.data));
  };

  // 1. creativeSlot + stack round-trip with POTION_CONTENTS (ID 51) & CUSTOM_NAME (ID 6)
  {
    (void)drainPackets(session);
    const PotionDef *healDef = potionByName("minecraft:strong_healing");
    CHECK(healDef != nullptr);

    net::Writer nameComp;
    nameComp.u8(8); // TAG_String
    const std::string customName = "Elixir";
    nameComp.i16(static_cast<std::int16_t>(customName.size()));
    nameComp.raw({reinterpret_cast<const std::uint8_t *>(customName.data()),
                  customName.size()});

    net::Writer potComp;
    potComp.bool_(true);
    potComp.varInt(healDef->registryId);
    potComp.bool_(false);
    potComp.varInt(0);
    potComp.bool_(false);

    net::Writer pkt;
    pkt.i16(36); // hotbar slot 0
    pkt.varInt(1);
    pkt.varInt(data.registry.itemId("minecraft:potion"));
    pkt.varInt(2); // added count
    pkt.varInt(0); // removed count
    pkt.varInt(6); // custom_name
    pkt.varInt(static_cast<int>(nameComp.data.size()));
    pkt.raw(nameComp.data);
    pkt.varInt(51); // potion_contents
    pkt.varInt(static_cast<int>(potComp.data.size()));
    pkt.raw(potComp.data);

    session.receive(net::frame(creativeSlotId, pkt.data));
    const ItemStack &slot0 = session.inventory()[0];
    CHECK(slot0.id() == "minecraft:potion");
    CHECK(slot0.components && slot0.components->customNamePlain() == "Elixir");
CHECK(slot0.components->get<ComponentId::PotionContents>() && slot0.components->get<ComponentId::PotionContents>()->potionId == "minecraft:strong_healing");

    // Verify clientbound set_player_inventory round-trip encoding
    const auto outPkts = drainPackets(session);
    bool sawEncodedPotion = false;
    for (const auto &p : outPkts) {
      if (p.id == setInvId) {
        net::Reader r(p.payload);
        if (r.varInt() == 0) {
          CHECK(r.varInt() == 1);
          CHECK(r.varInt() == data.registry.itemId("minecraft:potion"));
          CHECK(r.varInt() == 2); // added components
          CHECK(r.varInt() == 0); // removed
          CHECK(r.varInt() == 6);
          CHECK(r.u8() == 8);
          const int len = r.i16();
          const auto bytes = r.raw(len);
          CHECK(std::string(reinterpret_cast<const char *>(bytes.data()),
                            bytes.size()) == "Elixir");
          CHECK(r.varInt() == 51);
          CHECK(r.bool_());
          CHECK(r.varInt() == healDef->registryId);
          CHECK(!r.bool_());
          CHECK(r.varInt() == 0);
          CHECK(!r.bool_());
          CHECK(r.empty());
          sawEncodedPotion = true;
        }
      }
    }
    CHECK(sawEncodedPotion);
  }

  // 2. Creative armor slots 5..8 -> inventory 39..36 + playerEntity equipment sync
  {
    const std::pair<int, std::pair<std::string, EquipmentSlot>> armorCases[] = {
        {5, {"minecraft:iron_helmet", EquipmentSlot::Head}},
        {6, {"minecraft:iron_chestplate", EquipmentSlot::Chest}},
        {7, {"minecraft:iron_leggings", EquipmentSlot::Legs}},
        {8, {"minecraft:iron_boots", EquipmentSlot::Feet}},
    };
    for (const auto &[menuSlot, info] : armorCases) {
      net::Writer pkt;
      pkt.i16(static_cast<std::int16_t>(menuSlot));
      pkt.varInt(1);
      pkt.varInt(data.registry.itemId(info.first));
      pkt.varInt(0);
      pkt.varInt(0);
      session.receive(net::frame(creativeSlotId, pkt.data));
      CHECK(session.playerEntity()->getItemBySlot(info.second).id() ==
            info.first);
    }
    CHECK(session.inventory()[39].id() == "minecraft:iron_helmet");
    CHECK(session.inventory()[38].id() == "minecraft:iron_chestplate");
    CHECK(session.inventory()[37].id() == "minecraft:iron_leggings");
    CHECK(session.inventory()[36].id() == "minecraft:iron_boots");
  }

  // 3. Survival RELEASE_USE_ITEM (action 5) bow shot
  {
    // Put bow in hotbar slot 0 (menu 36) and arrows in offhand (menu 45) while creative,
    // then switch to Survival (0) to fire.
    auto setCreative = [&](int menuSlot, const std::string &itemName, int cnt) {
      net::Writer pkt;
      pkt.i16(static_cast<std::int16_t>(menuSlot));
      pkt.varInt(cnt);
      pkt.varInt(data.registry.itemId("minecraft:" + itemName));
      pkt.varInt(0);
      pkt.varInt(0);
      session.receive(net::frame(creativeSlotId, pkt.data));
    };
    setCreative(36, "bow", 1);
    setCreative(45, "arrow", 4);
    session.setGameMode(0);

    net::Writer use;
    use.varInt(0);
    use.varInt(1);
    use.f32(0.0f);
    use.f32(0.0f);
    session.receive(net::frame(useItemId, use.data));
    selectHotbar(0);

    for (int t = 0; t < 20; ++t)
      world.tick();

    const std::size_t beforeBow = world.entities.size();
    net::Writer rel;
    rel.varInt(5); // RELEASE_USE_ITEM
    rel.position({0, 0, 0});
    rel.u8(0);
    rel.varInt(0);
    session.receive(net::frame(playerActionId, rel.data));

    CHECK(world.entities.size() == beforeBow + 1);
    auto *shot = dynamic_cast<Arrow *>(world.entities.back().get());
    CHECK(shot != nullptr && shot->isCritArrow());
    CHECK(session.inventory()[40].count == 3);
    CHECK(session.inventory()[0].damageValue() == 1);

    session.setGameMode(1);
    setCreativeItem(45, itemStack(Items::BOW));
    setCreativeItem(36, itemStack(Items::ARROW, 2));
    session.setGameMode(0);
    net::Writer offhand;
    offhand.varInt(1);
    offhand.varInt(2);
    offhand.f32(0.0f);
    offhand.f32(0.0f);
    session.receive(net::frame(useItemId, offhand.data));
    selectHotbar(1);
    selectHotbar(0);
    for (int t = 0; t < 20; ++t)
      world.tick();
    session.receive(net::frame(playerActionId, rel.data));
    CHECK(session.inventory()[40].damageValue() == 1);
    CHECK(session.inventory()[0].count == 1);
  }

  // 4. playerInteract with DyeItem on Sheep
  {
    auto sheep =
        std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
    CHECK(sheep != nullptr);
    sheep->setPos({5.5, 64.0, 4.5});
    sheep->setColor(0);
    world.addEntity(sheep);

    session.setGameMode(1);
    net::Writer pkt;
    pkt.i16(36);
    pkt.varInt(2);
    pkt.varInt(data.registry.itemId("minecraft:blue_dye"));
    pkt.varInt(0);
    pkt.varInt(0);
    session.receive(net::frame(creativeSlotId, pkt.data));
    session.setGameMode(0);

    net::Writer inter;
    inter.varInt(sheep->id);
    inter.varInt(0);
    inter.u8(0); // zero LpVec3
    inter.bool_(false);
    session.receive(net::frame(interactId, inter.data));
    CHECK(sheep->color() == 11); // blue
    CHECK(session.inventory()[0].count == 1);
  }

  // 5. Dropped ItemEntity & ThrownPotion emit non-default slot 8 ItemStack on spawn,
  //    and Villager profession change sends 26.1 slot 19 VillagerData over wire.
  {
    const int setEntityDataId =
        data.packet("play", "clientbound", "set_entity_data");
    session.broadcastEntities();
    (void)drainPackets(session);

    world.spawnItemAt({6.5, 64.5, 6.5}, "minecraft:diamond", 3);
    auto *dropped = dynamic_cast<ItemEntity *>(world.entities.back().get());
    CHECK(dropped != nullptr);
    const auto nonDefault = dropped->entityData().getNonDefaultValues();
    bool hasItemSlot8 = false;
    for (const EntityDataEntry &entry : nonDefault) {
      if (entry.id == ItemEntity::kDataItemId &&
          entry.serializer == EntityDataSerializer::ItemStack) {
        const auto &st = std::get<ItemStack>(entry.value);
        CHECK(st.id() == "minecraft:diamond" && st.count == 3);
        hasItemSlot8 = true;
      }
    }
    CHECK(hasItemSlot8);

    // Verify wire set_entity_data packet on ItemEntity spawn carries slot 8 ItemStack
    session.broadcastEntities();
    const auto itemPkts = drainPackets(session);
    bool sawItemWireSlot8 = false;
    for (const auto &p : itemPkts) {
      if (p.id == setEntityDataId) {
        net::Reader r(p.payload);
        if (r.varInt() == dropped->id) {
          const std::uint8_t slotId = r.u8();
          const int serId = r.varInt();
          if (slotId == 8 &&
              serId == static_cast<int>(EntityDataSerializer::ItemStack)) {
            CHECK(r.varInt() == 3);
            CHECK(r.varInt() == data.registry.itemId("minecraft:diamond"));
            CHECK(r.varInt() == 0);
            CHECK(r.varInt() == 0);
            CHECK(r.u8() == 0xFF);
            sawItemWireSlot8 = true;
          }
        }
      }
    }
    CHECK(sawItemWireSlot8);

    // Verify wire set_entity_data packet on Villager profession change carries slot 19 VillagerData
    auto villager = std::dynamic_pointer_cast<Villager>(
        createMob(world, "minecraft:villager"));
    CHECK(villager != nullptr);
    villager->setPos({4.5, 64.0, 5.5});
    world.addEntity(villager);
    session.broadcastEntities();
    (void)drainPackets(session);

    villager->setProfession(VillagerProfessionId::Farmer);
    session.broadcastEntities();
    const auto vilPkts = drainPackets(session);
    bool sawVillagerWireSlot19 = false;
    for (const auto &p : vilPkts) {
      if (p.id == setEntityDataId) {
        net::Reader r(p.payload);
        if (r.varInt() == villager->id) {
          while (!r.empty()) {
            const std::uint8_t slotId = r.u8();
            if (slotId == 0xFF)
              break;
            const int serId = r.varInt();
            if (slotId == Villager::kDataVillagerData &&
                serId == static_cast<int>(EntityDataSerializer::VillagerData)) {
              CHECK(slotId == 19);
              CHECK(r.varInt() == static_cast<int>(VillagerTypeId::Plains));
              CHECK(r.varInt() ==
                    static_cast<int>(VillagerProfessionId::Farmer));
              CHECK(r.varInt() == 1);
              sawVillagerWireSlot19 = true;
              break;
            }
          }
        }
      }
    }
    CHECK(sawVillagerWireSlot19);

    auto pot = std::make_shared<ThrownPotion>(
        makePotionStack("minecraft:splash_potion", "minecraft:healing", 1));
    const auto potNonDefault = pot->entityData().getNonDefaultValues();
    bool hasPotSlot8 = false;
    for (const EntityDataEntry &entry : potNonDefault) {
      if (entry.id == ThrowableItemProjectile::kDataItemStackId &&
          entry.serializer == EntityDataSerializer::ItemStack) {
        const auto &st = std::get<ItemStack>(entry.value);
        CHECK(st.id() == "minecraft:splash_potion" && st.components &&
              st.components->get<ComponentId::PotionContents>() && st.components->get<ComponentId::PotionContents>()->potionId == "minecraft:healing");
        hasPotSlot8 = true;
      }
    }
    CHECK(hasPotSlot8);

    // 26.1 shifted AgeableMob / GlowSquid / Witch slot ID checks
    static_assert(Sheep::kDataWoolId == 18);
    static_assert(Wolf::kDataCollarColor == 21);
    static_assert(Cat::kDataCollarColor == 23);
    static_assert(GlowSquid::kDataDarkTicksRemainingId == 18);
    static_assert(Witch::kDataUsingItem == 17);
  }

  // 6. Survival player_action block break obeys hardness timing, requiresCorrectToolForDrops & Silk Touch
  {
    auto clearHotbar0 = [&]() {
      net::Writer pkt;
      pkt.i16(36);
      pkt.varInt(0);
      session.receive(net::frame(creativeSlotId, pkt.data));
    };
    session.playerEntity()->creative = true;
    clearHotbar0();
    world.setBlock({6, 64, 6}, Blocks::DIAMOND_ORE.defaultState(), 3);
    world.setBlock({7, 64, 6}, Blocks::DIAMOND_ORE.defaultState(), 3);
    world.setBlock({8, 64, 6}, Blocks::BEDROCK.defaultState(), 3);
    session.playerEntity()->creative = false;
    session.playerEntity()->onGround = true;
    session.playerEntity()->setItemSlot(EquipmentSlot::MainHand, ItemStack{});

    // Unbreakable block stays intact even after STOP_DESTROY_BLOCK
    net::Writer brkBedrockStart;
    brkBedrockStart.varInt(0);
    brkBedrockStart.position({8, 64, 6});
    brkBedrockStart.u8(1);
    brkBedrockStart.varInt(18);
    session.receive(net::frame(playerActionId, brkBedrockStart.data));
    for (int i = 0; i < 5; ++i) world.tick();
    net::Writer brkBedrockStop;
    brkBedrockStop.varInt(2);
    brkBedrockStop.position({8, 64, 6});
    brkBedrockStop.u8(1);
    brkBedrockStop.varInt(19);
    session.receive(net::frame(playerActionId, brkBedrockStop.data));
    CHECK(world.getBlock({8, 64, 6}).is(Blocks::BEDROCK));

    // Bare hand diamond_ore: hardness=3 -> 1/300 per tick -> needs 210 ticks
    net::Writer brkBareStart;
    brkBareStart.varInt(0);
    brkBareStart.position({6, 64, 6});
    brkBareStart.u8(1);
    brkBareStart.varInt(20);
    session.receive(net::frame(playerActionId, brkBareStart.data));
    for (int i = 0; i < 210; ++i) world.tick();
    const std::size_t beforeBare = world.entities.size();
    net::Writer brkBareStop;
    brkBareStop.varInt(2);
    brkBareStop.position({6, 64, 6});
    brkBareStop.u8(1);
    brkBareStop.varInt(21);
    session.receive(net::frame(playerActionId, brkBareStop.data));
    CHECK(world.getBlock({6, 64, 6}).isAir());
    CHECK(world.entities.size() == beforeBare);

    // Silk Touch diamond pickaxe: 8/90 per tick -> needs 8 ticks (elapsed=7 -> 8*8/90 >= 0.7)
    ItemStack silkPick = withItemEnchantment(
        itemStack("minecraft:diamond_pickaxe", 1), "minecraft:silk_touch", 1);
    session.playerEntity()->setItemSlot(EquipmentSlot::MainHand, silkPick);
    net::Writer brkSilkStart;
    brkSilkStart.varInt(0); // START_DESTROY_BLOCK
    brkSilkStart.position({7, 64, 6});
    brkSilkStart.u8(1);
    brkSilkStart.varInt(22);
    session.receive(net::frame(playerActionId, brkSilkStart.data));
    for (int i = 0; i < 7; ++i) world.tick();
    const std::size_t beforeSilk = world.entities.size();
    net::Writer brkSilkStop;
    brkSilkStop.varInt(2); // STOP_DESTROY_BLOCK
    brkSilkStop.position({7, 64, 6});
    brkSilkStop.u8(1);
    brkSilkStop.varInt(23);
    session.receive(net::frame(playerActionId, brkSilkStop.data));
    CHECK(world.getBlock({7, 64, 6}).isAir());
    CHECK(world.entities.size() == beforeSilk + 1);
    const auto *dropEnt =
        dynamic_cast<const ItemEntity *>(world.entities.back().get());
    CHECK(dropEnt != nullptr && dropEnt->item.id() == "minecraft:diamond_ore" &&
          dropEnt->item.count == 1);
    CHECK(session.playerEntity()->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 1);
    session.playerEntity()->creative = true;
  }

  // 7. Creative mining honors the effective tool and preserves shulker contents.
  {
    const Pos target{5, 64, 5};
    auto breakBlock = [&](int sequence) {
      net::Writer action;
      action.varInt(0);
      action.position(target);
      action.u8(static_cast<std::uint8_t>(Direction::Up));
      action.varInt(sequence);
      session.receive(net::frame(playerActionId, action.data));
    };
    auto player = session.playerEntity();
    session.setGameMode(1);
    world.setBlock(target, Blocks::STONE.defaultState(), 3);
    ItemStack sword = itemStack(Items::IRON_SWORD);
    player->setItemSlot(EquipmentSlot::MainHand, sword);
    breakBlock(24);
    CHECK(world.getBlock(target).is(Blocks::STONE));
    player->setItemSlot(EquipmentSlot::MainHand,
                        withRemovedItemComponent(sword, "minecraft:tool"));
    breakBlock(25);
    CHECK(world.getBlock(target).isAir());

    world.setBlock(target, Blocks::RED_SHULKER_BOX.defaultState(), 3);
    auto box = blockEntityCast<ShulkerBoxBlockEntity>(world.getBlockEntity(target));
    CHECK(box != nullptr);
    box->items[4] = itemStack(Items::DIAMOND, 2);
    box->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    box->extraNbt->put("CustomName", nbt::Tag::makeString("Keep"));
    const std::size_t before = world.entities.size();
    breakBlock(26);
    CHECK(world.getBlock(target).isAir() && world.entities.size() == before + 1);
    const auto *drop = dynamic_cast<const ItemEntity *>(world.entities.back().get());
    CHECK(drop && drop->item.is(Items::RED_SHULKER_BOX) && drop->item.components);
    CHECK(drop->item.components->customNamePlain() == "Keep");
CHECK(drop->item.components->get<ComponentId::Container>() && drop->item.components->get<ComponentId::Container>()->size() > 4);
CHECK((*drop->item.components->get<ComponentId::Container>())[4] == itemStack(Items::DIAMOND, 2));

    auto loot = std::make_shared<LootTableRegistry>();
    std::string error;
    CHECK(loot->loadSingleJson("test:shulker",
        R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:emerald"}]}]})",
        error));
    world.setLootTables(loot);
    for (bool pendingLoot : {false, true}) {
      world.setBlock(target, Blocks::RED_SHULKER_BOX.defaultState(), 3);
      box = blockEntityCast<ShulkerBoxBlockEntity>(world.getBlockEntity(target));
      CHECK(box != nullptr);
      box->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      box->extraNbt->put("CustomName", nbt::Tag::makeString("Named"));
      if (pendingLoot)
        box->setLootTable("test:shulker", 1);
      const std::size_t entitiesBefore = world.entities.size();
      breakBlock(pendingLoot ? 28 : 27);
      CHECK(world.getBlock(target).isAir());
      CHECK(world.entities.size() == entitiesBefore + (pendingLoot ? 1 : 0));
      if (pendingLoot) {
        const auto *lootDrop = dynamic_cast<const ItemEntity *>(world.entities.back().get());
        CHECK(lootDrop && lootDrop->item.is(Items::RED_SHULKER_BOX));
        const auto &patch = *lootDrop->item.components;
        CHECK(patch.customNamePlain() == "Named");
CHECK(patch.get<ComponentId::Container>() && std::ranges::any_of(*patch.get<ComponentId::Container>(), [](const ItemStack &stack) {
          return stack == itemStack(Items::EMERALD);
        }));
        CHECK(!itemHasComponent(lootDrop->item, "minecraft:container_loot"));
      }
    }

    setCreativeItem(36, itemStack(Items::SHEARS));
    session.setGameMode(0);
    world.setBlock(target, Blocks::TORCH.defaultState(), 3);
    breakBlock(29);
    CHECK(world.getBlock(target).isAir());
    CHECK(session.inventory()[0].damageValue() == 1);
    world.setBlock(target, Blocks::FIRE.defaultState(), 3);
    breakBlock(30);
    CHECK(world.getBlock(target).isAir());
    CHECK(session.inventory()[0].damageValue() == 1);
  }

  // 8. A sign opened through the session releases its editor on a block-entity tick.
  {
    session.setGameMode(1);
    setCreativeItem(36, {});
    const Pos pos{5, 64, 5};
    world.setBlock(pos, Blocks::OAK_SIGN.defaultState(), 3);
    auto sign = world.getBlockEntity<SignBlockEntity>(pos);
    CHECK(sign != nullptr);
    net::Writer use;
    use.varInt(0);
    use.position(pos);
    use.varInt(static_cast<int>(Direction::Up));
    use.f32(0.5f);
    use.f32(0.5f);
    use.f32(0.5f);
    use.bool_(false);
    use.bool_(false);
    use.varInt(31);
    session.receive(net::frame(
        data.packet("play", "serverbound", "use_item_on"), use.data));
    auto player = session.playerEntity();
    CHECK(sign->playerWhoMayEdit == player->uuid);
    const Vec3 previousPos = player->position;
    player->setPos({30.5, 64.0, 5.5});
    world.tickGenericBlockEntities();
    CHECK(!sign->playerWhoMayEdit);
    player->setPos(previousPos);
  }

  // 9. Creative slot retains an inline instrument for use and disk encoding.
  {
    ItemComponentData patch;
    nbt::Tag instrument = nbt::Tag::makeCompound();
    instrument.put("sound_event", nbt::Tag::makeString("minecraft:item.goat_horn.sound.1"));
    instrument.put("use_duration", nbt::Tag::makeFloat(0.5f));
    instrument.put("range", nbt::Tag::makeFloat(32.0f));
    instrument.put("description", nbt::Tag::makeString("Inline horn"));
    patch.setExtra(ComponentId::Instrument, instrument);
    setCreativeItem(43, withItemComponents(itemStack(Items::GOAT_HORN), std::move(patch)));
    const auto &horn = session.inventory()[7];
    CHECK(horn.is(Items::GOAT_HORN));
    const nbt::Tag encoded = encodeItemStackNbt(horn);
    const auto *components = encoded.get("components");
    CHECK(components && components->get("minecraft:instrument"));
    CHECK(nbt_util::tagsEqual(*components->get("minecraft:instrument"), instrument));
  }

  // 10. A rejected mount-slot insertion moves the selected bundle entry to the front.
  {
    auto horse = std::dynamic_pointer_cast<AbstractHorse>(createMob(world, "minecraft:horse"));
    CHECK(horse != nullptr);
    auto player = session.playerEntity();
    horse->setPos(player->position);
    horse->setTamed(true);
    world.addEntity(horse);
    CHECK(player->startRiding(*horse, true));
    setCreativeItem(36, withItemBundleContents(itemStack(Items::BUNDLE),
        {itemStack(Items::EMERALD), itemStack(Items::DIAMOND, 2)}));
    (void)drainPackets(session);
    net::Writer open;
    open.varInt(player->id);
    open.varInt(5);
    open.varInt(0);
    session.receive(net::frame(
        data.packet("play", "serverbound", "player_command"), open.data));
    int menuId = -1;
    for (const auto &packet : drainPackets(session)) {
      if (packet.id == data.packet("play", "clientbound", "mount_screen_open")) {
        net::Reader payload(packet.payload);
        menuId = payload.varInt();
      }
    }
    CHECK(menuId > 0);
    constexpr int hotbarSlot = 2 + 27;
    net::Writer select;
    select.varInt(hotbarSlot);
    select.varInt(1);
    session.receive(net::frame(
        data.packet("play", "serverbound", "bundle_item_selected"), select.data));
    const auto click = [&](int slot, int button, int action) {
      net::Writer packet;
      packet.varInt(menuId);
      packet.varInt(1);
      packet.i16(static_cast<std::int16_t>(slot));
      packet.u8(static_cast<std::uint8_t>(button));
      packet.varInt(action);
      packet.varInt(0);
      packet.bool_(false);
      session.receive(net::frame(
          data.packet("play", "serverbound", "container_click"), packet.data));
    };
    click(hotbarSlot, 2, 3); // Creative clone retains the selected entry.
    CHECK(session.carriedItem().is(Items::BUNDLE));
    click(0, 1, 0);
    CHECK(horse->getItemBySlot(EquipmentSlot::Saddle).empty());
    const auto &bundle = session.carriedItem();
    CHECK(bundle.components && bundle.components->get<ComponentId::BundleContents>() && bundle.components->get<ComponentId::BundleContents>()->size() == 2);
CHECK((*bundle.components->get<ComponentId::BundleContents>())[0] == itemStack(Items::DIAMOND, 2));
CHECK((*bundle.components->get<ComponentId::BundleContents>())[1] == itemStack(Items::EMERALD));
    player->stopRiding();
  }

  // 11. S3B-P0-2: Scaffolding placement extends via updatePlacementContext and
  // does not consume an item when blocked.
  {
    auto player = session.playerEntity();
    session.setGameMode(0);
    selectHotbar(0);
    const int useItemOnId = data.packet("play", "serverbound", "use_item_on");
    auto sendUseOn = [&](Pos clicked, Direction face, int seq) {
      net::Writer use;
      use.varInt(0);
      use.position(clicked);
      use.varInt(static_cast<int>(face));
      use.f32(0.5f);
      use.f32(0.5f);
      use.f32(0.5f);
      use.bool_(false);
      use.bool_(false);
      use.varInt(seq);
      session.receive(net::frame(useItemOnId, use.data));
    };

    const Pos scaffBase{6, 64, 5};
    const Pos scaffTop{6, 65, 5};
    world.setBlock(scaffBase,
                   Blocks::SCAFFOLDING.defaultState()
                       .with("distance", "0")
                       .with("bottom", "false"),
                   3);
    world.setBlock(scaffTop, Blocks::AIR.defaultState(), 3);
    player->setInventoryItem(0, itemStack(Items::SCAFFOLDING, 4));
    // Clicking the side of scaffolding extends upward and consumes 1 item.
    sendUseOn(scaffBase, Direction::West, 40);
    CHECK(world.getBlock(scaffTop).is(Blocks::SCAFFOLDING));
    CHECK(session.inventory()[0].count == 3);

    // Block upward extension with stone -> clicking side must not spend an item.
    world.setBlock({6, 66, 5}, Blocks::STONE.defaultState(), 3);
    sendUseOn(scaffBase, Direction::West, 41);
    CHECK(world.getBlock({6, 66, 5}).is(Blocks::STONE));
    CHECK(session.inventory()[0].count == 3);
    world.setBlock({6, 66, 5}, Blocks::AIR.defaultState(), 3);
    world.setBlock(scaffTop, Blocks::AIR.defaultState(), 3);
    world.setBlock(scaffBase, Blocks::AIR.defaultState(), 3);
  }

  // 12. S3B-P0-3, S3B-P0-4 / S3D-P0-10, S3B-P0-9, S3C-P0-8:
  // Beehive/skull/container hand placement applies item components, and
  // creative breaking preserves occupied/honey-bearing hives when blockDrops=true.
  {
    auto player = session.playerEntity();
    session.setGameMode(1);
    selectHotbar(0);
    const int useItemOnId = data.packet("play", "serverbound", "use_item_on");
    auto sendUseOn = [&](Pos clicked, Direction face, int seq) {
      net::Writer use;
      use.varInt(0);
      use.position(clicked);
      use.varInt(static_cast<int>(face));
      use.f32(0.5f);
      use.f32(0.5f);
      use.f32(0.5f);
      use.bool_(false);
      use.bool_(false);
      use.varInt(seq);
      session.receive(net::frame(useItemOnId, use.data));
    };
    auto sendCreativeBreak = [&](Pos target, int seq) {
      net::Writer action;
      action.varInt(0);
      action.position(target);
      action.u8(static_cast<std::uint8_t>(Direction::Up));
      action.varInt(seq);
      session.receive(net::frame(playerActionId, action.data));
    };

    // S3B-P0-3: Bee nest placement restores minecraft:bees and honey_level.
    const Pos hiveFloor{6, 63, 6};
    const Pos hivePos{6, 64, 6};
    world.setBlock(hivePos, Blocks::AIR.defaultState(), 3);
    ItemComponentData hiveComp;
    nbt::Tag beeOcc = nbt::Tag::makeCompound();
    nbt::Tag beeData = nbt::Tag::makeCompound();
    beeData.put("id", nbt::Tag::makeString("minecraft:bee"));
    beeOcc.put("entity_data", std::move(beeData));
    beeOcc.put("ticks_in_hive", nbt::Tag::makeInt(5));
    beeOcc.put("min_ticks_in_hive", nbt::Tag::makeInt(600));
    hiveComp.setExtra("minecraft:bees", nbt::Tag::makeList(10, {beeOcc}));
hiveComp.getOrEmplace<ComponentId::BlockState>()["honey_level"] = "3";
hiveComp.setCustomName("Apiary");
    player->setInventoryItem(
        0, withItemComponents(itemStack(Items::BEE_NEST, 1), std::move(hiveComp)));
    sendUseOn(hiveFloor, Direction::Up, 42);
    CHECK(world.getBlock(hivePos).is(Blocks::BEE_NEST));
    CHECK(world.getBlock(hivePos).getView("honey_level") == "3");
    auto placedHive = world.getBlockEntity<BeehiveBlockEntity>(hivePos);
    CHECK(placedHive != nullptr && placedHive->bees.size() == 1);

    // S3B-P0-4 / S3D-P0-10: Creative break drops hive item with bees & honey_level.
    player->setInventoryItem(0, {});
    world.rules.blockDrops = true;
    const std::size_t beforeHiveBreak = world.entities.size();
    sendCreativeBreak(hivePos, 43);
    CHECK(world.getBlock(hivePos).isAir());
    CHECK(world.entities.size() == beforeHiveBreak + 1);
    const auto *hiveDrop =
        dynamic_cast<const ItemEntity *>(world.entities.back().get());
    CHECK(hiveDrop != nullptr && hiveDrop->item.is(Items::BEE_NEST) &&
          hiveDrop->item.components);
    CHECK(hiveDrop->item.components->get<ComponentId::BlockState>() &&
hiveDrop->item.components->get<ComponentId::BlockState>()->count("honey_level") == 1 &&
hiveDrop->item.components->get<ComponentId::BlockState>()->at("honey_level") == "3");
    const auto *beesTag =
hiveDrop->item.components->getExtra("minecraft:bees");
CHECK(beesTag != nullptr &&
beesTag->isList() && beesTag->asList().size() == 1);

    // Creative break of occupied hive with blockDrops=false drops nothing.
    world.setBlock(hivePos,
                   Blocks::BEEHIVE.defaultState().with("honey_level", "2"), 3);
    world.rules.blockDrops = false;
    const std::size_t beforeNoDrop = world.entities.size();
    sendCreativeBreak(hivePos, 44);
    CHECK(world.getBlock(hivePos).isAir());
    CHECK(world.entities.size() == beforeNoDrop);
    world.rules.blockDrops = true;

    // Creative break of empty hive with honey_level=0 drops nothing.
    world.setBlock(hivePos,
                   Blocks::BEEHIVE.defaultState().with("honey_level", "0"), 3);
    const std::size_t beforeEmptyHive = world.entities.size();
    sendCreativeBreak(hivePos, 45);
    CHECK(world.getBlock(hivePos).isAir());
    CHECK(world.entities.size() == beforeEmptyHive);

    // S3B-P0-9: Placing a player_head retains minecraft:note_block_sound.
    const Pos headPos{6, 64, 5};
    world.setBlock(headPos, Blocks::AIR.defaultState(), 3);
    ItemComponentData skullComp;
    skullComp.setExtra("minecraft:note_block_sound",
nbt::Tag::makeString("minecraft:entity.creeper.primed"));
    player->setInventoryItem(
        0, withItemComponents(itemStack(Items::PLAYER_HEAD, 1),
                              std::move(skullComp)));
    sendUseOn({6, 63, 5}, Direction::Up, 46);
    CHECK(world.getBlock(headPos).is(Blocks::PLAYER_HEAD));
    auto placedSkull = world.getBlockEntity<SkullBlockEntity>(headPos);
    CHECK(placedSkull != nullptr && placedSkull->noteBlockSound &&
          *placedSkull->noteBlockSound == "minecraft:entity.creeper.primed");
    world.setBlock(headPos, Blocks::AIR.defaultState(), 3);

    // S3C-P0-8: Placing a locked shulker box via hand preserves lock + contents + custom_data.
    const Pos shulkerPos{7, 64, 5};
    world.setBlock(shulkerPos, Blocks::AIR.defaultState(), 3);
    ItemComponentData shulkerComp;
    auto &shulkerItems = shulkerComp.getOrEmplace<ComponentId::Container>();
shulkerItems.resize(27);
shulkerItems[0] = itemStack(Items::GOLD_INGOT, 3);
    nbt::Tag lockTag = nbt::Tag::makeCompound();
    lockTag.put("items", nbt::Tag::makeString("minecraft:tripwire_hook"));
    shulkerComp.setExtra("minecraft:lock", lockTag);
    nbt::Tag customData = nbt::Tag::makeCompound();
    customData.put("tag", nbt::Tag::makeString("keep"));
    shulkerComp.setExtra("minecraft:custom_data", customData);
    player->setInventoryItem(
        0, withItemComponents(itemStack(Items::SHULKER_BOX, 1),
                              std::move(shulkerComp)));
    sendUseOn({7, 63, 5}, Direction::Up, 47);
    CHECK(world.getBlock(shulkerPos).is(Blocks::SHULKER_BOX));
    auto placedBox =
        blockEntityCast<ShulkerBoxBlockEntity>(world.getBlockEntity(shulkerPos));
    CHECK(placedBox != nullptr);
    CHECK(placedBox->items[0] == itemStack(Items::GOLD_INGOT, 3));
    CHECK(placedBox->lockKey.has_value());
    CHECK(placedBox->extraNbt && placedBox->extraNbt->get("components") &&
          placedBox->extraNbt->get("components")->get("minecraft:custom_data"));
    world.setBlock(shulkerPos, Blocks::AIR.defaultState(), 3);
  }

  // 13. S3D-P0-6: Multi-item vault keys deduct the full configured count in survival.
  {
    auto player = session.playerEntity();
    session.setGameMode(0);
    selectHotbar(0);
    const int useItemOnId = data.packet("play", "serverbound", "use_item_on");
    const Pos vaultPos{6, 64, 5};
    world.setBlock(
        vaultPos,
        Blocks::VAULT.defaultState().with("vault_state", "active"), 3);
    auto vault = world.getBlockEntity<VaultBlockEntity>(vaultPos);
    CHECK(vault != nullptr);
    vault->config.keyItem = itemStack(Items::TRIAL_KEY, 3);
    vault->config.lootTable = "test:shulker";
    player->setInventoryItem(0, itemStack(Items::TRIAL_KEY, 5));

    net::Writer use;
    use.varInt(0);
    use.position(vaultPos);
    use.varInt(static_cast<int>(Direction::Up));
    use.f32(0.5f);
    use.f32(0.5f);
    use.f32(0.5f);
    use.bool_(false);
    use.bool_(false);
    use.varInt(48);
    session.receive(net::frame(useItemOnId, use.data));
    CHECK(session.inventory()[0].is(Items::TRIAL_KEY));
    CHECK(session.inventory()[0].count == 2);
    world.setBlock(vaultPos, Blocks::AIR.defaultState(), 3);
  }

  // 14. S3D-P1-1/2/3: Position-based sign editor, click-command guard, style preservation.
  {
    auto player = session.playerEntity();
    session.setGameMode(1);
    selectHotbar(0);
    player->setInventoryItem(0, {});
    player->setInventoryItem(40, {});
    const Vec3 savedPos = player->position;
    const int useItemOnId = data.packet("play", "serverbound", "use_item_on");
    const int signUpdateId = data.packet("play", "serverbound", "sign_update");
    const int openSignEditorId =
        data.packet("play", "clientbound", "open_sign_editor");

    auto sendSignUse = [&](Pos pos, int seq) {
      net::Writer use;
      use.varInt(0);
      use.position(pos);
      use.varInt(static_cast<int>(Direction::Up));
      use.f32(0.5f);
      use.f32(0.5f);
      use.f32(0.5f);
      use.bool_(false);
      use.bool_(false);
      use.varInt(seq);
      session.receive(net::frame(useItemOnId, use.data));
    };

    const Pos signPos{5, 64, 5};
    world.setBlock(
        signPos, Blocks::OAK_SIGN.defaultState().with("rotation", "0"), 3);
    auto sign = world.getBlockEntity<SignBlockEntity>(signPos);
    CHECK(sign != nullptr);

    // Standing north of a rotation=0 (+Z facing) sign opens the BACK side even with yaw=0.
    player->setPos({5.5, 64.0, 4.0});
    player->yaw = 0.0f;
    (void)drainPackets(session);
    sendSignUse(signPos, 49);
    std::optional<bool> openedFront;
    for (const auto &pkt : drainPackets(session)) {
      if (pkt.id == openSignEditorId) {
        net::Reader r(pkt.payload);
        CHECK(r.position() == signPos);
        openedFront = r.bool_();
        CHECK(r.empty());
      }
    }
    CHECK(openedFront.has_value() && !*openedFront);
    sign->playerWhoMayEdit.reset();

    // Standing south of the same sign opens the FRONT side.
    player->setPos({5.5, 64.0, 7.0});
    (void)drainPackets(session);
    sendSignUse(signPos, 50);
    openedFront.reset();
    for (const auto &pkt : drainPackets(session)) {
      if (pkt.id == openSignEditorId) {
        net::Reader r(pkt.payload);
        CHECK(r.position() == signPos);
        openedFront = r.bool_();
        CHECK(r.empty());
      }
    }
    CHECK(openedFront.has_value() && *openedFront);

    // S3D-P1-3: sign_update preserves existing line style & hover_event while updating text.
    nbt::Tag styledLine = nbt::Tag::makeCompound();
    styledLine.put("text", nbt::Tag::makeString("Old"));
    styledLine.put("color", nbt::Tag::makeString("gold"));
    styledLine.put("bold", nbt::Tag::makeByte(1));
    nbt::Tag hover = nbt::Tag::makeCompound();
    hover.put("action", nbt::Tag::makeString("show_text"));
    hover.put("value", nbt::Tag::makeString("tip"));
    styledLine.put("hover_event", hover);
    sign->frontText.messages[0] = styledLine;
    sign->frontText.filteredMessages[0] = styledLine;

    net::Writer upd;
    upd.position(signPos);
    upd.bool_(true);
    upd.string("\xC2\xA7" "aUpdated");
    upd.string("Line2");
    upd.string("");
    upd.string("");
    session.receive(net::frame(signUpdateId, upd.data));
    CHECK(!sign->playerWhoMayEdit.has_value());
    const nbt::Tag &updatedLine = sign->frontText.messages[0];
    CHECK(updatedLine.isCompound());
    CHECK(updatedLine.get("text") &&
          updatedLine.get("text")->asStringView() == "Updated");
    CHECK(updatedLine.get("color") &&
          updatedLine.get("color")->asStringView() == "gold");
    CHECK(updatedLine.get("bold") && updatedLine.get("bold")->asNumber() == 1);
    CHECK(updatedLine.get("hover_event") &&
          *updatedLine.get("hover_event") == hover);
    CHECK(sign->frontText.filteredMessages[0] == updatedLine);

    // S3D-P1-2: Unwaxed sign with click command executes command instead of opening editor.
    world.scoreboard().addObjective("sign_clicks", "dummy", "Clicks");
    nbt::Tag cmdLine = nbt::Tag::makeCompound();
    cmdLine.put("text", nbt::Tag::makeString("Run"));
    nbt::Tag click = nbt::Tag::makeCompound();
    click.put("action", nbt::Tag::makeString("run_command"));
    click.put("command",
              nbt::Tag::makeString("scoreboard players set SignBtn sign_clicks 7"));
    cmdLine.put("click_event", std::move(click));
    sign->frontText.messages[0] = cmdLine;
    sign->frontText.filteredMessages[0] = cmdLine;
    (void)drainPackets(session);
    sendSignUse(signPos, 51);
    bool openedEditorOnCmdSign = false;
    for (const auto &pkt : drainPackets(session)) {
      if (pkt.id == openSignEditorId)
        openedEditorOnCmdSign = true;
    }
    CHECK(!openedEditorOnCmdSign);
    CHECK(!sign->playerWhoMayEdit.has_value());
    const Score *clickScore =
        world.scoreboard().getPlayerScoreInfo("SignBtn", "sign_clicks");
    CHECK(clickScore != nullptr && clickScore->value == 7);

    player->setPos(savedPos);
    world.setBlock(signPos, Blocks::AIR.defaultState(), 3);
  }

  // 15. S3D-P1-10/30: Session-level shelf hand routing & offhand beehive interactions.
  {
    auto player = session.playerEntity();
    session.setGameMode(0);
    selectHotbar(0);
    const int useItemOnId = data.packet("play", "serverbound", "use_item_on");
    auto sendHandUse = [&](int hand, Pos pos, Direction face, float hx, float hy,
                           float hz, int seq) {
      net::Writer use;
      use.varInt(hand);
      use.position(pos);
      use.varInt(static_cast<int>(face));
      use.f32(hx);
      use.f32(hy);
      use.f32(hz);
      use.bool_(false);
      use.bool_(false);
      use.varInt(seq);
      session.receive(net::frame(useItemOnId, use.data));
    };

    // Offhand shelf interaction is rejected even when main & offhand hold identical items.
    const Pos shelfPos{5, 64, 5};
    world.setBlock(shelfPos,
                   Blocks::OAK_SHELF.defaultState().with("facing", "north"), 3);
    auto shelf = shelfEntityAt(world, shelfPos);
    CHECK(shelf != nullptr);
    player->setInventoryItem(0, itemStack(Items::IRON_INGOT, 16));
    player->setInventoryItem(40, itemStack(Items::IRON_INGOT, 16));
    sendHandUse(1, shelfPos, Direction::North, 0.85f, 0.5f, 0.0f, 52);
    CHECK(shelf->items[0].empty());
    CHECK(session.inventory()[40].is(Items::IRON_INGOT) &&
          session.inventory()[40].count == 16);

    // Main-hand unpowered shelf swaps full stack into selected hotbar slot without double-deduct.
    sendHandUse(0, shelfPos, Direction::North, 0.85f, 0.5f, 0.0f, 53);
    CHECK(shelf->items[0].is(Items::IRON_INGOT) && shelf->items[0].count == 16);
    CHECK(session.inventory()[0].empty());
    player->setInventoryItem(0, itemStack(Items::DIAMOND, 5));
    sendHandUse(0, shelfPos, Direction::North, 0.85f, 0.5f, 0.0f, 54);
    CHECK(shelf->items[0].is(Items::DIAMOND) && shelf->items[0].count == 5);
    CHECK(session.inventory()[0].is(Items::IRON_INGOT) &&
          session.inventory()[0].count == 16);
    world.setBlock(shelfPos, Blocks::AIR.defaultState(), 3);

    // Offhand beehive shear durability & last glass bottle replacement.
    const Pos hivePos{5, 64, 5};
    world.setBlock(hivePos,
                   Blocks::BEEHIVE.defaultState().with("honey_level", "5"), 3);
    player->setInventoryItem(0, itemStack(Items::STICK, 1));
    player->setInventoryItem(40, itemStack(Items::SHEARS, 1));
    sendHandUse(1, hivePos, Direction::North, 0.5f, 0.5f, 0.0f, 55);
    CHECK(propertyValue(world.getBlock(hivePos), PropertyKind::HoneyLevel, 0) == 0);
    CHECK(session.inventory()[40].is(Items::SHEARS) &&
          session.inventory()[40].damageValue() == 1);
    CHECK(player->getInventoryItem(40).is(Items::SHEARS) &&
          player->getInventoryItem(40).damageValue() == 1);
    CHECK(session.inventory()[0].is(Items::STICK));

    world.setBlock(hivePos,
                   Blocks::BEEHIVE.defaultState().with("honey_level", "5"), 3);
    player->setInventoryItem(40, itemStack(Items::GLASS_BOTTLE, 1));
    sendHandUse(1, hivePos, Direction::North, 0.5f, 0.5f, 0.0f, 56);
    CHECK(propertyValue(world.getBlock(hivePos), PropertyKind::HoneyLevel, 0) == 0);
    CHECK(session.inventory()[40].is(Items::HONEY_BOTTLE) &&
          session.inventory()[40].count == 1);
    CHECK(player->getInventoryItem(40).is(Items::HONEY_BOTTLE) &&
          player->getInventoryItem(40).count == 1);
    CHECK(session.inventory()[0].is(Items::STICK));

    world.setBlock(hivePos, Blocks::AIR.defaultState(), 3);
    player->setInventoryItem(0, {});
    player->setInventoryItem(40, {});
  }

  // 16. S3D-P0-2 + S3C-P1-36 + S3B-P1-15 + S3D-P1-2:
  // BlockItem placement pipeline (block_state + typed block_entity_data +
  // Jukebox HAS_RECORD + Beehive fire evacuation) and wall hanging sign chaining.
  {
    auto player = session.playerEntity();
    session.setGameMode(1);
    selectHotbar(0);
    player->setInventoryItem(40, {});
    const int useItemOnId = data.packet("play", "serverbound", "use_item_on");
    const int openSignEditorId =
        data.packet("play", "clientbound", "open_sign_editor");
    auto sendUseOn = [&](Pos clickedPos, Direction face, int seq) {
      net::Writer use;
      use.varInt(0);
      use.position(clickedPos);
      use.varInt(static_cast<int>(face));
      use.f32(0.5f);
      use.f32(0.5f);
      use.f32(0.5f);
      use.bool_(false);
      use.bool_(false);
      use.varInt(seq);
      session.receive(net::frame(useItemOnId, use.data));
    };

    // S3D-P0-2: Jukebox placed with block_entity_data.RecordItem sets has_record=true.
    const Pos jukeFloor{6, 63, 6};
    const Pos jukePos{6, 64, 6};
    world.setBlock(jukeFloor, Blocks::STONE.defaultState(), 3);
    world.setBlock(jukePos, Blocks::AIR.defaultState(), 3);
    {
      ItemComponentData jukeComp;
      nbt::Tag beData = nbt::Tag::makeCompound();
      beData.put("id", nbt::Tag::makeString("minecraft:jukebox"));
      beData.put("RecordItem",
                 encodeItemStackNbt(itemStack(Items::MUSIC_DISC_13, 1), true));
      jukeComp.setExtra("minecraft:block_entity_data",
std::move(beData));
      player->setInventoryItem(
          0, withItemComponents(itemStack(Items::JUKEBOX, 1),
                                std::move(jukeComp)));
      sendUseOn(jukeFloor, Direction::Up, 57);
      CHECK(world.getBlock(jukePos).is(Blocks::JUKEBOX));
      CHECK(world.getBlock(jukePos).getView("has_record") == "true");
      auto placedJuke = jukeboxEntityAt(world, jukePos);
      CHECK(placedJuke != nullptr &&
            placedJuke->item.is(Items::MUSIC_DISC_13));
      world.setBlock(jukePos, Blocks::AIR.defaultState(), 3);
    }

    // S3C-P1-36: OP-only block_entity_data is rejected for non-OP and applied for OP.
    {
      const Pos cmdPos{6, 64, 6};
      ItemComponentData cmdComp;
      nbt::Tag beData = nbt::Tag::makeCompound();
      beData.put("id", nbt::Tag::makeString("minecraft:command_block"));
      beData.put("Command", nbt::Tag::makeString("say allowed"));
      cmdComp.setExtra("minecraft:block_entity_data",
std::move(beData));
      const ItemStack cmdItem = withItemComponents(
          itemStack(Items::COMMAND_BLOCK, 1), std::move(cmdComp));

      session.setCommandPermissionLevel(0);
      player->setInventoryItem(0, cmdItem);
      sendUseOn(jukeFloor, Direction::Up, 58);
      auto nonOpCmd = commandBlockEntityAt(world, cmdPos);
      CHECK(nonOpCmd != nullptr && nonOpCmd->command.empty());
      world.setBlock(cmdPos, Blocks::AIR.defaultState(), 3);

      session.setCommandPermissionLevel(2);
      player->setInventoryItem(0, cmdItem);
      sendUseOn(jukeFloor, Direction::Up, 59);
      auto opCmd = commandBlockEntityAt(world, cmdPos);
      CHECK(opCmd != nullptr && opCmd->command == "say allowed");
      world.setBlock(cmdPos, Blocks::AIR.defaultState(), 3);
    }

    // S3B-P1-15: Occupied beehive placed diagonally adjacent to ordinary fire
    // immediately evacuates bees via BeehiveBlockEntity::setChanged.
    {
      const Pos hivePos{6, 64, 6};
      const Pos diagFirePos{7, 65, 7};
      const Pos fireBasePos{7, 64, 7};
      world.setBlock(fireBasePos, Blocks::NETHERRACK.defaultState(), 3);
      world.setBlock(diagFirePos, Blocks::FIRE.defaultState(), 3);
      ItemComponentData hiveComp;
      nbt::Tag beeOcc = nbt::Tag::makeCompound();
      nbt::Tag beeData = nbt::Tag::makeCompound();
      beeData.put("id", nbt::Tag::makeString("minecraft:bee"));
      beeOcc.put("entity_data", std::move(beeData));
      beeOcc.put("ticks_in_hive", nbt::Tag::makeInt(0));
      beeOcc.put("min_ticks_in_hive", nbt::Tag::makeInt(600));
      hiveComp.setExtra("minecraft:bees",
nbt::Tag::makeList(10, {beeOcc}));
      player->setInventoryItem(
          0, withItemComponents(itemStack(Items::BEEHIVE, 1),
                                std::move(hiveComp)));
      const std::size_t beforeEntities = world.entities.size();
      sendUseOn(jukeFloor, Direction::Up, 60);
      auto placedHive = beehiveEntityAt(world, hivePos);
      CHECK(placedHive != nullptr);
      CHECK(placedHive->isEmpty());
      bool sawBee = false;
      for (std::size_t i = beforeEntities; i < world.entities.size(); ++i) {
        if (world.entities[i] && !world.entities[i]->isRemoved() &&
            world.entities[i]->typeName() == "minecraft:bee") {
          sawBee = true;
          world.entities[i]->discard();
        }
      }
      CHECK(sawBee);
      world.setBlock(hivePos, Blocks::AIR.defaultState(), 3);
      world.setBlock(diagFirePos, Blocks::AIR.defaultState(), 3);
      world.setBlock(fireBasePos, Blocks::AIR.defaultState(), 3);
    }

    // S3D-P1-2: Wall hanging sign chaining returns PASS on non-editable side
    // face when holding a hanging sign item, falling through to placement.
    {
      const Pos anchorPos{5, 64, 5};
      const Pos sign1Pos{6, 64, 5};
      const Pos sign2Pos{7, 64, 5};
      const Pos frontAdjPos{6, 64, 4};
      world.setBlock(anchorPos, Blocks::STONE.defaultState(), 3);
      world.setBlock(
          sign1Pos,
          Blocks::OAK_WALL_HANGING_SIGN.defaultState().with("facing", "north"),
          3);
      world.setBlock(sign2Pos, Blocks::AIR.defaultState(), 3);
      world.setBlock(frontAdjPos, Blocks::AIR.defaultState(), 3);
      auto sign1 = signEntityAt(world, sign1Pos);
      CHECK(sign1 != nullptr);

      player->setInventoryItem(0, itemStack(Items::OAK_HANGING_SIGN, 2));
      (void)drainPackets(session);
      sendUseOn(sign1Pos, Direction::East, 61);
      CHECK(world.getBlock(sign2Pos).is(Blocks::OAK_WALL_HANGING_SIGN));
      bool openedSign1Editor = false;
      for (const auto &pkt : drainPackets(session)) {
        if (pkt.id == openSignEditorId) {
          net::Reader r(pkt.payload);
          if (r.position() == sign1Pos)
            openedSign1Editor = true;
        }
      }
      CHECK(!openedSign1Editor);

      // Clicking the editable face (North) does NOT chain; opens sign1 editor instead.
      sign1->playerWhoMayEdit.reset();
      (void)drainPackets(session);
      sendUseOn(sign1Pos, Direction::North, 62);
      CHECK(world.getBlock(frontAdjPos).isAir());
      openedSign1Editor = false;
      for (const auto &pkt : drainPackets(session)) {
        if (pkt.id == openSignEditorId) {
          net::Reader r(pkt.payload);
          if (r.position() == sign1Pos)
            openedSign1Editor = true;
        }
      }
      CHECK(openedSign1Editor);

      world.setBlock(sign2Pos, Blocks::AIR.defaultState(), 3);
      world.setBlock(sign1Pos, Blocks::AIR.defaultState(), 3);
      world.setBlock(anchorPos, Blocks::AIR.defaultState(), 3);
    }
    player->setInventoryItem(0, {});
  }

}
#endif

void testStorageIntegrationHooks() {
  // S3D-P1-6: Bell onProjectileHit enforces proper hit & forwards projectile owner.
  {
    World world;
    loadFloor(world);
    auto player = makePlayer(world, {4.5, 64.0, 6.5});
    const Pos bellPos{4, 64, 4};
    const BlockState floorNorth = Blocks::BELL.defaultState()
                                      .with("attachment", "floor")
                                      .with("facing", "north");
    world.setBlock(bellPos, floorNorth, 3);
    auto bell = bellEntityAt(world, bellPos);
    CHECK(bell != nullptr);

    auto arrow = std::make_shared<Arrow>();
    arrow->setOwner(player.get());
    world.addEntity(arrow);

    const Entity *ringSource = nullptr;
    world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                              const GameEventContext &gctx) {
      if (id == GameEventId::BlockChange)
        ringSource = gctx.sourceEntity;
    };

    world.log.clear();
    BlockHitResult topHit{true, bellPos, Direction::Up, Vec3{4.5, 65.0, 4.5},
                          false};
    Blocks::BELL.onProjectileHit(world, floorNorth, topHit, *arrow);
    CHECK(!bell->shaking);
    CHECK(ringSource == nullptr);
    CHECK(world.log.empty());

    BlockHitResult sideHit{true, bellPos, Direction::South, Vec3{4.5, 64.5, 5.0},
                           false};
    Blocks::BELL.onProjectileHit(world, floorNorth, sideHit, *arrow);
    CHECK(bell->shaking && bell->clickDirection == Direction::South);
    CHECK(ringSource == player.get());
    CHECK(!world.log.empty() && world.log.back().kind == "bell_ring");
    world.observers().gameEventObserver = nullptr;
  }

  // S3D-P1-7: Lectern onAttach resolves deserialized written-book components.
  {
    World world;
    loadFloor(world);
    world.scoreboard().addObjective("pts", "dummy", "Points");
    world.scoreboard().setScore("Scholar", "pts", 99);
    const Pos lecternPos{6, 64, 4};
    const BlockState lecternState =
        Blocks::LECTERN.defaultState().with("has_book", "true");
    world.setBlock(lecternPos, lecternState, 3);

    WrittenBookContent wb;
    wb.title = "Chronicle";
    wb.author = "Scholar";
    wb.resolved = false;
    wb.pages = {""};
    nbt::Tag page0 = nbt::Tag::makeCompound();
    nbt::Tag scoreTag = nbt::Tag::makeCompound();
    scoreTag.put("name", nbt::Tag::makeString("Scholar"));
    scoreTag.put("objective", nbt::Tag::makeString("pts"));
    page0.put("score", std::move(scoreTag));
    wb.rawPageTags = {page0};
    const ItemStack unresolvedBook =
        withItemWrittenBook(itemStack(Items::WRITTEN_BOOK, 1), wb);

    nbt::Tag beTag = nbt::Tag::makeCompound();
    beTag.put("id", nbt::Tag::makeString("minecraft:lectern"));
    beTag.put("x", nbt::Tag::makeInt(lecternPos.x));
    beTag.put("y", nbt::Tag::makeInt(lecternPos.y));
    beTag.put("z", nbt::Tag::makeInt(lecternPos.z));
    beTag.put("Book", encodeItemStackNbt(unresolvedBook, true));
    beTag.put("Page", nbt::Tag::makeInt(0));

    auto loaded = loadBlockEntityFromNbt(beTag, lecternState);
    CHECK(loaded != nullptr);
    world.setBlockEntity(loaded);
    auto lectern = lecternEntityAt(world, lecternPos);
    CHECK(lectern != nullptr && lectern->book.components &&
          lectern->book.components->has(ComponentId::WrittenBookContent));
const auto &resolved = *lectern->book.components->get<ComponentId::WrittenBookContent>();
    CHECK(resolved.resolved);
    CHECK(resolved.pages.size() == 1 && resolved.pages[0] == "99");
  }

  // S3D-P1-8: Hopper rejects music disc with removed minecraft:jukebox_playable
  // and accepts custom registered jukebox songs.
  {
    World world;
    loadFloor(world);
    const Pos jukePos{8, 64, 4};
    const Pos hopperPos{8, 65, 4};
    world.setBlock(jukePos, Blocks::JUKEBOX.defaultState(), 3);
    world.setBlock(hopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    auto jukebox = jukeboxEntityAt(world, jukePos);
    auto hopper = hopperEntityAt(world, hopperPos);
    CHECK(jukebox != nullptr && hopper != nullptr);

    ItemStack stripped = withRemovedItemComponent(
        itemStack(Items::MUSIC_DISC_13, 1), "minecraft:jukebox_playable");
    hopper->setItem(0, stripped);
    for (int i = 0; i < 10; ++i)
      world.tick();
    CHECK(jukebox->item.empty());
    CHECK(!jukebox->isPlaying());
    CHECK(hopper->getItem(0).is(Items::MUSIC_DISC_13));

    registerCustomJukeboxSong({"test:hopper_tune", 10.0f, 7, 77});
    ItemComponentData customComp;
    customComp.setExtra("minecraft:jukebox_playable",
nbt::Tag::makeString("test:hopper_tune"));
    hopper->setItem(
        0, withItemComponents(itemStack(Items::STICK, 1), std::move(customComp)));
    hopper->setChanged(world);
    for (int i = 0; i < 10; ++i)
      world.tick();
    CHECK(jukebox->item.is(Items::STICK));
    CHECK(jukebox->isPlaying());
    CHECK(jukebox->getComparatorOutput() == 7);
    clearCustomJukeboxSongs();
  }
}

} // namespace

int main(int argc, char **argv) {
  testPotionRegistryAndPotions();
  testSpawnEggsAndMobBuckets();
  testCowDyeNameTagShearsAndCarvedPumpkin();
  testBowCrossbowTridentAndArmorSwap();
  testItemUseArithmeticBounds();
  testFilledContainersAndDisplacedArmorDrop();
  testSpecialFoodsAndTotemOfUndying();
  testBlockItemFeedback();
  testEntityItemFeedbackAndBoatGuard();
  testBottleAndJukeboxVibrations();
  testProjectileOwnerResolution();
  testThrowMotion();
  testLaunchSounds();
  testSignApplicatorEditLock();
  testShieldBlockingAndAxeDisable();
  testTridentRiptideLoyaltyAndChanneling();
  testFishingRodAndHook();
  testElytraGlidingAndFireworks();
  testSpyglassAndGoatHorn();
  testBrushArchaeologyAndReset();
  testBundleMechanics();
  testEffectiveItemUseComponents();
  testWaterBucketsAndEntityPlacement();
  testBooksMapsAndLodestoneCompass();
  testStorageIntegrationHooks();
#ifdef TUFF_HAVE_PROTOCOL
  if (argc >= 2 && std::filesystem::exists(argv[1])) {
    testProtocolBlockFallbackSwingAndInventory(argv[1]);
    testProtocol775SessionItems(argv[1]);
  }
#else
  (void)argc;
  (void)argv;
#endif
  std::cout << "All item_behaviors_tests passed!\n";
  return 0;
}
