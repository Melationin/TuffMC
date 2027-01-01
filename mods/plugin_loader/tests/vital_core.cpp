// Standalone simulation regression. Link the plugin-enabled core.
#include "../bridge/action.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::plugin;

void check(bool value, const char *why) {
  if (!value) throw std::runtime_error(why);
}

struct Fixture final : ActionSink {
  World world;
  int burns{}, heals{}, after{};
  Fixture() {
    world.loadChunk(0, 0);
    ActionMask mask;
    bindActions(world, this, mask.set(TP_HEAL).set(TP_COMBUST));
  }
  ~Fixture() { bindActions(world, nullptr, {}); }
  void identify(Action &, Entity *) override {}
  bool decide(Action &a) override {
    if (a.kind == TP_HEAL) {
      ++heals;
      a.value = 1.5;
      return true;
    }
    ++burns;
    if (burns == 1) {
      check(a.value == 300, "lava duration");
      return false;
    }
    if (burns == 3) return false;
    if (burns >= 4) return true;
    a.value = 5.5;
    return true;
  }
  bool action(const Action &a, bool done, bool success) override {
    check(done && success == (a.kind == TP_HEAL || burns >= 4), "completion result");
    ++after;
    return true;
  }
};
} // namespace

int main() {
  Fixture f;
  auto mob = std::make_shared<LivingEntity>("minecraft:villager");
  mob->setPos({2.5,64,2.5});
  f.world.addEntity(mob);
  mob->setHealth(10);
  mob->clearFire();
  const auto before = mob->remainingFireTicks;
  mob->lavaHurt(f.world);
  check(mob->health() == 6 && mob->remainingFireTicks == before,
        "combust veto must preserve lava damage");
  check(f.burns == 1 && !f.heals && !f.after, "direct setter and damage are not heal");
  mob->heal(1);
  check(f.heals == 1 && mob->health() == 7.5f && f.after == 1, "edited heal");
  mob->igniteForSeconds(3);
  check(f.burns == 2 && f.after == 2 && mob->remainingFireTicks == before,
        "reject fractional final duration");
  auto player = std::make_shared<ServerPlayer>(f.world, Vec3{4.5,64,2.5}, "Fire");
  f.world.addEntity(player);
  f.world.setBlock({4,63,2}, Blocks::NETHERRACK.defaultState(), 2);
  f.world.setBlock({4,64,2}, Blocks::FIRE.defaultState(), 2);
  player->remainingFireTicks = 0;
  player->applyEffectsFromBlocks(f.world);
  check(f.burns == 3 && !player->isOnFire() &&
        player->remainingFireTicks == -player->getFireImmuneTicks(),
        "veto includes player contact increment and preserves fire immunity cooldown");
  mob->setTicksFrozen(20);
  mob->igniteForSeconds(1);
  check(f.burns == 4 && mob->ticksFrozen() == 0 && mob->remainingFireTicks == 20,
        "pass-through listener preserves thawing");
  mob->setTicksFrozen(15);
  mob->igniteForTicks(10);
  check(f.burns == 4 && mob->ticksFrozen() == 0 && mob->remainingFireTicks == 20,
        "short ignition still thaws without firing a new extension event");
  mob->setHealth(0);
  mob->heal(10);
  check(f.heals == 1 && mob->health() == 0, "heal cannot resurrect");
}
