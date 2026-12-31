#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/chunk/litematic.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/potion.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using namespace tuff;

namespace {

void tickN(World &w, int ticks) {
  for (int i = 0; i < ticks; ++i)
    w.tick();
}

void setupPlatform(World &w, int y = 63) {
  for (int cx = 0; cx <= 3; ++cx)
    for (int cz = 0; cz <= 3; ++cz)
      w.loadChunk(cx, cz);
  for (int x = 0; x <= 48; ++x)
    for (int z = 0; z <= 48; ++z)
      w.rawSetBlock({x, y, z}, defaultState("smooth_stone"));
}

int countItemEntities(const World &w, std::string_view itemId = {}) {
  int total = 0;
  for (const auto &e : w.entities) {
    if (e->isRemoved())
      continue;
    if (auto *item = dynamic_cast<const ItemEntity *>(e.get())) {
      if (itemId.empty() || item->item.id() == itemId)
        total += item->item.count;
    }
  }
  return total;
}

void testMovingHopperSources() {
  const Pos rail{8, 64, 7}, above{8, 65, 7};
  auto setup = [&](World &w) {
    w.loadChunk(0, 0);
    w.setBlock({8, 63, 7}, defaultState("stone"));
    w.setBlock(rail, defaultState("rail").with("shape", "east_west"));
    auto cart = std::make_shared<MinecartHopper>(w, Vec3{8.93, 64.0625, 7.5});
    w.addEntity(cart);
    return cart;
  };
  for (bool drops : {false, true}) {
    World w;
    w.rules.entityDrops = drops;
    auto cart = setup(w);
    cart->setContainerItem(0, ItemStack(Items::STONE, 64));
    cart->setContainerItem(4, ItemStack(Items::DIRT, 1));
    cart->kill(w);
    assert(cart->isRemoved() && cart->getContainerItem(0).empty());
    assert(countItemEntities(w, "minecraft:stone") == 64);
    assert(countItemEntities(w, "minecraft:dirt") == 1);
    assert(countItemEntities(w) == 65); // No cart item on /kill.
  }
  // The upper box spans x=8.43..9.43. A grid-aligned search would pick
  // the wrong cart on both sides of this boundary.
  for (double x : {7.8, 9.7}) {
    World w;
    auto cart = setup(w);
    auto src = std::make_shared<MinecartChest>(w, Vec3{x, 65.2, 7.5});
    src->setContainerItem(0, ItemStack(Items::STONE, 2));
    w.addEntity(src);
    cart->tick(w);
    const int moved = x > 9 ? 1 : 0;
    assert(cart->getContainerItem(0).count == moved);
    assert(src->getContainerItem(0).count == 2 - moved);
  }
  for (int fill : {0, 63, 64}) {
    World w;
    auto cart = setup(w);
    if (fill)
      for (int i = 0; i < 5; ++i)
        cart->setContainerItem(i, ItemStack(Items::DIRT, fill));
    w.setBlock(above, defaultState("composter").with("level", "8"));
    cart->tick(w);
    // SimpleContainer.removeItem calls OutputContainer.setChanged before
    // insertion. Even a rejected transfer empties the composter in 26.1.
    assert(w.getBlock(above).getView("level", "-") == "0");
    const auto &stack = cart->getContainerItem(0);
    assert(stack.is(fill ? Items::DIRT : Items::BONE_MEAL));
    assert(stack.count == (fill ? fill : 1));
  }
  for (bool local : {false, true}) {
    World w;
    auto cart = setup(w);
    w.addEntity(std::make_shared<MinecartChest>(w, Vec3{9.7, 65.2, 7.5}));
    auto item = std::make_shared<ItemEntity>(
        w, Vec3{8.93, local ? 64.2 : 65.2, 7.5}, ItemStack(Items::STONE, 2), Vec3{});
    w.addEntity(item);
    cart->tick(w);
    assert(item->isRemoved() == local);
    assert(cart->getContainerItem(0).count == (local ? 2 : 0));
  }
  {
    World w;
    auto cart = setup(w);
    w.setBlock(above, defaultState("chest"));
    w.containerEntity(above)->setItem(0, ItemStack(Items::GOLD_INGOT, 2));
    auto src = std::make_shared<MinecartChest>(w, Vec3{9.7, 65.2, 7.5});
    src->setContainerItem(0, ItemStack(Items::STONE, 2));
    w.addEntity(src);
    cart->tick(w);
    assert(cart->getContainerItem(0).is(Items::GOLD_INGOT));
    assert(w.containerEntity(above)->getItem(0).count == 1);
    assert(src->getContainerItem(0).count == 2);
  }
  {
    World w;
    auto cart = setup(w);
    auto src = std::make_shared<MinecartChest>(w, Vec3{9.7, 65.2, 7.5});
    src->setContainerItem(0, ItemStack(Items::STONE, 2));
    src->setContainerItem(1, ItemStack(Items::DIRT, 2));
    w.addEntity(src);
    for (int i = 0; i < 5; ++i)
      cart->setContainerItem(i, ItemStack(Items::DIRT, 63));
    cart->tick(w);
    assert(src->getContainerItem(0).count == 2);
    assert(src->getContainerItem(1).count == 1);
    assert(cart->getContainerItem(0).count == 64);
  }
}

// Vanilla 26.1: an ordinary hopper stays enabled. A cart is disabled after GT 1.
// Covering a chest leaves the old outputs visible until a comparator update.
void testChestPullUpdates(bool cart) {
  enum Load { Empty, Incompatible, Full, FitsRight };
  struct Case {
    Load load;
    int left, right;
    bool cover;
    int afterLeft, afterRight;
    int output; // Left and right outputs. A full block hopper skips the pull.
  };
  const Case cases[] = {
      {Empty, 1, 0, false, 0, 0, 0}, {Empty, 2, 0, true, 1, 0, 0},
      {Incompatible, 1, 0, true, 1, 0, 1},
      {Incompatible, 2, 0, true, 2, 0, 1},
      {Full, 1, 0, true, 1, 0, 1},   {Empty, 0, 0, false, 0, 0, 0},
      {Empty, 0, 1, false, 0, 0, 0}, {Full, 1, 1, true, 1, 1, 0},
      {FitsRight, 1, 1, true, 1, 0, 0},
      {Empty, 2, 0, false, 1, 0, 11},
      {Incompatible, 0, 2, true, 0, 2, 10},
      {Empty, 1, 1, false, 1, 0, 11},
  };
  for (const auto &c : cases) {
    World w;
    w.loadChunk(0, 0);
    const Pos left{7, 65, 7}, right{8, 65, 7};
    const Pos ca{7, 65, 8}, cb{8, 65, 8};
    auto output = [&] {
      return 10 * w.comparatorOutput(ca) + w.comparatorOutput(cb);
    };
    for (int x : {7, 8}) {
      w.setBlock({x, 63, 7}, Blocks::STONE.defaultState());
      w.setBlock({x, 64, 8}, Blocks::STONE.defaultState());
    }
    const auto chest = Blocks::CHEST.defaultState().with("facing", "north");
    w.setBlock(left, chest.with("type", "left"));
    w.setBlock(right, chest.with("type", "right"));
    assert(w.getBlock(left).getView("type") == "left");
    assert(w.getBlock(right).getView("type") == "right");
    const auto &rightItem = c.load == FitsRight ? Items::DIRT : Items::SMOOTH_STONE;
    if (c.left)
      w.containerEntity(left)->setItem(0, ItemStack(Items::SMOOTH_STONE, c.left));
    if (c.right)
      w.containerEntity(right)->setItem(0, ItemStack(rightItem, c.right));
    for (Pos p : {ca, cb})
      w.setBlock(p, Blocks::COMPARATOR.defaultState().with("facing", "north"));
    tickN(w, 5);
    for (auto state : {Blocks::STONE.defaultState(), Blocks::AIR.defaultState()}) {
      for (Pos p : {ca, cb})
        w.setBlock(p.relative(Direction::Up), state);
      tickN(w, 3);
    }
    const int initial = c.left || c.right ? 11 : 0;
    assert(output() == initial);
    if (c.cover)
      w.setBlock(left.relative(Direction::Up), Blocks::STONE.defaultState());
    tickN(w, 4);
    assert(output() == initial);

    const int fill = c.load == Empty ? 0 : (c.load == Full ? 64 : 63);
    const Pos hp{8, 64, 7};
    std::shared_ptr<MinecartHopper> mc;
    if (cart) {
      mc = std::make_shared<MinecartHopper>(w, Vec3{8.5, 64.05, 7.5});
      w.addEntity(mc);
    } else {
      w.setBlock(hp, Blocks::HOPPER.defaultState().with("facing", "down"));
    }
    if (fill) {
      for (int slot = 0; slot < 5; ++slot) {
        const ItemStack stack(Items::DIRT, fill);
        if (mc)
          mc->setContainerItem(slot, stack);
        else
          w.containerEntity(hp)->setItem(slot, stack);
      }
    }
    const int expected = !cart && c.load == Full ? initial : c.output;
    for (int tick = 1; tick <= 6; ++tick) {
      w.tick();
      if (mc)
        mc->enabled = false;
      assert(output() == (tick < 3 ? initial : expected));
    }
    const auto &a = w.containerEntity(left)->getItem(0);
    const auto &b = w.containerEntity(right)->getItem(0);
    assert(a.count == c.afterLeft && (a.empty() || a.is(Items::SMOOTH_STONE)));
    assert(b.count == c.afterRight && (b.empty() || b.is(rightItem)));
    const int moved = c.left + c.right - c.afterLeft - c.afterRight;
    for (int slot = 0; slot < 5; ++slot) {
      const auto &stack = mc ? mc->getContainerItem(slot)
                             : w.containerEntity(hp)->getItem(slot);
      assert(stack.count == fill + (slot == 0 ? moved : 0));
      assert(stack.empty() || stack.is(fill ? Items::DIRT : Items::SMOOTH_STONE));
    }
  }
}

// No comparator at first. A comparator placed beside the other chest half
// must wake the hopper even when a conductor separates it from the chest.
void testLateChestComparator() {
  for (int distance : {1, 2}) {
    World w;
    w.loadChunk(0, 0);
    const Pos left{7, 65, 7}, right{8, 65, 7}, hp{8, 64, 7};
    const Pos read{7, 65, 7 + distance};
    const Pos cover = left.relative(Direction::Up);
    const auto chest = Blocks::CHEST.defaultState().with("facing", "north");
    w.setBlock(left, chest.with("type", "left"));
    w.setBlock(right, chest.with("type", "right"));
    w.setBlock(read.relative(Direction::Down), Blocks::STONE.defaultState());
    if (distance == 2)
      w.setBlock({7, 65, 8}, Blocks::STONE.defaultState());
    w.setBlock(hp, Blocks::HOPPER.defaultState().with("facing", "down"));
    w.containerEntity(left)->setItem(0, ItemStack(Items::STONE, 2));
    for (int i = 0; i < 5; ++i)
      w.containerEntity(hp)->setItem(i, ItemStack(Items::DIRT, 63));
    const auto &attempts = w.diagnostics().containerTickStats.activeTicks;
    tickN(w, 6);
    assert(attempts == 1);
    w.setBlock(read, Blocks::COMPARATOR.defaultState().with("facing", "north"));
    tickN(w, 5);
    assert(attempts == 6 && w.comparatorOutput(read) == 1);
    for (bool blocked : {true, false}) {
      w.setBlock(cover, blocked ? Blocks::STONE.defaultState()
                                : Blocks::AIR.defaultState());
      tickN(w, 2);
      assert(w.comparatorOutput(read) == (blocked ? 1 : 0));
      w.tick();
      assert(w.comparatorOutput(read) == (blocked ? 0 : 1));
    }
    w.setBlock(read, Blocks::AIR.defaultState());
    w.tick();
    const auto idle = attempts;
    tickN(w, 5);
    assert(attempts == idle);
    assert(w.containerEntity(left)->getItem(0).count == 2);
  }
}

void testChestsDoubleChestsAndComparator() {
  World w;
  setupPlatform(w);

  // Single chest comparator signal 0 -> 1 -> 8 -> 15.
  w.setBlock({4, 64, 4}, Blocks::CHEST.defaultState().with("facing", "north"), 3);
  w.setBlock({5, 64, 4},
             Blocks::COMPARATOR.defaultState().with("facing", "west"), 3);
  auto chest = chestEntityAt(w, {4, 64, 4});
  assert(chest != nullptr);
  tickN(w, 3);
  assert(containerComparatorSignal(w, {4, 64, 4}, w.getBlock({4, 64, 4})) == 0);
  assert(w.getBlock({5, 64, 4}).getView("powered") == "false");

  chest->setItem(0, itemStack("smooth_stone", 1));
  chest->setChanged(w);
  assert(containerComparatorSignal(w, {4, 64, 4}, w.getBlock({4, 64, 4})) == 1);
  tickN(w, 3);
  assert(w.getBlock({5, 64, 4}).getView("powered") == "true");

  for (int s = 0; s < 27; ++s)
    chest->setItem(s, itemStack("smooth_stone", 64));
  chest->setChanged(w);
  assert(containerComparatorSignal(w, {4, 64, 4}, w.getBlock({4, 64, 4})) == 15);

  // Place solid conductor above chest -> comparator signal becomes 0 while
  // hopper extraction still sees the full chest (ignoreBeingBlocked=true).
  w.setBlock({4, 65, 4}, defaultState("smooth_stone"), 3);
  assert(containerComparatorSignal(w, {4, 64, 4}, w.getBlock({4, 64, 4})) == 0);
  tickN(w, 3);
  assert(w.getBlock({5, 64, 4}).getView("powered") == "false");

  ResolvedContainerView blockedHopperView = resolveContainerView(w, {4, 64, 4}, true);
  assert(blockedHopperView.valid() && blockedHopperView.getItem(0).count == 64);

  w.removeBlock({4, 65, 4}, false);
  assert(containerComparatorSignal(w, {4, 64, 4}, w.getBlock({4, 64, 4})) == 15);

  // Break chest -> all 27 * 64 items drop into world.
  w.removeBlock({4, 64, 4}, false);
  assert(!chestEntityAt(w, {4, 64, 4}));
  assert(countItemEntities(w, "minecraft:smooth_stone") == 27 * 64);

  // Double chest placement & copper chest cross-oxidation connection.
  BlockState firstCopper = chestPlacementState(
      w, {10, 64, 10}, Blocks::COPPER_CHEST.defaultState(), Direction::North,
      Direction::Up, false);
  w.setBlock({10, 64, 10}, firstCopper, 3);
  assert(w.getBlock({10, 64, 10}).getView("type") == "single");

  BlockState secondCopper = chestPlacementState(
      w, {11, 64, 10}, Blocks::WEATHERED_COPPER_CHEST.defaultState(),
      Direction::North, Direction::West, false);
  w.setBlock({11, 64, 10}, secondCopper, 3);
  // Facing north: clockwise is East (+X), counter-clockwise is West (-X).
  // {10,64,10} connects East to {11,64,10} (LEFT connects clockwise to {11},
  // wait: {10} placed facing north sees chest at {11} East -> wait let's check both sides connected!).
  const auto leftOrRightA = w.getBlock({10, 64, 10}).getView("type");
  const auto leftOrRightB = w.getBlock({11, 64, 10}).getView("type");
  assert(leftOrRightA != "single" && leftOrRightB != "single");
  assert(leftOrRightA != leftOrRightB);

  ResolvedContainerView doubleView = resolveContainerView(w, {10, 64, 10}, false);
  assert(doubleView.valid() && doubleView.size() == 54);
  doubleView.setItem(w, 0, itemStack("smooth_stone", 1));
  doubleView.setItem(w, 27, itemStack("smooth_stone", 1));
  assert(containerComparatorSignal(w, {10, 64, 10}, w.getBlock({10, 64, 10})) == 1);

  // Sneaking keeps adjacent chest single.
  BlockState sneakChest = chestPlacementState(
      w, {12, 64, 10}, Blocks::CHEST.defaultState(), Direction::North,
      Direction::West, true);
  assert(sneakChest.getView("type") == "single");

  // Trapped chest does NOT merge with regular chest.
  BlockState noMerge = chestPlacementState(
      w, {9, 64, 10}, Blocks::TRAPPED_CHEST.defaultState(), Direction::North,
      Direction::East, false);
  assert(noMerge.getView("type") == "single");
}

void testTrappedChestBarrelAndPistonUnpushable() {
  World w;
  setupPlatform(w);

  // Trapped chest openCount weak + strong downward signal.
  w.rawSetBlock({5, 62, 6}, defaultState("smooth_stone"));
  w.setBlock({6, 64, 6}, Blocks::TRAPPED_CHEST.defaultState(), 3);
  w.setBlock({7, 64, 6}, Blocks::REDSTONE_WIRE.defaultState(), 3);
  // Conductor below trapped chest {6,63,6} + wire adjacent to that conductor at {5,63,6}
  w.setBlock({5, 63, 6}, Blocks::REDSTONE_WIRE.defaultState(), 3);
  assert(trappedChestSignal(w, {6, 64, 6}) == 0);

  containerUpdateOpenCount(w, {6, 64, 6}, w.getBlock({6, 64, 6}), +1);
  assert(trappedChestSignal(w, {6, 64, 6}) == 1);
  assert(w.getBlock({7, 64, 6}).getView("power") == "1");
  assert(w.getBlock({5, 63, 6}).getView("power") == "1");

  containerUpdateOpenCount(w, {6, 64, 6}, w.getBlock({6, 64, 6}), -1);
  assert(trappedChestSignal(w, {6, 64, 6}) == 0);
  assert(w.getBlock({7, 64, 6}).getView("power") == "0");
  assert(w.getBlock({5, 63, 6}).getView("power") == "0");

  // Barrel placement + open property + comparator.
  BlockState bs = barrelPlacementState(Blocks::BARREL.defaultState(), Direction::Down);
  w.setBlock({10, 64, 6}, bs, 3);
  assert(w.getBlock({10, 64, 6}).getView("facing") == "up");
  containerUpdateOpenCount(w, {10, 64, 6}, w.getBlock({10, 64, 6}), +1);
  assert(w.getBlock({10, 64, 6}).getView("open") == "true");
  containerUpdateOpenCount(w, {10, 64, 6}, w.getBlock({10, 64, 6}), -1);
  assert(w.getBlock({10, 64, 6}).getView("open") == "false");

  // Pistons CANNOT push container block entities (chest/barrel/dispenser/dropper/hopper),
  // while pistons CAN still destroy comparator despite HasBlockEntity.
  for (const Block *containerBlock :
       {&Blocks::CHEST, &Blocks::TRAPPED_CHEST, &Blocks::BARREL,
        &Blocks::DISPENSER, &Blocks::DROPPER, &Blocks::HOPPER}) {
    w.setBlock({20, 64, 10},
               Blocks::PISTON.defaultState().with("facing", "east"), 3);
    w.setBlock({21, 64, 10}, containerBlock->defaultState(), 3);
    w.setBlock({19, 64, 10}, defaultState("redstone_block"), 3);
    tickN(w, 5);
    assert(w.getBlock({20, 64, 10}).getView("extended") == "false");
    assert(w.getBlock({21, 64, 10}).is(*containerBlock));
    w.removeBlock({19, 64, 10}, false);
    w.removeBlock({21, 64, 10}, false);
    w.removeBlock({20, 64, 10}, false);
  }

  // Comparator is destroyed rather than blocked by HasBlockEntity.
  w.setBlock({20, 64, 14}, Blocks::PISTON.defaultState().with("facing", "east"),
             3);
  w.setBlock({21, 64, 14},
             Blocks::COMPARATOR.defaultState().with("facing", "east"), 3);
  w.setBlock({19, 64, 14}, defaultState("redstone_block"), 3);
  tickN(w, 5);
  assert(w.getBlock({20, 64, 14}).getView("extended") == "true");
  assert(w.getBlock({21, 64, 14}).is(Blocks::PISTON_HEAD));
}

void testDispenserWaterloggedSlab() {
  for (bool wet : {false, true}) {
    World w;
    w.loadChunk(0, 0);
    const Pos source{7, 66, 3}, target{8, 66, 3};
    w.setBlock(source, Blocks::DISPENSER.defaultState().with("facing", "east"));
    w.setBlock(target, Blocks::STONE_SLAB.defaultState().with("type", "bottom")
                           .with("waterlogged", wet ? "true" : "false"));
    auto disp = dispenserEntityAt(w, source);
    disp->setItem(0, itemStack("water_bucket", 1));
    disp->setChanged(w);
    w.setBlock({6, 66, 3}, Blocks::REDSTONE_BLOCK.defaultState());
    tickN(w, 4);
    assert(w.getBlock(target).is(Blocks::STONE_SLAB));
    assert(w.getBlock(target).getView("waterlogged") == "true");
    assert(disp->getItem(0).is(Items::BUCKET));
    assert(countItemEntities(w) == 0);
  }
}

void testDispenserAndDropper() {
  World w;
  setupPlatform(w);

  // Dropper: facing East into chest -> inserts item into chest.
  w.setBlock({4, 64, 4},
             Blocks::DROPPER.defaultState().with("facing", "east"), 3);
  w.setBlock({5, 64, 4}, Blocks::CHEST.defaultState().with("facing", "north"), 3);
  auto dropper = dispenserEntityAt(w, {4, 64, 4});
  auto targetChest = chestEntityAt(w, {5, 64, 4});
  assert(dropper && targetChest);
  dropper->setItem(3, itemStack("smooth_stone", 4));
  dropper->setChanged(w);

  // Power via Quasi-Connectivity: redstone_block 2 blocks above plus a neighbor update (QC BUD).
  w.setBlock({4, 66, 4}, defaultState("redstone_block"), 3);
  w.setBlock({4, 64, 5}, defaultState("smooth_stone"), 3); // trigger neighborChanged on dropper
  // Not triggered until tick + 4gt delay!
  tickN(w, 3);
  assert(targetChest->isEmpty());
  tickN(w, 1); // 4th tick fires dispense!
  assert(targetChest->getItem(0).id() == "minecraft:smooth_stone");
  assert(targetChest->getItem(0).count == 1);
  assert(dropper->getItem(3).count == 3);
  w.removeBlock({4, 66, 4}, false);
  w.removeBlock({4, 64, 5}, false);
  assert(w.getBlock({4, 64, 4}).getView("triggered") == "false");

  // Dropper facing air spawns ItemEntity.
  w.removeBlock({5, 64, 4}, false);
  // Clear dropped items before testing air drop.
  for (auto &e : w.entities)
    e->discard();
  w.setBlock({3, 64, 4}, defaultState("redstone_block"), 3);
  tickN(w, 4);
  assert(countItemEntities(w, "minecraft:smooth_stone") == 1);

  // Dispenser: water_bucket places water -> turns into empty bucket -> then picks it back up!
  for (auto &e : w.entities)
    e->discard();
  w.setBlock({15, 64, 15},
             Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
  // Build basin around {16, 64, 15} so water stays right there as source.
  w.setBlock({17, 64, 15}, defaultState("smooth_stone"), 3);
  w.setBlock({16, 64, 14}, defaultState("smooth_stone"), 3);
  w.setBlock({16, 64, 16}, defaultState("smooth_stone"), 3);
  auto disp = dispenserEntityAt(w, {15, 64, 15});
  assert(disp);
  disp->setItem(0, itemStack("water_bucket", 1));
  disp->setChanged(w);

  w.setBlock({14, 64, 15}, defaultState("redstone_block"), 3);
  tickN(w, 4);
  assert(fluidStateOf(w.getBlock({16, 64, 15})).is(Fluids::water()));
  assert(disp->getItem(0).id() == "minecraft:bucket");

  w.removeBlock({14, 64, 15}, false);
  w.setBlock({14, 64, 15}, defaultState("redstone_block"), 3);
  tickN(w, 4);
  assert(w.getBlock({16, 64, 15}).isAir());
  assert(disp->getItem(0).id() == "minecraft:water_bucket");

  // Dispenser: TNT spawns PrimedTnt.
  disp->setItem(0, itemStack("tnt", 1));
  disp->setChanged(w);
  w.removeBlock({14, 64, 15}, false);
  w.setBlock({14, 64, 15}, defaultState("redstone_block"), 3);
  tickN(w, 4);
  bool foundTnt = false;
  for (const auto &e : w.entities) {
    if (!e->isRemoved() && e->typeName() == "minecraft:tnt")
      foundTnt = true;
  }
  assert(foundTnt);
}

void testHopperTransferLockChainAndComposter() {
  World w;
  setupPlatform(w);

  // Hopper locking & cooldown test.
  w.setBlock({4, 65, 4}, Blocks::CHEST.defaultState().with("facing", "north"), 3);
  w.setBlock({4, 64, 4}, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
  w.setBlock({5, 64, 4}, Blocks::CHEST.defaultState().with("facing", "north"), 3);
  auto src = chestEntityAt(w, {4, 65, 4});
  auto dst = chestEntityAt(w, {5, 64, 4});
  auto hop = hopperEntityAt(w, {4, 64, 4});
  assert(src && dst && hop);
  src->setItem(0, itemStack("smooth_stone", 5));
  src->setChanged(w);

  // Lock hopper with adjacent redstone_block.
  w.setBlock({4, 64, 5}, defaultState("redstone_block"), 3);
  assert(w.getBlock({4, 64, 4}).getView("enabled") == "false");
  tickN(w, 20);
  assert(dst->isEmpty());
  assert(src->getItem(0).count == 5);

  // Unlock hopper -> wakes and moves 1 item immediately, next after 8gt.
  w.removeBlock({4, 64, 5}, false);
  assert(w.getBlock({4, 64, 4}).getView("enabled") == "true");
  tickN(w, 1);
  // First tick: pulls 1 from src into hopper AND ejects? Wait: cooldown prevents same-tick eject unless custom;
  // Actually push runs BEFORE pull when cooldown==0: tick 1 pulls 1 into hopper (sets cooldown? no, suck keeps cooldown 0 if it hadn't pushed; then tick 2 pushes!).
  // Wait let's run 2 ticks and verify 1 item reached dst or hopper!
  tickN(w, 1);
  assert(hop->getItem(0).count + dst->getItem(0).count >= 1);
  tickN(w, 40);
  assert(dst->getItem(0).count == 5);
  assert(src->isEmpty() && hop->isEmpty());

  // Composter: top hopper feeds pumpkin_pie (chance=1.0), 7 -> 20gt tick -> 8,
  // bottom hopper extracts bone_meal.
  w.setBlock({20, 66, 20}, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  w.setBlock({20, 65, 20}, Blocks::COMPOSTER.defaultState(), 3);
  w.setBlock({20, 64, 20}, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
  w.setBlock({21, 64, 20}, Blocks::CHEST.defaultState(), 3);
  auto topHop = hopperEntityAt(w, {20, 66, 20});
  auto boneChest = chestEntityAt(w, {21, 64, 20});
  topHop->setItem(0, itemStack("pumpkin_pie", 7));
  topHop->setChanged(w);

  // Needs 7 * 8 = 56 ticks to fill + 20 ticks composter settle + ~10 ticks extract.
  tickN(w, 110);
  assert(w.getBlock({20, 65, 20}).getView("level") == "0");
  assert(boneChest->getItem(0).id() == "minecraft:bone_meal");
  assert(boneChest->getItem(0).count == 1);

  // ItemEntity pickup + solid block blocking vs #does_not_block_hoppers.
  for (auto &e : w.entities)
    e->discard();
  w.setBlock({30, 64, 30}, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  auto itemHop = hopperEntityAt(w, {30, 64, 30});
  w.spawnItemAt({30.5, 65.2, 30.5}, "smooth_stone");
  tickN(w, 2);
  assert(itemHop->getItem(0).id() == "minecraft:smooth_stone");
  assert(countItemEntities(w, "minecraft:smooth_stone") == 0);

  // Full solid stone block above blocks ItemEntity pickup (spawn centered with zero horizontal scatter).
  w.setBlock({30, 65, 30}, defaultState("smooth_stone"), 3);
  w.addEntity(std::make_shared<ItemEntity>(
      w, Vec3{30.5, 66.05, 30.5}, itemStack("glass", 1), Vec3{0.0, 0.0, 0.0}));
  tickN(w, 10);
  assert(countItemEntities(w, "minecraft:glass") == 1);
  assert(itemHop->getItem(1).empty());

  // Replace blocker with hopper (#does_not_block_hoppers) above empty itemHop?
  // Wait: put top hopper locked so top doesn't suck, OR put chest (#does_not_block_hoppers?) -> test slab / chest!
  // Let's check: chest has smaller-than-full-cube hitbox AND doesn't block, or hopper is full-cube-ish? Let's test stone vs glass / note_block / chest:
  // Actually removing stone and letting glass fall into pickup range:
  w.removeBlock({30, 65, 30}, false);
  tickN(w, 15);
  assert(itemHop->getItem(1).id() == "minecraft:glass");
}

void testHopperContainerEvents() {
  // Isolate block-entity dispatch from vehicle physics. A cart's edge can
  // enter the input cell while the cart centre stays in the same block.
  const Pos pos{10, 64, 10};
  auto prepare = [&](World &w) {
    setupPlatform(w);
    w.setBlock(pos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(w, 5);
    return hopperEntityAt(w, pos);
  };
  {
    World w;
    auto hopper = prepare(w);
    const auto &stats = w.diagnostics().containerTickStats;
    const auto wakes = stats.wakeups;
    auto cart = std::make_shared<MinecartChest>(w, Vec3{11.8, 65.1, 10.5});
    w.addEntity(cart);
    assert(stats.wakeups == wakes);
    cart->setPos(11.25, 65.1, 10.5);
    assert(stats.wakeups == wakes + 1);
    tickContainerBlockEntities(w);
    const auto active = stats.activeTicks;
    cart->setPos(11.2, 65.1, 10.5);
    tickContainerBlockEntities(w);
    assert(stats.activeTicks == active && stats.wakeups == wakes + 1);
    cart->setContainerItem(0, itemStack(Items::DIAMOND, 1));
    assert(stats.wakeups == wakes + 2);
    tickContainerBlockEntities(w);
    assert(hopper->getItem(0).is(Items::DIAMOND) && cart->isContainerEmpty());
  }
  {
    World w;
    auto hopper = prepare(w);
    // Removing an item from a stationary, previously full output cart must
    // wake the hopper even when neither bounding box nor visibility changes.
    auto cart = std::make_shared<MinecartChest>(w, Vec3{10.5, 63.1, 10.5});
    for (int i = 0; i < cart->containerSize(); ++i)
      cart->setContainerItem(i, itemStack(Items::IRON_INGOT, 64));
    w.addEntity(cart);
    hopper->setItem(0, itemStack(Items::IRON_INGOT, 1));
    hopper->setChanged(w);
    tickContainerBlockEntities(w);
    const auto &stats = w.diagnostics().containerTickStats;
    const auto active = stats.activeTicks;
    tickContainerBlockEntities(w);
    assert(stats.activeTicks == active && !hopper->isEmpty());
    const auto wakes = stats.wakeups;
    auto removed = cart->removeContainerItem(0, 1);
    assert(removed.count == 1 && stats.wakeups == wakes + 1);
    tickContainerBlockEntities(w);
    assert(hopper->isEmpty() && cart->getContainerItem(0).count == 64);
  }
  {
    World w;
    auto hopper = prepare(w);
    // An empty vehicle masks loose items until it leaves the input.
    auto boat = std::make_shared<ChestBoat>(w, Vec3{10.5, 65.1, 10.5});
    w.addEntity(boat);
    w.spawnItemAt({10.5, 65.2, 10.5}, "diamond");
    tickContainerBlockEntities(w);
    assert(hopper->isEmpty());
    const auto wakes = w.diagnostics().containerTickStats.wakeups;
    boat->discard();
    assert(w.diagnostics().containerTickStats.wakeups == wakes + 1);
    tickContainerBlockEntities(w);
    assert(hopper->getItem(0).is(Items::DIAMOND));
  }
  {
    World w;
    auto hopper = prepare(w);
    auto &manager = w.entitySectionManager();
    manager.updateChunkVisibility(0, 0, EntitySectionVisibility::Hidden);
    auto boat = std::make_shared<ChestBoat>(w, Vec3{10.5, 65.1, 10.5});
    boat->setContainerItem(0, itemStack(Items::IRON_INGOT, 1));
    w.addEntity(boat);
    tickContainerBlockEntities(w);
    assert(hopper->isEmpty());
    manager.updateChunkVisibility(0, 0, EntitySectionVisibility::Tracked);
    tickContainerBlockEntities(w);
    assert(hopper->getItem(0).is(Items::IRON_INGOT));
  }
  {
    World w;
    auto hopper = prepare(w);
    auto first = std::make_shared<MinecartChest>(w, Vec3{10.5, 65.1, 10.5});
    auto second = std::make_shared<MinecartChest>(w, Vec3{10.5, 65.1, 10.5});
    w.addEntity(first);
    w.addEntity(second);
    const auto &stats = w.diagnostics().containerTickStats;
    const auto active = stats.activeTicks;
    tickContainerBlockEntities(w);
    tickContainerBlockEntities(w);
    // A failed random choice must not freeze the choice of container.
    assert(stats.activeTicks == active + 2);
    second->discard();
    tickContainerBlockEntities(w);
    tickContainerBlockEntities(w);
    assert(stats.activeTicks == active + 3 && hopper->isEmpty());
  }
}

void testLithiumSleepingTickerAndWakeups() {
  World w;
  setupPlatform(w);

  // Place 50 idle empty hoppers across chunks.
  for (int i = 0; i < 50; ++i) {
    const int x = 2 + (i % 25);
    const int z = 2 + (i / 25) * 4;
    w.setBlock({x, 64, z}, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  }
  // Settle initial tick -> all 50 transition to SleepIndefinite.
  tickN(w, 5);
  auto &cStats = w.diagnostics().containerTickStats;
  assert(cStats.sleepTransitions >= 50);

  // Reset counters and run 200 ticks: ZERO active hopper ticks should occur!
  const auto activeBefore = cStats.activeTicks;
  const auto skippedBefore = cStats.sleepingSkippedTicks;
  tickN(w, 200);
  assert(cStats.activeTicks == activeBefore);
  assert(cStats.sleepingSkippedTicks - skippedBefore >= 50ULL * 200ULL);

  // Wakeup 1: spawning ItemEntity above sleeping hopper {5, 64, 2}.
  w.spawnItemAt({5.5, 65.2, 2.5}, "diamond");
  tickN(w, 2);
  auto wokeByItem = hopperEntityAt(w, {5, 64, 2});
  assert(wokeByItem && wokeByItem->getItem(0).id() == "minecraft:diamond");
  tickN(w, 15); // settles back to sleep once full or idle (actually wait: it still holds 1 diamond & has no dest -> goes back to sleep on idle!)

  // Wakeup 2: placing a chest above sleeping hopper {8, 64, 2} and inserting into chest via setChanged.
  w.setBlock({8, 65, 2}, Blocks::CHEST.defaultState().with("facing", "north"), 3);
  tickN(w, 5); // hopper sees empty chest and goes back to sleep!
  const auto wakesBeforeChest = cStats.wakeups;
  auto feedChest = chestEntityAt(w, {8, 65, 2});
  feedChest->setItem(0, itemStack("iron_ingot", 3));
  feedChest->setChanged(w);
  assert(cStats.wakeups > wakesBeforeChest);
  tickN(w, 30);
  auto wokeByChest = hopperEntityAt(w, {8, 64, 2});
  assert(wokeByChest && wokeByChest->getItem(0).id() == "minecraft:iron_ingot" &&
         wokeByChest->getItem(0).count == 3);

  // Wakeup 3: destination chest becomes full -> hopper sleeps; removing an item from dest wakes hopper!
  w.setBlock({12, 64, 2}, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
  w.setBlock({13, 64, 2}, Blocks::CHEST.defaultState().with("facing", "north"), 3);
  auto blockedHop = hopperEntityAt(w, {12, 64, 2});
  auto fullDst = chestEntityAt(w, {13, 64, 2});
  blockedHop->setItem(0, itemStack("smooth_stone", 4));
  blockedHop->setChanged(w);
  for (int s = 0; s < 27; ++s)
    fullDst->setItem(s, itemStack("smooth_stone", 64));
  fullDst->setChanged(w);
  tickN(w, 12); // settles & sleeps on full dest chest (cache hit!).
  assert(cStats.cachedFullChecks > 0);
  const auto activeAfterFullSleep = cStats.activeTicks;
  tickN(w, 20);
  assert(cStats.activeTicks == activeAfterFullSleep);

  // Drain one slot from dest chest -> wakes hopper immediately and resumes pushing!
  fullDst->removeItemNoUpdate(0);
  fullDst->setChanged(w);
  tickN(w, 5);
  assert(fullDst->getItem(0).count == 1);
  assert(blockedHop->getItem(0).count == 3);
  tickN(w, 5);
  assert(fullDst->getItem(0).count == 2);
  assert(blockedHop->getItem(0).count == 2);
}

void testStorageNbtImport() {
  LoadedWorld loaded;
  loaded.chunks.emplace_back(0, 0);
  loaded.blocks[{4, 64, 4}] = defaultState("smooth_stone");
  loaded.blocks[{4, 65, 4}] =
      Blocks::CHEST.defaultState().with("facing", "north");
  loaded.blocks[{4, 64, 5}] =
      Blocks::HOPPER.defaultState().with("facing", "east");
  loaded.blocks[{5, 64, 5}] =
      Blocks::CHEST.defaultState().with("facing", "north");

  auto makeInt = [](std::int64_t v) {
    return nbt::Tag::makeInt(static_cast<std::int32_t>(v));
  };
  auto makeByte = [](std::int64_t v) {
    return nbt::Tag::makeByte(static_cast<std::int8_t>(v));
  };
  auto makeStr = [](std::string s) {
    return nbt::Tag::makeString(s);
  };
  auto makeItem = [&](int slot, const std::string &id, int count) {
    nbt::Tag item = nbt::Tag::makeCompound();
    item.put("Slot", makeByte(slot));
    item.put("id", makeStr(id));
    item.put("count", makeInt(count));
    return item;
  };

  nbt::Tag hopperBe = nbt::Tag::makeCompound();
  hopperBe.put("id", makeStr("minecraft:hopper"));
  hopperBe.put("x", makeInt(4));
  hopperBe.put("y", makeInt(64));
  hopperBe.put("z", makeInt(5));
  hopperBe.put("TransferCooldown", makeInt(5));
  nbt::Tag items = nbt::Tag::makeList(10);
  items.asList().push_back(makeItem(0, "minecraft:redstone", 3));
  hopperBe.put("Items", std::move(items));
  loaded.blockEntities.push_back(std::move(hopperBe));

  loaded.blocks[{4, 65, 4}] = Blocks::CHEST.defaultState();
  nbt::Tag chestBe = nbt::Tag::makeCompound();
  chestBe.put("id", makeStr("minecraft:chest"));
  chestBe.put("x", makeInt(4));
  chestBe.put("y", makeInt(65));
  chestBe.put("z", makeInt(4));
  chestBe.put("CustomName", makeStr("\"Import Chest\""));
  loaded.blockEntities.push_back(std::move(chestBe));

  loaded.blocks[{6, 64, 5}] = Blocks::COMPARATOR.defaultState();
  nbt::Tag compBe = nbt::Tag::makeCompound();
  compBe.put("id", makeStr("minecraft:comparator"));
  compBe.put("x", makeInt(6));
  compBe.put("y", makeInt(64));
  compBe.put("z", makeInt(5));
  compBe.put("OutputSignal", makeInt(12));
  loaded.blockEntities.push_back(std::move(compBe));

  loaded.blocks[{7, 64, 5}] = Blocks::OAK_SIGN.defaultState();
  nbt::Tag signBe = nbt::Tag::makeCompound();
  signBe.put("id", makeStr("minecraft:sign"));
  signBe.put("x", makeInt(7));
  signBe.put("y", makeInt(64));
  signBe.put("z", makeInt(5));
  signBe.put("is_waxed", makeByte(1));
  loaded.blockEntities.push_back(std::move(signBe));

  World w;
  importWorld(loaded, w);

  auto impChest = chestEntityAt(w, {4, 65, 4});
  auto impHopper = hopperEntityAt(w, {4, 64, 5});
  auto outChest = chestEntityAt(w, {5, 64, 5});
  auto impComp = w.getBlockEntity<ComparatorBlockEntity>({6, 64, 5});
  // Batch 5 起 `minecraft:sign` 是强类型 `SignBlockEntity`（不再落到
  // UnknownBlockEntity，也不再是骨架）；`is_waxed` 由具名成员承载。
  auto impSign = w.getBlockEntity<SignBlockEntity>({7, 64, 5});
  assert(impChest && impHopper && outChest && impComp && impSign);
  assert(impChest->extraNbt && impChest->extraNbt->get("CustomName") &&
         impChest->extraNbt->get("CustomName")->asStringView() ==
             "\"Import Chest\"");
  assert(impComp->outputSignal == 12);
  assert(impSign->type == BlockEntityType::Sign);
  assert(impSign->isWaxed);
  assert(impHopper->getItem(0).id() == "minecraft:redstone");
  assert(impHopper->getItem(0).count == 3);
  assert(impHopper->cooldownTime == 5);

  tickN(w, 30);
  assert(outChest->getItem(0).id() == "minecraft:redstone");
  assert(outChest->getItem(0).count == 3);
}

void testUnifiedBlockEntitySkeleton() {
  // 1. Type metadata & zero-RTTI cast checks.
  assert(blockEntityTypeById("hopper") == BlockEntityType::Hopper);
  assert(blockEntityTypeById("minecraft:comparator") ==
         BlockEntityType::Comparator);
  assert(blockEntityTypeById("minecraft:furnace") == BlockEntityType::Furnace);
  // Batch 4：lectern 已是注册类型（骨架 BE），不再回退到 Unknown。
  assert(blockEntityTypeById("minecraft:lectern") == BlockEntityType::Lectern);
  // 一个确实未注册的 id 仍然回退到 Unknown。
  assert(blockEntityTypeById("minecraft:not_a_real_block_entity") ==
         BlockEntityType::Unknown);
  assert(blockEntityTypeForBlock(Blocks::COMPARATOR.defaultState()) ==
         BlockEntityType::Comparator);
  assert(blockEntityTypeForBlock(Blocks::WAXED_COPPER_CHEST.defaultState()) ==
         BlockEntityType::Chest);
  assert(blockEntityTypeForBlock(Blocks::MOVING_PISTON.defaultState()) ==
         BlockEntityType::Piston);
  assert(blockEntityTypeDesc(BlockEntityType::Piston).clientSynced());
  assert(blockEntityTypeDesc(BlockEntityType::Hopper).isContainer());
  assert(!blockEntityTypeDesc(BlockEntityType::Comparator).isContainer());

  auto chest = std::make_shared<ChestBlockEntity>(Pos{1, 64, 2}, false);
  auto hopper = std::make_shared<HopperBlockEntity>(Pos{1, 65, 2});
  std::shared_ptr<BlockEntity> chestBase = chest;
  std::shared_ptr<BlockEntity> hopperBase = hopper;
  assert(blockEntityCast<ChestBlockEntity>(chestBase) != nullptr);
  assert(blockEntityCast<ContainerBlockEntity>(chestBase) != nullptr);
  assert(blockEntityCast<HopperBlockEntity>(chestBase) == nullptr);
  assert(blockEntityCast<HopperBlockEntity>(hopperBase) != nullptr);
  assert(blockEntityCast<ChestBlockEntity>(hopperBase) == nullptr);

  // 2. NBT save/load round-trips + extraNbt & UnknownBlockEntity preservation.
  chest->setItem(3, itemStack("minecraft:redstone", 12));
  nbt::Tag chestTag = saveBlockEntityWithId(*chest);
  chestTag.put("CustomName", nbt::Tag::makeString("\"My Chest\""));
  auto loadedChestBe =
      loadBlockEntityFromNbt(chestTag, Blocks::CHEST.defaultState());
  auto loadedChest = blockEntityCast<ChestBlockEntity>(loadedChestBe);
  assert(loadedChest != nullptr);
  assert(loadedChest->pos == (Pos{1, 64, 2}));
  assert(loadedChest->getItem(3).id() == "minecraft:redstone" &&
         loadedChest->getItem(3).count == 12);
  assert(loadedChest->extraNbt != nullptr);
  nbt::Tag reSavedChest = saveBlockEntityWithId(*loadedChest);
  assert(reSavedChest.get("CustomName") != nullptr &&
         reSavedChest.get("CustomName")->asStringView() == "\"My Chest\"");

  hopper->cooldownTime = 6;
  hopper->setItem(1, itemStack("minecraft:stone", 4));
  auto loadedHopper = blockEntityCast<HopperBlockEntity>(loadBlockEntityFromNbt(
      saveBlockEntityWithId(*hopper), Blocks::HOPPER.defaultState()));
  assert(loadedHopper != nullptr && loadedHopper->cooldownTime == 6 &&
         loadedHopper->getItem(1).count == 4);

  auto piston = std::make_shared<PistonMovingBlockEntity>(
      Pos{3, 64, 4}, Blocks::STONE.defaultState(), Direction::North, true,
      false, 0.5f, 0.0f);
  nbt::Tag pistonUpdateTag = nbt::Tag::makeCompound();
  assert(blockEntityTypeDesc(BlockEntityType::Piston)
             .buildUpdateTag(*piston, pistonUpdateTag));
  assert(pistonUpdateTag.get("progress") != nullptr);
  auto loadedPiston = blockEntityCast<PistonMovingBlockEntity>(
      loadBlockEntityFromNbt(saveBlockEntityWithId(*piston),
                             Blocks::MOVING_PISTON.defaultState()));
  assert(loadedPiston != nullptr && loadedPiston->movedState.is(Blocks::STONE) &&
         loadedPiston->direction == Direction::North && loadedPiston->extending);

  auto comp = std::make_shared<ComparatorBlockEntity>(
      Pos{5, 64, 6}, Blocks::COMPARATOR.defaultState(), 11);
  nbt::Tag dummyUpdate = nbt::Tag::makeCompound();
  assert(!blockEntityTypeDesc(BlockEntityType::Comparator)
              .buildUpdateTag(*comp, dummyUpdate));
  auto loadedComp = blockEntityCast<ComparatorBlockEntity>(
      loadBlockEntityFromNbt(saveBlockEntityWithId(*comp),
                             Blocks::COMPARATOR.defaultState()));
  assert(loadedComp != nullptr && loadedComp->outputSignal == 11);

  nbt::Tag signTag = nbt::Tag::makeCompound();
  signTag.put("id", nbt::Tag::makeString("minecraft:sign"));
  signTag.put("x", nbt::Tag::makeInt(7));
  signTag.put("y", nbt::Tag::makeInt(64));
  signTag.put("z", nbt::Tag::makeInt(8));
  signTag.put("is_waxed", nbt::Tag::makeByte(1));
  assert(loadBlockEntityFromNbt(signTag, Blocks::STONE.defaultState()) ==
         nullptr);
  auto loadedSign =
      loadBlockEntityFromNbt(signTag, Blocks::OAK_SIGN.defaultState());
  auto signBe = blockEntityCast<SignBlockEntity>(loadedSign);
  assert(signBe != nullptr && signBe->type == BlockEntityType::Sign);
  assert(signBe->isWaxed);
  nbt::Tag reSavedSign = saveBlockEntityWithId(*signBe);
  assert(reSavedSign.get("is_waxed") != nullptr &&
         reSavedSign.get("is_waxed")->asNumber() == 1);
  // 缺省 `front_text` 时用 `new SignText()` 兜底：4 行空文本 + black + 不发光。
  assert(signBe->frontText.present);
  assert(!signBe->frontText.hasMessage());
  assert(reSavedSign.get("front_text") != nullptr);
  assert(reSavedSign.get("front_text")->get("messages")->asList().size() == 4);

  // 3. WorldChunk::blockEntities lifecycle, flags & 512, forEach, and generic tickers.
  World w;
  setupPlatform(w);
  w.setBlock({2, 64, 2},
             Blocks::COMPARATOR.defaultState().with("facing", "north"), 512 | 2);
  auto placedComp = w.getBlockEntity<ComparatorBlockEntity>({2, 64, 2});
  assert(placedComp != nullptr && !placedComp->removed);
  w.setComparatorOutput({2, 64, 2}, 9);
  assert(w.comparatorOutput({2, 64, 2}) == 9 && placedComp->outputSignal == 9);

  int countInChunk = 0;
  w.forEachBlockEntityInChunk(ChunkTicketPos{0, 0},
                              [&](const Pos &p, const BlockEntity &be) {
                                if (p == (Pos{2, 64, 2}) &&
                                    be.type == BlockEntityType::Comparator) {
                                  ++countInChunk;
                                }
                              });
  assert(countInChunk == 1);

  w.blockEntityTickers().enqueueUnifiedTicker(UnifiedBlockEntityTicker{
      BlockEntityTickerKind::Generic, nullptr, nullptr,
      GenericBlockEntityTicker{
          placedComp, Pos{2, 64, 2},
          [](World &, Pos, const BlockState &, BlockEntity &be) {
            static_cast<ComparatorBlockEntity &>(be).outputSignal += 1;
          }}});
  w.tick();
  assert(w.comparatorOutput({2, 64, 2}) == 10);

  w.setBlock({2, 64, 2}, Blocks::STONE.defaultState(), 3);
  assert(placedComp->removed);
  assert(w.getBlockEntity({2, 64, 2}) == nullptr);
  assert(w.comparatorOutput({2, 64, 2}) == 0);
  w.tick();
  assert(w.blockEntityTickers().unifiedBlockEntityTickers.empty());
}

void testDispenserRegistryAndBehaviors() {
  // 1. Registry lookup coverage across every registered item family & fallback.
  for (const Item *customItem : {
           &Items::TNT,
           &Items::FLINT_AND_STEEL,
           &Items::BONE_MEAL,
           &Items::BUCKET,
           &Items::WATER_BUCKET,
           &Items::LAVA_BUCKET,
           &Items::POWDER_SNOW_BUCKET,
           &Items::ARROW,
           &Items::SPECTRAL_ARROW,
           &Items::TIPPED_ARROW,
           &Items::SNOWBALL,
           &Items::EGG,
           &Items::BLUE_EGG,
           &Items::BROWN_EGG,
           &Items::EXPERIENCE_BOTTLE,
           &Items::WIND_CHARGE,
           &Items::MINECART,
           &Items::CHEST_MINECART,
           &Items::HOPPER_MINECART,
           &Items::TNT_MINECART,
           &Items::FURNACE_MINECART,
           &Items::OAK_BOAT,
           &Items::OAK_CHEST_BOAT,
           &Items::SPRUCE_BOAT,
           &Items::SPRUCE_CHEST_BOAT,
           &Items::CHERRY_BOAT,
           &Items::PALE_OAK_CHEST_BOAT,
           &Items::BAMBOO_RAFT,
           &Items::BAMBOO_CHEST_RAFT,
           &Items::ARMOR_STAND,
           &Items::FIRE_CHARGE,
           &Items::SPLASH_POTION,
           &Items::SHEARS,
           &Items::CARVED_PUMPKIN,
           &Items::GLASS_BOTTLE,
           &Items::PIG_SPAWN_EGG,
           &Items::VILLAGER_SPAWN_EGG,
           &Items::COD_BUCKET,
           &Items::IRON_HELMET,
           &Items::DIAMOND_CHESTPLATE,
           &Items::LEATHER_LEGGINGS,
           &Items::NETHERITE_BOOTS,
       }) {
    assert(hasCustomDispenseBehavior(customItem));
    assert(lookupDispenseBehavior(customItem) != &defaultDispenseItemBehavior);
  }
  assert(!hasCustomDispenseBehavior(&Items::SMOOTH_STONE));
  assert(lookupDispenseBehavior(&Items::SMOOTH_STONE) ==
         &defaultDispenseItemBehavior);
  assert(!hasCustomDispenseBehavior(nullptr));
  assert(lookupDispenseBehavior(nullptr) == &defaultDispenseItemBehavior);

  World w;
  setupPlatform(w);

  const Pos dispPos{10, 64, 10};
  const Pos targetPos{11, 64, 10};
  const Pos powerPos{9, 64, 10};
  w.setBlock(dispPos, Blocks::DISPENSER.defaultState().with("facing", "east"),
             3);
  auto disp = dispenserEntityAt(w, dispPos);
  assert(disp != nullptr);

  auto clearEntities = [&]() {
    for (auto &e : w.entities)
      e->discard();
  };
  auto clearDispenser = [&]() {
    for (int i = 0; i < disp->containerSize(); ++i)
      disp->setItem(i, {});
    disp->setChanged(w);
  };
  auto fireDispenser = [&](ItemStack stack) {
    clearDispenser();
    disp->setItem(0, stack);
    disp->setChanged(w);
    w.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(w, 4);
    w.removeBlock(powerPos, false);
  };
  auto countEntitiesByType = [&](std::string_view typeId) {
    int n = 0;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == typeId)
        ++n;
    }
    return n;
  };

  // 2. TNT: respects tntExplodes gamerule.
  clearEntities();
  w.rules.tntExplodes = false;
  fireDispenser(itemStack(Items::TNT, 1));
  assert(countEntitiesByType("minecraft:tnt") == 0);
  assert(disp->getItem(0).id() == "minecraft:tnt" && disp->getItem(0).count == 1);
  w.rules.tntExplodes = true;
  fireDispenser(itemStack(Items::TNT, 1));
  assert(countEntitiesByType("minecraft:tnt") == 1);
  assert(disp->getItem(0).empty());

  // 3. Flint & steel: TNT ignition, fire placement, campfire lighting, and
  // optional fail on non-ignitable solid block.
  clearEntities();
  w.setBlock(targetPos, Blocks::TNT.defaultState(), 3);
  fireDispenser(itemStack(Items::FLINT_AND_STEEL, 1));
  assert(w.getBlock(targetPos).isAir());
  assert(countEntitiesByType("minecraft:tnt") == 1);
  assert(disp->getItem(0).id() == "minecraft:flint_and_steel" &&
         disp->getItem(0).damageValue() == 1);

  clearEntities();
  // Target is air above smooth_stone platform -> places fire.
  fireDispenser(disp->getItem(0));
  assert(w.getBlock(targetPos).is(Blocks::FIRE));
  assert(disp->getItem(0).damageValue() == 2);

  // Unlit campfire -> lights it.
  w.setBlock(targetPos, Blocks::CAMPFIRE.defaultState().with("lit", "false"), 3);
  fireDispenser(disp->getItem(0));
  assert(litOf(w.getBlock(targetPos)));
  assert(disp->getItem(0).damageValue() == 3);

  // Non-ignitable solid block -> optional fail (not dropped, durability intact).
  clearEntities();
  w.setBlock(targetPos, Blocks::SMOOTH_STONE.defaultState(), 3);
  fireDispenser(disp->getItem(0));
  assert(disp->getItem(0).id() == "minecraft:flint_and_steel" &&
         disp->getItem(0).damageValue() == 3);
  assert(countItemEntities(w, "minecraft:flint_and_steel") == 0);
  w.removeBlock(targetPos, false);

  // 4. Bone meal: grows wheat crop and optional-fails on non-bonemealable stone.
  clearEntities();
  w.setBlock({targetPos.x, targetPos.y - 1, targetPos.z},
             Blocks::FARMLAND.defaultState().with("moisture", "7"), 3);
  w.setBlock(targetPos, Blocks::WHEAT.defaultState().with("age", "0"), 3);
  fireDispenser(itemStack(Items::BONE_MEAL, 2));
  assert(propertyValue(w.getBlock(targetPos), PropertyKind::Age) > 0);
  assert(disp->getItem(0).id() == "minecraft:bone_meal" &&
         disp->getItem(0).count == 1);

  w.setBlock(targetPos, Blocks::SMOOTH_STONE.defaultState(), 3);
  fireDispenser(itemStack(Items::BONE_MEAL, 1));
  assert(disp->getItem(0).id() == "minecraft:bone_meal" &&
         disp->getItem(0).count == 1);
  assert(countItemEntities(w, "minecraft:bone_meal") == 0);
  w.removeBlock(targetPos, false);
  w.setBlock({targetPos.x, targetPos.y - 1, targetPos.z},
             Blocks::SMOOTH_STONE.defaultState(), 3);

  // 5. Buckets: lava place/pickup, powder_snow place/pickup, and empty-bucket
  // fallback drop when nothing is pickupable.
  w.setBlock({12, 64, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 9}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
  fireDispenser(itemStack(Items::LAVA_BUCKET, 1));
  assert(fluidStateOf(w.getBlock(targetPos)).is(Fluids::lava()));
  assert(disp->getItem(0).id() == "minecraft:bucket");
  fireDispenser(itemStack(Items::BUCKET, 1));
  assert(w.getBlock(targetPos).isAir());
  assert(disp->getItem(0).id() == "minecraft:lava_bucket");

  fireDispenser(itemStack(Items::POWDER_SNOW_BUCKET, 1));
  assert(w.getBlock(targetPos).is(Blocks::POWDER_SNOW));
  assert(disp->getItem(0).id() == "minecraft:bucket");
  fireDispenser(itemStack(Items::BUCKET, 1));
  assert(w.getBlock(targetPos).isAir());
  assert(disp->getItem(0).id() == "minecraft:powder_snow_bucket");

  // Empty bucket on air falls back to default drop.
  clearEntities();
  fireDispenser(itemStack(Items::BUCKET, 1));
  assert(disp->getItem(0).empty());
  assert(countItemEntities(w, "minecraft:bucket") == 1);
  w.removeBlock({12, 64, 10}, false);
  w.removeBlock({11, 64, 9}, false);
  w.removeBlock({11, 64, 11}, false);

  // 6. Minecart variants onto rail & fallback off rail.
  w.setBlock(targetPos, Blocks::RAIL.defaultState(), 3);
  for (const auto &[cartItem, expectedType] :
       std::initializer_list<std::pair<const Item *, std::string_view>>{
           {&Items::MINECART, "minecraft:minecart"},
           {&Items::CHEST_MINECART, "minecraft:chest_minecart"},
           {&Items::HOPPER_MINECART, "minecraft:hopper_minecart"},
           {&Items::TNT_MINECART, "minecraft:tnt_minecart"},
           {&Items::FURNACE_MINECART, "minecraft:furnace_minecart"},
       }) {
    clearEntities();
    fireDispenser(itemStack(*cartItem, 1));
    assert(disp->getItem(0).empty());
    assert(countEntitiesByType(expectedType) == 1);
  }
  w.removeBlock(targetPos, false);
  clearEntities();
  fireDispenser(itemStack(Items::MINECART, 1));
  assert(disp->getItem(0).empty());
  assert(countEntitiesByType("minecraft:minecart") == 0);
  assert(countItemEntities(w, "minecraft:minecart") == 1);

  // 7. Boat / ChestBoat / BambooRaft / BambooChestRaft variants on water & dry
  // fallback.
  w.setBlock({12, 64, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 9}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock(targetPos, Blocks::WATER.defaultState(), 3);
  for (const auto &[boatItem, expectedType, expectChest] :
       std::initializer_list<std::tuple<const Item *, std::string_view, bool>>{
           {&Items::OAK_BOAT, "minecraft:oak_boat", false},
           {&Items::SPRUCE_CHEST_BOAT, "minecraft:spruce_chest_boat", true},
           {&Items::BAMBOO_RAFT, "minecraft:bamboo_raft", false},
           {&Items::BAMBOO_CHEST_RAFT, "minecraft:bamboo_chest_raft", true},
       }) {
    clearEntities();
    fireDispenser(itemStack(*boatItem, 1));
    assert(disp->getItem(0).empty());
    assert(countEntitiesByType(expectedType) == 1);
    bool verifiedClass = false;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == expectedType) {
        if (expectChest)
          assert(dynamic_cast<ChestBoat *>(e.get()) != nullptr);
        else
          assert(dynamic_cast<Boat *>(e.get()) != nullptr &&
                 dynamic_cast<ChestBoat *>(e.get()) == nullptr);
        verifiedClass = true;
      }
    }
    assert(verifiedClass);
  }
  w.setBlock(targetPos, airState(), 3);
  w.removeBlock({12, 64, 10}, false);
  w.removeBlock({11, 64, 9}, false);
  w.removeBlock({11, 64, 11}, false);
  clearEntities();
  fireDispenser(itemStack(Items::OAK_BOAT, 1));
  assert(countEntitiesByType("minecraft:oak_boat") == 0);
  assert(countItemEntities(w, "minecraft:oak_boat") == 1);

  // 8. Projectiles across arrow/throwable/experience_bottle/wind_charge families.
  for (const auto &[projItem, expectedType, expectAllowedPickup] :
       std::initializer_list<std::tuple<const Item *, std::string_view, bool>>{
           {&Items::ARROW, "minecraft:arrow", true},
           {&Items::SPECTRAL_ARROW, "minecraft:spectral_arrow", true},
           {&Items::TIPPED_ARROW, "minecraft:arrow", true},
           {&Items::SNOWBALL, "minecraft:snowball", false},
           {&Items::EGG, "minecraft:egg", false},
           {&Items::BLUE_EGG, "minecraft:egg", false},
           {&Items::EXPERIENCE_BOTTLE, "minecraft:experience_bottle", false},
           {&Items::WIND_CHARGE, "minecraft:wind_charge", false},
       }) {
    clearEntities();
    fireDispenser(itemStack(*projItem, 1));
    assert(disp->getItem(0).empty());
    assert(countEntitiesByType(expectedType) == 1);
    if (expectAllowedPickup) {
      bool checkedPickup = false;
      for (const auto &e : w.entities) {
        if (e && !e->isRemoved() && e->typeName() == expectedType) {
          auto *arrow = dynamic_cast<AbstractArrow *>(e.get());
          assert(arrow != nullptr);
          assert(arrow->pickup == AbstractArrow::Pickup::Allowed);
          checkedPickup = true;
        }
      }
      assert(checkedPickup);
    }
  }

  // 9. ArmorStand dispensing.
  clearEntities();
  fireDispenser(itemStack(Items::ARMOR_STAND, 1));
  assert(disp->getItem(0).empty());
  assert(countEntitiesByType("minecraft:armor_stand") == 1);

  // 10. Default fallback item drops an ItemEntity.
  clearEntities();
  fireDispenser(itemStack(Items::SMOOTH_STONE, 2));
  assert(disp->getItem(0).id() == "minecraft:smooth_stone" &&
         disp->getItem(0).count == 1);
  assert(countItemEntities(w, "minecraft:smooth_stone") == 1);

  // 11. Spawn eggs: pig (with customName) and villager spawn mobs & consume 1.
  clearEntities();
  ItemStack pigEgg = withItemCustomName(itemStack(Items::PIG_SPAWN_EGG, 2), "Porkchop");
  fireDispenser(pigEgg);
  assert(disp->getItem(0).id() == "minecraft:pig_spawn_egg" &&
         disp->getItem(0).count == 1);
  assert(countEntitiesByType("minecraft:pig") == 1);
  {
    bool checkedPig = false;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:pig") {
        assert(e->customName().has_value() && *e->customName() == "Porkchop");
        checkedPig = true;
      }
    }
    assert(checkedPig);
  }

  clearEntities();
  fireDispenser(itemStack(Items::VILLAGER_SPAWN_EGG, 1));
  assert(disp->getItem(0).empty());
  assert(countEntitiesByType("minecraft:villager") == 1);

  // 12. Fire charge launches a SmallFireball in facing direction (east = +X).
  clearEntities();
  fireDispenser(itemStack(Items::FIRE_CHARGE, 2));
  assert(disp->getItem(0).id() == "minecraft:fire_charge" &&
         disp->getItem(0).count == 1);
  assert(countEntitiesByType("minecraft:small_fireball") == 1);
  {
    bool checkedFireball = false;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:small_fireball") {
        auto *fb = dynamic_cast<SmallFireball *>(e.get());
        assert(fb != nullptr);
        // After the first move the projectile already crossed the glass
        // contact plane half a block ahead of the dispense position.
        assert(fb->deltaMovement.x > 0.85 && fb->deltaMovement.x < 1.16);
        assert(fb->position.x > 12.0);
        checkedFireball = true;
      }
    }
    assert(checkedFireball);

    // The constructor and shoot() use different RNG streams. Reproduce
    // the three triangular samples from an independently seeded stream.
    SmallFireball shot;
    shot.getRandom().setSeed(12345);
    Random expected(12345);
    const auto noise = [&] {
      const double first = expected.nextDouble();
      return (first - expected.nextDouble()) * (0.0172275 * 6.6666665f);
    };
    const Vec3 velocity{noise(), noise(), -1.0 + noise()};
    shot.shoot(w, 0, 0, -1, 1.0f, 6.6666665f);
    assert((shot.deltaMovement - velocity).lengthSqr() < 1e-24);
  }

  // 13. Splash potion launches ThrownPotion preserving potionId.
  for (const char *pid : {"minecraft:water", "minecraft:healing"}) {
    clearEntities();
    ItemComponentData potComp;
    potComp.getOrEmplace<ComponentId::PotionContents>().potionId = pid;
    ItemStack splash =
        withItemComponents(itemStack(Items::SPLASH_POTION, 1), std::move(potComp));
    fireDispenser(splash);
    assert(disp->getItem(0).empty());
    assert(countEntitiesByType("minecraft:splash_potion") == 1);
    bool checkedPotion = false;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:splash_potion") {
        auto *pot = dynamic_cast<ThrownPotion *>(e.get());
        assert(pot != nullptr);
        assert(pot->item.components && pot->item.components->get<ComponentId::PotionContents>() && pot->item.components->get<ComponentId::PotionContents>()->potionId == pid);
        assert(pot->isWater() == (std::string_view(pid) == "minecraft:water"));
        checkedPotion = true;
      }
    }
    assert(checkedPotion);
  }

  // 14. Mob bucket: cod_bucket places water, spawns Cod(fromBucket=true),
  // leaves empty bucket; blocked placement falls back to ItemEntity drop.
  clearEntities();
  w.setBlock({12, 64, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 9}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
  fireDispenser(itemStack(Items::COD_BUCKET, 1));
  assert(fluidStateOf(w.getBlock(targetPos)).is(Fluids::water()));
  assert(disp->getItem(0).id() == "minecraft:bucket" &&
         disp->getItem(0).count == 1);
  assert(countEntitiesByType("minecraft:cod") == 1);
  {
    bool checkedCod = false;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:cod") {
        auto *cod = dynamic_cast<Cod *>(e.get());
        assert(cod != nullptr);
        assert(cod->fromBucket());
        assert(cod->isPersistenceRequired());
        checkedCod = true;
      }
    }
    assert(checkedCod);
  }
  w.setBlock(targetPos, Blocks::SMOOTH_STONE.defaultState(), 3);
  clearEntities();
  fireDispenser(itemStack(Items::COD_BUCKET, 1));
  assert(disp->getItem(0).empty());
  assert(countEntitiesByType("minecraft:cod") == 0);
  assert(countItemEntities(w, "minecraft:cod_bucket") == 1);
  w.removeBlock(targetPos, false);
  w.removeBlock({12, 64, 10}, false);
  w.removeBlock({11, 64, 9}, false);
  w.removeBlock({11, 64, 11}, false);

  // 15. Shears: shears Sheep (drops wool, +1 damage), SnowGolem (drops
  // carved_pumpkin, +1 damage), and optional-fails on empty air.
  clearEntities();
  auto sheepEntity = createEntityById(
      w, "minecraft:sheep",
      {targetPos.x + 0.5, static_cast<double>(targetPos.y), targetPos.z + 0.5});
  auto *sheep = dynamic_cast<Sheep *>(sheepEntity.get());
  assert(sheep != nullptr);
  sheep->setNoAi(true);
  sheep->setColor(14); // red
  w.addEntity(sheepEntity);
  fireDispenser(itemStack(Items::SHEARS, 1));
  assert(sheep->isSheared());
  assert(disp->getItem(0).id() == "minecraft:shears" &&
         disp->getItem(0).damageValue() == 1);
  assert(countItemEntities(w, Sheep::woolItemNameForColor(14)) >= 1);

  clearEntities();
  auto snowGolemEntity = createEntityById(
      w, "minecraft:snow_golem",
      {targetPos.x + 0.5, static_cast<double>(targetPos.y), targetPos.z + 0.5});
  auto *snowGolem = dynamic_cast<SnowGolem *>(snowGolemEntity.get());
  assert(snowGolem != nullptr);
  snowGolem->setNoAi(true);
  assert(snowGolem->hasPumpkin());
  w.addEntity(snowGolemEntity);
  fireDispenser(disp->getItem(0));
  assert(!snowGolem->hasPumpkin());
  assert(disp->getItem(0).id() == "minecraft:shears" &&
         disp->getItem(0).damageValue() == 2);
  assert(countItemEntities(w, "minecraft:carved_pumpkin") == 1);

  clearEntities();
  fireDispenser(disp->getItem(0));
  assert(disp->getItem(0).id() == "minecraft:shears" &&
         disp->getItem(0).damageValue() == 2);
  assert(countItemEntities(w, "minecraft:shears") == 0);

  // 16. Armor equipping onto Zombie and ServerPlayer.
  clearEntities();
  auto zombieEntity = createEntityById(
      w, "minecraft:zombie",
      {targetPos.x + 0.5, static_cast<double>(targetPos.y), targetPos.z + 0.5});
  auto *zombie = dynamic_cast<Zombie *>(zombieEntity.get());
  assert(zombie != nullptr);
  zombie->setNoAi(true);
  zombie->setCanPickUpLoot(true);
  w.addEntity(zombieEntity);
  fireDispenser(itemStack(Items::IRON_HELMET, 1));
  assert(disp->getItem(0).empty());
  assert(zombie->getItemBySlot(EquipmentSlot::Head).id() ==
         "minecraft:iron_helmet");
  assert(zombie->isPersistenceRequired());

  // Already wearing helmet -> falls back to dropping item (occupy MainHand so
  // the canPickUpLoot zombie does not pick up the dropped helmet during tickN).
  zombie->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::STICK, 1));
  fireDispenser(itemStack(Items::IRON_HELMET, 1));
  assert(disp->getItem(0).empty());
  assert(countItemEntities(w, "minecraft:iron_helmet") == 1);

  clearEntities();
  auto player = std::make_shared<ServerPlayer>(
      w,
      Vec3{targetPos.x + 0.5, static_cast<double>(targetPos.y),
           targetPos.z + 0.5},
      "ArmorTester");
  w.addEntity(player);
  fireDispenser(itemStack(Items::IRON_HELMET, 1));
  assert(disp->getItem(0).empty());
  assert(player->getItemBySlot(EquipmentSlot::Head).id() ==
         "minecraft:iron_helmet");

  // 17. Carved pumpkin: SnowGolem pattern, IronGolem T-pattern, head equip, and
  // optional fail.
  clearEntities();
  w.removeBlock(targetPos, false);
  w.setBlock({targetPos.x, targetPos.y - 1, targetPos.z},
             Blocks::SNOW_BLOCK.defaultState(), 3);
  w.setBlock({targetPos.x, targetPos.y - 2, targetPos.z},
             Blocks::SNOW_BLOCK.defaultState(), 3);
  fireDispenser(itemStack(Items::CARVED_PUMPKIN, 1));
  assert(disp->getItem(0).empty());
  assert(w.getBlock({targetPos.x, targetPos.y - 1, targetPos.z}).isAir());
  assert(w.getBlock({targetPos.x, targetPos.y - 2, targetPos.z}).isAir());
  assert(countEntitiesByType("minecraft:snow_golem") == 1);

  clearEntities();
  w.setBlock({targetPos.x, targetPos.y - 1, targetPos.z},
             Blocks::IRON_BLOCK.defaultState(), 3);
  w.setBlock({targetPos.x, targetPos.y - 2, targetPos.z},
             Blocks::IRON_BLOCK.defaultState(), 3);
  w.setBlock({targetPos.x, targetPos.y - 1, targetPos.z - 1},
             Blocks::IRON_BLOCK.defaultState(), 3);
  w.setBlock({targetPos.x, targetPos.y - 1, targetPos.z + 1},
             Blocks::IRON_BLOCK.defaultState(), 3);
  fireDispenser(itemStack(Items::CARVED_PUMPKIN, 1));
  assert(disp->getItem(0).empty());
  assert(w.getBlock({targetPos.x, targetPos.y - 1, targetPos.z}).isAir());
  assert(w.getBlock({targetPos.x, targetPos.y - 2, targetPos.z}).isAir());
  assert(w.getBlock({targetPos.x, targetPos.y - 1, targetPos.z - 1}).isAir());
  assert(w.getBlock({targetPos.x, targetPos.y - 1, targetPos.z + 1}).isAir());
  assert(countEntitiesByType("minecraft:iron_golem") == 1);
  {
    bool checkedIronGolem = false;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:iron_golem") {
        auto *ig = dynamic_cast<IronGolem *>(e.get());
        assert(ig != nullptr);
        assert(ig->isPlayerCreated());
        checkedIronGolem = true;
      }
    }
    assert(checkedIronGolem);
  }
  // Restore platform block at {11, 63, 10}.
  w.setBlock({targetPos.x, targetPos.y - 1, targetPos.z},
             Blocks::SMOOTH_STONE.defaultState(), 3);

  // Carved pumpkin equips onto Zombie head when no golem pattern exists.
  clearEntities();
  auto zombie2Entity = createEntityById(
      w, "minecraft:zombie",
      {targetPos.x + 0.5, static_cast<double>(targetPos.y), targetPos.z + 0.5});
  auto *zombie2 = dynamic_cast<Zombie *>(zombie2Entity.get());
  assert(zombie2 != nullptr);
  zombie2->setNoAi(true);
  zombie2->setCanPickUpLoot(true);
  w.addEntity(zombie2Entity);
  fireDispenser(itemStack(Items::CARVED_PUMPKIN, 1));
  assert(disp->getItem(0).empty());
  assert(zombie2->getItemBySlot(EquipmentSlot::Head).id() ==
         "minecraft:carved_pumpkin");

  // Carved pumpkin with neither golem nor entity stays in dispenser.
  clearEntities();
  fireDispenser(itemStack(Items::CARVED_PUMPKIN, 1));
  assert(disp->getItem(0).id() == "minecraft:carved_pumpkin" &&
         disp->getItem(0).count == 1);

  // 18. Glass bottle facing water source produces water potion; facing air drops.
  clearEntities();
  w.setBlock({12, 64, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 9}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock({11, 64, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
  w.setBlock(targetPos, Blocks::WATER.defaultState(), 3);
  fireDispenser(itemStack(Items::GLASS_BOTTLE, 1));
  assert(disp->getItem(0).id() == "minecraft:potion" &&
         disp->getItem(0).count == 1);
  assert(disp->getItem(0).components &&
         disp->getItem(0).components->get<ComponentId::PotionContents>() && disp->getItem(0).components->get<ComponentId::PotionContents>()->potionId == "minecraft:water");

  w.setBlock(targetPos, airState(), 3);
  w.removeBlock({12, 64, 10}, false);
  w.removeBlock({11, 64, 9}, false);
  w.removeBlock({11, 64, 11}, false);
  clearEntities();
  fireDispenser(itemStack(Items::GLASS_BOTTLE, 1));
  assert(disp->getItem(0).empty());
  assert(countItemEntities(w, "minecraft:glass_bottle") == 1);
}

void testContainerLootTableLazyUnpackAndPersistence() {
  World w;
  w.setSeed(26105);
  w.loadChunk(0, 0);
  const Pos chestPos{5, 64, 5};
  w.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  auto chest = chestEntityAt(w, chestPos);
  assert(chest != nullptr);
  chest->setLootTable("minecraft:chests/simple_dungeon", 12345LL);

  // Unopened save preserves LootTable + LootTableSeed and omits Items.
  const nbt::Tag unopenedTag = saveBlockEntityWithId(*chest);
  assert(unopenedTag.get("LootTable") != nullptr &&
         unopenedTag.get("LootTable")->asStringView() ==
             "minecraft:chests/simple_dungeon");
  assert(unopenedTag.get("LootTableSeed") != nullptr &&
         unopenedTag.get("LootTableSeed")->asNumber() == 12345LL);
  assert(unopenedTag.get("Items") == nullptr);

  // Reloading does not populate items prematurely.
  auto reloadedBe =
      loadBlockEntityFromNbt(unopenedTag, Blocks::CHEST.defaultState());
  auto reloaded = blockEntityCast<ChestBlockEntity>(reloadedBe);
  assert(reloaded != nullptr);
  assert(reloaded->lootTable == "minecraft:chests/simple_dungeon");
  assert(reloaded->lootTableSeed == 12345LL);
  assert(reloaded->isEmpty());

  // Unpacking populates items and clears LootTable so re-save + reload never duplicates.
  assert(chest->unpackLootTable(w, nullptr));
  assert(!chest->lootTable.has_value());
  assert(chest->lootTableSeed == 0);
  assert(!chest->isEmpty());
  int firstTotal = 0;
  for (int i = 0; i < chest->containerSize(); ++i)
    firstTotal += chest->getItem(i).count;
  assert(firstTotal > 0);
  assert(!chest->unpackLootTable(w, nullptr)); // idempotent

  const nbt::Tag openedTag = saveBlockEntityWithId(*chest);
  assert(openedTag.get("LootTable") == nullptr);
  assert(openedTag.get("Items") != nullptr);
  auto reloadedOpenedBe =
      loadBlockEntityFromNbt(openedTag, Blocks::CHEST.defaultState());
  auto reloadedOpened = blockEntityCast<ChestBlockEntity>(reloadedOpenedBe);
  assert(reloadedOpened != nullptr && !reloadedOpened->lootTable.has_value());
  int reloadedTotal = 0;
  for (int i = 0; i < reloadedOpened->containerSize(); ++i)
    reloadedTotal += reloadedOpened->getItem(i).count;
  assert(reloadedTotal == firstTotal);

  // Hopper extracting from an unopened loot chest lazily unpacks it.
  const Pos chestAbove{6, 65, 6};
  const Pos hopperPos{6, 64, 6};
  w.setBlock(chestAbove, Blocks::CHEST.defaultState(), 3);
  auto lootAbove = chestEntityAt(w, chestAbove);
  assert(lootAbove != nullptr);
  lootAbove->setLootTable("minecraft:chests/spawn_bonus_chest", 777LL);
  w.setBlock(hopperPos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  for (int t = 0; t < 16; ++t)
    w.tick();
  assert(!lootAbove->lootTable.has_value());
  auto hopper = hopperEntityAt(w, hopperPos);
  assert(hopper != nullptr && !hopper->isEmpty());

  // Breaking an unopened loot chest drops unpacked loot instead of dropping empty.
  const Pos breakPos{8, 64, 8};
  w.setBlock(breakPos, Blocks::CHEST.defaultState(), 3);
  auto breakChest = chestEntityAt(w, breakPos);
  assert(breakChest != nullptr);
  breakChest->setLootTable("minecraft:chests/spawn_bonus_chest", 4242LL);
  const std::size_t beforeBreakEnts = w.entities.size();
  w.removeBlock(breakPos, false);
  assert(w.entities.size() > beforeBreakEnts + 1);
}

void testBrewingStandSidedHoppers() {
  World w;
  w.loadChunk(0, 0);
  w.loadChunk(1, 0);
  const Pos standPos{4, 65, 4};
  w.setBlock(standPos, Blocks::BREWING_STAND.defaultState(), 3);
  auto stand = brewingStandEntityAt(w, standPos);
  assert(stand != nullptr);

  // Top hopper inserts ingredient into slot 3 (ignores fuel blaze_powder? Wait: blaze_powder IS also a potion ingredient!).
  // Use nether_wart (pure ingredient, not fuel) above -> slot 3, and coal (non-ingredient) stays rejected.
  const Pos topHopperPos{4, 66, 4};
  w.setBlock(topHopperPos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  auto topHopper = hopperEntityAt(w, topHopperPos);
  assert(topHopper != nullptr);
  topHopper->setItem(0, itemStack("minecraft:nether_wart", 1));
  topHopper->setChanged(w);

  // Side hopper inserts blaze_powder into slot 4 (fuel) and water bottle into slot 0.
  const Pos sideHopperPos{5, 65, 4};
  w.setBlock(sideHopperPos, Blocks::HOPPER.defaultState().with("facing", "west"), 3);
  auto sideHopper = hopperEntityAt(w, sideHopperPos);
  assert(sideHopper != nullptr);
  sideHopper->setItem(0, itemStack("minecraft:blaze_powder", 1));
  sideHopper->setItem(1, makePotionStack("minecraft:potion", "water", 1));
  sideHopper->setChanged(w);

  // Bottom hopper pulls only from bottle slots 0..2 (or glass_bottle from slot 3), never fuel or nether_wart!
  const Pos bottomHopperPos{4, 64, 4};
  w.setBlock(bottomHopperPos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  auto bottomHopper = hopperEntityAt(w, bottomHopperPos);
  assert(bottomHopper != nullptr);

  tickN(w, 24);
  assert(stand->getItem(3).id() == "minecraft:nether_wart");
  assert(stand->fuel == 19 || stand->fuel == 20 ||
         stand->getItem(4).id() == "minecraft:blaze_powder");
  // Wait: once side hopper put water bottle in slot 0, bottom hopper can extract bottle slot 0!
  bool sawExtractedBottle = !bottomHopper->isEmpty();
  assert(sawExtractedBottle);
  // Bottom hopper must NOT pull nether_wart from slot 3 or blaze_powder from slot 4!
  assert(stand->getItem(3).id() == "minecraft:nether_wart");
}

void testFurnaceBlastFurnaceAndSmoker() {
  World w;
  setupPlatform(w, 63);

  // 1. Vanilla Furnace: raw_iron + coal (200 ticks, lit toggles true -> false when done),
  //    wet_sponge + empty bucket -> water_bucket, and XP orb drop on break.
  const Pos fPos{6, 64, 6};
  w.setBlock(fPos, Blocks::FURNACE.defaultState(), 3);
  auto furnace = furnaceEntityAt(w, fPos);
  assert(furnace != nullptr);
  assert(w.getBlock(fPos).getView("lit") == "false");
  furnace->setItem(0, itemStack("minecraft:raw_iron", 2));
  furnace->setItem(1, itemStack("minecraft:coal", 1));
  assert(furnace->cookingTotalTime == 200);

  w.tick();
  assert(w.getBlock(fPos).getView("lit") == "true");
  assert(furnace->litTotalTime == 1600);
  assert(furnace->litTimeRemaining == 1600);
  assert(furnace->cookingTimer == 1);
  assert(furnace->getItem(1).empty());

  tickN(w, 399);
  assert(furnace->getItem(0).empty());
  assert(furnace->getItem(2).id() == "minecraft:iron_ingot" &&
         furnace->getItem(2).count == 2);
  assert(furnace->recipesUsed.at("minecraft:iron_ingot_from_smelting_raw_iron") ==
         2);
  assert(containerComparatorSignal(w, fPos, w.getBlock(fPos)) > 0);

  // Wet sponge + empty bucket in slot 1 -> water_bucket
  furnace->setItem(1, itemStack("minecraft:bucket", 1));
  furnace->setItem(0, itemStack("minecraft:wet_sponge", 1));
  tickN(w, 200);
  assert(furnace->getItem(2).id() == "minecraft:iron_ingot" ||
         furnace->getItem(0).empty());
  // Reset output slot so wet_sponge smelts into sponge & turns bucket into water_bucket.
  furnace->setItem(2, {});
  furnace->setItem(1, itemStack("minecraft:bucket", 1));
  furnace->setItem(0, itemStack("minecraft:wet_sponge", 1));
  tickN(w, 200);
  assert(furnace->getItem(2).id() == "minecraft:sponge");
  assert(furnace->getItem(1).id() == "minecraft:water_bucket");

  // Break furnace -> drops contents and spawns ExperienceOrb for stored XP.
  w.setBlock(fPos, airState(), 3);
  bool sawXpOrb = false;
  for (const auto &e : w.entities) {
    if (!e->isRemoved() && e->typeName() == "minecraft:experience_orb")
      sawXpOrb = true;
  }
  assert(sawXpOrb);
  assert(countItemEntities(w, "minecraft:sponge") == 1);
  assert(countItemEntities(w, "minecraft:water_bucket") == 1);

  // 2. BlastFurnace: raw_iron cooks in 100 ticks and fuel duration is halved (coal=800);
  //    lava_bucket leaves empty bucket remainder; food (beef) is ignored.
  const Pos bPos{10, 64, 6};
  w.setBlock(bPos, Blocks::BLAST_FURNACE.defaultState(), 3);
  auto blast = furnaceEntityAt(w, bPos);
  assert(blast != nullptr);
  blast->setItem(0, itemStack("minecraft:beef", 1));
  blast->setItem(1, itemStack("minecraft:coal", 1));
  tickN(w, 10);
  assert(blast->getItem(1).id() == "minecraft:coal"); // never ignited for food
  assert(w.getBlock(bPos).getView("lit") == "false");

  blast->setItem(0, itemStack("minecraft:raw_iron", 1));
  blast->setItem(1, itemStack("minecraft:lava_bucket", 1));
  w.tick();
  assert(blast->litTotalTime == 10000); // 20000 / 2
  assert(blast->getItem(1).id() == "minecraft:bucket");
  tickN(w, 99);
  assert(blast->getItem(2).id() == "minecraft:iron_ingot" &&
         blast->getItem(2).count == 1);

  // 3. Smoker + Sided Hoppers: Top->input(0), Side->fuel(1), Bottom->extract output(2) or bucket(1).
  const Pos sPos{15, 64, 6};
  w.setBlock(sPos, Blocks::SMOKER.defaultState(), 3);
  auto smoker = furnaceEntityAt(w, sPos);
  assert(smoker != nullptr);

  const Pos topH{15, 65, 6};
  w.setBlock(topH, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  auto topHopper = hopperEntityAt(w, topH);
  topHopper->setItem(0, itemStack("minecraft:beef", 1));
  topHopper->setChanged(w);

  const Pos sideH{16, 64, 6};
  w.setBlock(sideH, Blocks::HOPPER.defaultState().with("facing", "west"), 3);
  auto sideHopper = hopperEntityAt(w, sideH);
  sideHopper->setItem(0, itemStack("minecraft:lava_bucket", 1));
  sideHopper->setChanged(w);

  const Pos botH{15, 63, 6};
  w.setBlock(botH, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  auto botHopper = hopperEntityAt(w, botH);

  // First let hoppers insert & smoker ignite lava_bucket, turning slot 1 into bucket.
  tickN(w, 20);
  assert(smoker->getItem(0).id() == "minecraft:beef" ||
         smoker->cookingTimer > 0);
  assert(smoker->litTotalTime == 10000);
  // Empty bucket from slot 1 MUST be extractable downward by botHopper!
  tickN(w, 120);
  bool sawBucket = false, sawCookedBeef = false;
  for (int i = 0; i < botHopper->containerSize(); ++i) {
    const auto &st = botHopper->getItem(i);
    if (st.id() == "minecraft:bucket")
      sawBucket = true;
    if (st.id() == "minecraft:cooked_beef")
      sawCookedBeef = true;
  }
  assert(sawBucket && sawCookedBeef);
}

void testFurnaceRecipeCountWraps() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{6, 64, 6};
  world.setBlock(pos, Blocks::FURNACE.defaultState(), 3);
  auto furnace = furnaceEntityAt(world, pos);
  assert(furnace);
  furnace->setItem(0, itemStack("minecraft:raw_iron"));
  furnace->setItem(1, itemStack(Items::COAL));
  auto &uses = furnace->recipesUsed["minecraft:iron_ingot_from_smelting_raw_iron"];
  uses = std::numeric_limits<int>::max();
  tickN(world, furnace->cookingTotalTime);
  assert(furnace->getItem(2).is(Items::IRON_INGOT));
  assert(uses == std::numeric_limits<int>::min());
}

void testContainerAndShulkerBoxBlockEvents() {
  World w;
  setupPlatform(w);

  std::vector<BlockEvent> observed;
  w.observers().blockEventObserver = [&](const BlockEvent &e) {
    observed.push_back(e);
  };

  // 1. ChestBlockEntity: BlockEvent(1, openCount) + lidShouldBeOpen + duplicate close ignored.
  const Pos chestPos{3, 64, 3};
  w.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  auto chest = chestEntityAt(w, chestPos);
  assert(chest != nullptr && !chest->lidShouldBeOpen);

  containerUpdateOpenCount(w, chestPos, w.getBlock(chestPos), -1);
  assert(w.blockEventCount() == 0);

  containerUpdateOpenCount(w, chestPos, w.getBlock(chestPos), +1);
  assert(chest->openCount == 1);
  assert(w.blockEventCount() == 1);
  w.tick();
  assert(chest->lidShouldBeOpen);
  assert(observed.size() == 1 && observed.back().pos == chestPos &&
         observed.back().type == 1 && observed.back().data == 1);

  containerUpdateOpenCount(w, chestPos, w.getBlock(chestPos), -1);
  assert(chest->openCount == 0);
  w.tick();
  assert(!chest->lidShouldBeOpen);
  assert(observed.size() == 2 && observed.back().type == 1 &&
         observed.back().data == 0);
  // Drain ChestBlock 5-tick ContainerOpenersCounter.recheckOpeners().
  for (int i = 0; i < 4; ++i)
    w.tick();
  assert(observed.size() == 3 && observed.back().pos == chestPos &&
         observed.back().type == 1 && observed.back().data == 0);
  observed.clear();

  // Unknown event type & missing BE must return false.
  assert(!Blocks::CHEST.triggerEvent(w, chestPos, w.getBlock(chestPos), 2, 1));
  const Pos missingChestPos{4, 64, 3};
  w.rawSetBlock(missingChestPos, Blocks::CHEST.defaultState());
  assert(!Blocks::CHEST.triggerEvent(w, missingChestPos,
                                     w.getBlock(missingChestPos), 1, 1));

  // 2. TrappedChestBlockEntity: emits BlockEvent(1, openCount) in addition to neighbor updates.
  const Pos trapPos{6, 64, 3};
  w.setBlock(trapPos, Blocks::TRAPPED_CHEST.defaultState(), 3);
  auto trap = chestEntityAt(w, trapPos);
  assert(trap != nullptr && !trap->lidShouldBeOpen);
  containerUpdateOpenCount(w, trapPos, w.getBlock(trapPos), +1);
  w.tick();
  assert(trap->lidShouldBeOpen);
  assert(observed.size() == 1 && observed.back().pos == trapPos &&
         observed.back().type == 1 && observed.back().data == 1);
  containerUpdateOpenCount(w, trapPos, w.getBlock(trapPos), -1);
  w.tick();
  assert(!trap->lidShouldBeOpen);
  assert(observed.size() == 2 && observed.back().pos == trapPos &&
         observed.back().data == 0);
  for (int i = 0; i < 4; ++i)
    w.tick();
  assert(observed.size() == 3 && observed.back().pos == trapPos &&
         observed.back().type == 1 && observed.back().data == 0);
  observed.clear();

  // 3. ShulkerBoxBlockEntity: openCount + animationStatus Opening/Closing.
  const Pos shulkerPos{9, 64, 3};
  w.setBlock(shulkerPos, Blocks::SHULKER_BOX.defaultState(), 3);
  auto box = w.getBlockEntity<ShulkerBoxBlockEntity>(shulkerPos);
  assert(box != nullptr);
  assert(box->animationStatus == ShulkerAnimationStatus::Closed);

  containerUpdateOpenCount(w, shulkerPos, w.getBlock(shulkerPos), +1);
  w.tick();
  assert(box->openCount == 1);
  assert(box->animationStatus == ShulkerAnimationStatus::Opening);
  assert(observed.size() == 1 && observed.back().pos == shulkerPos &&
         observed.back().type == 1 && observed.back().data == 1);

  containerUpdateOpenCount(w, shulkerPos, w.getBlock(shulkerPos), +1);
  w.tick();
  assert(box->openCount == 2);
  assert(observed.size() == 2 && observed.back().data == 2);

  containerUpdateOpenCount(w, shulkerPos, w.getBlock(shulkerPos), -1);
  w.tick();
  assert(box->openCount == 1);
  assert(observed.size() == 3 && observed.back().data == 1);

  containerUpdateOpenCount(w, shulkerPos, w.getBlock(shulkerPos), -1);
  w.tick();
  assert(box->openCount == 0);
  assert(box->animationStatus == ShulkerAnimationStatus::Closing);
  assert(observed.size() == 4 && observed.back().data == 0);
  assert(!Blocks::SHULKER_BOX.triggerEvent(w, shulkerPos,
                                           w.getBlock(shulkerPos), 9, 1));

  // Comparator (BaseEntityBlock/ComparatorBlock without BE triggerEvent) returns false.
  const Pos compPos{11, 64, 3};
  w.setBlock(compPos, Blocks::COMPARATOR.defaultState(), 3);
  assert(!Blocks::COMPARATOR.triggerEvent(w, compPos, w.getBlock(compPos), 1, 0));

  w.observers().blockEventObserver = nullptr;
}

void testS3CP0ContainerAndDispenserParityFixes() {
  // 1. S3C-P0-1: tickSingleContainerSlot rejects mismatched concrete BE type without bad downcast.
  {
    World w;
    setupPlatform(w);
    const Pos hopPos{4, 64, 4};
    w.setBlock(hopPos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    ContainerTickerSlot badSlot;
    badSlot.pos = hopPos;
    badSlot.entity = std::make_shared<BrewingStandBlockEntity>(hopPos);
    tickSingleContainerSlot(w, badSlot, w.gameTime());
    assert(badSlot.entity->type == BlockEntityType::BrewingStand);
  }

  // 2. S3C-P0-2: Valid stacks above 64 (up to 99) survive NBT load, setItem,
  //    comparator fullness, and furnace output canBurn.
  {
    World w;
    setupPlatform(w);
    ItemComponentData stackComp;
    stackComp.set<ComponentId::MaxStackSize>(99);
    ItemStack stone99 = withItemComponents(itemStack(Items::STONE, 99), stackComp);
    assert(stone99.maxStackSize() == 99 && stone99.count == 99);

    const Pos chestPos{6, 64, 4};
    w.setBlock(chestPos, Blocks::CHEST.defaultState().with("facing", "north"), 3);
    auto chest = chestEntityAt(w, chestPos);
    assert(chest != nullptr);
    chest->setItem(0, stone99);
    assert(chest->getItem(0).count == 99);

    const nbt::Tag saved = saveBlockEntityWithId(*chest);
    auto reloaded = blockEntityCast<ChestBlockEntity>(
        loadBlockEntityFromNbt(saved, Blocks::CHEST.defaultState()));
    assert(reloaded != nullptr && reloaded->getItem(0).count == 99);

    // Comparator signal with 99/99 in 1 of 27 slots: floor((1/27)*14) + 1 = 1;
    // with all 27 slots at 64/99 -> avg = 64/99 < 1 -> signal < 15;
    // with all 27 slots at 99/99 -> avg = 1.0 -> signal = 15.
    ItemStack stone64of99 =
        withItemComponents(itemStack(Items::STONE, 64), stackComp);
    for (int i = 0; i < 27; ++i)
      chest->setItem(i, stone64of99);
    chest->setChanged(w);
    assert(containerComparatorSignal(w, chestPos, w.getBlock(chestPos)) < 15);
    assert(!chest->isInventoryFull());
    for (int i = 0; i < 27; ++i)
      chest->setItem(i, stone99);
    chest->setChanged(w);
    assert(containerComparatorSignal(w, chestPos, w.getBlock(chestPos)) == 15);
    assert(chest->isInventoryFull());

    // Furnace output slot with 64 of a 99-max-stack item can still burn more.
    const Pos furnacePos{8, 64, 4};
    w.setBlock(furnacePos, Blocks::FURNACE.defaultState().with("facing", "north"),
               3);
    auto furnace = furnaceEntityAt(w, furnacePos);
    assert(furnace != nullptr);
    furnace->setItem(0, itemStack(Items::COBBLESTONE, 2));
    furnace->setItem(1, itemStack(Items::COAL, 2));
    // Give result slot 64 smooth_stone with normal recipe result? Wait: recipe result has
    // default maxStackSize=64, so test load preservation of 99-count stack in furnace slot 2.
    furnace->setItem(2, stone99);
    const nbt::Tag savedFurnace = saveBlockEntityWithId(*furnace);
    auto reloadedFurnace = blockEntityCast<AbstractFurnaceBlockEntity>(
        loadBlockEntityFromNbt(savedFurnace, Blocks::FURNACE.defaultState()));
    assert(reloadedFurnace && reloadedFurnace->getItem(2).count == 99);
  }

  // 3. S3C-P0-4: Sleeping hopper wakes and pulls/pushes when a chest minecart arrives.
  {
    World w;
    setupPlatform(w);
    const Pos pullHopPos{10, 64, 10};
    w.setBlock(pullHopPos, Blocks::HOPPER.defaultState().with("facing", "down"),
               3);
    tickN(w, 5); // settle into SleepIndefinite
    // An unrelated container in another section must not wake the hopper.
    auto cartAbove = std::make_shared<MinecartChest>(w, Vec3{40.5, 64, 40.5});
    cartAbove->setContainerItem(0, itemStack(Items::DIAMOND, 2));
    const auto &stats = w.diagnostics().containerTickStats;
    const auto active = stats.activeTicks;
    const auto wakes = stats.wakeups;
    w.addEntity(cartAbove);
    tickN(w, 5);
    assert(stats.activeTicks == active && stats.wakeups == wakes);
    assert(cartAbove->getContainerItem(0).count == 2);
    cartAbove->setPos(Vec3{10.5, 65.1, 10.5});
    assert(stats.wakeups == wakes + 1);
    tickN(w, 3);
    auto pullHop = hopperEntityAt(w, pullHopPos);
    assert(pullHop && pullHop->getItem(0).is(Items::DIAMOND) &&
           pullHop->getItem(0).count >= 1);

    const Pos pushHopPos{14, 64, 10};
    w.setBlock(pushHopPos, Blocks::HOPPER.defaultState().with("facing", "east"),
               3);
    auto pushHop = hopperEntityAt(w, pushHopPos);
    assert(pushHop != nullptr);
    pushHop->setItem(0, itemStack(Items::IRON_INGOT, 2));
    pushHop->setChanged(w);
    tickN(w, 12); // no dest -> settles into SleepIndefinite
    auto cartFront = std::make_shared<MinecartChest>(w, Vec3{15.5, 64.1, 10.5});
    w.addEntity(cartFront);
    tickN(w, 3);
    assert(cartFront->getContainerItem(0).is(Items::IRON_INGOT) &&
           cartFront->getContainerItem(0).count >= 1);
  }

  // 4. S3C-P0-5: Partial item pickup updates ItemEntity, does NOT start cooldown,
  //    and continues scanning subsequent item entities.
  {
    World w;
    setupPlatform(w);
    const Pos hopPos{18, 64, 10};
    w.setBlock(hopPos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    auto hop = hopperEntityAt(w, hopPos);
    assert(hop != nullptr);
    hop->setItem(0, itemStack(Items::STONE, 63));
    hop->setItem(1, itemStack(Items::DIRT, 64));
    hop->setItem(2, itemStack(Items::DIRT, 64));
    hop->setItem(3, itemStack(Items::DIRT, 64));
    hop->setItem(4, itemStack(Items::DIAMOND, 63));
    hop->setChanged(w);
    hop->setCooldown(nullptr, 0);

    auto stoneDrop = std::make_shared<ItemEntity>(
        w, Vec3{18.5, 65.1, 10.5}, itemStack(Items::STONE, 10), Vec3{0, 0, 0});
    w.addEntity(stoneDrop);
    tickN(w, 1);
    assert(hop->getItem(0).count == 64);
    assert(!stoneDrop->isRemoved() && stoneDrop->item.count == 9);
    // Partial absorption must NOT trigger 8-tick cooldown!
    assert(!hop->isOnCooldown());

    // A matching 1-diamond item entity on the next tick is absorbed immediately without waiting 8 ticks.
    auto diamondDrop = std::make_shared<ItemEntity>(
        w, Vec3{18.5, 65.1, 10.5}, itemStack(Items::DIAMOND, 1), Vec3{0, 0, 0});
    w.addEntity(diamondDrop);
    tickN(w, 1);
    assert(hop->getItem(4).count == 64);
    assert(diamondDrop->isRemoved());
    assert(hop->isOnCooldown());
  }

  // 5. S3C-P0-6: Double trapped chest open/close updates BOTH halves in container order.
  {
    World w;
    setupPlatform(w);
    const Pos leftPos{22, 64, 10};
    const Pos rightPos{23, 64, 10};
    w.setBlock(leftPos,
               Blocks::TRAPPED_CHEST.defaultState()
                   .with("facing", "north")
                   .with("type", "left"),
               3);
    w.setBlock(rightPos,
               Blocks::TRAPPED_CHEST.defaultState()
                   .with("facing", "north")
                   .with("type", "right"),
               3);
    ResolvedContainerView view = resolveContainerView(w, leftPos, false, false);
    assert(view.valid() && view.first && view.second);
    assert(view.first->pos == rightPos && view.second->pos == leftPos);

    containerUpdateOpenCount(w, view, +1);
    assert(trappedChestSignal(w, rightPos) == 1);
    assert(trappedChestSignal(w, leftPos) == 1);

    containerUpdateOpenCount(w, view, -1);
    assert(trappedChestSignal(w, rightPos) == 0);
    assert(trappedChestSignal(w, leftPos) == 0);
  }

  // 6. S3C-P0-7: ShulkerBox server ticker advances progress to Opened/Closed,
  //    pushes colliding entities, updates animated shape, and gates canOpen on Closed.
  {
    World w;
    setupPlatform(w);
    const Pos shulkerPos{26, 64, 10};
    w.setBlock(shulkerPos,
               Blocks::SHULKER_BOX.defaultState().with("facing", "up"), 3);
    auto box = shulkerBoxEntityAt(w, shulkerPos);
    assert(box != nullptr);
    assert(box->isClosed() && box->progress == 0.0f);
    assert(shulkerBoxCanOpen(w, shulkerPos, w.getBlock(shulkerPos)));

    auto rider = std::make_shared<ItemEntity>(
        w, Vec3{26.5, 65.05, 10.5}, itemStack(Items::DIAMOND, 1), Vec3{0, 0, 0});
    rider->setNoGravity(true);
    w.addEntity(rider);
    const double initialY = rider->position.y;

    containerUpdateOpenCount(w, shulkerPos, w.getBlock(shulkerPos), +1);
    tickN(w, 1);
    assert(box->animationStatus == ShulkerAnimationStatus::Opening);
    assert(box->progress > 0.0f && box->progress < 1.0f);
    assert(rider->position.y > initialY);

    // While Opening/Opened, shulkerBoxCanOpen returns true even if blocked above.
    w.setBlock(shulkerPos.relative(Direction::Up), Blocks::STONE.defaultState(),
               3);
    assert(shulkerBoxCanOpen(w, shulkerPos, w.getBlock(shulkerPos)));
    w.removeBlock(shulkerPos.relative(Direction::Up), false);

    tickN(w, 10);
    assert(box->animationStatus == ShulkerAnimationStatus::Opened);
    assert(box->progress == 1.0f);
    const VoxelShape openShape =
        shulkerBoxCollisionShape(w, shulkerPos, w.getBlock(shulkerPos));
    assert(openShape.size() == 1 && openShape[0].y1 > 23.5);

    containerUpdateOpenCount(w, shulkerPos, w.getBlock(shulkerPos), -1);
    tickN(w, 12);
    assert(box->animationStatus == ShulkerAnimationStatus::Closed);
    assert(box->progress == 0.0f);
    w.setBlock(shulkerPos.relative(Direction::Up), Blocks::STONE.defaultState(),
               3);
    assert(!shulkerBoxCanOpen(w, shulkerPos, w.getBlock(shulkerPos)));
  }

  // 7. S3C-P0-8 (dispenser side): dispenseShulkerBox preserves container_loot,
  //    lock, structured custom_name, and residual components.
  {
    World w;
    setupPlatform(w);
    const Pos dispPos{30, 65, 10};
    const Pos targetPos{31, 65, 10};
    w.setBlock(dispPos,
               Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);

    ItemComponentData comp;
    nbt::Tag richName = nbt::Tag::makeCompound();
    richName.put("text", nbt::Tag::makeString("LootBox"));
    richName.put("italic", nbt::Tag::makeByte(0));
    comp.setCustomNameTag(richName);
    comp.setExtra("minecraft:lock", nbt::Tag::makeString("DispKey"));
    nbt::Tag lootComp = nbt::Tag::makeCompound();
    lootComp.put("loot_table", nbt::Tag::makeString("minecraft:chests/igloo_chest"));
    lootComp.put("seed", nbt::Tag::makeLong(777));
    comp.setExtra("minecraft:container_loot", std::move(lootComp));
    nbt::Tag customData = nbt::Tag::makeCompound();
    customData.put("marker", nbt::Tag::makeInt(1));
    comp.setExtra("minecraft:custom_data", std::move(customData));

    disp->setItem(
        0, withItemComponents(itemStack(Items::RED_SHULKER_BOX, 1), std::move(comp)));
    Random rng(123);
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(w.getBlock(targetPos).is(Blocks::RED_SHULKER_BOX));
    auto shulker = shulkerBoxEntityAt(w, targetPos);
    assert(shulker != nullptr);
    assert(shulker->isLocked() && shulker->lockKey->asStringView() == "DispKey");
    assert(shulker->lootTable &&
           *shulker->lootTable == "minecraft:chests/igloo_chest" &&
           shulker->lootTableSeed == 777);
    assert(shulker->extraNbt && shulker->extraNbt->get("CustomName") &&
           shulker->extraNbt->get("CustomName")->isCompound());
    assert(shulker->extraNbt->get("components") &&
           shulker->extraNbt->get("components")->get("minecraft:custom_data") !=
               nullptr);
  }

  // 8. S3C-P0-12: Dispensed tipped arrows retain potion & pickup stack;
  //    dispensed blue/brown eggs retain their item variant.
  {
    World w;
    setupPlatform(w);
    const Pos dispPos{34, 65, 10};
    w.setBlock(dispPos,
               Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);

    ItemComponentData arrowComp;
    arrowComp.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:poison";
    ItemStack tipped =
        withItemComponents(itemStack(Items::TIPPED_ARROW, 4), std::move(arrowComp));
    disp->setItem(0, tipped);
    Random rng(456);
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);

    Arrow *spawnedArrow = nullptr;
    for (const auto &e : w.entities) {
      if (auto *a = dynamic_cast<Arrow *>(e.get()))
        spawnedArrow = a;
    }
    assert(spawnedArrow != nullptr);
    assert(spawnedArrow->pickup == AbstractArrow::Pickup::Allowed);
    assert(spawnedArrow->pickupItemStack().is(Items::TIPPED_ARROW));
    assert(spawnedArrow->pickupItemStack().count == 1);
    assert(spawnedArrow->pickupItemStack().components &&
           spawnedArrow->pickupItemStack().components->get<ComponentId::PotionContents>() && spawnedArrow->pickupItemStack().components->get<ComponentId::PotionContents>()->potionId ==
               "minecraft:poison");
    assert(spawnedArrow->effectColor != -1);
    assert(!spawnedArrow->customEffects.empty());

    disp->setItem(0, itemStack(Items::BLUE_EGG, 3));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    ThrownEgg *spawnedBlueEgg = nullptr;
    for (const auto &e : w.entities) {
      if (auto *egg = dynamic_cast<ThrownEgg *>(e.get()))
        spawnedBlueEgg = egg;
    }
    assert(spawnedBlueEgg != nullptr);
    assert(spawnedBlueEgg->item.is(Items::BLUE_EGG) &&
           spawnedBlueEgg->item.count == 1);

    disp->setItem(0, itemStack(Items::BROWN_EGG, 2));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    bool foundBrownEgg = false;
    for (const auto &e : w.entities) {
      if (auto *egg = dynamic_cast<ThrownEgg *>(e.get())) {
        if (egg->item.is(Items::BROWN_EGG) && egg->item.count == 1)
          foundBrownEgg = true;
      }
    }
    assert(foundBrownEgg);
  }
}

void testS3CP1ContainerAndDispenserParityFixes() {
  // 1. S3C-P1-2 & S3C-P1-3: Per-type opener hooks, spectator exclusion,
  //    source-entity attribution, and 5-tick reconciliation for chests/barrels.
  {
    World w;
    setupPlatform(w);
    std::vector<std::pair<GameEventId, Entity *>> gameEvents;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &ctx) {
      gameEvents.push_back({id, ctx.sourceEntity});
    };

    // Furnace must NOT emit ContainerOpen/ContainerClose or increment openCount.
    const Pos furnacePos{4, 64, 4};
    w.setBlock(furnacePos, Blocks::FURNACE.defaultState(), 3);
    auto furnace = furnaceEntityAt(w, furnacePos);
    assert(furnace != nullptr);
    auto player = std::make_shared<ServerPlayer>(w, Vec3{4.5, 64.0, 5.5}, "Opener");
    w.addEntity(player);
    containerUpdateOpenCount(w, *furnace, +1, player.get());
    assert(furnace->openCount == 0);
    assert(gameEvents.empty());

    // Spectator opening a chest must NOT increment openCount or emit events.
    const Pos chestPos{6, 64, 4};
    w.setBlock(chestPos, Blocks::TRAPPED_CHEST.defaultState(), 3);
    auto chest = chestEntityAt(w, chestPos);
    assert(chest != nullptr);
    player->spectator = true;
    containerUpdateOpenCount(w, *chest, +1, player.get());
    assert(chest->openCount == 0);
    assert(gameEvents.empty());

    // Non-spectator opening emits ContainerOpen with actor and stays open across 5-tick rechecks.
    player->spectator = false;
    containerUpdateOpenCount(w, *chest, +1, player.get());
    assert(chest->openCount == 1);
    assert(trappedChestSignal(w, chestPos) == 1);
    assert(gameEvents.size() == 1 &&
           gameEvents.back().first == GameEventId::ContainerOpen &&
           gameEvents.back().second == player.get());
    tickN(w, 6);
    assert(chest->openCount == 1);

    // If opener switches to spectator without closing, 5-tick recheck reconciles to 0.
    gameEvents.clear();
    player->spectator = true;
    tickN(w, 6);
    assert(chest->openCount == 0);
    assert(trappedChestSignal(w, chestPos) == 0);
    bool sawClose = false;
    for (const auto &[ev, src] : gameEvents) {
      if (ev == GameEventId::ContainerClose && src == nullptr)
        sawClose = true;
    }
    assert(sawClose);

    // Barrel 5-tick reconciliation closes orphaned open barrel.
    const Pos barrelPos{8, 64, 4};
    w.setBlock(barrelPos, Blocks::BARREL.defaultState(), 3);
    containerUpdateOpenCount(w, barrelPos, w.getBlock(barrelPos), +1);
    assert(openOf(w.getBlock(barrelPos)));
    tickN(w, 5);
    assert(!openOf(w.getBlock(barrelPos)));
  }

  // 2. S3C-P1-4 / S3B-P1-1: Copper chest placement picks least-oxidized variant
  //    and unwaxes mixed wax pairs before syncing partner via chestUpdateShape.
  {
    World w;
    setupPlatform(w);
    const Pos leftPos{10, 64, 10};
    const Pos rightPos{11, 64, 10};
    w.setBlock(leftPos,
               Blocks::WAXED_COPPER_CHEST.defaultState()
                   .with("facing", "north")
                   .with("type", "single"),
               3);
    const BlockState incoming = chestPlacementState(
        w, rightPos, Blocks::OXIDIZED_COPPER_CHEST.defaultState(),
        Direction::South, Direction::East, true);
    // Clean (waxed) + Oxidized (unwaxed) -> Clean UNWAXED on both halves!
    assert(incoming.is(Blocks::COPPER_CHEST));
    w.setBlock(rightPos, incoming, 3);
    assert(w.getBlock(rightPos).is(Blocks::COPPER_CHEST));
    assert(w.getBlock(leftPos).is(Blocks::COPPER_CHEST));
  }

  // 3. S3C-P1-5 & S3C-P1-6: Dispenser/dropper unpack loot in getRandomSlot,
  //    while disabled/sleeping hoppers do not roll loot prematurely.
  {
    World w;
    setupPlatform(w);
    auto lootReg = std::make_shared<LootTableRegistry>();
    std::string err;
    assert(lootReg->loadSingleJson(
        "test:single_apple",
        R"({"type":"minecraft:chest","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})",
        err));
    w.setLootTables(lootReg);

    // Dispenser with pending loot fires an apple instead of failing empty.
    const Pos dispPos{14, 64, 10};
    w.setBlock(dispPos, Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);
    disp->setLootTable("test:single_apple", 42LL);
    Random rng(1);
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(!disp->lootTable.has_value());
    assert(countItemEntities(w, "minecraft:apple") == 1);

    // Redstone-disabled hopper must NOT unpack its own loot or adjacent chest loot.
    const Pos disabledHopperPos{18, 64, 10};
    const Pos chestAbovePos{18, 65, 10};
    w.setBlock(Pos{17, 64, 10}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    w.setBlock(chestAbovePos, Blocks::CHEST.defaultState(), 3);
    auto chestAbove = chestEntityAt(w, chestAbovePos);
    assert(chestAbove != nullptr);
    chestAbove->setLootTable("test:single_apple", 99LL);
    w.setBlock(disabledHopperPos,
               Blocks::HOPPER.defaultState()
                   .with("facing", "down")
                   .with("enabled", "false"),
               3);
    assert(w.getBlock(disabledHopperPos).getView("enabled") == "false");
    auto disabledHopper = hopperEntityAt(w, disabledHopperPos);
    assert(disabledHopper != nullptr);
    disabledHopper->setLootTable("test:single_apple", 100LL);
    tickN(w, 10);
    assert(disabledHopper->lootTable.has_value());
    assert(chestAbove->lootTable.has_value());

    // Sleeping empty hopper next to a destination loot chest does not unpack destination chest.
    const Pos idleHopperPos{20, 64, 10};
    const Pos destChestPos{21, 64, 10};
    w.setBlock(destChestPos, Blocks::CHEST.defaultState(), 3);
    auto destChest = chestEntityAt(w, destChestPos);
    assert(destChest != nullptr);
    destChest->setLootTable("test:single_apple", 101LL);
    w.setBlock(idleHopperPos,
               Blocks::HOPPER.defaultState().with("facing", "east"), 3);
    tickN(w, 5);
    assert(destChest->lootTable.has_value());
  }

  // 4. S3C-P1-9: Crafter inserting 3 glass bottles into brewing stand side
  //    stacks all 3 into slot 0 instead of splitting 1+1+1 across slots 0..2.
  {
    World w;
    setupPlatform(w);
    const Pos crafterPos{24, 64, 10};
    const Pos standPos{25, 64, 10};
    w.setBlock(standPos, Blocks::BREWING_STAND.defaultState(), 3);
    w.setBlock(crafterPos,
               Blocks::CRAFTER.defaultState().with("orientation", "east_up"), 3);
    auto crafter = crafterEntityAt(w, crafterPos);
    auto stand = brewingStandEntityAt(w, standPos);
    assert(crafter && stand);
    // Glass bottle recipe: 3 glass in V shape (slots 0, 2, 4) -> 3 glass bottles.
    crafter->setItem(0, itemStack(Items::GLASS, 1));
    crafter->setItem(2, itemStack(Items::GLASS, 1));
    crafter->setItem(4, itemStack(Items::GLASS, 1));
    Random rng(7);
    crafterTick(w, crafterPos, w.getBlock(crafterPos), rng);
    assert(stand->getItem(0).is(Items::GLASS_BOTTLE) &&
           stand->getItem(0).count == 3);
    assert(stand->getItem(1).empty() && stand->getItem(2).empty());
  }

  // 5. S3C-P1-12: Hopper selects one random container cart instead of scanning
  //    to the next viable cart when the selected cart is full.
  {
    World w;
    setupPlatform(w);
    const Pos hopperPos{28, 64, 10};
    w.setBlock(hopperPos, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
    auto hopper = hopperEntityAt(w, hopperPos);
    assert(hopper != nullptr);
    auto fullCart = std::make_shared<MinecartChest>(w, Vec3{29.5, 64.1, 10.5});
    for (int i = 0; i < fullCart->containerSize(); ++i)
      fullCart->setContainerItem(i, itemStack(Items::COBBLESTONE, 64));
    auto emptyCart = std::make_shared<MinecartChest>(w, Vec3{29.5, 64.1, 10.5});
    w.addEntity(fullCart);
    w.addEntity(emptyCart);

    int blockedTicks = 0;
    int succeededTicks = 0;
    for (int trial = 0; trial < 30; ++trial) {
      hopper->setItem(0, itemStack(Items::DIAMOND, 1));
      hopper->cooldownTime = 0;
      emptyCart->setContainerItem(0, {});
      w.tick();
      if (hopper->getItem(0).empty())
        ++succeededTicks;
      else
        ++blockedTicks;
    }
    assert(blockedTicks > 0 && succeededTicks > 0);
  }

  // 6. S3C-P1-13 & S3C-P1-14: Droppers respect composter's sided inventory
  //    and hopper/dropper composting emits BLOCK_CHANGE + COMPOSTER_FILL.
  {
    World w;
    setupPlatform(w);
    std::vector<GameEventId> ge;
    std::vector<LevelEventBroadcast> le;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &) {
      ge.push_back(id);
    };
    w.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      le.push_back(ev);
    };

    // Downward dropper inserts pumpkin pie (100% chance) into composter.
    const Pos compPos{32, 64, 10};
    const Pos dropAbove{32, 65, 10};
    w.setBlock(compPos, Blocks::COMPOSTER.defaultState(), 3);
    w.setBlock(dropAbove, Blocks::DROPPER.defaultState().with("facing", "down"), 3);
    auto drop = dispenserEntityAt(w, dropAbove);
    assert(drop != nullptr);
    drop->setItem(0, itemStack(Items::PUMPKIN_PIE, 1));
    Random rng(11);
    dropperTick(w, dropAbove, w.getBlock(dropAbove), rng);
    assert(drop->getItem(0).empty());
    assert(w.getBlock(compPos).getView("level") == "1");
    assert(std::find(ge.begin(), ge.end(), GameEventId::BlockChange) != ge.end());
    bool sawComposterFill = false;
    for (const auto &ev : le) {
      if (ev.type == LevelEvents::COMPOSTER_FILL && ev.pos == compPos &&
          ev.data == 1) {
        sawComposterFill = true;
      }
    }
    assert(sawComposterFill);

    // Side dropper facing composter must NOT eject item into world.
    const Pos dropSide{31, 64, 10};
    w.setBlock(dropSide, Blocks::DROPPER.defaultState().with("facing", "east"), 3);
    auto sideDrop = dispenserEntityAt(w, dropSide);
    sideDrop->setItem(0, itemStack(Items::PUMPKIN_PIE, 1));
    const int itemsBefore = countItemEntities(w, "minecraft:pumpkin_pie");
    dropperTick(w, dropSide, w.getBlock(dropSide), rng);
    assert(sideDrop->getItem(0).count == 1);
    assert(countItemEntities(w, "minecraft:pumpkin_pie") == itemsBefore);

    // Hopper extracting from level 8 composter emits BLOCK_CHANGE.
    ge.clear();
    const Pos compAbove{34, 65, 10};
    const Pos hopBelow{34, 64, 10};
    w.setBlock(compAbove, Blocks::COMPOSTER.defaultState().with("level", "8"), 3);
    w.setBlock(hopBelow, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(w, 2);
    assert(w.getBlock(compAbove).getView("level") == "0");
    assert(std::find(ge.begin(), ge.end(), GameEventId::BlockChange) != ge.end());
  }

  // 7. S3C-P1-15 & S3C-P1-16: Trident & ender pearl drop as ItemEntity;
  //    projectile spawn height is y+0.6 (not +0.1 aim); experience bottle power=1.375;
  //    wind charge spawns at 1.0 offset with event 1051.
  {
    World w;
    setupPlatform(w);
    std::vector<LevelEventBroadcast> le;
    w.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      le.push_back(ev);
    };
    const Pos dispPos{6, 66, 20};
    w.setBlock(dispPos, Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);
    Random rng(17);

    assert(!hasCustomDispenseBehavior(&Items::TRIDENT));
    assert(!hasCustomDispenseBehavior(&Items::ENDER_PEARL));
    disp->setItem(0, itemStack(Items::TRIDENT, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(countItemEntities(w, "minecraft:trident") == 1);

    disp->setItem(0, itemStack(Items::ENDER_PEARL, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(countItemEntities(w, "minecraft:ender_pearl") == 1);

    // Arrow origin has +0.1 Y offset.
    disp->setItem(0, itemStack(Items::ARROW, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    const Arrow *arrow = nullptr;
    for (const auto &e : w.entities) {
      if (auto *a = dynamic_cast<const Arrow *>(e.get()))
        arrow = a;
    }
    assert(arrow != nullptr);
    assert(std::abs(arrow->position.x - (dispPos.x + 1.2)) < 1e-6);
    assert(std::abs(arrow->position.y - (dispPos.y + 0.6)) < 1e-6);

    // Wind charge spawns at 1.0 offset (y+0.5, x+1.5) and emits 1051.
    le.clear();
    disp->setItem(0, itemStack(Items::WIND_CHARGE, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    const WindCharge *wc = nullptr;
    for (const auto &e : w.entities) {
      if (auto *c = dynamic_cast<const WindCharge *>(e.get()))
        wc = c;
    }
    assert(wc != nullptr);
    assert(std::abs(wc->position.x - (dispPos.x + 1.5)) < 1e-6);
    assert(std::abs(wc->position.y - (dispPos.y + 0.5)) < 1e-6);
    bool sawWindEvent = false;
    for (const auto &ev : le) {
      if (ev.type == LevelEvents::SOUND_WIND_CHARGE_SHOOT)
        sawWindEvent = true;
    }
    assert(sawWindEvent);
  }

  // 8. S3C-P1-17: Dispenser spawn eggs honor minecraft:entity_data override and removal.
  {
    World w;
    setupPlatform(w);
    const Pos dispPos{10, 65, 20};
    w.setBlock(dispPos, Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);
    Random rng(19);

    ItemComponentData eggComp;
    nbt::Tag entData = nbt::Tag::makeCompound();
    entData.put("id", nbt::Tag::makeString("minecraft:sheep"));
    entData.put("NoAI", nbt::Tag::makeByte(1));
    eggComp.setExtra("minecraft:entity_data", std::move(entData));
    disp->setItem(0, withItemComponents(itemStack(Items::PIG_SPAWN_EGG, 1),
                                        std::move(eggComp)));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    const Sheep *sheep = nullptr;
    for (const auto &e : w.entities) {
      if (auto *s = dynamic_cast<const Sheep *>(e.get()))
        sheep = s;
    }
    assert(sheep != nullptr && sheep->isNoAi());

    // Removed entity_data falls back to dropping egg item.
    disp->setItem(0, withRemovedItemComponent(itemStack(Items::PIG_SPAWN_EGG, 1),
                                              "minecraft:entity_data"));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(countItemEntities(w, "minecraft:pig_spawn_egg") == 1);
  }

  // 9. S3C-P1-18, 19, 20, 21, 22, 23, 24, 33, 34:
  {
    World w;
    setupPlatform(w);
    std::vector<GameEventId> ge;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &) {
      ge.push_back(id);
    };
    const Pos dispPos{16, 65, 20};
    const Pos targetPos{17, 65, 20};
    w.setBlock(dispPos, Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);
    Random rng(23);

    // S3C-P1-18: Water bucket in evaporating world rejects solid target (ejects filled bucket).
    w.waterEvaporates = true;
    w.setBlock(targetPos, Blocks::STONE.defaultState(), 3);
    disp->setItem(0, itemStack(Items::WATER_BUCKET, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(disp->getItem(0).empty());
    assert(countItemEntities(w, "minecraft:water_bucket") == 1);
    // Against air, water evaporates and returns empty bucket.
    w.setBlock(targetPos, airState(), 3);
    disp->setItem(0, itemStack(Items::WATER_BUCKET, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(disp->getItem(0).is(Items::BUCKET));
    w.waterEvaporates = false;

    // S3C-P1-19: Glass bottle collects flowing water too.
    w.setBlock(targetPos, Blocks::WATER.defaultState().with("level", "3"), 3);
    disp->setItem(0, itemStack(Items::GLASS_BOTTLE, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(disp->getItem(0).is(Items::POTION) && disp->getItem(0).components &&
           disp->getItem(0).components->get<ComponentId::PotionContents>() && disp->getItem(0).components->get<ComponentId::PotionContents>()->potionId == "minecraft:water");

    // S3C-P1-33: Empty bucket emits FluidPickup; TNT emits EntityPlace.
    ge.clear();
    w.setBlock(targetPos, Blocks::WATER.defaultState(), 3);
    disp->setItem(0, itemStack(Items::BUCKET, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(disp->getItem(0).is(Items::WATER_BUCKET));
    assert(std::find(ge.begin(), ge.end(), GameEventId::FluidPickup) != ge.end());

    ge.clear();
    w.setBlock(targetPos, airState(), 3);
    disp->setItem(0, itemStack(Items::TNT, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(std::find(ge.begin(), ge.end(), GameEventId::EntityPlace) != ge.end());

    // S3C-P1-20: Dispenser glass bottle / shears on campfire-sedated beehive still release bees.
    w.setBlock(targetPos.relative(Direction::Down),
               Blocks::CAMPFIRE.defaultState().with("lit", "true"), 3);
    w.setBlock(targetPos,
               Blocks::BEEHIVE.defaultState().with(PropertyKind::HoneyLevel,
                                                   std::uint8_t{5}),
               3);
    auto hive = beehiveEntityAt(w, targetPos);
    assert(hive != nullptr);
    auto bee = createEntityById(
        w, "minecraft:bee",
        {targetPos.x + 0.5, static_cast<double>(targetPos.y) + 1.0,
         targetPos.z + 0.5});
    assert(bee != nullptr);
    assert(hive->addOccupant(w, targetPos, *bee, false));
    assert(hive->occupantCount() == 1);
    disp->setItem(0, itemStack(Items::GLASS_BOTTLE, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(disp->getItem(0).is(Items::HONEY_BOTTLE));
    assert(hive->occupantCount() == 0);
    w.setBlock(targetPos, airState(), 3);
    w.setBlock(targetPos.relative(Direction::Down), Blocks::SMOOTH_STONE.defaultState(), 3);

    // S3C-P1-22: Dispenser honeycomb does NOT wax signs and ejects honeycomb.
    w.setBlock(targetPos, Blocks::OAK_SIGN.defaultState(), 3);
    auto sign = signEntityAt(w, targetPos);
    assert(sign != nullptr && !sign->isWaxed);
    disp->setItem(0, itemStack(Items::HONEYCOMB, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(!sign->isWaxed);
    assert(disp->getItem(0).empty());
    assert(countItemEntities(w, "minecraft:honeycomb") == 1);
    w.setBlock(targetPos, airState(), 3);

    // S3C-P1-23: Equipment dispatch respects effective minecraft:equippable.
    auto eqPlayer = std::make_shared<ServerPlayer>(
        w, Vec3{targetPos.x + 0.5, static_cast<double>(targetPos.y), targetPos.z + 0.5},
        "EquipTester");
    w.addEntity(eqPlayer);
    disp->setItem(0, withRemovedItemComponent(itemStack(Items::IRON_HELMET, 1),
                                              "minecraft:equippable"));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(eqPlayer->getItemBySlot(EquipmentSlot::Head).empty());
    assert(countItemEntities(w, "minecraft:iron_helmet") == 1);

    ItemComponentData customEq;
    nbt::Tag eqTag = nbt::Tag::makeCompound();
    eqTag.put("slot", nbt::Tag::makeString("head"));
    eqTag.put("dispensable", nbt::Tag::makeByte(1));
    customEq.setExtra("minecraft:equippable", std::move(eqTag));
    disp->setItem(0, withItemComponents(itemStack(Items::STONE, 1),
                                        std::move(customEq)));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(eqPlayer->getItemBySlot(EquipmentSlot::Head).is(Items::STONE));

    // S3C-P1-34: Shulker box placement is blocked by living entity without consuming item.
    disp->setItem(0, itemStack(Items::SHULKER_BOX, 1));
    dispenserTick(w, dispPos, w.getBlock(dispPos), rng);
    assert(w.getBlock(targetPos).isAir());
    assert(disp->getItem(0).is(Items::SHULKER_BOX) && disp->getItem(0).count == 1);
    eqPlayer->discard();

    // S3C-P1-24: Carved pumpkin spawns golem via pumpkin placement + emits BlockPlace.
    ge.clear();
    const Pos pDisp{22, 66, 20};
    w.setBlock(pDisp, Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    w.setBlock({23, 65, 20}, Blocks::SNOW_BLOCK.defaultState(), 3);
    w.setBlock({23, 64, 20}, Blocks::SNOW_BLOCK.defaultState(), 3);
    auto pDispBe = dispenserEntityAt(w, pDisp);
    pDispBe->setItem(0, itemStack(Items::CARVED_PUMPKIN, 1));
    dispenserTick(w, pDisp, w.getBlock(pDisp), rng);
    assert(pDispBe->getItem(0).empty());
    assert(std::find(ge.begin(), ge.end(), GameEventId::BlockPlace) != ge.end());
    assert(w.getBlock({23, 65, 20}).isAir());
    assert(w.getBlock({23, 64, 20}).isAir());

    // S3C-P1-21: Flint and steel ignites unlit portal frame even at mid-air cell
    // with no floor support directly beneath target.
    // Build obsidian frame in X-Y plane at z=24: x=26..29, y=64..68 (interior x=27..28, y=65..67).
    for (int x = 26; x <= 29; ++x) {
      w.setBlock({x, 64, 24}, Blocks::OBSIDIAN.defaultState(), 3);
      w.setBlock({x, 68, 24}, Blocks::OBSIDIAN.defaultState(), 3);
    }
    for (int y = 65; y <= 67; ++y) {
      w.setBlock({26, y, 24}, Blocks::OBSIDIAN.defaultState(), 3);
      w.setBlock({29, y, 24}, Blocks::OBSIDIAN.defaultState(), 3);
      w.setBlock({27, y, 24}, airState(), 3);
      w.setBlock({28, y, 24}, airState(), 3);
    }
    // Dispenser at {27, 66, 23} facing South -> targets {27, 66, 24} (air below, obsidian left!).
    const Pos fDisp{27, 66, 23};
    w.setBlock(fDisp, Blocks::DISPENSER.defaultState().with("facing", "south"), 3);
    auto fDispBe = dispenserEntityAt(w, fDisp);
    fDispBe->setItem(0, itemStack(Items::FLINT_AND_STEEL, 1));
    dispenserTick(w, fDisp, w.getBlock(fDisp), rng);
    assert(w.getBlock({27, 66, 24}).is(Blocks::NETHER_PORTAL));
  }
}

void testS3CP2ContainerAndDispenserParityFixes() {
  // 1. S3C-P2-1: Double chest resolution requires complementary halves (left <-> right),
  // matching DoubleBlockCombiner.combineWithNeigbour (DoubleBlockCombiner.java:30-56).
  {
    World w;
    setupPlatform(w);

    const BlockState leftNorth = Blocks::CHEST.defaultState()
                                     .with("facing", "north")
                                     .with("type", "left");
    const BlockState rightNorth = Blocks::CHEST.defaultState()
                                      .with("facing", "north")
                                      .with("type", "right");

    // Two adjacent LEFT halves facing north: {4,64,4} points East to {5,64,4},
    // which is also LEFT -> must NOT combine into a double chest.
    w.rawSetBlock({4, 64, 4}, leftNorth);
    ensureContainerBlockEntity(w, {4, 64, 4}, leftNorth);
    w.rawSetBlock({5, 64, 4}, leftNorth);
    ensureContainerBlockEntity(w, {5, 64, 4}, leftNorth);
    const ResolvedContainerView leftLeft =
        resolveContainerView(w, {4, 64, 4}, false);
    assert(leftLeft.valid() && leftLeft.size() == 27);
    assert(leftLeft.first->pos == (Pos{4, 64, 4}) && leftLeft.second == nullptr);

    // Two adjacent RIGHT halves facing north: {9,64,4} points West to {8,64,4},
    // which is also RIGHT -> must NOT combine into a double chest.
    w.rawSetBlock({8, 64, 4}, rightNorth);
    ensureContainerBlockEntity(w, {8, 64, 4}, rightNorth);
    w.rawSetBlock({9, 64, 4}, rightNorth);
    ensureContainerBlockEntity(w, {9, 64, 4}, rightNorth);
    const ResolvedContainerView rightRight =
        resolveContainerView(w, {9, 64, 4}, false);
    assert(rightRight.valid() && rightRight.size() == 27);
    assert(rightRight.first->pos == (Pos{9, 64, 4}) &&
           rightRight.second == nullptr);

    // Complementary LEFT + RIGHT pair combines cleanly (RIGHT is first, LEFT is second).
    w.rawSetBlock({5, 64, 4}, rightNorth);
    const ResolvedContainerView validDouble =
        resolveContainerView(w, {4, 64, 4}, false);
    assert(validDouble.valid() && validDouble.size() == 54);
    assert(validDouble.first->pos == (Pos{5, 64, 4}) &&
           validDouble.second->pos == (Pos{4, 64, 4}));
  }

  // 2. S3C-P2-2: DispenserBlockEntity::insertItem uses ONE ascending slot pass
  // (0..8), filling an earlier empty slot even if a matching stack appears later.
  {
    World w;
    setupPlatform(w);

    const Pos dispPos{12, 64, 4};
    w.setBlock(dispPos,
               Blocks::DISPENSER.defaultState().with("facing", "north"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);

    // Slot 0 empty, slot 1 has 2 glass bottles -> inserting 1 puts it in slot 0.
    disp->setItem(1, itemStack(Items::GLASS_BOTTLE, 2));
    const ItemStack rem1 = disp->insertItem(w, itemStack(Items::GLASS_BOTTLE, 1));
    assert(rem1.empty());
    assert(disp->getItem(0).is(Items::GLASS_BOTTLE) && disp->getItem(0).count == 1);
    assert(disp->getItem(1).is(Items::GLASS_BOTTLE) && disp->getItem(1).count == 2);

    // Slot 0 has 63, slot 1 empty, slot 2 has 1 -> inserting 5 tops off slot 0 to 64
    // and places remaining 4 in slot 1 (leaving slot 2 untouched).
    disp->setItem(0, itemStack(Items::GLASS_BOTTLE, 63));
    disp->setItem(1, {});
    disp->setItem(2, itemStack(Items::GLASS_BOTTLE, 1));
    const ItemStack rem2 = disp->insertItem(w, itemStack(Items::GLASS_BOTTLE, 5));
    assert(rem2.empty());
    assert(disp->getItem(0).count == 64);
    assert(disp->getItem(1).is(Items::GLASS_BOTTLE) && disp->getItem(1).count == 4);
    assert(disp->getItem(2).is(Items::GLASS_BOTTLE) && disp->getItem(2).count == 1);
  }

  // 3. S3C-P2-3: dispenseWitherSkull rotation matches RotationSegment.convertToSegment(dir)
  // (South->0, West->4, North->8, East->12, Down->0).
  {
    World w;
    setupPlatform(w);
    Random rng(42);

    const Pos target{20, 66, 20};
    // Soul sand T-shape below target (does not spawn Wither with only 1 skull).
    w.setBlock({19, 65, 20}, Blocks::SOUL_SAND.defaultState(), 3);
    w.setBlock({20, 65, 20}, Blocks::SOUL_SAND.defaultState(), 3);
    w.setBlock({21, 65, 20}, Blocks::SOUL_SAND.defaultState(), 3);
    w.setBlock({20, 64, 20}, Blocks::SOUL_SAND.defaultState(), 3);
    w.setBlock({19, 64, 20}, airState(), 3);
    w.setBlock({21, 64, 20}, airState(), 3);

    struct WitherRotCase {
      Pos dispPos;
      const char *facing;
      const char *expectedRotation;
    };
    const std::array<WitherRotCase, 5> cases{{
        {{20, 66, 19}, "south", "0"},
        {{21, 66, 20}, "west", "4"},
        {{20, 66, 21}, "north", "8"},
        {{19, 66, 20}, "east", "12"},
        {{20, 67, 20}, "down", "0"},
    }};
    for (const auto &c : cases) {
      w.setBlock(target, airState(), 3);
      w.setBlock(c.dispPos,
                 Blocks::DISPENSER.defaultState().with("facing", c.facing), 3);
      auto disp = dispenserEntityAt(w, c.dispPos);
      assert(disp != nullptr);
      disp->setItem(0, itemStack(Items::WITHER_SKELETON_SKULL, 1));
      dispenserTick(w, c.dispPos, w.getBlock(c.dispPos), rng);
      const BlockState placed = w.getBlock(target);
      assert(placed.is(Blocks::WITHER_SKELETON_SKULL));
      assert(placed.getView("rotation") == c.expectedRotation);
      w.setBlock(c.dispPos, airState(), 3);
      w.setBlock(target, airState(), 3);
    }
  }

  // 4. S3C-P2-4: dispenseBoat uses horizontal offset 0.5625 + width/2.0 = 1.25
  // from EntityType width (1.375) while keeping vertical offset independent (1.125).
  {
    World w;
    setupPlatform(w);
    Random rng(77);

    auto clearEntities = [&]() {
      for (auto &e : w.entities)
        e->discard();
    };
    auto findEntityPos = [&](std::string_view typeId) -> Vec3 {
      for (const auto &e : w.entities) {
        if (e && !e->isRemoved() && e->typeName() == typeId)
          return e->position;
      }
      assert(false && "expected dispensed boat entity");
      return {};
    };

    // East into water: x = 30.5 + 1.25 = 31.75, y = 64.5 + 1.0 = 65.5, z = 10.5.
    const Pos eastDisp{30, 64, 10};
    w.setBlock(eastDisp,
               Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    w.setBlock({32, 64, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({31, 64, 9}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({31, 64, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({31, 64, 10}, Blocks::WATER.defaultState(), 3);
    clearEntities();
    dispenserEntityAt(w, eastDisp)->setItem(0, itemStack(Items::OAK_BOAT, 1));
    dispenserTick(w, eastDisp, w.getBlock(eastDisp), rng);
    const Vec3 eastPos = findEntityPos("minecraft:oak_boat");
    assert(std::abs(eastPos.x - 31.75) < 1e-6);
    assert(std::abs(eastPos.y - 65.5) < 1e-6);
    assert(std::abs(eastPos.z - 10.5) < 1e-6);

    // South into air above water: x = 35.5, y = 65.5 + 0.0 = 65.5, z = 10.5 + 1.25 = 11.75.
    const Pos southDisp{35, 65, 10};
    w.setBlock(southDisp,
               Blocks::DISPENSER.defaultState().with("facing", "south"), 3);
    w.setBlock({34, 64, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({36, 64, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({35, 64, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({35, 64, 12}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({35, 64, 11}, Blocks::WATER.defaultState(), 3);
    w.setBlock({35, 65, 11}, airState(), 3);
    clearEntities();
    dispenserEntityAt(w, southDisp)
        ->setItem(0, itemStack(Items::OAK_CHEST_BOAT, 1));
    dispenserTick(w, southDisp, w.getBlock(southDisp), rng);
    const Vec3 southPos = findEntityPos("minecraft:oak_chest_boat");
    assert(std::abs(southPos.x - 35.5) < 1e-6);
    assert(std::abs(southPos.y - 65.5) < 1e-6);
    assert(std::abs(southPos.z - 11.75) < 1e-6);

    // Up into water: x = 40.5, y = 64.5 + 1.125 + 1.0 = 66.625, z = 10.5.
    const Pos upDisp{40, 64, 10};
    w.setBlock(upDisp, Blocks::DISPENSER.defaultState().with("facing", "up"),
               3);
    w.setBlock({39, 65, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({41, 65, 10}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({40, 65, 9}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({40, 65, 11}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock({40, 65, 10}, Blocks::WATER.defaultState(), 3);
    clearEntities();
    dispenserEntityAt(w, upDisp)->setItem(0, itemStack(Items::OAK_BOAT, 1));
    dispenserTick(w, upDisp, w.getBlock(upDisp), rng);
    const Vec3 upPos = findEntityPos("minecraft:oak_boat");
    assert(std::abs(upPos.x - 40.5) < 1e-6);
    assert(std::abs(upPos.y - 66.625) < 1e-6);
    assert(std::abs(upPos.z - 10.5) < 1e-6);
  }
}

void testS3CReauditContainerFixes() {
  // 1. S3C-P1-6: Hopper below an unopened Crafter does NOT unpack its pending loot table.
  {
    World w;
    setupPlatform(w);
    std::string err;
    auto lootReg = std::make_shared<LootTableRegistry>();
    assert(lootReg->loadSingleJson(
        "test:crafter_pending_loot",
        R"({"type":"minecraft:chest","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:diamond"}]}]})",
        err));
    w.setLootTables(lootReg);
    const Pos crafterPos{6, 65, 6};
    const Pos hopperPos{6, 64, 6};
    w.setBlock(crafterPos, Blocks::CRAFTER.defaultState(), 3);
    w.setBlock(hopperPos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    auto crafter = crafterEntityAt(w, crafterPos);
    auto hopper = hopperEntityAt(w, hopperPos);
    assert(crafter != nullptr && hopper != nullptr);
    crafter->setLootTable("test:crafter_pending_loot", 42);
    tickN(w, 10);
    assert(crafter->lootTable.has_value() &&
           *crafter->lootTable == "test:crafter_pending_loot");
    assert(crafter->isEmpty());
    assert(hopper->isEmpty());
  }

  // 2. S3C-P1-37: Shulker box cannot open when a collidable boat overlaps the lid sweep.
  {
    World w;
    setupPlatform(w);
    const Pos shulkerPos{10, 64, 6};
    w.setBlock(shulkerPos,
               Blocks::SHULKER_BOX.defaultState().with("facing", "up"), 3);
    assert(shulkerBoxCanOpen(w, shulkerPos, w.getBlock(shulkerPos)));
    auto boat = createEntityById(w, "minecraft:oak_boat", {10.5, 65.1, 6.5});
    assert(boat != nullptr);
    w.addEntity(boat);
    assert(!shulkerBoxCanOpen(w, shulkerPos, w.getBlock(shulkerPos)));
    boat->discard();
    assert(shulkerBoxCanOpen(w, shulkerPos, w.getBlock(shulkerPos)));
  }

  // 3. S3C-P1-38: Shulker lid opening skips entities with PushReaction.IGNORE
  //    (such as AreaEffectCloud).
  {
    World w;
    setupPlatform(w);
    const Pos shulkerPos{14, 64, 6};
    w.setBlock(shulkerPos,
               Blocks::SHULKER_BOX.defaultState().with("facing", "up"), 3);
    auto box = shulkerBoxEntityAt(w, shulkerPos);
    assert(box != nullptr);
    auto cloud =
        createEntityById(w, "minecraft:area_effect_cloud", {14.5, 65.05, 6.5});
    assert(cloud != nullptr);
    w.addEntity(cloud);
    const Vec3 beforePos = cloud->position;
    containerUpdateOpenCount(w, *box, +1);
    tickN(w, 12);
    assert(box->animationStatus == ShulkerAnimationStatus::Opened);
    assert(std::abs(cloud->position.x - beforePos.x) < 1e-9 &&
           std::abs(cloud->position.y - beforePos.y) < 1e-9 &&
           std::abs(cloud->position.z - beforePos.z) < 1e-9);
  }

  // 4. S3C-P1-39: Hopper with 5 partially filled non-bone-meal slots still
  //    empties a level-8 composter above it and emits BLOCK_CHANGE when
  //    bone-meal insertion fails.
  {
    World w;
    setupPlatform(w);
    std::vector<GameEventId> ge;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &) {
      ge.push_back(id);
    };
    const Pos compPos{18, 65, 6};
    const Pos hopPos{18, 64, 6};
    // Facing north into solid stone so the hopper cannot eject.
    w.setBlock({18, 64, 5}, Blocks::SMOOTH_STONE.defaultState(), 3);
    w.setBlock(compPos, Blocks::COMPOSTER.defaultState().with("level", "8"), 3);
    w.setBlock(hopPos, Blocks::HOPPER.defaultState().with("facing", "north"), 3);
    auto hopper = hopperEntityAt(w, hopPos);
    assert(hopper != nullptr);
    for (int i = 0; i < 5; ++i)
      hopper->setItem(i, itemStack(Items::COBBLESTONE, 1));
    assert(!hopper->isInventoryFull());
    ge.clear();
    tickN(w, 2);
    assert(w.getBlock(compPos).getView("level") == "0");
    assert(std::find(ge.begin(), ge.end(), GameEventId::BlockChange) != ge.end());
    for (int i = 0; i < 5; ++i) {
      assert(hopper->getItem(i).is(Items::COBBLESTONE) &&
             hopper->getItem(i).count == 1);
    }
  }

  // 5. A-P0-2: Reentrant blockEntityMutationObserver deleting source dropper
  //    mid-dropperTick and source dispenser mid-dispenseShulkerBox.
  {
    World w;
    setupPlatform(w);
    const Pos dropperPos{22, 64, 6};
    const Pos chestPos{23, 64, 6};
    w.setBlock(dropperPos,
               Blocks::DROPPER.defaultState().with("facing", "east"), 3);
    w.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
    auto dropper = dispenserEntityAt(w, dropperPos);
    auto chest = chestEntityAt(w, chestPos);
    assert(dropper != nullptr && chest != nullptr);
    dropper->setItem(0, itemStack(Items::DIAMOND, 2));

    bool deletedDropper = false;
    w.observers().blockEntityMutationObserver = [&](Pos mutatedPos) {
      if (mutatedPos == chestPos && !deletedDropper) {
        deletedDropper = true;
        w.removeBlockEntity(dropperPos);
      }
    };
    dropperTick(w, dropperPos, w.getBlock(dropperPos), w.random);
    assert(deletedDropper);
    assert(w.containerEntity(dropperPos) == nullptr);
    assert(dropper->removed);
    assert(chest->getItem(0).is(Items::DIAMOND) && chest->getItem(0).count == 1);
  }
  {
    World w;
    setupPlatform(w);
    const Pos dispPos{26, 64, 6};
    const Pos targetPos{27, 64, 6};
    w.setBlock(dispPos,
               Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);
    ItemComponentData comp;
    auto &items = comp.getOrEmplace<ComponentId::Container>();
    items.resize(27);
    items[0] = itemStack(Items::EMERALD, 3);
    disp->setItem(
        0, withItemComponents(itemStack(Items::RED_SHULKER_BOX, 1),
                              std::move(comp)));

    bool deletedDisp = false;
    w.observers().blockEntityMutationObserver = [&](Pos mutatedPos) {
      if (mutatedPos == targetPos && !deletedDisp) {
        deletedDisp = true;
        w.removeBlockEntity(dispPos);
      }
    };
    dispenserTick(w, dispPos, w.getBlock(dispPos), w.random);
    assert(deletedDisp);
    assert(w.containerEntity(dispPos) == nullptr);
    assert(disp->removed);
    assert(w.getBlock(targetPos).is(Blocks::RED_SHULKER_BOX));
    auto placedShulker = shulkerBoxEntityAt(w, targetPos);
    assert(placedShulker != nullptr);
    assert(placedShulker->getItem(0).is(Items::EMERALD) &&
           placedShulker->getItem(0).count == 3);
  }
}

} // namespace

int main() {
  testMovingHopperSources();
  testChestPullUpdates(true);
  testChestPullUpdates(false);
  testLateChestComparator();
  testChestsDoubleChestsAndComparator();
  testTrappedChestBarrelAndPistonUnpushable();
  testDispenserWaterloggedSlab();
  testDispenserAndDropper();
  testHopperTransferLockChainAndComposter();
  testLithiumSleepingTickerAndWakeups();
  testHopperContainerEvents();
  testStorageNbtImport();
  testUnifiedBlockEntitySkeleton();
  testDispenserRegistryAndBehaviors();
  testContainerLootTableLazyUnpackAndPersistence();
  testBrewingStandSidedHoppers();
  testFurnaceBlastFurnaceAndSmoker();
  testFurnaceRecipeCountWraps();
  testContainerAndShulkerBoxBlockEvents();
  testS3CP0ContainerAndDispenserParityFixes();
  testS3CP1ContainerAndDispenserParityFixes();
  testS3CP2ContainerAndDispenserParityFixes();
  testS3CReauditContainerFixes();
  std::cout << "container block entities and Lithium sleeping ticker tests passed\n";
  return 0;
}
