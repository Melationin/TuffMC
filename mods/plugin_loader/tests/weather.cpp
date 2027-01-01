#include "../bridge/action.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/level/world.hpp"
#include <cassert>

using namespace tuff;
using namespace tuff::plugin;

namespace {
struct Probe final : ActionSink {
  bool veto = true;
  int rain{}, thunder{}, lightning{}, committed{};
  void identify(Action &, Entity *) override {}
  bool action(const Action &a, bool after, bool ok) override {
    assert(a.id && !a.mutableFields);
    if (after) {
      assert(ok && !veto);
      ++committed;
      return true;
    }
    if (a.kind == TP_LIGHTNING) {
      assert(a.pos.y == 64);
      ++lightning;
    } else {
      assert(a.value == 1);
      if (a.kind == TP_RAIN_TOGGLE) ++rain;
      else if (a.kind == TP_THUNDER) ++thunder;
      else assert(false);
    }
    return !veto;
  }
};
}

int main() {
  World w;
  w.loadChunk(0, 0);
  for (int x=0; x<16; ++x)
    for (int z=0; z<16; ++z)
      w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
  w.primeHeightmaps(0, 0);
  for (int s = w.minY() >> 4; s <= (w.maxY()-1) >> 4; ++s)
    w.setSectionBiomes(0, s, 0, makeUniformSectionBiomes("minecraft:plains"));
  Probe probe;
  ActionMask mask;
  mask.set(TP_LIGHTNING).set(TP_THUNDER).set(TP_RAIN_TOGGLE);
  bindActions(w, &probe, mask);
  w.rules.advanceWeather = true;
  w.rules.spawnMobs = false;
  w.setWeatherParameters(0, 1, false, false);
  w.advanceWeatherCycle();
  assert(!w.weather().raining && !w.weather().thundering &&
         probe.rain == 1 && probe.thunder == 1 && !probe.committed);
  probe.veto = false;
  w.setWeatherParameters(0, 1, false, false);
  w.advanceWeatherCycle();
  assert(w.weather().raining && w.weather().thundering &&
         probe.rain == 2 && probe.thunder == 2 && probe.committed == 2);
  w.setRainLevel(1);
  w.setThunderLevel(1);
  probe.veto = true;
  w.tickThunderAtChunk(0, 0);
  assert(probe.lightning == 1 && w.entities.empty());
  probe.veto = false;
  w.tickThunderAtChunk(0, 0);
  assert(probe.lightning == 2 && probe.committed == 3 &&
         w.entities.size() == 1 && dynamic_cast<LightningBolt *>(w.entities.front().get()));
  bindActions(w, nullptr, 0);
  w.tickThunderAtChunk(0, 0);
  assert(probe.lightning == 2 && w.entities.size() == 2);
}
