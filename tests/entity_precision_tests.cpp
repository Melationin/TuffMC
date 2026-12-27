#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/control/move_control.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/path_finder.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include <cassert>
#include <cmath>
#include <limits>

namespace {
using namespace tuff;

// Expose the actual search budget and supply an active swimming path.
struct Navigation final : GroundPathNavigation {
  using GroundPathNavigation::GroundPathNavigation;
  int budget() const { return pathFinder_->maxVisitedNodes(); }
  bool isDone() const noexcept override { return false; }
};

struct Probe final : Mob {
  Probe() : Mob("minecraft:creeper") {}
  using Mob::jumpFromGround;
  using Mob::refreshDirtyAttributes;
  std::unique_ptr<PathNavigation> createNavigation() override {
    return std::make_unique<Navigation>(*this);
  }
};

void items(World &world) {
  // ItemEntity.tick uses the widened 1e-5F, not 1e-5, for grounded idle ticks.
  for (int id = 1; id <= 4; ++id) {
    for (double vx : {0.00316227764, 0.00316}) {
      ItemEntity e(world, {2.5, 64, 3.5}, ItemStack(Items::STONE, 1),
                   {vx, 0, 0});
      e.id = id;
      e.onGround = true;
      e.tick(world);
      bool moved = vx > 0.00316 || (id + e.tickCount) % 4 == 0;
      assert(e.position.x == (moved ? 2.5 + vx : 2.5));
      if (moved)
        assert(e.deltaMovement.x == vx * (0.6f * 0.98f));
    }
  }
  ItemEntity air(world, {3, 80, 3}, ItemStack(Items::STONE, 1), {1, 1, 0});
  air.setNoGravity(true);
  air.tick(world);
  assert(air.deltaMovement.x == 0.98f && air.deltaMovement.y == 0.98);
}

void navigation() {
  Probe m;
  m.attributes().setBaseValue(AttributeId::FollowRange, 15.9999999);
  m.ensureAiInitialized();
  auto &nav = static_cast<Navigation &>(m.navigation());
  assert(nav.budget() == 255);
  m.refreshDirtyAttributes();
  assert(nav.budget() == 256);
  m.attributes().setBaseValue(AttributeId::FollowRange, 20.5);
  m.refreshDirtyAttributes();
  assert(nav.budget() == 328);
  nav.setRequiredPathLength(48);
  assert(nav.budget() == 768);
  m.attributes().setBaseValue(AttributeId::FollowRange, 1.0e30);
  Navigation large(m);
  assert(large.budget() == std::numeric_limits<int>::max());
}

void controllers(World &w) {
  Probe m;
  m.ensureAiInitialized();
  m.attributes().setBaseValue(AttributeId::MovementSpeed, 0.25);
  m.setPos(5.5, 64, 6.975001);
  m.yaw = 30;
  auto &mc = m.moveControl();
  // Mth.sin keeps the probe above the last floor block at Z=6.
  mc.strafe(.8f, 0);
  mc.tick(w);
  assert(m.zza == .8f);
  m.setPos(5.5, 64, 6.97501);
  mc.strafe(.8f, 0);
  mc.tick(w);
  assert(m.zza == 1.f);
  m.setPos(5.5, 64, 5.5);
  m.yaw = 0;
  mc.setWantedPosition(18.5, 65, 10.5, 1);
  mc.tick(w);
  // Reference values from Minecraft 26.1 Mth with dx=13, dy=1, dz=5.
  assert(m.yaw == 291.03754f);
  FlyingMoveControl fly(m, 40, true);
  m.yaw = m.pitch = 0;
  m.onGround = false;
  m.attributes().setBaseValue(AttributeId::FlyingSpeed, 0);
  fly.setWantedPosition(18.5, 65, 10.5, 1);
  fly.tick(w);
  assert(m.speed() == 0);
  assert(m.yaw == 291.03754f && m.pitch == 355.8935f);
  w.rawSetBlock({5, 64, 5}, Blocks::WATER.defaultState());
  m.updateFluidInteraction(w);
  assert(m.isInWater());
  m.yaw = m.pitch = 0;
  SmoothSwimmingMoveControl swim(m, 90, 90, 1, 1, false);
  swim.setWantedPosition(18.5, 74, 10.5, 1);
  swim.tick(w);
  assert(m.yaw == 291.03754f && m.pitch == -5.f);
  assert(m.zza == 0.24904706f && m.yya == 0.02178363f);
}

void jumpAndThrow(World &w) {
  Probe m;
  m.setPos(2.5, 64, 3.5);
  m.yaw = 30;
  m.pitch = 17;
  m.setSprinting(true);
  m.jumpFromGround(w);
  assert(m.deltaMovement.x == -0.09999446272850038);
  m.getRandom().setSeed(91);
  auto *scatter = m.drop(w, ItemStack(Items::STONE, 1), true, true);
  assert(scatter && scatter->deltaMovement.x == 0.26180994510650635 &&
         scatter->deltaMovement.y == 0.2f &&
         scatter->deltaMovement.z == -0.2514743506908417);
  auto *aimed = m.drop(w, ItemStack(Items::STONE, 1), false, true);
  assert(aimed &&
         std::abs(aimed->deltaMovement.x + 0.15565953268261587) < 1e-14 &&
         aimed->deltaMovement.y == -0.01773471012711525 &&
         std::abs(aimed->deltaMovement.z - 0.24313425000600103) < 1e-14);
}

void flight(World &w) {
  for (auto id : {"minecraft:ghast", "minecraft:allay"}) {
    auto m = createMob(w, id);
    m->ensureAiInitialized();
    m->setPos(4, 100, 4);
    m->deltaMovement = {0.00329670325, 0.010000000298023226, 0};
    m->travel(w, {});
    assert(m->deltaMovement.y == 0.009100000533461581);
    assert(m->deltaMovement.x > 0.003);
    if (m->typeName() == "minecraft:allay") {
      m->deltaMovement = {};
      m->setSpeed(.25f);
      m->yaw = 0;
      m->travel(w, {0, 0, 1});
      assert(m->deltaMovement.z == .25 * .91f);
    } else {
      m->deltaMovement = {13, 0, 5};
      for (const auto &g : m->goalSelector().availableGoals())
        if (g->getPriority() == 7 && g->getGoal()->canUse(w))
          g->getGoal()->tick(w);
      assert(m->yaw == -68.96247f);
    }
  }
}
} // namespace
int main() {
  World w;
  w.loadChunk(0, 0);
  for (int x = 0; x < 16; x++)
    for (int z = 0; z < 7; z++)
      w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
  items(w);
  navigation();
  controllers(w);
  jumpAndThrow(w);
  flight(w);
}
