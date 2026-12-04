#include "tuff/world/block/block.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

World makeOverworld() {
  World world(-64, 320);
  for (int cx = -1; cx <= 2; ++cx) {
    for (int cz = -1; cz <= 2; ++cz)
      world.loadChunk(cx, cz);
  }
  return world;
}

struct EventRecorder {
  std::vector<SoundBroadcast> sounds;
  std::vector<GameEventId> gameEvents;

  void attach(World &world) {
    world.observers().soundObserver = [this](const SoundBroadcast &s) {
      sounds.push_back(s);
    };
    world.observers().gameEventObserver =
        [this](GameEventId id, Vec3, const GameEventContext &) {
          gameEvents.push_back(id);
        };
  }

  void clear() {
    sounds.clear();
    gameEvents.clear();
  }

  bool hasSound(std::string_view id) const {
    for (const auto &s : sounds) {
      if (s.soundId == id)
        return true;
    }
    return false;
  }

  bool hasGameEvent(GameEventId id) const {
    for (const GameEventId ev : gameEvents) {
      if (ev == id)
        return true;
    }
    return false;
  }
};

std::vector<ItemStack> collectItemDrops(World &world, Pos center,
                                        int radius = 3) {
  const Aabb box{static_cast<double>(center.x - radius),
                 static_cast<double>(center.y - radius),
                 static_cast<double>(center.z - radius),
                 static_cast<double>(center.x + radius + 1),
                 static_cast<double>(center.y + radius + 1),
                 static_cast<double>(center.z + radius + 1)};
  std::vector<ItemStack> out;
  for (Entity *e : world.entitiesIn(box)) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e); ie && !ie->isRemoved())
      out.push_back(ie->item);
  }
  return out;
}

class CopperRandomTickBridge final : public RandomTickAccess {
public:
  explicit CopperRandomTickBridge(World &world) : world_(world) {}

  BlockState getBlock(Pos pos) const override { return world_.getBlock(pos); }
  std::optional<bool> isFullFluid(Pos) const override { return false; }
  std::optional<bool> isWaterFluid(Pos) const override { return false; }
  std::optional<int> lightBlockIntoUp(BlockState, Pos) const override {
    return 0;
  }
  std::optional<int> maxLocalRawBrightness(Pos) const override { return 15; }
  std::optional<bool> isSnowySetting(Pos) const override { return false; }
  void setBlockAndUpdate(Pos pos, BlockState state) override {
    world_.setBlock(pos, state, 3, 512);
  }
  void setBlock(Pos pos, BlockState state, int flags) override {
    world_.setBlock(pos, state, flags, 512);
  }
  std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
    return false;
  }

private:
  World &world_;
};

std::uint64_t findCopperOxidationSeed(float secondThreshold = 0.05f) {
  for (std::uint64_t seed = 1; seed < 1000000; ++seed) {
    Random rng(seed);
    if (rng.nextFloat() < 0.05688889f && rng.nextFloat() < secondThreshold)
      return seed;
  }
  throw std::runtime_error("failed to find copper oxidation seed");
}

void placeDoor(World &world, Pos pos, const Block &door,
               const BlockPlaceContext &ctx) {
  const auto placed = door.getStateForPlacement(world, ctx);
  require(placed.has_value(), "door placement expected valid state");
  require(door.canSurvive(world, pos, *placed), "door must survive placement");
  world.setBlock(pos, *placed, 11);
  door.setPlacedBy(world, pos, world.getBlock(pos));
}

// ---------------------------------------------------------------------------
// 1. Doors (17 DoorBlock + 4 WeatheringCopperDoorBlock = 21)
// ---------------------------------------------------------------------------
void testDoorLifecycleRedstoneAndWeathering() {
  World world = makeOverworld();
  EventRecorder rec;
  rec.attach(world);

  const Pos floorPos{4, 63, 4};
  const Pos doorPos{4, 64, 4};
  const Pos abovePos{4, 65, 4};
  world.setBlock(floorPos, Blocks::STONE.defaultState());

  // Placement blocked when upper space is non-replaceable or at world ceiling.
  world.setBlock(abovePos, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = doorPos;
    ctx.clickedPos = floorPos;
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::North;
    require(!Blocks::OAK_DOOR.getStateForPlacement(world, ctx).has_value(),
            "door cannot place when above block is solid");
    ctx.targetPos = Pos{4, 319, 4};
    ctx.clickedPos = Pos{4, 318, 4};
    require(!Blocks::OAK_DOOR.getStateForPlacement(world, ctx).has_value(),
            "door cannot place at top Y limit");
  }
  world.setBlock(abovePos, Blocks::AIR.defaultState());

  // canSurvive requires sturdy floor for lower half.
  require(
      !Blocks::OAK_DOOR.canSurvive(world, {6, 64, 6},
                                   Blocks::OAK_DOOR.defaultState()),
      "door lower half cannot survive over air");

  // Hinge: solid wall on right forces hinge=right; hitX heuristic when equal.
  world.setBlock({5, 64, 4}, Blocks::STONE.defaultState());
  world.setBlock({5, 65, 4}, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = doorPos;
    ctx.clickedPos = floorPos;
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::North;
    const auto st = Blocks::OAK_DOOR.getStateForPlacement(world, ctx);
    require(st.has_value() && st->getView("hinge") == "right",
            "solid wall on right chooses right hinge");
  }
  world.setBlock({5, 64, 4}, Blocks::AIR.defaultState());
  world.setBlock({5, 65, 4}, Blocks::AIR.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = doorPos;
    ctx.clickedPos = floorPos;
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::North;
    ctx.hitX = 0.2;
    const auto leftClick = Blocks::OAK_DOOR.getStateForPlacement(world, ctx);
    require(leftClick.has_value() && leftClick->getView("hinge") == "left",
            "North-facing click on left side chooses left hinge");
    ctx.hitX = 0.8;
    const auto rightClick = Blocks::OAK_DOOR.getStateForPlacement(world, ctx);
    require(rightClick.has_value() && rightClick->getView("hinge") == "right",
            "North-facing click on right side chooses right hinge");

    placeDoor(world, doorPos, Blocks::OAK_DOOR, ctx);
    require(world.getBlock(doorPos).getView("half") == "lower",
            "placed lower half");
    require(world.getBlock(abovePos).is(Blocks::OAK_DOOR) &&
                world.getBlock(abovePos).getView("half") == "upper" &&
                world.getBlock(abovePos).getView("hinge") == "right",
            "setPlacedBy sets matching upper half");

    // Double door: door to the West gets left hinge; door to the East gets right hinge.
    world.setBlock({3, 63, 4}, Blocks::STONE.defaultState());
    BlockPlaceContext leftPairCtx = ctx;
    leftPairCtx.targetPos = {3, 64, 4};
    leftPairCtx.clickedPos = {3, 63, 4};
    const auto leftPairState =
        Blocks::OAK_DOOR.getStateForPlacement(world, leftPairCtx);
    require(leftPairState.has_value() &&
                leftPairState->getView("hinge") == "left",
            "adjacent door on right forces left hinge");

    world.setBlock({5, 63, 4}, Blocks::STONE.defaultState());
    BlockPlaceContext rightPairCtx = ctx;
    rightPairCtx.targetPos = {5, 64, 4};
    rightPairCtx.clickedPos = {5, 63, 4};
    rightPairCtx.hitX = 0.2;
    const auto rightPairState =
        Blocks::OAK_DOOR.getStateForPlacement(world, rightPairCtx);
    require(rightPairState.has_value() &&
                rightPairState->getView("hinge") == "right",
            "adjacent door on left forces right hinge");
  }

  // Hand interaction toggles both halves + GameEvent, IRON_DOOR ignores hand.
  rec.clear();
  BlockUseContext emptyCtx;
  require(Blocks::OAK_DOOR.useWithoutItem(world, doorPos,
                                          world.getBlock(doorPos), emptyCtx),
          "oak door opens by hand");
  require(openOf(world.getBlock(doorPos)) && openOf(world.getBlock(abovePos)),
          "oak door open syncs lower and upper halves");
  require(rec.hasGameEvent(GameEventId::BlockOpen),
          "opening door emits BlockOpen");

  rec.clear();
  require(Blocks::OAK_DOOR.useWithoutItem(world, abovePos,
                                          world.getBlock(abovePos), emptyCtx),
          "oak door closes from upper half");
  require(!openOf(world.getBlock(doorPos)) &&
              !openOf(world.getBlock(abovePos)),
          "oak door close syncs upper to lower");
  require(rec.hasGameEvent(GameEventId::BlockClose),
          "closing door emits BlockClose");

  // Initial placement powered from upper neighbor signal + iron_door behavior.
  const Pos ironFloor{8, 63, 4};
  const Pos ironLower{8, 64, 4};
  const Pos ironUpper{8, 65, 4};
  world.setBlock(ironFloor, Blocks::STONE.defaultState());
  world.setBlock({9, 65, 4}, Blocks::REDSTONE_BLOCK.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = ironLower;
    ctx.clickedPos = ironFloor;
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::East;
    placeDoor(world, ironLower, Blocks::IRON_DOOR, ctx);
    require(poweredOf(world.getBlock(ironLower)) &&
                openOf(world.getBlock(ironLower)) &&
                openOf(world.getBlock(ironUpper)),
            "door placed near upper redstone signal starts powered & open");
    require(!Blocks::IRON_DOOR.useWithoutItem(
                world, ironLower, world.getBlock(ironLower), emptyCtx),
            "iron_door refuses hand use");
  }
  world.setBlock({9, 65, 4}, Blocks::AIR.defaultState());
  require(!poweredOf(world.getBlock(ironLower)) &&
              !openOf(world.getBlock(ironLower)) &&
              !openOf(world.getBlock(ironUpper)),
          "removing redstone closes and unpowers both iron_door halves");

  // Creative breaking upper half suppresses drop on lower half.
  Blocks::OAK_DOOR.playerWillDestroy(world, abovePos, world.getBlock(abovePos),
                                     true);
  world.removeBlock(abovePos);
  require(world.getBlock(doorPos).isAir() &&
              collectItemDrops(world, doorPos, 2).empty(),
          "creative break of upper half clears lower half with no drops");

  // Survival breaking upper half removes lower half cleanly with <= 1 drop.
  {
    const Pos survFloor{10, 63, 6};
    const Pos survLower{10, 64, 6};
    const Pos survUpper{10, 65, 6};
    world.setBlock(survFloor, Blocks::STONE.defaultState());
    BlockPlaceContext ctx;
    ctx.targetPos = survLower;
    ctx.clickedPos = survFloor;
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::South;
    placeDoor(world, survLower, Blocks::BIRCH_DOOR, ctx);
    Blocks::BIRCH_DOOR.playerWillDestroy(world, survUpper,
                                         world.getBlock(survUpper), false);
    const BlockState capturedUpper = world.getBlock(survUpper);
    world.removeBlock(survUpper);
    world.dropBlockLoot(survUpper, capturedUpper);
    require(world.getBlock(survLower).isAir(),
            "breaking upper door breaks lower door via updateShape");
    const auto drops = collectItemDrops(world, survLower, 2);
    require(drops.size() == 1 && drops[0].is(Items::BIRCH_DOOR),
            "breaking upper half drops exactly 1 birch_door");
  }

  // WeatheringCopperDoor: upper alone never oxidizes; lower syncs upper half.
  {
    CopperRandomTickBridge rt(world);
    const std::uint64_t oxSeed = findCopperOxidationSeed();
    const Pos cuUpperSolo{12, 65, 8};
    world.rawSetBlock(cuUpperSolo,
                      Blocks::COPPER_DOOR.defaultState().with("half", "upper"));
    {
      Random rng(oxSeed);
      (void)world.getBlock(cuUpperSolo).randomTick(rt, cuUpperSolo, rng);
    }
    require(world.getBlock(cuUpperSolo).is(Blocks::COPPER_DOOR),
            "upper half copper door alone must not oxidize");

    const Pos cuFloor{14, 63, 8};
    const Pos cuLower{14, 64, 8};
    const Pos cuUpper{14, 65, 8};
    world.setBlock(cuFloor, Blocks::STONE.defaultState());
    BlockPlaceContext ctx;
    ctx.targetPos = cuLower;
    ctx.clickedPos = cuFloor;
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::West;
    placeDoor(world, cuLower, Blocks::COPPER_DOOR, ctx);
    world.setBlock(cuLower,
                   world.getBlock(cuLower).with("open", "true"), 10);
    {
      Random rng(oxSeed);
      (void)world.getBlock(cuLower).randomTick(rt, cuLower, rng);
    }
    require(world.getBlock(cuLower).is(Blocks::EXPOSED_COPPER_DOOR) &&
                world.getBlock(cuUpper).is(Blocks::EXPOSED_COPPER_DOOR),
            "copper door oxidizes from lower and syncs upper half");
    require(openOf(world.getBlock(cuUpper)) &&
                world.getBlock(cuUpper).getView("facing") == "west",
            "oxidized upper half preserves open & facing properties");
  }

  // Verify all 21 doors have placement & interaction handlers.
  const std::array<const Block *, 21> kAllDoors = {
      &Blocks::OAK_DOOR,
      &Blocks::SPRUCE_DOOR,
      &Blocks::BIRCH_DOOR,
      &Blocks::JUNGLE_DOOR,
      &Blocks::ACACIA_DOOR,
      &Blocks::DARK_OAK_DOOR,
      &Blocks::MANGROVE_DOOR,
      &Blocks::CHERRY_DOOR,
      &Blocks::PALE_OAK_DOOR,
      &Blocks::BAMBOO_DOOR,
      &Blocks::CRIMSON_DOOR,
      &Blocks::WARPED_DOOR,
      &Blocks::IRON_DOOR,
      &Blocks::COPPER_DOOR,
      &Blocks::EXPOSED_COPPER_DOOR,
      &Blocks::WEATHERED_COPPER_DOOR,
      &Blocks::OXIDIZED_COPPER_DOOR,
      &Blocks::WAXED_COPPER_DOOR,
      &Blocks::WAXED_EXPOSED_COPPER_DOOR,
      &Blocks::WAXED_WEATHERED_COPPER_DOOR,
      &Blocks::WAXED_OXIDIZED_COPPER_DOOR,
  };
  for (const Block *d : kAllDoors) {
    require(d->interactionBehaviours().getStateForPlacement != nullptr &&
                d->behaviours().updateShape != nullptr &&
                d->behaviours().neighborChanged != nullptr,
            "every door has placement, updateShape, and neighborChanged");
  }
}

// ---------------------------------------------------------------------------
// 2. TrapDoors (17 TrapDoorBlock + 4 WeatheringCopperTrapDoorBlock = 21)
// ---------------------------------------------------------------------------
void testTrapDoorsAndWeathering() {
  World world = makeOverworld();
  EventRecorder rec;
  rec.attach(world);

  // Horizontal wall placement with hitY > 0.5 -> top, facing = clickedFace.
  const Pos wall{2, 64, 2};
  const Pos trapPos{3, 64, 2};
  world.setBlock(wall, Blocks::STONE.defaultState());
  world.setBlock(trapPos, Blocks::WATER.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = trapPos;
    ctx.clickedPos = wall;
    ctx.clickedFace = Direction::East;
    ctx.horizontalFacing = Direction::South;
    ctx.hitY = 0.8;
    const auto placed = Blocks::OAK_TRAPDOOR.getStateForPlacement(world, ctx);
    require(placed.has_value(), "trapdoor placement state");
    require(placed->getView("facing") == "east" &&
                placed->getView("half") == "top" && waterloggedOf(*placed),
            "horizontal wall hitY>0.5 sets facing=clickedFace, half=top, "
            "waterlogged=true");
    world.setBlock(trapPos, *placed, 3);
  }

  // Toggle by hand emits GameEvent & schedules water fluid tick when wet.
  rec.clear();
  BlockUseContext emptyCtx;
  require(Blocks::OAK_TRAPDOOR.useWithoutItem(world, trapPos,
                                              world.getBlock(trapPos),
                                              emptyCtx),
          "oak trapdoor opens by hand");
  require(openOf(world.getBlock(trapPos)) &&
              rec.hasGameEvent(GameEventId::BlockOpen),
          "trapdoor open sets open=true and emits BlockOpen");

  // IRON_TRAPDOOR rejects hand toggle but responds to redstone.
  const Pos ironTrap{6, 64, 2};
  world.setBlock({6, 63, 2}, Blocks::STONE.defaultState());
  world.setBlock({7, 64, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = ironTrap;
    ctx.clickedPos = {6, 63, 2};
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::North;
    const auto placed = Blocks::IRON_TRAPDOOR.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->getView("facing") == "south" &&
                placed->getView("half") == "bottom" && poweredOf(*placed) &&
                openOf(*placed),
            "floor trapdoor placed near redstone starts bottom, opposite facing, "
            "powered & open");
    world.setBlock(ironTrap, *placed, 3);
  }
  require(!Blocks::IRON_TRAPDOOR.useWithoutItem(
              world, ironTrap, world.getBlock(ironTrap), emptyCtx),
          "iron trapdoor cannot open by hand");
  world.setBlock({7, 64, 2}, Blocks::AIR.defaultState());
  require(!poweredOf(world.getBlock(ironTrap)) &&
              !openOf(world.getBlock(ironTrap)),
          "removing redstone closes iron trapdoor");

  // WeatheringCopperTrapDoor oxidizes and preserves facing/half/waterlogged.
  const Pos cuTrap{10, 64, 2};
  world.setBlock(cuTrap, Blocks::COPPER_TRAPDOOR.defaultState()
                             .with("facing", "west")
                             .with("half", "top")
                             .with("waterlogged", "true"));
  {
    CopperRandomTickBridge rt(world);
    Random rng(findCopperOxidationSeed());
    (void)world.getBlock(cuTrap).randomTick(rt, cuTrap, rng);
  }
  require(world.getBlock(cuTrap).is(Blocks::EXPOSED_COPPER_TRAPDOOR) &&
              world.getBlock(cuTrap).getView("facing") == "west" &&
              world.getBlock(cuTrap).getView("half") == "top" &&
              waterloggedOf(world.getBlock(cuTrap)),
          "copper trapdoor oxidizes preserving properties");
}

// ---------------------------------------------------------------------------
// 3. Beds (16 colors)
// ---------------------------------------------------------------------------
void testBedsLifecycleExplosionAndBounce() {
  World world = makeOverworld();

  // Blocked head space rejects placement.
  const Pos footPos{4, 64, 6};
  const Pos headPos{4, 64, 5}; // North = -Z
  world.setBlock(headPos, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = footPos;
    ctx.clickedPos = {4, 63, 6};
    ctx.clickedFace = Direction::Up;
    ctx.horizontalFacing = Direction::North;
    require(!Blocks::BLUE_BED.getStateForPlacement(world, ctx).has_value(),
            "bed placement fails when head pos blocked");
    world.setBlock(headPos, Blocks::AIR.defaultState());
    const auto placed = Blocks::BLUE_BED.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->getView("part") == "foot" &&
                placed->getView("facing") == "north",
            "bed placement returns foot facing horizontalFacing");
    world.setBlock(footPos, *placed, 11);
    Blocks::BLUE_BED.setPlacedBy(world, footPos, world.getBlock(footPos));
  }
  require(world.getBlock(headPos).is(Blocks::BLUE_BED) &&
              world.getBlock(headPos).getView("part") == "head",
          "bed setPlacedBy creates matching head");

  // Sleep callback resolves head pos even when clicking foot half.
  Pos sleptPos{};
  BlockUseContext sleepCtx;
  sleepCtx.userData = &sleptPos;
  sleepCtx.sleepInBed = [](void *ud, Pos p) { *static_cast<Pos *>(ud) = p; };
  require(Blocks::BLUE_BED.useWithoutItem(world, footPos,
                                          world.getBlock(footPos), sleepCtx),
          "clicking foot delegates sleep");
  require(sleptPos == headPos, "clicking foot resolves headPos for sleeping");

  // Creative breaking foot suppresses drops on head.
  Blocks::BLUE_BED.playerWillDestroy(world, footPos, world.getBlock(footPos),
                                     true);
  world.removeBlock(footPos);
  require(world.getBlock(headPos).isAir() &&
              collectItemDrops(world, headPos, 2).empty(),
          "creative breaking bed foot clears head with zero drops");

  // Survival breaking foot drops exactly 1 bed from head.
  {
    BlockPlaceContext ctx;
    ctx.targetPos = footPos;
    ctx.clickedPos = {4, 63, 6};
    ctx.horizontalFacing = Direction::North;
    const auto placed = Blocks::RED_BED.getStateForPlacement(world, ctx);
    require(placed.has_value(), "red bed placement");
    world.setBlock(footPos, *placed, 11);
    Blocks::RED_BED.setPlacedBy(world, footPos, world.getBlock(footPos));
    const BlockState capturedFoot = world.getBlock(footPos);
    Blocks::RED_BED.playerWillDestroy(world, footPos, capturedFoot, false);
    world.removeBlock(footPos);
    world.dropBlockLoot(footPos, capturedFoot);
    require(world.getBlock(headPos).isAir(), "foot break breaks head");
    const auto drops = collectItemDrops(world, headPos, 3);
    require(drops.size() == 1 && drops[0].is(Items::RED_BED),
            "survival break of bed drops exactly 1 red_bed");
  }

  // Nether bed explosion!
  {
    World nether(netherDimensionType(), 1 << 20, "minecraft:the_nether");
    nether.loadChunk(0, 0);
    const Pos nFoot{4, 64, 4};
    const Pos nHead{4, 64, 3};
    nether.setBlock({4, 63, 4}, Blocks::NETHERRACK.defaultState());
    nether.setBlock({4, 63, 3}, Blocks::NETHERRACK.defaultState());
    nether.setBlock(nFoot, Blocks::WHITE_BED.defaultState()
                               .with("facing", "north")
                               .with("part", "foot"));
    nether.setBlock(nHead, Blocks::WHITE_BED.defaultState()
                               .with("facing", "north")
                               .with("part", "head"));
    BlockUseContext emptyCtx;
    require(Blocks::WHITE_BED.useWithoutItem(nether, nFoot,
                                             nether.getBlock(nFoot), emptyCtx),
            "using bed in Nether returns true");
    require(nether.getBlock(nFoot).isAir() && nether.getBlock(nHead).isAir(),
            "Nether bed usage destroys both halves");
    require(nether.lastExplosionResult().blockCount > 0,
            "Nether bed usage triggers power-5 explosion");
  }

  // Bed bounce physics: LivingEntity vs ItemEntity vs sneaking suppression.
  {
    auto sheep = std::make_shared<Sheep>();
    sheep->deltaMovement = {0.0, -1.0, 0.0};
    Blocks::CYAN_BED.updateEntityMovementAfterFallOn(world, *sheep);
    require(std::abs(sheep->deltaMovement.y - 0.66f) < 1e-5,
            "LivingEntity bounces at +0.66 * |vy| on bed");

    auto item = std::make_shared<ItemEntity>(world, Vec3{4.5, 65.0, 4.5},
                                             itemStack(Items::STONE, 1));
    item->deltaMovement = {0.0, -1.0, 0.0};
    Blocks::CYAN_BED.updateEntityMovementAfterFallOn(world, *item);
    require(std::abs(item->deltaMovement.y - (0.66f * 0.8)) < 1e-5,
            "non-LivingEntity bounces at +0.66 * 0.8 * |vy| on bed");

    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{4.5, 65.0, 4.5}, "Sneaker");
    player->deltaMovement = {0.0, -1.0, 0.0};
    player->setShiftKeyDown(true);
    Blocks::CYAN_BED.updateEntityMovementAfterFallOn(world, *player);
    require(player->deltaMovement.y == 0.0,
            "sneaking player suppresses bed bounce");
  }
}

// ---------------------------------------------------------------------------
// 4. Candles (17), Cake (1), CandleCakes (17)
// ---------------------------------------------------------------------------
void testCandlesCakeAndCandleCakes() {
  World world = makeOverworld();
  EventRecorder rec;
  rec.attach(world);

  // Candle survival & stacking 1..4 & waterlogged & lighting/extinguishing.
  const Pos floor{2, 63, 10};
  const Pos candlePos{2, 64, 10};
  world.setBlock(floor, Blocks::STONE.defaultState());
  {
    const ItemStack redCandle = itemStack(Items::RED_CANDLE);
    BlockPlaceContext ctx;
    ctx.targetPos = candlePos;
    ctx.clickedPos = floor;
    ctx.clickedFace = Direction::Up;
    ctx.heldItem = &redCandle;
    const auto st1 = Blocks::RED_CANDLE.getStateForPlacement(world, ctx);
    require(st1.has_value() && st1->getView("candles") == "1",
            "first candle placement sets candles=1");
    world.setBlock(candlePos, *st1, 3);
    for (int n = 2; n <= 4; ++n) {
      require(Blocks::RED_CANDLE.canBeReplaced(world.getBlock(candlePos), ctx),
              "same candle can increment below 4");
      const auto stN = Blocks::RED_CANDLE.getStateForPlacement(world, ctx);
      require(stN.has_value() &&
                  stN->getView("candles") == std::to_string(n),
              "candle stack increments cleanly");
      world.setBlock(candlePos, *stN, 3);
    }
    require(!Blocks::RED_CANDLE.canBeReplaced(world.getBlock(candlePos), ctx),
            "4 candles cannot be replaced further");
  }

  // Cannot survive on unstable bottom center (fence gate) or air.
  world.setBlock({3, 63, 10}, Blocks::OAK_FENCE_GATE.defaultState());
  require(!Blocks::RED_CANDLE.canSurvive(world, {3, 64, 10},
                                         Blocks::RED_CANDLE.defaultState()),
          "candle cannot survive on unstable_bottom_center fence gate");
  // Candle does NOT drop if support is broken afterwards (26.1 parity).
  world.setBlock(floor, Blocks::AIR.defaultState());
  require(world.getBlock(candlePos).is(Blocks::RED_CANDLE),
          "candle stays placed when support breaks per CandleBlock.java");

  // Ignite with Flint&Steel -> light; empty hand -> extinguish.
  {
    const ItemStack flint = itemStack(Items::FLINT_AND_STEEL);
    BlockUseContext igniteCtx;
    igniteCtx.heldItem = &flint;
    require(Blocks::RED_CANDLE.useItemOn(world, candlePos,
                                         world.getBlock(candlePos), igniteCtx),
            "flint_and_steel lights unlit candle");
    require(litOf(world.getBlock(candlePos)), "candle becomes lit");

    rec.clear();
    BlockUseContext emptyCtx;
    require(Blocks::RED_CANDLE.useWithoutItem(
                world, candlePos, world.getBlock(candlePos), emptyCtx),
            "empty hand extinguishes lit candle");
    require(!litOf(world.getBlock(candlePos)) &&
                rec.hasGameEvent(GameEventId::BlockChange),
            "extinguish clears lit & emits BlockChange");

    // Waterlogged candle refuses lighting via useItemOn and flameUseOn.
    world.setBlock(candlePos,
                   world.getBlock(candlePos).with("waterlogged", "true"));
    require(!Blocks::RED_CANDLE.useItemOn(
                world, candlePos, world.getBlock(candlePos), igniteCtx),
            "waterlogged candle cannot be lit");
  }

  // Cake: survival, adding candle, eating slices + saturation, candle_cake.
  const Pos cakeFloor{5, 63, 10};
  const Pos cakePos{5, 64, 10};
  world.setBlock(cakeFloor, Blocks::STONE.defaultState());
  world.setBlock(cakePos, Blocks::CAKE.defaultState());
  require(Blocks::CAKE.canSurvive(world, cakePos, world.getBlock(cakePos)),
          "cake survives on stone");

  auto player = std::make_shared<ServerPlayer>(world, Vec3{5.5, 64.0, 11.5},
                                               "CakeEater");
  player->creative = false;
  world.addEntity(player);
  player->foodData.foodLevel = 20;
  player->foodData.saturationLevel = 0.0f;

  // Add purple candle onto intact cake -> PURPLE_CANDLE_CAKE.
  {
    const ItemStack purpleCandle = itemStack(Items::PURPLE_CANDLE);
    bool consumed = false;
    BlockUseContext addCandleCtx;
    addCandleCtx.heldItem = &purpleCandle;
    addCandleCtx.consumeHeldItem = &consumed;
    addCandleCtx.sourceEntity = player.get();
    require(Blocks::CAKE.useItemOn(world, cakePos, world.getBlock(cakePos),
                                   addCandleCtx),
            "adding candle to intact cake succeeds");
    require(consumed && world.getBlock(cakePos).is(Blocks::PURPLE_CANDLE_CAKE),
            "cake turns into purple_candle_cake & consumes 1 candle");
  }

  // Light purple_candle_cake, click candle top to extinguish, then eat cake.
  {
    const ItemStack fireCharge = itemStack(Items::FIRE_CHARGE);
    BlockUseContext igniteCtx;
    igniteCtx.heldItem = &fireCharge;
    bool chargeConsumed = false;
    igniteCtx.consumeHeldItem = &chargeConsumed;
    require(Blocks::PURPLE_CANDLE_CAKE.useItemOn(
                world, cakePos, world.getBlock(cakePos), igniteCtx),
            "fire_charge lights candle_cake");
    require(chargeConsumed && litOf(world.getBlock(cakePos)),
            "candle_cake is lit");

    // Empty useWithoutItem with flint_and_steel passes through (returns false).
    const ItemStack flint = itemStack(Items::FLINT_AND_STEEL);
    BlockUseContext passCtx;
    passCtx.heldItem = &flint;
    passCtx.sourceEntity = player.get();
    require(!Blocks::PURPLE_CANDLE_CAKE.useWithoutItem(
                world, cakePos, world.getBlock(cakePos), passCtx),
            "candle_cake useWithoutItem passes when holding flint_and_steel");

    // Full hunger cannot eat candle cake, but clicking top (hitY > 0.5)
    // extinguishes.
    BlockUseContext topEmptyCtx;
    topEmptyCtx.hitY = 0.8;
    topEmptyCtx.sourceEntity = player.get();
    require(Blocks::PURPLE_CANDLE_CAKE.useItemOn(
                world, cakePos, world.getBlock(cakePos), topEmptyCtx),
            "clicking top of lit candle cake extinguishes it");
    require(!litOf(world.getBlock(cakePos)),
            "candle_cake extinguished on top click");

    // Full hunger eating fails cleanly.
    BlockUseContext eatCtx;
    eatCtx.sourceEntity = player.get();
    require(!Blocks::PURPLE_CANDLE_CAKE.useWithoutItem(
                world, cakePos, world.getBlock(cakePos), eatCtx),
            "full hunger player cannot eat candle cake");

    // Hungry player eats candle_cake -> cake[bites=1] + drops purple_candle.
    player->foodData.foodLevel = 16;
    player->foodData.saturationLevel = 1.0f;
    require(Blocks::PURPLE_CANDLE_CAKE.useWithoutItem(
                world, cakePos, world.getBlock(cakePos), eatCtx),
            "hungry player eats candle cake");
    require(world.getBlock(cakePos).is(Blocks::CAKE) &&
                world.getBlock(cakePos).getView("bites") == "1",
            "eating candle cake yields cake[bites=1]");
    require(player->foodData.foodLevel == 18 &&
                std::abs(player->foodData.saturationLevel - 1.4f) < 1e-5f,
            "eating cake adds +2 food and +0.4 saturation");
    const auto drops = collectItemDrops(world, cakePos, 2);
    require(drops.size() == 1 && drops[0].is(Items::PURPLE_CANDLE),
            "eating candle cake drops the candle item");

    // Eating bites 1..6 removes cake at final bite.
    for (int expected = 2; expected <= 6; ++expected) {
      player->foodData.foodLevel = 10;
      require(Blocks::CAKE.useWithoutItem(world, cakePos,
                                          world.getBlock(cakePos), eatCtx),
              "eating cake slice advances bites");
      require(world.getBlock(cakePos).getView("bites") ==
                  std::to_string(expected),
              "bites increments");
    }
    player->foodData.foodLevel = 10;
    rec.clear();
    require(Blocks::CAKE.useWithoutItem(world, cakePos, world.getBlock(cakePos),
                                        eatCtx),
            "eating final bite removes cake");
    require(world.getBlock(cakePos).isAir() &&
                rec.hasGameEvent(GameEventId::BlockDestroy),
            "7th bite destroys cake & emits BlockDestroy");
  }

  // Breaking block below cake breaks cake.
  world.setBlock(cakePos, Blocks::CAKE.defaultState());
  world.setBlock(cakeFloor, Blocks::AIR.defaultState());
  require(world.getBlock(cakePos).isAir(),
          "breaking support below cake removes cake");
}

// ---------------------------------------------------------------------------
// 5. Banners & Wall Banners (16 + 16 = 32)
// ---------------------------------------------------------------------------
void testBannersAndWallBanners() {
  World world = makeOverworld();

  const Pos floor{0, 63, -4};
  const Pos standPos{0, 64, -4};
  world.setBlock(floor, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = standPos;
    ctx.clickedPos = floor;
    ctx.clickedFace = Direction::Up;
    ctx.playerYaw = 0.0f; // banner adds +180 => segment 8
    const auto placed = Blocks::WHITE_BANNER.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::WHITE_BANNER) &&
                placed->getView("rotation") == "8",
            "standing banner places with 16-segment rotation (+180 deg)");
    world.setBlock(standPos, *placed, 3);
  }
  world.setBlock(floor, Blocks::AIR.defaultState());
  require(world.getBlock(standPos).isAir(),
          "removing support below standing banner breaks banner");

  // StandingAndWall placement against wall picks WallBanner.
  const Pos wall{2, 64, -4};
  const Pos wallBannerPos{3, 64, -4};
  world.setBlock(wall, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = wallBannerPos;
    ctx.clickedPos = wall;
    ctx.clickedFace = Direction::East;
    const auto placed = Blocks::RED_BANNER.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::RED_WALL_BANNER) &&
                placed->getView("facing") == "east",
            "banner placed against East face chooses red_wall_banner facing east");
    world.setBlock(wallBannerPos, *placed, 3);
  }
  world.setBlock(wall, Blocks::AIR.defaultState());
  require(world.getBlock(wallBannerPos).isAir(),
          "removing wall behind wall banner breaks banner");
}

// ---------------------------------------------------------------------------
// 6. Concrete Powder (16 colors)
// ---------------------------------------------------------------------------
void testConcretePowder() {
  World world = makeOverworld();

  // Placement touching horizontal water immediately yields concrete.
  const Pos waterPos{12, 64, -4};
  const Pos adjPos{13, 64, -4};
  world.setBlock(waterPos, Blocks::WATER.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = adjPos;
    ctx.clickedPos = {13, 63, -4};
    ctx.clickedFace = Direction::Up;
    const auto placed =
        Blocks::BLUE_CONCRETE_POWDER.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::BLUE_CONCRETE),
            "concrete powder placed beside water becomes concrete");
  }

  // Placement ONLY above water stays powder (Java Direction.DOWN quirk).
  const Pos overWater{12, 65, -4};
  {
    BlockPlaceContext ctx;
    ctx.targetPos = overWater;
    ctx.clickedPos = waterPos;
    ctx.clickedFace = Direction::Up;
    const auto placed =
        Blocks::YELLOW_CONCRETE_POWDER.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::YELLOW_CONCRETE_POWDER),
            "concrete powder placed above water without horizontal water "
            "remains powder");
  }

  // Water placed adjacent later solidifies via updateShape.
  const Pos powderFloor{16, 63, -4};
  const Pos powderPos{16, 64, -4};
  const Pos sideWater{17, 64, -4};
  world.setBlock(powderFloor, Blocks::STONE.defaultState());
  world.setBlock(powderPos, Blocks::GREEN_CONCRETE_POWDER.defaultState());
  world.setBlock(sideWater, Blocks::WATER.defaultState());
  require(world.getBlock(powderPos).is(Blocks::GREEN_CONCRETE),
          "adjacent water solidifies concrete powder via updateShape");

  // Falling concrete powder landing in water solidifies to concrete.
  const Pos landWater{20, 64, -4};
  world.setBlock({20, 63, -4}, Blocks::STONE.defaultState());
  world.setBlock(landWater, Blocks::WATER.defaultState());
  const Pos fallOrigin{20, 67, -4};
  world.setBlock(fallOrigin, Blocks::MAGENTA_CONCRETE_POWDER.defaultState());
  world.tick();
  world.tick(); // scheduled tick delay 2 spawns FallingBlockEntity
  for (int t = 0; t < 40 && !world.getBlock(landWater).is(Blocks::MAGENTA_CONCRETE);
       ++t) {
    world.tick();
  }
  require(world.getBlock(landWater).is(Blocks::MAGENTA_CONCRETE),
          "falling concrete powder landing in water solidifies");
}

// ---------------------------------------------------------------------------
// 7. Skulls & Wall Skulls (14)
// ---------------------------------------------------------------------------
void testSkullsAndWallSkulls() {
  World world = makeOverworld();

  const Pos skullPos{0, 64, -10};
  world.setBlock({0, 63, -10}, Blocks::STONE.defaultState());
  world.setBlock({1, 64, -10}, Blocks::REDSTONE_BLOCK.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = skullPos;
    ctx.clickedPos = {0, 63, -10};
    ctx.clickedFace = Direction::Up;
    ctx.playerYaw = 90.0f; // skull does NOT add +180 => segment 4
    const auto placed =
        Blocks::SKELETON_SKULL.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::SKELETON_SKULL) &&
                placed->getView("rotation") == "4" && poweredOf(*placed),
            "standing skull gets 16-segment rotation and initial powered");
    world.setBlock(skullPos, *placed, 3);
  }
  world.setBlock({1, 64, -10}, Blocks::AIR.defaultState());
  require(!poweredOf(world.getBlock(skullPos)),
          "skull neighborChanged clears powered when signal drops");
  world.setBlock({1, 64, -10}, Blocks::REDSTONE_BLOCK.defaultState());
  require(poweredOf(world.getBlock(skullPos)),
          "skull neighborChanged sets powered when signal returns");

  // StandingAndWall placement against wall selects WallHead; keeps powered.
  const Pos wall{5, 64, -10};
  const Pos wallSkullPos{6, 64, -10};
  world.setBlock(wall, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = wallSkullPos;
    ctx.clickedPos = wall;
    ctx.clickedFace = Direction::East;
    const auto placed = Blocks::PIGLIN_HEAD.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::PIGLIN_WALL_HEAD) &&
                placed->getView("facing") == "east",
            "wall skull placement yields piglin_wall_head facing east");
  }

  // Wither skeleton skull keeps its existing witherSkullOnPlace handler.
  require(Blocks::WITHER_SKELETON_SKULL.behaviours().onPlace != nullptr &&
              Blocks::WITHER_SKELETON_WALL_SKULL.behaviours().onPlace !=
                  nullptr,
          "wither skulls keep wither summon onPlace hook");
}

// ---------------------------------------------------------------------------
// 8. Lanterns (10), Torches (6), Ladder (1) = 17
// ---------------------------------------------------------------------------
void testLanternsTorchesAndLadder() {
  World world = makeOverworld();

  // Standing & hanging lantern + weathering copper lantern.
  const Pos lFloor{8, 63, -10};
  const Pos lStand{8, 64, -10};
  const Pos lCeiling{8, 67, -10};
  const Pos lHang{8, 66, -10};
  world.setBlock(lFloor, Blocks::STONE.defaultState());
  world.setBlock(lCeiling, Blocks::STONE.defaultState());
  {
    BlockPlaceContext standCtx;
    standCtx.targetPos = lStand;
    standCtx.clickedPos = lFloor;
    standCtx.clickedFace = Direction::Up;
    const auto sState = Blocks::LANTERN.getStateForPlacement(world, standCtx);
    require(sState.has_value() && sState->getView("hanging") == "false",
            "lantern on floor places hanging=false");
    world.setBlock(lStand, *sState, 3);

    world.setBlock(lHang, Blocks::WATER.defaultState());
    BlockPlaceContext hangCtx;
    hangCtx.targetPos = lHang;
    hangCtx.clickedPos = lCeiling;
    hangCtx.clickedFace = Direction::Down;
    const auto hState =
        Blocks::COPPER_LANTERN.getStateForPlacement(world, hangCtx);
    require(hState.has_value() && hState->getView("hanging") == "true" &&
                waterloggedOf(*hState),
            "lantern under ceiling in water places hanging=true, waterlogged");
    world.setBlock(lHang, *hState, 3);
  }
  world.setBlock(lFloor, Blocks::AIR.defaultState());
  require(world.getBlock(lStand).isAir(),
          "removing support below standing lantern breaks lantern");
  world.setBlock(lCeiling, Blocks::AIR.defaultState());
  require(world.getBlock(lHang).is(Blocks::WATER),
          "removing ceiling above waterlogged lantern replaces with water");

  // Copper lantern weathering preserves hanging.
  const Pos cuLantern{10, 64, -10};
  world.setBlock({10, 65, -10}, Blocks::STONE.defaultState());
  world.setBlock(cuLantern, Blocks::COPPER_LANTERN.defaultState().with(
                                "hanging", "true"));
  {
    CopperRandomTickBridge rt(world);
    Random rng(findCopperOxidationSeed());
    (void)world.getBlock(cuLantern).randomTick(rt, cuLantern, rng);
  }
  require(world.getBlock(cuLantern).is(Blocks::EXPOSED_COPPER_LANTERN) &&
              world.getBlock(cuLantern).getView("hanging") == "true",
          "copper lantern oxidizes preserving hanging");

  // Torches (standing + wall across torch/soul_torch/copper_torch).
  const Pos tFloor{14, 63, -10};
  const Pos tPos{14, 64, -10};
  world.setBlock(tFloor, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = tPos;
    ctx.clickedPos = tFloor;
    ctx.clickedFace = Direction::Up;
    const auto placed = Blocks::COPPER_TORCH.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::COPPER_TORCH),
            "copper torch places standing on sturdy floor");
    world.setBlock(tPos, *placed, 3);
  }
  world.setBlock(tFloor, Blocks::AIR.defaultState());
  require(world.getBlock(tPos).isAir(), "torch breaks when floor removed");

  const Pos tWall{16, 64, -10};
  const Pos wtPos{17, 64, -10};
  world.setBlock(tWall, Blocks::STONE.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = wtPos;
    ctx.clickedPos = tWall;
    ctx.clickedFace = Direction::East;
    const auto placed = Blocks::SOUL_TORCH.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->is(Blocks::SOUL_WALL_TORCH) &&
                placed->getView("facing") == "east",
            "soul torch placed on East face yields soul_wall_torch facing east");
    world.setBlock(wtPos, *placed, 3);
  }
  world.setBlock(tWall, Blocks::AIR.defaultState());
  require(world.getBlock(wtPos).isAir(),
          "wall torch breaks when behind wall removed");

  // Ladder: wall attachment, waterlogging, updateShape, and same-facing block.
  const Pos ladWall{20, 64, -10};
  const Pos ladPos{21, 64, -10};
  world.setBlock(ladWall, Blocks::STONE.defaultState());
  world.setBlock(ladPos, Blocks::WATER.defaultState());
  {
    BlockPlaceContext ctx;
    ctx.targetPos = ladPos;
    ctx.clickedPos = ladWall;
    ctx.clickedFace = Direction::East;
    const auto placed = Blocks::LADDER.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->getView("facing") == "east" &&
                waterloggedOf(*placed),
            "ladder places on East wall with facing=east & waterlogged");
    world.setBlock(ladPos, *placed, 3);

    // Clicking the front face of an existing east-facing ladder cannot chain
    // another ladder forward.
    BlockPlaceContext chainCtx;
    chainCtx.targetPos = {22, 64, -10};
    chainCtx.clickedPos = ladPos;
    chainCtx.clickedFace = Direction::East;
    chainCtx.replacingClickedOnBlock = false;
    require(!Blocks::LADDER.getStateForPlacement(world, chainCtx).has_value(),
            "cannot place ladder onto same-facing ladder front face");
  }
  world.setBlock(ladWall, Blocks::AIR.defaultState());
  require(world.getBlock(ladPos).is(Blocks::WATER),
          "removing ladder support replaces waterlogged ladder with water");
}

} // namespace

int main() {
  testDoorLifecycleRedstoneAndWeathering();
  testTrapDoorsAndWeathering();
  testBedsLifecycleExplosionAndBounce();
  testCandlesCakeAndCandleCakes();
  testBannersAndWallBanners();
  testConcretePowder();
  testSkullsAndWallSkulls();
  testLanternsTorchesAndLadder();
  std::cout << "blocks_clear_doors_decor_tests: ALL PASSED\n";
  return 0;
}
