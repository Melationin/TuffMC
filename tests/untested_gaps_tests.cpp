#include "tuff/world/block/block.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/light/light.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tuff;

void require(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "untested_gaps_tests failed: " << message << "\n";
    std::exit(1);
  }
}

struct RecordedGameEvent {
  GameEventId id = GameEventId::Step;
  Vec3 pos{};
};

struct WorldEventCapture {
  std::vector<SoundBroadcast> sounds;
  std::vector<RecordedGameEvent> gameEvents;

  void attach(World &world) {
    world.observers().soundObserver = [this](const SoundBroadcast &s) {
      sounds.push_back(s);
    };
    world.observers().gameEventObserver =
        [this](GameEventId id, Vec3 pos, const GameEventContext &) {
          gameEvents.push_back({id, pos});
        };
  }

  void clear() {
    sounds.clear();
    gameEvents.clear();
  }

  int countSounds(std::string_view id) const {
    int count = 0;
    for (const auto &s : sounds) {
      if (s.soundId == id)
        ++count;
    }
    return count;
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

// 轻量桥接：把 `RandomTickAccess` 接到真实 `World`（含 `LightService` 光照查询与事件广播）。
class WorldRandomTickBridge final : public RandomTickAccess {
public:
  explicit WorldRandomTickBridge(World &world) : world_(world) {}

  BlockState getBlock(Pos pos) const override { return world_.getBlock(pos); }

  std::optional<bool> isFullFluid(Pos pos) const override {
    const FluidState fluid = fluidStateOf(world_.getBlock(pos));
    return !fluid.isEmpty() && fluid.isSource();
  }

  std::optional<bool> isWaterFluid(Pos pos) const override {
    return fluidStateOf(world_.getBlock(pos)).getType().isSame(Fluids::water());
  }

  std::optional<int> lightBlockIntoUp(BlockState from, Pos above) const override {
    if (!world_.lightingEnabled())
      return std::nullopt;
    const BlockState aboveState = world_.getBlock(above);
    const BlockLightProperties &fromProps = lightPropertiesOf(from);
    const BlockLightProperties &toProps = lightPropertiesOf(aboveState);
    return std::max(fromProps.dampening, toProps.dampening);
  }

  std::optional<int> maxLocalRawBrightness(Pos pos) const override {
    return world_.rawBrightness(pos);
  }

  std::optional<int> blockBrightness(Pos pos) const override {
    return world_.blockBrightness(pos);
  }

  std::optional<bool> isSnowySetting(Pos) const override { return false; }

  void setBlockAndUpdate(Pos pos, BlockState state) override {
    world_.setBlock(pos, state, 3);
  }

  void setBlock(Pos pos, BlockState state, int flags) override {
    lastSetBlockFlags = flags;
    world_.setBlock(pos, state, flags);
  }

  std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
    return std::nullopt;
  }

  bool isLoaded(Pos) const override { return true; }
  bool hasChunkAt(Pos) const override { return true; }

  void gameEvent(GameEventId event, Pos pos,
                 const GameEventContext &ctx) override {
    world_.gameEvent(event, pos, ctx);
  }

  int lastSetBlockFlags = -1;

private:
  World &world_;
};

int countEntitiesByType(const World &world, std::string_view typeId) {
  int count = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->type().name == typeId)
      ++count;
  }
  return count;
}

template <typename T>
T *findLatestEntity(const World &world, std::string_view typeId) {
  for (auto it = world.entities.rbegin(); it != world.entities.rend(); ++it) {
    if (*it && !(*it)->isRemoved() && (*it)->type().name == typeId)
      return dynamic_cast<T *>(it->get());
  }
  return nullptr;
}

void ensureChunksLoaded(World &world, int minX, int maxX, int minZ, int maxZ) {
  const int minCx = minX >> 4;
  const int maxCx = maxX >> 4;
  const int minCz = minZ >> 4;
  const int maxCz = maxZ >> 4;
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      if (!world.isLoaded({cx * 16, 64, cz * 16}))
        world.loadChunk(cx, cz);
    }
  }
}

void clearBoxToAir(World &world, Pos minPos, Pos maxPos) {
  ensureChunksLoaded(world, minPos.x, maxPos.x, minPos.z, maxPos.z);
  for (int x = minPos.x; x <= maxPos.x; ++x) {
    for (int y = minPos.y; y <= maxPos.y; ++y) {
      for (int z = minPos.z; z <= maxPos.z; ++z) {
        world.rawSetBlock({x, y, z}, Blocks::AIR.defaultState());
      }
    }
  }
}

void buildFloor(World &world, int minX, int maxX, int y, int minZ, int maxZ,
                const BlockState &state) {
  ensureChunksLoaded(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.rawSetBlock({x, y, z}, state);
    }
  }
}

void flushLighting(World &world) {
  require(world.lightService() != nullptr, "lighting service must be enabled");
  world.lightService()->waitIdleForTesting();
  world.lightService()->drainPublished();
}

// 查找下一次 `random.nextInt(bound) == 0` 对应的种子，便于对随机刻分支做确定性单步验证。
std::uint64_t findSeedWhereNextIntIsZero(int bound, int startSeed = 1) {
  for (int s = startSeed; s < startSeed + 10000; ++s) {
    Random probe(static_cast<std::uint64_t>(s));
    if (probe.nextInt(bound) == 0)
      return static_cast<std::uint64_t>(s);
  }
  require(false, "failed to find deterministic nextInt(bound) == 0 seed");
  return 0;
}

std::uint64_t findSeedWhereNextIntIsNonZero(int bound, int startSeed = 1) {
  for (int s = startSeed; s < startSeed + 10000; ++s) {
    Random probe(static_cast<std::uint64_t>(s));
    if (probe.nextInt(bound) != 0)
      return static_cast<std::uint64_t>(s);
  }
  require(false, "failed to find deterministic nextInt(bound) != 0 seed");
  return 0;
}

int totalDroppedItemCount(const World &world, std::string_view itemId) {
  int total = 0;
  for (const auto &e : world.entities) {
    if (!e || e->isRemoved() || !e->isItemEntity())
      continue;
    const auto *itemEnt = dynamic_cast<const ItemEntity *>(e.get());
    if (itemEnt && itemEnt->item.is(itemId))
      total += itemEnt->item.count;
  }
  return total;
}

// ============================================================================
// 1. blocks.building.golem_patterns
// ============================================================================

void testSnowGolemPatterns() {
  World world;
  buildFloor(world, -4, 4, 63, -4, 4, Blocks::STONE.defaultState());

  // 1a. Carved Pumpkin spawns Snow Golem and clears 3-block column.
  world.setBlock({0, 64, 0}, Blocks::SNOW_BLOCK.defaultState());
  world.setBlock({0, 65, 0}, Blocks::SNOW_BLOCK.defaultState());
  world.setBlock({0, 66, 0},
                 Blocks::CARVED_PUMPKIN.defaultState().with("facing", "east"));

  require(countEntitiesByType(world, "minecraft:snow_golem") == 1,
          "carved pumpkin over 2 snow blocks should spawn 1 snow golem");
  const Entity *golem1 = findLatestEntity<Entity>(world, "minecraft:snow_golem");
  require(golem1 != nullptr, "snow golem pointer present");
  require(std::abs(golem1->position.x - 0.5) < 1e-6 &&
              std::abs(golem1->position.y - 64.05) < 1e-6 &&
              std::abs(golem1->position.z - 0.5) < 1e-6,
          "snow golem spawns centered on bottom block + 0.05 y");
  require(world.getBlock({0, 64, 0}).isAir() &&
              world.getBlock({0, 65, 0}).isAir() &&
              world.getBlock({0, 66, 0}).isAir(),
          "snow golem pattern blocks are cleared to air");

  // 1b. Jack-o'-Lantern also triggers Snow Golem spawning (PUMPKINS_PREDICATE).
  world.setBlock({2, 64, 2}, Blocks::SNOW_BLOCK.defaultState());
  world.setBlock({2, 65, 2}, Blocks::SNOW_BLOCK.defaultState());
  world.setBlock({2, 66, 2},
                 Blocks::JACK_O_LANTERN.defaultState().with("facing", "west"));

  require(countEntitiesByType(world, "minecraft:snow_golem") == 2,
          "jack o'lantern over 2 snow blocks should also spawn snow golem");
  require(world.getBlock({2, 64, 2}).isAir() &&
              world.getBlock({2, 65, 2}).isAir() &&
              world.getBlock({2, 66, 2}).isAir(),
          "jack o'lantern snow golem pattern blocks are cleared to air");
}

void testIronGolemPatternsBothAxes() {
  World world;
  buildFloor(world, -8, 12, 63, -8, 12, Blocks::STONE.defaultState());

  // 2a. X-axis arms with Carved Pumpkin across horizontal facings.
  const std::array<std::string_view, 4> facings = {"north", "south", "west",
                                                    "east"};
  for (int i = 0; i < 4; ++i) {
    const int baseX = -4 + i * 4;
    clearBoxToAir(world, {baseX - 1, 64, -1}, {baseX + 1, 66, 1});
    world.setBlock({baseX, 64, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock({baseX, 65, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock({baseX - 1, 65, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock({baseX + 1, 65, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock(
        {baseX, 66, 0},
        Blocks::CARVED_PUMPKIN.defaultState().with("facing", facings[i]));

    require(countEntitiesByType(world, "minecraft:iron_golem") == i + 1,
            "iron golem X-axis pattern spawns regardless of pumpkin facing");
    auto *golem = findLatestEntity<IronGolem>(world, "minecraft:iron_golem");
    require(golem != nullptr && golem->isPlayerCreated(),
            "spawned iron golem must be marked playerCreated");
    require(std::abs(golem->position.x - (baseX + 0.5)) < 1e-6 &&
                std::abs(golem->position.y - 64.05) < 1e-6 &&
                std::abs(golem->position.z - 0.5) < 1e-6,
            "iron golem spawns centered on bottom center block + 0.05 y");
    require(world.getBlock({baseX, 64, 0}).isAir() &&
                world.getBlock({baseX, 65, 0}).isAir() &&
                world.getBlock({baseX - 1, 65, 0}).isAir() &&
                world.getBlock({baseX + 1, 65, 0}).isAir() &&
                world.getBlock({baseX, 66, 0}).isAir(),
            "all 5 X-axis iron golem pattern blocks are cleared");
  }

  // 2b. Z-axis arms with Jack-o'-Lantern.
  clearBoxToAir(world, {-1, 64, 5}, {1, 66, 9});
  world.setBlock({0, 64, 7}, Blocks::IRON_BLOCK.defaultState());
  world.setBlock({0, 65, 7}, Blocks::IRON_BLOCK.defaultState());
  world.setBlock({0, 65, 6}, Blocks::IRON_BLOCK.defaultState());
  world.setBlock({0, 65, 8}, Blocks::IRON_BLOCK.defaultState());
  world.setBlock({0, 66, 7},
                 Blocks::JACK_O_LANTERN.defaultState().with("facing", "north"));

  require(countEntitiesByType(world, "minecraft:iron_golem") == 5,
          "iron golem Z-axis pattern with jack o'lantern spawns golem");
  auto *zGolem = findLatestEntity<IronGolem>(world, "minecraft:iron_golem");
  require(zGolem != nullptr && zGolem->isPlayerCreated(),
          "Z-axis iron golem must also be marked playerCreated");
  require(world.getBlock({0, 64, 7}).isAir() &&
              world.getBlock({0, 65, 7}).isAir() &&
              world.getBlock({0, 65, 6}).isAir() &&
              world.getBlock({0, 65, 8}).isAir() &&
              world.getBlock({0, 66, 7}).isAir(),
          "all 5 Z-axis iron golem pattern blocks are cleared");
}

void testGolemCornerObstructionsAndGuards() {
  World world;
  buildFloor(world, -6, 6, 63, -6, 6, Blocks::STONE.defaultState());

  // 3a. Each of the 4 corner blocks around X-axis Iron Golem must be air.
  const std::array<Pos, 4> corners = {
      Pos{-1, 66, 0}, Pos{1, 66, 0}, Pos{-1, 64, 0}, Pos{1, 64, 0}};
  for (const Pos &blocker : corners) {
    clearBoxToAir(world, {-2, 64, -2}, {2, 67, 2});
    world.setBlock({0, 64, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock({0, 65, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock({-1, 65, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock({1, 65, 0}, Blocks::IRON_BLOCK.defaultState());
    world.setBlock(blocker, Blocks::STONE.defaultState());
    world.setBlock({0, 66, 0}, Blocks::CARVED_PUMPKIN.defaultState());
    require(countEntitiesByType(world, "minecraft:iron_golem") == 0,
            "non-air corner around iron golem T-shape must block spawn");
    require(world.getBlock({0, 64, 0}).is(Blocks::IRON_BLOCK) &&
                world.getBlock({0, 66, 0}).is(Blocks::CARVED_PUMPKIN),
            "blocked iron golem pattern must leave blocks intact");
  }

  // 3b. oldState.sameBlock(state) guard prevents respawn on state change, while
  // switching CARVED_PUMPKIN -> JACK_O_LANTERN triggers respawn.
  clearBoxToAir(world, {3, 64, 3}, {5, 67, 5});
  world.setBlock({4, 66, 4},
                 Blocks::CARVED_PUMPKIN.defaultState().with("facing", "north"));
  world.setBlock({4, 64, 4}, Blocks::SNOW_BLOCK.defaultState());
  world.setBlock({4, 65, 4}, Blocks::SNOW_BLOCK.defaultState());
  require(countEntitiesByType(world, "minecraft:snow_golem") == 0,
          "snow placed below existing pumpkin does not spawn golem");
  world.setBlock({4, 66, 4},
                 Blocks::CARVED_PUMPKIN.defaultState().with("facing", "south"));
  require(countEntitiesByType(world, "minecraft:snow_golem") == 0,
          "same-block state replacement must not trigger golem spawn");
  world.setBlock({4, 66, 4},
                 Blocks::JACK_O_LANTERN.defaultState().with("facing", "south"));
  require(countEntitiesByType(world, "minecraft:snow_golem") == 1,
          "different pumpkin block replacement triggers snow golem spawn");

  // 3c. Bottom-of-world unloaded boundary guard (minY = -64).
  world.setBlock({0, -64, 0}, Blocks::SNOW_BLOCK.defaultState());
  world.setBlock({0, -63, 0}, Blocks::CARVED_PUMPKIN.defaultState());
  require(countEntitiesByType(world, "minecraft:snow_golem") == 1,
          "incomplete snow column at world bottom must not crash or spawn");

  // 3d. Placement orientation, rotation & mirroring on both pumpkin blocks.
  for (const Block *blk : {&Blocks::CARVED_PUMPKIN, &Blocks::JACK_O_LANTERN}) {
    BlockPlaceContext placeNorth;
    placeNorth.horizontalFacing = Direction::North;
    placeNorth.playerYaw = 180.0f;
    auto placedNorth = blk->getStateForPlacement(world, placeNorth);
    require(placedNorth && placedNorth->getView("facing") == "south",
            "pumpkin getStateForPlacement faces opposite horizontalFacing (N->S)");

    BlockPlaceContext placeWest;
    placeWest.horizontalFacing = Direction::West;
    placeWest.playerYaw = 90.0f;
    auto placedWest = blk->getStateForPlacement(world, placeWest);
    require(placedWest && placedWest->getView("facing") == "east",
            "pumpkin getStateForPlacement faces opposite horizontalFacing (W->E)");

    const BlockState n = blk->defaultState().with("facing", "north");
    require(blk->rotate(n, Rotation::Clockwise90).getView("facing") == "east",
            "pumpkin Clockwise90 rotates north to east");
    require(blk->rotate(n, Rotation::Clockwise180).getView("facing") == "south",
            "pumpkin Clockwise180 rotates north to south");
    require(blk->rotate(n, Rotation::Counterclockwise90).getView("facing") ==
                "west",
            "pumpkin Counterclockwise90 rotates north to west");
    require(blk->mirror(n, Mirror::LeftRight).getView("facing") == "south",
            "pumpkin LeftRight mirrors north to south");
    const BlockState e = blk->defaultState().with("facing", "east");
    require(blk->mirror(e, Mirror::LeftRight).getView("facing") == "east",
            "pumpkin LeftRight preserves east");
    require(blk->mirror(e, Mirror::FrontBack).getView("facing") == "west",
            "pumpkin FrontBack mirrors east to west");
  }

  // 3e. Copper Golem entity creation verification.
  require(canCreateEntityById("minecraft:copper_golem"),
          "CopperGolem mob must be supported and creatable");
  auto copperGolem =
      createEntityById(world, "minecraft:copper_golem", {0.5, 64.0, 0.5});
  require(dynamic_cast<CopperGolem *>(copperGolem.get()) != nullptr,
          "createEntityById(minecraft:copper_golem) returns CopperGolem");
}

void testGolemPatterns() {
  testSnowGolemPatterns();
  testIronGolemPatternsBothAxes();
  testGolemCornerObstructionsAndGuards();
}

// ============================================================================
// 2. blocks.flora.specialty_crops
// ============================================================================

void testCocoaRandomTickAndBonemeal() {
  World world;
  ensureChunksLoaded(world, 0, 15, 0, 15);
  WorldRandomTickBridge rt(world);
  const Pos logPos{4, 65, 4};
  const Pos cocoaPos{4, 65, 3};
  world.setBlock(logPos, Blocks::JUNGLE_LOG.defaultState());
  world.setBlock(cocoaPos, Blocks::COCOA.defaultState()
                               .with("facing", "south")
                               .with("age", "0"));

  require(Blocks::COCOA.defaultState().with("age", "0").isRandomlyTicking() ==
              std::optional<bool>(true),
          "cocoa age 0 must randomly tick");
  require(Blocks::COCOA.defaultState().with("age", "1").isRandomlyTicking() ==
              std::optional<bool>(true),
          "cocoa age 1 must randomly tick");
  require(Blocks::COCOA.defaultState().with("age", "2").isRandomlyTicking() ==
              std::optional<bool>(false),
          "cocoa age 2 must not randomly tick");
  const BlockState cocoaState = world.getBlock(cocoaPos);
  require(cocoaState.block().canSurvive(world, cocoaPos, cocoaState),
          "cocoa facing south survives when attached to south jungle log");

  // 1/5 randomTick rejection keeps age=0.
  Random missRng(findSeedWhereNextIntIsNonZero(5, 1));
  require(world.getBlock(cocoaPos).randomTick(rt, cocoaPos, missRng) ==
              RandomTickResult::Applied,
          "cocoa randomTick miss returns Applied");
  require(world.getBlock(cocoaPos).getView("age") == "0",
          "cocoa does not advance when nextInt(5) != 0");

  // 1/5 randomTick hit advances age 0 -> 1 -> 2 and preserves flags=2, no-op at 2.
  Random hitRng1(findSeedWhereNextIntIsZero(5, 1));
  require(world.getBlock(cocoaPos).randomTick(rt, cocoaPos, hitRng1) ==
              RandomTickResult::Applied,
          "cocoa randomTick hit returns Applied");
  require(world.getBlock(cocoaPos).getView("age") == "1" &&
              rt.lastSetBlockFlags == 2,
          "cocoa randomTick advances 0 -> 1 with flags 2");

  Random hitRng2(findSeedWhereNextIntIsZero(5, 1));
  (void)world.getBlock(cocoaPos).randomTick(rt, cocoaPos, hitRng2);
  require(world.getBlock(cocoaPos).getView("age") == "2",
          "cocoa randomTick advances 1 -> 2");

  Random hitRng3(findSeedWhereNextIntIsZero(5, 1));
  (void)world.getBlock(cocoaPos).randomTick(rt, cocoaPos, hitRng3);
  require(world.getBlock(cocoaPos).getView("age") == "2",
          "cocoa randomTick never exceeds age 2");

  // Bonemeal lifecycle 0 -> 1 -> 2 and refusal at age 2.
  world.setBlock(cocoaPos, Blocks::COCOA.defaultState()
                               .with("facing", "south")
                               .with("age", "0"));
  require(Blocks::COCOA.isValidBonemealTarget(world, cocoaPos,
                                              world.getBlock(cocoaPos)),
          "cocoa age 0 is valid bonemeal target");
  ItemStack bonemeal = itemStack(Items::BONE_MEAL, 3);
  ItemUseOnParams useParams;
  useParams.clickedPos = cocoaPos;
  useParams.clickedFace = Direction::Up;

  const ItemUseResult r1 =
      Items::BONE_MEAL.useOn(world, bonemeal, useParams);
  require(r1.consumesAction() && bonemeal.count == 2 &&
              world.getBlock(cocoaPos).getView("age") == "1",
          "bonemeal advances cocoa 0 -> 1 and shrinks stack");

  const ItemUseResult r2 =
      Items::BONE_MEAL.useOn(world, bonemeal, useParams);
  require(r2.consumesAction() && bonemeal.count == 1 &&
              world.getBlock(cocoaPos).getView("age") == "2",
          "bonemeal advances cocoa 1 -> 2 and shrinks stack");

  require(!Blocks::COCOA.isValidBonemealTarget(world, cocoaPos,
                                               world.getBlock(cocoaPos)),
          "cocoa age 2 is not a valid bonemeal target");
  const ItemUseResult r3 =
      Items::BONE_MEAL.useOn(world, bonemeal, useParams);
  require(!r3.consumesAction() && bonemeal.count == 1 &&
              world.getBlock(cocoaPos).getView("age") == "2",
          "bonemeal at cocoa age 2 fails and preserves stack");
}

void testSweetBerryBushLightGateBonemealAndHarvest() {
  require(Blocks::SWEET_BERRY_BUSH.defaultState()
                  .with("age", "0")
                  .isRandomlyTicking() == std::optional<bool>(true),
          "sweet berry bush age 0 randomly ticks");
  require(Blocks::SWEET_BERRY_BUSH.defaultState()
                  .with("age", "2")
                  .isRandomlyTicking() == std::optional<bool>(true),
          "sweet berry bush age 2 randomly ticks");
  require(Blocks::SWEET_BERRY_BUSH.defaultState()
                  .with("age", "3")
                  .isRandomlyTicking() == std::optional<bool>(false),
          "sweet berry bush age 3 does not randomly tick");

  // 2a. Without lighting enabled, rawBrightness is nullopt -> Unsupported on hit.
  {
    World unlitWorld;
    ensureChunksLoaded(unlitWorld, 0, 15, 0, 15);
    WorldRandomTickBridge unlitRt(unlitWorld);
    const Pos bushPos{6, 64, 6};
    unlitWorld.rawSetBlock(bushPos,
                           Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "0"));
    Random hitRng(findSeedWhereNextIntIsZero(5, 1));
    require(unlitWorld.getBlock(bushPos).randomTick(unlitRt, bushPos, hitRng) ==
                RandomTickResult::Unsupported,
            "sweet berry bush returns Unsupported without lighting data");
  }

  // 2b. Real LightService brightness < 9 gate vs >= 9 growth.
  {
    World world;
    ensureChunksLoaded(world, 0, 15, 0, 15);
    WorldEventCapture cap;
    cap.attach(world);
    world.enableLighting();

    const Pos bushPos{8, 40, 8};
    // Build sealed dark 5x5x5 stone room around bushPos (no sky or block light).
    for (int x = 6; x <= 10; ++x) {
      for (int y = 38; y <= 43; ++y) {
        for (int z = 6; z <= 10; ++z) {
          const bool boundary =
              (x == 6 || x == 10 || y == 38 || y == 43 || z == 6 || z == 10);
          world.rawSetBlock({x, y, z}, boundary ? Blocks::STONE.defaultState()
                                                : Blocks::AIR.defaultState());
        }
      }
    }
    world.rawSetBlock({8, 39, 8}, Blocks::GRASS_BLOCK.defaultState());
    world.rawSetBlock(bushPos,
                      Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "0"));
    flushLighting(world);

    const auto darkAbove = world.rawBrightness(bushPos.relative(Direction::Up));
    require(darkAbove && *darkAbove < 9,
            "sealed chamber above bush has brightness < 9");

    WorldRandomTickBridge rt(world);
    for (int i = 0; i < 60; ++i) {
      Random hitRng(findSeedWhereNextIntIsZero(5, i + 1));
      require(world.getBlock(bushPos).randomTick(rt, bushPos, hitRng) ==
                  RandomTickResult::Applied,
              "dark randomTick returns Applied");
    }
    require(world.getBlock(bushPos).getView("age") == "0" &&
                cap.countGameEvents(GameEventId::BlockChange) == 0,
            "sweet berry bush must not grow when brightness above < 9");

    // Place glowstone inside room to raise brightness above bush to >= 9.
    world.setBlock({8, 42, 8}, Blocks::GLOWSTONE.defaultState());
    flushLighting(world);
    cap.clear();

    const auto litAbove = world.rawBrightness(bushPos.relative(Direction::Up));
    require(litAbove && *litAbove >= 9,
            "glowstone brings brightness above bush to >= 9");

    for (int expectedAge = 1; expectedAge <= 3; ++expectedAge) {
      Random hitRng(findSeedWhereNextIntIsZero(5, expectedAge * 10));
      require(world.getBlock(bushPos).randomTick(rt, bushPos, hitRng) ==
                  RandomTickResult::Applied,
              "lit randomTick returns Applied");
      require(world.getBlock(bushPos).getView("age") ==
                  std::to_string(expectedAge),
              "sweet berry bush grows step by step when brightness >= 9");
    }
    require(cap.countGameEvents(GameEventId::BlockChange) == 3,
            "each sweet berry bush randomTick growth emits BlockChange");
  }

  // 2c. Bonemeal + age 2/3 berry harvest + BONE_MEAL precedence.
  {
    World world;
    ensureChunksLoaded(world, 0, 15, 0, 15);
    require(world.lootTables().find("minecraft:harvest/sweet_berry_bush") !=
                nullptr,
            "harvest/sweet_berry_bush loot table must be loaded");
    WorldEventCapture cap;
    cap.attach(world);

    const Pos bushPos{5, 64, 5};
    world.setBlock({5, 63, 5}, Blocks::GRASS_BLOCK.defaultState());
    world.setBlock(bushPos,
                   Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "0"));

    // Bonemeal 0 -> 1 -> 2 -> 3, invalid at 3.
    ItemStack bonemeal = itemStack(Items::BONE_MEAL, 5);
    ItemUseOnParams boneParams;
    boneParams.clickedPos = bushPos;
    for (int target = 1; target <= 3; ++target) {
      require(Blocks::SWEET_BERRY_BUSH.isValidBonemealTarget(
                  world, bushPos, world.getBlock(bushPos)),
              "sweet berry bush < 3 is valid bonemeal target");
      const ItemUseResult res =
          Items::BONE_MEAL.useOn(world, bonemeal, boneParams);
      require(res.consumesAction() &&
                  world.getBlock(bushPos).getView("age") ==
                      std::to_string(target),
              "bonemeal advances sweet berry bush age");
    }
    require(!Blocks::SWEET_BERRY_BUSH.isValidBonemealTarget(
                world, bushPos, world.getBlock(bushPos)),
            "sweet berry bush age 3 is not valid bonemeal target");
    const int countBefore = bonemeal.count;
    require(!Items::BONE_MEAL.useOn(world, bonemeal, boneParams).consumesAction() &&
                bonemeal.count == countBefore,
            "bonemeal at age 3 fails without consuming");

    // Empty-hand use on age 0 & age 1 returns false without dropping.
    BlockUseContext emptyCtx;
    for (std::string_view youngAge : {"0", "1"}) {
      world.setBlock(bushPos,
                     Blocks::SWEET_BERRY_BUSH.defaultState().with("age", youngAge));
      cap.clear();
      require(!world.getBlock(bushPos).block().useWithoutItem(
                  world, bushPos, world.getBlock(bushPos), emptyCtx),
              "age 0/1 sweet berry bush does not harvest");
      require(world.entities.empty() && cap.sounds.empty(),
              "age 0/1 harvest attempt produces no drops or sounds");
    }

    // Age 2 while holding BONE_MEAL defers to bonemeal (returns false).
    world.setBlock(bushPos,
                   Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "2"));
    BlockUseContext boneHoldCtx;
    ItemStack heldBone = itemStack(Items::BONE_MEAL, 2);
    boneHoldCtx.heldItem = &heldBone;
    require(!world.getBlock(bushPos).block().useWithoutItem(
                world, bushPos, world.getBlock(bushPos), boneHoldCtx),
            "age 2 holding BONE_MEAL yields to bonemeal instead of harvesting");
    require(world.getBlock(bushPos).getView("age") == "2" &&
                world.entities.empty(),
            "deferred age 2 harvest leaves bush at age 2 with no drops");

    // Age 3 even while holding BONE_MEAL harvests immediately (age != 3 check).
    world.setBlock(bushPos,
                   Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "3"));
    cap.clear();
    require(world.getBlock(bushPos).block().useWithoutItem(
                world, bushPos, world.getBlock(bushPos), boneHoldCtx),
            "age 3 harvests even while holding BONE_MEAL");
    require(world.getBlock(bushPos).getView("age") == "1",
            "harvested age 3 bush resets to age 1");
    const int heldBoneHarvestCount =
        totalDroppedItemCount(world, "minecraft:sweet_berries");
    require(heldBoneHarvestCount >= 2 && heldBoneHarvestCount <= 3,
            "age 3 berry harvest drops 2..3 sweet_berries");
    require(cap.countSounds("minecraft:block.sweet_berry_bush.pick_berries") == 1 &&
                cap.countGameEvents(GameEventId::BlockChange) == 1,
            "age 3 harvest plays pick_berries sound and emits BlockChange");

    // Sample consecutive empty-hand harvests at age 2 (1..2 berries) & age 3 (2..3)
    // on one World so RandomSequences advances across rolls.
    World sampleWorld;
    ensureChunksLoaded(sampleWorld, 0, 15, 0, 15);
    sampleWorld.setSeed(12345);
    WorldEventCapture sampleCap;
    sampleCap.attach(sampleWorld);

    bool sawOneAtAge2 = false;
    bool sawTwoAtAge2 = false;
    for (int trial = 0; trial < 32; ++trial) {
      for (const auto &oldEnt : sampleWorld.entities) {
        if (oldEnt)
          oldEnt->discard();
      }
      sampleCap.clear();
      sampleWorld.setBlock(
          bushPos, Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "2"));
      require(sampleWorld.getBlock(bushPos).block().useWithoutItem(
                  sampleWorld, bushPos, sampleWorld.getBlock(bushPos), emptyCtx),
              "age 2 empty-hand harvest succeeds");
      require(sampleWorld.getBlock(bushPos).getView("age") == "1",
              "age 2 harvest resets to age 1");
      const int dropped =
          totalDroppedItemCount(sampleWorld, "minecraft:sweet_berries");
      require(dropped >= 1 && dropped <= 2,
              "age 2 berry harvest drops 1..2 sweet_berries");
      require(sampleCap.countSounds(
                  "minecraft:block.sweet_berry_bush.pick_berries") == 1,
              "age 2 harvest plays pick_berries sound");
      if (dropped == 1)
        sawOneAtAge2 = true;
      if (dropped == 2)
        sawTwoAtAge2 = true;
    }
    require(sawOneAtAge2 && sawTwoAtAge2,
            "age 2 harvest distribution covers both 1 and 2 berries");

    bool sawTwoAtAge3 = false;
    bool sawThreeAtAge3 = false;
    for (int trial = 0; trial < 32; ++trial) {
      for (const auto &oldEnt : sampleWorld.entities) {
        if (oldEnt)
          oldEnt->discard();
      }
      sampleWorld.setBlock(
          bushPos, Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "3"));
      require(sampleWorld.getBlock(bushPos).block().useWithoutItem(
                  sampleWorld, bushPos, sampleWorld.getBlock(bushPos), emptyCtx),
              "age 3 empty-hand harvest succeeds");
      const int dropped =
          totalDroppedItemCount(sampleWorld, "minecraft:sweet_berries");
      require(dropped >= 2 && dropped <= 3,
              "age 3 berry harvest drops 2..3 sweet_berries");
      if (dropped == 2)
        sawTwoAtAge3 = true;
      if (dropped == 3)
        sawThreeAtAge3 = true;
    }
    require(sawTwoAtAge3 && sawThreeAtAge3,
            "age 3 harvest distribution covers both 2 and 3 berries");
  }
}

void testNetherWartRandomTickAndBonemeal() {
  require(Blocks::NETHER_WART.defaultState().with("age", "0").isRandomlyTicking() ==
              std::optional<bool>(true),
          "nether wart age 0 randomly ticks");
  require(Blocks::NETHER_WART.defaultState().with("age", "2").isRandomlyTicking() ==
              std::optional<bool>(true),
          "nether wart age 2 randomly ticks");
  require(Blocks::NETHER_WART.defaultState().with("age", "3").isRandomlyTicking() ==
              std::optional<bool>(false),
          "nether wart age 3 does not randomly tick");

  World world;
  ensureChunksLoaded(world, 0, 15, 0, 15);
  world.enableLighting();
  const Pos wartPos{3, 30, 3};
  // Enclosed dark room on soul sand -> brightness == 0, yet nether wart still grows.
  for (int x = 1; x <= 5; ++x) {
    for (int y = 28; y <= 33; ++y) {
      for (int z = 1; z <= 5; ++z) {
        const bool boundary =
            (x == 1 || x == 5 || y == 28 || y == 33 || z == 1 || z == 5);
        world.rawSetBlock({x, y, z}, boundary ? Blocks::STONE.defaultState()
                                              : Blocks::AIR.defaultState());
      }
    }
  }
  world.rawSetBlock({3, 29, 3}, Blocks::SOUL_SAND.defaultState());
  world.rawSetBlock(wartPos, Blocks::NETHER_WART.defaultState().with("age", "0"));
  flushLighting(world);
  require(world.rawBrightness(wartPos) == std::optional<int>(0),
          "nether wart chamber has 0 brightness");

  WorldRandomTickBridge rt(world);
  Random missRng(findSeedWhereNextIntIsNonZero(10, 1));
  (void)world.getBlock(wartPos).randomTick(rt, wartPos, missRng);
  require(world.getBlock(wartPos).getView("age") == "0",
          "nether wart does not grow when nextInt(10) != 0");

  for (int expectedAge = 1; expectedAge <= 3; ++expectedAge) {
    Random hitRng(findSeedWhereNextIntIsZero(10, expectedAge * 17));
    require(world.getBlock(wartPos).randomTick(rt, wartPos, hitRng) ==
                RandomTickResult::Applied,
            "nether wart randomTick returns Applied");
    require(world.getBlock(wartPos).getView("age") == std::to_string(expectedAge),
            "nether wart grows 0->1->2->3 in total darkness on soul sand");
  }

  Random extraHit(findSeedWhereNextIntIsZero(10, 100));
  (void)world.getBlock(wartPos).randomTick(rt, wartPos, extraHit);
  require(world.getBlock(wartPos).getView("age") == "3",
          "nether wart caps at age 3");

  // Nether wart cannot be bonemealed.
  world.setBlock(wartPos, Blocks::NETHER_WART.defaultState().with("age", "0"));
  require(!Blocks::NETHER_WART.isValidBonemealTarget(world, wartPos,
                                                     world.getBlock(wartPos)),
          "nether wart is not a valid bonemeal target");
  ItemStack bonemeal = itemStack(Items::BONE_MEAL, 2);
  ItemUseOnParams boneParams;
  boneParams.clickedPos = wartPos;
  require(!Items::BONE_MEAL.useOn(world, bonemeal, boneParams).consumesAction() &&
              bonemeal.count == 2 &&
              world.getBlock(wartPos).getView("age") == "0",
          "bonemeal has no effect on nether wart");
}

void testSpecialtyCrops() {
  testCocoaRandomTickAndBonemeal();
  testSweetBerryBushLightGateBonemealAndHarvest();
  testNetherWartRandomTickAndBonemeal();
}

// ============================================================================
// 3. entities.physics.fluid_pushing
// ============================================================================

void buildWaterStreamChannel(World &world, int yFloor, int minX, int maxX, int z,
                             const BlockState &fluidBase, int startLevel) {
  buildFloor(world, minX - 1, maxX + 1, yFloor, z - 1, z + 1,
             Blocks::STONE.defaultState());
  for (int x = minX - 1; x <= maxX + 1; ++x) {
    world.rawSetBlock({x, yFloor + 1, z - 1}, Blocks::STONE.defaultState());
    world.rawSetBlock({x, yFloor + 1, z + 1}, Blocks::STONE.defaultState());
  }
  world.rawSetBlock({minX - 1, yFloor + 1, z}, Blocks::STONE.defaultState());
  world.rawSetBlock({maxX + 1, yFloor + 1, z}, Blocks::STONE.defaultState());
  for (int x = minX; x <= maxX; ++x) {
    const int level = std::min(7, startLevel + (x - minX));
    world.rawSetBlock({x, yFloor + 1, z},
                      fluidBase.with("level", std::to_string(level)));
  }
}

void testFluidHeightFireAndFallDistance() {
  World world;
  buildFloor(world, -4, 4, 63, -4, 4, Blocks::STONE.defaultState());
  world.rawSetBlock({0, 64, 0}, Blocks::WATER.defaultState().with("level", "0"));
  world.rawSetBlock({3, 64, 0}, Blocks::LAVA.defaultState().with("level", "0"));
  world.rawSetBlock({0, 64, 3}, Blocks::WATER.defaultState().with("level", "7"));

  // Water vs Lava height sampling & shallow < 0.4 height sampling.
  auto sampler = std::make_shared<ItemEntity>(
      world, Vec3{0.5, 64.0, 0.5}, itemStack(Items::STONE, 1), Vec3{0.0, 0.0, 0.0});
  require(sampler->updateFluidHeightAndDoFluidPushing(world, false),
          "water height sampling returns true when immersed");
  require(sampler->isInWater() && sampler->fluidHeight(false) > 0.4,
          "full still water height > 0.4");
  require(!sampler->updateFluidHeightAndDoFluidPushing(world, true) &&
              !sampler->isInLava() && sampler->fluidHeight(true) == 0.0,
          "lava height is 0 when only in water");

  sampler->setPos({0.5, 64.0, 3.5});
  require(sampler->updateFluidHeightAndDoFluidPushing(world, false),
          "shallow level=7 water still touches entity at y=64");
  require(sampler->fluidHeight(false) > 0.0 && sampler->fluidHeight(false) < 0.4,
          "shallow level=7 water reports fluidHeight in (0, 0.4)");

  sampler->setPos({3.5, 64.0, 0.5});
  require(sampler->updateFluidHeightAndDoFluidPushing(world, true) &&
              sampler->isInLava() && sampler->fluidHeight(true) > 0.4,
          "full lava height > 0.4");
  require(!sampler->updateFluidHeightAndDoFluidPushing(world, false) &&
              sampler->fluidHeight(false) == 0.0,
          "water height resets to 0 when moved into lava");

  // Fire extinguishing + fallDistance reset + Splash after firstTick_ is cleared.
  WorldEventCapture cap;
  cap.attach(world);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 67.0, 0.5}, "P");
  player->creative = false;
  world.addEntity(player);
  player->baseTick(world); // Clears firstTick_ in air.
  cap.clear();

  player->fallDistance = 14.5;
  player->igniteForTicks(100);
  require(player->isOnFire() && player->remainingFireTicks == 100,
          "player starts ignited before water entry");
  player->setPos({0.5, 64.0, 0.5});
  player->updateFluidInteraction(world);
  require(player->isInWater() && player->wasTouchingWater,
          "updateFluidInteraction updates water immersion state");
  // Entity.updateFluidInteraction only samples water. The pending fire tick
  // must survive until WaterFluid.entityInside applies EXTINGUISH.
  require(player->remainingFireTicks == 100 && player->isOnFire(),
          "fluid sampling alone preserves the pending burn");
  player->applyEffectsFromBlocks(world, player->position, player->position);
  require(player->remainingFireTicks <= 0 && !player->isOnFire(),
          "water extinguishes fire during block effects");
  require(player->fallDistance == 0.0,
          "water resets entity fallDistance to 0.0");
  require(cap.countGameEvents(GameEventId::Splash) == 1,
          "entering water after firstTick emits GameEventId::Splash");

  // First-tick spawn inside water resets fallDistance without Splash.
  cap.clear();
  auto newborn = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "New");
  newborn->fallDistance = 8.0;
  newborn->updateFluidInteraction(world);
  require(newborn->fallDistance == 0.0 &&
              cap.countGameEvents(GameEventId::Splash) == 0,
          "first-tick water immersion resets fallDistance without Splash");

  // Lava preserves fire and halves fallDistance inside baseTick.
  auto lavaPlayer =
      std::make_shared<ServerPlayer>(world, Vec3{3.5, 67.0, 0.5}, "LavaTester");
  lavaPlayer->creative = false;
  world.addEntity(lavaPlayer);
  lavaPlayer->baseTick(world); // Clear firstTick_ cleanly in air.
  lavaPlayer->setPos({3.5, 64.0, 0.5});
  lavaPlayer->fallDistance = 10.0;
  lavaPlayer->igniteForTicks(80);
  require(lavaPlayer->remainingFireTicks == 80,
          "non-fire-immune entity ignites before lava tick");
  lavaPlayer->baseTick(world);
  require(lavaPlayer->isInLava() && !lavaPlayer->isInWater() &&
              lavaPlayer->remainingFireTicks > 0,
          "lava does not extinguish fire");
  require(std::abs(lavaPlayer->fallDistance - 5.0) < 1e-9,
          "Entity::baseTick in lava halves fallDistance");
}

void testFlowingWaterCurrentOnItemXpAndPlayer() {
  World world;
  buildWaterStreamChannel(world, 63, 0, 5, 0, Blocks::WATER.defaultState(), 0);
  require(fluidStateOf(world.getBlock({1, 64, 0})).getAmount() == 7 &&
              fluidStateOf(world.getBlock({2, 64, 0})).getAmount() == 6,
          "sloped water channel steps down along +X");

  // 1) ItemEntity: direct push + real multi-tick ItemEntity::tick travel.
  auto item = std::make_shared<ItemEntity>(
      world, Vec3{1.5, 64.1, 0.5}, itemStack(Items::SWEET_BERRIES, 1),
      Vec3{0.0, 0.0, 0.0});
  world.addEntity(item);
  require(item->updateFluidHeightAndDoFluidPushing(world, false),
          "ItemEntity registers water contact in stream");
  require(item->deltaMovement.x > 0.0 && std::abs(item->deltaMovement.z) < 1e-9,
          "ItemEntity receives +X velocity impulse from water stream");
  const double expectedItemPush = 0.014;
  require(std::abs(item->deltaMovement.x - expectedItemPush) < 1e-6,
          "ItemEntity normalized water push equals kWaterScale (0.014)");

  item->deltaMovement = {0.0, 0.0, 0.0};
  const double startItemX = item->position.x;
  for (int t = 0; t < 15; ++t) {
    item->tick(world);
  }
  require(item->position.x > startItemX + 0.1,
          "ItemEntity::tick drifts downstream (+X) in flowing water");

  // 2) ExperienceOrb: current push + real multi-tick ExperienceOrb::tick travel + buoyancy.
  auto orb = std::make_shared<ExperienceOrb>(world, Vec3{1.5, 64.1, 0.5}, 5);
  orb->deltaMovement = {0.0, 0.0, 0.0};
  world.addEntity(orb);
  require(orb->updateFluidHeightAndDoFluidPushing(world, false),
          "ExperienceOrb registers water contact in stream");
  require(orb->deltaMovement.x > 0.0 && std::abs(orb->deltaMovement.z) < 1e-9,
          "ExperienceOrb receives +X velocity impulse from water stream");

  orb->deltaMovement = {0.0, 0.0, 0.0};
  const double startOrbX = orb->position.x;
  for (int t = 0; t < 15; ++t) {
    orb->tick(world);
  }
  require(orb->position.x > startOrbX + 0.05,
          "ExperienceOrb::tick drifts downstream (+X) in flowing water");

  // Deep water column checks ExperienceOrb::isEyeInWater() underwater buoyancy.
  buildFloor(world, 9, 11, 63, 9, 11, Blocks::STONE.defaultState());
  world.rawSetBlock({10, 64, 10}, Blocks::WATER.defaultState().with("level", "0"));
  world.rawSetBlock({10, 65, 10}, Blocks::WATER.defaultState().with("level", "0"));
  auto deepOrb = std::make_shared<ExperienceOrb>(world, Vec3{10.5, 64.2, 10.5}, 5);
  deepOrb->deltaMovement = {0.0, -0.02, 0.0};
  world.addEntity(deepOrb);
  deepOrb->tick(world);
  require(deepOrb->isEyeInWater() && deepOrb->deltaMovement.y > -0.02,
          "submerged ExperienceOrb rises via eye-in-water buoyancy");

  // 3) ServerPlayer: direct push + real ServerPlayer::tick accumulation.
  auto player = std::make_shared<ServerPlayer>(world, Vec3{1.5, 64.0, 0.5}, "Swimmer");
  player->creative = false;
  player->deltaMovement = {0.0, 0.0, 0.0};
  world.addEntity(player);
  require(player->updateFluidHeightAndDoFluidPushing(world, false),
          "ServerPlayer registers water contact in stream");
  require(player->deltaMovement.x > 0.0 &&
              std::abs(player->deltaMovement.z) < 1e-9,
          "ServerPlayer receives +X velocity impulse from flowing water");

  player->deltaMovement = {0.0, 0.0, 0.0};
  const double playerStartX = player->position.x;
  for (int t = 0; t < 5; ++t) {
    player->tick(world);
  }
  require(player->isInWater() &&
              (player->deltaMovement.x > 0.0 || player->position.x > playerStartX),
          "ServerPlayer::tick applies water pushing");

  // 4) Shallow water (< 0.4) damping on ServerPlayer (avg) vs unscaled normalize on ItemEntity,
  //    plus stationary non-player minimum 0.0045000000000000005 floor in slow lava.
  buildFloor(world, -1, 5, 63, 7, 9, Blocks::STONE.defaultState());
  world.rawSetBlock({1, 64, 8}, Blocks::WATER.defaultState().with("level", "6"));
  world.rawSetBlock({2, 64, 8}, Blocks::WATER.defaultState().with("level", "7"));
  auto shallowPlayer =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 8.5}, "Wader");
  shallowPlayer->deltaMovement = {0.0, 0.0, 0.0};
  require(shallowPlayer->updateFluidHeightAndDoFluidPushing(world, false),
          "shallow flowing water touches ServerPlayer");
  require(shallowPlayer->fluidHeight(false) > 0.0 &&
              shallowPlayer->fluidHeight(false) < 0.4,
          "level=7 water has height < 0.4");
  require(shallowPlayer->deltaMovement.x > 0.0 &&
              shallowPlayer->deltaMovement.x < expectedItemPush,
          "ServerPlayer shallow water push is damped by height < 0.4");

  // 5) Lava push scale vs world.fastLava (0.002333... vs 0.007 == 3x),
  //    stationary non-player minimum impulse floor (0.0045...), & passenger skip.
  buildWaterStreamChannel(world, 63, 14, 18, 0, Blocks::LAVA.defaultState(), 0);
  auto lavaItem = std::make_shared<ItemEntity>(
      world, Vec3{15.5, 64.1, 0.5}, itemStack(Items::NETHERITE_INGOT, 1),
      Vec3{0.0, 0.0, 0.0});
  world.fastLava = false;
  require(lavaItem->updateFluidHeightAndDoFluidPushing(world, true),
          "stationary ItemEntity in slow lava triggers fluid push");
  require(std::abs(lavaItem->deltaMovement.x - 0.0045000000000000005) < 1e-9,
          "stationary non-player in slow lava clamps up to 0.0045000000000000005");

  lavaItem->setDeltaMovement(0.01, 0.0, 0.0); // Avoid 0.003 floor clamp so raw scale is visible.
  require(lavaItem->updateFluidHeightAndDoFluidPushing(world, true),
          "normal lava pushes entity");
  const double normalLavaDelta = lavaItem->deltaMovement.x - 0.01;
  require(std::abs(normalLavaDelta - 0.0023333333333333335) < 1e-9,
          "normal lava scale equals 0.0023333333333333335");

  lavaItem->setDeltaMovement(0.01, 0.0, 0.0);
  world.fastLava = true;
  require(lavaItem->updateFluidHeightAndDoFluidPushing(world, true),
          "fastLava pushes entity");
  const double fastLavaDelta = lavaItem->deltaMovement.x - 0.01;
  require(std::abs(fastLavaDelta - 0.007) < 1e-9,
          "fastLava scale equals 0.007 (3x normal lava)");

  // Matches Vanilla 26.1 Entity.java:1565-1588 & Player.java:1656-1659:
  // fluid current eligibility is governed by isPushedByFluid() (e.g. a flying
  // player still samples positive water height without receiving current push).
  auto flyingPlayer = std::make_shared<ServerPlayer>(
      world, Vec3{1.5, 64.0, 0.5}, "fluid_flyer");
  flyingPlayer->flying = true;
  world.addEntity(flyingPlayer);
  flyingPlayer->deltaMovement = {0.0, 0.0, 0.0};
  flyingPlayer->updateFluidInteraction(world);
  require(flyingPlayer->isInWater() && flyingPlayer->fluidHeight(false) > 0.0,
          "flying player still samples positive water height");
  require(flyingPlayer->deltaMovement.x == 0.0 &&
              flyingPlayer->deltaMovement.y == 0.0 &&
              flyingPlayer->deltaMovement.z == 0.0,
          "flying player is not pushed by fluid current");

  flyingPlayer->flying = false;
  flyingPlayer->deltaMovement = {0.0, 0.0, 0.0};
  flyingPlayer->updateFluidInteraction(world);
  require(flyingPlayer->deltaMovement.x > 0.0,
          "non-flying player resumes being pushed by fluid current");
}

void testEntityFluidPushing() {
  testFluidHeightFireAndFallDistance();
  testFlowingWaterCurrentOnItemXpAndPlayer();
}

} // namespace

int main() {
  testGolemPatterns();
  testSpecialtyCrops();
  testEntityFluidPushing();
  return 0;
}
