#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/building_decor_pack.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/crafter_core.hpp"
#include "tuff/simulation/containers/dispenser_core.hpp"
#include "tuff/simulation/containers/furnace_core.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/simulation/fluid_env_pack.hpp"
#include "tuff/simulation/mechanism_sculk_pack.hpp"
#include "tuff/simulation/plant_flora_pack.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/redstone/diode_core.hpp"
#include "tuff/simulation/redstone/wire_core.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/redstone_full_pack.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <memory>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace tuff;

namespace {

static_assert(redstone_core::RedstoneCoreWorld<World>);
static_assert(redstone_core::RedstoneCoreWorld<FixedGridWorld<256, 256>>);

struct Box {
  Pos min;
  Pos max;
};

struct CoreTraceEvent {
  std::string kind;
  Pos pos{};
  std::string detail;
  bool operator==(const CoreTraceEvent &) const = default;
};

bool isCoreTraceKind(const std::string &kind) noexcept {
  return kind == "neighbor" || kind == "shape" || kind == "scheduled_tick" ||
         kind == "block_event" || kind == "neighbor_update_limit";
}

template <class Entry>
std::vector<CoreTraceEvent> filterTrace(const std::vector<Entry> &entries) {
  std::vector<CoreTraceEvent> out;
  for (const auto &e : entries) {
    if (isCoreTraceKind(e.kind)) {
      out.push_back(CoreTraceEvent{e.kind, e.pos, e.detail});
    }
  }
  return out;
}

template <std::size_t SizeX, std::size_t SizeZ>
class DualWorldHarness {
public:
  DualWorldHarness(int minY, int maxY, int originX, int originZ, Box watchBox,
                   int maxNeighborUpdates = 1000000, bool fullRedstonePack = false,
                   bool buildingDecorPack = false, bool fluidEnvPack = false,
                   bool plantFloraPack = false, bool mechanismSculkPack = false)
      : world(minY, maxY, maxNeighborUpdates),
        grid(minY, maxY, originX, originZ, maxNeighborUpdates),
        box_(watchBox) {
    if (fullRedstonePack && buildingDecorPack && fluidEnvPack &&
        plantFloraPack && mechanismSculkPack) {
      registerStandardBlocksPack(grid.behaviours());
    } else {
      if (fullRedstonePack) {
        redstone_sim::registerRedstoneFullPack(grid.behaviours());
      } else {
        redstone_core::registerRedstoneCorePack(grid.behaviours());
      }
      if (buildingDecorPack) {
        building_sim::registerBuildingDecorPack(grid.behaviours());
      }
      if (fluidEnvPack) {
        fluid_env_sim::registerFluidEnvPack(grid.behaviours());
      }
      if (plantFloraPack) {
        plant_sim::registerPlantFloraPack(grid.behaviours());
      }
      if (mechanismSculkPack) {
        mechanism_sculk_sim::registerMechanismSculkPack(grid.behaviours());
      }
    }
    grid.finalizeBehaviours();

    const int minCx = box_.min.x >> 4;
    const int maxCx = box_.max.x >> 4;
    const int minCz = box_.min.z >> 4;
    const int maxCz = box_.max.z >> 4;
    for (int cx = minCx - 1; cx <= maxCx + 1; ++cx) {
      for (int cz = minCz - 1; cz <= maxCz + 1; ++cz) {
        world.loadChunk(cx, cz);
      }
    }
    world.traceUpdates = true;
    grid.traceUpdates = true;
  }

  void setBlock(Pos p, BlockState state, int flags = BlockUpdateFlags::kAll,
                int limit = 512) {
    const bool wOk = world.setBlock(p, state, flags, limit);
    const bool gOk = grid.setBlock(p, state, flags, limit);
    assert(wOk == gOk);
    assertParity("setBlock");
  }

  void removeBlock(Pos p, bool movedByPiston = false) {
    const bool wOk = world.removeBlock(p, movedByPiston);
    const bool gOk = grid.removeBlock(p, movedByPiston);
    assert(wOk == gOk);
    assertParity("removeBlock");
  }

  void blockEvent(Pos p, const BlockRef &block, int type, int data) {
    world.blockEvent(p, block, type, data);
    grid.blockEvent(p, block, type, data);
    assertParity("blockEvent");
  }

  void placeWire(Pos p) {
    const BlockState ws = redstoneWirePlacementState(world, p);
    const BlockState gs = redstone_sim::redstoneWirePlacementStateT(grid, p);
    assert(ws == gs);
    setBlock(p, ws, 3);
  }

  void placeRepeater(Pos p, Direction outputDir, int delay = 1) {
    const BlockState ws =
        repeaterPlacementState(world, p, outputDir)
            .with(PropertyKind::Delay, static_cast<std::uint8_t>(delay));
    const BlockState gs =
        redstone_sim::repeaterPlacementStateT(grid, p, outputDir)
            .with(PropertyKind::Delay, static_cast<std::uint8_t>(delay));
    assert(ws == gs);
    assert(world.setBlock(p, ws, 3) == grid.setBlock(p, gs, 3));
    diodeSetPlacedBy(world, p, ws);
    redstone_sim::diodeSetPlacedByT(grid, p, gs);
    assertParity("placeRepeater");
  }

  void placeComparator(Pos p, Direction outputDir, bool subtract = false) {
    BlockState ws = comparatorPlacementState(outputDir);
    BlockState gs = redstone_sim::comparatorPlacementStateT(outputDir);
    if (subtract) {
      ws = ws.with(PropertyKind::Mode, std::uint8_t{1});
      gs = gs.with(PropertyKind::Mode, std::uint8_t{1});
    }
    assert(ws == gs);
    assert(world.setBlock(p, ws, 3) == grid.setBlock(p, gs, 3));
    diodeSetPlacedBy(world, p, ws);
    redstone_sim::diodeSetPlacedByT(grid, p, gs);
    assertParity("placeComparator");
  }

  void useLever(Pos p) {
    const bool wOk = leverUse(world, p, world.getBlock(p));
    const bool gOk = redstone_sim::leverUseT(grid, p, grid.getBlock(p));
    assert(wOk == gOk);
    assertParity("useLever");
  }

  void useComparator(Pos p) {
    const bool wOk = comparatorUse(world, p, world.getBlock(p));
    const bool gOk = redstone_sim::comparatorUseT(grid, p, grid.getBlock(p));
    assert(wOk == gOk);
    assertParity("useComparator");
  }

  void tick() {
    world.tick();
    grid.tick();
    assertParity("tick");
  }

  void tickN(int n) {
    for (int i = 0; i < n; ++i) {
      tick();
    }
  }

  std::vector<CoreTraceEvent> lastTrace;

  void assertParity(const char *phase) {
    assert(world.gameTime() == grid.gameTime());
    assert(world.scheduledTickCount() == grid.scheduledTickCount());
    assert(world.fluidTickCount() == grid.fluidTickCount());
    assert(world.blockEventCount() == grid.blockEventCount());

    auto canonicalTicks = [](std::vector<ScheduledTick> ticks) {
      std::vector<std::tuple<Pos, const Block *, std::int64_t, int>> out;
      out.reserve(ticks.size());
      for (const auto &t : ticks) {
        out.emplace_back(t.pos, t.block.block(), t.trigger, t.priority);
      }
      std::sort(out.begin(), out.end());
      return out;
    };
    const auto wt_ticks = canonicalTicks(world.scheduledTicks());
    const auto gt_ticks = canonicalTicks(grid.scheduledTicks());
    if (wt_ticks != gt_ticks) {
      std::cerr << "Scheduled tick mismatch during " << phase
                << " tick=" << world.gameTime() << "\n";
      for (const auto &[pos, blk, trig, prio] : wt_ticks) {
        std::cerr << "  world: (" << pos.x << "," << pos.y << "," << pos.z
                  << ") " << (blk ? blk->name() : "null") << " trigger=" << trig
                  << " prio=" << prio << "\n";
      }
      for (const auto &[pos, blk, trig, prio] : gt_ticks) {
        std::cerr << "  grid:  (" << pos.x << "," << pos.y << "," << pos.z
                  << ") " << (blk ? blk->name() : "null") << " trigger=" << trig
                  << " prio=" << prio << "\n";
      }
      assert(wt_ticks == gt_ticks);
    }

    auto canonicalFluidTicks =
        [](std::vector<std::pair<ScheduledTick, FluidRef>> ticks) {
          std::vector<std::tuple<Pos, const Fluid *, std::int64_t, int>> out;
          out.reserve(ticks.size());
          for (const auto &[t, f] : ticks) {
            out.emplace_back(t.pos, f.fluid(), t.trigger, t.priority);
          }
          std::sort(out.begin(), out.end());
          return out;
        };
    assert(canonicalFluidTicks(world.fluidTicks()) ==
           canonicalFluidTicks(grid.scheduledFluidTicks()));

    for (int x = box_.min.x; x <= box_.max.x; ++x) {
      for (int y = box_.min.y; y <= box_.max.y; ++y) {
        for (int z = box_.min.z; z <= box_.max.z; ++z) {
          const Pos p{x, y, z};
          const BlockState ws = world.getBlock(p);
          const BlockState gs = grid.getBlock(p);
          if (ws != gs) {
            std::cerr << "State mismatch at (" << x << "," << y << "," << z
                      << ") during " << phase << " tick=" << world.gameTime()
                      << " world=" << ws.name() << " grid=" << gs.name()
                      << "\n";
            assert(ws == gs);
          }
        }
      }
    }

    const auto wt = filterTrace(world.log);
    const auto gt = filterTrace(grid.log);
    if (wt != gt) {
      std::cerr << "Trace mismatch during " << phase
                << " tick=" << world.gameTime() << " worldLen=" << wt.size()
                << " gridLen=" << gt.size() << "\n";
      for (std::size_t i = 0; i < wt.size(); ++i) {
        std::cerr << "  world[" << i << "]=(" << wt[i].kind << ","
                  << wt[i].pos.x << "," << wt[i].pos.y << "," << wt[i].pos.z
                  << "," << wt[i].detail << ")\n";
      }
      for (std::size_t i = 0; i < gt.size(); ++i) {
        std::cerr << "  grid[" << i << "]=(" << gt[i].kind << ","
                  << gt[i].pos.x << "," << gt[i].pos.y << "," << gt[i].pos.z
                  << "," << gt[i].detail << ")\n";
      }
      assert(wt == gt);
    }
    lastTrace = wt;
    world.log.clear();
    grid.log.clear();
  }

  World world;
  FixedGridWorld<SizeX, SizeZ> grid;

private:
  Box box_;
};

void testScenario1RedstoneBlockAndLampDelay() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-4, 8, -2}, {4, 12, 4}});

  h.setBlock({0, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({-1, 10, 2}, Blocks::REDSTONE_LAMP.defaultState());

  // Power both lamps, then unpower, wait 2 ticks, re-power, unpower, tick 6.
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  h.setBlock({0, 10, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(litOf(h.grid.getBlock({0, 10, 0})));
  assert(litOf(h.grid.getBlock({-1, 10, 2})));

  h.setBlock({1, 10, 0}, airState());
  h.setBlock({0, 10, 2}, airState());
  h.tickN(2);
  assert(litOf(h.grid.getBlock({0, 10, 0})));

  // Re-power before 4-tick delay expires.
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  h.setBlock({0, 10, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(2);
  assert(litOf(h.grid.getBlock({0, 10, 0})));
  assert(litOf(h.grid.getBlock({-1, 10, 2})));

  // Unpower and let both turn off cleanly over 6 ticks.
  h.setBlock({1, 10, 0}, airState());
  h.setBlock({0, 10, 2}, airState());
  h.tickN(6);
  assert(!litOf(h.grid.getBlock({0, 10, 0})));
  assert(!litOf(h.grid.getBlock({-1, 10, 2})));
}

void testScenario2ObserverChainAcrossChunkBoundary() {
  // Crosses chunk boundary x=15 -> x=16.
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{13, 8, -1}, {20, 12, 9}});
  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");

  // Conductor path: trigger(14) -> obs1(15) -> obs2(16) -> stone(17) -> lamps.
  h.setBlock({15, 10, 0}, obsWest);
  h.setBlock({16, 10, 0}, obsWest);
  h.setBlock({17, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({17, 10, 1}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({18, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());

  // Non-conductor control path: trigger(14) -> obs1(15) -> obs2(16) -> glass(17) -> lamp.
  h.setBlock({15, 10, 6}, obsWest);
  h.setBlock({16, 10, 6}, obsWest);
  h.setBlock({17, 10, 6}, Blocks::GLASS.defaultState());
  h.setBlock({17, 10, 7}, Blocks::REDSTONE_LAMP.defaultState());

  // Trigger both branches.
  h.setBlock({14, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({14, 10, 6}, Blocks::STONE.defaultState());

  bool sawConductorLampLit = false;
  bool sawGlassLampLit = false;
  for (int t = 0; t < 12; ++t) {
    h.tick();
    sawConductorLampLit =
        sawConductorLampLit || litOf(h.grid.getBlock({17, 10, 1}));
    sawGlassLampLit = sawGlassLampLit || litOf(h.grid.getBlock({17, 10, 7}));
  }
  assert(sawConductorLampLit);
  assert(!sawGlassLampLit);
}

void testScenario3FacingObserverClockAndBoundary() {
  // Crosses x=-1 / x=0 boundary.
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-4, 8, -2}, {4, 12, 12}});
  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");
  const BlockState obsEast =
      Blocks::OBSERVER.defaultState().with("facing", "east");
  const BlockState obsWestPowered =
      obsWest.with(PropertyKind::Powered, std::uint8_t{1});

  // 1. Place powered=true observer at {-1, 10, 10} next to lamp at {0, 10, 10}.
  h.setBlock({0, 10, 10}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({-1, 10, 10}, obsWestPowered);
  assert(!poweredOf(h.grid.getBlock({-1, 10, 10})));

  // 2. Facing observer 2-tick clock at {-1, 10, 0} (east) & {0, 10, 0} (west),
  //    driving side lamps at {-2, 10, 0} and {1, 10, 0}.
  h.setBlock({-2, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({-1, 10, 0}, obsEast);
  h.setBlock({0, 10, 0}, obsWest);

  // Tick 8 ticks and advance until {0, 10, 0} is powered=true, verifying exact parity every tick.
  h.tickN(8);
  for (int extra = 0; extra < 4 && !poweredOf(h.grid.getBlock({0, 10, 0}));
       ++extra) {
    h.tick();
  }
  assert(poweredOf(h.grid.getBlock({0, 10, 0})));
  assert(h.grid.hasScheduledTick({0, 10, 0}, Blocks::OBSERVER));
  h.removeBlock({0, 10, 0});
  h.tickN(8);
}

void testScenario4NeighborUpdateLimitTruncation() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {2, 12, 2}},
                               /*maxNeighborUpdates=*/2);

  h.setBlock({-1, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 9, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 11, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 10, -1}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 10, 1}, Blocks::REDSTONE_LAMP.defaultState());

  // Placing REDSTONE_BLOCK enqueues 1 Multi entry (slot 1); each lit lamp
  // updates shape cascade / nested entries, hitting maxNeighborUpdates=2 and
  // emitting "neighbor_update_limit" identically on both backends.
  h.setBlock({0, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  int limitEvents = 0;
  for (const auto &entry : h.lastTrace) {
    if (entry.kind == "neighbor_update_limit") {
      ++limitEvents;
    }
  }
  assert(limitEvents >= 1);

  // Also inject a blockEvent on both backends and confirm identical "block_event"
  // dispatch trace and queue emptying on tick.
  h.blockEvent({0, 10, 0}, Blocks::REDSTONE_BLOCK, 1, 7);
  h.tick();
  bool sawBlockEvent = false;
  for (const auto &entry : h.lastTrace) {
    if (entry.kind == "block_event" && entry.pos == Pos{0, 10, 0} &&
        entry.detail == "minecraft:redstone_block") {
      sawBlockEvent = true;
    }
  }
  assert(sawBlockEvent);
  assert(h.world.blockEventCount() == 0u);
  assert(h.grid.blockEventCount() == 0u);
  h.tick();
}

void runThroughputDiagnostic() {
  constexpr int kClocks = 16;
  constexpr int kTicks = 500;
  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");
  const BlockState obsEast =
      Blocks::OBSERVER.defaultState().with("facing", "east");

  World world(0, 64);
  for (int cx = 0; cx <= 4; ++cx) {
    for (int cz = 0; cz <= 4; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
  FixedGridWorld<256, 256> grid(0, 64, 0, 0);
  redstone_core::registerRedstoneCorePack(grid.behaviours());
  grid.finalizeBehaviours();

  for (int i = 0; i < kClocks; ++i) {
    const int x = 4 + i * 3;
    world.setBlock({x, 10, 4}, Blocks::REDSTONE_LAMP.defaultState());
    world.setBlock({x + 1, 10, 4}, obsEast);
    world.setBlock({x + 2, 10, 4}, obsWest);

    grid.setBlock({x, 10, 4}, Blocks::REDSTONE_LAMP.defaultState());
    grid.setBlock({x + 1, 10, 4}, obsEast);
    grid.setBlock({x + 2, 10, 4}, obsWest);
  }

  const auto wStart = std::chrono::steady_clock::now();
  for (int t = 0; t < kTicks; ++t) {
    world.tick();
  }
  const auto wEnd = std::chrono::steady_clock::now();

  const auto gStart = std::chrono::steady_clock::now();
  for (int t = 0; t < kTicks; ++t) {
    grid.tick();
  }
  const auto gEnd = std::chrono::steady_clock::now();

  // Verify final states match after 500 un-traced ticks as well.
  assert(world.gameTime() == grid.gameTime());
  for (int i = 0; i < kClocks; ++i) {
    const int x = 4 + i * 3;
    assert(world.getBlock({x, 10, 4}) == grid.getBlock({x, 10, 4}));
    assert(world.getBlock({x + 1, 10, 4}) == grid.getBlock({x + 1, 10, 4}));
    assert(world.getBlock({x + 2, 10, 4}) == grid.getBlock({x + 2, 10, 4}));
  }

  const double worldMs =
      std::chrono::duration<double, std::milli>(wEnd - wStart).count();
  const double gridMs =
      std::chrono::duration<double, std::milli>(gEnd - gStart).count();
  std::cout << "[throughput] " << kClocks << " observer clocks x " << kTicks
            << " ticks: World=" << worldMs
            << " ms, FixedGridWorld<256,256>=" << gridMs << " ms\n";
}

void testScenario5FullRedstoneCircuitParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {16, 15, 16}},
                               1000000, /*fullRedstonePack=*/true);

  for (int x = -1; x <= 14; ++x) {
    for (int z = -1; z <= 14; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  // 1. Lever -> wire -> repeater (locked/unlocked by side repeater) -> stone -> copper bulb + iron door.
  h.setBlock({0, 10, 0},
             Blocks::LEVER.defaultState().with("face", "floor").with("facing", "east"));
  h.placeWire({1, 10, 0});
  h.placeWire({2, 10, 0});
  h.placeRepeater({3, 10, 0}, Direction::East, 2);
  // Side lock repeater at (3, 10, 1) facing north, controlled by wire at (3, 10, 2).
  h.placeRepeater({3, 10, 1}, Direction::North, 1);
  h.placeWire({3, 10, 2});
  h.setBlock({4, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({4, 10, -1}, Blocks::COPPER_BULB.defaultState());
  h.setBlock({4, 10, 1},
             Blocks::IRON_DOOR.defaultState().with("half", "lower").with("facing", "north"));
  h.setBlock({4, 11, 1},
             Blocks::IRON_DOOR.defaultState().with("half", "upper").with("facing", "north"));

  // Lock the repeater first, flip lever on, tick 6 -> repeater stays locked off.
  h.setBlock({3, 10, 3}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  h.useLever({0, 10, 0});
  h.tickN(6);
  assert(!poweredOf(h.grid.getBlock({3, 10, 0})));
  assert(!litOf(h.grid.getBlock({4, 10, -1})));
  assert(!openOf(h.grid.getBlock({4, 10, 1})));

  // Unlock repeater -> propagates through repeater -> lights copper bulb & opens iron door.
  h.setBlock({3, 10, 3}, airState());
  h.tickN(6);
  assert(poweredOf(h.grid.getBlock({3, 10, 0})));
  assert(litOf(h.grid.getBlock({4, 10, -1})));
  assert(openOf(h.grid.getBlock({4, 10, 1})));

  // Flip lever off and back on -> copper bulb toggles lit off on rising edge.
  h.useLever({0, 10, 0});
  h.tickN(6);
  assert(!openOf(h.grid.getBlock({4, 10, 1})));
  assert(litOf(h.grid.getBlock({4, 10, -1})));
  h.useLever({0, 10, 0});
  h.tickN(6);
  assert(!litOf(h.grid.getBlock({4, 10, -1})));

  // 2. Comparator reading Composter (compare -> subtract) through stone block.
  h.setBlock(
      {0, 10, 8},
      Blocks::COMPOSTER.defaultState().with(PropertyKind::Level, std::uint8_t{6}));
  h.setBlock({1, 10, 8}, Blocks::STONE.defaultState());
  h.placeComparator({2, 10, 8}, Direction::East, false);
  h.placeWire({3, 10, 8});
  h.setBlock(
      {2, 10, 6},
      Blocks::CAKE.defaultState().with(PropertyKind::Bites, std::uint8_t{6})); // output 2
  h.placeComparator({2, 10, 7}, Direction::South, false);
  h.tickN(6);
  assert(h.world.comparatorOutput({2, 10, 8}) == 6);
  assert(h.grid.comparatorOutput({2, 10, 8}) == 6);
  h.useComparator({2, 10, 8}); // subtract: 6 - 2 = 4
  assert(h.world.comparatorOutput({2, 10, 8}) == 4);
  assert(h.grid.comparatorOutput({2, 10, 8}) == 4);

  // 3. Torch burnout clock parity across 180 ticks.
  h.setBlock({10, 10, 10}, Blocks::STONE.defaultState());
  h.setBlock({10, 10, 9},
             Blocks::REDSTONE_WALL_TORCH.defaultState().with("facing", "north"));
  h.setBlock({10, 11, 9}, Blocks::STONE.defaultState());
  h.placeWire({10, 12, 9});
  h.placeWire({10, 11, 10});
  h.tickN(185);
}

void testScenario6BuildingDecorParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {22, 16, 14}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true);

  for (int x = -1; x <= 21; ++x) {
    for (int z = -1; z <= 13; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  // 1. Fence + Nether Brick Fence + Fence Gate (in_wall + redstone toggle).
  h.setBlock({0, 10, 0}, Blocks::OAK_FENCE.defaultState());
  h.setBlock({1, 10, 0}, Blocks::OAK_FENCE.defaultState());
  h.setBlock({2, 10, 0}, Blocks::NETHER_BRICK_FENCE.defaultState());
  h.setBlock({3, 10, 0},
             Blocks::OAK_FENCE_GATE.defaultState().with("facing", "north"));
  h.setBlock({4, 10, 0}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({3, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  h.setBlock({3, 11, 0}, airState());
  h.setBlock({4, 10, 0}, airState());

  // 2. Wall + Torch (WallPostOverride) + Stone (tall).
  h.setBlock({0, 10, 4}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({0, 10, 3}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({0, 10, 5}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({0, 11, 4}, Blocks::STONE.defaultState());
  h.setBlock({0, 11, 4}, Blocks::TORCH.defaultState());
  h.setBlock({0, 11, 4}, airState());

  // 3. Stairs inner/outer/straight transitions.
  h.setBlock({4, 10, 4},
             Blocks::OAK_STAIRS.defaultState().with("facing", "north"));
  h.setBlock({4, 10, 3},
             Blocks::OAK_STAIRS.defaultState().with("facing", "east"));
  h.setBlock({4, 10, 3}, airState());
  h.setBlock({4, 10, 5},
             Blocks::OAK_STAIRS.defaultState().with("facing", "west"));
  h.setBlock({4, 10, 5}, airState());

  // 4. Iron bars + glass pane + wall.
  h.setBlock({7, 10, 4}, Blocks::IRON_BARS.defaultState());
  h.setBlock({8, 10, 4}, Blocks::GLASS_PANE.defaultState());
  h.setBlock({9, 10, 4}, Blocks::COBBLESTONE_WALL.defaultState());

  // 5. Bed two-half break cascade.
  h.setBlock({11, 10, 0},
             Blocks::RED_BED.defaultState().with("facing", "north").with("part", "foot"));
  h.setBlock({11, 10, -1},
             Blocks::RED_BED.defaultState().with("facing", "north").with("part", "head"));
  h.removeBlock({11, 10, 0});

  // 6. Torch, wall torch, lantern (standing & hanging), ladder, standing & wall sign.
  h.setBlock({13, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({13, 11, 0}, Blocks::TORCH.defaultState());
  h.setBlock({14, 10, 0},
             Blocks::WALL_TORCH.defaultState().with("facing", "east"));
  h.setBlock({13, 10, 1},
             Blocks::LADDER.defaultState().with("facing", "south"));
  h.setBlock({13, 10, -1},
             Blocks::OAK_WALL_SIGN.defaultState().with("facing", "north"));
  h.removeBlock({13, 10, 0});

  h.setBlock({15, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({15, 11, 0}, Blocks::LANTERN.defaultState());
  h.setBlock({15, 13, 0}, Blocks::STONE.defaultState());
  h.setBlock({15, 12, 0},
             Blocks::LANTERN.defaultState().with("hanging", "true"));
  h.setBlock({16, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({16, 11, 0}, Blocks::OAK_SIGN.defaultState());
  h.removeBlock({15, 10, 0});
  h.removeBlock({15, 13, 0});
  h.removeBlock({16, 10, 0});

  // 7. Scaffolding: pillar + horizontal extension at y=11, then break top of pillar.
  h.setBlock({18, 10, 4}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({18, 11, 4}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({19, 11, 4}, Blocks::SCAFFOLDING.defaultState());
  h.tickN(2);
  assert(propertyValue(h.grid.getBlock({19, 11, 4}), PropertyKind::Distance) == 1);
  h.removeBlock({18, 11, 4});
  h.tickN(2);
  assert(h.grid.getBlock({19, 11, 4}).isAir());

  // 8. Lightning rod powered=true -> 8-tick reset & neighbor update parity.
  h.setBlock({18, 10, 8}, Blocks::STONE.defaultState());
  h.setBlock({19, 10, 8}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock(
      {18, 11, 8},
      Blocks::LIGHTNING_ROD.defaultState().with("facing", "up").with("powered", "true"));
  h.tickN(10);
}

void testScenario7FluidEnvParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 6, -2}, {30, 18, 30}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(20261);
  h.grid.random.setSeed(20261);

  for (int x = -1; x <= 29; ++x) {
    for (int z = -1; z <= 29; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  // 1. Water flow + BFS drop-off + infinite water source.
  h.setBlock({2, 9, 0}, airState());
  h.setBlock({2, 8, 0}, airState());
  h.setBlock({0, 10, 0}, Blocks::WATER.defaultState());
  // Boxed infinite water source at z=10 so water stays contained.
  for (int x = -1; x <= 3; ++x) {
    h.setBlock({x, 10, 9}, Blocks::SMOOTH_STONE.defaultState());
    h.setBlock({x, 10, 11}, Blocks::SMOOTH_STONE.defaultState());
  }
  h.setBlock({-1, 10, 10}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({3, 10, 10}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({0, 10, 10}, Blocks::WATER.defaultState());
  h.setBlock({2, 10, 10}, Blocks::WATER.defaultState());
  h.tickN(20);
  assert(fluidStateOf(h.grid.getBlock({1, 10, 10})).isSourceOfType(Fluids::water()));
  assert(fluidStateOf(h.grid.getBlock({2, 9, 0})).isFalling());

  // 2. Cobblestone generator + basalt generator.
  // Boxed 3x1 channel at z=0: lava at x=8 flows to x=7 in 30 ticks, then water at x=6
  // turns flowing lava at x=7 into COBBLESTONE.
  for (int x = 5; x <= 9; ++x) {
    h.setBlock({x, 10, -1}, Blocks::SMOOTH_STONE.defaultState());
    h.setBlock({x, 10, 1}, Blocks::SMOOTH_STONE.defaultState());
  }
  h.setBlock({5, 10, 0}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({9, 10, 0}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({8, 10, 0}, Blocks::LAVA.defaultState());
  h.tickN(35);
  h.setBlock({6, 10, 0}, Blocks::WATER.defaultState());
  h.tickN(5);
  assert(h.grid.getBlock({7, 10, 0}).is(Blocks::COBBLESTONE));

  h.setBlock({11, 9, 20}, Blocks::SOUL_SOIL.defaultState());
  h.setBlock({12, 10, 20}, Blocks::BLUE_ICE.defaultState());
  h.setBlock({11, 10, 20}, Blocks::LAVA.defaultState());
  assert(h.grid.getBlock({11, 10, 20}).is(Blocks::BASALT));

  // 3. Sponge absorption.
  for (int x = 14; x <= 16; ++x) {
    for (int z = 0; z <= 2; ++z) {
      h.setBlock({x, 10, z}, Blocks::WATER.defaultState());
      h.setBlock({x, 11, z}, Blocks::WATER.defaultState());
    }
  }
  h.setBlock({15, 11, 1}, Blocks::SPONGE.defaultState());
  assert(h.grid.getBlock({15, 11, 1}).is(Blocks::WET_SPONGE));

  // 4. Bubble columns (soul sand + magma block) inside glass/stone curb.
  for (int x = 18; x <= 22; ++x) {
    for (int z = 14; z <= 16; ++z) {
      if (z == 15 && (x == 19 || x == 21))
        continue;
      h.setBlock({x, 10, z}, Blocks::SMOOTH_STONE.defaultState());
      h.setBlock({x, 11, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }
  h.setBlock({19, 9, 15}, Blocks::SOUL_SAND.defaultState());
  h.setBlock({19, 10, 15}, Blocks::WATER.defaultState());
  h.setBlock({19, 11, 15}, Blocks::WATER.defaultState());
  h.setBlock({21, 9, 15}, Blocks::MAGMA_BLOCK.defaultState());
  h.setBlock({21, 10, 15}, Blocks::WATER.defaultState());
  h.setBlock({21, 11, 15}, Blocks::WATER.defaultState());
  h.tickN(22);
  assert(h.grid.getBlock({19, 11, 15}).is(Blocks::BUBBLE_COLUMN));
  assert(h.grid.getBlock({19, 11, 15}).getView("drag") == "false");
  assert(h.grid.getBlock({21, 11, 15}).is(Blocks::BUBBLE_COLUMN));
  assert(h.grid.getBlock({21, 11, 15}).getView("drag") == "true");

  // 5. Live coral drying out vs staying alive next to water.
  h.setBlock({0, 10, 24}, Blocks::TUBE_CORAL_BLOCK.defaultState());
  h.setBlock({1, 10, 24}, Blocks::STONE.defaultState()); // triggers CoralBlock::updateShape
  h.setBlock({10, 10, 24}, Blocks::WATER.defaultState());
  h.setBlock({11, 10, 24}, Blocks::BRAIN_CORAL_BLOCK.defaultState());

  // 6. Pointed dripstone shape update + detachment.
  h.setBlock({18, 15, 24}, Blocks::DRIPSTONE_BLOCK.defaultState());
  h.setBlock({18, 14, 24},
             Blocks::POINTED_DRIPSTONE.defaultState()
                 .with("vertical_direction", "down")
                 .with("thickness", "tip"));
  h.setBlock({18, 13, 24},
             Blocks::POINTED_DRIPSTONE.defaultState()
                 .with("vertical_direction", "down")
                 .with("thickness", "tip"));
  assert(h.grid.getBlock({18, 14, 24}).getView("thickness") == "frustum");
  h.removeBlock({18, 15, 24});

  h.tickN(110);
  assert(h.grid.getBlock({0, 10, 24}).is(Blocks::DEAD_TUBE_CORAL_BLOCK));
  assert(h.grid.getBlock({11, 10, 24}).is(Blocks::BRAIN_CORAL_BLOCK));
  assert(h.grid.getBlock({18, 14, 24}).isAir());
  assert(h.grid.getBlock({18, 13, 24}).isAir());

  // 7. Frogspawn hatch RNG parity between World and FixedGridWorld.
  {
    DualWorldHarness<32, 32> fh(0, 32, 0, 0, {{3, 8, 3}, {7, 12, 7}},
                                1000000, /*fullRedstonePack=*/true,
                                /*buildingDecorPack=*/true,
                                /*fluidEnvPack=*/true);
    fh.world.rules.randomTickSpeed = 0;
    fh.world.rules.advanceWeather = false;
    fh.world.rules.spawnMobs = false;
    fh.world.customSpawnersEnabled = false;
    fh.world.random.setSeed(26104);
    fh.grid.random.setSeed(26104);

    for (int x = 4; x <= 6; ++x) {
      for (int z = 4; z <= 6; ++z) {
        fh.setBlock({x, 8, z}, Blocks::SMOOTH_STONE.defaultState());
        if (x != 5 || z != 5) {
          fh.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
        }
      }
    }
    fh.setBlock({5, 9, 5}, Blocks::WATER.defaultState());
    fh.setBlock({5, 10, 5}, Blocks::FROGSPAWN.defaultState());
    assert(fh.world.random.nextInt() == fh.grid.random.nextInt());

    const auto frogTicks = fh.grid.scheduledTicks();
    assert(frogTicks.size() == 1);
    const int ticksUntilHatch =
        static_cast<int>(frogTicks[0].trigger - fh.grid.gameTime());
    assert(ticksUntilHatch >= 3600 && ticksUntilHatch < 12000);
    fh.tickN(ticksUntilHatch - 1);
    assert(!fh.grid.getBlock({5, 10, 5}).isAir());
    assert(fh.world.random.nextInt() == fh.grid.random.nextInt());

    Blocks::FROGSPAWN.tick(fh.world, {5, 10, 5}, fh.world.getBlock({5, 10, 5}),
                           fh.world.random);
    fh.grid.behaviours().tick(fh.grid, {5, 10, 5},
                              fh.grid.getBlock({5, 10, 5}));
    assert(fh.world.getBlock({5, 10, 5}).isAir());
    assert(fh.grid.getBlock({5, 10, 5}).isAir());
    assert(fh.world.entities.size() >= 2 && fh.world.entities.size() <= 5);
    assert(fh.world.random.nextInt() == fh.grid.random.nextInt());
  }
}

void testScenario8PlantFloraParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 6, -2}, {30, 18, 30}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(20261);
  h.grid.random.setSeed(20261);

  for (int x = -1; x <= 29; ++x) {
    for (int z = -1; z <= 29; ++z) {
      h.setBlock({x, 9, z}, Blocks::DIRT.defaultState());
    }
  }

  // 1. Farmland + Wheat: farmland covered by stone turns to dirt in 1 tick, breaking wheat above?
  // Also test farmland directly breaking wheat when turned to dirt.
  h.setBlock({0, 9, 0}, Blocks::FARMLAND.defaultState());
  h.setBlock({0, 10, 0}, Blocks::WHEAT.defaultState().with("age", "4"));
  h.setBlock({0, 9, 0}, Blocks::DIRT.defaultState());
  assert(h.grid.getBlock({0, 10, 0}).isAir());

  h.setBlock({2, 9, 0}, Blocks::FARMLAND.defaultState());
  h.setBlock({2, 10, 0}, Blocks::STONE.defaultState());
  h.tickN(1);
  assert(h.grid.getBlock({2, 9, 0}).is(Blocks::DIRT));

  // 2. Attached pumpkin stem reverts to PUMPKIN_STEM(age=7) when pumpkin broken.
  h.setBlock({5, 9, 0}, Blocks::FARMLAND.defaultState());
  h.setBlock({6, 10, 0}, Blocks::PUMPKIN.defaultState());
  h.setBlock({5, 10, 0},
             Blocks::ATTACHED_PUMPKIN_STEM.defaultState().with("facing", "east"));
  h.removeBlock({6, 10, 0});
  assert(h.grid.getBlock({5, 10, 0}).is(Blocks::PUMPKIN_STEM));
  assert(h.grid.getBlock({5, 10, 0}).getView("age") == "7");

  // 3. Sugar cane: boxed sand + water + 3-tall column, remove water -> 3-tick cascade.
  for (int x = 8; x <= 12; ++x) {
    for (int z = -1; z <= 1; ++z) {
      if (x == 10 && z == 0)
        continue;
      h.setBlock({x, 9, z}, Blocks::STONE.defaultState());
    }
  }
  h.setBlock({9, 9, 0}, Blocks::SAND.defaultState());
  h.setBlock({10, 9, 0}, Blocks::WATER.defaultState());
  h.setBlock({9, 10, 0}, Blocks::SUGAR_CANE.defaultState());
  h.setBlock({9, 11, 0}, Blocks::SUGAR_CANE.defaultState());
  h.setBlock({9, 12, 0}, Blocks::SUGAR_CANE.defaultState());
  h.setBlock({10, 9, 0}, Blocks::STONE.defaultState());
  h.setBlock({10, 10, 0}, Blocks::GLASS.defaultState());
  h.tickN(4);
  assert(h.grid.getBlock({9, 10, 0}).isAir());
  assert(h.grid.getBlock({9, 11, 0}).isAir());
  assert(h.grid.getBlock({9, 12, 0}).isAir());

  // 4. Cactus: sand + 2-tall cactus -> stone beside -> cascade.
  h.setBlock({14, 9, 0}, Blocks::SAND.defaultState());
  h.setBlock({14, 10, 0}, Blocks::CACTUS.defaultState());
  h.setBlock({14, 11, 0}, Blocks::CACTUS.defaultState());
  h.setBlock({15, 10, 0}, Blocks::STONE.defaultState());
  h.tickN(2);
  assert(h.grid.getBlock({14, 10, 0}).isAir());
  assert(h.grid.getBlock({14, 11, 0}).isAir());

  // 5. Bamboo: 2-tall bamboo on dirt -> remove dirt -> cascade.
  h.setBlock({18, 10, 0}, Blocks::BAMBOO.defaultState());
  h.setBlock({18, 11, 0}, Blocks::BAMBOO.defaultState());
  h.removeBlock({18, 9, 0});
  h.tickN(2);
  assert(h.grid.getBlock({18, 10, 0}).isAir());
  assert(h.grid.getBlock({18, 11, 0}).isAir());

  // 6. Double plant (TALL_GRASS): break dirt -> both halves break.
  h.setBlock({22, 10, 0}, Blocks::TALL_GRASS.defaultState().with("half", "lower"));
  h.setBlock({22, 11, 0}, Blocks::TALL_GRASS.defaultState().with("half", "upper"));
  h.removeBlock({22, 9, 0});
  assert(h.grid.getBlock({22, 10, 0}).isAir());
  assert(h.grid.getBlock({22, 11, 0}).isAir());

  // 7. Snowy grass block: place/remove SNOW above GRASS_BLOCK.
  h.setBlock({0, 9, 10}, Blocks::GRASS_BLOCK.defaultState());
  h.setBlock({0, 10, 10}, Blocks::SNOW.defaultState());
  assert(snowyOf(h.grid.getBlock({0, 9, 10})));
  h.removeBlock({0, 10, 10});
  assert(!snowyOf(h.grid.getBlock({0, 9, 10})));

  // 8. Huge mushroom: BROWN_MUSHROOM_BLOCK face-bit updateShape.
  h.setBlock({4, 10, 10}, Blocks::BROWN_MUSHROOM_BLOCK.defaultState());
  h.setBlock({5, 10, 10}, Blocks::BROWN_MUSHROOM_BLOCK.defaultState());
  assert(h.grid.getBlock({4, 10, 10}).getView("east") == "false");
  assert(h.grid.getBlock({5, 10, 10}).getView("west") == "false");

  // 9. Glow lichen multiface detachment.
  h.setBlock({8, 10, 10}, Blocks::STONE.defaultState());
  h.setBlock({9, 11, 10}, Blocks::STONE.defaultState());
  h.setBlock({9, 10, 10},
             Blocks::GLOW_LICHEN.defaultState()
                 .with("west", "true")
                 .with("up", "true"));
  h.removeBlock({8, 10, 10});
  assert(h.grid.getBlock({9, 10, 10}).getView("west") == "false");
  assert(h.grid.getBlock({9, 10, 10}).getView("up") == "true");
  h.removeBlock({9, 11, 10});
  assert(h.grid.getBlock({9, 10, 10}).isAir());

  // 10. Oak log + oak leaves distance cascade (1->3->5->7, 2->4->6->7 over 6 ticks).
  h.setBlock({14, 10, 10}, Blocks::OAK_LOG.defaultState());
  h.setBlock({15, 10, 10}, Blocks::OAK_LEAVES.defaultState().with("distance", "1"));
  h.setBlock({16, 10, 10}, Blocks::OAK_LEAVES.defaultState().with("distance", "2"));
  h.removeBlock({14, 10, 10});
  h.tickN(6);
  assert(h.grid.getBlock({15, 10, 10}).getView("distance") == "7");
  assert(h.grid.getBlock({16, 10, 10}).getView("distance") == "7");

  // 11. Eyeblossom night open + cascade parity.
  h.world.random.setSeed(99999);
  h.grid.random.setSeed(99999);
  h.world.setDayTime(14000);
  h.grid.setDayTime(14000);
  h.setBlock({20, 10, 10}, Blocks::CLOSED_EYEBLOSSOM.defaultState());
  h.setBlock({21, 10, 10}, Blocks::CLOSED_EYEBLOSSOM.defaultState());
  h.world.scheduleTick({20, 10, 10}, Blocks::CLOSED_EYEBLOSSOM, 1);
  h.grid.scheduleTick({20, 10, 10}, Blocks::CLOSED_EYEBLOSSOM, 1);
  h.assertParity("eyeblossomSchedule");
  h.tickN(15);
  assert(h.grid.getBlock({20, 10, 10}).is(Blocks::OPEN_EYEBLOSSOM));
  assert(h.grid.getBlock({21, 10, 10}).is(Blocks::OPEN_EYEBLOSSOM));
}

void testScenario9MechanismSculkParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 6, -2}, {30, 20, 30}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(20261);
  h.grid.random.setSeed(20261);

  for (int x = -1; x <= 29; ++x) {
    for (int z = -1; z <= 29; ++z) {
      h.setBlock({x, 9, z}, Blocks::STONE.defaultState());
    }
  }

  // 1. Composter 7 -> 8 after 20 ticks + comparator analog signal update.
  h.placeComparator({1, 10, 0}, Direction::East);
  h.setBlock({0, 10, 0}, Blocks::COMPOSTER.defaultState().with("level", "7"));
  h.tickN(2);
  assert(h.grid.getBlock({1, 10, 0}).getView("powered") == "true");
  h.tickN(20);
  assert(h.grid.getBlock({0, 10, 0}).getView("level") == "8");

  // 2. Nether portal breaks when obsidian frame loses a block.
  for (int x = 4; x <= 7; ++x) {
    h.setBlock({x, 10, 0}, Blocks::OBSIDIAN.defaultState());
    h.setBlock({x, 14, 0}, Blocks::OBSIDIAN.defaultState());
  }
  for (int y = 11; y <= 13; ++y) {
    h.setBlock({4, y, 0}, Blocks::OBSIDIAN.defaultState());
    h.setBlock({7, y, 0}, Blocks::OBSIDIAN.defaultState());
    h.setBlock({5, y, 0},
               Blocks::NETHER_PORTAL.defaultState().with("axis", "x"));
    h.setBlock({6, y, 0},
               Blocks::NETHER_PORTAL.defaultState().with("axis", "x"));
  }
  h.removeBlock({5, 14, 0});
  assert(h.grid.getBlock({5, 13, 0}).isAir());

  // 3. Snow layer support & break.
  h.setBlock({10, 9, 0}, Blocks::STONE.defaultState());
  h.setBlock({10, 10, 0}, Blocks::SNOW.defaultState().with("layers", "1"));
  h.removeBlock({10, 9, 0});
  assert(h.grid.getBlock({10, 10, 0}).isAir());

  // 4. Scaffolding onPlace / updateShape distance + collapse.
  h.setBlock({13, 10, 0}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({13, 11, 0}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({14, 11, 0}, Blocks::SCAFFOLDING.defaultState());
  h.tickN(2);
  assert(h.grid.getBlock({14, 11, 0}).getView("distance") == "1");
  h.removeBlock({13, 11, 0});
  h.tickN(2);
  assert(h.grid.getBlock({14, 11, 0}).isAir());

  // 5. BigDripleaf + stem + SmallDripleaf parity.
  h.setBlock({17, 9, 0}, Blocks::CLAY.defaultState());
  h.setBlock({17, 10, 0}, Blocks::BIG_DRIPLEAF_STEM.defaultState());
  h.setBlock({17, 11, 0},
             Blocks::BIG_DRIPLEAF.defaultState().with("tilt", "partial"));
  h.setBlock({18, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(h.grid.getBlock({17, 11, 0}).getView("tilt") == "none");
  h.removeBlock({17, 9, 0});
  h.tickN(2);
  assert(h.grid.getBlock({17, 10, 0}).isAir());

  h.setBlock({20, 9, 0}, Blocks::MOSS_BLOCK.defaultState());
  h.setBlock({20, 10, 0},
             Blocks::SMALL_DRIPLEAF.defaultState().with("half", "lower"));
  h.setBlock({20, 11, 0},
             Blocks::SMALL_DRIPLEAF.defaultState().with("half", "upper"));
  h.removeBlock({20, 9, 0});
  assert(h.grid.getBlock({20, 10, 0}).isAir());
  assert(h.grid.getBlock({20, 11, 0}).isAir());

  // 6. Lightning rod tick parity.
  h.setBlock({23, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({23, 11, 0},
             Blocks::LIGHTNING_ROD.defaultState()
                 .with("facing", "up")
                 .with("powered", "true"));
  h.tickN(10);
  assert(h.grid.getBlock({23, 11, 0}).getView("powered") == "false");

  // 7. Chest double-chest pairing parity.
  h.setBlock({0, 10, 10},
             Blocks::CHEST.defaultState()
                 .with("facing", "north")
                 .with("type", "single"));
  h.setBlock({1, 10, 10},
             Blocks::CHEST.defaultState()
                 .with("facing", "north")
                 .with("type", "right"));
  assert(h.grid.getBlock({0, 10, 10}).getView("type") == "left");
  h.removeBlock({1, 10, 10});
  assert(h.grid.getBlock({0, 10, 10}).getView("type") == "single");

  // 8. Hopper enabled toggle parity.
  h.setBlock({4, 10, 10}, Blocks::HOPPER.defaultState());
  h.setBlock({5, 10, 10}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(h.grid.getBlock({4, 10, 10}).getView("enabled") == "false");
  h.removeBlock({5, 10, 10});
  assert(h.grid.getBlock({4, 10, 10}).getView("enabled") == "true");

  // 9. Sculk sensor deactivation cycle + shrieker + catalyst + vein parity.
  h.setBlock({8, 10, 10}, Blocks::SCULK_SENSOR.defaultState());
  h.setBlock({8, 10, 10},
             Blocks::SCULK_SENSOR.defaultState()
                 .with("sculk_sensor_phase", "active")
                 .with("power", "9"));
  h.world.scheduleTick({8, 10, 10}, Blocks::SCULK_SENSOR, 1);
  h.grid.scheduleTick({8, 10, 10}, Blocks::SCULK_SENSOR, 1);
  h.tickN(1);
  assert(h.grid.getBlock({8, 10, 10}).getView("sculk_sensor_phase") == "cooldown");
  h.tickN(10);
  assert(h.grid.getBlock({8, 10, 10}).getView("sculk_sensor_phase") == "inactive");

  h.setBlock({12, 10, 10},
             Blocks::SCULK_SHRIEKER.defaultState().with("shrieking", "true"));
  h.world.scheduleTick({12, 10, 10}, Blocks::SCULK_SHRIEKER, 1);
  h.grid.scheduleTick({12, 10, 10}, Blocks::SCULK_SHRIEKER, 1);
  h.tickN(1);
  assert(h.grid.getBlock({12, 10, 10}).getView("shrieking") == "false");

  h.setBlock({14, 10, 10},
             Blocks::SCULK_CATALYST.defaultState().with("bloom", "true"));
  h.world.scheduleTick({14, 10, 10}, Blocks::SCULK_CATALYST, 1);
  h.grid.scheduleTick({14, 10, 10}, Blocks::SCULK_CATALYST, 1);
  h.tickN(1);
  assert(h.grid.getBlock({14, 10, 10}).getView("bloom") == "false");

  h.setBlock({16, 10, 10}, Blocks::STONE.defaultState());
  h.setBlock({17, 11, 10}, Blocks::STONE.defaultState());
  h.setBlock({17, 10, 10},
             Blocks::SCULK_VEIN.defaultState()
                 .with("west", "true")
                 .with("up", "true"));
  h.removeBlock({16, 10, 10});
  assert(h.grid.getBlock({17, 10, 10}).getView("west") == "false");
  assert(h.grid.getBlock({17, 10, 10}).getView("up") == "true");
  h.removeBlock({17, 11, 10});
  assert(h.grid.getBlock({17, 10, 10}).isAir());
}

void testScenario10ContainerStorageAndComparatorParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {22, 16, 16}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(10101);
  h.grid.random.setSeed(10101);

  for (int x = -1; x <= 20; ++x) {
    for (int z = -1; z <= 14; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  auto setBothContainerItem = [&](Pos pos, int slot, const ItemStack &stack) {
    auto wBe = h.world.containerEntity(pos);
    assert(wBe != nullptr);
    wBe->setItem(slot, stack);
    wBe->setChanged(h.world);
    assert(h.grid.setContainerItem(pos, slot, stack));
    h.assertParity("setContainerItem");
  };

  // 1. Single chest + comparator + redstone wire.
  h.setBlock({0, 10, 0}, Blocks::CHEST.defaultState().with("facing", "north"));
  h.placeComparator({1, 10, 0}, Direction::East);
  for (int x = 2; x <= 16; ++x)
    h.placeWire({x, 10, 0});

  setBothContainerItem({0, 10, 0}, 0, ItemStack(Items::STONE, 1));
  h.tickN(2);
  assert(h.grid.getBlock({2, 10, 0}).getView("power") == "1");
  assert(h.grid.getBlock({3, 10, 0}).getView("power") == "0");

  for (int i = 0; i < 27; ++i)
    setBothContainerItem({0, 10, 0}, i, ItemStack(Items::STONE, 64));
  h.tickN(2);
  assert(h.grid.getBlock({2, 10, 0}).getView("power") == "15");
  assert(h.grid.getBlock({16, 10, 0}).getView("power") == "1");

  // 2. Double chest + blocked above + unblocked + break drops.
  const BlockState wLeft = chestPlacementState(
      h.world, {0, 10, 4}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  const BlockState gLeft = sim::chestPlacementStateT(
      h.grid, {0, 10, 4}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(wLeft == gLeft);
  h.setBlock({0, 10, 4}, gLeft);

  const BlockState wRight = chestPlacementState(
      h.world, {1, 10, 4}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  const BlockState gRight = sim::chestPlacementStateT(
      h.grid, {1, 10, 4}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(wRight == gRight);
  h.setBlock({1, 10, 4}, gRight);

  h.placeComparator({2, 10, 4}, Direction::East);
  for (int x = 3; x <= 14; ++x)
    h.placeWire({x, 10, 4});

  for (int i = 0; i < 27; ++i)
    setBothContainerItem({1, 10, 4}, i, ItemStack(Items::STONE, 64));
  h.tickN(2);
  assert(h.grid.getBlock({3, 10, 4}).getView("power") == "8");

  // Solid block above left half blocks the entire double chest -> 0 when comparator updates.
  h.setBlock({0, 11, 4}, Blocks::STONE.defaultState());
  h.world.containerEntity({1, 10, 4})->setChanged(h.world);
  h.grid.setContainerChanged({1, 10, 4});
  h.assertParity("blockedChestNotify");
  h.tickN(2);
  assert(h.grid.getBlock({3, 10, 4}).getView("power") == "0");

  // Unblock -> restores to 8 when comparator updates.
  h.removeBlock({0, 11, 4});
  h.world.containerEntity({1, 10, 4})->setChanged(h.world);
  h.grid.setContainerChanged({1, 10, 4});
  h.assertParity("unblockedChestNotify");
  h.tickN(2);
  assert(h.grid.getBlock({3, 10, 4}).getView("power") == "8");

  // Break right half -> scatters 27*64 = 1728 stones on both backends, left becomes single.
  h.removeBlock({1, 10, 4});
  assert(h.grid.getBlock({0, 10, 4}).getView("type") == "single");
  const Aabb dropBox{0.0, 9.0, 3.0, 3.0, 12.0, 6.0};
  int worldDropped = 0;
  for (Entity *e : h.world.entitiesIn(dropBox)) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e))
      worldDropped += ie->item.count;
  }
  int gridDropped = 0;
  for (GridEntity *ge : h.grid.entitiesIn(dropBox)) {
    if (ge && ge->isItemEntity())
      gridDropped += ge->itemStack.count;
  }
  assert(worldDropped == 27 * 64);
  assert(gridDropped == 27 * 64);
}

void testScenario11ComposterAndBarrelStorageParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {16, 16, 16}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(20202);
  h.grid.random.setSeed(20202);

  for (int x = -1; x <= 14; ++x) {
    for (int z = -1; z <= 14; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  // 1. Composter level 0 -> 7 via guaranteed compostables -> 20 ticks -> level 8 + comparator output.
  h.setBlock({0, 10, 0}, Blocks::COMPOSTER.defaultState());
  h.placeComparator({1, 10, 0}, Direction::East);
  for (int x = 2; x <= 10; ++x)
    h.placeWire({x, 10, 0});

  for (int step = 0; step < 7; ++step) {
    const bool wInserted = sim::composterTryInsertItemT<
        World, sim::ContainerWorldTraits<World>>(
        h.world, {0, 10, 0}, h.world.getBlock({0, 10, 0}),
        ItemStack(Items::PUMPKIN_PIE, 1));
    const bool gInserted = sim::composterTryInsertItemT(
        h.grid, {0, 10, 0}, h.grid.getBlock({0, 10, 0}),
        ItemStack(Items::PUMPKIN_PIE, 1));
    assert(wInserted && gInserted);
    h.assertParity("composterInsert");
  }
  assert(h.grid.getBlock({0, 10, 0}).getView("level") == "7");
  assert(h.grid.hasScheduledTick({0, 10, 0}, Blocks::COMPOSTER));
  h.tickN(20);
  assert(h.grid.getBlock({0, 10, 0}).getView("level") == "8");
  h.tickN(2);
  assert(h.grid.getBlock({2, 10, 0}).getView("power") == "8");

  // Extract bone meal -> resets to level 0, comparator turns off.
  const ItemStack wBone = sim::composterTryExtractBoneMealT<
      World, sim::ContainerWorldTraits<World>>(
      h.world, {0, 10, 0}, h.world.getBlock({0, 10, 0}));
  const ItemStack gBone = sim::composterTryExtractBoneMealT(
      h.grid, {0, 10, 0}, h.grid.getBlock({0, 10, 0}));
  assert(wBone.is(Items::BONE_MEAL) && wBone.count == 1);
  assert(gBone.is(Items::BONE_MEAL) && gBone.count == 1);
  h.tickN(2);
  assert(h.grid.getBlock({2, 10, 0}).getView("power") == "0");

  // 2. Barrel + ShulkerBox comparator output parity.
  const BlockState barrel =
      barrelPlacementState(Blocks::BARREL.defaultState(), Direction::South);
  assert(barrel == sim::barrelPlacementStateT(Blocks::BARREL.defaultState(),
                                              Direction::South));
  h.setBlock({0, 10, 4}, barrel);
  h.placeComparator({1, 10, 4}, Direction::East);
  for (int x = 2; x <= 10; ++x)
    h.placeWire({x, 10, 4});

  for (int i = 0; i < 13; ++i) {
    h.world.containerEntity({0, 10, 4})->setItem(i, ItemStack(Items::STONE, 64));
    h.grid.containerAt({0, 10, 4})->inv.setItem(i, ItemStack(Items::STONE, 64));
  }
  h.world.containerEntity({0, 10, 4})->setItem(13, ItemStack(Items::STONE, 32));
  h.world.containerEntity({0, 10, 4})->setChanged(h.world);
  h.grid.containerAt({0, 10, 4})->inv.setItem(13, ItemStack(Items::STONE, 32));
  h.grid.setContainerChanged({0, 10, 4});
  h.assertParity("barrelSetItems");
  h.tickN(2);
  assert(h.grid.getBlock({2, 10, 4}).getView("power") == "8");

  // Shulker box parity (1 slot full of non-stackable sword -> signal 1).
  h.setBlock({0, 10, 8}, Blocks::SHULKER_BOX.defaultState());
  h.placeComparator({1, 10, 8}, Direction::East);
  h.placeWire({2, 10, 8});
  h.world.containerEntity({0, 10, 8})
      ->setItem(0, ItemStack(Items::DIAMOND_SWORD, 1));
  h.world.containerEntity({0, 10, 8})->setChanged(h.world);
  h.grid.setContainerItem({0, 10, 8}, 0, ItemStack(Items::DIAMOND_SWORD, 1));
  h.tickN(2);
  assert(h.grid.getBlock({2, 10, 8}).getView("power") == "1");
}

void testScenario12HopperChainDoubleChestAndLockParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {12, 16, 8}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(30303);
  h.grid.random.setSeed(30303);

  for (int x = -1; x <= 10; ++x)
    for (int z = -1; z <= 6; ++z)
      h.setBlock({x, 8, z}, Blocks::SMOOTH_STONE.defaultState());

  auto assertContainerAndHopperParity = [&](const std::vector<Pos> &containers,
                                            const std::vector<Pos> &hoppers) {
    for (Pos p : containers) {
      auto wBe = h.world.containerEntity(p);
      auto *gBe = h.grid.containerAt(p);
      assert(wBe != nullptr && gBe != nullptr);
      assert(wBe->containerSize() == gBe->inv.size());
      for (int s = 0; s < wBe->containerSize(); ++s) {
        assert(wBe->getItem(s) == gBe->inv.getItem(s));
      }
    }
    for (Pos p : hoppers) {
      auto wHop = hopperEntityAt(h.world, p);
      auto *gHop = h.grid.containerAt(p);
      assert(wHop != nullptr && gHop != nullptr);
      assert(wHop->cooldownTime == gHop->transferCooldown);
    }
  };

  // 1. Double chest at (3, 10, 0) [left] and (4, 10, 0) [right], facing north.
  const BlockState wLeft = chestPlacementState(
      h.world, {3, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  const BlockState gLeft = sim::chestPlacementStateT(
      h.grid, {3, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(wLeft == gLeft);
  h.setBlock({3, 10, 0}, gLeft);

  const BlockState wRight = chestPlacementState(
      h.world, {4, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  const BlockState gRight = sim::chestPlacementStateT(
      h.grid, {4, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(wRight == gRight);
  h.setBlock({4, 10, 0}, gRight);

  // 2. 3-hopper chain (0,10,0) -> (1,10,0) -> (2,10,0) -> double chest (3,10,0)|(4,10,0),
  // plus pulling hopper underneath left half at (3,9,0) and comparator reading chest.
  const BlockState eastHopper =
      Blocks::HOPPER.defaultState().with("facing", "east");
  h.setBlock({0, 10, 0}, eastHopper);
  h.setBlock({1, 10, 0}, eastHopper);
  h.setBlock({2, 10, 0}, eastHopper);
  h.setBlock({3, 9, 0}, Blocks::HOPPER.defaultState().with("facing", "down"));
  h.setBlock({2, 9, 0}, Blocks::CHEST.defaultState());
  h.setBlock({3, 9, 0}, Blocks::HOPPER.defaultState().with("facing", "west"));

  // Pre-fill right half slots 0..25 with 64-stacks, leaving right[26] and left[0..26] open.
  for (int s = 0; s < 26; ++s) {
    h.world.containerEntity({4, 10, 0})->setItem(s, ItemStack(Items::STONE, 64));
    h.grid.containerAt({4, 10, 0})->inv.setItem(s, ItemStack(Items::STONE, 64));
  }
  h.world.containerEntity({4, 10, 0})->setChanged(h.world);
  h.grid.setContainerChanged({4, 10, 0});
  h.assertParity("prefillDoubleChest");

  // Lock (3,9,0) pull hopper initially so items accumulate in double chest first.
  h.setBlock({3, 9, 1}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(h.grid.getBlock({3, 9, 0}).getView("enabled") == "false");

  // Load 4 items into hopper (0,10,0): verify exact tick-by-tick cooldown & slot parity.
  h.world.containerEntity({0, 10, 0})->setItem(0, ItemStack(Items::IRON_INGOT, 4));
  h.world.containerEntity({0, 10, 0})->setChanged(h.world);
  h.grid.setContainerItem({0, 10, 0}, 0, ItemStack(Items::IRON_INGOT, 4));
  h.assertParity("loadChain");

  const std::vector<Pos> allContainers{
      {0, 10, 0}, {1, 10, 0}, {2, 10, 0}, {3, 10, 0},
      {4, 10, 0}, {3, 9, 0},  {2, 9, 0}};
  const std::vector<Pos> allHoppers{
      {0, 10, 0}, {1, 10, 0}, {2, 10, 0}, {3, 9, 0}};

  for (int t = 0; t < 20; ++t) {
    h.tick();
    assertContainerAndHopperParity(allContainers, allHoppers);
  }

  // Lock middle hopper (2,10,0) for 10 ticks, verify flow halts, then unlock!
  h.setBlock({2, 10, 1}, Blocks::REDSTONE_BLOCK.defaultState());
  for (int t = 0; t < 10; ++t) {
    h.tick();
    assertContainerAndHopperParity(allContainers, allHoppers);
  }
  h.removeBlock({2, 10, 1});
  // Also unlock bottom pull hopper (3,9,0) to extract in exact 0..53 order into (2,9,0)!
  h.removeBlock({3, 9, 1});
  for (int t = 0; t < 50; ++t) {
    h.tick();
    assertContainerAndHopperParity(allContainers, allHoppers);
  }
  assert(h.grid.containerAt({2, 9, 0})->inv.getItem(0).count > 0);
}

void testScenario13ImpulseSvSorterAndItemSuctionParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {16, 16, 8}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(40404);
  h.grid.random.setSeed(40404);

  for (int x = -2; x <= 14; ++x)
    for (int z = -1; z <= 6; ++z)
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // 1. Exact 1-wide tileable impulseSV item sorter.
  h.setBlock({0, 10, 2}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({0, 10, 4}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({0, 10, 1}, Blocks::REDSTONE_WALL_TORCH.defaultState()
                               .with("facing", "north")
                               .with("lit", "true"));
  h.placeRepeater({0, 10, 3}, Direction::North, 1);

  h.setBlock({0, 11, 1}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({0, 11, 2}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({0, 11, 3}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({1, 11, 0}, Blocks::CHEST.defaultState());
  h.setBlock({0, 11, 0}, Blocks::HOPPER.defaultState().with("facing", "east"));
  h.placeWire({0, 11, 4});

  h.setBlock({0, 12, 0}, Blocks::HOPPER.defaultState().with("facing", "north"));
  h.placeComparator({0, 12, 1}, Direction::South);
  h.placeWire({0, 12, 2});
  h.placeWire({0, 12, 3});

  // Load filter hopper: 41 diamonds + 4 sticks.
  auto setBothItem = [&](Pos p, int slot, const ItemStack &st) {
    h.world.containerEntity(p)->setItem(slot, st);
    h.world.containerEntity(p)->setChanged(h.world);
    h.grid.setContainerItem(p, slot, st);
    h.assertParity("setBothItem");
  };
  setBothItem({0, 12, 0}, 0, ItemStack(Items::DIAMOND, 41));
  setBothItem({0, 12, 0}, 1, ItemStack(Items::STICK, 1));
  setBothItem({0, 12, 0}, 2, ItemStack(Items::STICK, 1));
  setBothItem({0, 12, 0}, 3, ItemStack(Items::STICK, 1));
  setBothItem({0, 12, 0}, 4, ItemStack(Items::STICK, 1));
  h.tickN(6);
  assert(h.grid.getBlock({0, 11, 0}).getView("enabled") == "false");

  // Top stream: (-1,13,0) -> (0,13,0) -> OverflowChest (1,13,0).
  h.setBlock({1, 13, 0}, Blocks::CHEST.defaultState());
  h.setBlock({0, 13, 0}, Blocks::HOPPER.defaultState().with("facing", "east"));
  h.setBlock({-1, 13, 0}, Blocks::HOPPER.defaultState().with("facing", "east"));
  setBothItem({-1, 13, 0}, 0, ItemStack(Items::EMERALD, 6));
  setBothItem({-1, 13, 0}, 1, ItemStack(Items::DIAMOND, 6));

  // 2. Dropped ItemEntity suction parity (open hopper, stone-blocked, beehive-nonblocking).
  h.setBlock({8, 10, 0}, Blocks::HOPPER.defaultState().with("facing", "down"));
  h.setBlock({10, 10, 0}, Blocks::HOPPER.defaultState().with("facing", "down"));
  h.setBlock({10, 11, 0}, Blocks::STONE.defaultState());
  h.setBlock({12, 10, 0}, Blocks::HOPPER.defaultState().with("facing", "down"));
  h.setBlock({12, 11, 0}, Blocks::BEEHIVE.defaultState());

  auto spawnBothItem = [&](Vec3 pos, const ItemStack &st) {
    h.world.addEntity(std::make_shared<ItemEntity>(h.world, pos, st, Vec3{},
                                                   RestoreFromStorageTag{}));
    h.grid.spawnItemEntity(pos, st, Vec3{}, 0);
  };
  spawnBothItem({8.5, 11.2, 0.5}, ItemStack(Items::GOLD_INGOT, 3));
  spawnBothItem({10.5, 12.05, 0.5}, ItemStack(Items::REDSTONE, 2));
  spawnBothItem({12.5, 11.5, 0.5}, ItemStack(Items::LAPIS_LAZULI, 4));

  for (int t = 0; t < 180; ++t) {
    h.tick();
    for (Pos p : std::vector<Pos>{{0, 12, 0}, {0, 11, 0}, {1, 11, 0},
                                  {1, 13, 0}, {8, 10, 0}, {10, 10, 0},
                                  {12, 10, 0}}) {
      auto wBe = h.world.containerEntity(p);
      auto *gBe = h.grid.containerAt(p);
      assert(wBe != nullptr && gBe != nullptr);
      for (int s = 0; s < wBe->containerSize(); ++s) {
        assert(wBe->getItem(s) == gBe->inv.getItem(s));
      }
    }
  }

  assert(h.grid.containerAt({0, 12, 0})->inv.getItem(0).count == 41);
  assert(h.grid.containerAt({1, 11, 0})->inv.getItem(0).is(Items::DIAMOND));
  assert(h.grid.containerAt({1, 11, 0})->inv.getItem(0).count == 5);
  assert(h.grid.containerAt({0, 11, 0})->inv.getItem(0).is(Items::DIAMOND));
  assert(h.grid.containerAt({0, 11, 0})->inv.getItem(0).count == 1);
  assert(h.grid.containerAt({1, 13, 0})->inv.getItem(0).is(Items::EMERALD));
  assert(h.grid.containerAt({1, 13, 0})->inv.getItem(0).count == 6);

  assert(h.grid.containerAt({8, 10, 0})->inv.getItem(0).is(Items::GOLD_INGOT));
  assert(h.grid.containerAt({8, 10, 0})->inv.getItem(0).count == 3);
  assert(h.grid.containerAt({10, 10, 0})->inv.isEmpty());
  assert(
      h.grid.containerAt({12, 10, 0})->inv.getItem(0).is(Items::LAPIS_LAZULI));
  assert(h.grid.containerAt({12, 10, 0})->inv.getItem(0).count == 4);
}

void testScenario14DropperElevatorDoubleChestAndEjectionParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {12, 18, 8}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(50505);
  h.grid.random.setSeed(50505);

  for (int x = -2; x <= 10; ++x)
    for (int z = -2; z <= 6; ++z)
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  auto setBothItem = [&](Pos p, int slot, const ItemStack &st) {
    h.world.containerEntity(p)->setItem(slot, st);
    h.world.containerEntity(p)->setChanged(h.world);
    h.grid.setContainerItem(p, slot, st);
    h.assertParity("setBothItem");
  };

  auto assertContainerParity = [&](const std::vector<Pos> &positions) {
    for (Pos p : positions) {
      auto wBe = h.world.containerEntity(p);
      auto *gBe = h.grid.containerAt(p);
      assert(wBe != nullptr && gBe != nullptr);
      assert(wBe->containerSize() == gBe->inv.size());
      for (int s = 0; s < wBe->containerSize(); ++s) {
        assert(wBe->getItem(s) == gBe->inv.getItem(s));
      }
    }
  };

  // 1. 3-dropper vertical item elevator -> double chest at (0,13,0)|(1,13,0).
  const BlockState upDropper =
      Blocks::DROPPER.defaultState().with("facing", "up");
  h.setBlock({0, 10, 0}, upDropper);
  h.setBlock({0, 11, 0}, upDropper);
  h.setBlock({0, 12, 0}, upDropper);

  const BlockState wLeft = chestPlacementState(
      h.world, {0, 13, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  const BlockState gLeft = sim::chestPlacementStateT(
      h.grid, {0, 13, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(wLeft == gLeft);
  h.setBlock({0, 13, 0}, gLeft);

  const BlockState wRight = chestPlacementState(
      h.world, {1, 13, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  const BlockState gRight = sim::chestPlacementStateT(
      h.grid, {1, 13, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(wRight == gRight);
  h.setBlock({1, 13, 0}, gRight);

  for (int s = 0; s < 26; ++s)
    setBothItem({1, 13, 0}, s, ItemStack(Items::STONE, 64));
  setBothItem({0, 10, 0}, 0, ItemStack(Items::DIAMOND, 2));

  const std::vector<Pos> tracked{
      {0, 10, 0}, {0, 11, 0}, {0, 12, 0}, {0, 13, 0}, {1, 13, 0}};

  // Pulse each stage upward twice.
  for (int itemIdx = 0; itemIdx < 2; ++itemIdx) {
    for (int y = 10; y <= 12; ++y) {
      h.setBlock({-1, y, 0}, Blocks::REDSTONE_BLOCK.defaultState());
      h.tickN(4);
      assertContainerParity(tracked);
      h.setBlock({-1, y, 0}, Blocks::AIR.defaultState());
    }
  }
  assert(h.grid.containerAt({1, 13, 0})->inv.getItem(26).is(Items::DIAMOND));
  assert(h.grid.containerAt({1, 13, 0})->inv.getItem(26).count == 2);

  // Fill remaining chest slots completely -> dropper must NOT eject into air!
  for (int s = 0; s < 27; ++s)
    setBothItem({0, 13, 0}, s, ItemStack(Items::STONE, 64));
  setBothItem({1, 13, 0}, 26, ItemStack(Items::STONE, 64));
  setBothItem({0, 12, 0}, 0, ItemStack(Items::EMERALD, 1));
  h.setBlock({-1, 12, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  assertContainerParity(tracked);
  assert(h.grid.containerAt({0, 12, 0})->inv.getItem(0).is(Items::EMERALD));
  assert(h.grid.gridEntityCount() == 0);

  // 2. Dropper consecutive multi-dispense (3 ejections without re-seeding):
  //    verify exact deltaMovement, position, and pickupDelay == 0 parity.
  h.world.random.setSeed(77777);
  h.grid.random.setSeed(77777);
  const Pos ejectPos{5, 10, 2};
  h.setBlock(ejectPos, Blocks::DROPPER.defaultState().with("facing", "east"));
  setBothItem(ejectPos, 0, ItemStack(Items::GOLD_INGOT, 3));
  const Aabb ejectBox{5.0, 9.0, 1.0, 8.0, 12.0, 4.0};
  auto vecExact = [](const Vec3 &a, const Vec3 &b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
  };
  std::vector<int> seenWIds;
  std::vector<int> seenGIds;
  for (int shot = 0; shot < 3; ++shot) {
    h.setBlock({4, 10, 2}, Blocks::REDSTONE_BLOCK.defaultState());
    h.tickN(4);
    assertContainerParity({ejectPos});
    assert(h.grid.containerAt(ejectPos)->inv.getItem(0).count == 2 - shot);

    const ItemEntity *wDrop = nullptr;
    for (Entity *e : h.world.entitiesIn(ejectBox)) {
      if (auto *ie = dynamic_cast<const ItemEntity *>(e);
          ie &&
          std::find(seenWIds.begin(), seenWIds.end(), ie->id) ==
              seenWIds.end()) {
        wDrop = ie;
      }
    }
    const GridEntity *gDrop = nullptr;
    for (GridEntity *ge : h.grid.entitiesIn(ejectBox)) {
      if (ge && ge->isItemEntity() &&
          std::find(seenGIds.begin(), seenGIds.end(), ge->id) ==
              seenGIds.end()) {
        gDrop = ge;
      }
    }
    assert(wDrop != nullptr && gDrop != nullptr);
    seenWIds.push_back(wDrop->id);
    seenGIds.push_back(gDrop->id);
    assert(wDrop->item == gDrop->itemStack);
    assert(wDrop->pickupDelay == 0 && gDrop->pickupDelay == 0);
    assert(vecExact(wDrop->oldPosition, gDrop->oldPosition));
    assert(vecExact(wDrop->position, gDrop->position));
    assert(vecExact(wDrop->deltaMovement, gDrop->deltaMovement));

    h.setBlock({4, 10, 2}, Blocks::AIR.defaultState());
    h.tickN(1);
  }
  assert(h.grid.containerAt(ejectPos)->inv.isEmpty());
}

void testScenario15DispenserBucketTntQcAndShulkerParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {16, 18, 16}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(60606);
  h.grid.random.setSeed(60606);

  for (int x = -2; x <= 14; ++x)
    for (int z = -2; z <= 14; ++z)
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  auto setBothItem = [&](Pos p, int slot, const ItemStack &st) {
    h.world.containerEntity(p)->setItem(slot, st);
    h.world.containerEntity(p)->setChanged(h.world);
    h.grid.setContainerItem(p, slot, st);
    h.assertParity("setBothItem");
  };

  auto assertDispenserParity = [&](Pos p) {
    auto wBe = h.world.containerEntity(p);
    auto *gBe = h.grid.containerAt(p);
    assert(wBe != nullptr && gBe != nullptr);
    for (int s = 0; s < wBe->containerSize(); ++s) {
      assert(wBe->getItem(s) == gBe->inv.getItem(s));
    }
  };

  // 1. Dispenser water bucket toggle parity.
  const Pos bucketDisp{2, 10, 2};
  h.setBlock(bucketDisp,
             Blocks::DISPENSER.defaultState().with("facing", "east"));
  // Contain water with walls so it stays a clean source check.
  h.setBlock({4, 10, 2}, Blocks::STONE.defaultState());
  h.setBlock({3, 10, 1}, Blocks::STONE.defaultState());
  h.setBlock({3, 10, 3}, Blocks::STONE.defaultState());
  setBothItem(bucketDisp, 0, ItemStack(Items::WATER_BUCKET, 1));

  h.setBlock({1, 10, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  assertDispenserParity(bucketDisp);
  assert(h.grid.getBlock({3, 10, 2}).is(Blocks::WATER));
  assert(h.grid.containerAt(bucketDisp)->inv.getItem(0).is(Items::BUCKET));
  h.setBlock({1, 10, 2}, Blocks::AIR.defaultState());

  h.setBlock({1, 10, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  assertDispenserParity(bucketDisp);
  assert(h.grid.getBlock({3, 10, 2}).isAir());
  assert(
      h.grid.containerAt(bucketDisp)->inv.getItem(0).is(Items::WATER_BUCKET));

  // 2. Dispenser TNT spawn parity (exact position, velocity, fuse).
  h.world.random.setSeed(80808);
  h.grid.random.setSeed(80808);
  const Pos tntDisp{2, 10, 6};
  h.setBlock(tntDisp, Blocks::DISPENSER.defaultState().with("facing", "east"));
  setBothItem(tntDisp, 0, ItemStack(Items::TNT, 1));
  h.setBlock({1, 10, 6}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  assertDispenserParity(tntDisp);
  assert(h.grid.containerAt(tntDisp)->inv.isEmpty());

  const Aabb tntBox{2.0, 9.0, 5.0, 5.0, 12.0, 8.0};
  const PrimedTnt *wTnt = nullptr;
  for (Entity *e : h.world.entitiesIn(tntBox)) {
    if (auto *pt = dynamic_cast<const PrimedTnt *>(e))
      wTnt = pt;
  }
  const GridEntity *gTnt = nullptr;
  for (GridEntity *ge : h.grid.entitiesIn(tntBox)) {
    if (ge && ge->kind == GridEntityKind::PrimedTnt)
      gTnt = ge;
  }
  auto vecExact = [](const Vec3 &a, const Vec3 &b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
  };
  assert(wTnt != nullptr && gTnt != nullptr);
  assert(wTnt->fuse == gTnt->fuse && gTnt->fuse == 79);
  assert(vecExact(wTnt->position, gTnt->position));
  assert(vecExact(wTnt->deltaMovement, gTnt->deltaMovement));

  // 3. Dispenser QC (quasi-connectivity) trigger parity.
  const Pos qcDisp{8, 10, 2};
  h.setBlock(qcDisp, Blocks::DISPENSER.defaultState().with("facing", "east"));
  setBothItem(qcDisp, 0, ItemStack(Items::FLINT_AND_STEEL, 1));
  h.setBlock({9, 11, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(h.grid.getBlock(qcDisp).getView("triggered") == "false");
  // Trigger neighbor update at qcDisp via diagonal/adjacent non-powering block.
  h.setBlock({8, 10, 3}, Blocks::STONE.defaultState());
  assert(h.grid.getBlock(qcDisp).getView("triggered") == "true");
  h.tickN(4);
  assertDispenserParity(qcDisp);
  assert(h.grid.getBlock({9, 10, 2}).is(Blocks::FIRE));
  assert(h.grid.containerAt(qcDisp)->inv.getItem(0).damageValue() == 1);

  // 4. Dispenser shulker box placement & blocked failure parity.
  const Pos shulkerDisp{8, 10, 10};
  h.setBlock(shulkerDisp,
             Blocks::DISPENSER.defaultState().with("facing", "east"));
  ItemComponentData scomp;
  auto &sitems = scomp.getOrEmplace<ComponentId::Container>();
  sitems.resize(27);
  sitems[0] = ItemStack(Items::REDSTONE, 5);
  setBothItem(
      shulkerDisp, 0,
      withItemComponents(ItemStack(Items::RED_SHULKER_BOX, 1), std::move(scomp)));

  h.setBlock({7, 10, 10}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  assertDispenserParity(shulkerDisp);
  assert(h.grid.getBlock({9, 10, 10}).is(Blocks::RED_SHULKER_BOX));
  assert(h.grid.getBlock({9, 10, 10}).getView("facing") == "up");
  {
    auto wShulk = h.world.containerEntity({9, 10, 10});
    auto *gShulk = h.grid.containerAt({9, 10, 10});
    assert(wShulk && gShulk);
    assert(wShulk->getItem(0) == gShulk->inv.getItem(0));
    assert(gShulk->inv.getItem(0).is(Items::REDSTONE) &&
           gShulk->inv.getItem(0).count == 5);
  }
  h.setBlock({7, 10, 10}, Blocks::AIR.defaultState());
  setBothItem(shulkerDisp, 0, ItemStack(Items::BLUE_SHULKER_BOX, 1));
  h.setBlock({7, 10, 10}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  assertDispenserParity(shulkerDisp);
  assert(h.grid.getBlock({9, 10, 10}).is(Blocks::RED_SHULKER_BOX));
  assert(h.grid.containerAt(shulkerDisp)
             ->inv.getItem(0)
             .is(Items::BLUE_SHULKER_BOX));
}

void testScenario16CrafterParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {12, 16, 12}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(70707);
  h.grid.random.setSeed(70707);

  // Plug vanilla-equivalent recipes into FixedGridWorld for Scenario 16.
  h.grid.setCraftingMatcher(
      [](std::span<const ItemStack> slots)
          -> std::optional<sim::SimCraftingMatch> {
        if (slots.size() < 9)
          return std::nullopt;
        // 2 iron ingots in slots 0,1 (rest empty) -> heavy_weighted_pressure_plate
        if (slots[0].is(Items::IRON_INGOT) && slots[1].is(Items::IRON_INGOT)) {
          bool restEmpty = true;
          for (int i = 2; i < 9; ++i) {
            if (!slots[static_cast<std::size_t>(i)].empty()) {
              restEmpty = false;
              break;
            }
          }
          if (restEmpty) {
            return sim::SimCraftingMatch{
                ItemStack(Items::HEAVY_WEIGHTED_PRESSURE_PLATE, 1), {}};
          }
        }
        // 9 gold ingots -> gold_block
        bool allGold = true;
        for (int i = 0; i < 9; ++i) {
          if (!slots[static_cast<std::size_t>(i)].is(Items::GOLD_INGOT)) {
            allGold = false;
            break;
          }
        }
        if (allGold) {
          return sim::SimCraftingMatch{ItemStack(Items::GOLD_BLOCK, 1), {}};
        }
        return std::nullopt;
      });

  for (int x = -2; x <= 10; ++x)
    for (int z = -2; z <= 10; ++z)
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  auto assertContainerParity = [&](Pos p) {
    auto wBe = h.world.containerEntity(p);
    auto *gBe = h.grid.containerAt(p);
    assert(wBe != nullptr && gBe != nullptr);
    assert(wBe->containerSize() == gBe->inv.size());
    for (int s = 0; s < wBe->containerSize(); ++s) {
      assert(wBe->getItem(s) == gBe->inv.getItem(s));
    }
  };

  // Place Crafter facing east into Chest + Comparator reading Crafter on north side.
  const Pos crafterPos{2, 10, 2};
  const Pos chestPos{3, 10, 2};
  const Pos compPos{2, 10, 1};
  const Pos wirePos{2, 10, 0};
  const Pos powerPos{1, 10, 2};

  const BlockState wPlaced = crafterPlacementState(
      h.world, crafterPos, Blocks::CRAFTER.defaultState(), Direction::West,
      Direction::East);
  const BlockState gPlaced = sim::crafterPlacementStateT(
      h.grid, crafterPos, Blocks::CRAFTER.defaultState(), Direction::West,
      Direction::East);
  assert(wPlaced == gPlaced);
  assert(gPlaced.getView("orientation") == "east_up");

  h.setBlock(crafterPos, gPlaced);
  h.setBlock(chestPos, Blocks::CHEST.defaultState());
  h.placeComparator(compPos, Direction::North);
  h.placeWire(wirePos);

  // Disable slots 2..8 in both backends -> comparator signal == 7!
  auto wCrafter = crafterEntityAt(h.world, crafterPos);
  assert(wCrafter != nullptr);
  for (int s = 2; s < 9; ++s) {
    wCrafter->setSlotState(h.world, s, false);
    assert(h.grid.setCrafterSlotState(crafterPos, s, false));
  }
  h.tickN(2);
  assert(h.grid.getBlock(wirePos).getView("power") == "7");

  // Load 2x2 iron ingots into slots 0,1 -> comparator signal == 9.
  wCrafter->setItem(0, ItemStack(Items::IRON_INGOT, 2));
  wCrafter->setItem(1, ItemStack(Items::IRON_INGOT, 2));
  wCrafter->setChanged(h.world);
  h.grid.containerAt(crafterPos)->inv.setItem(0, ItemStack(Items::IRON_INGOT, 2));
  h.grid.containerAt(crafterPos)->inv.setItem(1, ItemStack(Items::IRON_INGOT, 2));
  h.grid.setContainerChanged(crafterPos);
  h.assertParity("loadCrafterIron");
  h.tickN(2);
  assert(h.grid.getBlock(wirePos).getView("power") == "9");

  // Rising edge triggers 4-tick craft into facing chest, then 6-tick crafting=false reset!
  h.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState());
  for (int t = 1; t <= 10; ++t) {
    h.tick();
    assertContainerParity(crafterPos);
    assertContainerParity(chestPos);
  }
  assert(h.grid.containerAt(chestPos)
             ->inv.getItem(0)
             .is(Items::HEAVY_WEIGHTED_PRESSURE_PLATE));
  assert(h.grid.containerAt(chestPos)->inv.getItem(0).count == 1);
  assert(h.grid.getBlock(crafterPos).getView("crafting") == "false");
  assert(h.grid.getBlock(crafterPos).getView("triggered") == "true");

  // Falling edge clears triggered.
  h.setBlock(powerPos, Blocks::AIR.defaultState());
  assert(h.grid.getBlock(crafterPos).getView("triggered") == "false");

  // Re-enable all slots and test 9 gold ingots -> gold_block ejected into air!
  h.setBlock(chestPos, Blocks::AIR.defaultState());
  for (int s = 0; s < 9; ++s) {
    wCrafter->setItem(s, {});
    h.grid.containerAt(crafterPos)->inv.setItem(s, {});
    wCrafter->setSlotState(h.world, s, true);
    assert(h.grid.setCrafterSlotState(crafterPos, s, true));
    wCrafter->setItem(s, ItemStack(Items::GOLD_INGOT, 1));
    h.grid.containerAt(crafterPos)->inv.setItem(
        s, ItemStack(Items::GOLD_INGOT, 1));
  }
  wCrafter->setChanged(h.world);
  h.grid.setContainerChanged(crafterPos);
  h.assertParity("loadCrafterGold");
  h.tickN(2);
  assert(h.grid.getBlock(wirePos).getView("power") == "9");

  h.world.random.setSeed(77777);
  h.grid.random.setSeed(77777);
  h.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  assertContainerParity(crafterPos);
  assert(h.grid.containerAt(crafterPos)->inv.isEmpty());

  const Aabb ejectBox{2.0, 9.0, 1.0, 5.0, 12.0, 4.0};
  const ItemEntity *wDrop = nullptr;
  for (Entity *e : h.world.entitiesIn(ejectBox)) {
    if (auto *ie = dynamic_cast<const ItemEntity *>(e);
        ie && ie->item.is(Items::GOLD_BLOCK)) {
      wDrop = ie;
    }
  }
  const GridEntity *gDrop = nullptr;
  for (GridEntity *ge : h.grid.entitiesIn(ejectBox)) {
    if (ge && ge->isItemEntity() && ge->itemStack.is(Items::GOLD_BLOCK))
      gDrop = ge;
  }
  assert(wDrop != nullptr && gDrop != nullptr);
  assert(wDrop->item == gDrop->itemStack);
  assert(wDrop->item.is(Items::GOLD_BLOCK) && wDrop->item.count == 1);
  assert(wDrop->position.x == gDrop->position.x &&
         wDrop->position.y == gDrop->position.y &&
         wDrop->position.z == gDrop->position.z);
}

void testScenario17HopperSuperSmelterParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {12, 16, 10}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(90909);
  h.grid.random.setSeed(90909);

  h.grid.setSmeltingMatcher(
      [](sim::ContainerKind kind,
         const ItemStack &ingredient) -> std::optional<sim::SimSmeltingMatch> {
        if (kind == sim::ContainerKind::Furnace &&
            ingredient.is(Items::RAW_IRON)) {
          return sim::SimSmeltingMatch{
              ItemStack(Items::IRON_INGOT, 1), 200,
              "minecraft:iron_ingot_from_smelting_raw_iron"};
        }
        return std::nullopt;
      });

  for (int x = -2; x <= 10; ++x)
    for (int z = -2; z <= 8; ++z)
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  const Pos topHopper{4, 12, 4};
  const Pos sideHopper{3, 11, 4};
  const Pos furnacePos{4, 11, 4};
  const Pos bottomHopper{4, 10, 4};
  const Pos outputChest{5, 10, 4};
  const Pos compPos{6, 10, 4};
  const Pos wirePos{7, 10, 4};

  h.setBlock(topHopper, Blocks::HOPPER.defaultState().with("facing", "down"));
  h.setBlock(sideHopper, Blocks::HOPPER.defaultState().with("facing", "east"));
  h.setBlock(furnacePos, Blocks::FURNACE.defaultState());
  h.setBlock(bottomHopper,
             Blocks::HOPPER.defaultState().with("facing", "east"));
  h.setBlock(outputChest, Blocks::CHEST.defaultState());
  h.placeComparator(compPos, Direction::East);
  h.placeWire(wirePos);

  auto setBothItem = [&](Pos p, int slot, const ItemStack &st) {
    h.world.containerEntity(p)->setItem(slot, st);
    h.world.containerEntity(p)->setChanged(h.world);
    h.grid.setContainerItem(p, slot, st);
    h.assertParity("setBothItem");
  };

  setBothItem(topHopper, 0, ItemStack(Items::RAW_IRON, 3));
  setBothItem(sideHopper, 0, ItemStack(Items::COAL, 1));

  const std::vector<Pos> tracked{topHopper, sideHopper, furnacePos,
                                 bottomHopper, outputChest};
  auto assertAllContainersParity = [&]() {
    for (Pos p : tracked) {
      auto wBe = h.world.containerEntity(p);
      auto *gBe = h.grid.containerAt(p);
      assert(wBe != nullptr && gBe != nullptr);
      assert(wBe->containerSize() == gBe->inv.size());
      for (int s = 0; s < wBe->containerSize(); ++s) {
        assert(wBe->getItem(s) == gBe->inv.getItem(s));
      }
    }
    auto wFur = furnaceEntityAt(h.world, furnacePos);
    auto *gFur = h.grid.containerAt(furnacePos);
    assert(wFur && gFur);
    assert(wFur->litTimeRemaining == gFur->litTimeRemaining);
    assert(wFur->litTotalTime == gFur->litTotalTime);
    assert(wFur->cookingTimer == gFur->cookingTimer);
    assert(wFur->cookingTotalTime == gFur->cookingTotalTime);
  };

  // Run 700 ticks (3 * 200 smelting + hopper transfers + comparator updates), asserting tick-by-tick parity!
  for (int t = 0; t < 700; ++t) {
    h.tick();
    assertAllContainersParity();
  }

  assert(h.grid.containerAt(outputChest)->inv.getItem(0).is(Items::IRON_INGOT));
  assert(h.grid.containerAt(outputChest)->inv.getItem(0).count == 3);
  assert(h.grid.getBlock(wirePos).getView("power") == "1");
}

void testScenario18ExplosionResistanceParity() {
  DualWorldHarness<32, 32> h(0, 32, -16, -16, {{-3, 15, -2}, {1, 16, 1}},
                             1000000, true, true, true, true, true);
  h.world.setSeed(12345);
  h.grid.random.setSeed(12345);

  const Vec3 center{-0.5, 15.5, 0.5};
  const Pos dry{0, 15, 0}, wet{-2, 15, 0};
  const Pos shielded{-3, 15, 0}, exposed{-1, 15, -2};
  const Pos above{-1, 16, 0}, resistant{-1, 15, 1};
  const Pos aquatic{-1, 14, 0};
  const auto slab = Blocks::OAK_SLAB.defaultState();
  const auto waterlogged = slab.with("waterlogged", "true");
  const auto glass = Blocks::GLASS.defaultState();
  const auto obsidian = Blocks::OBSIDIAN.defaultState();
  const auto air = Blocks::AIR.defaultState();

  auto expect = [&](Pos pos, BlockState state) {
    assert(h.world.getBlock(pos) == state);
    assert(h.grid.getBlock(pos) == state);
  };
  auto place = [&](Pos pos, BlockState state) {
    h.world.setBlock(pos, state, BlockUpdateFlags::kAll);
    h.grid.setBlock(pos, state, BlockUpdateFlags::kAll);
    expect(pos, state);
  };
  place(dry, slab);
  place(wet, waterlogged);
  place(shielded, glass);
  place(exposed, glass);
  place(above, glass);
  place(resistant, obsidian);
  // Kelp carries source water without a waterlogged property.
  const auto kelp = Blocks::KELP.defaultState();
  h.world.rawSetBlock(aquatic, kelp);
  h.grid.rawSetBlock(aquatic, kelp);

  // Even the weakest near-axis rays reach exposed glass two cells away.
  // Every ray to the equally distant shielded glass crosses the wet slab.
  h.world.explode(nullptr, center, 4.0f, false, nullptr, ExplosionInteraction::Tnt);
  h.grid.explodeGrid(nullptr, center, 4.0f);

  // Compare final states only: destruction order can differ between hosts.
  expect(dry, air);
  expect(wet, waterlogged);
  expect(shielded, glass);
  expect(exposed, air);
  expect(above, air);
  expect(resistant, obsidian);
  expect(aquatic, kelp);
}

void testScenario19MinecartMotion() {
  auto check = [](BlockState track, Vec3 start, Vec3 velocity, int ticks,
                  double firstX, double firstVx, bool enterWater = false) {
    DualWorldHarness<32, 32> h(0, 32, -16, -16, {{-5, 4, -2}, {6, 8, 2}},
                               1000000, true, true, true, true, true);
    for (int x = -5; x <= 6; ++x) {
      const Pos pos{x, 6, 0};
      const auto state = enterWater && x >= 0
                             ? track.with("waterlogged", "true")
                             : track;
      h.world.rawSetBlock(pos, state);
      h.grid.rawSetBlock(pos, state);
    }
    auto full = std::make_shared<Minecart>(h.world, start);
    full->deltaMovement = velocity;
    h.world.addEntity(full);
    auto *grid = h.grid.addGridEntity(GridEntity::makeMinecart(start));
    grid->deltaMovement = velocity;
    for (int i = 0; i < ticks; ++i) {
      h.world.tick();
      h.grid.tick();
      if (!i) {
        assert(std::abs(full->position.x - firstX) < 1e-9);
        assert(std::abs(full->deltaMovement.x - firstVx) < 1e-9);
      }
      assert(full->onRails == grid->onRails);
      assert((full->position - grid->position).lengthSqr() < 1e-16);
      assert((full->deltaMovement - grid->deltaMovement).lengthSqr() < 1e-16);
      assert(full->flipped == grid->flipped);
      assert(std::abs(full->yaw - grid->yaw) < 1e-5f);
    }
  };
  const Vec3 start{-0.5, 6.0625, 0.5};
  const auto rail = Blocks::RAIL.defaultState().with("shape", "east_west");
  const auto powered =
      Blocks::POWERED_RAIL.defaultState().with("shape", "east_west");
  check(rail, start, {0.5, 0, 0}, 6, -0.1, 0.48);
  check(rail.with("waterlogged", "true"), start, {0.5, 0, 0}, 6,
        -0.3, 0.48 * static_cast<double>(0.95f));
  // The cart starts dry but touches the waterlogged rail after moving.
  check(rail, {-0.6, 6.0625, 0.5}, {0.3, 0, 0}, 5, -0.3,
        0.3 * 0.96 * static_cast<double>(0.95f), true);
  check(powered, start, {0.2, 0, 0}, 4, -0.4, 0.096);
  check(powered.with("powered", "true"), start, {0.2, 0, 0}, 4,
        -0.3, 0.252);
  check(Blocks::WATER.defaultState(), start, {0.5, 0, 0}, 1, -0.3, 0.19);
}

void testScenario20ExplosionEntityEffects() {
  using Harness = DualWorldHarness<32, 32>;
  auto check = [](bool shielded) {
    Harness h(0, 32, -16, -16, {{-3, 4, -3}, {4, 10, 3}},
              1000000, true, true, true, true, true);
    const Vec3 center{0.5, 5.5, 0.5}, pos{0.5, 7.5, 0.5};
    if (shielded) {
      // A single carpet is thinner than the former quarter-block probes.
      const auto carpet = Blocks::WHITE_CARPET.defaultState();
      h.world.rawSetBlock({0, 6, 0}, carpet);
      h.grid.rawSetBlock({0, 6, 0}, carpet);
    }
    auto item = std::make_shared<ItemEntity>(h.world, pos, itemStack(Items::STONE), Vec3{});
    auto star = std::make_shared<ItemEntity>(h.world, pos, itemStack(Items::NETHER_STAR), Vec3{});
    auto cart = std::make_shared<Minecart>(h.world, pos);
    h.world.addEntity(item);
    h.world.addEntity(star);
    h.world.addEntity(cart);
    auto *gItem = h.grid.spawnItemEntity(pos, itemStack(Items::STONE));
    auto *gStar = h.grid.spawnItemEntity(pos, itemStack(Items::NETHER_STAR));
    auto *gCart = h.grid.addGridEntity(GridEntity::makeMinecart(pos));
    h.world.explode(nullptr, center, 4.0f, false, nullptr, ExplosionInteraction::Tnt);
    h.grid.explodeGrid(nullptr, center, 4.0f);
    assert(star->health == 5 && !star->isRemoved());
    assert(std::abs(star->deltaMovement.y - (shielded ? 0.0 : 0.75)) < 1e-8);
    assert(!gStar->removed);
    assert((star->deltaMovement - gStar->deltaMovement).lengthSqr() < 1e-14);
    assert(item->isRemoved() == !shielded);
    assert(gItem->removed == item->isRemoved());
    assert(gItem->itemHealth == item->health);
    assert(gStar->itemHealth == star->health);
    assert(cart->isRemoved() == !shielded);
    assert(gCart->removed == cart->isRemoved());
    assert(gCart->damage == cart->damage && gCart->hurtTime == cart->hurtTime);
    assert(gCart->hurtDir == cart->hurtDir);
    if (shielded) {
      assert(item->health == 4 && cart->damage == 10.0f);
      assert(gItem->deltaMovement.lengthSqr() == 0.0);
    } else {
      int drops = 0;
      for (auto *e : h.grid.entitiesIn({-3, 4, -3, 4, 10, 3}))
        if (e->isItemEntity() && e->itemStack.is(Items::MINECART))
          ++drops;
      assert(drops == 1);
    }
  };
  check(true);
  check(false);

  // A bottom slab blocks only the lower layer of the item's samples.
  Harness h(0, 32, -16, -16, {{-3, 4, -3}, {4, 10, 3}},
            1000000, true, true, true, true, true);
  const Vec3 center{-1.5, 6.5, 0.5}, pos{1.5, 6.45, 0.5};
  const auto slab = Blocks::OAK_SLAB.defaultState().with("type", "bottom");
  h.world.rawSetBlock({0, 6, 0}, slab);
  h.grid.rawSetBlock({0, 6, 0}, slab);
  const auto stack = itemStack(Items::NETHER_STAR);
  auto star = std::make_shared<ItemEntity>(h.world, pos, stack, Vec3{});
  h.world.addEntity(star);
  auto *gridStar = h.grid.spawnItemEntity(pos, stack);
  h.world.explode(nullptr, center, 4.0f, false, nullptr, ExplosionInteraction::Tnt);
  h.grid.explodeGrid(nullptr, center, 4.0f);
  const double expected = 0.5 * (1 - std::sqrt((pos - center).lengthSqr()) / 8);
  assert(std::abs(star->deltaMovement.lengthSqr() - expected * expected) < 1e-9);
  assert((star->deltaMovement - gridStar->deltaMovement).lengthSqr() < 1e-14);
}

void testScenario21EntityMovement() {
  using Harness = DualWorldHarness<32, 32>;
  auto check = [](bool item, BlockState base, BlockState inside, Vec3 start,
                  Vec3 speed, int ticks, double minFlow = 0.0) {
    Harness h(0, 32, -16, -16, {{-4, 3, -4}, {5, 10, 4}},
              1000000, true, true, true, true, true);
    for (int x = -3; x <= 4; ++x) {
      h.world.rawSetBlock({x, 5, 0}, base);
      h.grid.rawSetBlock({x, 5, 0}, base);
    }
    if (!inside.isAir()) {
      h.world.rawSetBlock({0, 6, 0}, inside);
      h.grid.rawSetBlock({0, 6, 0}, inside);
    }
    if (minFlow > 0) {
      const auto flow = inside.with("level", "4");
      h.world.rawSetBlock({1, 6, 0}, flow);
      h.grid.rawSetBlock({1, 6, 0}, flow);
    }
    std::shared_ptr<Entity> full;
    GridEntity *grid;
    if (item) {
      auto stack = itemStack(Items::STONE);
      full = std::make_shared<ItemEntity>(h.world, start, stack, speed);
      grid = h.grid.spawnItemEntity(start, stack, speed);
    } else {
      full = std::make_shared<PrimedTnt>(h.world, start, speed);
      grid = h.grid.addGridEntity(GridEntity::makePrimedTnt(start, speed));
    }
    h.world.addEntity(full);
    for (int i = 0; i < ticks; ++i) {
      h.world.tick();
      h.grid.tick();
      if (!i && minFlow > 0)
        assert(full->deltaMovement.x >= minFlow);
      assert((full->position - grid->position).lengthSqr() < 1e-14);
      assert((full->deltaMovement - grid->deltaMovement).lengthSqr() < 1e-14);
      assert(full->onGround == grid->onGround);
      assert(full->mainSupportingBlockPos == grid->mainSupportingBlockPos);
      if (!item)
        assert(static_cast<PrimedTnt &>(*full).fuse == grid->fuse);
    }
  };
  const auto stone = Blocks::STONE.defaultState(), air = airState();
  for (bool item : {false, true}) {
    check(item, stone, Blocks::WATER.defaultState(), {0.5, 6.2, 0.5}, {}, 3, 0.013);
    check(item, Blocks::SLIME_BLOCK.defaultState(), air,
          {0.5, 6.2, 0.5}, {0.08, -0.23, 0}, 3);
    check(item, stone, Blocks::COBWEB.defaultState(),
          {0.5, 6.6, 0.5}, {0.12, -0.1, 0}, 3);
    check(item, stone, Blocks::BUBBLE_COLUMN.defaultState().with("drag", "false"),
          {0.5, 6.2, 0.5}, {}, 2);
  }
  check(false, Blocks::SOUL_SAND.defaultState(), air,
        {0.5, 6, 0.5}, {0.15, -0.14, 0}, 3);
}

} // namespace

int main() {
  testScenario21EntityMovement();
  testScenario1RedstoneBlockAndLampDelay();
  testScenario2ObserverChainAcrossChunkBoundary();
  testScenario3FacingObserverClockAndBoundary();
  testScenario4NeighborUpdateLimitTruncation();
  testScenario5FullRedstoneCircuitParity();
  testScenario6BuildingDecorParity();
  testScenario7FluidEnvParity();
  testScenario8PlantFloraParity();
  testScenario9MechanismSculkParity();
  testScenario10ContainerStorageAndComparatorParity();
  testScenario11ComposterAndBarrelStorageParity();
  testScenario12HopperChainDoubleChestAndLockParity();
  testScenario13ImpulseSvSorterAndItemSuctionParity();
  testScenario14DropperElevatorDoubleChestAndEjectionParity();
  testScenario15DispenserBucketTntQcAndShulkerParity();
  testScenario16CrafterParity();
  testScenario17HopperSuperSmelterParity();
  testScenario18ExplosionResistanceParity();
  testScenario19MinecartMotion();
  testScenario20ExplosionEntityEffects();
  runThroughputDiagnostic();
  std::cout << "fixed_grid_differential_test passed\n";
  return 0;
}
