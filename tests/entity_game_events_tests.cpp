#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/allay.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/breeze.hpp"
#include "tuff/world/entity/mob/end_mobs.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/mob/flying_and_witch.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <memory>
#include <vector>

using namespace tuff;

namespace {

struct RecordedEvent {
  GameEventId id;
  Vec3 pos;
  Entity *sourceEntity = nullptr;
  std::optional<BlockState> affectedState;
};

void loadFloor(World &world, int minCx = -1, int maxCx = 1, int minCz = -1,
               int maxCz = 1, int floorY = 63,
               const BlockState &floorBlock = Blocks::STONE.defaultState()) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, floorY, cz * 16 + lz}, floorBlock, 0);
        }
      }
    }
  }
}

void resetSensor(World &world, Pos sensorPos) {
  world.setBlock(sensorPos, Blocks::AIR.defaultState(), 3);
  world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");
}

void tickWorld(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}

void testMovementEmissionOverrides() {
  assert(!Entity::MovementEmission::None.emitsAnything());
  assert(!Entity::MovementEmission::None.emitsSounds());
  assert(!Entity::MovementEmission::None.emitsEvents());

  assert(Entity::MovementEmission::Sounds.emitsAnything());
  assert(Entity::MovementEmission::Sounds.emitsSounds());
  assert(!Entity::MovementEmission::Sounds.emitsEvents());

  assert(Entity::MovementEmission::Events.emitsAnything());
  assert(!Entity::MovementEmission::Events.emitsSounds());
  assert(Entity::MovementEmission::Events.emitsEvents());

  assert(Entity::MovementEmission::All.emitsAnything());
  assert(Entity::MovementEmission::All.emitsSounds());
  assert(Entity::MovementEmission::All.emitsEvents());

  World world;
  loadFloor(world);

  auto item = std::make_shared<ItemEntity>(world, Vec3{0.5, 64.0, 0.5},
                                           itemStack("minecraft:stone", 1));
  assert(item->getMovementEmission() == Entity::MovementEmission::None);

  auto orb = std::make_shared<ExperienceOrb>(world, Vec3{0.5, 64.0, 0.5}, 5);
  assert(orb->getMovementEmission() == Entity::MovementEmission::None);

  auto falling = std::make_shared<FallingBlockEntity>(
      world, Vec3{0.5, 64.0, 0.5}, Blocks::SAND.defaultState());
  assert(falling->getMovementEmission() == Entity::MovementEmission::None);

  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
  assert(tnt->getMovementEmission() == Entity::MovementEmission::None);

  auto crystal = std::make_shared<EndCrystal>(world, Vec3{0.5, 64.0, 0.5});
  assert(crystal->getMovementEmission() == Entity::MovementEmission::None);

  auto shulker = std::make_shared<Shulker>();
  assert(shulker->getMovementEmission() == Entity::MovementEmission::None);

  auto arrow = std::make_shared<Arrow>();
  assert(arrow->getMovementEmission() == Entity::MovementEmission::None);

  auto hook = std::make_shared<FishingHook>();
  assert(hook->getMovementEmission() == Entity::MovementEmission::None);

  auto bat = std::make_shared<Bat>();
  assert(bat->getMovementEmission() == Entity::MovementEmission::Events);

  auto squid = std::make_shared<Squid>();
  assert(squid->getMovementEmission() == Entity::MovementEmission::Events);

  auto guardian = std::make_shared<Guardian>();
  assert(guardian->getMovementEmission() == Entity::MovementEmission::Events);

  auto breeze = std::make_shared<Breeze>();
  assert(breeze->getMovementEmission() == Entity::MovementEmission::Events);

  auto endermite = std::make_shared<Endermite>();
  assert(endermite->getMovementEmission() == Entity::MovementEmission::Events);

  auto silverfish = std::make_shared<Silverfish>();
  assert(silverfish->getMovementEmission() == Entity::MovementEmission::Events);

  auto boat = std::make_shared<Boat>(world, Vec3{0.5, 64.0, 0.5});
  assert(boat->getMovementEmission() == Entity::MovementEmission::Events);

  auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 64.0, 0.5});
  assert(cart->getMovementEmission() == Entity::MovementEmission::Events);

  auto pig = std::make_shared<Pig>();
  assert(pig->getMovementEmission() == Entity::MovementEmission::All);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
  assert(player->getMovementEmission() == Entity::MovementEmission::All);
  player->onGround = true;
  player->setShiftKeyDown(true);
  assert(player->getMovementEmission() == Entity::MovementEmission::None);
  player->setShiftKeyDown(false);
  player->onGround = false;
  player->flying = true;
  assert(player->getMovementEmission() == Entity::MovementEmission::None);

  // ItemEntity (MovementEmission::None) moving on stone emits no Step.
  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };
  item->onGround = true;
  item->move(world, MoverType::Self, {2.0, -0.08, 0.0});
  assert(events.empty());
}

void testStepAndSculkSensorAndDampening() {
  World world;
  loadFloor(world);

  const Pos sensorPos{0, 64, 0};
  resetSensor(world, sensorPos);
  auto sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(sensorBe != nullptr);

  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  // 1. Pig walking on stone emits Step and activates SculkSensor with freq 1.
  auto pig = std::make_shared<Pig>();
  pig->id = world.nextEntityId++;
  pig->setPos(4.5, 64.0, 0.5);
  world.addEntity(pig);
  pig->move(world, MoverType::Self, {0.0, -0.08, 0.0});
  assert(pig->onGround);
  pig->move(world, MoverType::Self, {2.0, -0.08, 0.0}); // 2.0 * 0.6 = 1.2 > 1.0
  assert(pig->moveDist > 1.0);
  assert(pig->nextStep == 2.0f);
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::Step && e.sourceEntity == pig.get() &&
           e.affectedState.has_value() && e.affectedState->is(Blocks::STONE);
  }));
  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 1);
  assert(world.getBlock(sensorPos).block().getAnalogOutputSignal(
             world, sensorPos, world.getBlock(sensorPos), Direction::North) == 1);

  // 2. Sneaking Pig (isSteppingCarefully) dampens Step at SculkSensor.
  resetSensor(world, sensorPos);
  sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  pig->setShiftKeyDown(true);
  pig->move(world, MoverType::Self, {2.0, -0.08, 0.0});
  tickWorld(world, 8);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");
  pig->setShiftKeyDown(false);

  // 3. Sneaking ServerPlayer suppresses Step emission completely.
  resetSensor(world, sensorPos);
  sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  events.clear();
  auto player = std::make_shared<ServerPlayer>(world, Vec3{3.5, 64.0, 0.5});
  player->id = world.nextEntityId++;
  world.addEntity(player);
  player->onGround = true;
  player->setShiftKeyDown(true);
  player->applyClientMovement(world, {5.5, 64.0, 0.5}, 0.0f, 0.0f, true);
  assert(std::none_of(events.begin(), events.end(), [](const RecordedEvent &e) {
    return e.id == GameEventId::Step;
  }));
  tickWorld(world, 8);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");

  // Standing ServerPlayer walking via applyClientMovement triggers Step -> freq 1.
  player->setShiftKeyDown(false);
  player->applyClientMovement(world, {3.5, 64.0, 0.5}, 0.0f, 0.0f, true);
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::Step && e.sourceEntity == player.get();
  }));
  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 1);

  // 4. Walking on wool (#minecraft:dampens_vibrations) dampens Step.
  resetSensor(world, sensorPos);
  sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  for (int x = 2; x <= 6; ++x)
    world.setBlock({x, 63, 2}, Blocks::WHITE_WOOL.defaultState(), 3);
  pig->setPos(2.5, 64.0, 2.5);
  pig->move(world, MoverType::Self, {0.0, -0.08, 0.0});
  pig->move(world, MoverType::Self, {2.0, -0.08, 0.0});
  tickWorld(world, 8);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");

  // 5. Walking on wool carpet over stone uses supportingState (carpet), dampening Step.
  resetSensor(world, sensorPos);
  sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  for (int x = 2; x <= 6; ++x)
    world.setBlock({x, 64, 4}, Blocks::WHITE_CARPET.defaultState(), 3);
  pig->setPos(2.5, 64.0625, 4.5);
  pig->move(world, MoverType::Self, {0.0, -0.08, 0.0});
  events.clear();
  pig->move(world, MoverType::Self, {2.0, -0.08, 0.0});
  assert(std::any_of(events.begin(), events.end(), [](const RecordedEvent &e) {
    return e.id == GameEventId::Step && e.affectedState.has_value() &&
           e.affectedState->is(Blocks::WHITE_CARPET);
  }));
  tickWorld(world, 8);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "inactive");

  // 6. Minecart on rails emits Step (freq 1).
  resetSensor(world, sensorPos);
  sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  for (int x = 2; x <= 6; ++x)
    world.setBlock({x, 64, -2}, Blocks::RAIL.defaultState(), 3);
  auto cart = std::make_shared<Minecart>(world, Vec3{2.5, 64.0625, -1.5});
  cart->id = world.nextEntityId++;
  cart->onRails = true;
  world.addEntity(cart);
  events.clear();
  cart->move(world, MoverType::Self, {2.0, 0.0, 0.0});
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::Step && e.sourceEntity == cart.get();
  }));
  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 1);
}

void testSwimEmitter() {
  World world;
  loadFloor(world);

  const Pos sensorPos{0, 64, 0};
  resetSensor(world, sensorPos);
  auto sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(sensorBe != nullptr);

  // 2x4x2 water pool next to sensor.
  for (int x = 2; x <= 6; ++x)
    for (int z = -1; z <= 1; ++z)
      for (int y = 64; y <= 65; ++y)
        world.setBlock({x, y, z}, Blocks::WATER.defaultState(), 3);

  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  auto pig = std::make_shared<Pig>();
  pig->id = world.nextEntityId++;
  pig->setPos(2.5, 64.5, 0.5);
  world.addEntity(pig);
  assert(pig->updateFluidInteraction(world));
  assert(pig->isInWater());

  pig->move(world, MoverType::Self, {2.0, 0.0, 0.0});
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::Swim && e.sourceEntity == pig.get();
  }));
  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 1);
}

void testSplashEmitter() {
  World world;
  loadFloor(world);

  const Pos sensorPos{0, 64, 0};
  resetSensor(world, sensorPos);
  auto sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(sensorBe != nullptr);

  for (int x = 2; x <= 4; ++x)
    for (int z = -1; z <= 1; ++z)
      world.setBlock({x, 64, z}, Blocks::WATER.defaultState(), 3);

  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  // Spawn in air on first tick -> firstTick_ becomes false, wasTouchingWater == false.
  auto pig = std::make_shared<Pig>();
  pig->id = world.nextEntityId++;
  pig->setPos(3.5, 66.0, 0.5);
  world.addEntity(pig);
  pig->baseTick(world);
  assert(!pig->wasTouchingWater);
  assert(std::none_of(events.begin(), events.end(), [](const RecordedEvent &e) {
    return e.id == GameEventId::Splash;
  }));

  // Enter water -> emits Splash once, activating SculkSensor with frequency 2.
  pig->setPos(3.5, 64.2, 0.5);
  pig->baseTick(world);
  assert(pig->wasTouchingWater);
  int splashCount = 0;
  for (const auto &e : events)
    if (e.id == GameEventId::Splash && e.sourceEntity == pig.get())
      ++splashCount;
  assert(splashCount == 1);

  // Subsequent ticks already in water do NOT emit Splash again.
  pig->baseTick(world);
  pig->baseTick(world);
  splashCount = 0;
  for (const auto &e : events)
    if (e.id == GameEventId::Splash && e.sourceEntity == pig.get())
      ++splashCount;
  assert(splashCount == 1);

  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 2);
  assert(world.getBlock(sensorPos).block().getAnalogOutputSignal(
             world, sensorPos, world.getBlock(sensorPos), Direction::North) == 2);

  // Spawning directly in water on firstTick_ does NOT emit Splash.
  events.clear();
  auto spawnedInWater = std::make_shared<Pig>();
  spawnedInWater->id = world.nextEntityId++;
  spawnedInWater->setPos(3.5, 64.2, 0.5);
  world.addEntity(spawnedInWater);
  spawnedInWater->baseTick(world);
  assert(spawnedInWater->wasTouchingWater);
  assert(std::none_of(events.begin(), events.end(), [](const RecordedEvent &e) {
    return e.id == GameEventId::Splash;
  }));

  // ExperienceOrb & spectator ServerPlayer do NOT emit Splash.
  auto orb = std::make_shared<ExperienceOrb>(world, Vec3{3.5, 66.0, 0.5}, 5);
  orb->baseTick(world);
  orb->setPos(3.5, 64.2, 0.5);
  orb->baseTick(world);

  auto spec = std::make_shared<ServerPlayer>(world, Vec3{3.5, 66.0, 0.5});
  spec->setSpectator(true);
  spec->baseTick(world);
  spec->setPos(3.5, 64.2, 0.5);
  spec->baseTick(world);

  assert(std::none_of(events.begin(), events.end(), [](const RecordedEvent &e) {
    return e.id == GameEventId::Splash;
  }));
}

void testFlapEmitters() {
  World world;
  loadFloor(world);

  const Pos sensorPos{0, 64, 0};
  resetSensor(world, sensorPos);
  auto sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(sensorBe != nullptr);

  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  // 1. Chicken airborne moving emits Flap when flyDist > nextFlap and activates SculkSensor (freq 1).
  auto chicken = std::make_shared<Chicken>();
  chicken->id = world.nextEntityId++;
  chicken->setPos(3.5, 67.0, 0.5);
  chicken->flapSpeed = 0.8f;
  world.addEntity(chicken);
  chicken->move(world, MoverType::Self, {2.0, 0.0, 0.0}); // flyDist = 1.2 > 1.0
  assert(chicken->flyDist > 1.0);
  assert(chicken->nextFlap > 1.2f);
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::Flap && e.sourceEntity == chicken.get();
  }));
  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 1);

  // 2. Parrot, Bee, Bat, Allay, Phantom, Vex, EnderDragon flapping emitters.
  events.clear();
  auto parrot = std::make_shared<Parrot>();
  parrot->setPos(3.5, 67.0, 0.5);
  parrot->flapSpeed = 0.6f;
  parrot->move(world, MoverType::Self, {2.0, 0.0, 0.0});
  assert(parrot->nextFlap > 1.2f);

  auto bee = std::make_shared<Bee>();
  bee->setPos(3.5, 67.0, 0.5);
  bee->onGround = false;
  bee->tickCount = 2;
  bee->move(world, MoverType::Self, {0.2, 0.0, 0.0});

  auto bat = std::make_shared<Bat>();
  bat->setPos(3.5, 67.0, 0.5);
  bat->setResting(false);
  bat->tickCount = 10;
  bat->move(world, MoverType::Self, {0.2, 0.0, 0.0});

  auto allay = std::make_shared<Allay>();
  allay->setPos(3.5, 67.0, 0.5);
  allay->onGround = false;
  allay->move(world, MoverType::Self, {0.2, 0.0, 0.0});

  auto phantom = std::make_shared<Phantom>();
  phantom->id = 0;
  phantom->setPos(3.5, 67.0, 0.5);
  phantom->tickCount = 25;
  phantom->move(world, MoverType::Self, {0.2, 0.0, 0.0});

  auto vex = std::make_shared<Vex>();
  vex->setPos(3.5, 67.0, 0.5);
  vex->tickCount = 4;
  vex->move(world, MoverType::Self, {0.2, 0.0, 0.0});

  auto dragon = std::make_shared<EnderDragon>();
  dragon->setPos(3.5, 80.0, 0.5);
  dragon->oFlapTime = 0.5f;  // cos(pi) = -1.0 <= -0.3
  dragon->flapTime = 0.72f;  // cos(1.44*pi) ~ -0.187 >= -0.3
  dragon->aiStep(world);     // EnderDragon has noPhysics=true and calls processFlappingMovement in aiStep

  auto sawFlapFrom = [&](const Entity *e) {
    return std::any_of(events.begin(), events.end(), [&](const RecordedEvent &ev) {
      return ev.id == GameEventId::Flap && ev.sourceEntity == e;
    });
  };
  assert(sawFlapFrom(parrot.get()));
  assert(sawFlapFrom(bee.get()));
  assert(sawFlapFrom(bat.get()));
  assert(sawFlapFrom(allay.get()));
  assert(sawFlapFrom(phantom.get()));
  assert(sawFlapFrom(vex.get()));
  assert(sawFlapFrom(dragon.get()));
}

void testElytraGlideEmitter() {
  World world;
  loadFloor(world);

  const Pos sensorPos{0, 64, 0};
  resetSensor(world, sensorPos);
  auto sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(sensorBe != nullptr);

  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  auto player = std::make_shared<ServerPlayer>(world, Vec3{3.5, 66.0, 0.5});
  player->id = world.nextEntityId++;
  player->creative = true;
  player->onGround = false;
  player->setItemSlot(EquipmentSlot::Chest, itemStack("minecraft:elytra", 1));
  world.addEntity(player);
  assert(player->tryToStartFallFlying(world));

  // Ticks 1..9 should not emit ElytraGlide; tick 10 emits it.
  for (int i = 0; i < 9; ++i) {
    player->setPos(3.5, 66.0, 0.5);
    player->setDeltaMovement(0.0, 0.0, 0.0);
    world.tick();
  }
  assert(std::none_of(events.begin(), events.end(), [](const RecordedEvent &e) {
    return e.id == GameEventId::ElytraGlide;
  }));

  player->setPos(3.5, 66.0, 0.5);
  player->setDeltaMovement(0.0, 0.0, 0.0);
  world.tick();
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::ElytraGlide && e.sourceEntity == player.get();
  }));

  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 4);
  assert(world.getBlock(sensorPos).block().getAnalogOutputSignal(
             world, sensorPos, world.getBlock(sensorPos), Direction::North) == 4);
}

void testInstrumentPlayEmitter() {
  World world;
  loadFloor(world);

  const Pos sensorPos{0, 64, 0};
  resetSensor(world, sensorPos);
  auto sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(sensorBe != nullptr);

  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  auto player = std::make_shared<ServerPlayer>(world, Vec3{3.5, 64.0, 0.5});
  player->id = world.nextEntityId++;
  world.addEntity(player);

  ItemStack horn = itemStack("minecraft:goat_horn", 1);
  ItemUseParams params;
  params.eyePos = player->eyePosition();
  params.player = player.get();
  params.mainHand = true;
  const ItemUseResult res = useItemInAir(world, horn, params);
  assert(res.consumesAction());
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::InstrumentPlay &&
           e.sourceEntity == player.get();
  }));

  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 3);
  assert(world.getBlock(sensorPos).block().getAnalogOutputSignal(
             world, sensorPos, world.getBlock(sensorPos), Direction::North) == 3);
}

void testLightningStrikeEmitter() {
  World world;
  loadFloor(world);

  const Pos sensorPos{0, 64, 0};
  resetSensor(world, sensorPos);
  auto sensorBe = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
  assert(sensorBe != nullptr);

  std::vector<RecordedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  auto bolt = std::make_shared<LightningBolt>();
  bolt->id = world.nextEntityId++;
  bolt->setPos(4.5, 64.0, 0.5);
  bolt->visualOnly = true;
  world.addEntity(bolt);
  world.tick(); // life == 2 -> emits LightningStrike
  assert(std::any_of(events.begin(), events.end(), [&](const RecordedEvent &e) {
    return e.id == GameEventId::LightningStrike &&
           e.sourceEntity == bolt.get();
  }));

  tickWorld(world, 6);
  assert(world.getBlock(sensorPos).getView("sculk_sensor_phase") == "active");
  assert(sensorBe->lastVibrationFrequency == 14);
  assert(world.getBlock(sensorPos).block().getAnalogOutputSignal(
             world, sensorPos, world.getBlock(sensorPos), Direction::North) ==
         14);
}

} // namespace

int main() {
  testMovementEmissionOverrides();
  testStepAndSculkSensorAndDampening();
  testSwimEmitter();
  testSplashEmitter();
  testFlapEmitters();
  testElytraGlideEmitter();
  testInstrumentPlayEmitter();
  testLightningStrikeEmitter();
  return 0;
}
