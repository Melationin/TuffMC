#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/sniffer.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace tuff;

namespace {

int parseIntProp(const BlockState &state, std::string_view key) {
  const std::string_view v = state.getView(key);
  int out = 0;
  for (char c : v) {
    if (c < '0' || c > '9')
      return -1;
    out = out * 10 + (c - '0');
  }
  return v.empty() ? -1 : out;
}

struct RecordedEffects {
  std::vector<SoundBroadcast> sounds;
  std::vector<EntitySoundBroadcast> entitySounds;
  std::vector<LevelEventBroadcast> levelEvents;
  std::vector<GameEventId> gameEvents;
};

struct EffectRecorder {
  World &world;
  RecordedEffects recorded;

  explicit EffectRecorder(World &w) : world(w) {
    world.observers().soundObserver = [this](const SoundBroadcast &s) {
      recorded.sounds.push_back(s);
    };
    world.observers().soundEntityObserver =
        [this](const EntitySoundBroadcast &s) {
          recorded.entitySounds.push_back(s);
        };
    world.observers().levelEventObserver =
        [this](const LevelEventBroadcast &e) {
          recorded.levelEvents.push_back(e);
        };
  }

  ~EffectRecorder() {
    world.observers().soundObserver = {};
    world.observers().soundEntityObserver = {};
    world.observers().levelEventObserver = {};
  }

  bool hasSound(std::string_view id) const {
    for (const auto &s : recorded.sounds) {
      if (s.soundId == id)
        return true;
    }
    return false;
  }

  bool hasEntitySound(std::string_view id) const {
    for (const auto &s : recorded.entitySounds) {
      if (s.soundId == id)
        return true;
    }
    return false;
  }

  bool hasLevelEvent(int type) const {
    for (const auto &e : recorded.levelEvents) {
      if (e.type == type)
        return true;
    }
    return false;
  }

  void clear() {
    recorded.sounds.clear();
    recorded.entitySounds.clear();
    recorded.levelEvents.clear();
    recorded.gameEvents.clear();
  }
};

// Lightweight RandomTickAccess backed by World for deterministic single-cell
// randomTick unit checks (mirrors WorldRandomTickAccess semantics).
class DirectWorldRandomTickAccess final : public RandomTickAccess {
public:
  explicit DirectWorldRandomTickAccess(World &w, EffectRecorder &rec)
      : world_(w), rec_(rec) {}

  BlockState getBlock(Pos pos) const override { return world_.getBlock(pos); }
  std::optional<bool> isFullFluid(Pos pos) const override {
    const FluidState fs = fluidStateOf(world_.getBlock(pos));
    return !fs.isEmpty() && fs.isFull();
  }
  std::optional<bool> isWaterFluid(Pos pos) const override {
    return fluidHasTag(fluidStateOf(world_.getBlock(pos)).getType(),
                       FluidTag::Water);
  }
  std::optional<int> lightBlockIntoUp(BlockState, Pos) const override {
    return std::nullopt;
  }
  std::optional<int> maxLocalRawBrightness(Pos) const override {
    return std::nullopt;
  }
  std::optional<bool> isSnowySetting(Pos) const override {
    return std::nullopt;
  }
  void setBlockAndUpdate(Pos pos, BlockState state) override {
    world_.setBlock(pos, state, 3);
  }
  void setBlock(Pos pos, BlockState state, int flags) override {
    world_.setBlock(pos, state, flags);
  }
  std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
    return std::nullopt;
  }
  std::optional<bool> hasBlockTag(BlockState state,
                                  std::string_view tag) const override {
    return world_.hasBlockTag(state, tag);
  }
  void removeBlock(Pos pos, bool movedByPiston) override {
    world_.setBlock(pos, Blocks::AIR.defaultState(), movedByPiston ? 67 : 3,
                    512);
  }
  void gameEvent(GameEventId event, Pos pos,
                 const GameEventContext &ctx) override {
    rec_.recorded.gameEvents.push_back(event);
    world_.gameEvent(event, pos, ctx);
  }
  void scheduleTick(Pos pos, const BlockRef &block, int delay) override {
    world_.scheduleTick(pos, block, delay);
  }
  bool hasScheduledTick(Pos pos, const BlockRef &block) const override {
    return world_.hasScheduledTick(pos, block);
  }
  float turtleEggHatchChance() const override {
    return turtleEggHatchChanceIn(world_);
  }
  void playSound(std::string_view soundId, SoundSource source, Pos pos,
                 float volume, float pitch) override {
    world_.playSound(soundId, source, pos, volume, pitch);
  }
  void levelEventBlockState(int type, Pos pos,
                            const BlockState &state) override {
    world_.levelEventBlockState(type, pos, state);
  }
  bool spawnHatchedTurtle(Pos pos, int eggIndex) override {
    auto turtle = createMob(world_, "minecraft:turtle");
    if (!turtle)
      return false;
    turtle->setAge(Mob::kBabyStartAge);
    turtle->setHomeTo(pos, 16);
    turtle->setSpawnReason(EntitySpawnReason::Breeding);
    turtle->setPos(pos.x + 0.3 + eggIndex * 0.2, static_cast<double>(pos.y),
                   pos.z + 0.3);
    turtle->oldPosition = turtle->position;
    world_.addEntity(std::move(turtle));
    return true;
  }

private:
  World &world_;
  EffectRecorder &rec_;
};

void testSpongeBfsAndWetSpongeEvaporation() {
  // 1) Sponge with no adjacent water stays dry.
  {
    World world;
    world.loadChunk(0, 0);
    EffectRecorder rec(world);
    const Pos pos{4, 64, 4};
    world.setBlock(pos, Blocks::SPONGE.defaultState(), 3);
    assert(world.getBlock(pos).is(Blocks::SPONGE));
    assert(!rec.hasSound("minecraft:block.sponge.absorb"));
  }

  // 2) Sponge drains water, flowing water, waterlogged slab, kelp, seagrass,
  //    tall_seagrass, and bubble_column; stops at BFS depth 6 and 64 blocks.
  {
    World world;
    world.loadChunk(0, 0);
    world.loadChunk(-1, 0);
    EffectRecorder rec(world);

    // Build a line of water along +X from x=1..8 at (x, 64, 4).
    // Sponge placed at (0, 64, 4) has max depth 6 -> clears x=1..6, leaves x=7,8.
    for (int x = 1; x <= 8; ++x)
      world.rawSetBlock({x, 64, 4}, Blocks::WATER.defaultState());
    // Also place waterlogged slab, kelp, seagrass, bubble_column at depth <= 2.
    world.rawSetBlock({0, 64, 5}, Blocks::OAK_SLAB.defaultState().with(
                                      "waterlogged", "true"));
    world.rawSetBlock({0, 64, 3}, Blocks::SEAGRASS.defaultState());
    world.rawSetBlock({0, 65, 4}, Blocks::KELP.defaultState());
    world.rawSetBlock({0, 63, 4}, Blocks::BUBBLE_COLUMN.defaultState());
    // Tall seagrass (lower + upper) at (1, 64, 5) and (1, 65, 5).
    world.rawSetBlock(
        {1, 64, 5}, Blocks::TALL_SEAGRASS.defaultState().with("half", "lower"));
    world.rawSetBlock(
        {1, 65, 5}, Blocks::TALL_SEAGRASS.defaultState().with("half", "upper"));
    // Flowing water at (-1, 64, 4).
    world.rawSetBlock({-1, 64, 4},
                      Blocks::WATER.defaultState().with("level", "3"));

    world.setBlock({0, 64, 4}, Blocks::SPONGE.defaultState(), 3);
    assert(world.getBlock({0, 64, 4}).is(Blocks::WET_SPONGE));
    assert(rec.hasSound("minecraft:block.sponge.absorb"));

    for (int x = 1; x <= 6; ++x)
      assert(world.getBlock({x, 64, 4}).isAir());
    assert(world.getBlock({7, 64, 4}).is(Blocks::WATER));
    assert(world.getBlock({8, 64, 4}).is(Blocks::WATER));
    assert(world.getBlock({-1, 64, 4}).isAir());

    // Waterlogged slab drained without breaking.
    const BlockState slab = world.getBlock({0, 64, 5});
    assert(slab.is(Blocks::OAK_SLAB));
    assert(slab.getView("waterlogged") == "false");

    // Plants and bubble column cleared.
    assert(world.getBlock({0, 64, 3}).isAir());
    assert(world.getBlock({0, 65, 4}).isAir());
    assert(world.getBlock({0, 63, 4}).isAir());
    assert(world.getBlock({1, 64, 5}).isAir());
    assert(world.getBlock({1, 65, 5}).isAir());

    // Neighbor change triggers dry sponge placed earlier.
    world.rawSetBlock({10, 64, 10}, Blocks::SPONGE.defaultState());
    world.setBlock({11, 64, 10}, Blocks::WATER.defaultState(), 3);
    assert(world.getBlock({10, 64, 10}).is(Blocks::WET_SPONGE));
    assert(world.getBlock({11, 64, 10}).isAir());
  }

  // 3) 64-block cap in a 5x5x5 cube of water (single BFS via neighborChanged).
  // Note: placing SPONGE directly inside water triggers one re-entrant
  // neighborChanged from clearing the first depth-1 water block while
  // CollectingNeighborUpdater is idle (matching Java SpongeBlock.onPlace +
  // LiquidBlock.pickupBlock flags=11). Placing water next to an already-placed
  // sponge runs inside NeighborUpdater so only a single 64-block BFS executes.
  {
    World world;
    world.loadChunk(0, 0);
    for (int x = 3; x <= 7; ++x)
      for (int y = 62; y <= 66; ++y)
        for (int z = 3; z <= 7; ++z)
          world.rawSetBlock({x, y, z}, Blocks::WATER.defaultState());

    world.rawSetBlock({5, 64, 5}, Blocks::SPONGE.defaultState());
    world.rawSetBlock({5, 64, 6}, Blocks::AIR.defaultState());
    world.setBlock({5, 64, 6}, Blocks::WATER.defaultState(), 3);
    assert(world.getBlock({5, 64, 5}).is(Blocks::WET_SPONGE));

    int cleared = 0;
    int remainingWater = 0;
    for (int x = 3; x <= 7; ++x) {
      for (int y = 62; y <= 66; ++y) {
        for (int z = 3; z <= 7; ++z) {
          if (x == 5 && y == 64 && z == 5)
            continue;
          if (world.getBlock({x, y, z}).isAir())
            ++cleared;
          else if (world.getBlock({x, y, z}).is(Blocks::WATER))
            ++remainingWater;
        }
      }
    }
    assert(cleared == 64);
    assert(remainingWater == 125 - 1 - 64);
  }

  // 4) WetSponge evaporates when waterEvaporates is true.
  {
    World netherWorld(netherDimensionType());
    netherWorld.loadChunk(0, 0);
    EffectRecorder rec(netherWorld);
    const Pos pos{4, 64, 4};
    netherWorld.setBlock(pos, Blocks::WET_SPONGE.defaultState(), 3);
    assert(netherWorld.getBlock(pos).is(Blocks::SPONGE));
    assert(rec.hasLevelEvent(LevelEvents::PARTICLES_WATER_EVAPORATING));
    assert(rec.hasSound("minecraft:block.wet_sponge.dries"));
  }

  // WetSponge stays wet when waterEvaporates is false.
  {
    World owWorld;
    owWorld.loadChunk(0, 0);
    EffectRecorder rec(owWorld);
    const Pos pos{4, 64, 4};
    owWorld.setBlock(pos, Blocks::WET_SPONGE.defaultState(), 3);
    assert(owWorld.getBlock(pos).is(Blocks::WET_SPONGE));
    assert(!rec.hasLevelEvent(LevelEvents::PARTICLES_WATER_EVAPORATING));
  }
}

void testTurtleEggPlacementHatchAndTrample() {
  // 1) Hatch chance matches 26.1 Overworld timeline [21062, 21905) = 1.0f, else 0.002f.
  {
    World ow;
    ow.setDayTime(21061);
    assert(std::abs(turtleEggHatchChanceIn(ow) - 0.002f) < 1e-6f);
    ow.setDayTime(21062);
    assert(std::abs(turtleEggHatchChanceIn(ow) - 1.0f) < 1e-6f);
    ow.setDayTime(21904);
    assert(std::abs(turtleEggHatchChanceIn(ow) - 1.0f) < 1e-6f);
    ow.setDayTime(21905);
    assert(std::abs(turtleEggHatchChanceIn(ow) - 0.002f) < 1e-6f);

    World nether(netherDimensionType());
    nether.setDayTime(21500);
    assert(std::abs(turtleEggHatchChanceIn(nether) - 0.002f) < 1e-6f);
  }

  // 2) onPlace emits PARTICLES_TURTLE_EGG_PLACEMENT only on #minecraft:sand.
  {
    World world;
    world.loadChunk(0, 0);
    EffectRecorder rec(world);
    world.rawSetBlock({2, 63, 2}, Blocks::SAND.defaultState());
    world.setBlock({2, 64, 2}, Blocks::TURTLE_EGG.defaultState(), 3);
    assert(rec.hasLevelEvent(LevelEvents::PARTICLES_TURTLE_EGG_PLACEMENT));

    rec.clear();
    world.rawSetBlock({4, 63, 4}, Blocks::STONE.defaultState());
    world.setBlock({4, 64, 4}, Blocks::TURTLE_EGG.defaultState(), 3);
    assert(!rec.hasLevelEvent(LevelEvents::PARTICLES_TURTLE_EGG_PLACEMENT));
  }

  // 3) Stacking placement & canBeReplaced up to 4 eggs, blocked when sneaking.
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{6, 64, 6};
    world.rawSetBlock(pos, Blocks::TURTLE_EGG.defaultState());
    ItemStack eggStack = itemStack("minecraft:turtle_egg", 4);

    for (int expected = 2; expected <= 4; ++expected) {
      BlockPlaceContext ctx;
      ctx.clickedPos = pos;
      ctx.targetPos = pos;
      ctx.heldItem = &eggStack;
      assert(Blocks::TURTLE_EGG.canBeReplaced(world.getBlock(pos), ctx));
      auto next = Blocks::TURTLE_EGG.getStateForPlacement(world, ctx);
      assert(next.has_value());
      assert(parseIntProp(*next, "eggs") == expected);
      world.rawSetBlock(pos, *next);
    }

    BlockPlaceContext ctxFull;
    ctxFull.clickedPos = pos;
    ctxFull.targetPos = pos;
    ctxFull.heldItem = &eggStack;
    assert(!Blocks::TURTLE_EGG.canBeReplaced(world.getBlock(pos), ctxFull));

    world.rawSetBlock(pos, Blocks::TURTLE_EGG.defaultState().with("eggs", "1"));
    BlockPlaceContext ctxSneak;
    ctxSneak.clickedPos = pos;
    ctxSneak.targetPos = pos;
    ctxSneak.sneaking = true;
    ctxSneak.heldItem = &eggStack;
    assert(!Blocks::TURTLE_EGG.canBeReplaced(world.getBlock(pos), ctxSneak));
  }

  // 4) Random tick hatching 0 -> 1 -> 2 -> spawns baby turtles (step-by-step + World::tick).
  {
    World world;
    world.loadChunk(0, 0);
    world.setDayTime(21500);
    EffectRecorder rec(world);
    DirectWorldRandomTickAccess rtAccess(world, rec);

    // On stone: should NOT hatch even with chance 1.0.
    const Pos stoneEgg{8, 64, 8};
    world.rawSetBlock(stoneEgg.relative(Direction::Down),
                      Blocks::STONE.defaultState());
    world.rawSetBlock(stoneEgg, Blocks::TURTLE_EGG.defaultState());
    assert(world.getBlock(stoneEgg).randomTick(
               rtAccess, stoneEgg, world.random) == RandomTickResult::Applied);
    assert(parseIntProp(world.getBlock(stoneEgg), "hatch") == 0);

    // On sand: hatches 0 -> 1 -> 2 -> 3 baby turtles.
    const Pos sandEgg{10, 64, 10};
    world.rawSetBlock(sandEgg.relative(Direction::Down),
                      Blocks::SAND.defaultState());
    world.rawSetBlock(sandEgg,
                      Blocks::TURTLE_EGG.defaultState().with("eggs", "3"));

    assert(world.getBlock(sandEgg).randomTick(
               rtAccess, sandEgg, world.random) == RandomTickResult::Applied);
    assert(parseIntProp(world.getBlock(sandEgg), "hatch") == 1);
    assert(rec.hasSound("minecraft:entity.turtle.egg_crack"));

    rec.clear();
    assert(world.getBlock(sandEgg).randomTick(
               rtAccess, sandEgg, world.random) == RandomTickResult::Applied);
    assert(parseIntProp(world.getBlock(sandEgg), "hatch") == 2);
    assert(rec.hasSound("minecraft:entity.turtle.egg_crack"));

    rec.clear();
    const std::size_t beforeEntities = world.entities.size();
    assert(world.getBlock(sandEgg).randomTick(
               rtAccess, sandEgg, world.random) == RandomTickResult::Applied);
    assert(world.getBlock(sandEgg).isAir());
    assert(rec.hasSound("minecraft:entity.turtle.egg_hatch"));
    assert(rec.hasLevelEvent(LevelEvents::PARTICLES_DESTROY_BLOCK));
    assert(world.entities.size() == beforeEntities + 3);
    int babyTurtles = 0;
    for (std::size_t idx = beforeEntities; idx < world.entities.size(); ++idx) {
      auto *mob = dynamic_cast<Mob *>(world.entities[idx].get());
      assert(mob != nullptr);
      assert(mob->typeName() == "minecraft:turtle");
      assert(mob->isBaby());
      assert(mob->getAge() == Mob::kBabyStartAge);
      assert(mob->hasHome());
      assert(mob->homePosition() == sandEgg);
      ++babyTurtles;
    }
    assert(babyTurtles == 3);

    // End-to-end World::tick() random tick dispatch via WorldRandomTickAccess.
    World tickWorld;
    tickWorld.loadChunk(0, 0);
    tickWorld.setDayTime(21500);
    tickWorld.rules.randomTickSpeed = 4096;
    const Pos liveEgg{5, 64, 5};
    tickWorld.rawSetBlock({liveEgg.x, liveEgg.y - 2, liveEgg.z},
                          Blocks::STONE.defaultState());
    tickWorld.rawSetBlock(liveEgg.relative(Direction::Down),
                          Blocks::SAND.defaultState());
    tickWorld.rawSetBlock(liveEgg,
                          Blocks::TURTLE_EGG.defaultState().with("eggs", "2"));
    const std::size_t liveBefore = tickWorld.entities.size();
    for (int t = 0; t < 20 && !tickWorld.getBlock(liveEgg).isAir(); ++t) {
      tickWorld.tick();
    }
    assert(tickWorld.getBlock(liveEgg).isAir());
    assert(tickWorld.entities.size() == liveBefore + 2);
  }

  // 5) Trampling (stepOn / fallOn) & playerDestroy.
  {
    World world;
    world.loadChunk(0, 0);
    const Pos eggPos{12, 64, 12};
    world.rawSetBlock(eggPos,
                      Blocks::TURTLE_EGG.defaultState().with("eggs", "4"));

    // Turtle & Bat never trample.
    auto turtle = createMob(world, "minecraft:turtle");
    auto bat = createMob(world, "minecraft:bat");
    for (int i = 0; i < 30; ++i) {
      Blocks::TURTLE_EGG.fallOn(world, eggPos, world.getBlock(eggPos), *turtle,
                                5.0);
      Blocks::TURTLE_EGG.fallOn(world, eggPos, world.getBlock(eggPos), *bat,
                                5.0);
    }
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 4);

    // Zombie exempt from fallOn.
    auto zombie = createMob(world, "minecraft:zombie");
    for (int i = 0; i < 30; ++i) {
      Blocks::TURTLE_EGG.fallOn(world, eggPos, world.getBlock(eggPos), *zombie,
                                5.0);
    }
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 4);

    // ItemEntity (non-living) never tramples.
    ItemEntity itemEnt(world, {12.5, 64.5, 12.5}, itemStack("minecraft:stone", 1));
    for (int i = 0; i < 30; ++i) {
      Blocks::TURTLE_EGG.fallOn(world, eggPos, world.getBlock(eggPos), itemEnt,
                                5.0);
    }
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 4);

    // Non-player living mob respects mobGriefing.
    auto cow = createMob(world, "minecraft:cow");
    world.rules.mobGriefing = false;
    for (int i = 0; i < 30; ++i) {
      Blocks::TURTLE_EGG.fallOn(world, eggPos, world.getBlock(eggPos), *cow,
                                5.0);
    }
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 4);

    world.rules.mobGriefing = true;
    world.random.setSeed(1);
    for (int i = 0; i < 30 && parseIntProp(world.getBlock(eggPos), "eggs") == 4;
         ++i) {
      Blocks::TURTLE_EGG.fallOn(world, eggPos, world.getBlock(eggPos), *cow,
                                5.0);
    }
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 3);

    // Sneaking player does not trample on stepOn.
    ServerPlayer player(world);
    player.setShiftKeyDown(true);
    for (int i = 0; i < 300; ++i) {
      Blocks::TURTLE_EGG.stepOn(world, eggPos, world.getBlock(eggPos), player);
    }
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 3);

    // Standing player can trample on stepOn (1/100).
    player.setShiftKeyDown(false);
    for (int i = 0;
         i < 1000 && parseIntProp(world.getBlock(eggPos), "eggs") == 3; ++i) {
      Blocks::TURTLE_EGG.stepOn(world, eggPos, world.getBlock(eggPos), player);
    }
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 2);

    // playerDestroy decreases eggs 2 -> 1, then 1 -> air.
    const BlockState twoEggs = world.getBlock(eggPos);
    world.removeBlock(eggPos);
    Blocks::TURTLE_EGG.playerDestroy(world, eggPos, twoEggs);
    assert(world.getBlock(eggPos).is(Blocks::TURTLE_EGG));
    assert(parseIntProp(world.getBlock(eggPos), "eggs") == 1);

    const BlockState oneEgg = world.getBlock(eggPos);
    world.removeBlock(eggPos);
    Blocks::TURTLE_EGG.playerDestroy(world, eggPos, oneEgg);
    assert(world.getBlock(eggPos).isAir());
  }
}

void testMossyCarpetStateMachineAndBonemeal() {
  World world;
  world.loadChunk(0, 0);

  const Pos pos{4, 64, 4};
  world.rawSetBlock(pos.relative(Direction::Down),
                    Blocks::GRASS_BLOCK.defaultState());
  // Solid wall to north and east at base level AND above level.
  world.rawSetBlock(pos.relative(Direction::North),
                    Blocks::STONE.defaultState());
  world.rawSetBlock(pos.relative(Direction::East),
                    Blocks::STONE.defaultState());
  world.rawSetBlock(pos.relative(Direction::Up).relative(Direction::North),
                    Blocks::STONE.defaultState());

  BlockPlaceContext ctx;
  ctx.targetPos = pos;
  auto placed = Blocks::PALE_MOSS_CARPET.getStateForPlacement(world, ctx);
  assert(placed.has_value());
  assert(placed->getView("bottom") == "true");
  assert(placed->getView("north") == "low");
  assert(placed->getView("east") == "low");
  assert(placed->getView("south") == "none");
  assert(placed->getView("west") == "none");
  assert(Blocks::PALE_MOSS_CARPET.canSurvive(world, pos, *placed));

  world.setBlock(pos, *placed, 3);
  assert(Blocks::PALE_MOSS_CARPET.isValidBonemealTarget(world, pos,
                                                        world.getBlock(pos)));
  assert(Blocks::PALE_MOSS_CARPET.isBonemealSuccess(world, world.random, pos,
                                                    world.getBlock(pos)));
  assert(Blocks::PALE_MOSS_CARPET.performBonemeal(world, pos,
                                                  world.getBlock(pos)));

  const BlockState topper = world.getBlock(pos.relative(Direction::Up));
  assert(topper.is(Blocks::PALE_MOSS_CARPET));
  assert(topper.getView("bottom") == "false");
  assert(topper.getView("north") == "low");
  assert(topper.getView("east") == "none");
  assert(Blocks::PALE_MOSS_CARPET.canSurvive(
      world, pos.relative(Direction::Up), topper));

  // Bottom carpet automatically updates north wall from low -> tall!
  const BlockState updatedBase = world.getBlock(pos);
  assert(updatedBase.getView("north") == "tall");
  assert(updatedBase.getView("east") == "low");

  // Already maxed topper -> no longer valid bonemeal target.
  assert(!Blocks::PALE_MOSS_CARPET.isValidBonemealTarget(
      world, pos, world.getBlock(pos)));

  // Removing the north upper stone breaks the topper north wall -> topper has
  // no faces -> turns to air, and bottom north returns to low.
  world.setBlock(pos.relative(Direction::Up).relative(Direction::North),
                 Blocks::AIR.defaultState(), 3);
  assert(world.getBlock(pos.relative(Direction::Up)).isAir());
  assert(world.getBlock(pos).getView("north") == "low");

  // Rotation check.
  const BlockState rot = Blocks::PALE_MOSS_CARPET.rotate(
      Blocks::PALE_MOSS_CARPET.defaultState()
          .with("north", "tall")
          .with("east", "low"),
      Rotation::Clockwise90);
  assert(rot.getView("east") == "tall");
  assert(rot.getView("south") == "low");
  assert(rot.getView("north") == "none");
}

void testGlowLichenMultifaceAndSpreader() {
  World world;
  world.loadChunk(0, 0);

  // 1) Placement on floor, waterlogged, and adding another face.
  const Pos pos{6, 64, 6};
  world.rawSetBlock(pos.relative(Direction::Down),
                    Blocks::STONE.defaultState());
  world.rawSetBlock(pos.relative(Direction::North),
                    Blocks::STONE.defaultState());
  world.rawSetBlock(pos, Blocks::WATER.defaultState());

  BlockPlaceContext ctx;
  ctx.targetPos = pos;
  ctx.playerPitch = 80.0f; // looking down
  ctx.playerYaw = 0.0f;
  auto placed = Blocks::GLOW_LICHEN.getStateForPlacement(world, ctx);
  assert(placed.has_value());
  assert(placed->getView("down") == "true");
  assert(placed->getView("waterlogged") == "true");
  assert(Blocks::GLOW_LICHEN.canSurvive(world, pos, *placed));
  world.setBlock(pos, *placed, 3);

  // Add north face on existing lichen.
  ItemStack lichenStack = itemStack("minecraft:glow_lichen", 1);
  ctx.heldItem = &lichenStack;
  ctx.playerPitch = 0.0f;
  ctx.playerYaw = 180.0f; // looking north
  assert(Blocks::GLOW_LICHEN.canBeReplaced(world.getBlock(pos), ctx));
  auto placed2 = Blocks::GLOW_LICHEN.getStateForPlacement(world, ctx);
  assert(placed2.has_value());
  assert(placed2->getView("down") == "true");
  assert(placed2->getView("north") == "true");
  world.setBlock(pos, *placed2, 3);

  // Removing north support drops north face while keeping down face.
  world.setBlock(pos.relative(Direction::North), Blocks::AIR.defaultState(), 3);
  assert(world.getBlock(pos).is(Blocks::GLOW_LICHEN));
  assert(world.getBlock(pos).getView("north") == "false");
  assert(world.getBlock(pos).getView("down") == "true");

  // Removing down support destroys lichen and restores waterlogged water.
  world.setBlock(pos.relative(Direction::Down), Blocks::AIR.defaultState(), 3);
  assert(world.getBlock(pos).is(Blocks::WATER));

  // 2) MultifaceSpreader bonemeal: SAME_POSITION, SAME_PLANE, WRAP_AROUND.
  // Case A: SAME_PLANE spread along a 3x3 stone floor (no exposed edges to wrap).
  World spWorld;
  spWorld.loadChunk(0, 0);
  for (int x = 3; x <= 5; ++x)
    for (int z = 3; z <= 5; ++z)
      spWorld.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
  spWorld.rawSetBlock({4, 64, 4},
                      Blocks::GLOW_LICHEN.defaultState().with("down", "true"));
  assert(Blocks::GLOW_LICHEN.isValidBonemealTarget(
      spWorld, {4, 64, 4}, spWorld.getBlock({4, 64, 4})));
  assert(Blocks::GLOW_LICHEN.performBonemeal(
      spWorld, {4, 64, 4}, spWorld.getBlock({4, 64, 4})));
  bool spreadAdjacent = false;
  for (Direction d : {Direction::North, Direction::South, Direction::West,
                      Direction::East}) {
    const Pos np = Pos{4, 64, 4}.relative(d);
    if (spWorld.getBlock(np).is(Blocks::GLOW_LICHEN) &&
        spWorld.getBlock(np).getView("down") == "true") {
      spreadAdjacent = true;
    }
  }
  assert(spreadAdjacent);

  // Case A2: SAME_POSITION spread onto an adjacent wall at the same block pos.
  spWorld.rawSetBlock({4, 64, 3}, Blocks::STONE.defaultState());
  spWorld.rawSetBlock({4, 64, 5}, Blocks::STONE.defaultState());
  spWorld.rawSetBlock({3, 64, 4}, Blocks::STONE.defaultState());
  spWorld.rawSetBlock({5, 64, 4}, Blocks::STONE.defaultState());
  assert(Blocks::GLOW_LICHEN.performBonemeal(
      spWorld, {4, 64, 4}, spWorld.getBlock({4, 64, 4})));
  {
    const BlockState center = spWorld.getBlock({4, 64, 4});
    assert(center.getView("north") == "true" ||
           center.getView("south") == "true" ||
           center.getView("west") == "true" ||
           center.getView("east") == "true");
  }

  // Case B: WRAP_AROUND around single floating stone pillar at (10, 65, 10).
  spWorld.rawSetBlock({10, 65, 10}, Blocks::STONE.defaultState());
  spWorld.rawSetBlock({10, 66, 10},
                      Blocks::GLOW_LICHEN.defaultState().with("down", "true"));
  assert(Blocks::GLOW_LICHEN.isValidBonemealTarget(
      spWorld, {10, 66, 10}, spWorld.getBlock({10, 66, 10})));
  assert(Blocks::GLOW_LICHEN.performBonemeal(
      spWorld, {10, 66, 10}, spWorld.getBlock({10, 66, 10})));
  bool wrapped = false;
  for (Direction d : {Direction::North, Direction::South, Direction::West,
                      Direction::East}) {
    const Pos np = Pos{10, 65, 10}.relative(d);
    const BlockState ns = spWorld.getBlock(np);
    if (ns.is(Blocks::GLOW_LICHEN) &&
        ns.getView(directionName(opposite(d))) == "true") {
      wrapped = true;
    }
  }
  assert(wrapped);

  // Case C: all 6 faces occupied -> canBeReplaced is false.
  const BlockState allFaces = Blocks::GLOW_LICHEN.defaultState()
                                  .with("down", "true")
                                  .with("up", "true")
                                  .with("north", "true")
                                  .with("south", "true")
                                  .with("east", "true")
                                  .with("west", "true");
  assert(!Blocks::GLOW_LICHEN.canBeReplaced(allFaces, ctx));
}

void testNetherPortalPlacementAndRotation() {
  World world;
  world.loadChunk(0, 0);
  BlockPlaceContext ctx;
  ctx.targetPos = {2, 64, 2};
  auto placed = Blocks::NETHER_PORTAL.getStateForPlacement(world, ctx);
  assert(placed.has_value());
  assert(placed->getView("axis") == "x");

  const BlockState rot90 =
      Blocks::NETHER_PORTAL.rotate(*placed, Rotation::Clockwise90);
  assert(rot90.getView("axis") == "z");
  const BlockState rot180 =
      Blocks::NETHER_PORTAL.rotate(*placed, Rotation::Clockwise180);
  assert(rot180.getView("axis") == "x");
  const BlockState rot270 =
      Blocks::NETHER_PORTAL.rotate(*placed, Rotation::Counterclockwise90);
  assert(rot270.getView("axis") == "z");
}

void testFrogspawnLifecycleAndTadpoles() {
  World world;
  world.loadChunk(0, 0);
  EffectRecorder rec(world);

  const Pos pos{4, 65, 4};
  world.rawSetBlock(pos.relative(Direction::Down),
                    Blocks::WATER.defaultState());
  world.setBlock(pos, Blocks::FROGSPAWN.defaultState(), 3);
  assert(world.hasScheduledTick(pos, Blocks::FROGSPAWN));
  assert(Blocks::FROGSPAWN.canSurvive(world, pos, world.getBlock(pos)));

  // Flowing water does not satisfy FluidTags.SUPPORTS_FROGSPAWN.
  const Pos flowingPos{6, 65, 6};
  world.rawSetBlock(flowingPos.relative(Direction::Down),
                    Blocks::WATER.defaultState().with("level", "1"));
  assert(!Blocks::FROGSPAWN.canSurvive(world, flowingPos,
                                       Blocks::FROGSPAWN.defaultState()));

  // Tick hatches 2..5 persistent tadpoles.
  const std::size_t before = world.entities.size();
  world.random.setSeed(777);
  Blocks::FROGSPAWN.tick(world, pos, world.getBlock(pos), world.random);
  assert(world.getBlock(pos).isAir());
  assert(rec.hasSound("minecraft:block.frogspawn.hatch"));
  const std::size_t spawned = world.entities.size() - before;
  assert(spawned >= 2 && spawned <= 5);
  for (std::size_t i = before; i < world.entities.size(); ++i) {
    auto *tadpole = dynamic_cast<Tadpole *>(world.entities[i].get());
    assert(tadpole != nullptr);
    assert(tadpole->isPersistenceRequired());
    assert(tadpole->position.x >= pos.x + 0.19 &&
           tadpole->position.x <= pos.x + 0.81);
    assert(tadpole->position.z >= pos.z + 0.19 &&
           tadpole->position.z <= pos.z + 0.81);
    assert(std::abs(tadpole->position.y - (pos.y - 0.5)) < 1e-6);
    assert(tadpole->yaw >= 1.0f && tadpole->yaw <= 360.0f);
  }
}

void testSnifferEggBoostAndHatching() {
  World world;
  world.loadChunk(0, 0);
  EffectRecorder rec(world);

  // 1) Boosted on moss_block: emits PARTICLES_EGG_CRACK (3009) & schedules [4000, 4300).
  const Pos boostPos{4, 64, 4};
  world.rawSetBlock(boostPos.relative(Direction::Down),
                    Blocks::MOSS_BLOCK.defaultState());
  world.setBlock(boostPos, Blocks::SNIFFER_EGG.defaultState(), 3);
  assert(rec.hasLevelEvent(LevelEvents::PARTICLES_EGG_CRACK));
  bool foundBoostTick = false;
  for (const auto &t : world.scheduledTicks()) {
    if (t.pos == boostPos && t.block == Blocks::SNIFFER_EGG.name()) {
      const std::int64_t delay = t.trigger - world.gameTime();
      assert(delay >= 4000 && delay < 4300);
      foundBoostTick = true;
    }
  }
  assert(foundBoostTick);

  // 2) Regular on stone: no 3009 & schedules [8000, 8300).
  rec.clear();
  const Pos regPos{8, 64, 8};
  world.rawSetBlock(regPos.relative(Direction::Down),
                    Blocks::STONE.defaultState());
  world.setBlock(regPos, Blocks::SNIFFER_EGG.defaultState(), 3);
  assert(!rec.hasLevelEvent(LevelEvents::PARTICLES_EGG_CRACK));
  bool foundRegTick = false;
  for (const auto &t : world.scheduledTicks()) {
    if (t.pos == regPos && t.block == Blocks::SNIFFER_EGG.name()) {
      const std::int64_t delay = t.trigger - world.gameTime();
      assert(delay >= 8000 && delay < 8300);
      foundRegTick = true;
    }
  }
  assert(foundRegTick);

  // 3) Hatching progression 0 -> 1 -> 2 -> baby Sniffer (-48000).
  rec.clear();
  Blocks::SNIFFER_EGG.tick(world, boostPos, world.getBlock(boostPos),
                           world.random);
  assert(parseIntProp(world.getBlock(boostPos), "hatch") == 1);
  assert(rec.hasSound("minecraft:block.sniffer_egg.crack"));

  rec.clear();
  Blocks::SNIFFER_EGG.tick(world, boostPos, world.getBlock(boostPos),
                           world.random);
  assert(parseIntProp(world.getBlock(boostPos), "hatch") == 2);
  assert(rec.hasSound("minecraft:block.sniffer_egg.crack"));

  rec.clear();
  const std::size_t beforeSniffer = world.entities.size();
  Blocks::SNIFFER_EGG.tick(world, boostPos, world.getBlock(boostPos),
                           world.random);
  assert(world.getBlock(boostPos).isAir());
  assert(rec.hasSound("minecraft:block.sniffer_egg.hatch"));
  assert(world.entities.size() == beforeSniffer + 1);
  auto *sniffer = dynamic_cast<Sniffer *>(world.entities.back().get());
  assert(sniffer != nullptr);
  assert(sniffer->isBaby());
  assert(sniffer->getAge() == Sniffer::kBabyStartAge);
}

void testDriedGhastHydrationDryingAndHatching() {
  World world;
  world.loadChunk(0, 0);
  EffectRecorder rec(world);

  // 1) Placement in water source vs air + setPlacedBy sound.
  const Pos pos{4, 64, 4};
  world.rawSetBlock(pos, Blocks::WATER.defaultState());
  BlockPlaceContext ctx;
  ctx.targetPos = pos;
  ctx.horizontalFacing = Direction::North;
  auto placed = Blocks::DRIED_GHAST.getStateForPlacement(world, ctx);
  assert(placed.has_value());
  assert(placed->getView("waterlogged") == "true");
  assert(placed->getView("facing") == "south");
  world.setBlock(pos, *placed, 3);
  Blocks::DRIED_GHAST.setPlacedBy(world, pos, world.getBlock(pos));
  assert(rec.hasSound("minecraft:block.dried_ghast.place_in_water"));

  // Dry placement sound.
  rec.clear();
  const Pos dryPos{8, 64, 8};
  BlockPlaceContext dryCtx;
  dryCtx.targetPos = dryPos;
  dryCtx.horizontalFacing = Direction::East;
  auto dryPlaced = Blocks::DRIED_GHAST.getStateForPlacement(world, dryCtx);
  assert(dryPlaced.has_value());
  assert(dryPlaced->getView("waterlogged") == "false");
  assert(dryPlaced->getView("facing") == "west");
  world.setBlock(dryPos, *dryPlaced, 3);
  Blocks::DRIED_GHAST.setPlacedBy(world, dryPos, world.getBlock(dryPos));
  assert(rec.hasSound("minecraft:block.dried_ghast.place"));

  // 2) randomTick schedules 5000 ticks when waterlogged or hydration > 0.
  world.rules.randomTickSpeed = 4096;
  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(world.hasScheduledTick(pos, Blocks::DRIED_GHAST));
  assert(!world.hasScheduledTick(dryPos, Blocks::DRIED_GHAST));

  // 3) Un-waterlogged drying 2 -> 1 -> 0.
  world.rawSetBlock(dryPos,
                    world.getBlock(dryPos).with("hydration", "2"));
  Blocks::DRIED_GHAST.tick(world, dryPos, world.getBlock(dryPos), world.random);
  assert(parseIntProp(world.getBlock(dryPos), "hydration") == 1);
  Blocks::DRIED_GHAST.tick(world, dryPos, world.getBlock(dryPos), world.random);
  assert(parseIntProp(world.getBlock(dryPos), "hydration") == 0);

  // 4) Waterlogged hydration 0 -> 1 -> 2 -> 3 -> spawns baby HappyGhast.
  for (int expected = 1; expected <= 3; ++expected) {
    rec.clear();
    Blocks::DRIED_GHAST.tick(world, pos, world.getBlock(pos), world.random);
    assert(parseIntProp(world.getBlock(pos), "hydration") == expected);
    assert(rec.hasSound("minecraft:block.dried_ghast.transition"));
  }

  rec.clear();
  const std::size_t beforeGhast = world.entities.size();
  Blocks::DRIED_GHAST.tick(world, pos, world.getBlock(pos), world.random);
  assert(world.getBlock(pos).is(Blocks::WATER)); // waterlogged leaves water!
  assert(world.entities.size() == beforeGhast + 1);
  assert(rec.hasEntitySound("minecraft:entity.ghastling.spawn"));
  auto *ghast = dynamic_cast<Mob *>(world.entities.back().get());
  assert(ghast != nullptr);
  assert(ghast->typeName() == "minecraft:happy_ghast");
  assert(ghast->isBaby());
  assert(std::abs(ghast->yaw - 0.0f) < 1e-5f); // facing=south -> yRot=0
}

} // namespace

int main() {
  testSpongeBfsAndWetSpongeEvaporation();
  testTurtleEggPlacementHatchAndTrample();
  testMossyCarpetStateMachineAndBonemeal();
  testGlowLichenMultifaceAndSpreader();
  testNetherPortalPlacementAndRotation();
  testFrogspawnLifecycleAndTadpoles();
  testSnifferEggBoostAndHatching();
  testDriedGhastHydrationDryingAndHatching();
  std::printf("sponge_turtle_misc_tests: ALL PASS\n");
  return 0;
}
