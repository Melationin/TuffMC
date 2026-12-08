#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

using namespace tuff;

namespace blocks {

// 走方块侧槽位求模拟输出（`Block.getAnalogOutputSignal`），
// 与比较器读取路径一致。
int analogSignalOf(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  return state.block().getAnalogOutputSignal(world, pos, state,
                                             Direction::North);
}

} // namespace blocks

namespace {

static_assert(sizeof(BlockState) == 16 && alignof(BlockState) == 8,
              "BlockState must remain 16 bytes");
static_assert(!std::is_polymorphic_v<Block>, "Block must remain zero-vtable");

void testSignalAndAnalogDispatch() {
  World world;
  world.loadChunk(0, 0);

  // Signal sources
  assert(Blocks::REDSTONE_BLOCK.isSignalSource(world,
                                               Blocks::REDSTONE_BLOCK.defaultState()));
  assert(Blocks::REDSTONE_BLOCK.getSignal(
             world, {0, 64, 0}, Blocks::REDSTONE_BLOCK.defaultState(),
             Direction::North) == 15);
  assert(Blocks::REDSTONE_BLOCK.getDirectSignal(
             world, {0, 64, 0}, Blocks::REDSTONE_BLOCK.defaultState(),
             Direction::North) == 0);
  assert(!Blocks::STONE.isSignalSource(world, Blocks::STONE.defaultState()));
  assert(Blocks::STONE.getSignal(world, {0, 64, 0}, Blocks::STONE.defaultState(),
                                 Direction::Up) == 0);

  // Redstone wire respects wireShouldSignal()
  const BlockState wire = Blocks::REDSTONE_WIRE.defaultState().with("power", "9");
  world.setWireShouldSignal(true);
  assert(Blocks::REDSTONE_WIRE.isSignalSource(world, wire));
  assert(Blocks::REDSTONE_WIRE.getSignal(world, {1, 64, 1}, wire,
                                         Direction::Up) == 9);
  world.setWireShouldSignal(false);
  assert(!Blocks::REDSTONE_WIRE.isSignalSource(world, wire));
  assert(Blocks::REDSTONE_WIRE.getSignal(world, {1, 64, 1}, wire,
                                         Direction::Up) == 0);
  world.setWireShouldSignal(true);

  // Indirect neighbour shape hook bound on REDSTONE_WIRE only
  assert(Blocks::REDSTONE_WIRE.behaviours().updateIndirectNeighbourShapes !=
         nullptr);
  assert(Blocks::STONE.behaviours().updateIndirectNeighbourShapes == nullptr);

  // Analog output signals
  assert(!Blocks::STONE.hasAnalogOutputSignal());
  assert(Blocks::CAULDRON.hasAnalogOutputSignal());
  assert(Blocks::CAULDRON.getAnalogOutputSignal(
             world, {0, 64, 0}, Blocks::CAULDRON.defaultState(),
             Direction::North) == 0);
  assert(Blocks::LAVA_CAULDRON.hasAnalogOutputSignal());
  assert(Blocks::LAVA_CAULDRON.getAnalogOutputSignal(
             world, {0, 64, 0}, Blocks::LAVA_CAULDRON.defaultState(),
             Direction::North) == 3);
  assert(Blocks::WATER_CAULDRON.getAnalogOutputSignal(
             world, {0, 64, 0},
             Blocks::WATER_CAULDRON.defaultState().with("level", "2"),
             Direction::North) == 2);
  assert(Blocks::COMPOSTER.getAnalogOutputSignal(
             world, {0, 64, 0},
             Blocks::COMPOSTER.defaultState().with("level", "6"),
             Direction::North) == 6);
  assert(Blocks::CAKE.getAnalogOutputSignal(
             world, {0, 64, 0}, Blocks::CAKE.defaultState().with("bites", "2"),
             Direction::North) == 10);
  assert(Blocks::RESPAWN_ANCHOR.getAnalogOutputSignal(
             world, {0, 64, 0},
             Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "3"),
             Direction::North) == 11);
  assert(Blocks::COPPER_BULB.getAnalogOutputSignal(
             world, {0, 64, 0},
             Blocks::COPPER_BULB.defaultState().with("lit", "true"),
             Direction::North) == 15);
  assert(Blocks::END_PORTAL_FRAME.getAnalogOutputSignal(
             world, {0, 64, 0},
             Blocks::END_PORTAL_FRAME.defaultState().with("eye", "true"),
             Direction::North) == 15);

  // Container analog output via Block::getAnalogOutputSignal
  const Pos barrelPos{3, 64, 3};
  world.setBlock(barrelPos, Blocks::BARREL.defaultState(), 3);
  auto be = world.containerEntity(barrelPos);
  assert(be != nullptr);
  be->setItem(0, itemStack("minecraft:stone", 64));
  assert(Blocks::BARREL.hasAnalogOutputSignal());
  assert(Blocks::BARREL.getAnalogOutputSignal(
             world, barrelPos, world.getBlock(barrelPos), Direction::North) > 0);
}

void testEntityInsideAndStepOnDispatch() {
  World world;
  world.loadChunk(0, 0);

  // entityInside: cactus hurts living entity, cobweb sets stuck speed, powder snow freezes
  world.rawSetBlock({4, 63, 4}, Blocks::STONE.defaultState());
  world.rawSetBlock({4, 64, 4}, Blocks::CACTUS.defaultState());
  auto zombie = std::make_unique<Mob>("minecraft:zombie");
  zombie->setPos(4.5, 64.0, 4.5);
  const float hpBefore = zombie->health();
  StepBasedInsideBlockEffectApplier collector;
  Blocks::CACTUS.entityInside(world, {4, 64, 4}, Blocks::CACTUS.defaultState(),
                              *zombie, collector, true);
  assert(zombie->health() < hpBefore);

  // stepOn: non-player entity (Mob) stepping on REDSTONE_ORE lights it up (vanilla RedStoneOreBlock.stepOn)
  const Pos orePos{6, 63, 6};
  const Pos deepOrePos{7, 63, 6};
  world.rawSetBlock(orePos, Blocks::REDSTONE_ORE.defaultState());
  world.rawSetBlock(deepOrePos, Blocks::DEEPSLATE_REDSTONE_ORE.defaultState());
  assert(!litOf(world.getBlock(orePos)));
  auto mobEntity = world.addEntity(std::make_shared<Mob>("minecraft:zombie"));
  Entity *mobPtr = mobEntity.get();
  mobPtr->setPos(6.5, 64.0, 6.5);
  mobPtr->onGround = true;
  mobPtr->applyEffectsFromBlocks(world, {6.5, 64.0, 6.5}, {6.5, 64.0, 6.5});
  assert(litOf(world.getBlock(orePos)));
  assert(!world.hasScheduledTick(orePos, Blocks::REDSTONE_ORE));

  // Deepslate redstone ore via non-player entity
  mobPtr->setPos(7.5, 64.0, 6.5);
  mobPtr->applyEffectsFromBlocks(world, {7.5, 64.0, 6.5}, {7.5, 64.0, 6.5});
  assert(litOf(world.getBlock(deepOrePos)));

  // ServerPlayer sneaking does NOT light redstone ore; standing DOES via applyClientMovement
  const Pos playerOrePos{8, 63, 6};
  world.rawSetBlock(playerOrePos, Blocks::REDSTONE_ORE.defaultState());
  auto playerEntity = world.addEntity(std::make_shared<ServerPlayer>(
      world, Vec3{8.5, 64.0, 6.5}, "Tester"));
  auto *player = static_cast<ServerPlayer *>(playerEntity.get());
  player->setShiftKeyDown(true);
  player->applyClientMovement(world, {8.5, 64.0, 6.5}, 0.0f, 0.0f, true);
  assert(!litOf(world.getBlock(playerOrePos)));
  player->setShiftKeyDown(false);
  player->applyClientMovement(world, {8.5, 64.0, 6.5}, 0.0f, 0.0f, true);
  assert(litOf(world.getBlock(playerOrePos)));

  // Slime block stepOn slows horizontal movement when |vy| < 0.1 and not discrete
  const Pos slimePos{9, 63, 6};
  world.rawSetBlock(slimePos, Blocks::SLIME_BLOCK.defaultState());
  mobPtr->setPos(9.5, 64.0, 6.5);
  mobPtr->deltaMovement = {1.0, 0.0, 0.5};
  mobPtr->onGround = true;
  Blocks::SLIME_BLOCK.stepOn(world, slimePos, Blocks::SLIME_BLOCK.defaultState(),
                             *mobPtr);
  assert(std::abs(mobPtr->deltaMovement.x - 0.4) < 1e-6);
  assert(std::abs(mobPtr->deltaMovement.z - 0.2) < 1e-6);
}

void testFallOnAndBounceDispatch() {
  World world;
  world.loadChunk(0, 0);

  auto makeMob = [&]() {
    auto m = std::make_unique<Mob>("minecraft:zombie");
    m->setHealth(20.0f);
    m->invulnerableTime = 0;
    return m;
  };

  // Slime negates fall damage when not crouching
  auto m1 = makeMob();
  Blocks::SLIME_BLOCK.fallOn(world, {0, 63, 0},
                             Blocks::SLIME_BLOCK.defaultState(), *m1, 10.0);
  assert(m1->health() == 20.0f);

  // Hay reduces fall damage to 20%
  auto m2 = makeMob();
  Blocks::HAY_BLOCK.fallOn(world, {0, 63, 0}, Blocks::HAY_BLOCK.defaultState(),
                           *m2, 13.0);
  // floor(ceil(13 - 3) * 0.2) = 2 damage -> 18 health
  assert(m2->health() > 15.0f && m2->health() < 20.0f);

  // Bed reduces fall damage to 50%
  auto m3 = makeMob();
  Blocks::RED_BED.fallOn(world, {0, 63, 0}, Blocks::RED_BED.defaultState(), *m3,
                         13.0);
  assert(m3->health() < m2->health() && m3->health() > 10.0f);

  // Pointed dripstone tip pointing up deals 2x damage on fallDistance + 2.5
  auto m4 = makeMob();
  const BlockState tipUp = Blocks::POINTED_DRIPSTONE.defaultState()
                               .with("vertical_direction", "up")
                               .with("thickness", "tip");
  Blocks::POINTED_DRIPSTONE.fallOn(world, {0, 63, 0}, tipUp, *m4, 6.0);
  assert(m4->health() < 10.0f);

  // updateEntityMovementAfterFallOn bounce (SlimeBlock.java: LivingEntity=1.0,
  // non-living=0.8)
  m1->deltaMovement = {0.0, -1.0, 0.0};
  Blocks::SLIME_BLOCK.updateEntityMovementAfterFallOn(world, *m1);
  assert(std::abs(m1->deltaMovement.y - 1.0) < 1e-6);
  ItemEntity bounceItem(world, {0.5, 64.0, 0.5}, ItemStack{});
  bounceItem.deltaMovement = {0.0, -1.0, 0.0};
  Blocks::SLIME_BLOCK.updateEntityMovementAfterFallOn(world, bounceItem);
  assert(std::abs(bounceItem.deltaMovement.y - 0.8) < 1e-6);
  m1->deltaMovement = {0.0, -1.0, 0.0};
  Blocks::STONE.updateEntityMovementAfterFallOn(world, *m1);
  assert(m1->deltaMovement.y == 0.0);
}

void testProjectileHitDispatch() {
  World world;
  world.loadChunk(0, 0);

  // Target block hit by arrow
  const Pos targetPos{2, 64, 2};
  world.rawSetBlock(targetPos, Blocks::TARGET.defaultState());
  Arrow arrow;
  BlockHitResult hit;
  hit.hit = true;
  hit.pos = targetPos;
  hit.direction = Direction::North;
  hit.location = {2.5, 64.5, 2.0};
  Blocks::TARGET.onProjectileHit(world, world.getBlock(targetPos), hit, arrow);
  assert(propertyValue(world.getBlock(targetPos), PropertyKind::Power) == 15);
  assert(world.hasScheduledTick(targetPos, Blocks::TARGET));

  // Flaming arrow ignites unlit campfire and unlit candle, and primes TNT
  const Pos campPos{3, 64, 2};
  world.rawSetBlock(campPos,
                    Blocks::CAMPFIRE.defaultState().with("lit", "false"));
  arrow.igniteForTicks(100);
  hit.pos = campPos;
  Blocks::CAMPFIRE.onProjectileHit(world, world.getBlock(campPos), hit, arrow);
  assert(litOf(world.getBlock(campPos)));

  const Pos tntPos{4, 64, 2};
  world.rawSetBlock(tntPos, Blocks::TNT.defaultState());
  hit.pos = tntPos;
  Blocks::TNT.onProjectileHit(world, world.getBlock(tntPos), hit, arrow);
  assert(world.getBlock(tntPos).isAir());

  // Fast ThrownTrident shatters POINTED_DRIPSTONE via onProjectileHit before velocity is zeroed
  const Pos dripPos{8, 64, 2};
  world.rawSetBlock(dripPos, Blocks::POINTED_DRIPSTONE.defaultState());
  auto tridentEntity = world.addEntity(std::make_shared<ThrownTrident>());
  auto *trident = static_cast<ThrownTrident *>(tridentEntity.get());
  trident->setPos(7.5, 64.375, 2.375);
  trident->setDeltaMovement(1.0, 0.0, 0.0);
  trident->tick(world);
  assert(world.getBlock(dripPos).isAir());
}

void testExplosionHitDispatch() {
  World world;
  world.loadChunk(0, 0);

  // Destroy interaction on TNT primes it without dropping item
  const Pos tntPos{2, 64, 10};
  world.rawSetBlock(tntPos, Blocks::TNT.defaultState());
  std::vector<ItemStack> drops;
  ExplosionHitContext destroyCtx;
  destroyCtx.interaction = ExplosionBlockInteraction::Destroy;
  destroyCtx.dropUserData = &drops;
  destroyCtx.onDrop = [](void *ud, Pos, const ItemStack &s) {
    static_cast<std::vector<ItemStack> *>(ud)->push_back(s);
  };
  Blocks::TNT.onExplosionHit(world, tntPos, world.getBlock(tntPos), destroyCtx);
  assert(world.getBlock(tntPos).isAir());
  assert(drops.empty());

  // Destroy interaction on regular block drops item and sets air
  const Pos stonePos{3, 64, 10};
  world.rawSetBlock(stonePos, Blocks::DIRT.defaultState());
  Blocks::DIRT.onExplosionHit(world, stonePos, world.getBlock(stonePos),
                              destroyCtx);
  assert(world.getBlock(stonePos).isAir());
  assert(drops.size() == 1 && drops[0].id() == "minecraft:dirt");

  // TriggerBlock interaction (wind charge)
  ExplosionHitContext triggerCtx;
  triggerCtx.interaction = ExplosionBlockInteraction::TriggerBlock;

  const Pos leverPos{4, 64, 10};
  world.rawSetBlock(leverPos, Blocks::LEVER.defaultState());
  Blocks::LEVER.onExplosionHit(world, leverPos, world.getBlock(leverPos),
                               triggerCtx);
  assert(poweredOf(world.getBlock(leverPos)));

  const Pos ironTrapPos{5, 64, 10};
  world.rawSetBlock(ironTrapPos, Blocks::IRON_TRAPDOOR.defaultState());
  Blocks::IRON_TRAPDOOR.onExplosionHit(
      world, ironTrapPos, world.getBlock(ironTrapPos), triggerCtx);
  assert(!openOf(world.getBlock(ironTrapPos)));

  const Pos oakTrapPos{6, 64, 10};
  world.rawSetBlock(oakTrapPos, Blocks::OAK_TRAPDOOR.defaultState());
  Blocks::OAK_TRAPDOOR.onExplosionHit(
      world, oakTrapPos, world.getBlock(oakTrapPos), triggerCtx);
  assert(openOf(world.getBlock(oakTrapPos)));

  const Pos candlePos{7, 64, 10};
  world.rawSetBlock(candlePos,
                    Blocks::WHITE_CANDLE.defaultState().with("lit", "true"));
  Blocks::WHITE_CANDLE.onExplosionHit(
      world, candlePos, world.getBlock(candlePos), triggerCtx);
  assert(!litOf(world.getBlock(candlePos)));
}

void testPrecipitationDispatch() {
  World world;
  world.loadChunk(0, 0);

  const Pos rainPos{10, 64, 10};
  world.rawSetBlock(rainPos, Blocks::CAULDRON.defaultState());
  // Run until random 5% fill triggers (deterministic seeded RNG)
  for (int i = 0; i < 400 && world.getBlock(rainPos).is(Blocks::CAULDRON); ++i)
    Blocks::CAULDRON.handlePrecipitation(world, rainPos,
                                         world.getBlock(rainPos),
                                         Precipitation::Rain);
  assert(world.getBlock(rainPos).is(Blocks::WATER_CAULDRON));
  for (int i = 0;
       i < 400 &&
       propertyValue(world.getBlock(rainPos), PropertyKind::Level, 1) == 1;
       ++i) {
    Blocks::WATER_CAULDRON.handlePrecipitation(
        world, rainPos, world.getBlock(rainPos), Precipitation::Rain);
  }
  assert(propertyValue(world.getBlock(rainPos), PropertyKind::Level, 1) == 2);

  const Pos snowPos{11, 64, 10};
  world.rawSetBlock(snowPos, Blocks::CAULDRON.defaultState());
  for (int i = 0; i < 400 && world.getBlock(snowPos).is(Blocks::CAULDRON); ++i)
    Blocks::CAULDRON.handlePrecipitation(world, snowPos,
                                         world.getBlock(snowPos),
                                         Precipitation::Snow);
  assert(world.getBlock(snowPos).is(Blocks::POWDER_SNOW_CAULDRON));
}

void testInteractionPlacementSurvivalAndBonemeal() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({2, 63, 2}, Blocks::STONE.defaultState());

  // useWithoutItem + callbacks (container & bed)
  bool openedContainer = false;
  bool sleptInBed = false;
  BlockUseContext useCtx;
  useCtx.playerHorizontalFacing = Direction::South;
  useCtx.userData = &openedContainer;
  useCtx.openContainer = [](void *ud, Pos, const BlockState &) {
    *static_cast<bool *>(ud) = true;
  };
  assert(Blocks::CHEST.useWithoutItem(world, {2, 64, 2},
                                      Blocks::CHEST.defaultState(), useCtx));
  assert(openedContainer);

  useCtx.userData = &sleptInBed;
  useCtx.sleepInBed = [](void *ud, Pos) { *static_cast<bool *>(ud) = true; };
  assert(Blocks::RED_BED.useWithoutItem(world, {2, 64, 2},
                                        Blocks::RED_BED.defaultState(), useCtx));
  assert(sleptInBed);

  // Composter useItemOn + useWithoutItem
  const Pos compPos{2, 64, 2};
  world.rawSetBlock(compPos, Blocks::COMPOSTER.defaultState());
  ItemStack pie = itemStack("minecraft:pumpkin_pie", 1);
  useCtx.heldItem = &pie;
  assert(Blocks::COMPOSTER.useItemOn(world, compPos, world.getBlock(compPos),
                                     useCtx));
  assert(propertyValue(world.getBlock(compPos), PropertyKind::Level) == 1);
  world.rawSetBlock(compPos,
                    Blocks::COMPOSTER.defaultState().with("level", "8"));
  assert(Blocks::COMPOSTER.useWithoutItem(world, compPos,
                                          world.getBlock(compPos), useCtx));
  assert(propertyValue(world.getBlock(compPos), PropertyKind::Level) == 0);

  // canBeReplaced: snow layers & slab merge
  assert(Blocks::SNOW.canBeReplaced(
      Blocks::SNOW.defaultState().with("layers", "1"), BlockPlaceContext{}));
  assert(!Blocks::SNOW.canBeReplaced(
      Blocks::SNOW.defaultState().with("layers", "2"), BlockPlaceContext{}));

  ItemStack slabItem = itemStack("minecraft:oak_slab", 1);
  BlockPlaceContext slabCtx;
  slabCtx.clickedFace = Direction::Up;
  slabCtx.hitY = 0.5;
  slabCtx.replacingClickedOnBlock = true;
  slabCtx.heldItem = &slabItem;
  assert(Blocks::OAK_SLAB.canBeReplaced(
      Blocks::OAK_SLAB.defaultState().with("type", "bottom"), slabCtx));
  assert(!Blocks::OAK_SLAB.canBeReplaced(
      Blocks::OAK_SLAB.defaultState().with("type", "double"), slabCtx));

  // getStateForPlacement: observer vs generic facing + double slab merge + redstone lamp
  BlockPlaceContext placeCtx;
  placeCtx.clickedPos = {3, 63, 3};
  placeCtx.targetPos = {3, 64, 3};
  placeCtx.clickedFace = Direction::Up;
  placeCtx.horizontalFacing = Direction::South;
  placeCtx.playerYaw = 0.0f;   // looking South
  placeCtx.playerPitch = 0.0f; // horizontal
  auto obsState = Blocks::OBSERVER.getStateForPlacement(world, placeCtx);
  assert(obsState.has_value() && obsState->getView("facing") == "south");
  auto furnState = Blocks::FURNACE.getStateForPlacement(world, placeCtx);
  assert(furnState.has_value() && furnState->getView("facing") == "north");

  world.rawSetBlock({3, 64, 3},
                    Blocks::OAK_SLAB.defaultState()
                        .with("type", "bottom")
                        .with("waterlogged", "true"));
  auto mergedSlab = Blocks::OAK_SLAB.getStateForPlacement(world, placeCtx);
  assert(mergedSlab.has_value() && mergedSlab->getView("type") == "double" &&
         !waterloggedOf(*mergedSlab));

  // canSurvive
  world.rawSetBlock({4, 63, 4}, Blocks::STONE.defaultState());
  assert(Blocks::WHITE_CARPET.canSurvive(world, {4, 64, 4},
                                         Blocks::WHITE_CARPET.defaultState()));
  assert(!Blocks::WHITE_CARPET.canSurvive(world, {4, 66, 4},
                                          Blocks::WHITE_CARPET.defaultState()));

  // playerWillDestroy on PISTON_HEAD removes matching extended base in creative mode
  const Pos basePos{6, 64, 6};
  const Pos headPos{7, 64, 6};
  world.rawSetBlock(basePos, Blocks::PISTON.defaultState()
                                 .with("facing", "east")
                                 .with("extended", "true"));
  world.rawSetBlock(headPos, Blocks::PISTON_HEAD.defaultState()
                                 .with("facing", "east")
                                 .with("type", "normal"));
  Blocks::PISTON_HEAD.playerWillDestroy(world, headPos, world.getBlock(headPos),
                                        false);
  assert(world.getBlock(basePos).is(Blocks::PISTON));
  Blocks::PISTON_HEAD.playerWillDestroy(world, headPos, world.getBlock(headPos),
                                        true);
  assert(world.getBlock(basePos).isAir());

  // performBonemeal
  //
  // Batch 2 起骨粉改为 `BonemealableBlock` 的两段式契约：
  //   `isValidBonemealTarget` -> `isBonemealSuccess` -> `performBonemeal`
  // `performBonemeal` 本身不再做「是否可催熟」的守卫（原版 `CropBlock` 也不做），
  // 因此这里同步改成先断言两段判定，再断言执行结果。
  const Pos wheatPos{8, 64, 8};
  world.rawSetBlock(wheatPos, Blocks::WHEAT.defaultState().with("age", "0"));
  assert(Blocks::WHEAT.isValidBonemealTarget(world, wheatPos,
                                             world.getBlock(wheatPos)));
  assert(Blocks::WHEAT.isBonemealSuccess(world, world.random, wheatPos,
                                         world.getBlock(wheatPos)));
  assert(Blocks::WHEAT.performBonemeal(world, wheatPos, world.getBlock(wheatPos)));
  assert(propertyValue(world.getBlock(wheatPos), PropertyKind::Age) > 0);

  // 满龄作物：`isValidBonemealTarget` 为 false（`CropBlock.java:173-176`）。
  world.rawSetBlock(wheatPos, Blocks::WHEAT.defaultState().with("age", "7"));
  assert(!Blocks::WHEAT.isValidBonemealTarget(world, wheatPos,
                                              world.getBlock(wheatPos)));

  // 未实现 `BonemealableBlock` 的方块三段全部为 false。
  world.rawSetBlock(wheatPos, Blocks::STONE.defaultState());
  assert(!Blocks::STONE.isValidBonemealTarget(world, wheatPos,
                                              world.getBlock(wheatPos)));
  assert(!Blocks::STONE.performBonemeal(world, wheatPos,
                                        world.getBlock(wheatPos)));

  const Pos vinePos{9, 64, 8};
  world.rawSetBlock(vinePos,
                    Blocks::CAVE_VINES.defaultState().with("berries", "false"));
  assert(Blocks::CAVE_VINES.isValidBonemealTarget(world, vinePos,
                                                  world.getBlock(vinePos)));
  assert(Blocks::CAVE_VINES.performBonemeal(world, vinePos,
                                            world.getBlock(vinePos)));
  assert(world.getBlock(vinePos).getView("berries") == "true");
  // 已有浆果时不可再催熟。
  assert(!Blocks::CAVE_VINES.isValidBonemealTarget(world, vinePos,
                                                   world.getBlock(vinePos)));
}

void testPushReactionEnumAndClassFlags() {
  // PushReaction enum parity
  assert(Blocks::STONE.metadata().pushReaction == PushReaction::Normal);
  assert(Blocks::TORCH.metadata().pushReaction == PushReaction::Destroy);
  assert(Blocks::WHITE_SHULKER_BOX.metadata().pushReaction ==
         PushReaction::Destroy);
  assert(Blocks::ANVIL.metadata().pushReaction == PushReaction::Block);
  assert(Blocks::BARRIER.metadata().pushReaction == PushReaction::Block);
  assert(Blocks::PISTON_HEAD.metadata().pushReaction == PushReaction::Block);
  assert(Blocks::WHITE_GLAZED_TERRACOTTA.metadata().pushReaction ==
         PushReaction::PushOnly);

  for (PushReaction r : {PushReaction::Normal, PushReaction::Destroy,
                         PushReaction::Block, PushReaction::Ignore,
                         PushReaction::PushOnly}) {
    assert(parsePushReaction(pushReactionName(r)) == r);
  }

  // Class flags parity for Wool, IronBars, Flower, Sapling
  assert(isWoolBlock(Blocks::WHITE_WOOL.defaultState()));
  assert(isWoolBlock(Blocks::BLACK_WOOL.defaultState()));
  assert(!isWoolBlock(Blocks::WHITE_CARPET.defaultState()));
  assert(isIronBarsBlock(Blocks::IRON_BARS.defaultState()));
  assert(isIronBarsBlock(Blocks::GLASS_PANE.defaultState()));
  assert(isIronBarsBlock(Blocks::RED_STAINED_GLASS_PANE.defaultState()));
  assert(isIronBarsBlock(Blocks::WAXED_OXIDIZED_COPPER_BARS.defaultState()));
  assert(!isIronBarsBlock(Blocks::GLASS.defaultState()));
  assert(Blocks::DANDELION.isFlower());
  assert(Blocks::OPEN_EYEBLOSSOM.isFlower());
  assert(Blocks::CLOSED_EYEBLOSSOM.isFlower());
  assert(Blocks::OAK_SAPLING.isSapling());
  assert(Blocks::MANGROVE_PROPAGULE.isSapling());
  assert(!Blocks::AZALEA.isSapling());

  // CandleCake & Sign class flags
  assert(Blocks::CANDLE_CAKE.isCandleCake());
  assert(Blocks::WHITE_CANDLE_CAKE.isCandleCake());
  assert(Blocks::BLACK_CANDLE_CAKE.isCandleCake());
  assert(!Blocks::CAKE.isCandleCake());
  assert(!Blocks::WHITE_CANDLE.isCandleCake());
  assert(Blocks::OAK_SIGN.isSign());
  assert(Blocks::OAK_WALL_SIGN.isSign());
  assert(Blocks::OAK_HANGING_SIGN.isSign());
  assert(Blocks::OAK_WALL_HANGING_SIGN.isSign());
  assert(Blocks::BAMBOO_HANGING_SIGN.isSign());
  assert(!Blocks::OAK_PLANKS.isSign());
}

// Batch 1 A3：比较器模拟输出补齐（逐条对照 26.1 源码）。
void testAnalogOutputFurnacesStatueAndCandleCake() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{2, 64, 2};
  const Direction dir = Direction::North;

  // AbstractFurnaceBlock.getAnalogOutputSignal：
  // AbstractContainerMenu.getRedstoneSignalFromBlockEntity -> 容器信号。
  for (const Block *furnace :
       {&Blocks::FURNACE, &Blocks::SMOKER, &Blocks::BLAST_FURNACE}) {
    assert(furnace->hasAnalogOutputSignal());
    world.setBlock(pos, furnace->defaultState(), 3);
    assert(furnace->getAnalogOutputSignal(world, pos, world.getBlock(pos),
                                          dir) == 0);
  }
  // 空熔炉读 0；放入满堆叠后应为非零容器信号（公式见 containers.cpp）。
  world.setBlock(pos, Blocks::FURNACE.defaultState(), 3);
  auto be = world.getBlockEntity(pos);
  assert(be && be->type == BlockEntityType::Furnace);
  auto *furnaceBe = blockEntityCast<AbstractFurnaceBlockEntity>(be.get());
  assert(furnaceBe != nullptr);
  furnaceBe->setItem(0, itemStack("minecraft:iron_ore", 64));
  const int filled = Blocks::FURNACE.getAnalogOutputSignal(
      world, pos, world.getBlock(pos), dir);
  assert(filled > 0 && filled <= 15);
  assert(filled ==
         containerComparatorSignal(world, pos, world.getBlock(pos)));
  furnaceBe->setItem(0, ItemStack{});
  assert(Blocks::FURNACE.getAnalogOutputSignal(world, pos,
                                               world.getBlock(pos), dir) == 0);
}

// CopperGolemStatueBlock.getAnalogOutputSignal == Pose.ordinal() + 1。
void testAnalogOutputCopperGolemStatue() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{3, 64, 3};
  const char *poses[] = {"standing", "sitting", "running", "star"};
  for (int i = 0; i < 4; ++i) {
    const BlockState state = Blocks::COPPER_GOLEM_STATUE.defaultState().with(
        "copper_golem_pose", poses[i]);
    world.setBlock(pos, state, 3);
    assert(Blocks::COPPER_GOLEM_STATUE.hasAnalogOutputSignal());
    assert(Blocks::COPPER_GOLEM_STATUE.getAnalogOutputSignal(
               world, pos, state, Direction::North) == i + 1);
  }
  // 所有氧化变体都绑定同一个公式。
  for (const Block *statue : {&Blocks::EXPOSED_COPPER_GOLEM_STATUE,
                              &Blocks::WEATHERED_COPPER_GOLEM_STATUE,
                              &Blocks::OXIDIZED_COPPER_GOLEM_STATUE}) {
    assert(statue->hasAnalogOutputSignal());
    const BlockState state =
        statue->defaultState().with("copper_golem_pose", "star");
    assert(statue->getAnalogOutputSignal(world, pos, state,
                                         Direction::North) == 4);
  }
}

// CandleCakeBlock.getAnalogOutputSignal == CakeBlock.FULL_CAKE_SIGNAL == 14。
void testAnalogOutputCandleCake() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 4};
  for (const Block *cake :
       {&Blocks::CANDLE_CAKE, &Blocks::WHITE_CANDLE_CAKE,
        &Blocks::BLACK_CANDLE_CAKE, &Blocks::RED_CANDLE_CAKE}) {
    assert(cake->isCandleCake());
    assert(cake->hasAnalogOutputSignal());
    world.setBlock(pos, cake->defaultState(), 3);
    assert(cake->getAnalogOutputSignal(world, pos, world.getBlock(pos),
                                       Direction::North) == 14);
  }
  // 完整蛋糕本身也是 14（getOutputSignal(0) == (7 - 0) * 2）。
  world.setBlock(pos, Blocks::CAKE.defaultState(), 3);
  assert(Blocks::CAKE.getAnalogOutputSignal(world, pos, world.getBlock(pos),
                                            Direction::North) == 14);
}

// Batch 5：讲台 / 唱片机 / 雕纹书架 / 饰纹陶罐的模拟输出已接线，
// 每一位都要按各自的原版公式求值（而不是笼统地"非零"）。
void testAnalogOutputBatch5StorageTypes() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 4};

  // --- 雕纹书架：`ChiseledBookShelfBlockEntity.getLastInteractedSlot() + 1` ---
  world.setBlock(pos, Blocks::CHISELED_BOOKSHELF.defaultState(), 3);
  auto bookshelf =
      world.getBlockEntity<ChiseledBookShelfBlockEntity>(pos);
  assert(bookshelf != nullptr);
  // 刚放置时 lastInteractedSlot == -1 → 信号 0（原版 0 表示"没有交互过"）。
  assert(bookshelf->lastInteractedSlot == -1);
  assert(blocks::analogSignalOf(world, pos) == 0);
  bookshelf->lastInteractedSlot = 0;
  assert(blocks::analogSignalOf(world, pos) == 1);
  bookshelf->lastInteractedSlot = 5;
  assert(blocks::analogSignalOf(world, pos) == 6);

  // --- 饰纹陶罐：`getRedstoneSignalFromContainer` 的单格版本 ---
  world.setBlock({5, 64, 4}, Blocks::DECORATED_POT.defaultState(), 3);
  auto pot = world.getBlockEntity<DecoratedPotBlockEntity>({5, 64, 4});
  assert(pot != nullptr);
  assert(pot->comparatorSignal() == 0);
  assert(blocks::analogSignalOf(world, {5, 64, 4}) == 0);
  // 1 个不可堆叠物品 → totalPercent = 1/1 → floor(1*14)+1 = 15。
  pot->item = itemStack("minecraft:diamond_sword", 1);
  assert(pot->comparatorSignal() == 15);
  // 32 个可堆叠到 64 的物品 → totalPercent = 0.5 → floor(7)+1 = 8。
  pot->item = itemStack("minecraft:stone", 32);
  assert(pot->comparatorSignal() == 8);
  assert(blocks::analogSignalOf(world, {5, 64, 4}) == 8);

  // --- 唱片机：`getComparatorOutput()` 取自歌曲注册表项，与播放进度无关 ---
  world.setBlock({6, 64, 4}, Blocks::JUKEBOX.defaultState(), 3);
  auto jukebox = world.getBlockEntity<JukeboxBlockEntity>({6, 64, 4});
  assert(jukebox != nullptr);
  assert(jukebox->getComparatorOutput() == 0);
  ItemStack disc = itemStack("minecraft:music_disc_cat", 1);
  auto components =
      disc.components ? std::make_shared<ItemComponentData>(*disc.components)
                      : std::make_shared<ItemComponentData>();
  nbt::Tag song = nbt::Tag::makeString("minecraft:cat");
  components->extraComponents["minecraft:jukebox_playable"] = std::move(song);
  disc.components = components;
  jukebox->item = disc;
  // `JukeboxSongs.CAT` 的 comparatorOutput == 2。
  assert(jukebox->getComparatorOutput() == 2);
  assert(blocks::analogSignalOf(world, {6, 64, 4}) == 2);
  // 播完也不影响比较器输出（原版公式只看歌曲）。
  jukebox->ticksSinceSongStarted = 100000;
  assert(jukebox->getComparatorOutput() == 2);

  // --- 讲台：`getRedstoneSignal() = floor(pageProgress*14) + (hasBook ? 1 : 0)` ---
  world.setBlock({7, 64, 4}, Blocks::LECTERN.defaultState(), 3);
  auto lectern = world.getBlockEntity<LecternBlockEntity>({7, 64, 4});
  assert(lectern != nullptr);
  // 没有书 → `LecternBlock.getAnalogOutputSignal` 直接返回 0（不看 BE）。
  assert(blocks::analogSignalOf(world, {7, 64, 4}) == 0);
}

// Crafter 模拟输出由 CrafterBlockEntity.getRedstoneSignal 支撑（0..9）。
void testAnalogOutputStillUnmodelled() {
  assert(Blocks::CRAFTER.hasAnalogOutputSignal());
  World world;
  world.loadChunk(0, 0);
  world.setBlock({8, 64, 4}, Blocks::CRAFTER.defaultState(), 3);
  auto crafter = crafterEntityAt(world, {8, 64, 4});
  assert(crafter != nullptr);
  assert(blocks::analogSignalOf(world, {8, 64, 4}) == 0);
  crafter->setSlotState(world, 0, false);
  crafter->setItem(1, itemStack(Items::IRON_INGOT, 1));
  crafter->setChanged(world);
  assert(blocks::analogSignalOf(world, {8, 64, 4}) == 2);
}

// Re-audit fixes: S3C-P1-25 (Slime shift vs crouching pose), S3C-P1-45 (Cactus
// DamageKind::Cactus), S3C-P1-46 (Wind-charge candle extinguish sound + event).
void testS3CReauditEntityBehaviourFixes() {
  World world;
  world.loadChunk(0, 0);

  // S3C-P1-25: Forced crouching pose without Shift key does NOT suppress slime
  // slowdown, fall-damage immunity, or bounce; holding Shift DOES.
  {
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{2.5, 64.0, 2.5}, "SlimeShiftTester");
    player->creative = false;
    player->setPose(Pose::Crouching);
    player->setShiftKeyDown(false);

    // stepOn slowdown still applies when crouching pose without Shift.
    player->deltaMovement = {1.0, 0.0, 0.5};
    Blocks::SLIME_BLOCK.stepOn(world, {2, 63, 2},
                               Blocks::SLIME_BLOCK.defaultState(), *player);
    assert(std::abs(player->deltaMovement.x - 0.4) < 1e-6);

    // Bounce still occurs when crouching pose without Shift.
    player->deltaMovement = {0.0, -1.0, 0.0};
    Blocks::SLIME_BLOCK.updateEntityMovementAfterFallOn(world, *player);
    assert(std::abs(player->deltaMovement.y - 1.0) < 1e-6);

    // Fall damage still negated when crouching pose without Shift.
    player->setHealth(20.0f);
    player->invulnerableTime = 0;
    Blocks::SLIME_BLOCK.fallOn(world, {2, 63, 2},
                               Blocks::SLIME_BLOCK.defaultState(), *player, 10.0);
    assert(player->health() == 20.0f);

    // Holding Shift suppresses slowdown and bounce.
    player->setShiftKeyDown(true);
    player->deltaMovement = {1.0, 0.0, 0.5};
    Blocks::SLIME_BLOCK.stepOn(world, {2, 63, 2},
                               Blocks::SLIME_BLOCK.defaultState(), *player);
    assert(std::abs(player->deltaMovement.x - 1.0) < 1e-6);

    player->deltaMovement = {0.0, -1.0, 0.0};
    Blocks::SLIME_BLOCK.updateEntityMovementAfterFallOn(world, *player);
    assert(player->deltaMovement.y == 0.0);
  }

  // S3C-P1-45: Cactus entityInside uses DamageKind::Cactus.
  {
    auto mob = std::make_shared<Mob>("minecraft:zombie");
    mob->setPos(4.5, 64.0, 4.5);
    StepBasedInsideBlockEffectApplier collector;
    Blocks::CACTUS.entityInside(world, {4, 64, 4},
                                Blocks::CACTUS.defaultState(), *mob, collector,
                                true);
    const DamageSource *lastDmg = mob->getLastDamageSource(world);
    assert(lastDmg != nullptr && lastDmg->kind == DamageKind::Cactus);
  }

  // S3C-P1-46: Wind-charge explosion extinguishing a lit candle plays
  // minecraft:block.candle.extinguish and emits GameEventId::BlockChange.
  {
    std::vector<std::string> sounds;
    std::vector<std::pair<GameEventId, Entity *>> events;
    world.observers().soundObserver = [&](const SoundBroadcast &s) {
      sounds.push_back(s.soundId);
    };
    world.observers().gameEventObserver =
        [&](GameEventId id, Vec3, const GameEventContext &ctx) {
          events.emplace_back(id, ctx.sourceEntity);
        };
    const Pos candlePos{6, 64, 6};
    world.rawSetBlock(candlePos,
                      Blocks::CANDLE.defaultState().with("lit", "true"));
    ExplosionHitContext triggerCtx;
    triggerCtx.interaction = ExplosionBlockInteraction::TriggerBlock;
    Blocks::CANDLE.onExplosionHit(world, candlePos, world.getBlock(candlePos),
                                  triggerCtx);
    assert(!litOf(world.getBlock(candlePos)));
    bool sawSound = false;
    for (const auto &id : sounds) {
      if (id == "minecraft:block.candle.extinguish")
        sawSound = true;
    }
    assert(sawSound);
    bool sawEvent = false;
    for (const auto &[id, src] : events) {
      if (id == GameEventId::BlockChange && src == nullptr)
        sawEvent = true;
    }
    assert(sawEvent);
    world.observers().soundObserver = {};
    world.observers().gameEventObserver = {};
  }
}
} // namespace

int main() {
  testSignalAndAnalogDispatch();
  testEntityInsideAndStepOnDispatch();
  testFallOnAndBounceDispatch();
  testProjectileHitDispatch();
  testExplosionHitDispatch();
  testPrecipitationDispatch();
  testInteractionPlacementSurvivalAndBonemeal();
  testPushReactionEnumAndClassFlags();
  testAnalogOutputFurnacesStatueAndCandleCake();
  testAnalogOutputCopperGolemStatue();
  testAnalogOutputCandleCake();
  testAnalogOutputBatch5StorageTypes();
  testAnalogOutputStillUnmodelled();
  testS3CReauditEntityBehaviourFixes();
  std::cout << "block_behaviours_tests passed!\n";
  return 0;
}
