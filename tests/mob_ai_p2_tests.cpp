#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/control/jump_control.hpp"
#include "tuff/world/entity/ai/control/move_control.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
using namespace tuff;

struct Arena {
  World w;
  Arena() {
    w.setSeed(4501);
    for (int x = -1; x <= 1; ++x)
      for (int z = -1; z <= 1; ++z)
        w.loadChunk(x, z);
    for (int x = -12; x < 28; ++x)
      for (int z = -12; z < 28; ++z)
        w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
  }
  std::shared_ptr<Mob> mob(std::string_view id, double x = 6.5, double y = 64) {
    auto m = createMob(w, id);
    assert(m);
    m->setPos({x, y, 6.5});
    m->onGround = true;
    w.addEntity(m);
    m->ensureAiInitialized();
    m->getRandom().setSeed(29);
    return m;
  }
  std::shared_ptr<ServerPlayer> player(int id, double y) {
    auto p = std::make_shared<ServerPlayer>(w);
    p->username = "p" + std::to_string(id);
    p->uuid = {1, 2, 3, id};
    p->creative = false;
    p->setPos(id == 1 ? 1.5 : 11.5, y, 6.5);
    w.addEntity(p);
    return p;
  }
};
Goal &find(GoalSelector &s, int priority) {
  for (const auto &g : s.availableGoals())
    if (g->getPriority() == priority)
      return *g->getGoal();
  std::abort();
}

void nearest(bool players) {
  Arena a;
  auto m = a.mob("minecraft:creeper");
  std::shared_ptr<LivingEntity> high;
  if (players) {
    a.player(1, 64);
    high = a.player(2, 65);
  } else {
    a.mob("minecraft:villager", 1.5);
    high = a.mob("minecraft:villager", 11.5, 65);
  }
  using Class = NearestAttackableTargetGoal::TargetClass;
  NearestAttackableTargetGoal g(*m, players ? Class::Player : Class::Living, 0,
                                false, false);
  assert(g.canUse(a.w));
  g.start(a.w);
  assert(m->getTarget() == high);
}

void avoidance(bool ocelot) {
  Arena a;
  auto m = a.mob("minecraft:creeper");
  if (ocelot)
    a.mob("minecraft:ocelot", 1.5);
  a.mob("minecraft:cat", 9.5);
  std::vector<WrappedGoal *> avoid;
  for (const auto &g : m->goalSelector().availableGoals())
    if (g->getPriority() == 3 && dynamic_cast<AvoidEntityGoal *>(g->getGoal()))
      avoid.push_back(g.get());
  assert(avoid.size() == 2);
  for (int n = 0; n < 50 && !avoid[0]->isRunning() && !avoid[1]->isRunning();
       ++n)
    m->goalSelector().tick(a.w);
  assert(avoid[0]->isRunning() == ocelot && avoid[1]->isRunning() != ocelot);
}

void pending() {
  Arena a;
  auto m = std::dynamic_pointer_cast<Enderman>(a.mob("minecraft:enderman"));
  auto p = a.player(1, 64);
  m->angerState().setRemainingTime(&a.w, 100);
  m->angerState().persistentAngerTarget = p->uuid;
  Goal &g = find(m->targetSelector(), 1);
  assert(g.canUse(a.w));
  g.start(a.w);
  p->setPos(101.5, 64, 6.5);
  assert(g.canContinueToUse(a.w));
  m->angerState().stopBeingAngry(*m);
  assert(!g.canContinueToUse(a.w));
}

void powderSnow() {
  Arena a;
  auto m = a.mob("minecraft:endermite");
  Goal *climb = nullptr;
  for (const auto &g : m->goalSelector().availableGoals())
    if (g->getPriority() == 1 && !dynamic_cast<FloatGoal *>(g->getGoal()))
      climb = g->getGoal();
  assert(climb && climb->requiresUpdateEveryTick() && !climb->canUse(a.w));
  m->isInPowderSnow = true;
  assert(climb->canUse(a.w));
  climb->tick(a.w);
  assert(m->jumpControl().wantsJump());
  m->isInPowderSnow = false;
  m->wasInPowderSnow = true;
  a.w.rawSetBlock({6, 65, 6}, Blocks::POWDER_SNOW.defaultState());
  assert(climb->canUse(a.w));
  a.w.rawSetBlock({6, 65, 6}, Blocks::STONE.defaultState());
  assert(!climb->canUse(a.w));
}

void ghast() {
  Arena a;
  auto m = a.mob("minecraft:ghast", 6.5, 100);
  Goal &g = find(m->goalSelector(), 5);
  auto &mc = m->moveControl();
  Random ref(29);
  const auto draw = [&]() {
    const auto delta = [&]() { return (ref.nextFloat() * 2.f - 1.f) * 16.f; };
    return Vec3{6.5 + delta(), 100.0 + delta(), 6.5 + delta()};
  };
  int largeY = 0;
  for (int i = 0; i < 256; ++i) {
    auto v = draw();
    largeY += std::abs(v.y - 100) > 8;
    a.w.rawSetBlock(
        {int(std::floor(v.x)), int(std::floor(v.y)), int(std::floor(v.z))},
        Blocks::STONE.defaultState());
    g.start(a.w);
    assert(mc.getWantedX() == v.x && mc.getWantedY() == v.y &&
           mc.getWantedZ() == v.z);
  }
  assert(largeY > 0);
  m->setHomeTo({1000, 64, 1000}, 1);
  // Make sure the fallback actually has to reflect an upward destination.
  Vec3 v{};
  for (int run = 0; run < 32; ++run) {
    for (int i = 0; i < 64; ++i)
      draw();
    v = draw();
    if (v.y > 101)
      break;
    g.start(a.w);
  }
  assert(v.y > 101);
  int x = int(std::floor(v.x)), z = int(std::floor(v.z));
  for (int y = 84; y <= 116; ++y)
    a.w.rawSetBlock({x, y, z}, Blocks::AIR.defaultState());
  a.w.primeHeightmaps();
  assert(a.w.getHeight(HeightmapType::MotionBlocking, x, z) == 64);
  g.start(a.w);
  assert(mc.getWantedX() == v.x &&
         mc.getWantedY() == 100 - std::abs(v.y - 100) &&
         mc.getWantedZ() == v.z);
}
} // namespace
int main() {
  nearest(true);
  nearest(false);
  avoidance(true);
  avoidance(false);
  pending();
  powderSnow();
  ghast();
  std::cout << "P2 mob behavior checks passed\n";
}
