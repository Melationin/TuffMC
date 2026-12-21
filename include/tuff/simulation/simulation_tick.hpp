#pragma once

namespace tuff::sim {

// ServerLevel.tick, after the host's clock and scheduled functions. Hosts set
// handlingTick at entry and guard it against exceptions. Only the host knows
// which entities (e.g. players) may still run while the tick rate is frozen.
template <class Blocks, class Fluids, class Chunks, class Broadcast,
          class Events, class EntitiesReady, class Entities, class BlockEntities>
struct SimulationTickPhases {
  Blocks blocks;
  Fluids fluids;
  Chunks chunks;
  Broadcast broadcast;
  Events events;
  EntitiesReady entitiesReady;
  Entities entities;
  BlockEntities blockEntities;

  void run(bool runsNormally, bool &handlingTick) {
    if (runsNormally) {
      // Each queue collects its own due work before running callbacks.
      constexpr int budgetPerQueue = 65536;
      blocks(budgetPerQueue);
      fluids(budgetPerQueue);
      chunks();
    }
    broadcast();
    if (runsNormally)
      events();
    handlingTick = false;
    if (entitiesReady()) {
      entities();
      if (runsNormally)
        blockEntities();
    }
  }
};

} // namespace tuff::sim
