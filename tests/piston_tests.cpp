#include "tuff/world/entity/entity.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <tuple>
#include "tuff/world/level/world_observers.hpp"
using namespace tuff;
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}
bool close(double a, double b) { return std::abs(a - b) < 1.0e-6; }
void setup(World &w) {
  for (int x = -1; x <= 1; ++x)
    for (int z = -1; z <= 1; ++z)
      w.loadChunk(x, z);
}
BlockState block(const char *n) { return defaultState(n); }
BlockState piston(bool sticky = false) {
  return block(sticky ? "sticky_piston" : "piston").with("facing", "east");
}
bool is(World &w, Pos p, const char *n) {
  return w.getBlock(p).name() == std::string("minecraft:") + n;
}
void put(World &w, Pos p, const BlockState &s) { w.rawSetBlock(p, s); }
void run(World &w, int n) {
  while (n--)
    w.tick();
}
void woolCarpetPush() {
  World w;
  setup(w);
  put(w, {1, 0, 0}, block("red_carpet"));
  PistonStructureResolver push(w, {0, 0, 0}, Direction::East, true);
  require(push.resolve() && push.toPush().size() == 1 &&
              push.toDestroy().empty(),
          "wool carpet has normal push reaction");
  PistonStructureResolver pull(w, {-1, 0, 0}, Direction::East, false);
  require(pull.resolve() && pull.toPush().size() == 1 &&
              pull.toDestroy().empty(),
          "sticky piston can pull carpet");
}
void carpetDuplicator() {
  World w;
  setup(w);
  // Coordinates and tick counts match validation/vanilla26_1/run_validation.py.
  put(w, {0, 100, 0}, piston(true));
  put(w, {1, 100, 0}, block("slime_block"));
  put(w, {1, 101, 0}, block("slime_block"));
  w.setBlock({-1, 100, 0}, block("redstone_block"));
  run(w, 3);
  require(is(w, {1, 100, 0}, "piston_head") && is(w, {2, 101, 0}, "slime_block"),
          "duper extended setup");
  w.setBlock({1, 101, 0}, block("white_carpet"));
  w.setBlock({-1, 100, 0}, block("air"));
  run(w, 5);
  require(is(w, {0, 101, 0}, "white_carpet"), "duper moves original carpet");
  require(is(w,{1,100,0},"slime_block")&&is(w,{1,101,0},"slime_block"),"duper slime positions match vanilla server");
  int drops = 0;
  for (const auto &entry : w.log)
    if (entry.kind == "entity_spawn" &&
        entry.detail == "minecraft:item:minecraft:white_carpet")
      ++drops;
  require(drops == 1, "duper also emits one carpet item");
  int entities = 0;
  ItemEntity *carpetItem = nullptr;
  for (const auto &entity : w.entities)
    if (auto *item = dynamic_cast<ItemEntity *>(entity.get());
        item && item->item.id() == "minecraft:white_carpet" &&
        item->item.count == 1) {
      ++entities;
      carpetItem = item;
    }
  require(entities == 1, "duper carpet drop is a real item entity");
  // The real 26.1 probe recorded in validation/vanilla26_1 shows the same
  // post-hit sequence (-1, -0.98, -0.9604, ... on X). The absolute tick index of
  // the hit depends on when the server processes the queued retraction event,
  // so only the direction/launch is asserted here; slimePistonBounce() covers
  // the exact one-tick launch and the first -1.0 velocity.
  require(carpetItem && carpetItem->deltaMovement.x < -0.8 &&
              carpetItem->position.x < 0.0,
          "duper carpet item is launched westward by the retracting slime");
}
void mossAndStoneBricks() {
  World w;
  setup(w);
  const Pos base{0, 0, 0}, front{1, 0, 0};
  put(w, front, block("moss_block"));
  PistonStructureResolver moss(w, base, Direction::East, true);
  require(moss.resolve() && moss.toPush().empty() &&
              moss.toDestroy().size() == 1 && moss.toDestroy().front() == front,
          "piston destroys moss instead of moving it");
  put(w, front, block("stone_bricks"));
  PistonStructureResolver bricks(w, base, Direction::East, true);
  require(bricks.resolve() && bricks.toDestroy().empty() &&
              bricks.toPush().size() == 1 && bricks.toPush().front() == front,
          "piston moves stone bricks normally");
}
void slimePistonBounce() {
  World w;
  setup(w);
  Pos p{2, 0, 0};
  put(w, p, block("moving_piston").with("facing", "east"));
  auto entity =
      std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
          p, block("slime_block"), Direction::East, false, false});
  w.setPistonEntity(p, entity);
  auto item = std::make_shared<ItemEntity>(
      w, Vec3{2.5, 0.5, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{0, 0, 0});
  w.addEntity(item);
  pistonTickBlockEntities(w);
  require(close(item->deltaMovement.x, -1.0),
          "retracting slime block launches an item to the west");
  require(item->position.x < 2.5 && item->position.x > 1.9,
          "item is pushed by the moving slime block");
  w.tick();
  require(item->position.x < 1.99,
          "item keeps the slime velocity on the next entity tick");
}
void movingFenceAcrossSectionEdges() {
  World w;
  setup(w);
  const Pos p{0, 63, 0};
  put(w, p, block("moving_piston").with("facing", "east"));
  // At extension progress zero the fence is one block west. Its upper
  // half crosses y=64, so the source cell is on two shell axes (X and Y).
  w.setPistonEntity(p, std::make_shared<PistonMovingBlockEntity>(
      PistonMovingBlockEntity{p, block("oak_fence"), Direction::East, true, false}));
  const Aabb above{-0.6, 64.2, 0.4, -0.4, 64.4, 0.6};
  require(w.hasBlockCollision(above), "moving fence must reach the diagonal section");
  const auto falling = above.move(0.0, 0.5, 0.0);
  require(close(w.collideBlocksOnAxis(1, falling, -0.5), -0.2),
          "diagonal moving fence must clip a falling body");
}

void movingPistonStageOrder() {
  World w;
  setup(w);
  Pos p{2, 0, 0};
  put(w, p, block("moving_piston").with("facing", "east"));
  auto entity =
      std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
          p, block("slime_block"), Direction::East, false, false});
  w.setPistonEntity(p, entity);
  auto item = std::make_shared<ItemEntity>(
      w, Vec3{2.5, 0.5, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{0, 0, 0});
  w.addEntity(item);
  // If the block entity ran before the entity phase, the item would already
  // have velocity -1 when its own tick executed and would end near x=0.99.
  // The correct order updates the item's gravity first, then pushes it once.
  w.tick();
  require(close(item->deltaMovement.x, -1.0),
          "slime launch velocity is assigned in the block-entity stage");
  require(item->position.x > 2.3 && item->position.x < 2.4,
          "entity tick precedes the moving-piston block-entity tick");
  require(item->position.y < 0.5,
          "item gravity ticked before the moving-piston push");
}
void extension() {
  World w;
  setup(w);
  put(w, {0, 0, 0}, piston());
  put(w, {1, 0, 0}, block("smooth_stone"));
  put(w, {0, 0, -1}, block("redstone_block"));
  pistonNeighborChanged(w, {0, 0, 0}, w.getBlock({0, 0, 0}));
  run(w, 1);
  require(is(w, {1, 0, 0}, "moving_piston") &&
              is(w, {2, 0, 0}, "moving_piston"),
          "extension creates moving blocks");
  run(w, 2);
  require(is(w, {1, 0, 0}, "piston_head") && is(w, {2, 0, 0}, "smooth_stone"),
          "extension finishes after three ticks");
  w.setBlock({0, 0, -1}, block("air"));
  run(w, 3);
  require(is(w, {0, 0, 0}, "piston") &&
              w.getBlock({0, 0, 0}).get("extended") == "false",
          "retraction restores base");
  require(is(w, {1, 0, 0}, "air") && is(w, {2, 0, 0}, "smooth_stone"),
          "ordinary piston leaves pushed block");
}
void pulse() {
  World w;
  setup(w);
  put(w, {0, 0, 0}, piston(true));
  put(w, {1, 0, 0}, block("smooth_stone"));
  put(w, {0, 0, -1}, block("redstone_block"));
  pistonNeighborChanged(w, {0, 0, 0}, w.getBlock({0, 0, 0}));
  run(w, 1);
  w.setBlock({0, 0, -1}, block("air"));
  auto pendingEvents = w.pendingBlockEvents();
  require(!pendingEvents.empty() && pendingEvents.back().type == 2,
          "short pulse chooses drop event");
  run(w, 4);
  require(is(w, {1, 0, 0}, "air") && is(w, {2, 0, 0}, "smooth_stone"),
          "short pulse drops pushed block");
}
void limits() {
  for (int count : {12, 13}) {
    World w;
    setup(w);
    for (int i = 1; i <= count; ++i)
      put(w, {i, 0, 0}, block("smooth_stone"));
    PistonStructureResolver r(w, {0, 0, 0}, Direction::East, true);
    require(r.resolve() == (count == 12), "12/13 push limit");
    require(r.toPush().size() == 12, "resolver never stores a thirteenth block");
    put(w, {1, 0, 0}, block("air"));
    require(r.resolve() && r.toPush().empty() && r.toDestroy().empty(),
            "reused resolver clears its previous bounded push list");
  }
}
void fullLengthMoveSnapshots() {
  World w;
  setup(w);
  const auto base = piston();
  put(w, {0, 0, 0}, base);
  put(w, {0, 0, -1}, block("redstone_block"));
  std::array<BlockState, 12> states;
  for (std::size_t i = 0; i < states.size(); ++i) {
    states[i] = block("note_block").with("note", std::to_string(i));
    put(w, {static_cast<int>(i) + 1, 0, 0}, states[i]);
  }
  require(pistonBlockEvent(w, {0, 0, 0}, base, 0,
                           static_cast<int>(Direction::East)),
          "full length piston movement succeeds");
  for (std::size_t i = 0; i < states.size(); ++i) {
    const Pos dest{static_cast<int>(i) + 2, 0, 0};
    auto pbe = w.pistonEntityAt(dest);
    require(w.getBlock(dest).is(Blocks::MOVING_PISTON) && pbe &&
                pbe->movedState == states[i],
            "each moved block keeps its pre-move state snapshot");
  }
  auto headBe = w.pistonEntityAt(Pos{1, 0, 0});
  require(w.pistonEntityCount() == 13 && headBe && headBe->source,
          "full length move registers twelve blocks and the head");
}
void adhesion() {
  World w;
  setup(w);
  put(w, {1, 0, 0}, block("slime_block"));
  put(w, {1, 1, 0}, block("smooth_stone"));
  put(w, {1, -1, 0}, block("honey_block"));
  PistonStructureResolver r(w, {0, 0, 0}, Direction::East, true);
  require(r.resolve(), "adhesion resolves");
  bool stone = false, honey = false;
  for (auto p : r.toPush()) {
    stone |= p == Pos{1, 1, 0};
    honey |= p == Pos{1, -1, 0};
  }
  require(stone && !honey, "slime sticks to stone but not honey");
}
void quasi() {
  World w;
  setup(w);
  put(w, {0, 0, 0}, piston());
  put(w, {0, 2, 0}, block("redstone_block"));
  pistonNeighborChanged(w, {0, 0, 0}, w.getBlock({0, 0, 0}));
  auto pendingEvents = w.pendingBlockEvents();
  require(!pendingEvents.empty() && pendingEvents[0].type == 0,
          "quasi-connectivity powers piston");
}
void head() {
  World w;
  setup(w);
  auto base = piston().with("extended", "true");
  auto h = block("piston_head").with("facing", "east");
  put(w, {0, 0, 0}, base);
  put(w, {1, 0, 0}, h);
  w.setBlock({0, 0, 0}, block("air"), 3);
  require(is(w, {1, 0, 0}, "air"), "orphaned head removed");
  World v;
  setup(v);
  put(v, {0, 0, 0}, base);
  put(v, {1, 0, 0}, h);
  v.setBlock({1, 0, 0}, block("air"), 3);
  require(is(v, {0, 0, 0}, "air"), "head removal removes base");
}
void registrationOrder() {
  World w;
  w.traceUpdates = true;
  setup(w);
  Pos first{8, 0, 0}, second{2, 0, 0};
  for (Pos p : {first, second}) {
    put(w, p, block("moving_piston"));
    auto entity =
        std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
            p, block("smooth_stone"), Direction::East, true, false});
    entity->progress = entity->progressO = 1;
    w.setPistonEntity(p, entity);
  }
  w.log.clear();
  pistonTickBlockEntities(w);
  std::vector<Pos> notifications;
  for (const auto &entry : w.log)
    if (entry.kind == "neighbor" && entry.detail == "minecraft:smooth_stone" &&
        (entry.pos == first || entry.pos == second))
      notifications.push_back(entry.pos);
  require(notifications.size() == 2 && notifications[0] == first &&
              notifications[1] == second,
          "moving entities finish in registration order");
}
void unloadedEntity() {
  World w;
  setup(w);
  Pos p{2, 0, 0};
  put(w, p, block("moving_piston"));
  auto entity =
      std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
          p, block("smooth_stone"), Direction::East, true, false});
  w.setPistonEntity(p, entity);
  w.unloadChunk(0, 0);
  pistonTickBlockEntities(w);
  require(entity->progress == 0, "unloaded moving block remains frozen");
  w.loadChunk(0, 0);
  pistonTickBlockEntities(w);
  require(entity->progress == 0.5f, "reloaded moving block resumes");
}
void heightBoundaries() {
  World w(0, 8);
  setup(w);
  for (auto [dir, edge, interior] :
       {std::tuple{Direction::Up, Pos{0, 7, 0}, Pos{0, 6, 0}},
        std::tuple{Direction::Down, Pos{0, 0, 0}, Pos{0, 1, 0}}}) {
    require(pistonIsPushable(w, edge, block("air"), dir, false, dir),
            "boundary air is pushable");
    require(!pistonIsPushable(w, edge, block("smooth_stone"), dir, false, dir),
            "occupied boundary cannot be pushed outward");
    put(w, interior, block("smooth_stone"));
    auto origin = interior.relative(opposite(dir));
    PistonStructureResolver resolver(w, origin, dir, true);
    require(resolver.resolve(), "resolver can move block into boundary air");
  }
}
void moveNotificationOrder() {
  World w;
  setup(w);
  w.traceUpdates = true;
  auto base = piston();
  put(w, {0, 0, 0}, base);
  put(w, {0, 0, -1}, block("redstone_block"));
  put(w, {1, 0, 0}, block("smooth_stone"));
  put(w, {2, 0, 0}, block("smooth_stone"));
  put(w, {3, 0, 0}, block("dead_tube_coral_fan"));
  require(pistonBlockEvent(w, {0, 0, 0}, base, 0,
                           static_cast<int>(Direction::East)),
          "extension event succeeds");
  std::vector<std::string> phases;
  for (const auto &e : w.log) {
    if (e.kind != "neighbor" || e.pos.z != -1 || e.pos.y != 0)
      continue;
    if (e.pos.x == 3 && e.detail == "minecraft:dead_tube_coral_fan")
      phases.push_back("destroy");
    if (e.pos.x == 2 && e.detail == "minecraft:smooth_stone")
      phases.push_back("far");
    if (e.pos.x == 1 && e.detail == "minecraft:smooth_stone")
      phases.push_back("near");
    if (e.pos.x == 1 &&
        (e.detail == "piston_head" || e.detail == "minecraft:piston_head"))
      phases.push_back("head");
  }
  require(phases == std::vector<std::string>{"destroy", "far", "near", "head"},
          "destroy, pushed sources, then piston head notifications");
}
void completionStages() {
  World w;
  setup(w);
  w.traceUpdates = true;
  Pos p{4, 0, 0};
  put(w, p, block("moving_piston"));
  auto entity =
      std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
          p, block("smooth_stone"), Direction::East, true, false});
  w.setPistonEntity(p, entity);
  w.setGameTime(7);
  pistonTickBlockEntities(w);
  require(entity->lastTicked == 7 && entity->progressO == 0 &&
              entity->progress == 0.5f,
          "first tick records prior progress and tick time");
  w.setGameTime(8);
  pistonTickBlockEntities(w);
  require(entity->lastTicked == 8 && entity->progressO == 0.5f &&
              entity->progress == 1,
          "second tick reaches progress one without finalization");
  require(w.pistonEntityAt(p) != nullptr, "entity persists through progress one");
  w.log.clear();
  w.setGameTime(9);
  pistonTickBlockEntities(w);
  require(entity->lastTicked == 9 && entity->progressO == 1 &&
              w.pistonEntityAt(p) == nullptr,
          "third tick removes completed entity");
  std::vector<std::string> stages;
  for (const auto &entry : w.log)
    if (entry.pos == p && entry.kind.starts_with("piston_"))
      stages.push_back(entry.kind);
  require(stages == std::vector<std::string>{"piston_entity_remove",
                                             "piston_shape_resolve",
                                             "piston_set_block",
                                             "piston_self_notify"},
          "completion lifecycle order");
  require(is(w, p, "smooth_stone"),
          "completed state installed before self notification");
}
void tickerRebindingAndPending() {
  World w;
  setup(w);
  Pos first{8, 0, 0}, rebound{2, 0, 0}, removed{3, 0, 0}, added{4, 0, 0};
  auto make = [&](Pos p) {
    put(w, p, block("moving_piston"));
    return std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
        p, block("smooth_stone"), Direction::East, true, false});
  };
  auto completing = make(first), stale = make(rebound),
       staleRemoved = make(removed);
  auto replacement = make(rebound), afterRemoval = make(removed),
       newlyAdded = make(added);
  completing->progress = completing->progressO = 1;
  w.setPistonEntity(first, completing);
  w.setPistonEntity(rebound, stale);
  w.setPistonEntity(removed, staleRemoved);
  w.observers().pistonCompletionObserver = [&](World &world, Pos p) {
    if (p != first)
      return;
    world.setPistonEntity(rebound, replacement);
    world.removePistonEntity(removed);
    world.setPistonEntity(removed, afterRemoval);
    world.setPistonEntity(added, newlyAdded);
  };
  pistonTickBlockEntities(w);
  require(stale->progress == 0 && replacement->progress == 0.5f,
          "live wrapper rebind ticks replacement in existing position");
  require(staleRemoved->progress == 0 && afterRemoval->progress == 0 &&
              newlyAdded->progress == 0,
          "removed ticker and new tickers wait until next pass");
  w.observers().pistonCompletionObserver = {};
  pistonTickBlockEntities(w);
  require(afterRemoval->progress == 0.5f && newlyAdded->progress == 0.5f,
          "pending tickers advance on next pass");
}
void importedFractionalProgressSweep() {
  World w;
  setup(w);
  Pos p{4, 0, 0};
  put(w, p, block("moving_piston"));
  auto moving = std::make_shared<PistonMovingBlockEntity>(
      PistonMovingBlockEntity{p, block("smooth_stone"), Direction::East,
                              true, false});
  moving->progress = 0.75f;
  w.setPistonEntity(p, moving);
  auto item = std::make_shared<ItemEntity>(
      w, Vec3{5.0, 0.25, 0.5}, itemStack("white_carpet"), Vec3{});
  w.addEntity(item);
  pistonTickBlockEntities(w);
  require(std::abs(item->position.x - 5.385) < 1.0e-6,
          "fractional imported progress sweeps a full half block before clamp");
  require(moving->progressO == 0.75f && moving->progress == 1.0f &&
              w.pistonEntityAt(p) != nullptr,
          "fractional progress is clamped only after pushing and finalizes later");
}
void tickerStorageStructure() {
  World w;
  setup(w);
  Pos first{4, 0, 0}, second{5, 0, 0};
  auto make = [&](Pos p) {
    put(w, p, block("moving_piston"));
    return std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
        p, block("smooth_stone"), Direction::East, true, false});
  };
  auto stale = make(first);
  w.setPistonEntity(first, stale);
  require(w.pistonTickerCount() == 1 && w.pendingPistonTickerCount() == 0,
          "registration appends exactly one ticker");
  auto replacement = make(first);
  w.setPistonEntity(first, replacement);
  require(w.pistonTickerCount() == 1,
          "same-position replacement rebinds instead of appending");
  require(!stale->isLive() && replacement->isLive(),
          "replacement marks the previous entity removed");
  w.setPistonEntity(second, make(second));
  require(w.pistonTickerCount() == 2, "a new position appends one ticker");
  require(w.blockEntityTickers().pistonTickers.front()->pos == first &&
              w.blockEntityTickers().pistonTickers.back()->pos == second,
          "tickers keep registration order");
  // LevelChunk.removeBlockEntity drops the position immediately, while the
  // ticker stays in the flat list until the sweep.
  w.removePistonEntity(first);
  require(w.pistonEntityAt(first) == nullptr,
          "removal drops the position table entry immediately");
  require(w.pistonTickerCount() == 2,
          "removed ticker survives until the sweep");
  pistonTickBlockEntities(w);
  require(w.pistonTickerCount() == 1 &&
              w.blockEntityTickers().pistonTickers.front()->pos == second,
          "the sweep drops only the removed ticker and keeps the order");
  w.removePistonEntity(second);
  pistonTickBlockEntities(w);
  require(w.pistonTickerCount() == 0, "sweep empties the ticker list");

  // Repeated add/remove cycles must not accumulate dead tickers.
  World churn;
  setup(churn);
  Pos p{2, 0, 0};
  for (int i = 0; i < 64; ++i) {
    put(churn, p, block("moving_piston"));
    churn.setPistonEntity(
        p, std::make_shared<PistonMovingBlockEntity>(PistonMovingBlockEntity{
               p, block("smooth_stone"), Direction::East, true, false}));
    churn.removePistonEntity(p);
    pistonTickBlockEntities(churn);
    require(churn.pistonTickerCount() + churn.pendingPistonTickerCount() ==
                churn.pistonEntityCount(),
            "every registered position owns exactly one ticker");
  }
  require(churn.pistonTickerCount() == 0 && churn.pistonEntityCount() == 0,
          "add/remove churn leaves no stale tickers");
}
void hasBlockEntityPushability() {
  // Verify 26.1 HasBlockEntity export across representative EntityBlock types.
  for (const Block *be : {&Blocks::FURNACE, &Blocks::BLAST_FURNACE,
                          &Blocks::SMOKER, &Blocks::LECTERN, &Blocks::JUKEBOX,
                          &Blocks::BREWING_STAND, &Blocks::BEEHIVE,
                          &Blocks::BEE_NEST, &Blocks::CHEST,
                          &Blocks::ENCHANTING_TABLE, &Blocks::BEACON,
                          &Blocks::SHULKER_BOX, &Blocks::BELL,
                          &Blocks::CAMPFIRE, &Blocks::CHISELED_BOOKSHELF,
                          &Blocks::OAK_SIGN, &Blocks::MOVING_PISTON}) {
    require(be->hasBlockEntity(),
            (std::string("expected HasBlockEntity on ") + be->name()).c_str());
  }
  for (const Block *plain : {&Blocks::STONE, &Blocks::CRAFTING_TABLE,
                             &Blocks::NOTE_BLOCK, &Blocks::PISTON,
                             &Blocks::GLASS}) {
    require(!plain->hasBlockEntity(),
            (std::string("unexpected HasBlockEntity on ") + plain->name()).c_str());
  }

  World w;
  setup(w);
  const Pos target{2, 0, 0};
  // PistonBaseBlock.isPushable (PistonBaseBlock.java:225-258):
  // Normal pushReaction + hasBlockEntity() -> unpushable.
  for (const Block *be : {&Blocks::FURNACE, &Blocks::LECTERN, &Blocks::JUKEBOX,
                          &Blocks::BREWING_STAND, &Blocks::BEEHIVE}) {
    require(!pistonIsPushable(w, target, be->defaultState(), Direction::East,
                              true, Direction::East),
            (std::string("pistonIsPushable must reject ") + be->name()).c_str());
    put(w, {0, 0, 0}, piston());
    put(w, {1, 0, 0}, be->defaultState());
    put(w, {0, 0, -1}, block("redstone_block"));
    require(!pistonBlockEvent(w, {0, 0, 0}, piston(), 0,
                              static_cast<int>(Direction::East)),
            (std::string("piston must not push ") + be->name()).c_str());
    require(w.getBlock({1, 0, 0}).is(*be),
            (std::string("blocked EntityBlock stays in place: ") + be->name()).c_str());
    put(w, {0, 0, -1}, airState());
    put(w, {1, 0, 0}, airState());
    put(w, {0, 0, 0}, airState());
  }

  // SHULKER_BOX has pushReaction == DESTROY AND hasBlockEntity() == true:
  // DESTROY is checked before hasBlockEntity(), so allowDestroy=true accepts it
  // and an extending piston destroys it.
  require(!pistonIsPushable(w, target, Blocks::SHULKER_BOX.defaultState(),
                            Direction::East, false, Direction::East),
          "shulker box rejects push when allowDestroy=false");
  require(pistonIsPushable(w, target, Blocks::SHULKER_BOX.defaultState(),
                           Direction::East, true, Direction::East),
          "shulker box accepts destroy when allowDestroy=true");
  put(w, {0, 0, 0}, piston());
  put(w, {1, 0, 0}, Blocks::SHULKER_BOX.defaultState());
  put(w, {0, 0, -1}, block("redstone_block"));
  require(pistonBlockEvent(w, {0, 0, 0}, piston(), 0,
                           static_cast<int>(Direction::East)),
          "piston destroys shulker box despite HasBlockEntity");
  require(is(w, {0, 0, 0}, "piston") && w.getBlock({0, 0, 0}).get("extended") == "true",
          "piston extended after destroying shulker box");
  require(is(w, {1, 0, 0}, "moving_piston"),
          "shulker box replaced by moving piston head");
}
void pistonAffectNeighborsAfterRemovalAscendingRail() {
  // World::affectNeighborsAfterRemoval (called by piston destruction path) must
  // dispatch railAffectNeighborsAfterRemoval via BlockBehaviours so ascending
  // rails notify neighbors above pos.
  World w;
  setup(w);
  w.traceUpdates = true;
  const Pos railPos{4, 1, 4};
  const BlockState ascendingRail =
      Blocks::RAIL.defaultState().with("shape", "ascending_east");
  w.affectNeighborsAfterRemoval(railPos, ascendingRail, false);
  const Pos above{4, 2, 4};
  bool notifiedEastOfAbove = false;
  bool notifiedAboveAbove = false;
  for (const auto &entry : w.log) {
    if (entry.kind != "neighbor" || entry.detail != "minecraft:rail")
      continue;
    if (entry.pos == above.relative(Direction::East))
      notifiedEastOfAbove = true;
    if (entry.pos == above.relative(Direction::Up))
      notifiedAboveAbove = true;
  }
  require(notifiedEastOfAbove && notifiedAboveAbove,
          "affectNeighborsAfterRemoval on ascending rail must notify neighbors of pos.above()");

  // movedByPiston=true suppresses rail removal neighbor notifications.
  w.log.clear();
  w.affectNeighborsAfterRemoval(railPos, ascendingRail, true);
  require(w.log.empty(),
          "affectNeighborsAfterRemoval with movedByPiston=true must not notify");

  // Also verify via real piston destruction when a piston destroys a rail with
  // push_reaction=destroy (or when an observer above detects the update).
  World w2;
  setup(w2);
  put(w2, {1, 0, 0}, block("smooth_stone"));
  put(w2, {2, 0, 0}, block("smooth_stone"));
  put(w2, {2, 1, 0}, block("smooth_stone"));
  put(w2, {0, 1, 0}, piston());
  // Ascending east rail at {1, 1, 0} with push_reaction=destroy simulated via
  // custom property is not a schema state; instead verify via direct piston
  // removing support under ascending rail (piston pulls support block {2, 1, 0}
  // east -> rail breaks -> notifies {1, 2, 0}'s neighbors).
  w2.rawSetBlock({1, 1, 0}, ascendingRail);
  w2.rawSetBlock({1, 3, 0}, block("smooth_stone"));
  w2.traceUpdates = true;
  w2.setBlock({2, 1, 0}, airState(), 3);
  require(w2.getBlock({1, 1, 0}).isAir(),
          "ascending rail breaks when side support is removed");
  bool sawAboveUpdate = false;
  for (const auto &entry : w2.log) {
    if (entry.kind == "neighbor" && entry.pos == (Pos{1, 3, 0}) &&
        entry.detail == "minecraft:rail") {
      sawAboveUpdate = true;
      break;
    }
  }
  require(sawAboveUpdate,
          "broken ascending rail dispatches railAffectNeighborsAfterRemoval above rail");
}
void pairedBlocksAndIgnoreReaction() {
  // ---- PushReaction.IGNORE 语义 ----
  // 26.1 的 Blocks.java 里没有任何方块声明 IGNORE（IGNORE 只出现在实体侧：
  // ArmorStand.isMarker / Display / Interaction / Marker / OminousItemSpawner）。
  // 因此这里断言的是：一旦某个方块带上 IGNORE，isPushable 仍按
  // `return !state.hasBlockEntity()` 处理，而不是被当成 BLOCK 拒绝。
  {
    const auto countIgnore = []() {
      int n = 0;
      for (const BlockRegistration &reg : blockRegistry()) {
        const Block *block = findBlockByName(reg.name);
        if (block && block->metadata().pushReaction == PushReaction::Ignore)
          ++n;
      }
      return n;
    };
    require(countIgnore() == 0,
            "26.1 registers no block with PushReaction.IGNORE");
  }

  // ---- 成对方块：床 / 门 / 高植物 ----
  {
    World w;
    setup(w);
    // 床：两半沿 FACING 相邻，都是 PushReaction.DESTROY；
    // PistonStructureResolver.resolve 应把整张床放进 toDestroy。
    // PistonStructureResolver 的起点是 piston + 1，因此方块必须紧贴底座。
    const Pos foot{1, 0, 0};
    const Pos head{2, 0, 0};
    put(w, foot, block("white_bed").with("facing", "east").with("part", "foot"));
    put(w, head, block("white_bed").with("facing", "east").with("part", "head"));
    PistonStructureResolver bedPush(w, {0, 0, 0}, Direction::East, true);
    require(bedPush.resolve(), "bed resolves for piston push");
    require(bedPush.toPush().empty(), "a bed is never pushed");
    const auto &bedDestroy = bedPush.toDestroy();
    require(bedDestroy.size() == 1 && bedDestroy[0] == foot,
            "S3A-P0-8: only the struck bed half enters toDestroy; partner breaks via updateShape");
  }
  {
    World w;
    setup(w);
    // 门：两半上下相邻。
    const Pos lower{1, 0, 0};
    const Pos upper{1, 1, 0};
    put(w, lower, block("oak_door").with("half", "lower"));
    put(w, upper, block("oak_door").with("half", "upper"));
    PistonStructureResolver doorPush(w, {0, 0, 0}, Direction::East, true);
    require(doorPush.resolve(), "door resolves for piston push");
    require(doorPush.toPush().empty(), "a door is never pushed");
    const auto &doorDestroy = doorPush.toDestroy();
    require(doorDestroy.size() == 1 && doorDestroy[0] == lower,
            "S3A-P0-8: only the struck door half enters toDestroy");
  }
  {
    World w;
    setup(w);
    // 高植物：两半上下相邻，无其它配对属性。
    const Pos lower{1, 0, 0};
    const Pos upper{1, 1, 0};
    put(w, lower, block("tall_grass").with("half", "lower"));
    put(w, upper, block("tall_grass").with("half", "upper"));
    PistonStructureResolver plantPush(w, {0, 0, 0}, Direction::East, true);
    require(plantPush.resolve(), "tall plant resolves for piston push");
    require(plantPush.toPush().empty(), "a tall plant is never pushed");
    const auto &plantDestroy = plantPush.toDestroy();
    require(plantDestroy.size() == 1 && plantDestroy[0] == lower,
            "S3A-P0-8: only the struck tall-plant half enters toDestroy");
  }
  {
    World w;
    setup(w);
    // 只有一半时不应凭空生成另一半。
    put(w, {1, 0, 0}, block("white_bed").with("facing", "east").with("part", "foot"));
    PistonStructureResolver halfPush(w, {0, 0, 0}, Direction::East, true);
    require(halfPush.resolve(), "half bed resolves");
    require(halfPush.toDestroy().size() == 1,
            "a lone bed half does not invent a partner");
  }
  {
    World w;
    setup(w);
    // 另一半不是同种方块时也不应被卷进 toDestroy。
    put(w, {1, 0, 0}, block("white_bed").with("facing", "east").with("part", "foot"));
    put(w, {2, 0, 0}, block("stone"));
    PistonStructureResolver mismatchPush(w, {0, 0, 0}, Direction::East, true);
    require(mismatchPush.resolve(), "mismatched bed partner resolves");
    // STONE 是可推方块，会进入 toPush 而不是 toDestroy。
    require(mismatchPush.toDestroy().size() == 1,
            "a non-matching neighbour is not treated as the bed partner");
    // 起点本身是 DESTROY 方块，原版 resolve() 在起点就终止，
    // 只销毁这半张床，不会继续向后推动石头。
    require(mismatchPush.toPush().empty(),
            "a destroyable start stops the push chain");
    require(mismatchPush.toDestroy().size() == 1 &&
                mismatchPush.toDestroy()[0] == Pos{1, 0, 0},
            "only the mismatched bed half is destroyed");
  }

  // ---- 未被 IGNORE 影响的既有语义必须保持 ----
  {
    World w;
    setup(w);
    // PushReaction.BLOCK 仍然直接拒绝。
    put(w, {1, 0, 0}, block("obsidian"));
    PistonStructureResolver blocked(w, {0, 0, 0}, Direction::East, true);
    require(!blocked.resolve(), "obsidian still blocks the piston");
    require(blocked.toPush().empty() && blocked.toDestroy().empty(),
            "a blocked piston collects nothing");
  }
  {
    World w;
    setup(w);
    // PushReaction.PushOnly（釉面陶瓦）仅在推动方向与连接方向一致时可推。
    put(w, {1, 0, 0}, block("white_glazed_terracotta"));
    PistonStructureResolver pushOnly(w, {0, 0, 0}, Direction::East, true);
    require(pushOnly.resolve(), "glazed terracotta resolves as push-only");
    require(pushOnly.toPush().size() == 1,
            "glazed terracotta is pushed along the push direction");
  }
  {
    World w;
    setup(w);
    // PushReaction.DESTROY 的普通（非配对）方块只销毁自己。
    put(w, {1, 0, 0}, block("torch"));
    PistonStructureResolver torchPush(w, {0, 0, 0}, Direction::East, true);
    require(torchPush.resolve(), "torch resolves as destroyable");
    require(torchPush.toDestroy().size() == 1,
            "a single torch only destroys itself");
    require(torchPush.toDestroy()[0] == Pos{1, 0, 0},
            "the destroyed position is the torch itself");
  }
}
int main() {
  try {
    woolCarpetPush();
    carpetDuplicator();
    mossAndStoneBricks();
    slimePistonBounce();
    movingFenceAcrossSectionEdges();
    movingPistonStageOrder();
    extension();
    pulse();
    limits();
    fullLengthMoveSnapshots();
    adhesion();
    quasi();
    head();
    registrationOrder();
    unloadedEntity();
    heightBoundaries();
    moveNotificationOrder();
    completionStages();
    tickerRebindingAndPending();
    tickerStorageStructure();
    importedFractionalProgressSweep();
    hasBlockEntityPushability();
    pistonAffectNeighborsAfterRemovalAscendingRail();
    pairedBlocksAndIgnoreReaction();
    std::cout << "piston tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "piston test failed: " << e.what() << '\n';
    return 1;
  }
}
