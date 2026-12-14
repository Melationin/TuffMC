#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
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
                   int maxNeighborUpdates = 1000000)
      : world(minY, maxY, maxNeighborUpdates),
        grid(minY, maxY, originX, originZ, maxNeighborUpdates),
        box_(watchBox) {
    redstone_core::registerRedstoneCorePack(grid.behaviours());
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
    assert(canonicalTicks(world.scheduledTicks()) ==
           canonicalTicks(grid.scheduledTicks()));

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
      const std::size_t n = std::min(wt.size(), gt.size());
      for (std::size_t i = 0; i < n; ++i) {
        if (wt[i] != gt[i]) {
          std::cerr << "  first diff at [" << i << "]: world=(" << wt[i].kind
                    << "," << wt[i].pos.x << "," << wt[i].pos.y << ","
                    << wt[i].pos.z << "," << wt[i].detail << ") grid=("
                    << gt[i].kind << "," << gt[i].pos.x << "," << gt[i].pos.y
                    << "," << gt[i].pos.z << "," << gt[i].detail << ")\n";
          break;
        }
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

} // namespace

int main() {
  testScenario1RedstoneBlockAndLampDelay();
  testScenario2ObserverChainAcrossChunkBoundary();
  testScenario3FacingObserverClockAndBoundary();
  testScenario4NeighborUpdateLimitTruncation();
  runThroughputDiagnostic();
  std::cout << "fixed_grid_differential_test passed\n";
  return 0;
}
