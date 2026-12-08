#include "tuff/world/block/entity/sculk_entities.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/property.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace tuff;

namespace {

class TestMob final : public Monster {
public:
  TestMob() : Monster("minecraft:zombie") { uuid = generateEntityUuid(); }
};

void load5x5Chunks(World &world, int cx, int cz) {
  for (int x = cx - 2; x <= cx + 2; ++x) {
    for (int z = cz - 2; z <= cz + 2; ++z) {
      world.loadChunk(x, z);
    }
  }
}

void testSculkSensorLifecycleResonanceOcclusionAndNbt() {
  World world;
  load5x5Chunks(world, 0, 0);

  const Pos sensorPos{0, 64, 0};
  world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  assert(world.gameEventDispatcher().listenerCount() == 1);

  auto be = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(be != nullptr);
  assert(be->type == BlockEntityType::SculkSensor);
  assert(be->listenerHandle);

  // Place adjacent Amethyst block to verify resonance re-emission.
  const Pos amethystPos{0, 64, 1};
  world.setBlock(amethystPos, Blocks::AMETHYST_BLOCK.defaultState(), 3);

  // Second sensor placed at (0, 64, 6), 5 blocks from amethystPos (0, 64, 1),
  // to catch Resonate13 emitted by amethyst resonance.
  const Pos secondSensorPos{0, 64, 6};
  world.setBlock(secondSensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  assert(world.gameEventDispatcher().listenerCount() == 2);

  // Wait out initial placement before emitting test vibration.
  std::vector<GameEventId> observedEvents;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                            const GameEventContext &) {
    observedEvents.push_back(id);
  };

  // Emit BlockPlace (freq=13) at (4, 64, 0) -> distance 4.0 to sensorPos,
  // distance ~7.21 to secondSensorPos (wait: secondSensor would also hear BlockPlace!
  // Put a wool wall between (4, 64, 0) and (0, 64, 6) or place secondSensor at (0, 64, 9)
  // so distance to (4, 64, 0) is > 8 (sqrt(16+81)=9.85), while distance to amethyst (0,64,1) is 8!).
  world.setBlock(secondSensorPos, Blocks::AIR.defaultState(), 3);
  const Pos resonatorReceiverPos{0, 64, 9};
  world.setBlock(resonatorReceiverPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  assert(world.gameEventDispatcher().listenerCount() == 2);

  world.gameEvent(GameEventId::BlockPlace, Pos{4, 64, 0});

  // Ticks 1..3: traveling (4 -> 3 -> 2 -> 1); not active yet.
  for (int i = 0; i < 3; ++i) {
    world.tick();
    assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");
  }

  // Tick 4: arrives at sensorPos -> ACTIVE, power=8, analog=13, Resonate13 & TendrilsClicking fired.
  world.tick();
  const BlockState activeState = world.getBlock(sensorPos);
  assert(activeState.getView("sculk_sensor_phase") == "active");
  assert(propertyValue(activeState, PropertyKind::Power) == 8);
  assert(activeState.block().isSignalSource(world, activeState));
  assert(activeState.block().getSignal(world, sensorPos, activeState,
                                       Direction::North) == 8);
  assert(activeState.block().getDirectSignal(world, sensorPos, activeState,
                                             Direction::Up) == 8);
  assert(activeState.block().getDirectSignal(world, sensorPos, activeState,
                                             Direction::North) == 0);
  assert(activeState.block().getAnalogOutputSignal(
             world, sensorPos, activeState, Direction::North) == 13);
  assert(be->lastVibrationFrequency == 13);

  bool sawResonate13 = false;
  bool sawTendrils = false;
  for (GameEventId ev : observedEvents) {
    if (ev == GameEventId::Resonate13)
      sawResonate13 = true;
    if (ev == GameEventId::SculkSensorTendrilsClicking)
      sawTendrils = true;
  }
  assert(sawResonate13 && sawTendrils);

  // Wait 8 ticks for Resonate13 (distance 8) to travel to resonatorReceiverPos.
  for (int i = 0; i < 8; ++i)
    world.tick();
  assert(world.getBlock(resonatorReceiverPos).getView("sculk_sensor_phase") ==
         "active");
  auto receiverBe =
      world.getBlockEntity<SculkSensorBlockEntity>(resonatorReceiverPos);
  assert(receiverBe != nullptr && receiverBe->lastVibrationFrequency == 13);

  // Remaining ticks of sensorPos's 30-tick active window (8 already ran, 21 more still active, 22nd -> cooldown).
  for (int i = 0; i < 21; ++i) {
    world.tick();
    assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  }
  world.tick();
  const BlockState cooldownState = world.getBlock(sensorPos);
  assert(cooldownState.getView("sculk_sensor_phase") == "cooldown");
  assert(propertyValue(cooldownState, PropertyKind::Power) == 0);
  assert(cooldownState.block().getAnalogOutputSignal(
             world, sensorPos, cooldownState, Direction::North) == 0);

  // 10 cooldown ticks -> inactive.
  for (int i = 0; i < 9; ++i) {
    world.tick();
    assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") ==
           "cooldown");
  }
  world.tick();
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");

  // stepOn forces Step vibration on inactive sensor.
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.5, 0.5});
  player->id = world.nextEntityId++;
  world.addEntity(player);
  Blocks::SCULK_SENSOR.stepOn(world, sensorPos, world.getBlock(sensorPos),
                              *player);
  world.tick(); // 0 travel delay (floor(0.0) == 0) -> activates immediately on selection tick
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(be->lastVibrationFrequency == 1);

  // Breaking active sensor updates neighbors & unregisters listener.
  world.setBlock({0, 63, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock({1, 63, 0}, Blocks::STONE.defaultState(), 3);
  int neighborUpdates = 0;
  world.observers().gameEventObserver = nullptr;
  // Verify affectNeighborsAfterRemoval by placing a redstone wire at (0, 62, 0) / or checking wire at (1, 64, 0).
  const Pos wirePos{1, 64, 0};
  world.setBlock(wirePos, Blocks::REDSTONE_WIRE.defaultState(), 3);
  world.tick();
  assert(propertyValue(world.getBlock(wirePos), PropertyKind::Power) > 0);
  world.setBlock(sensorPos, Blocks::AIR.defaultState(), 3);
  (void)neighborUpdates;
  assert(propertyValue(world.getBlock(wirePos), PropertyKind::Power) == 0);
  assert(world.getBlockEntity(sensorPos) == nullptr);
  assert(world.gameEventDispatcher().listenerCount() == 1);

  // Wool occlusion test on resonatorReceiverPos after it cools down.
  for (int i = 0; i < 40; ++i)
    world.tick();
  assert(world.getBlock(resonatorReceiverPos).getView("sculk_sensor_phase") ==
         "inactive");
  world.setBlock({0, 64, 11}, Blocks::WHITE_WOOL.defaultState(), 3);
  world.gameEvent(GameEventId::Explode, Pos{0, 64, 13});
  for (int i = 0; i < 10; ++i)
    world.tick();
  assert(world.getBlock(resonatorReceiverPos).getView("sculk_sensor_phase") ==
         "inactive");

  // Placing sensor with power > 0 without scheduled tick resets power to 0.
  const Pos prePoweredPos{-2, 64, 0};
  world.setBlock(prePoweredPos,
                 Blocks::SCULK_SENSOR.defaultState().with("power", "7"), 3);
  assert(propertyValue(world.getBlock(prePoweredPos), PropertyKind::Power) == 0);

  // NBT round-trip check.
  {
    auto beSave = std::make_shared<SculkSensorBlockEntity>(
        Pos{2, 64, 2}, Blocks::SCULK_SENSOR.defaultState());
    beSave->lastVibrationFrequency = 11;
    beSave->vibrationData.travelTimeInTicks = 3;
    beSave->vibrationData.currentVibration =
        VibrationInfo(GameEventId::BlockChange, 3.0f, Vec3{5.5, 64.5, 2.5});

    const nbt::Tag tag = saveBlockEntityWithId(*beSave);
    assert(nbt_util::getInt(tag, "last_vibration_frequency") == 11);
    assert(nbt_util::getField(tag, "listener") != nullptr);

    auto loaded = loadBlockEntityFromNbt(tag, Blocks::SCULK_SENSOR.defaultState());
    auto *loadedSensor = blockEntityCast<SculkSensorBlockEntity>(loaded.get());
    assert(loadedSensor != nullptr);
    assert(loadedSensor->lastVibrationFrequency == 11);
    assert(loadedSensor->vibrationData.travelTimeInTicks == 3);
    assert(loadedSensor->vibrationData.currentVibration.has_value());
    assert(loadedSensor->vibrationData.currentVibration->gameEvent ==
           GameEventId::BlockChange);
  }

  // Cleanup all chunks -> 0 listeners.
  world.setBlock(resonatorReceiverPos, Blocks::AIR.defaultState(), 3);
  world.setBlock(prePoweredPos, Blocks::AIR.defaultState(), 3);
  assert(world.gameEventDispatcher().listenerCount() == 0);
}

void testCalibratedSculkSensorFilteringAndSignal() {
  World world;
  load5x5Chunks(world, 0, 0);

  // Placement uses horizontalFacing directly (NOT opposite).
  BlockPlaceContext placeCtx;
  placeCtx.targetPos = {0, 64, 0};
  placeCtx.horizontalFacing = Direction::East;
  auto placed = Blocks::CALIBRATED_SCULK_SENSOR.getStateForPlacement(world, placeCtx);
  assert(placed.has_value());
  assert(placed->getView("facing") == "east");

  const Pos calPos{0, 64, 0};
  world.setBlock(calPos, *placed, 3);
  auto calBe = world.getBlockEntity<CalibratedSculkSensorBlockEntity>(calPos);
  assert(calBe != nullptr);
  assert(calBe->isCalibrated());
  assert(world.gameEventDispatcher().listenerCount() == 1);

  // Back side is opposite(East) == West -> (-1, 64, 0).
  // Feed real analog signal 10 via CAKE(bites=2) -> COMPARATOR(facing=west).
  world.setBlock({-2, 63, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock({-1, 63, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock({-1, 64, 0},
                 Blocks::COMPARATOR.defaultState().with("facing", "west"), 3);
  world.setBlock({-2, 64, 0}, Blocks::CAKE.defaultState().with("bites", "2"), 3);
  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(world.getSignal({-1, 64, 0}, Direction::West) == 10);

  // BlockPlace (freq=13) at distance 12 must be REJECTED by back signal 10.
  world.gameEvent(GameEventId::BlockPlace, Pos{12, 64, 0});
  for (int i = 0; i < 15; ++i)
    world.tick();
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "inactive");

  // BlockActivate (freq=10) at distance 12 (within radius 16!) must be ACCEPTED.
  world.gameEvent(GameEventId::BlockActivate, Pos{12, 64, 0});
  for (int i = 0; i < 12; ++i)
    world.tick();
  const BlockState activeCal = world.getBlock(calPos);
  assert(activeCal.getView("sculk_sensor_phase") == "active");
  assert(calBe->lastVibrationFrequency == 10);

  // facing=East suppresses signal toward East, outputs power on North/South/West/Up.
  const int pwr = propertyValue(activeCal, PropertyKind::Power);
  assert(pwr == vibrationRedstoneStrengthForDistance(12.0f, 16));
  assert(activeCal.block().getSignal(world, calPos, activeCal, Direction::East) ==
         0);
  assert(activeCal.block().getSignal(world, calPos, activeCal, Direction::North) ==
         pwr);
  assert(activeCal.block().getDirectSignal(world, calPos, activeCal,
                                           Direction::Up) == pwr);
  assert(activeCal.block().getAnalogOutputSignal(
             world, calPos, activeCal, Direction::North) == 10);

  // Active duration is 10 ticks + 10 cooldown ticks.
  for (int i = 0; i < 9; ++i) {
    world.tick();
    assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "active");
  }
  world.tick();
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "cooldown");
  for (int i = 0; i < 9; ++i)
    world.tick();
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "cooldown");
  world.tick();
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "inactive");

  // Clear back signal (0) -> accepts any frequency (e.g. BlockPlace=13).
  world.setBlock({-1, 64, 0}, Blocks::AIR.defaultState(), 3);
  world.gameEvent(GameEventId::BlockPlace, Pos{3, 64, 0});
  for (int i = 0; i < 3; ++i)
    world.tick();
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "active");
  assert(calBe->lastVibrationFrequency == 13);
}

void testSculkShriekerAndWardenSpawnTracker() {
  World world;
  load5x5Chunks(world, 0, 0);
  world.setDifficulty(Difficulty::Normal);

  const Pos sensorPos{0, 64, 0};
  const Pos shriekerPos{4, 64, 0};
  world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  world.setBlock(shriekerPos,
                 Blocks::SCULK_SHRIEKER.defaultState().with("can_summon", "true"),
                 3);
  auto shriekerBe =
      world.getBlockEntity<SculkShriekerBlockEntity>(shriekerPos);
  assert(shriekerBe != nullptr);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.5, 2.5});
  player->id = world.nextEntityId++;
  player->creative = false;
  world.addEntity(player);

  auto nearbyPlayer =
      std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.5, 2.5});
  nearbyPlayer->id = world.nextEntityId++;
  nearbyPlayer->creative = false;
  world.addEntity(nearbyPlayer);

  auto farPlayer = std::make_shared<ServerPlayer>(world, Vec3{30.5, 64.5, 0.5});
  farPlayer->id = world.nextEntityId++;
  farPlayer->creative = false;
  world.addEntity(farPlayer);

  // Trigger sensor with player-owned arrow -> sensor emits SculkSensorTendrilsClicking ->
  // shrieker hears it after 4 ticks -> sets shrieking=true, emits Shriek, increments warningLevel=1!
  auto arrow = std::make_shared<Arrow>();
  arrow->id = world.nextEntityId++;
  arrow->uuid = generateEntityUuid();
  arrow->setOwner(player.get());
  world.addEntity(arrow);

  int shriekEventCount = 0;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                            const GameEventContext &) {
    if (id == GameEventId::Shriek)
      ++shriekEventCount;
  };

  world.gameEvent(GameEventId::ProjectileLand, Pos{2, 64, 0},
                  GameEventContext::of(arrow.get()));
  // 2 ticks to reach sensor + 4 ticks from sensor to shrieker = 6 ticks.
  for (int i = 0; i < 6; ++i)
    world.tick();

  assert(world.getBlock(shriekerPos).getView("shrieking") == "true");
  assert(shriekEventCount == 1);
  assert(shriekerBe->warningLevel == 1);
  assert(player->wardenSpawnTracker.warningLevel == 1);
  assert(player->wardenSpawnTracker.cooldownTicks > 0);
  // Nearby player within 16 blocks synced; farPlayer at 26 blocks did not.
  assert(nearbyPlayer->wardenSpawnTracker.warningLevel == 1);
  assert(farPlayer->wardenSpawnTracker.warningLevel == 0);

  // Wait 90 ticks for shriek to finish and apply Darkness within 40 blocks.
  for (int i = 0; i < 90; ++i)
    world.tick();

  assert(world.getBlock(shriekerPos).getView("shrieking") == "false");
  assert(player->hasEffect(MobEffectId::Darkness));
  assert(player->getEffect(MobEffectId::Darkness)->duration > 200);
  assert(nearbyPlayer->hasEffect(MobEffectId::Darkness));
  assert(farPlayer->hasEffect(MobEffectId::Darkness)); // 26 < 40!

  // Cooldown check: direct stepOn while on 200t cooldown does NOT shriek when can_summon=true.
  shriekEventCount = 0;
  Blocks::SCULK_SHRIEKER.stepOn(world, shriekerPos, world.getBlock(shriekerPos),
                                *player);
  assert(world.getBlock(shriekerPos).getView("shrieking") == "false");
  assert(shriekEventCount == 0);

  // Advance remaining cooldown ticks (90 ticks elapsed during shriek + 115 more -> cooldown 0).
  for (int i = 0; i < 115; ++i)
    world.tick();
  assert(!player->wardenSpawnTracker.onCooldown());

  // Direct stepOn now shrieks & warns level -> 2. Also break while shrieking to verify preRemoveSideEffects!
  farPlayer->removeEffect(MobEffectId::Darkness);
  player->removeEffect(MobEffectId::Darkness);
  // Set player Darkness with duration 150 (<= 199) so preRemove tryRespond refreshes it to 260,
  // and nearbyPlayer Darkness with duration 230 (> 199) so it is NOT refreshed!
  player->addEffect(MobEffectInstance(MobEffectId::Darkness, 150, 0, false, false));
  nearbyPlayer->addEffect(
      MobEffectInstance(MobEffectId::Darkness, 230, 0, false, false));

  Blocks::SCULK_SHRIEKER.stepOn(world, shriekerPos, world.getBlock(shriekerPos),
                                *player);
  assert(world.getBlock(shriekerPos).getView("shrieking") == "true");
  assert(shriekerBe->warningLevel == 2);
  assert(shriekEventCount == 1);

  world.setBlock(shriekerPos, Blocks::AIR.defaultState(), 3);
  assert(player->getEffect(MobEffectId::Darkness)->duration == 260);
  assert(nearbyPlayer->getEffect(MobEffectId::Darkness)->duration == 230);
  assert(farPlayer->hasEffect(MobEffectId::Darkness));

  // WardenSpawnTracker decay after 12000 ticks + NBT round-trip.
  player->wardenSpawnTracker.ticksSinceLastWarning = 12000;
  player->wardenSpawnTracker.cooldownTicks = 0;
  player->wardenSpawnTracker.tick();
  assert(player->wardenSpawnTracker.warningLevel == 1);
  assert(player->wardenSpawnTracker.ticksSinceLastWarning == 0);

  nbt::Tag playerNbt = nbt_util::compoundTag();
  player->addAdditionalSaveData(playerNbt);
  ServerPlayer restoredPlayer(world);
  restoredPlayer.readAdditionalSaveData(playerNbt);
  assert(restoredPlayer.wardenSpawnTracker == player->wardenSpawnTracker);

  // Shrieker BE NBT round-trip.
  {
    auto sh = std::make_shared<SculkShriekerBlockEntity>(
        Pos{1, 64, 1}, Blocks::SCULK_SHRIEKER.defaultState());
    sh->warningLevel = 3;
    sh->vibrationData.travelTimeInTicks = 2;
    sh->vibrationData.currentVibration = VibrationInfo(
        GameEventId::SculkSensorTendrilsClicking, 2.0f, Vec3{3.5, 64.5, 1.5});
    const nbt::Tag tag = saveBlockEntityWithId(*sh);
    assert(nbt_util::getInt(tag, "warning_level") == 3);
    auto loaded = loadBlockEntityFromNbt(tag, Blocks::SCULK_SHRIEKER.defaultState());
    auto *sh2 = blockEntityCast<SculkShriekerBlockEntity>(loaded.get());
    assert(sh2 != nullptr && sh2->warningLevel == 3);
    assert(sh2->vibrationData.travelTimeInTicks == 2);
  }
}

void testSculkCatalystAndSpreader() {
  World world;
  load5x5Chunks(world, 0, 0);

  // Build stone floor at y=63 so SculkSpreader can spread veins & convert stone -> SCULK.
  for (int x = -5; x <= 5; ++x) {
    for (int z = -5; z <= 5; ++z) {
      world.setBlock({x, 63, z}, Blocks::STONE.defaultState(), 3);
    }
  }

  const Pos nearCatPos{0, 64, 0};
  const Pos farCatPos{5, 64, 0};
  world.setBlock(nearCatPos, Blocks::SCULK_CATALYST.defaultState(), 3);
  world.setBlock(farCatPos, Blocks::SCULK_CATALYST.defaultState(), 3);

  auto nearBe = world.getBlockEntity<SculkCatalystBlockEntity>(nearCatPos);
  auto farBe = world.getBlockEntity<SculkCatalystBlockEntity>(farCatPos);
  assert(nearBe != nullptr && farBe != nullptr);

  // Spawn a mob at (1, 64, 0): dist to nearCat=1, dist to farCat=4 -> ByDistance picks nearCat first.
  auto mob = std::make_shared<TestMob>();
  mob->id = world.nextEntityId++;
  mob->setPos({1.5, 64.0, 0.5});
  world.addEntity(mob);

  world.gameEvent(GameEventId::EntityDie, Vec3{1.5, 64.0, 0.5},
                  GameEventContext::of(mob.get()));

  assert(mob->wasExperienceConsumed());
  assert(world.getBlock(nearCatPos).getView("bloom") == "true");
  assert(world.getBlock(farCatPos).getView("bloom") == "false");
  assert(nearBe->spreader.cursors.size() == 1);
  assert(nearBe->spreader.cursors[0].charge == 5);
  assert(farBe->spreader.cursors.empty());

  // 8 ticks clears bloom and advances spreader cursors onto stone floor.
  for (int i = 0; i < 8; ++i)
    world.tick();
  assert(world.getBlock(nearCatPos).getView("bloom") == "false");

  for (int i = 0; i < 20; ++i)
    world.tick();

  bool sawSculkOrVein = false;
  for (int x = -5; x <= 5; ++x) {
    for (int z = -5; z <= 5; ++z) {
      if (world.getBlock({x, 63, z}).is(Blocks::SCULK) ||
          world.getBlock({x, 64, z}).is(Blocks::SCULK_VEIN)) {
        sawSculkOrVein = true;
      }
    }
  }
  assert(sawSculkOrVein);

  // Catalyst cursor NBT round-trip.
  {
    auto cat = std::make_shared<SculkCatalystBlockEntity>(
        Pos{2, 64, 2}, Blocks::SCULK_CATALYST.defaultState());
    SculkChargeCursor c(Pos{3, 64, 2}, 15);
    c.updateDelay = 1;
    c.decayDelay = 1;
    c.facingsMask = static_cast<std::uint8_t>((1u << 0) | (1u << 2));
    cat->spreader.addCursor(c);

    const nbt::Tag tag = saveBlockEntityWithId(*cat);
    assert(nbt_util::getField(tag, "cursors") != nullptr);
    auto loaded =
        loadBlockEntityFromNbt(tag, Blocks::SCULK_CATALYST.defaultState());
    auto *cat2 = blockEntityCast<SculkCatalystBlockEntity>(loaded.get());
    assert(cat2 != nullptr);
    assert(cat2->spreader.cursors.size() == 1);
    assert(cat2->spreader.cursors[0] == c);
  }

  // Unloading chunks cleans up all remaining listeners cleanly.
  world.unloadChunk(0, 0);
  assert(world.gameEventDispatcher().listenerCount() == 0);
}

void testWirelessRedstoneLeverResonanceToCalibratedSensor() {
  World world;
  load5x5Chunks(world, 0, 0);

  for (int x = -2; x <= 14; ++x) {
    for (int z = -2; z <= 3; ++z) {
      world.setBlock({x, 63, z}, Blocks::STONE.defaultState(), 3);
    }
  }

  const Pos leverPos{0, 64, 0};
  const Pos sensorPos{3, 64, 0};
  const Pos amethystPos{3, 64, 1};
  const Pos calPos{10, 64, 0};
  const Pos compPos{9, 64, 0};
  const Pos cakePos{8, 64, 0};

  world.setBlock(
      leverPos,
      Blocks::LEVER.defaultState().with("face", "floor").with("facing", "east"),
      3);
  world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  world.setBlock(amethystPos, Blocks::AMETHYST_BLOCK.defaultState(), 3);
  // Calibrated sensor faces East -> back is West (compPos).
  world.setBlock(calPos,
                 Blocks::CALIBRATED_SCULK_SENSOR.defaultState().with("facing",
                                                                     "east"),
                 3);
  world.setBlock(compPos,
                 Blocks::COMPARATOR.defaultState().with("facing", "west"), 3);
  world.setBlock(cakePos, Blocks::CAKE.defaultState().with("bites", "2"), 3);
  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(world.getSignal(compPos, Direction::West) == 10);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 1.5});
  player->id = world.nextEntityId++;
  world.addEntity(player);

  BlockUseContext useCtx;
  useCtx.sourceEntity = player.get();
  assert(Blocks::LEVER.useWithoutItem(world, leverPos, world.getBlock(leverPos),
                                      useCtx));
  assert(world.getBlock(leverPos).getView("powered") == "true");

  // 3 ticks for Lever(0,64,0)->Sensor(3,64,0), then 7 ticks for Amethyst(3,64,1)->Calibrated(10,64,0).
  for (int i = 0; i < 12; ++i)
    world.tick();

  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  auto calBe = world.getBlockEntity<CalibratedSculkSensorBlockEntity>(calPos);
  assert(calBe != nullptr);
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "active");
  assert(calBe->lastVibrationFrequency == 10);

  // Wait for cooldown on both sensors.
  for (int i = 0; i < 65; ++i)
    world.tick();
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "inactive");

  // Change comparator input to 14 (CAKE bites=0): Resonate10 must be rejected.
  world.setBlock(cakePos, Blocks::CAKE.defaultState().with("bites", "0"), 3);
  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(world.getSignal(compPos, Direction::West) == 14);

  assert(Blocks::LEVER.useWithoutItem(world, leverPos, world.getBlock(leverPos),
                                      useCtx));
  assert(world.getBlock(leverPos).getView("powered") == "false");
  for (int i = 0; i < 12; ++i)
    world.tick();

  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(world.getBlock(calPos).getView("sculk_sensor_phase") == "inactive");
}

void testWoolDampeningBlockPlaceAndDestroyAndOcclusion() {
  World world;
  load5x5Chunks(world, 0, 0);
  world.setBlock({0, 63, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock({4, 63, 0}, Blocks::STONE.defaultState(), 3);

  const Pos sensorPos{0, 64, 0};
  world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);

  std::vector<GameEventId> observed;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                            const GameEventContext &) {
    observed.push_back(id);
  };

  auto player = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 1.5});
  player->id = world.nextEntityId++;
  world.addEntity(player);

  // Placing/destroying wool emits GameEvents with affectedState in #dampens_vibrations,
  // so SculkSensor suppresses them.
  const BlockState wool = Blocks::WHITE_WOOL.defaultState();
  world.setBlock({2, 64, 0}, wool, 3);
  world.gameEvent(GameEventId::BlockPlace, Pos{2, 64, 0},
                  GameEventContext::of(player.get(), wool));
  world.setBlock({2, 64, 0}, Blocks::AIR.defaultState(), 3);
  world.gameEvent(GameEventId::BlockDestroy, Pos{2, 64, 0},
                  GameEventContext::of(player.get(), wool));

  for (int i = 0; i < 5; ++i)
    world.tick();
  assert(observed.size() == 2);
  assert(observed[0] == GameEventId::BlockPlace);
  assert(observed[1] == GameEventId::BlockDestroy);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");

  // Physical wool block between Lever(4,64,0) and Sensor(0,64,0) occludes vibration.
  world.setBlock({2, 64, 0}, wool, 3);
  world.setBlock(
      {4, 64, 0},
      Blocks::LEVER.defaultState().with("face", "floor").with("facing", "east"),
      3);
  BlockUseContext useCtx;
  useCtx.sourceEntity = player.get();
  assert(Blocks::LEVER.useWithoutItem(world, {4, 64, 0},
                                      world.getBlock({4, 64, 0}), useCtx));
  for (int i = 0; i < 8; ++i)
    world.tick();
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");
}

void testPlayerLeverChainToSculkShrieker() {
  World world;
  load5x5Chunks(world, 0, 0);
  world.setDifficulty(Difficulty::Normal);

  world.setBlock({0, 63, 0}, Blocks::STONE.defaultState(), 3);
  const Pos leverPos{0, 64, 0};
  const Pos sensorPos{2, 64, 0};
  const Pos shriekerPos{5, 64, 0};

  world.setBlock(
      leverPos,
      Blocks::LEVER.defaultState().with("face", "floor").with("facing", "east"),
      3);
  world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  world.setBlock(
      shriekerPos,
      Blocks::SCULK_SHRIEKER.defaultState().with("can_summon", "true"), 3);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{5.5, 64.0, 2.5});
  player->id = world.nextEntityId++;
  player->creative = false;
  world.addEntity(player);

  // Vanilla 26.1 LeverBlock.pull passes null source entity to gameEvent, so a
  // manual lever flip activates SculkSensor but does NOT pass a player source
  // to SculkShrieker.
  BlockUseContext useCtx;
  useCtx.sourceEntity = player.get();
  assert(Blocks::LEVER.useWithoutItem(world, leverPos, world.getBlock(leverPos),
                                      useCtx));

  for (int i = 0; i < 10; ++i)
    world.tick();

  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(world.getBlock(shriekerPos).getView("shrieking") == "false");
  assert(player->wardenSpawnTracker.warningLevel == 0);

  // Wait for sensor cooldown, then press a wooden button (which DOES emit
  // BLOCK_ACTIVATE with player as source entity) to verify the full
  // Player -> Button -> SculkSensor -> SculkShrieker chain.
  for (int i = 0; i < 45; ++i)
    world.tick();
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");

  world.setBlock(
      leverPos,
      Blocks::OAK_BUTTON.defaultState().with("face", "floor").with("facing",
                                                                   "east"),
      3);
  assert(Blocks::OAK_BUTTON.useWithoutItem(
      world, leverPos, world.getBlock(leverPos), useCtx));

  // Tick enough for Button->Sensor (2t) -> TendrilsClicking->Shrieker (3t).
  for (int i = 0; i < 10; ++i)
    world.tick();

  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(world.getBlock(shriekerPos).getView("shrieking") == "true");
  assert(player->wardenSpawnTracker.warningLevel == 1);

  for (int i = 0; i < 90; ++i)
    world.tick();
  assert(world.getBlock(shriekerPos).getView("shrieking") == "false");
  assert(player->hasEffect(MobEffectId::Darkness));
}

void testMobHurtAndDieTriggersCatalystAndSpreader() {
  World world;
  load5x5Chunks(world, 0, 0);

  for (int x = -5; x <= 5; ++x) {
    for (int z = -5; z <= 5; ++z) {
      world.setBlock({x, 63, z}, Blocks::STONE.defaultState(), 3);
    }
  }

  const Pos catPos{0, 64, 0};
  world.setBlock(catPos, Blocks::SCULK_CATALYST.defaultState(), 3);
  auto catBe = world.getBlockEntity<SculkCatalystBlockEntity>(catPos);
  assert(catBe != nullptr);

  auto mob = std::make_shared<TestMob>();
  mob->id = world.nextEntityId++;
  mob->setPos({1.5, 64.0, 0.5});
  world.addEntity(mob);

  bool sawDamage = false;
  bool sawDie = false;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                            const GameEventContext &ctx) {
    if (id == GameEventId::EntityDamage && ctx.sourceEntity == mob.get())
      sawDamage = true;
    if (id == GameEventId::EntityDie && ctx.sourceEntity == mob.get())
      sawDie = true;
  };

  assert(mob->hurt(world, DamageKind::Generic, 100.0f));
  assert(sawDamage);
  assert(sawDie);
  assert(mob->wasExperienceConsumed());
  assert(world.getBlock(catPos).getView("bloom") == "true");
  assert(catBe->spreader.cursors.size() == 1);

  for (int i = 0; i < 8; ++i)
    world.tick();
  assert(world.getBlock(catPos).getView("bloom") == "false");

  for (int i = 0; i < 20; ++i)
    world.tick();
  bool sawSculk = false;
  for (int x = -5; x <= 5; ++x) {
    for (int z = -5; z <= 5; ++z) {
      if (world.getBlock({x, 63, z}).is(Blocks::SCULK) ||
          world.getBlock({x, 64, z}).is(Blocks::SCULK_VEIN)) {
        sawSculk = true;
      }
    }
  }
  assert(sawSculk);
}

void testPhase3GameEventEmittersCoverage() {
  World world;
  load5x5Chunks(world, 0, 0);

  std::vector<GameEventId> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                            const GameEventContext &) {
    events.push_back(id);
  };
  auto hasEvent = [&](GameEventId target) {
    return std::find(events.begin(), events.end(), target) != events.end();
  };

  // Floor setup
  for (int x = -4; x <= 12; ++x) {
    for (int z = -4; z <= 8; ++z) {
      world.setBlock({x, 63, z}, Blocks::STONE.defaultState(), 3);
    }
  }

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
  player->id = world.nextEntityId++;
  world.addEntity(player);
  BlockUseContext useCtx;
  useCtx.sourceEntity = player.get();

  // Button: Activate on use, Deactivate on scheduled tick.
  events.clear();
  const Pos btnPos{0, 64, 0};
  world.setBlock(
      btnPos,
      Blocks::STONE_BUTTON.defaultState().with("face", "floor").with("facing",
                                                                     "east"),
      3);
  assert(Blocks::STONE_BUTTON.useWithoutItem(world, btnPos,
                                             world.getBlock(btnPos), useCtx));
  assert(hasEvent(GameEventId::BlockActivate));
  events.clear();
  for (int i = 0; i < 20; ++i)
    world.tick();
  assert(hasEvent(GameEventId::BlockDeactivate));

  // Door, Trapdoor, FenceGate: Open & Close.
  events.clear();
  const Pos doorLow{2, 64, 0};
  world.setBlock(doorLow,
                 Blocks::OAK_DOOR.defaultState().with("half", "lower"), 3);
  world.setBlock(doorLow.relative(Direction::Up),
                 Blocks::OAK_DOOR.defaultState().with("half", "upper"), 3);
  assert(Blocks::OAK_DOOR.useWithoutItem(world, doorLow,
                                         world.getBlock(doorLow), useCtx));
  assert(hasEvent(GameEventId::BlockOpen));
  events.clear();
  assert(Blocks::OAK_DOOR.useWithoutItem(world, doorLow,
                                         world.getBlock(doorLow), useCtx));
  assert(hasEvent(GameEventId::BlockClose));

  events.clear();
  const Pos tdPos{3, 64, 0};
  world.setBlock(tdPos, Blocks::OAK_TRAPDOOR.defaultState(), 3);
  assert(Blocks::OAK_TRAPDOOR.useWithoutItem(world, tdPos,
                                             world.getBlock(tdPos), useCtx));
  assert(hasEvent(GameEventId::BlockOpen));
  events.clear();
  assert(Blocks::OAK_TRAPDOOR.useWithoutItem(world, tdPos,
                                             world.getBlock(tdPos), useCtx));
  assert(hasEvent(GameEventId::BlockClose));

  events.clear();
  const Pos fgPos{4, 64, 0};
  world.setBlock(fgPos, Blocks::OAK_FENCE_GATE.defaultState(), 3);
  assert(Blocks::OAK_FENCE_GATE.useWithoutItem(world, fgPos,
                                               world.getBlock(fgPos), useCtx));
  assert(hasEvent(GameEventId::BlockOpen));
  events.clear();
  assert(Blocks::OAK_FENCE_GATE.useWithoutItem(world, fgPos,
                                               world.getBlock(fgPos), useCtx));
  assert(hasEvent(GameEventId::BlockClose));

  // NoteBlock: NoteBlockPlay.
  events.clear();
  const Pos notePos{5, 64, 0};
  world.setBlock(notePos, Blocks::NOTE_BLOCK.defaultState(), 3);
  assert(Blocks::NOTE_BLOCK.useWithoutItem(world, notePos,
                                           world.getBlock(notePos), useCtx));
  assert(hasEvent(GameEventId::NoteBlockPlay));

  // Bell: BlockChange.
  events.clear();
  const Pos bellPos{6, 64, 0};
  world.setBlock(bellPos, Blocks::BELL.defaultState(), 3);
  assert(bellAttemptToRing(world, bellPos, world.getBlock(bellPos),
                           Direction::North));
  assert(hasEvent(GameEventId::BlockChange));

  // Piston: Activate, BlockDestroy (pushing into Torch), and Deactivate.
  events.clear();
  const Pos pistonPos{0, 64, 3};
  const Pos powerBlockPos{-1, 64, 3};
  const Pos torchPos{1, 64, 3};
  world.setBlock(torchPos, Blocks::TORCH.defaultState(), 3);
  world.setBlock(pistonPos,
                 Blocks::PISTON.defaultState().with("facing", "east"), 3);
  world.setBlock(powerBlockPos, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  world.tick(); // executes piston extend block event
  assert(hasEvent(GameEventId::BlockActivate));
  assert(hasEvent(GameEventId::BlockDestroy));
  events.clear();
  world.setBlock(powerBlockPos, Blocks::AIR.defaultState(), 3);
  world.tick(); // executes piston retract block event
  assert(hasEvent(GameEventId::BlockDeactivate));

  // Container open / close (Chest).
  events.clear();
  const Pos chestPos{8, 64, 0};
  world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  containerUpdateOpenCount(world, chestPos, world.getBlock(chestPos), +1);
  assert(hasEvent(GameEventId::ContainerOpen));
  events.clear();
  containerUpdateOpenCount(world, chestPos, world.getBlock(chestPos), -1);
  assert(hasEvent(GameEventId::ContainerClose));

  // Jukebox play & stop play.
  events.clear();
  const Pos jukePos{9, 64, 0};
  world.setBlock(jukePos, Blocks::JUKEBOX.defaultState(), 3);
  ItemStack disc = itemStack("minecraft:music_disc_13", 1);
  BlockUseContext discCtx = useCtx;
  discCtx.heldItem = &disc;
  assert(Blocks::JUKEBOX.useItemOn(world, jukePos, world.getBlock(jukePos),
                                   discCtx));
  world.tick();
  assert(hasEvent(GameEventId::JukeboxPlay));
  events.clear();
  assert(Blocks::JUKEBOX.useWithoutItem(world, jukePos, world.getBlock(jukePos),
                                        useCtx));
  assert(hasEvent(GameEventId::JukeboxStopPlay));

  // Composter + BoneMeal.
  events.clear();
  const Pos composterPos{10, 64, 0};
  world.setBlock(composterPos, Blocks::COMPOSTER.defaultState(), 3);
  ItemStack seeds = itemStack("minecraft:wheat_seeds", 1);
  BlockUseContext compCtx = useCtx;
  compCtx.heldItem = &seeds;
  assert(Blocks::COMPOSTER.useItemOn(world, composterPos,
                                     world.getBlock(composterPos), compCtx));
  assert(hasEvent(GameEventId::BlockChange));

  events.clear();
  world.setBlock({11, 63, 0}, Blocks::FARMLAND.defaultState(), 3);
  world.setBlock({11, 64, 0}, Blocks::WHEAT.defaultState(), 3);
  ItemStack boneMeal = itemStack("minecraft:bone_meal", 1);
  ItemUseOnParams bmParams;
  bmParams.clickedPos = {11, 64, 0};
  bmParams.clickedFace = Direction::Up;
  bmParams.player = player.get();
  bmParams.creative = true;
  const ItemUseResult bmRes = useItemOnBlock(world, boneMeal, bmParams);
  assert(bmRes.outcome == InteractionOutcome::Success);
  assert(hasEvent(GameEventId::ItemInteractFinish));

  // TNT PrimeFuse & Explode.
  events.clear();
  const Pos tntPos{0, 64, 6};
  world.setBlock(tntPos, Blocks::TNT.defaultState(), 3);
  assert(world.primeTntBlock(tntPos));
  assert(hasEvent(GameEventId::PrimeFuse));
  events.clear();
  for (int i = 0; i < 82; ++i)
    world.tick();
  assert(hasEvent(GameEventId::Explode));

  // Projectile shoot & land.
  events.clear();
  auto arrow = std::make_shared<Arrow>();
  arrow->id = world.nextEntityId++;
  arrow->uuid = generateEntityUuid();
  arrow->setOwner(player.get());
  arrow->setPos({2.5, 65.5, 6.5});
  arrow->shoot(world, 0.0, -1.0, 0.0, 1.5f, 0.0f);
  world.addEntity(arrow);
  for (int i = 0; i < 5; ++i)
    world.tick();
  assert(hasEvent(GameEventId::ProjectileShoot));
  assert(hasEvent(GameEventId::ProjectileLand));

  // Farmland -> Dirt tick emits BlockChange.
  events.clear();
  world.setBlock({3, 63, 6}, Blocks::FARMLAND.defaultState(), 3);
  world.setBlock({3, 64, 6}, Blocks::STONE.defaultState(), 3);
  Random rng(1);
  Blocks::FARMLAND.tick(world, {3, 63, 6}, world.getBlock({3, 63, 6}), rng);
  assert(hasEvent(GameEventId::BlockChange));
}

void testS3Batch3SculkParityFixes() {
  // S3A-P2-1: trySummonWarden checks worldBorder().isWithinBounds(colPos)
  // before scanning downward for a floor.
  {
    World world;
    load5x5Chunks(world, 0, 0);
    world.setDifficulty(Difficulty::Normal);
    world.random.setSeed(42);
    for (int x = -8; x <= 8; ++x)
      for (int z = -8; z <= 8; ++z)
        world.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());

    const Pos shPos{0, 64, 0};
    world.setBlock(shPos,
                   Blocks::SCULK_SHRIEKER.defaultState()
                       .with("can_summon", "true")
                       .with("shrieking", "true"),
                   3);
    auto be = world.getBlockEntity<SculkShriekerBlockEntity>(shPos);
    assert(be != nullptr);

    auto countWardens = [&]() {
      int n = 0;
      for (const auto &e : world.entities) {
        if (e && !e->isRemoved() && e->typeName() == "minecraft:warden")
          ++n;
      }
      return n;
    };

    // Shift world border away so all sampled columns around {0,64,0} are out of bounds.
    world.worldBorder().setCenter(100.0, 100.0);
    world.worldBorder().setSize(10.0);
    be->warningLevel = 4;
    be->tryRespond(world);
    assert(countWardens() == 0);

    // Center border back over {0,64,0}: Warden summoning succeeds.
    world.worldBorder().setCenter(0.0, 0.0);
    world.worldBorder().setSize(100.0);
    be->warningLevel = 4;
    be->tryRespond(world);
    const int afterSpawn = countWardens();
    assert(afterSpawn == 1);
    (void)afterSpawn;
  }

  // S3A-P2-2: WardenSpawnTracker::tryWarn suppresses warnings for any
  // non-removed Warden in range, including dying Wardens (!isAlive()).
  {
    World world;
    load5x5Chunks(world, 0, 0);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
    player->id = world.nextEntityId++;
    world.addEntity(player);

    auto warden = std::make_shared<Warden>();
    warden->id = world.nextEntityId++;
    warden->setPos(4.5, 64.0, 0.5);
    world.addEntity(warden);

    warden->setHealth(0.0f);
    assert(!warden->isAlive() && !warden->isRemoved());
    assert(!WardenSpawnTracker::tryWarn(world, Pos{0, 64, 0}, *player)
                .has_value());

    warden->discard();
    assert(warden->isRemoved());
    const auto warned =
        WardenSpawnTracker::tryWarn(world, Pos{0, 64, 0}, *player);
    assert(warned.has_value() && *warned == 1);
    (void)warned;
  }

  // S3A-P2-3: sculkVeinGetStateForPlacement uses orderedPlacementDirections(ctx),
  // promoting opposite(clickedFace) when placing in an adjacent cell.
  {
    World world;
    load5x5Chunks(world, 0, 0);
    const Pos target{4, 64, 4};
    const Pos eastWall{5, 64, 4};
    const Pos southWall{4, 64, 5};
    world.rawSetBlock(eastWall, Blocks::STONE.defaultState());
    world.rawSetBlock(southWall, Blocks::STONE.defaultState());

    BlockPlaceContext ctx;
    ctx.clickedPos = eastWall;
    ctx.targetPos = target;
    ctx.clickedFace = Direction::West;
    ctx.horizontalFacing = Direction::South;
    ctx.playerYaw = 0.0f; // looks South first in raw lookingDirections
    ctx.playerPitch = 0.0f;
    const auto placed = Blocks::SCULK_VEIN.getStateForPlacement(world, ctx);
    assert(placed.has_value());
    assert(placed->getView("east") == "true");
    assert(placed->getView("south") == "false");

    // Replacing existing vein in the same cell uses raw look order (South).
    world.setBlock(target, *placed, 3);
    ctx.clickedPos = target;
    ctx.targetPos = target;
    ctx.replacingClickedOnBlock = true;
    const auto added = Blocks::SCULK_VEIN.getStateForPlacement(world, ctx);
    assert(added.has_value());
    assert(added->getView("east") == "true");
    assert(added->getView("south") == "true");
    (void)added;
  }

  // S3A-P2-5: SculkSpreader kNonCornerNeighbourOffsets matches Java's
  // BlockPos.betweenClosed(-1,-1,-1, 1,1,1) order (X fastest, then Y, then Z).
  {
    World world;
    load5x5Chunks(world, 0, 0);
    const Pos origin{4, 64, 4};
    world.rawSetBlock(origin, Blocks::STONE.defaultState());
    for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                        Direction::South, Direction::West, Direction::East}) {
      world.rawSetBlock(origin.relative(d), Blocks::SCULK.defaultState());
    }

    std::array<Pos, 18> javaOffsets{};
    {
      std::size_t idx = 0;
      for (int index = 0; index < 27; ++index) {
        const int x = (index % 3) - 1;
        const int slice = index / 3;
        const int y = (slice % 3) - 1;
        const int z = (slice / 3) - 1;
        if ((x == 0 || y == 0 || z == 0) && !(x == 0 && y == 0 && z == 0))
          javaOffsets[idx++] = Pos{x, y, z};
      }
    }

    for (std::int64_t seed = 1; seed <= 20; ++seed) {
      SculkSpreader spreader = SculkSpreader::createWorldGenSpreader();
      SculkChargeCursor cursor(origin, 10);
      cursor.decayDelay = 1;
      cursor.updateDelay = 0;
      spreader.addCursor(cursor);

      Random actualRng(seed);
      spreader.updateCursors(world, origin, actualRng, /*spreadVeins=*/false);
      assert(spreader.cursors.size() == 1);

      Random expectedRng(seed);
      auto shuffled = javaOffsets;
      for (std::size_t i = shuffled.size(); i > 1; --i) {
        const int pick = expectedRng.nextInt(static_cast<int>(i));
        std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(pick)]);
      }
      Pos expectedPos = origin;
      for (const Pos &off : shuffled) {
        if (std::abs(off.x) + std::abs(off.y) + std::abs(off.z) == 1)
          expectedPos =
              Pos{origin.x + off.x, origin.y + off.y, origin.z + off.z};
      }
      assert(spreader.cursors[0].pos == expectedPos);
      (void)expectedPos;
    }
  }
}

void testS3ReauditSculkFixes() {
  // S3A-R-P1-6: updateCursorStep computes decayDelay from the source block the
  // cursor left, not the destination block it moved onto.
  {
    World world;
    load5x5Chunks(world, 0, 0);
    const Pos origin{4, 64, 4};
    const Pos dest{5, 64, 4};
    world.rawSetBlock(origin, Blocks::STONE.defaultState());
    world.rawSetBlock(dest, Blocks::SCULK.defaultState());

    SculkSpreader spreader = SculkSpreader::createLevelSpreader();
    SculkChargeCursor cursor(origin, 10);
    cursor.decayDelay = 1;
    cursor.updateDelay = 0;
    spreader.addCursor(cursor);

    Random rng(42);
    spreader.updateCursors(world, origin, rng, /*spreadVeins=*/false);
    assert(spreader.cursors.size() == 1);
    assert(spreader.cursors[0].pos == dest);
    assert(spreader.cursors[0].decayDelay == 0);
  }

  // S3A-R-P1-7: sculk veins can attach to leaves (full collision face even
  // though LeavesBlock.getBlockSupportShape is empty).
  {
    World world;
    load5x5Chunks(world, 0, 0);
    const Pos leafPos{2, 64, 2};
    const Pos veinPos{2, 65, 2};
    world.rawSetBlock(leafPos, Blocks::OAK_LEAVES.defaultState());
    assert(sculkVeinCanAttachTo(world, veinPos, Direction::Down));

    const Pos slabPos{4, 64, 2};
    const Pos aboveSlab{4, 65, 2};
    world.rawSetBlock(slabPos,
                      Blocks::OAK_SLAB.defaultState().with("type", "bottom"));
    assert(!sculkVeinCanAttachTo(world, aboveSlab, Direction::Down));
  }

  // S3A-R-P1-8: sculk replacing mud lifts overlapping entities via pushEntitiesUp.
  {
    World world;
    load5x5Chunks(world, 0, 0);
    const Pos mudPos{6, 64, 6};
    const Pos veinPos{6, 65, 6};
    world.rawSetBlock(mudPos, Blocks::MUD.defaultState());
    world.rawSetBlock(veinPos,
                      Blocks::SCULK_VEIN.defaultState().with("down", "true"));

    auto mob = std::make_shared<TestMob>();
    mob->setPos(Vec3{6.5, 64.875, 6.5});
    mob->oldPosition = mob->position;
    world.addEntity(mob);

    SculkSpreader spreader = SculkSpreader::createLevelSpreader();
    SculkChargeCursor cursor(veinPos, 10);
    cursor.updateDelay = 0;
    spreader.addCursor(cursor);

    Random rng(7);
    spreader.updateCursors(world, veinPos, rng, /*spreadVeins=*/true);
    assert(world.getBlock(mudPos).is(Blocks::SCULK));
    assert(mob->position.y >= 65.0 - 1.0e-6);
  }

  // S3A-R-P1-9: a snowball discarded before its vibration arrives at a sculk
  // sensor still attributes the sensor click to the player who threw it, so a
  // nearby sculk shrieker activates.
  {
    World world;
    load5x5Chunks(world, 0, 0);
    for (int x = -4; x <= 12; ++x)
      for (int z = -4; z <= 8; ++z)
        world.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());

    const Pos sensorPos{4, 64, 4};
    const Pos shriekerPos{7, 64, 4};
    world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
    world.setBlock(shriekerPos,
                   Blocks::SCULK_SHRIEKER.defaultState().with("can_summon",
                                                              "true"),
                   3);

    auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 4.5});
    world.addEntity(player);

    auto snowball = std::make_shared<Snowball>();
    snowball->setPos(Vec3{0.5, 64.5, 4.5});
    snowball->setOwner(player.get());
    world.addEntity(snowball);

    // Emit ProjectileLand 4 blocks from sensor, then immediately discard the
    // snowball (matching Snowball.onHit) and let tickEntities remove it before
    // the vibration finishes travelling to the sensor.
    world.gameEvent(GameEventId::ProjectileLand, Vec3{0.5, 64.5, 4.5},
                    GameEventContext::of(snowball.get()));
    snowball->discard();
    snowball.reset();

    for (int t = 0; t < 20; ++t)
      world.tick();

    assert(world.getBlock(shriekerPos).getView("shrieking") == "true");
  }
}

} // namespace

int main() {
  testSculkSensorLifecycleResonanceOcclusionAndNbt();
  testCalibratedSculkSensorFilteringAndSignal();
  testSculkShriekerAndWardenSpawnTracker();
  testSculkCatalystAndSpreader();
  testWirelessRedstoneLeverResonanceToCalibratedSensor();
  testWoolDampeningBlockPlaceAndDestroyAndOcclusion();
  testPlayerLeverChainToSculkShrieker();
  testMobHurtAndDieTriggersCatalystAndSpreader();
  testPhase3GameEventEmittersCoverage();
  testS3Batch3SculkParityFixes();
  testS3ReauditSculkFixes();
  return 0;
}
