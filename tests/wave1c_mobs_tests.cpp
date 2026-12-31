#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "wave1c_mobs_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define W1C_CHECK(cond) require((cond), #cond, __LINE__)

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

std::vector<std::shared_ptr<Entity>> findByType(World &world,
                                                std::string_view typeId) {
  std::vector<std::shared_ptr<Entity>> out;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->typeName() == typeId)
      out.push_back(e);
  }
  return out;
}

// ===========================================================================
// 1. Bee (kAge + mobClassFactoryIndex wiring)
// ===========================================================================
void testBeeWiring() {
  World world;
  world.rules.spawnMobs = false;
  loadArea(world, -16, 16, -16, 16);

  W1C_CHECK(isSupportedMobType("minecraft:bee"));
  W1C_CHECK(supportedMobTypeIds().size() >= 82);

  auto mob = createMob(world, "minecraft:bee");
  auto bee = std::dynamic_pointer_cast<Bee>(mob);
  W1C_CHECK(bee != nullptr);
  W1C_CHECK(bee->maxHealth() == 10.0f);
  W1C_CHECK(std::abs(bee->attributeValue(AttributeId::MovementSpeed) - 0.3) <
            1e-6);
  W1C_CHECK(std::abs(bee->attributeValue(AttributeId::FlyingSpeed) - 0.6) <
            1e-6);
  W1C_CHECK(std::abs(bee->attributeValue(AttributeId::AttackDamage) - 2.0) <
            1e-6);

  bee->setPos(0.5, 64.0, 0.5);
  bee->setHasNectar(true);
  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*bee, err);
  W1C_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  auto b2 = std::dynamic_pointer_cast<Bee>(decoded.entity);
  W1C_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && b2 != nullptr);
  W1C_CHECK(b2->hasNectar());
}

// ===========================================================================
// 2. Allay
// ===========================================================================
void testAllayDelivery() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
  auto allay = std::dynamic_pointer_cast<Allay>(createMob(world, "minecraft:allay"));
  allay->setPos({0.5, 65.0, 0.5});
  world.addEntity(allay);
  auto player = std::make_shared<ServerPlayer>(world);
  player->setPos(1.5, 64.0, 0.5);
  world.addEntity(player);
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::APPLE, 1));
  W1C_CHECK(allay->interact(world, *player));
  allay->setInventorySlot(ItemStack(Items::APPLE, 32));
  // The 20-tick behavior runs through start+20, times out at GT 22,
  // and starts again at GT 23. The last apple leaves at GT 33.
  for (int i = 1; i <= 33; ++i) {
    world.setGameTime(i);
    allay->customServerAiStep(world);
    W1C_CHECK(allay->inventorySlot().count == 32 - i + (i >= 22));
    W1C_CHECK(!allay->canPickUpLootNow());
    W1C_CHECK(allay->brain().getMemoryAs<int>(
                  MemoryModuleType::ItemPickupCooldownTicks) ==
              (i == 1 ? 60 : i == 22 ? 58 : 59));
  }
  const auto items = findByType(world, "minecraft:item");
  W1C_CHECK(items.size() == 32);
  for (const auto &e : items) {
    auto *item = dynamic_cast<ItemEntity *>(e.get());
    W1C_CHECK(item && item->item.count == 1 && item->pickupDelay == 10);
    W1C_CHECK(item->thrower == allay->uuid);
  }
  for (int i = 34; i <= 92; ++i) {
    world.setGameTime(i);
    allay->customServerAiStep(world);
  }
  W1C_CHECK(!allay->canPickUpLootNow());
  world.setGameTime(93);
  allay->customServerAiStep(world);
  W1C_CHECK(allay->canPickUpLootNow());
}

void testAllayPotionMatching() {
  World world;
  world.rules.mobGriefing = true;
  auto allay = std::dynamic_pointer_cast<Allay>(createMob(world, "minecraft:allay"));
  W1C_CHECK(allay && allay->inventorySlot().empty());
  const auto bottle = [](const PotionContentsData &contents, bool named = false) {
    ItemComponentData patch;
    patch.set<ComponentId::PotionContents>(contents);
    if (named)
      patch.setCustomName("sample");
    return withItemComponents(ItemStack(Items::POTION, 1), std::move(patch));
  };
  const auto accepts = [&](const ItemStack &sample, const ItemStack &candidate) {
    allay->setItemSlot(EquipmentSlot::MainHand, sample);
    return allay->wantsToPickUp(world, candidate);
  };
  PotionContentsData water;
  water.potionId = "minecraft:water";
  const auto plain = bottle(water);
  W1C_CHECK(accepts(plain, bottle(water, true)));
  W1C_CHECK(!accepts(plain, ItemStack(Items::APPLE, 1)));
  auto changed = water;
  changed.potionId = "minecraft:awkward";
  W1C_CHECK(!accepts(plain, bottle(changed)));
  changed = water;
  changed.customColor = 0x123456;
  W1C_CHECK(!accepts(plain, bottle(changed)));
  W1C_CHECK(!accepts(bottle(changed), plain));
  changed = water;
  changed.customName = "sample";
  W1C_CHECK(!accepts(plain, bottle(changed)));

  auto mix = water;
  mix.customEffects.emplace_back(MobEffectId::Speed, 100, 1);
  mix.customEffects.emplace_back(MobEffectId::Poison, 50);
  const auto sample = bottle(mix);
  W1C_CHECK(!accepts(plain, sample));
  W1C_CHECK(accepts(sample, bottle(mix)));
  changed = mix;
  std::swap(changed.customEffects[0], changed.customEffects[1]);
  W1C_CHECK(!accepts(sample, bottle(changed)));
  changed = mix;
  changed.customEffects.pop_back();
  W1C_CHECK(!accepts(sample, bottle(changed)));
  const auto checkEffect = [&](auto mutate) {
    auto other = mix;
    mutate(other.customEffects.back());
    W1C_CHECK(!accepts(sample, bottle(other)));
  };
  checkEffect([](auto &e) { e.effect = MobEffectId::Speed; });
  checkEffect([](auto &e) { ++e.duration; });
  checkEffect([](auto &e) { ++e.amplifier; });
  checkEffect([](auto &e) { e.ambient = true; });
  checkEffect([](auto &e) { e.visible = false; });
  checkEffect([](auto &e) { e.showIcon = false; });
  changed = mix;
  changed.customEffects[0].hiddenEffect =
      std::make_unique<MobEffectInstance>(MobEffectId::Speed, 200);
  W1C_CHECK(accepts(sample, bottle(changed)));

  const ItemStack defaultBottle(Items::POTION, 1);
  ItemComponentData removed;
  removed.markRemoved(ComponentId::PotionContents);
  const auto stripped = withItemComponents(defaultBottle, std::move(removed));
  W1C_CHECK(accepts(defaultBottle, bottle(PotionContentsData{})));
  W1C_CHECK(!accepts(defaultBottle, stripped));
  W1C_CHECK(accepts(stripped, stripped));
  ItemComponentData added;
  added.set<ComponentId::PotionContents>(PotionContentsData{});
  const ItemStack apple(Items::APPLE, 1);
  W1C_CHECK(!accepts(apple, withItemComponents(apple, std::move(added))));
}

void testAllayPickupBoundary() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), 0, 15, 63, 0, 15);
  const Pos note{8, 64, 8};
  world.setBlock(note, Blocks::NOTE_BLOCK.defaultState());
  auto allay = std::dynamic_pointer_cast<Allay>(createMob(world, "minecraft:allay"));
  allay->setPos({8.5, 65.5, 8.5});
  world.addEntity(allay);
  allay->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::APPLE, 1));
  allay->setInventorySlot(ItemStack(Items::APPLE, 32));
  allay->hearNoteblock(world, note);
  for (int i = 1; i <= 91; ++i)
    world.tick();
  W1C_CHECK(allay->inventorySlot().empty());
  for (auto &item : findByType(world, "minecraft:item"))
    item->discard();
  auto refill = std::make_shared<ItemEntity>(
      world, allay->position, ItemStack(Items::APPLE, 5));
  refill->setDeltaMovement({});
  refill->pickupDelay = 0;
  world.addEntity(refill);
  world.tick();
  W1C_CHECK(allay->inventorySlot().empty() && !refill->isRemoved());
  world.tick();
  W1C_CHECK(allay->inventorySlot().count == 5 && refill->isRemoved());
  world.tick();
  W1C_CHECK(allay->inventorySlot().count == 4);
}

void testAllay() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  world.rules.mobGriefing = true;
  fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

  auto mob = createMob(world, "minecraft:allay");
  auto allay = std::dynamic_pointer_cast<Allay>(mob);
  W1C_CHECK(allay != nullptr);
  W1C_CHECK(allay->maxHealth() == 20.0f);
  W1C_CHECK(std::abs(allay->attributeValue(AttributeId::MovementSpeed) - 0.1) <
            1e-6);
  W1C_CHECK(std::abs(allay->attributeValue(AttributeId::FlyingSpeed) - 0.1) <
            1e-6);
  W1C_CHECK(!allay->removeWhenFarAway(10000.0));

  allay->setPos(0.5, 65.0, 0.5);
  allay->setHealth(12.0f);
  world.addEntity(allay);

  // Interact gives item & sets liked player; liked player cannot hurt Allay.
  auto player = std::make_shared<ServerPlayer>(world);
  player->creative = false;
  player->setPos(2.5, 64.0, 0.5);
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::APPLE, 2));
  world.addEntity(player);

  W1C_CHECK(allay->interact(world, *player));
  W1C_CHECK(allay->getItemBySlot(EquipmentSlot::MainHand).is(Items::APPLE));
  W1C_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).count == 1);
  W1C_CHECK(!allay->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      5.0f));
  W1C_CHECK(allay->health() == 12.0f);

  // NoteBlockPlay vibration links allay to noteblock + item pickup & delivery.
  world.setBlock(Pos{4, 64, 0}, Blocks::NOTE_BLOCK.defaultState(), 3);
  world.gameEvent(GameEventId::NoteBlockPlay, Vec3{4.5, 64.5, 0.5},
                  GameEventContext{});
  for (int i = 0; i < 12; ++i)
    world.tick();
  W1C_CHECK(allay->brain().hasMemoryValue(MemoryModuleType::LikedNoteblockPosition));
  W1C_CHECK(allay->health() >= 13.0f); // Passive regen (+1 HP / 10t)

  // Drop matching apple right next to allay -> picks up and throws near
  // noteblock (within 9 sqr blocks).
  auto droppedApple = std::make_shared<ItemEntity>(
      world, Vec3{allay->position.x, allay->position.y, allay->position.z},
      ItemStack(Items::APPLE, 3));
  droppedApple->pickupDelay = 0;
  world.addEntity(droppedApple);

  allay->setPos(4.5, 65.5, 0.5);
  bool threwAtNoteblock = false;
  for (int i = 0; i < 6; ++i) {
    world.tick();
    if (allay->inventorySlot().empty() &&
        !findByType(world, "minecraft:item").empty()) {
      threwAtNoteblock = true;
      break;
    }
  }
  W1C_CHECK(threwAtNoteblock);

  // Jukebox dancing + Amethyst Shard duplication + 6000t cooldown.
  const Pos jukeboxPos{0, 64, 3};
  world.setBlock(jukeboxPos, Blocks::JUKEBOX.defaultState(), 3);
  allay->setJukeboxPlaying(jukeboxPos, true);
  W1C_CHECK(allay->isDancing());
  W1C_CHECK(allay->canDuplicate());

  player->setItemSlot(EquipmentSlot::MainHand,
                      ItemStack(Items::AMETHYST_SHARD, 1));
  W1C_CHECK(allay->interact(world, *player));
  W1C_CHECK(!allay->canDuplicate());
  W1C_CHECK(allay->duplicationCooldown() == Allay::kDuplicationCooldownTicks);
  W1C_CHECK(findByType(world, "minecraft:allay").size() == 2);

  // NBT round-trip (`Inventory` + `listener` + `DuplicationCooldown`).
  allay->setInventorySlot(ItemStack(Items::APPLE, 5));
  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*allay, err);
  W1C_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  auto a2 = std::dynamic_pointer_cast<Allay>(decoded.entity);
  W1C_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && a2 != nullptr);
  W1C_CHECK(a2->inventorySlot().is(Items::APPLE) &&
            a2->inventorySlot().count == 5);
  W1C_CHECK(a2->duplicationCooldown() == Allay::kDuplicationCooldownTicks);
  W1C_CHECK(!a2->canDuplicate());
}

// ===========================================================================
// 3. Sniffer
// ===========================================================================
void testSniffer() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -16, 16, 63, -16, 16);

  auto mob = createMob(world, "minecraft:sniffer");
  auto sniffer = std::dynamic_pointer_cast<Sniffer>(mob);
  W1C_CHECK(sniffer != nullptr);
  W1C_CHECK(sniffer->maxHealth() == 14.0f);
  W1C_CHECK(std::abs(sniffer->attributeValue(AttributeId::MovementSpeed) -
                     0.1) < 1e-6);
  W1C_CHECK(!sniffer->removeWhenFarAway(10000.0));
  W1C_CHECK(sniffer->isFood(ItemStack(Items::TORCHFLOWER_SEEDS, 1)));

  sniffer->setPos(0.5, 64.0, 0.5);
  sniffer->onGround = true;
  world.addEntity(sniffer);

  // Digging via Brain SnifferDigging memory enters State::Digging and drops ancient seeds at +120 ticks.
  W1C_CHECK(sniffer->canDig(world));
  sniffer->brain().setMemory(MemoryModuleType::SnifferDigging, true);
  bool sawDiggingState = false;
  bool droppedAncientSeed = false;
  for (int i = 0; i < 135; ++i) {
    world.tick();
    if (sniffer->state() == Sniffer::State::Digging) {
      sawDiggingState = true;
    }
    for (const auto &e : findByType(world, "minecraft:item")) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
        if (ie->item.is(Items::TORCHFLOWER_SEEDS) ||
            ie->item.is(Items::PITCHER_POD)) {
          droppedAncientSeed = true;
          break;
        }
      }
    }
    if (droppedAncientSeed)
      break;
  }
  W1C_CHECK(sawDiggingState);
  W1C_CHECK(droppedAncientSeed);
  for (auto &e : findByType(world, "minecraft:item"))
    e->discard();

  // Explored positions capped at 20 and persisted in NBT.
  for (int i = 0; i < 25; ++i)
    sniffer->storeExploredPosition(Pos{i, 63, 0});
  W1C_CHECK(sniffer->exploredPositions().size() ==
            Sniffer::kMaxExploredPositions);
  W1C_CHECK(!sniffer->canDigAt(world, Pos{24, 63, 0}));

  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*sniffer, err);
  W1C_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  auto s2 = std::dynamic_pointer_cast<Sniffer>(decoded.entity);
  W1C_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && s2 != nullptr);
  W1C_CHECK(s2->exploredPositions().size() == Sniffer::kMaxExploredPositions);
  W1C_CHECK(s2->exploredPositions().front() == (Pos{24, 63, 0}));

  // Breeding Sniffers drops SNIFFER_EGG.
  auto mate = std::make_shared<Sniffer>();
  mate->setPos(2.5, 64.0, 0.5);
  mate->onGround = true;
  sniffer->transitionTo(Sniffer::State::Idling);
  sniffer->setInLove(world);
  mate->setInLove(world);
  W1C_CHECK(sniffer->canMate(*mate));
  sniffer->spawnChildFromBreeding(world, *mate);
  bool sawEgg = false;
  for (const auto &e : findByType(world, "minecraft:item")) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
      if (ie->item.is(Items::SNIFFER_EGG))
        sawEgg = true;
    }
  }
  W1C_CHECK(sawEgg);
}

// ===========================================================================
// 4. Tadpole
// ===========================================================================
void testTadpole() {
  World world;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);
  world.setBlock(Pos{0, 64, 0}, Blocks::WATER.defaultState(), 3);

  auto mob = createMob(world, "minecraft:tadpole");
  auto tadpole = std::dynamic_pointer_cast<Tadpole>(mob);
  W1C_CHECK(tadpole != nullptr);
  W1C_CHECK(tadpole->maxHealth() == 6.0f);
  W1C_CHECK(std::abs(tadpole->attributeValue(AttributeId::MovementSpeed) -
                     1.0) < 1e-6);
  W1C_CHECK(tadpole->canBreatheUnderwater());

  // Biome frog variants.
  W1C_CHECK(Tadpole::determineFrogVariantForBiome("minecraft:snowy_plains") ==
            "minecraft:cold");
  W1C_CHECK(Tadpole::determineFrogVariantForBiome("minecraft:desert") ==
            "minecraft:warm");
  W1C_CHECK(Tadpole::determineFrogVariantForBiome("minecraft:plains") ==
            "minecraft:temperate");

  tadpole->setPos(0.5, 64.0, 0.5);
  world.addEntity(tadpole);

  // Feeding slime_ball speeds up age by 10% of remaining time.
  auto player = std::make_shared<ServerPlayer>(world);
  player->creative = false;
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::SLIME_BALL, 1));
  world.addEntity(player);
  W1C_CHECK(tadpole->interact(world, *player));
  W1C_CHECK(tadpole->tadpoleAge() > 0);
  W1C_CHECK(tadpole->tadpoleAge() < Tadpole::kTicksToBeFrog);

  // NBT round-trip (`Age` & `AgeLocked`).
  tadpole->setAgeLocked(true);
  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*tadpole, err);
  W1C_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  auto t2 = std::dynamic_pointer_cast<Tadpole>(decoded.entity);
  W1C_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && t2 != nullptr);
  W1C_CHECK(t2->isAgeLocked());
  W1C_CHECK(t2->tadpoleAge() == tadpole->tadpoleAge());

  // Aging to 24000 transforms Tadpole into Frog.
  tadpole->setAgeLocked(false);
  tadpole->setTadpoleAge(&world, Tadpole::kTicksToBeFrog - 2);
  world.tick();
  world.tick();
  W1C_CHECK(tadpole->isRemoved());
  W1C_CHECK(findByType(world, "minecraft:frog").size() == 1);

  // Water bucket pickup yields TADPOLE_BUCKET & removes tadpole.
  auto bucketTadpole = std::make_shared<Tadpole>();
  bucketTadpole->setPos(2.5, 64.0, 0.5);
  world.addEntity(bucketTadpole);
  player->setItemSlot(EquipmentSlot::MainHand,
                      ItemStack(Items::WATER_BUCKET, 1));
  W1C_CHECK(bucketTadpole->interact(world, *player));
  W1C_CHECK(bucketTadpole->isRemoved());
  W1C_CHECK(
      player->getItemBySlot(EquipmentSlot::MainHand).is(Items::TADPOLE_BUCKET));
}

// ===========================================================================
// 5. Mule & SkeletonHorse
// ===========================================================================
void testMuleAndSkeletonHorse() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -24, 24, 63, -24, 24);

  // Mule: 53 HP, 0.175 speed, cannot mate, tame + chest + saddle + 15-slot NBT.
  auto mule = std::dynamic_pointer_cast<Mule>(createMob(world, "minecraft:mule"));
  auto mule2 = std::dynamic_pointer_cast<Mule>(createMob(world, "minecraft:mule"));
  W1C_CHECK(mule != nullptr && mule2 != nullptr);
  W1C_CHECK(mule->maxHealth() == 53.0f);
  W1C_CHECK(std::abs(mule->attributeValue(AttributeId::MovementSpeed) -
                     0.175) < 1e-6);
  mule->setInLove(world);
  mule2->setInLove(world);
  W1C_CHECK(!mule->canMate(*mule2));

  auto player = std::make_shared<ServerPlayer>(world);
  player->creative = false;
  player->setPos(0.5, 64.0, 0.5);
  world.addEntity(player);

  mule->setPos(1.5, 64.0, 0.5);
  mule->tameWithName(*player);
  W1C_CHECK(mule->isTamed());
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::CHEST, 1));
  W1C_CHECK(mule->interact(world, *player));
  W1C_CHECK(mule->hasChest());
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::SADDLE, 1));
  W1C_CHECK(mule->interact(world, *player));
  W1C_CHECK(mule->isSaddled());
  mule->chestInventory()[3] = ItemStack(Items::DIAMOND, 4);

  std::string err;
  const nbt::Tag muleTag = entity_codec::encodeEntityNbt(*mule, err);
  W1C_CHECK(err.empty());
  auto decodedMule = entity_codec::decodeEntityNbt(world, muleTag);
  auto m2 = std::dynamic_pointer_cast<Mule>(decodedMule.entity);
  W1C_CHECK(decodedMule.status == entity_codec::DecodeStatus::Ok &&
            m2 != nullptr);
  W1C_CHECK(m2->isTamed() && m2->hasChest() && m2->isSaddled());
  W1C_CHECK(m2->chestInventory()[3].is(Items::DIAMOND) &&
            m2->chestInventory()[3].count == 4);

  // SkeletonHorse: 15 HP, 0.2 speed, undead, underwater, 18000t despawn & trap trigger.
  auto skHorse = std::dynamic_pointer_cast<SkeletonHorse>(
      createMob(world, "minecraft:skeleton_horse"));
  W1C_CHECK(skHorse != nullptr);
  W1C_CHECK(skHorse->maxHealth() == 15.0f);
  W1C_CHECK(std::abs(skHorse->attributeValue(AttributeId::MovementSpeed) -
                     0.2) < 1e-6);
  W1C_CHECK(skHorse->isInvertedHealAndHarm());
  W1C_CHECK(skHorse->canBreatheUnderwater());

  // Untriggered trap horse discards at 18000 ticks.
  auto expiringTrap = std::make_shared<SkeletonHorse>();
  expiringTrap->setPos(20.5, 64.0, 20.5);
  expiringTrap->setTrap(true);
  expiringTrap->setTrapTime(SkeletonHorse::kTrapMaxLifeTicks);
  world.addEntity(expiringTrap);
  world.tick();
  W1C_CHECK(expiringTrap->isRemoved());

  // Trap NBT round-trip.
  skHorse->setPos(0.5, 64.0, 4.5);
  skHorse->onGround = true;
  skHorse->setTrap(true);
  skHorse->setTrapTime(42);
  const nbt::Tag skTag = entity_codec::encodeEntityNbt(*skHorse, err);
  W1C_CHECK(err.empty());
  auto decodedSk = entity_codec::decodeEntityNbt(world, skTag);
  auto sh2 = std::dynamic_pointer_cast<SkeletonHorse>(decodedSk.entity);
  W1C_CHECK(decodedSk.status == entity_codec::DecodeStatus::Ok &&
            sh2 != nullptr);
  W1C_CHECK(sh2->isTrap() && sh2->trapTime() == 42);

  // Player within 10 blocks triggers SkeletonTrap -> lightning + 4 horses + riders.
  world.addEntity(skHorse);
  world.tick();
  W1C_CHECK(!skHorse->isTrap());
  W1C_CHECK(skHorse->isTamed());
  W1C_CHECK(findByType(world, "minecraft:lightning_bolt").size() == 1);
  W1C_CHECK(findByType(world, "minecraft:skeleton_horse").size() == 4);
  W1C_CHECK(findByType(world, "minecraft:skeleton").size() == 4);
}

// ===========================================================================
// 6. HappyGhast
// ===========================================================================
void testHappyGhast() {
  World world;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  auto mob = createMob(world, "minecraft:happy_ghast");
  auto hg = std::dynamic_pointer_cast<HappyGhast>(mob);
  W1C_CHECK(hg != nullptr);
  W1C_CHECK(hg->maxHealth() == 20.0f);
  W1C_CHECK(std::abs(hg->attributeValue(AttributeId::MovementSpeed) - 0.05) <
            1e-6);
  W1C_CHECK(std::abs(hg->attributeValue(AttributeId::FlyingSpeed) - 0.05) <
            1e-6);

  // Baby Ghastling scale + Snowball speedup.
  hg->setPos(0.5, 66.0, 0.5);
  hg->setAge(-24000);
  W1C_CHECK(hg->isBaby());
  W1C_CHECK(std::abs(hg->dimensions().width - 4.0f * HappyGhast::kBabyScale) <
            1e-3f);
  auto player = std::make_shared<ServerPlayer>(world);
  player->creative = false;
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::SNOWBALL, 1));
  world.addEntity(player);
  W1C_CHECK(hg->interact(world, *player));
  W1C_CHECK(hg->getAge() > -24000);

  // Adult harness equip + up to 4 passengers.
  hg->setAge(0);
  player->setItemSlot(EquipmentSlot::MainHand,
                      ItemStack(Items::WHITE_HARNESS, 1));
  W1C_CHECK(hg->interact(world, *player));
  W1C_CHECK(hg->isHarnessed());

  std::vector<std::shared_ptr<ServerPlayer>> riders;
  world.addEntity(hg);
  for (int i = 0; i < 4; ++i) {
    auto r = std::make_shared<ServerPlayer>(world, Vec3{},
                                            "Rider" + std::to_string(i));
    world.addEntity(r);
    W1C_CHECK(r->startRiding(*hg));
    riders.push_back(std::move(r));
  }
  auto fifth = std::make_shared<ServerPlayer>(world, Vec3{}, "Fifth");
  world.addEntity(fifth);
  W1C_CHECK(!fifth->startRiding(*hg));
  for (auto &r : riders)
    r->stopRiding();

  // Player standing on top activates still_timeout (platform freeze).
  player->setPos(0.5, hg->boundingBox().maxY + 0.1, 0.5);
  world.tick();
  W1C_CHECK(hg->staysStill());
  W1C_CHECK(hg->isOnStillTimeout());

  // Rain fast-heals every 20 ticks.
  hg->setHealth(15.0f);
  world.weather().raining = true;
  world.weather().rainLevel = 1.0f;
  for (int i = 0; i < 20; ++i)
    world.tick();
  W1C_CHECK(hg->health() >= 16.0f);

  std::string err;
  const nbt::Tag tag = entity_codec::encodeEntityNbt(*hg, err);
  W1C_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  auto h2 = std::dynamic_pointer_cast<HappyGhast>(decoded.entity);
  W1C_CHECK(decoded.status == entity_codec::DecodeStatus::Ok && h2 != nullptr);
  W1C_CHECK(h2->isHarnessed());
}

// ===========================================================================
// 7. CamelHusk & 8. ZombieNautilus
// ===========================================================================
void testCamelHuskAndZombieNautilus() {
  World world;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::SANDSTONE.defaultState(), -16, 16, 63, -16, 16);

  // CamelHusk
  auto ch = std::dynamic_pointer_cast<CamelHusk>(
      createMob(world, "minecraft:camel_husk"));
  W1C_CHECK(ch != nullptr);
  W1C_CHECK(ch->maxHealth() == 32.0f);
  W1C_CHECK(std::abs(ch->attributeValue(AttributeId::MovementSpeed) - 0.09) <
            1e-6);
  W1C_CHECK(ch->isInvertedHealAndHarm());
  W1C_CHECK(!ch->isBaby());
  W1C_CHECK(!ch->canFallInLove());
  W1C_CHECK(!ch->canMate(*ch));
  W1C_CHECK(ch->removeWhenFarAway(10000.0));
  W1C_CHECK(ch->chargeSpeedModifier() == 4.0f);
  W1C_CHECK(ch->isFood(ItemStack(Items::RABBIT_FOOT, 1)));

  ch->setPos(0.5, 64.0, 0.5);
  ch->onGround = true;
  world.addEntity(ch);

  // Mob rider makes CamelHusk mob-controlled and non-leashable.
  auto huskRider = std::dynamic_pointer_cast<Mob>(createMob(world, "minecraft:husk"));
  W1C_CHECK(huskRider != nullptr);
  world.addEntity(huskRider);
  W1C_CHECK(huskRider->startRiding(*ch, true, false));
  W1C_CHECK(ch->isMobControlled());
  W1C_CHECK(!ch->canBeLeashed());
  auto passenger2 = std::make_shared<ServerPlayer>(world);
  world.addEntity(passenger2);
  W1C_CHECK(passenger2->startRiding(*ch));
  huskRider->stopRiding();
  passenger2->stopRiding();

  // Sit/stand + Dash + LastPoseTick NBT (advance 2 ticks so gameTime > 0 and gravity settles onGround).
  world.tick();
  world.tick();
  ch->sitDown(world);
  W1C_CHECK(ch->isCamelSitting());
  ch->standUp(world);
  W1C_CHECK(!ch->isCamelSitting());
  ch->setItemSlot(EquipmentSlot::Saddle, ItemStack(Items::SADDLE, 1));
  W1C_CHECK(ch->isSaddled());
  W1C_CHECK(ch->dashCooldown() == 0);
  W1C_CHECK(ch->onGround);
  ch->executeDashJump(1.0f);
  W1C_CHECK(ch->isDashing());
  W1C_CHECK(ch->dashCooldown() == CamelHusk::kDashCooldownTicks);

  ch->sitDown(world);
  std::string err;
  const nbt::Tag chTag = entity_codec::encodeEntityNbt(*ch, err);
  W1C_CHECK(err.empty());
  auto decodedCh = entity_codec::decodeEntityNbt(world, chTag);
  auto ch2 = std::dynamic_pointer_cast<CamelHusk>(decodedCh.entity);
  W1C_CHECK(decodedCh.status == entity_codec::DecodeStatus::Ok &&
            ch2 != nullptr);
  W1C_CHECK(ch2->isCamelSitting());

  // ZombieNautilus
  auto zn = std::dynamic_pointer_cast<ZombieNautilus>(
      createMob(world, "minecraft:zombie_nautilus"));
  W1C_CHECK(zn != nullptr);
  W1C_CHECK(zn->maxHealth() == 15.0f);
  W1C_CHECK(std::abs(zn->attributeValue(AttributeId::MovementSpeed) - 1.1) <
            1e-6);
  W1C_CHECK(zn->canBreatheUnderwater());
  W1C_CHECK(zn->isInvertedHealAndHarm());
  W1C_CHECK(!zn->isBaby());
  W1C_CHECK(!zn->canBeAffected(MobEffectId::Poison));

  world.setBlock(Pos{5, 64, 5}, Blocks::WATER.defaultState(), 3);
  zn->setPos(5.5, 64.0, 5.5);
  zn->setTamed(true);
  zn->setItemSlot(EquipmentSlot::Saddle, ItemStack(Items::SADDLE, 1));
  zn->setItemSlot(EquipmentSlot::Body,
                  ItemStack(Items::GOLDEN_NAUTILUS_ARMOR, 1));
  zn->setVariant("minecraft:warm");
  world.addEntity(zn);

  auto znRider = std::make_shared<ServerPlayer>(world);
  world.addEntity(znRider);
  W1C_CHECK(znRider->startRiding(*zn));
  world.tick();
  W1C_CHECK(znRider->hasEffect(MobEffectId::BreathOfTheNautilus));
  zn->executeRidersJump(1.0f, *znRider);
  W1C_CHECK(zn->isDashing());
  W1C_CHECK(zn->dashCooldown() == AbstractNautilus::kDashCooldownTicks);

  znRider->stopRiding();
  const nbt::Tag znTag = entity_codec::encodeEntityNbt(*zn, err);
  W1C_CHECK(err.empty());
  auto decodedZn = entity_codec::decodeEntityNbt(world, znTag);
  auto zn2 = std::dynamic_pointer_cast<ZombieNautilus>(decodedZn.entity);
  W1C_CHECK(decodedZn.status == entity_codec::DecodeStatus::Ok &&
            zn2 != nullptr);
  W1C_CHECK(zn2->isTamed() && zn2->isSaddled());
  W1C_CHECK(zn2->variant() == "minecraft:warm");
  W1C_CHECK(zn2->getItemBySlot(EquipmentSlot::Body)
                .is(Items::GOLDEN_NAUTILUS_ARMOR));
}

} // namespace

int main() {
  testBeeWiring();
  testAllayDelivery();
  testAllayPotionMatching();
  testAllayPickupBoundary();
  testAllay();
  testSniffer();
  testTadpole();
  testMuleAndSkeletonHorse();
  testHappyGhast();
  testCamelHuskAndZombieNautilus();
  std::cout << "wave1c_mobs_tests: all tests passed!\n";
  return 0;
}
