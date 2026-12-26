#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace tuff;

void checkImpl(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "todo_copper_golem_tests failed at line %d: %s\n",
                 line, expr);
    std::abort();
  }
}

#define CG_CHECK(cond) checkImpl((cond), #cond, __LINE__)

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
                                          bool creative = false) {
  auto p = std::make_shared<ServerPlayer>(world, pos, "Tester");
  p->creative = creative;
  p->spectator = false;
  p->onGround = true;
  world.addEntity(p);
  return p;
}

struct EventRecorder {
  World &world;
  std::vector<std::string> sounds;
  std::vector<LevelEventBroadcast> levelEvents;
  std::vector<GameEventId> gameEvents;

  explicit EventRecorder(World &w) : world(w) {
    world.observers().soundObserver = [this](const SoundBroadcast &s) {
      sounds.emplace_back(s.soundId);
    };
    world.observers().soundEntityObserver =
        [this](const EntitySoundBroadcast &s) {
          sounds.emplace_back(s.soundId);
        };
    world.observers().levelEventObserver =
        [this](const LevelEventBroadcast &e) { levelEvents.push_back(e); };
    world.observers().gameEventObserver =
        [this](GameEventId id, Vec3, const GameEventContext &) {
          gameEvents.push_back(id);
        };
  }

  ~EventRecorder() {
    world.observers().soundObserver = nullptr;
    world.observers().soundEntityObserver = nullptr;
    world.observers().levelEventObserver = nullptr;
    world.observers().gameEventObserver = nullptr;
  }

  bool hasSound(std::string_view id) const {
    for (const auto &s : sounds) {
      if (s == id)
        return true;
    }
    return false;
  }

  bool hasLevelEvent(int type, Pos pos) const {
    for (const auto &e : levelEvents) {
      if (e.type == type && e.pos == pos)
        return true;
    }
    return false;
  }

  bool hasGameEvent(GameEventId id) const {
    for (GameEventId e : gameEvents) {
      if (e == id)
        return true;
    }
    return false;
  }
};

void testRegistrationAttributesSummonAndSpawnEgg() {
  const EntityType *type = entityType("minecraft:copper_golem");
  CG_CHECK(type != nullptr);
  CG_CHECK(type->protocolId == 28);
  CG_CHECK(type->category == MobCategory::Misc);
  CG_CHECK(type->allowedInPeaceful);
  CG_CHECK(std::abs(type->width - 0.49f) < 1e-4f);
  CG_CHECK(std::abs(type->height - 0.98f) < 1e-4f);
  CG_CHECK(std::abs(type->eyeHeight - 0.8125f) < 1e-4f);

  CG_CHECK(isSupportedMobType("minecraft:copper_golem"));
  CG_CHECK(canCreateEntityById("minecraft:copper_golem"));

  World world;
  world.setSeed(101);
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  auto mob = createMob(world, "minecraft:copper_golem");
  auto *golem = dynamic_cast<CopperGolem *>(mob.get());
  CG_CHECK(golem != nullptr);
  CG_CHECK(std::abs(golem->maxHealth() - 12.0f) < 1e-5f);
  CG_CHECK(std::abs(golem->attributeValue(AttributeId::MovementSpeed) - 0.2) <
           1e-6);
  CG_CHECK(std::abs(golem->attributeValue(AttributeId::StepHeight) - 1.0) <
           1e-6);
  CG_CHECK(golem->persistenceRequired);
  CG_CHECK(!golem->removeWhenFarAway(10000.0));
  CG_CHECK(golem->getAmbientSoundInterval() == 120);
  CG_CHECK(golem->weatherState() == CopperWeatherState::Unaffected);
  CG_CHECK(golem->state() == CopperGolemState::Idle);
  CG_CHECK(golem->nextWeatheringTick() == CopperGolem::kUnsetWeatheringTick);

  // /summon minecraft:copper_golem
  command::Dispatcher dispatcher;
  command::registerSummonCommand(dispatcher);
  command::Source src;
  src.permissionLevel = 2;
  src.world = &world;
  src.position = {0.5, 64.0, 0.5};
  command::Context ctx;
  const std::size_t beforeSummon = world.entities.size();
  const int sumRes =
      dispatcher.run("summon minecraft:copper_golem 2.5 64 2.5", src, ctx);
  CG_CHECK(sumRes == 1);
  CG_CHECK(world.entities.size() == beforeSummon + 1);
  auto *summoned =
      dynamic_cast<CopperGolem *>(world.entities.back().get());
  CG_CHECK(summoned != nullptr);
  CG_CHECK(std::abs(summoned->position.x - 2.5) < 1e-6);
  CG_CHECK(std::abs(summoned->position.y - 64.0) < 1e-6);
  CG_CHECK(std::abs(summoned->position.z - 2.5) < 1e-6);

  // Copper Golem spawn egg
  ItemStack egg = itemStack("minecraft:copper_golem_spawn_egg", 1);
  CG_CHECK(!egg.empty());
  ItemUseOnParams useParams;
  useParams.clickedPos = Pos{5, 63, 5};
  useParams.clickedFace = Direction::Up;
  useParams.horizontalFacing = Direction::North;
  const std::size_t beforeEgg = world.entities.size();
  const ItemUseResult eggRes = useItemOnBlock(world, egg, useParams);
  CG_CHECK(eggRes.consumesAction());
  CG_CHECK(egg.empty());
  CG_CHECK(world.entities.size() == beforeEgg + 1);
  CG_CHECK(dynamic_cast<CopperGolem *>(world.entities.back().get()) != nullptr);
}

void testNbtRoundTripAndCodec() {
  World world;
  world.setSeed(202);
  loadArea(world, -8, 8, -8, 8);

  auto raw = createEntityById(world, "minecraft:copper_golem", {1.5, 64.0, 1.5});
  auto *golem = dynamic_cast<CopperGolem *>(raw.get());
  CG_CHECK(golem != nullptr);

  golem->setWeatherState(CopperWeatherState::Weathered);
  golem->setNextWeatheringTick(CopperGolem::kWaxedWeatheringTick);
  golem->setCustomName(std::string("Rusty"));
  golem->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:apple", 7));
  golem->setItemSlot(CopperGolem::kEquipmentSlotAntenna,
                     itemStack("minecraft:poppy", 1));
  CG_CHECK(golem->readyForShearing());

  std::string err;
  const nbt::Tag saved = entity_codec::encodeEntityNbt(*golem, err);
  CG_CHECK(err.empty());
  const nbt::Tag *nextAge = saved.get("next_weather_age");
  const nbt::Tag *ws = saved.get("weather_state");
  CG_CHECK(nextAge != nullptr &&
           nextAge->asNumber() == CopperGolem::kWaxedWeatheringTick);
  CG_CHECK(ws != nullptr && ws->asStringView() == "weathered");

  entity_codec::DecodedGeneralEntity decoded =
      entity_codec::decodeEntityNbt(world, saved);
  CG_CHECK(decoded.status == entity_codec::DecodeStatus::Ok &&
           decoded.entity != nullptr);
  auto *loaded = dynamic_cast<CopperGolem *>(decoded.entity.get());
  CG_CHECK(loaded != nullptr);
  CG_CHECK(loaded->weatherState() == CopperWeatherState::Weathered);
  CG_CHECK(loaded->nextWeatheringTick() == CopperGolem::kWaxedWeatheringTick);
  CG_CHECK(loaded->isWaxed());
  CG_CHECK(loaded->customName().has_value() &&
           *loaded->customName() == "Rusty");
  CG_CHECK(loaded->getItemBySlot(EquipmentSlot::MainHand)
               .isSameItem(itemStack("minecraft:apple", 1)));
  CG_CHECK(loaded->getItemBySlot(EquipmentSlot::MainHand).count == 7);
  CG_CHECK(loaded->getItemBySlot(CopperGolem::kEquipmentSlotAntenna)
               .isSameItem(itemStack("minecraft:poppy", 1)));
  CG_CHECK(loaded->readyForShearing());
}

void testOxidationAndSolidificationToStatue() {
  World world;
  world.setSeed(303);
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);
  EventRecorder rec(world);

  auto golem = std::make_shared<CopperGolem>();
  golem->setPos({3.5, 64.0, 3.5});
  golem->yaw = 90.0f; // West per Direction.fromYRot
  golem->onGround = true;
  world.addEntity(golem);

  // Waxed golem must never oxidize.
  golem->setNextWeatheringTick(CopperGolem::kWaxedWeatheringTick);
  world.setGameTime(2000000);
  golem->updateWeathering(world, world.random, world.gameTime());
  CG_CHECK(golem->weatherState() == CopperWeatherState::Unaffected);
  CG_CHECK(golem->isWaxed());

  // Unwaxed golem initializes threshold between [gameTime+504000, +552000].
  golem->setNextWeatheringTick(CopperGolem::kUnsetWeatheringTick);
  world.setGameTime(1000);
  golem->updateWeathering(world, world.random, 1000);
  const std::int64_t t1 = golem->nextWeatheringTick();
  CG_CHECK(t1 >= 1000 + CopperGolem::kWeatheringTickFrom &&
           t1 <= 1000 + CopperGolem::kWeatheringTickTo);
  CG_CHECK(golem->weatherState() == CopperWeatherState::Unaffected);

  // Advance through Exposed -> Weathered -> Oxidized.
  golem->updateWeathering(world, world.random, t1);
  CG_CHECK(golem->weatherState() == CopperWeatherState::Exposed);
  const std::int64_t t2 = golem->nextWeatheringTick();
  CG_CHECK(t2 >= t1 + CopperGolem::kWeatheringTickFrom);

  golem->updateWeathering(world, world.random, t2);
  CG_CHECK(golem->weatherState() == CopperWeatherState::Weathered);
  const std::int64_t t3 = golem->nextWeatheringTick();

  golem->updateWeathering(world, world.random, t3);
  CG_CHECK(golem->weatherState() == CopperWeatherState::Oxidized);
  CG_CHECK(golem->nextWeatheringTick() == 0);

  // Configure custom name + preserved mainhand item, then solidify into statue.
  golem->setCustomName(std::string("ElderBot"));
  golem->setItemSlot(EquipmentSlot::MainHand,
                     itemStack("minecraft:emerald", 3));
  golem->setDropChance(EquipmentSlot::MainHand, 2.0f);

  const Pos statuePos = golem->blockPosition();
  const std::size_t countBeforeStatue = world.entities.size();
  CG_CHECK(golem->turnToStatue(world));
  CG_CHECK(golem->isRemoved());
  CG_CHECK(rec.hasSound("minecraft:entity.copper_golem_become_statue"));

  const BlockState placed = world.getBlock(statuePos);
  CG_CHECK(placed.is(Blocks::OXIDIZED_COPPER_GOLEM_STATUE));
  CG_CHECK(placed.getView("facing") == "west");

  auto be = world.getBlockEntity<CopperGolemStatueBlockEntity>(statuePos);
  CG_CHECK(be != nullptr && be->extraNbt != nullptr);
  const nbt::Tag *comps = be->extraNbt->get("components");
  CG_CHECK(comps != nullptr && comps->get("minecraft:custom_name") != nullptr);
  CG_CHECK(comps->get("minecraft:custom_name")->asStringView() == "ElderBot");

  bool foundEmeraldDrop = false;
  for (std::size_t i = countBeforeStatue; i < world.entities.size(); ++i) {
    if (auto *itemEnt = dynamic_cast<ItemEntity *>(world.entities[i].get())) {
      if (itemEnt->item.isSameItem(itemStack("minecraft:emerald", 1)) &&
          itemEnt->item.count == 3) {
        foundEmeraldDrop = true;
      }
    }
  }
  CG_CHECK(foundEmeraldDrop);
}

void testPlayerInteractionsAndLightning() {
  World world;
  world.setSeed(404);
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);
  EventRecorder rec(world);

  auto player = spawnPlayer(world, {2.5, 64.0, 0.5}, false);
  auto mob = createMob(world, "minecraft:copper_golem");
  auto *golem = dynamic_cast<CopperGolem *>(mob.get());
  CG_CHECK(golem != nullptr);
  golem->setPos({0.5, 64.0, 0.5});
  golem->onGround = true;
  golem->setWeatherState(CopperWeatherState::Oxidized);
  golem->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:apple", 5));
  golem->setItemSlot(CopperGolem::kEquipmentSlotAntenna,
                     itemStack("minecraft:poppy", 1));
  world.addEntity(mob);

  // 1. Empty hand throws mainhand item toward player.
  player->setItemSlot(EquipmentSlot::MainHand, ItemStack{});
  const std::size_t beforeThrow = world.entities.size();
  CG_CHECK(golem->interact(world, *player));
  CG_CHECK(golem->getItemBySlot(EquipmentSlot::MainHand).empty());
  CG_CHECK(world.entities.size() == beforeThrow + 1);
  auto *thrown = dynamic_cast<ItemEntity *>(world.entities.back().get());
  CG_CHECK(thrown != nullptr &&
           thrown->item.isSameItem(itemStack("minecraft:apple", 1)) &&
           thrown->item.count == 5 && thrown->pickupDelay == 10);

  // 2. Shears remove antenna poppy and take 1 durability.
  player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:shears", 1));
  const std::size_t beforeShear = world.entities.size();
  CG_CHECK(golem->readyForShearing());
  CG_CHECK(golem->interact(world, *player));
  CG_CHECK(!golem->readyForShearing());
  CG_CHECK(golem->getItemBySlot(CopperGolem::kEquipmentSlotAntenna).empty());
  CG_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 1);
  CG_CHECK(rec.hasSound("minecraft:entity.copper_golem.shear"));
  CG_CHECK(rec.hasGameEvent(GameEventId::Shear));
  CG_CHECK(world.entities.size() == beforeShear + 1);
  auto *shearedDrop = dynamic_cast<ItemEntity *>(world.entities.back().get());
  CG_CHECK(shearedDrop != nullptr &&
           shearedDrop->item.isSameItem(itemStack("minecraft:poppy", 1)));

  // 3. Honeycomb waxes and consumes 1 honeycomb.
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:honeycomb", 4));
  CG_CHECK(golem->interact(world, *player));
  CG_CHECK(golem->isWaxed());
  CG_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).count == 3);
  CG_CHECK(rec.hasLevelEvent(3003, golem->blockPosition()));
  // Already waxed returns false.
  CG_CHECK(!golem->interact(world, *player));

  // 4. Axe removes wax first, then scrapes stages down to Unaffected.
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:iron_axe", 1));
  CG_CHECK(golem->interact(world, *player));
  CG_CHECK(!golem->isWaxed());
  CG_CHECK(golem->weatherState() == CopperWeatherState::Oxidized);
  CG_CHECK(rec.hasLevelEvent(3004, golem->blockPosition()));
  CG_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 1);

  for (CopperWeatherState expected :
       {CopperWeatherState::Weathered, CopperWeatherState::Exposed,
        CopperWeatherState::Unaffected}) {
    CG_CHECK(golem->interact(world, *player));
    CG_CHECK(golem->weatherState() == expected);
    CG_CHECK(rec.hasLevelEvent(3005, golem->blockPosition()));
  }
  CG_CHECK(!golem->interact(world, *player));

  // 5. Lightning strike de-oxidizes once per bolt UUID and resets state to Idle.
  golem->setWeatherState(CopperWeatherState::Weathered);
  golem->setState(CopperGolemState::GettingItem);
  golem->setNextWeatheringTick(12345);
  auto bolt = std::make_shared<LightningBolt>();
  bolt->uuid = {9, 9, 9, 9};
  const DamageSource lightningSrc = DamageSource::fromKind(
      DamageKind::LightningBolt, bolt.get(), bolt.get(), golem->position);
  golem->hurtServer(world, lightningSrc, 1.0f);
  CG_CHECK(golem->weatherState() == CopperWeatherState::Exposed);
  CG_CHECK(golem->nextWeatheringTick() == CopperGolem::kUnsetWeatheringTick);
  CG_CHECK(golem->state() == CopperGolemState::Idle);
  // Same lightning bolt UUID again does not double de-oxidize.
  golem->invulnerableTime = 0;
  golem->hurtServer(world, lightningSrc, 1.0f);
  CG_CHECK(golem->weatherState() == CopperWeatherState::Exposed);
}

void testChestSortingAi() {
  World world;
  world.setSeed(505);
  fillFloor(world, Blocks::STONE.defaultState(), -8, 12, 63, -8, 12);

  const Pos copperChestPos{2, 64, 0};
  const Pos occupiedMismatchChestPos{4, 64, 2};
  const Pos matchingDestChestPos{5, 64, 0};

  world.setBlock(copperChestPos, Blocks::COPPER_CHEST.defaultState(), 3);
  world.setBlock(occupiedMismatchChestPos, Blocks::CHEST.defaultState(), 3);
  world.setBlock(matchingDestChestPos, Blocks::CHEST.defaultState(), 3);

  auto srcChest = world.containerEntity(copperChestPos);
  auto mismatchChest = world.containerEntity(occupiedMismatchChestPos);
  auto destChest = world.containerEntity(matchingDestChestPos);
  CG_CHECK(srcChest != nullptr && mismatchChest != nullptr &&
           destChest != nullptr);

  srcChest->setItem(0, itemStack("minecraft:iron_ingot", 20));
  mismatchChest->setItem(0, itemStack("minecraft:cobblestone", 1));

  auto mob = createMob(world, "minecraft:copper_golem");
  auto *golem = dynamic_cast<CopperGolem *>(mob.get());
  CG_CHECK(golem != nullptr);
  golem->setPos({1.5, 64.0, 0.5});
  golem->onGround = true;
  world.addEntity(mob);

  golem->setLeashed(true);
  for (int i = 0; i < 120; ++i)
    world.tick();
  CG_CHECK(!srcChest->openCount && srcChest->getItem(0).count == 20);
  golem->setLeashed(false);
  for (int i = 0; i < 200 && !srcChest->openCount; ++i)
    world.tick();
  CG_CHECK(srcChest->openCount > 0);
  golem->setLeashed(true);
  world.tick();
  CG_CHECK(!srcChest->openCount && srcChest->getItem(0).count == 20);
  CG_CHECK(golem->getItemBySlot(EquipmentSlot::MainHand).empty());
  golem->setLeashed(false);

  bool observedGetting = false;
  bool observedDropping = false;
  bool observedChestOpened = false;
  for (int t = 0; t < 350; ++t) {
    world.tick();
    if (golem->state() == CopperGolemState::GettingItem)
      observedGetting = true;
    if (golem->state() == CopperGolemState::DroppingItem)
      observedDropping = true;
    if (srcChest->openCount > 0 || destChest->openCount > 0)
      observedChestOpened = true;
    if (destChest->getItem(0).count == 16 &&
        golem->getItemBySlot(EquipmentSlot::MainHand).empty() &&
        golem->state() == CopperGolemState::Idle &&
        srcChest->openCount == 0 && destChest->openCount == 0) {
      break;
    }
  }

  CG_CHECK(observedGetting);
  CG_CHECK(observedDropping);
  CG_CHECK(observedChestOpened);
  CG_CHECK(srcChest->getItem(0).isSameItem(itemStack("minecraft:iron_ingot", 1)));
  CG_CHECK(srcChest->getItem(0).count == 4);
  CG_CHECK(mismatchChest->getItem(0).isSameItem(
      itemStack("minecraft:cobblestone", 1)));
  CG_CHECK(mismatchChest->getItem(1).empty());
  CG_CHECK(destChest->getItem(0).isSameItem(
      itemStack("minecraft:iron_ingot", 1)));
  CG_CHECK(destChest->getItem(0).count == 16);
  CG_CHECK(srcChest->openCount == 0 && destChest->openCount == 0);
  CG_CHECK(golem->getItemBySlot(EquipmentSlot::MainHand).empty());
  CG_CHECK(golem->state() == CopperGolemState::Idle);
}

void testStatueBlockEntityAndAxeUnstatue() {
  World world;
  world.setSeed(606);
  fillFloor(world, Blocks::STONE.defaultState(), -8, 12, 63, -8, 12);

  // 1. Unnamed golem keeps saveBlockEntityWithId clean; named golem saves custom_name.
  const Pos p1{2, 64, 2};
  world.setBlock(p1,
                 Blocks::EXPOSED_COPPER_GOLEM_STATUE.defaultState()
                     .with("facing", "north")
                     .with("copper_golem_pose", "sitting"),
                 3);
  auto be1 = world.getBlockEntity<CopperGolemStatueBlockEntity>(p1);
  CG_CHECK(be1 != nullptr);

  CopperGolem namedGolem;
  namedGolem.setCustomName(std::string("CopperKid"));
  be1->createStatue(namedGolem);
  const nbt::Tag saved = saveBlockEntityWithId(*be1);
  CG_CHECK(saved.get("components") != nullptr &&
           saved.get("components")->get("minecraft:custom_name") != nullptr &&
           saved.get("components")->get("minecraft:custom_name")->asStringView() ==
               "CopperKid");

  auto restored = be1->removeStatue(world, p1, world.getBlock(p1));
  CG_CHECK(restored != nullptr);
  CG_CHECK(world.getBlock(p1).isAir());
  CG_CHECK(restored->weatherState() == CopperWeatherState::Exposed);
  CG_CHECK(restored->customName().has_value() &&
           *restored->customName() == "CopperKid");
  CG_CHECK(std::abs(restored->yaw - 180.0f) < 1e-4f);
  CG_CHECK(std::abs(restored->yHeadRot - 180.0f) < 1e-4f);
  CG_CHECK(std::abs(restored->yBodyRot - 180.0f) < 1e-4f);

  // 2. Unaffected statue + axe via Block::useItemOn un-statues and damages axe.
  const Pos p2{4, 64, 4};
  world.setBlock(p2,
                 Blocks::COPPER_GOLEM_STATUE.defaultState()
                     .with("facing", "east")
                     .with("copper_golem_pose", "star"),
                 3);
  auto be2 = world.getBlockEntity<CopperGolemStatueBlockEntity>(p2);
  CG_CHECK(be2 != nullptr);
  CopperGolem namedUnaffected;
  namedUnaffected.setCustomName(std::string("Statuette"));
  be2->createStatue(namedUnaffected);

  ItemStack hotbarAxe = itemStack("minecraft:iron_axe", 1);
  BlockUseContext ctx;
  ctx.creative = false;
  ctx.selectedHotbarSlot = 0;
  ctx.heldItem = &hotbarAxe;
  ctx.getHotbarSlot = [&](int s) -> ItemStack {
    return s == 0 ? hotbarAxe : ItemStack{};
  };
  ctx.setHotbarSlot = [&](int s, ItemStack st) {
    if (s == 0)
      hotbarAxe = std::move(st);
  };

  const std::size_t beforeAxe = world.entities.size();
  CG_CHECK(Blocks::COPPER_GOLEM_STATUE.useItemOn(world, p2, world.getBlock(p2),
                                                 ctx));
  CG_CHECK(world.getBlock(p2).isAir());
  CG_CHECK(hotbarAxe.damageValue() == 1);
  CG_CHECK(world.entities.size() == beforeAxe + 1);
  auto *unstatued = dynamic_cast<CopperGolem *>(world.entities.back().get());
  CG_CHECK(unstatued != nullptr);
  CG_CHECK(unstatued->weatherState() == CopperWeatherState::Unaffected);
  CG_CHECK(unstatued->customName().has_value() &&
           *unstatued->customName() == "Statuette");
  CG_CHECK(std::abs(unstatued->yaw - 270.0f) < 1e-4f);

  // 3. Exposed/Waxed statues must pass axe in useItemOn (scraping goes to Item::useOn).
  const Pos p3{6, 64, 4};
  world.setBlock(p3, Blocks::WAXED_COPPER_GOLEM_STATUE.defaultState(), 3);
  CG_CHECK(!Blocks::WAXED_COPPER_GOLEM_STATUE.useItemOn(
      world, p3, world.getBlock(p3), ctx));
  CG_CHECK(world.getBlock(p3).is(Blocks::WAXED_COPPER_GOLEM_STATUE));
}

void testCarvedPumpkinAndJackOLanternPatterns() {
  World world;
  world.setSeed(707);
  fillFloor(world, Blocks::STONE.defaultState(), -8, 64, 63, -8, 16);

  struct Case {
    const Block *copper;
    const Block *expectedChest;
    CopperWeatherState expectedWeather;
    const Block *pumpkin;
    const char *facing;
  };

  const std::array<Case, 8> cases{{
      {&Blocks::COPPER_BLOCK, &Blocks::COPPER_CHEST,
       CopperWeatherState::Unaffected, &Blocks::CARVED_PUMPKIN, "north"},
      {&Blocks::EXPOSED_COPPER, &Blocks::EXPOSED_COPPER_CHEST,
       CopperWeatherState::Exposed, &Blocks::JACK_O_LANTERN, "south"},
      {&Blocks::WEATHERED_COPPER, &Blocks::WEATHERED_COPPER_CHEST,
       CopperWeatherState::Weathered, &Blocks::CARVED_PUMPKIN, "west"},
      {&Blocks::OXIDIZED_COPPER, &Blocks::OXIDIZED_COPPER_CHEST,
       CopperWeatherState::Oxidized, &Blocks::JACK_O_LANTERN, "east"},
      {&Blocks::WAXED_COPPER_BLOCK, &Blocks::COPPER_CHEST,
       CopperWeatherState::Unaffected, &Blocks::JACK_O_LANTERN, "north"},
      {&Blocks::WAXED_EXPOSED_COPPER, &Blocks::EXPOSED_COPPER_CHEST,
       CopperWeatherState::Exposed, &Blocks::CARVED_PUMPKIN, "south"},
      {&Blocks::WAXED_WEATHERED_COPPER, &Blocks::WEATHERED_COPPER_CHEST,
       CopperWeatherState::Weathered, &Blocks::JACK_O_LANTERN, "west"},
      {&Blocks::WAXED_OXIDIZED_COPPER, &Blocks::OXIDIZED_COPPER_CHEST,
       CopperWeatherState::Oxidized, &Blocks::CARVED_PUMPKIN, "east"},
  }};

  for (std::size_t i = 0; i < cases.size(); ++i) {
    const Case &c = cases[i];
    const Pos base{static_cast<int>(i) * 4, 64, 0};
    const Pos head{base.x, 65, base.z};

    world.setBlock(base, c.copper->defaultState(), 3);
    const std::size_t countBefore = world.entities.size();
    world.setBlock(head, c.pumpkin->defaultState().with("facing", c.facing), 3);

    CG_CHECK(world.getBlock(head).isAir());
    const BlockState chest = world.getBlock(base);
    CG_CHECK(chest.is(*c.expectedChest));
    CG_CHECK(chest.getView("facing") == c.facing);
    CG_CHECK(world.containerEntity(base) != nullptr);
    CG_CHECK(world.entities.size() == countBefore + 1);
    auto *golem = dynamic_cast<CopperGolem *>(world.entities.back().get());
    CG_CHECK(golem != nullptr);
    CG_CHECK(golem->weatherState() == c.expectedWeather);
    CG_CHECK(!golem->isWaxed());
    CG_CHECK(std::abs(golem->position.y - 65.05) < 1e-6);
  }

  // Placement at minY + 1 must still work even though below2 is below minY.
  const Pos minBase{40, world.minY(), 0};
  const Pos minHead{40, world.minY() + 1, 0};
  world.setBlock(minBase, Blocks::COPPER_BLOCK.defaultState(), 3);
  const std::size_t beforeMin = world.entities.size();
  world.setBlock(minHead,
                 Blocks::CARVED_PUMPKIN.defaultState().with("facing", "south"),
                 3);
  CG_CHECK(world.getBlock(minHead).isAir());
  CG_CHECK(world.getBlock(minBase).is(Blocks::COPPER_CHEST));
  CG_CHECK(world.entities.size() == beforeMin + 1);
  CG_CHECK(dynamic_cast<CopperGolem *>(world.entities.back().get()) != nullptr);
}

void testCompoundCustomNameRoundTrip() {
  // S3B-P0-12 / S3D-P1-24: Compound minecraft:custom_name component preserved
  // losslessly across CopperGolem <-> CopperGolemStatueBlockEntity.
  World world;
  world.setSeed(808);
  fillFloor(world, Blocks::STONE.defaultState(), -8, 12, 63, -8, 12);

  const Pos statuePos{3, 64, 3};
  world.setBlock(statuePos,
                 Blocks::EXPOSED_COPPER_GOLEM_STATUE.defaultState()
                     .with("facing", "south")
                     .with("copper_golem_pose", "standing"),
                 3);
  auto statue = world.getBlockEntity<CopperGolemStatueBlockEntity>(statuePos);
  CG_CHECK(statue != nullptr);

  nbt::Tag styledName = nbt::Tag::makeCompound();
  styledName.put("text", nbt::Tag::makeString("Copper"));
  styledName.put("color", nbt::Tag::makeString("red"));

  CopperGolem golem;
  golem.setCustomNameComponent(styledName);
  CG_CHECK(golem.customName().has_value() && *golem.customName() == "Copper");
  CG_CHECK(golem.customNameComponent().has_value() &&
           golem.customNameComponent()->isCompound());

  statue->createStatue(golem);
  const nbt::Tag saved = saveBlockEntityWithId(*statue);
  const nbt::Tag *comps = saved.get("components");
  CG_CHECK(comps != nullptr && comps->isCompound());
  const nbt::Tag *savedName = comps->get("minecraft:custom_name");
  CG_CHECK(savedName != nullptr && savedName->isCompound());
  CG_CHECK(savedName->get("text") != nullptr &&
           savedName->get("text")->asStringView() == "Copper");
  CG_CHECK(savedName->get("color") != nullptr &&
           savedName->get("color")->asStringView() == "red");

  // Reload BE from NBT and restore golem -> compound component stays intact.
  auto reloaded = blockEntityCast<CopperGolemStatueBlockEntity>(
      loadBlockEntityFromNbt(saved, world.getBlock(statuePos)));
  CG_CHECK(reloaded != nullptr);
  auto restored = reloaded->removeStatue(world, statuePos, world.getBlock(statuePos));
  CG_CHECK(restored != nullptr);
  CG_CHECK(restored->customName().has_value() &&
           *restored->customName() == "Copper");
  CG_CHECK(restored->customNameComponent().has_value() &&
           restored->customNameComponent()->isCompound());
  CG_CHECK(restored->customNameComponent()->get("color") != nullptr &&
           restored->customNameComponent()->get("color")->asStringView() == "red");
}

} // namespace

int main() {
  testRegistrationAttributesSummonAndSpawnEgg();
  testNbtRoundTripAndCodec();
  testOxidationAndSolidificationToStatue();
  testPlayerInteractionsAndLightning();
  testChestSortingAi();
  testStatueBlockEntityAndAxeUnstatue();
  testCarvedPumpkinAndJackOLanternPatterns();
  testCompoundCustomNameRoundTrip();
  std::cout << "todo_copper_golem_tests=ok" << std::endl;
  return 0;
}
