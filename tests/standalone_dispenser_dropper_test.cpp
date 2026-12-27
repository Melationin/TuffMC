#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/dispenser_core.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

using namespace tuff;

namespace {

using Grid = FixedGridWorld<32, 32>;

void initGrid(Grid &grid, std::int64_t seed = 20261) {
  registerStandardBlocksPack(grid.behaviours());
  grid.finalizeBehaviours();
  grid.random.setSeed(seed);
}

void tickN(Grid &grid, int n) {
  for (int i = 0; i < n; ++i)
    grid.tick();
}

void pulsePos(Grid &grid, Pos powerPos) {
  grid.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  tickN(grid, 4);
  grid.setBlock(powerPos, Blocks::AIR.defaultState(), 3);
}

void testGridRandomNextGaussianAndSlotHelpers() {
  GridRandom rngA(98765);
  GridRandom rngB(98765);
  for (int i = 0; i < 20; ++i) {
    assert(rngA.nextGaussian() == rngB.nextGaussian());
  }
  rngA.setSeed(98765);
  // Resetting seed must clear cached polar pair too.
  rngB.setSeed(98765);
  assert(rngA.nextGaussian() == rngB.nextGaussian());

  // Placement state & reservoir slot helpers.
  const BlockState placed =
      sim::dispenserPlacementStateT(Blocks::DISPENSER.defaultState(),
                                    Direction::South);
  assert(placed.getView("facing") == "north");

  Grid grid(0, 32, -4, -4);
  initGrid(grid, 777);
  sim::ContainerInventory inv(sim::ContainerKind::Dispenser);
  assert(sim::dispenserGetRandomSlotT(grid, inv) == -1);
  inv.setItem(3, ItemStack(Items::STONE, 1));
  inv.setItem(7, ItemStack(Items::DIAMOND, 2));
  int seen3 = 0;
  int seen7 = 0;
  for (int i = 0; i < 200; ++i) {
    const int s = sim::dispenserGetRandomSlotT(grid, inv);
    assert(s == 3 || s == 7);
    if (s == 3)
      ++seen3;
    else
      ++seen7;
  }
  assert(seen3 > 50 && seen7 > 50);

  // insertItem fills first matching or empty slot.
  ItemStack left = sim::dispenserInsertItemT(inv, ItemStack(Items::BUCKET, 1));
  assert(left.empty());
  assert(inv.getItem(0).is(Items::BUCKET));
  assert(inv.getItem(0).count == 1);

  // Full dispenser remainder ejects into world.
  for (int i = 0; i < 9; ++i)
    inv.setItem(i, ItemStack(Items::COBBLESTONE, 1));
  ItemStack updated = sim::consumeDispenseRemainderT(
      grid, {5, 10, 5}, Direction::East, inv, ItemStack(Items::WATER_BUCKET, 2),
      ItemStack(Items::BUCKET, 1));
  assert(updated.is(Items::WATER_BUCKET) && updated.count == 1);
  assert(grid.gridEntityCount() == 1);
  const GridEntity *ejected = grid.gridEntities().front().get();
  assert(ejected->isItemEntity() && ejected->itemStack.is(Items::BUCKET));
}

void testDropperContainerFullNonEjectAndElevator() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid, 1111);

  // 1. Dropper into chest & full-chest non-eject.
  const Pos dropperPos{4, 10, 4};
  const Pos chestPos{5, 10, 4};
  const Pos powerPos{3, 10, 4};
  assert(grid.setBlock(
      dropperPos, Blocks::DROPPER.defaultState().with("facing", "east"), 3));
  assert(grid.setBlock(chestPos, Blocks::CHEST.defaultState(), 3));
  grid.setContainerItem(dropperPos, 0, ItemStack(Items::IRON_INGOT, 3));

  pulsePos(grid, powerPos);
  assert(grid.containerAt(dropperPos)->inv.getItem(0).count == 2);
  assert(grid.containerAt(chestPos)->inv.getItem(0).is(Items::IRON_INGOT));
  assert(grid.containerAt(chestPos)->inv.getItem(0).count == 1);

  pulsePos(grid, powerPos);
  pulsePos(grid, powerPos);
  assert(grid.containerAt(dropperPos)->inv.isEmpty());
  assert(grid.containerAt(chestPos)->inv.getItem(0).count == 3);

  // Fill chest completely -> dropper must NOT eject into air!
  for (int i = 0; i < 27; ++i)
    grid.setContainerItem(chestPos, i, ItemStack(Items::STONE, 64));
  grid.setContainerItem(dropperPos, 0, ItemStack(Items::DIAMOND, 1));
  pulsePos(grid, powerPos);
  assert(grid.containerAt(dropperPos)->inv.getItem(0).is(Items::DIAMOND));
  assert(grid.containerAt(dropperPos)->inv.getItem(0).count == 1);
  assert(grid.gridEntityCount() == 0);

  // 2. Vertical 3-dropper item elevator into top chest.
  const Pos d0{10, 10, 10};
  const Pos d1{10, 11, 10};
  const Pos d2{10, 12, 10};
  const Pos topChest{10, 13, 10};
  assert(
      grid.setBlock(d0, Blocks::DROPPER.defaultState().with("facing", "up"), 3));
  assert(
      grid.setBlock(d1, Blocks::DROPPER.defaultState().with("facing", "up"), 3));
  assert(
      grid.setBlock(d2, Blocks::DROPPER.defaultState().with("facing", "up"), 3));
  assert(grid.setBlock(topChest, Blocks::CHEST.defaultState(), 3));
  grid.setContainerItem(d0, 0, ItemStack(Items::EMERALD, 1));

  pulsePos(grid, {9, 10, 10});
  assert(grid.containerAt(d0)->inv.isEmpty());
  assert(grid.containerAt(d1)->inv.getItem(0).is(Items::EMERALD));

  pulsePos(grid, {9, 11, 10});
  assert(grid.containerAt(d1)->inv.isEmpty());
  assert(grid.containerAt(d2)->inv.getItem(0).is(Items::EMERALD));

  pulsePos(grid, {9, 12, 10});
  assert(grid.containerAt(d2)->inv.isEmpty());
  assert(grid.containerAt(topChest)->inv.getItem(0).is(Items::EMERALD));
  assert(grid.containerAt(topChest)->inv.getItem(0).count == 1);
  assert(grid.gridEntityCount() == 0);
}

void testQuasiConnectivityAndItemEjection() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid, 2222);

  // 1. QC: powering pos.above() triggers dispenser/dropper on neighbor update.
  const Pos dispPos{6, 10, 6};
  assert(grid.setBlock(
      dispPos, Blocks::DROPPER.defaultState().with("facing", "east"), 3));
  grid.setContainerItem(dispPos, 0, ItemStack(Items::GOLD_INGOT, 2));

  // Place redstone block at (6, 12, 6): powers (6, 11, 6) = dispPos.above()
  // weakly? No, redstone block at (7, 11, 6) directly powers air at (6, 11, 6)?
  // Actually air is not a conductor, so place redstone block at (6, 11, 6) ->
  // wait: (6, 11, 6) is adjacent to dispPos directly! For true QC, place
  // redstone block at (6, 12, 6) or redstone wire at (6, 11, 6) powered by (7, 11, 6)
  // OR power (6, 11, 6) from a repeater pointing into (7, 11, 6) solid block!
  // Let's use solid block at (6, 11, 6)? No, solid block at (6, 11, 6) with
  // redstone block at (6, 12, 6) does not conduct; redstone block at (7, 11, 6)
  // provides signal to (6, 11, 6)'s neighbor check (`hasNeighborSignal(pos.above())`)!
  // Placing at (7, 11, 6) does NOT notify (6, 10, 6) directly (Manhattan dist 2),
  // demonstrating BUD/QC until a neighbor update occurs at (6, 10, 6).
  assert(grid.setBlock({7, 11, 6}, Blocks::REDSTONE_BLOCK.defaultState(), 3));
  assert(grid.getBlock(dispPos).getView("triggered") == "false");
  assert(!grid.hasScheduledTick(dispPos, Blocks::DROPPER));

  // Trigger neighbor update on dispPos without directly powering dispPos:
  grid.setBlock({6, 10, 7}, Blocks::STONE.defaultState(), 3);
  assert(grid.getBlock(dispPos).getView("triggered") == "true");
  assert(grid.hasScheduledTick(dispPos, Blocks::DROPPER));

  // Verify exact 26.1 eject position and velocity across 2 consecutive ejections.
  GridRandom expectedRng(2222);
  auto predictNextEjectionMotion = [&]() -> Vec3 {
    (void)expectedRng.nextInt(1); // single-slot reservoir selection
    const double pow = expectedRng.nextDouble() * 0.1 + 0.2;
    const double dev = 0.0172275 * 6.0;
    auto tri = [&](double origin) {
      return origin +
             dev * (expectedRng.nextDouble() - expectedRng.nextDouble());
    };
    const Vec3 spawnMotion{tri(1.0 * pow), tri(0.2), tri(0.0)};
    // Tick 4 also runs tickGridEntities() once after scheduled block tick:
    // ItemEntity.tick applies float friction to X/Z and double drag to Y.
    return {spawnMotion.x * 0.98f, (spawnMotion.y - 0.04) * 0.98,
            spawnMotion.z * 0.98f};
  };

  const Vec3 expectedMotion1 = predictNextEjectionMotion();
  tickN(grid, 4);
  assert(grid.containerAt(dispPos)->inv.getItem(0).count == 1);
  assert(grid.gridEntityCount() == 1);
  const GridEntity *itemEnt1 = grid.gridEntities().front().get();
  assert(itemEnt1->isItemEntity());
  assert(itemEnt1->itemStack.is(Items::GOLD_INGOT));
  assert(itemEnt1->itemStack.count == 1);
  assert(itemEnt1->pickupDelay == 0);
  // Check oldPosition matches exact spawn position before entity tick moved it.
  assert(std::abs(itemEnt1->oldPosition.x - (dispPos.x + 0.5 + 0.7)) < 1e-12);
  assert(std::abs(itemEnt1->oldPosition.y - (dispPos.y + 0.5 - 0.15625)) <
         1e-12);
  assert(std::abs(itemEnt1->oldPosition.z - (dispPos.z + 0.5)) < 1e-12);
  assert(std::abs(itemEnt1->deltaMovement.x - expectedMotion1.x) < 1e-12);
  assert(std::abs(itemEnt1->deltaMovement.y - expectedMotion1.y) < 1e-12);
  assert(std::abs(itemEnt1->deltaMovement.z - expectedMotion1.z) < 1e-12);

  // Unpower QC and notify -> triggered clears.
  grid.setBlock({7, 11, 6}, Blocks::AIR.defaultState(), 3);
  grid.setBlock({6, 10, 7}, Blocks::AIR.defaultState(), 3);
  assert(grid.getBlock(dispPos).getView("triggered") == "false");

  // Second consecutive ejection without re-seeding RNG.
  const int firstId = itemEnt1->id;
  const Vec3 expectedMotion2 = predictNextEjectionMotion();
  assert(grid.setBlock({7, 11, 6}, Blocks::REDSTONE_BLOCK.defaultState(), 3));
  grid.setBlock({6, 10, 7}, Blocks::STONE.defaultState(), 3);
  tickN(grid, 4);
  assert(grid.containerAt(dispPos)->inv.isEmpty());
  const GridEntity *itemEnt2 = nullptr;
  for (const auto &e : grid.gridEntities()) {
    if (e && !e->isRemoved() && e->id != firstId) {
      itemEnt2 = e.get();
      break;
    }
  }
  assert(itemEnt2 != nullptr);
  assert(itemEnt2->isItemEntity() && itemEnt2->itemStack.is(Items::GOLD_INGOT));
  assert(std::abs(itemEnt2->oldPosition.x - (dispPos.x + 0.5 + 0.7)) < 1e-12);
  assert(std::abs(itemEnt2->oldPosition.y - (dispPos.y + 0.5 - 0.15625)) <
         1e-12);
  assert(std::abs(itemEnt2->oldPosition.z - (dispPos.z + 0.5)) < 1e-12);
  assert(std::abs(itemEnt2->deltaMovement.x - expectedMotion2.x) < 1e-12);
  assert(std::abs(itemEnt2->deltaMovement.y - expectedMotion2.y) < 1e-12);
  assert(std::abs(itemEnt2->deltaMovement.z - expectedMotion2.z) < 1e-12);

  grid.setBlock({7, 11, 6}, Blocks::AIR.defaultState(), 3);
  grid.setBlock({6, 10, 7}, Blocks::AIR.defaultState(), 3);
  assert(grid.getBlock(dispPos).getView("triggered") == "false");
}

void testDispenserCoreBehaviors() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid, 3333);

  for (int x = 0; x <= 24; ++x)
    for (int z = 0; z <= 24; ++z)
      grid.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState(), 3);

  // 1. Water bucket place + pickup toggle.
  {
    const Pos dispPos{2, 10, 2};
    const Pos targetPos{3, 10, 2};
    const Pos powerPos{1, 10, 2};
    grid.setBlock(dispPos,
                  Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    grid.setContainerItem(dispPos, 0, ItemStack(Items::WATER_BUCKET, 1));

    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).is(Blocks::WATER));
    assert(fluidStateOf(grid.getBlock(targetPos)).isSource());
    assert(grid.containerAt(dispPos)->inv.getItem(0).is(Items::BUCKET));

    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).isAir());
    assert(grid.containerAt(dispPos)->inv.getItem(0).is(Items::WATER_BUCKET));
  }

  // 2. Lava bucket place + pickup toggle.
  {
    const Pos dispPos{2, 10, 6};
    const Pos targetPos{3, 10, 6};
    const Pos powerPos{1, 10, 6};
    grid.setBlock(dispPos,
                  Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    grid.setContainerItem(dispPos, 0, ItemStack(Items::LAVA_BUCKET, 1));

    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).is(Blocks::LAVA));
    assert(fluidStateOf(grid.getBlock(targetPos)).isSource());
    assert(grid.containerAt(dispPos)->inv.getItem(0).is(Items::BUCKET));

    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).isAir());
    assert(grid.containerAt(dispPos)->inv.getItem(0).is(Items::LAVA_BUCKET));
  }

  // 3. TNT spawns PrimedTnt with fuse 80 and explodes after 80 ticks.
  {
    const Pos dispPos{8, 12, 2};
    const Pos targetPos{9, 12, 2};
    const Pos powerPos{7, 12, 2};
    grid.setBlock({9, 11, 2}, Blocks::COBBLESTONE.defaultState(), 3);
    grid.setBlock(dispPos,
                  Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    grid.setContainerItem(dispPos, 0, ItemStack(Items::TNT, 1));

    grid.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(grid, 4);
    assert(grid.containerAt(dispPos)->inv.isEmpty());
    bool foundTnt = false;
    for (const auto &e : grid.gridEntities()) {
      if (e && !e->isRemoved() && e->kind == GridEntityKind::PrimedTnt) {
        foundTnt = true;
        // Spawned in tick 4, ticked once in tick 4 -> fuse 79.
        assert(e->fuse == 79);
      }
    }
    assert(foundTnt);
    tickN(grid, 79);
    // Exploded -> cobblestone below destroyed and PrimedTnt removed.
    assert(grid.getBlock({9, 11, 2}).isAir());
    (void)targetPos;
  }

  // 4. Flint & steel: places fire on stone, lights TNT block, takes durability.
  {
    const Pos dispPos{14, 10, 2};
    const Pos targetPos{15, 10, 2};
    const Pos powerPos{13, 10, 2};
    grid.setBlock(dispPos,
                  Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    grid.setContainerItem(dispPos, 0, ItemStack(Items::FLINT_AND_STEEL, 1));

    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).is(Blocks::FIRE));
    assert(grid.containerAt(dispPos)->inv.getItem(0).damageValue() == 1);

    // Clear fire, place TNT block, pulse again -> primes TNT & durability == 2.
    grid.setBlock(targetPos, Blocks::TNT.defaultState(), 3);
    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).isAir());
    assert(grid.containerAt(dispPos)->inv.getItem(0).damageValue() == 2);
    bool foundPrimed = false;
    for (const auto &e : grid.gridEntities()) {
      if (e && !e->isRemoved() && e->kind == GridEntityKind::PrimedTnt)
        foundPrimed = true;
    }
    assert(foundPrimed);
  }

  // 5. Shulker box placement & blocked failure.
  {
    const Pos dispPos{14, 10, 8};
    const Pos targetPos{15, 10, 8};
    const Pos powerPos{13, 10, 8};
    grid.setBlock(dispPos,
                  Blocks::DISPENSER.defaultState().with("facing", "east"), 3);

    ItemComponentData comp;
    auto &items = comp.getOrEmplace<ComponentId::Container>();
    items.resize(27);
    items[0] = ItemStack(Items::DIAMOND, 4);
    ItemStack redShulker =
        withItemComponents(ItemStack(Items::RED_SHULKER_BOX, 1), std::move(comp));
    grid.setContainerItem(dispPos, 0, redShulker);

    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).is(Blocks::RED_SHULKER_BOX));
    assert(grid.getBlock(targetPos).getView("facing") == "up");
    assert(grid.containerAt(dispPos)->inv.isEmpty());
    assert(grid.containerAt(targetPos) != nullptr);
    assert(grid.containerAt(targetPos)->inv.getItem(0).is(Items::DIAMOND));
    assert(grid.containerAt(targetPos)->inv.getItem(0).count == 4);

    // Blocked by already-placed shulker box -> fails without consuming item.
    grid.setContainerItem(dispPos, 0, ItemStack(Items::BLUE_SHULKER_BOX, 1));
    pulsePos(grid, powerPos);
    assert(grid.getBlock(targetPos).is(Blocks::RED_SHULKER_BOX));
    assert(grid.containerAt(dispPos)
               ->inv.getItem(0)
               .is(Items::BLUE_SHULKER_BOX));
  }

  // 6. Minecart placement on rail.
  {
    const Pos dispPos{20, 10, 2};
    const Pos targetPos{21, 10, 2};
    const Pos powerPos{19, 10, 2};
    grid.setBlock(targetPos, Blocks::RAIL.defaultState(), 3);
    grid.setBlock(dispPos,
                  Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    grid.setContainerItem(dispPos, 0, ItemStack(Items::MINECART, 1));

    pulsePos(grid, powerPos);
    assert(grid.containerAt(dispPos)->inv.isEmpty());
    bool foundCart = false;
    for (const auto &e : grid.gridEntities()) {
      if (e && !e->isRemoved() && e->isMinecart()) {
        foundCart = true;
        assert(std::abs(e->oldPosition.x - (dispPos.x + 0.5 + 1.125)) < 1e-9);
        assert(e->onRails);
        assert(std::abs(e->position.x - (targetPos.x + 0.5)) < 1e-9);
      }
    }
    assert(foundCart);
  }
}

void testFlintAndSteelSideFireAndShulkerRehashSafety() {
  // 1. A-P1-5: Flint & steel dispenser side-attached fire directional property
  //    (air below target, oak planks to the east -> east=true).
  {
    Grid grid(0, 32, -4, -4);
    initGrid(grid, 4444);
    const Pos dispPos{10, 10, 10};
    const Pos targetPos{11, 10, 10};
    const Pos eastPlanks{12, 10, 10};
    const Pos powerPos{9, 10, 10};
    assert(grid.setBlock(
        dispPos, Blocks::DISPENSER.defaultState().with("facing", "east"), 3));
    assert(grid.setBlock(eastPlanks, Blocks::OAK_PLANKS.defaultState(), 3));
    assert(grid.getBlock(targetPos.relative(Direction::Down)).isAir());
    grid.setContainerItem(dispPos, 0, ItemStack(Items::FLINT_AND_STEEL, 1));

    pulsePos(grid, powerPos);
    const BlockState fire = grid.getBlock(targetPos);
    assert(fire.is(Blocks::FIRE));
    assert(fire.getView("east") == "true");
    assert(fire.getView("north") == "false");
    assert(fire.getView("south") == "false");
    assert(fire.getView("west") == "false");
    assert(fire.getView("up") == "false");
    assert(grid.containerAt(dispPos)->inv.getItem(0).damageValue() == 1);
  }

  // 2. A-P0-1: Forced container flat_hash_map rehash during dispenseShulkerBox
  //    across 1..105 containers.
  {
    Grid grid(0, 32, -4, -4);
    initGrid(grid, 5555);
    const Pos dispPos{1, 10, 1};
    const Pos targetPos{2, 10, 1};
    const Pos powerPos{0, 10, 1};
    assert(grid.setBlock({2, 9, 1}, Blocks::SMOOTH_STONE.defaultState(), 3));
    assert(grid.setBlock(
        dispPos, Blocks::DISPENSER.defaultState().with("facing", "east"), 3));
    const GridContainerBlockEntity *stableDispPtr = grid.containerAt(dispPos);
    assert(stableDispPtr != nullptr);

    for (int step = 0; step < 105; ++step) {
      const Pos chestPos{4 + (step % 22), 10 + (step / 22), 4};
      assert(grid.setBlock(chestPos, Blocks::CHEST.defaultState(), 3));

      ItemComponentData comp;
      auto &items = comp.getOrEmplace<ComponentId::Container>();
      items.resize(27);
      items[0] = ItemStack(Items::EMERALD, (step % 64) + 1);
      grid.setContainerItem(
          dispPos, 0,
          withItemComponents(ItemStack(Items::RED_SHULKER_BOX, 1),
                             std::move(comp)));

      pulsePos(grid, powerPos);
      assert(grid.getBlock(targetPos).is(Blocks::RED_SHULKER_BOX));
      const auto *shulk = grid.containerAt(targetPos);
      assert(shulk != nullptr);
      assert(shulk->inv.getItem(0).is(Items::EMERALD));
      assert(shulk->inv.getItem(0).count == (step % 64) + 1);
      assert(grid.containerAt(dispPos) == stableDispPtr);
      assert(stableDispPtr->inv.getItem(0).empty());

      assert(grid.setBlock(targetPos, Blocks::AIR.defaultState(),
                           BlockUpdateFlags::kAll |
                               BlockUpdateFlags::kSkipBlockEntitySideEffects));
    }
    assert(grid.containerCount() == 106);
  }
}

} // namespace

int main() {
  testGridRandomNextGaussianAndSlotHelpers();
  testDropperContainerFullNonEjectAndElevator();
  testQuasiConnectivityAndItemEjection();
  testDispenserCoreBehaviors();
  testFlintAndSteelSideFireAndShulkerRehashSafety();
  std::cout << "standalone_dispenser_dropper_test passed\n";
  return 0;
}
