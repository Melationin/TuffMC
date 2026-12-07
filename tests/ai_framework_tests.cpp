#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/ai/brain/villager_schedule.hpp"
#include "tuff/world/entity/ai/control/body_rotation_control.hpp"
#include "tuff/world/entity/ai/control/jump_control.hpp"
#include "tuff/world/entity/ai/control/look_control.hpp"
#include "tuff/world/entity/ai/control/move_control.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/goal.hpp"
#include "tuff/world/entity/ai/goal/goal_selector.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/goal/water_goals.hpp"
#include "tuff/world/entity/ai/gossip/gossip_container.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "tuff/world/entity/ai/navigation/wall_climber_navigation.hpp"
#include "tuff/world/entity/ai/navigation/water_bound_path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/binary_heap.hpp"
#include "tuff/world/entity/ai/pathfinder/swim_node_evaluator.hpp"
#include "tuff/world/entity/ai/sensing/sensing.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "ai_framework_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define AI_CHECK(cond) require((cond), #cond, __LINE__)

bool near(float a, float b, float eps = 1.0e-3f) {
  return std::abs(a - b) <= eps;
}

class RecordingGoal : public Goal {
public:
  RecordingGoal(GoalFlags flags, bool interruptable = true,
                bool everyTick = false)
      : interruptable_(interruptable), everyTick_(everyTick) {
    setFlags(flags);
  }

  RecordingGoal(Goal::Flag flag, bool interruptable = true,
                bool everyTick = false)
      : RecordingGoal(toGoalFlags(flag), interruptable, everyTick) {}

  bool canUse(World &) override { return allowUse; }
  bool canContinueToUse(World &) override { return allowContinue; }
  bool isInterruptable() const override { return interruptable_; }
  bool requiresUpdateEveryTick() const override { return everyTick_; }

  void start(World &) override {
    active = true;
    ++startCount;
  }

  void stop(World &) override {
    active = false;
    ++stopCount;
  }

  void tick(World &) override { ++tickCount; }

  bool allowUse = true;
  bool allowContinue = true;
  bool active = false;
  int startCount = 0;
  int stopCount = 0;
  int tickCount = 0;

private:
  bool interruptable_ = true;
  bool everyTick_ = false;
};

void testGoalSelector() {
  AI_CHECK(Goal::reducedTickDelay(1) == 1);
  AI_CHECK(Goal::reducedTickDelay(2) == 1);
  AI_CHECK(Goal::reducedTickDelay(3) == 2);
  AI_CHECK(Goal::adjustedTickDelay(5) == 3);
  AI_CHECK(Goal::reducedTickDelay(0) == 0);

  World world;
  GoalSelector selector;

  auto moveLowPtr =
      std::make_unique<RecordingGoal>(Goal::Flag::Move | Goal::Flag::Look, true,
                                      false);
  auto *moveLow = moveLowPtr.get();
  moveLow->allowUse = true;

  auto moveHighPtr = std::make_unique<RecordingGoal>(Goal::Flag::Move, true,
                                                     true);
  auto *moveHigh = moveHighPtr.get();
  moveHigh->allowUse = false;

  auto targetPtr = std::make_unique<RecordingGoal>(Goal::Flag::Target, true,
                                                   false);
  auto *targetGoal = targetPtr.get();
  targetGoal->allowUse = true;

  // Lower priority number (1) is higher priority than (5).
  selector.addGoal(5, std::move(moveLowPtr));
  selector.addGoal(1, std::move(moveHighPtr));
  selector.addGoal(3, std::move(targetPtr));

  // Tick 1: moveLow (Move|Look) and targetGoal (Target) share no flags, both run.
  selector.tick(world);
  AI_CHECK(moveLow->active && moveLow->startCount == 1 && moveLow->tickCount == 1);
  AI_CHECK(!moveHigh->active && moveHigh->startCount == 0);
  AI_CHECK(targetGoal->active && targetGoal->startCount == 1 &&
           targetGoal->tickCount == 1);
  AI_CHECK(selector.runningGoalCount() == 2);
  AI_CHECK(selector.hasRunningGoalWithFlag(Goal::Flag::Move));
  AI_CHECK(selector.hasRunningGoalWithFlag(Goal::Flag::Look));
  AI_CHECK(selector.hasRunningGoalWithFlag(Goal::Flag::Target));
  AI_CHECK(!selector.hasRunningGoalWithFlag(Goal::Flag::Jump));

  // Enable moveHigh (priority 1, Move): preempts moveLow (priority 5, Move|Look).
  moveHigh->allowUse = true;
  selector.tick(world);
  AI_CHECK(!moveLow->active && moveLow->stopCount == 1);
  AI_CHECK(moveHigh->active && moveHigh->startCount == 1 &&
           moveHigh->tickCount == 1);
  AI_CHECK(targetGoal->active && targetGoal->tickCount == 2);

  // tickRunningGoals(world, false) only ticks requiresUpdateEveryTick() == true.
  const int prevTargetTicks = targetGoal->tickCount;
  const int prevHighTicks = moveHigh->tickCount;
  selector.tickRunningGoals(world, false);
  AI_CHECK(moveHigh->tickCount == prevHighTicks + 1);
  AI_CHECK(targetGoal->tickCount == prevTargetTicks);

  // disableControlFlag(Move) stops moveHigh and blocks Move goals.
  selector.disableControlFlag(Goal::Flag::Move);
  selector.tick(world);
  AI_CHECK(!moveHigh->active && moveHigh->stopCount == 1);
  AI_CHECK(!moveLow->active);
  AI_CHECK(targetGoal->active);
  AI_CHECK(!selector.hasRunningGoalWithFlag(Goal::Flag::Move));

  selector.enableControlFlag(Goal::Flag::Move);
  moveHigh->allowUse = false;

  // Uninterruptable goal cannot be preempted even by higher priority.
  auto uninterruptablePtr =
      std::make_unique<RecordingGoal>(Goal::Flag::Jump, false, false);
  auto *uninterruptable = uninterruptablePtr.get();
  auto preemptorPtr =
      std::make_unique<RecordingGoal>(Goal::Flag::Jump, true, false);
  auto *preemptor = preemptorPtr.get();
  preemptor->allowUse = false;

  selector.addGoal(10, std::move(uninterruptablePtr));
  selector.addGoal(0, std::move(preemptorPtr));
  selector.tick(world);
  AI_CHECK(uninterruptable->active);

  preemptor->allowUse = true;
  selector.tick(world);
  AI_CHECK(uninterruptable->active);
  AI_CHECK(!preemptor->active);

  // Once uninterruptable stops on !canContinueToUse (and cannot re-use), preemptor starts.
  uninterruptable->allowUse = false;
  uninterruptable->allowContinue = false;
  selector.tick(world);
  AI_CHECK(!uninterruptable->active);
  AI_CHECK(preemptor->active);

  selector.clear(world);
  AI_CHECK(selector.runningGoalCount() == 0);
}

void testLookControl() {
  World world;
  auto mob = createMob("minecraft:zombie");
  AI_CHECK(mob != nullptr);
  mob->setPos({0.0, 64.0, 0.0});
  mob->yaw = 0.0f;
  mob->yBodyRot = 0.0f;
  mob->yHeadRot = 0.0f;
  mob->pitch = 20.0f;

  LookControl look(*mob);
  // Target straight east (+X): atan2(0, 10)*180/pi - 90 = -90 deg.
  // Eye height is ~1.74 -> target at eyeY + 10 => xRotD ~ -45 deg.
  const double eyeY = mob->eyePosition().y;
  look.setLookAt(10.0, eyeY + 10.0, 0.0, 30.0f, 15.0f);
  AI_CHECK(look.isLookingAtTarget());
  AI_CHECK(near(static_cast<float>(look.wantedX()), 10.0f));

  // Tick 1: resets pitch to 0 first, then moves by max 30 yaw, 15 pitch.
  look.tick(world);
  AI_CHECK(near(mob->yHeadRot, -30.0f));
  AI_CHECK(near(mob->pitch, -15.0f));
  AI_CHECK(look.isLookingAtTarget()); // cooldown 2 -> 1

  // Tick 2: resets pitch to 0 first, then clamps -45 to -15 again; yaw -> -60.
  look.tick(world);
  AI_CHECK(near(mob->yHeadRot, -60.0f));
  AI_CHECK(near(mob->pitch, -15.0f));
  AI_CHECK(!look.isLookingAtTarget()); // cooldown 1 -> 0

  // Tick 3 (idle): resets pitch to 0, rotates yHeadRot back toward yBodyRot (0) by 10.
  look.tick(world);
  AI_CHECK(near(mob->pitch, 0.0f));
  AI_CHECK(near(mob->yHeadRot, -50.0f));
}

void testJumpControl() {
  auto mob = createMob("minecraft:zombie");
  AI_CHECK(mob != nullptr);
  JumpControl jump(*mob);

  AI_CHECK(!mob->jumping);
  jump.jump();
  AI_CHECK(jump.wantsJump());
  jump.tick();
  AI_CHECK(mob->jumping);
  AI_CHECK(!jump.wantsJump());
  jump.tick();
  AI_CHECK(!mob->jumping);
}

void testBodyRotationControl() {
  auto mob = createMob("minecraft:zombie");
  AI_CHECK(mob != nullptr);
  mob->setPos({0.0, 64.0, 0.0});
  mob->setOldPosAndRot();
  mob->yaw = 90.0f;
  mob->yBodyRot = 0.0f;
  mob->yHeadRot = 10.0f;

  BodyRotationControl body(*mob);

  // Moving: aligns yBodyRot to mob.yaw (90), clamps yHeadRot within +/-75 (15), resets timer.
  mob->setPos({1.0, 64.0, 0.0});
  body.clientTick();
  AI_CHECK(near(mob->yBodyRot, 90.0f));
  AI_CHECK(near(mob->yHeadRot, 15.0f));
  AI_CHECK(body.headStableTime() == 0);

  // Stop moving, rotate head 25 deg from lastStableYHeadRot (15) -> > 15 triggers rotateBodyIfNecessary.
  mob->setOldPosAndRot();
  mob->yHeadRot = 40.0f;
  mob->yBodyRot = 130.0f; // diff is -90, exceeds maxHeadYRot (75) -> clamped to 40+75=115.
  body.clientTick();
  AI_CHECK(near(mob->yBodyRot, 115.0f));
  AI_CHECK(body.headStableTime() == 0);

  // Hold head steady for 10 ticks: headStableTime reaches 10, body does not rotate yet.
  for (int i = 0; i < 10; ++i)
    body.clientTick();
  AI_CHECK(body.headStableTime() == 10);
  AI_CHECK(near(mob->yBodyRot, 115.0f));

  // Ticks 11..20: yBodyRot smoothly rotates to match yHeadRot (40 deg).
  for (int i = 0; i < 10; ++i)
    body.clientTick();
  AI_CHECK(body.headStableTime() == 20);
  AI_CHECK(near(mob->yBodyRot, 40.0f));

  // Carrying a Mob passenger suppresses idle body rotation.
  auto passenger = createMob("minecraft:skeleton");
  AI_CHECK(passenger != nullptr);
  AI_CHECK(passenger->startRiding(*mob, true, false));
  mob->yHeadRot = -60.0f;
  body.clientTick();
  AI_CHECK(near(mob->yBodyRot, 40.0f));
}

void testSensing() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(10, 0);

  auto observer = createMob("minecraft:skeleton");
  auto target = createMob("minecraft:zombie");
  AI_CHECK(observer != nullptr && target != nullptr);
  observer->setPos({1.5, 64.0, 1.5});
  target->setPos({6.5, 64.0, 1.5});
  world.addEntity(observer);
  world.addEntity(target);

  Sensing sensing(*observer);

  // Clear air -> visible.
  AI_CHECK(sensing.hasLineOfSight(world, *target));
  AI_CHECK(sensing.seenCount() == 1 && sensing.unseenCount() == 0);

  // Place stone wall mid-tick -> cached as seen until sensing.tick().
  world.setBlock(Pos{4, 65, 1}, Blocks::STONE.defaultState());
  AI_CHECK(sensing.hasLineOfSight(world, *target));

  // After tick(), cache clears and stone wall blocks LOS.
  sensing.tick();
  AI_CHECK(sensing.seenCount() == 0 && sensing.unseenCount() == 0);
  AI_CHECK(!sensing.hasLineOfSight(world, *target));
  AI_CHECK(sensing.unseenCount() == 1);

  // Remove stone wall, still cached unseen until next tick().
  world.setBlock(Pos{4, 65, 1}, Blocks::AIR.defaultState());
  AI_CHECK(!sensing.hasLineOfSight(world, *target));
  sensing.tick();
  AI_CHECK(sensing.hasLineOfSight(world, *target));

  // Distance > 128 blocks -> false without clipping.
  target->setPos({140.5, 64.0, 1.5});
  sensing.tick();
  const auto clipsBefore = world.diagnostics().clipCalls;
  AI_CHECK(!sensing.hasLineOfSight(world, *target));
  AI_CHECK(world.diagnostics().clipCalls == clipsBefore);
}

class PulseSensor final : public Sensor {
public:
  explicit PulseSensor(int scanRate) : Sensor(scanRate) {}

  void doTick(World &, LivingEntity &) override {
    ++ticksFired;
    if (auto *b = brain()) {
      b->setMemory(MemoryModuleType::NearestVisiblePlayer, true);
    }
  }

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestVisiblePlayer};
  }

  int ticksFired = 0;
};

class CountingBehavior final : public Behavior {
public:
  CountingBehavior(EntryCondition cond, int minDur, int maxDur)
      : Behavior(std::move(cond), minDur, maxDur) {}

  bool allowExtraStart = true;
  bool keepRunning = true;
  int starts = 0;
  int ticks = 0;
  int stops = 0;

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return allowExtraStart;
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return keepRunning;
  }

  void start(World &, LivingEntity &, std::int64_t) override { ++starts; }
  void tick(World &, LivingEntity &, std::int64_t) override { ++ticks; }
  void stop(World &, LivingEntity &, std::int64_t) override { ++stops; }
};

void testBrain() {
  World world;
  auto mob = createMob("minecraft:zombie");
  AI_CHECK(mob != nullptr);

  Brain brain;
  brain.registerMemory(MemoryModuleType::Home);
  brain.registerMemory(MemoryModuleType::WalkTarget);
  brain.registerMemory(MemoryModuleType::LookTarget);
  brain.registerMemory(MemoryModuleType::AttackTarget);

  AI_CHECK(brain.checkMemory(MemoryModuleType::Home, MemoryStatus::Registered));
  AI_CHECK(brain.checkMemory(MemoryModuleType::Home, MemoryStatus::ValueAbsent));
  AI_CHECK(
      !brain.checkMemory(MemoryModuleType::JobSite, MemoryStatus::Registered));

  // Memory TTL expiration: ttl=2 remains valid for 3 ticks (2 -> 1 -> 0 -> clear).
  brain.setMemoryWithExpiry(MemoryModuleType::WalkTarget, Pos{1, 64, 2}, 2);
  AI_CHECK(brain.hasMemoryValue(MemoryModuleType::WalkTarget));
  auto posVal = brain.getMemoryAs<Pos>(MemoryModuleType::WalkTarget);
  AI_CHECK(posVal.has_value() && *posVal == (Pos{1, 64, 2}));

  // Seed 0 starts this sensor on tick 1. It then fires every 3 ticks.
  auto sensorPtr = std::make_unique<PulseSensor>(3);
  auto *sensor = sensorPtr.get();
  Random immediate(0);
  brain.addSensor(std::move(sensorPtr), &immediate);
  AI_CHECK(brain.isMemoryRegistered(MemoryModuleType::NearestVisiblePlayer));

  auto coreBehaviorPtr = std::make_unique<CountingBehavior>(
      Behavior::EntryCondition{
          {MemoryModuleType::NearestVisiblePlayer, MemoryStatus::ValuePresent}},
      2, 2);
  auto *coreBehavior = coreBehaviorPtr.get();
  brain.addBehavior(Activity::Core, 0, std::move(coreBehaviorPtr));

  auto fightBehaviorPtr = std::make_unique<CountingBehavior>(
      Behavior::EntryCondition{
          {MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
      10, 10);
  auto *fightBehavior = fightBehaviorPtr.get();

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> fightList;
  fightList.emplace_back(1, std::move(fightBehaviorPtr));
  brain.addActivity(
      Activity::Fight, std::move(fightList),
      {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
      {MemoryModuleType::AttackTarget});

  AI_CHECK(brain.isActive(Activity::Core));
  AI_CHECK(brain.isActive(Activity::Idle));

  // Tick 1 (gameTime = 0): WalkTarget ttl 2->1; sensor fires (count=1) and sets
  // NearestVisiblePlayer; coreBehavior starts (endTimestamp = 0+2 = 2) and ticks.
  world.setGameTime(0);
  brain.tick(world, *mob);
  AI_CHECK(brain.hasMemoryValue(MemoryModuleType::WalkTarget));
  AI_CHECK(brain.getTimeUntilExpiry(MemoryModuleType::WalkTarget) == 1);
  AI_CHECK(sensor->ticksFired == 1);
  AI_CHECK(coreBehavior->getStatus() == Behavior::Status::Running);
  AI_CHECK(coreBehavior->starts == 1 && coreBehavior->ticks == 1);

  // Tick 2 (gameTime = 1): WalkTarget ttl 1->0; sensor skips; coreBehavior ticks.
  world.setGameTime(1);
  brain.tick(world, *mob);
  AI_CHECK(brain.hasMemoryValue(MemoryModuleType::WalkTarget));
  AI_CHECK(brain.getTimeUntilExpiry(MemoryModuleType::WalkTarget) == 0);
  AI_CHECK(sensor->ticksFired == 1);
  AI_CHECK(coreBehavior->ticks == 2);

  // Tick 3 (gameTime = 2): WalkTarget ttl=0 expires & clears; coreBehavior ticks (2<=2).
  world.setGameTime(2);
  brain.tick(world, *mob);
  AI_CHECK(!brain.hasMemoryValue(MemoryModuleType::WalkTarget));
  AI_CHECK(sensor->ticksFired == 1);
  AI_CHECK(coreBehavior->ticks == 3);

  // Tick 4 (gameTime = 3): sensor fires again (count=2); coreBehavior times out (3 > 2),
  // stops, and since NearestVisiblePlayer is still present it had already been checked
  // in startEachNonRunningBehavior while still Running, so it stops cleanly here.
  world.setGameTime(3);
  brain.tick(world, *mob);
  AI_CHECK(sensor->ticksFired == 2);
  AI_CHECK(coreBehavior->getStatus() == Behavior::Status::Stopped);
  AI_CHECK(coreBehavior->stops == 1);

  // Activity switching: AttackTarget absent -> setActiveActivityIfPossible(Fight) falls back to Idle.
  brain.setActiveActivityIfPossible(Activity::Fight);
  AI_CHECK(!brain.isActive(Activity::Fight));
  AI_CHECK(brain.isActive(Activity::Idle));

  // Set AttackTarget -> switch to Fight -> fightBehavior runs.
  brain.setMemory(MemoryModuleType::AttackTarget, std::weak_ptr<Entity>(mob));
  brain.setActiveActivityIfPossible(Activity::Fight);
  AI_CHECK(brain.isActive(Activity::Fight));
  AI_CHECK(brain.isActive(Activity::Core));
  AI_CHECK(brain.getActiveNonCoreActivity() == Activity::Fight);

  world.setGameTime(4);
  brain.tick(world, *mob);
  AI_CHECK(fightBehavior->getStatus() == Behavior::Status::Running);
  AI_CHECK(fightBehavior->starts == 1 && fightBehavior->ticks == 1);

  // Switching back to Idle erases AttackTarget (memoriesToEraseWhenStopped).
  brain.useDefaultActivity();
  AI_CHECK(brain.isActive(Activity::Idle));
  AI_CHECK(!brain.isActive(Activity::Fight));
  AI_CHECK(!brain.hasMemoryValue(MemoryModuleType::AttackTarget));

  brain.stopAll(world, *mob);
  AI_CHECK(brain.runningBehaviorCount() == 0);
}

void testBrainRandomAndVisibilitySnapshot() {
  World world;
  world.loadChunk(0, 0);
  auto body = createMob("minecraft:villager");
  auto zombie = createMob("minecraft:zombie");
  auto baby = createMob("minecraft:villager");
  AI_CHECK(body && zombie && baby);
  body->setPos(4.5, 64.0, 4.5);
  zombie->setPos(6.5, 64.0, 4.5);
  baby->setPos(7.5, 64.0, 4.5);
  baby->setBaby(true);
  world.addEntity(body);
  world.addEntity(zombie);
  world.addEntity(baby);

  Brain brain;
  auto sensor = std::make_unique<PulseSensor>(3);
  auto *pulse = sensor.get();
  Random seed(3);
  brain.addSensor(std::move(sensor), &seed);
  AI_CHECK(pulse->timeToTick() == 2);
  pulse->tick(world, *body);
  AI_CHECK(pulse->ticksFired == 0);
  pulse->tick(world, *body);
  AI_CHECK(pulse->ticksFired == 1);

  bool staggered = false;
  for (int i = 0; i < 4; ++i) {
    auto fallback = std::make_unique<PulseSensor>(64);
    auto *registered = fallback.get();
    brain.addSensor(std::move(fallback));
    AI_CHECK(registered->timeToTick() >= 0 && registered->timeToTick() < 64);
    staggered = staggered || registered->timeToTick() > 1;
  }
  AI_CHECK(staggered);

  CountingBehavior behavior({}, 12, 12);
  Random expected(81);
  world.random.setSeed(81);
  (void)expected.nextInt(1);
  AI_CHECK(behavior.tryStart(world, *body, brain, 0));
  AI_CHECK(world.random.nextInt() == expected.nextInt());

  constexpr auto visibleMemory = MemoryModuleType::NearestVisibleLivingEntities;
  constexpr auto hostileMemory = MemoryModuleType::NearestHostile;
  constexpr auto babiesMemory = MemoryModuleType::VisibleVillagerBabies;
  brain.addSensor(std::make_unique<VillagerHostilesSensor>(1));
  brain.addSensor(std::make_unique<VillagerBabiesSensor>(1));
  brain.tick(world, *body);
  AI_CHECK(!brain.hasMemoryValue(hostileMemory));
  AI_CHECK(!brain.hasMemoryValue(babiesMemory));

  auto empty = NearestVisibleLivingEntities::emptyInstance();
  brain.setMemory(visibleMemory, empty);
  AI_CHECK(brain.hasMemoryValue(visibleMemory));
  AI_CHECK(brain.nearestVisibleLivingEntities() == empty);
  brain.setMemoryWithExpiry(visibleMemory, empty, 2);
  AI_CHECK(brain.getTimeUntilExpiry(visibleMemory) == 2);
  brain.tick(world, *body);
  AI_CHECK(!brain.hasMemoryValue(hostileMemory));
  AI_CHECK(!brain.hasMemoryValue(babiesMemory));

  brain.setMemory(visibleMemory, std::make_shared<NearestVisibleLivingEntities>(
      std::vector<std::weak_ptr<Entity>>{zombie, baby}));
  brain.tick(world, *body);
  const auto hostile = brain.getMemoryAs<std::weak_ptr<Entity>>(hostileMemory);
  const auto babies =
      brain.getMemoryAs<std::vector<std::weak_ptr<Entity>>>(babiesMemory);
  AI_CHECK(hostile && hostile->lock() == zombie);
  AI_CHECK(babies && babies->size() == 1 && babies->front().lock() == baby);
}

class CallbackBehavior final : public Behavior {
public:
  CallbackBehavior() : Behavior({}, 100) {}

  std::function<void()> onStart;
  std::function<void()> onTick;
  std::function<void()> onStop;

protected:
  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return true;
  }
  void start(World &, LivingEntity &, std::int64_t) override {
    if (onStart)
      onStart();
  }
  void tick(World &, LivingEntity &, std::int64_t) override {
    if (onTick)
      onTick();
  }
  void stop(World &, LivingEntity &, std::int64_t) override {
    if (onStop)
      onStop();
  }
};

void testBrainReentrantChanges() {
  World world;
  auto mob = createMob("minecraft:zombie");
  AI_CHECK(mob != nullptr);
  Brain brain;
  int siblingTicks = 0;
  int replacementStarts = 0;
  int replacementStops = 0;
  int lastStops = 0;

  auto first = std::make_unique<CallbackBehavior>();
  first->onStart = [&] {
    auto addedDuringStart = std::make_unique<CallbackBehavior>();
    addedDuringStart->onStart = [] { AI_CHECK(false); };
    brain.addBehavior(Activity::Core, 0, std::move(addedDuringStart));
  };
  first->onTick = [&] {
    brain.removeAllBehaviors();
    AI_CHECK(brain.runningBehaviorCount() == 2);
    auto replacement = std::make_unique<CallbackBehavior>();
    replacement->onStart = [&] { ++replacementStarts; };
    replacement->onStop = [&] {
      ++replacementStops;
      brain.removeAllBehaviors();
    };
    auto last = std::make_unique<CallbackBehavior>();
    last->onStop = [&] { ++lastStops; };
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> behaviors;
    behaviors.emplace_back(0, std::move(replacement));
    behaviors.emplace_back(1, std::move(last));
    brain.addActivity(Activity::Core, std::move(behaviors));
  };
  auto sibling = std::make_unique<CallbackBehavior>();
  sibling->onTick = [&] { ++siblingTicks; };
  brain.addBehavior(Activity::Core, 0, std::move(first));
  brain.addBehavior(Activity::Core, 1, std::move(sibling));

  brain.tick(world, *mob);
  AI_CHECK(siblingTicks == 1 && replacementStarts == 0);
  AI_CHECK(brain.runningBehaviorCount() == 0);
  brain.tick(world, *mob);
  AI_CHECK(siblingTicks == 1 && replacementStarts == 1);
  brain.stopAll(world, *mob);
  AI_CHECK(replacementStops == 1 && lastStops == 1);
  AI_CHECK(brain.runningBehaviorCount() == 0);
}

class CallbackGoal final : public RecordingGoal {
public:
  using RecordingGoal::RecordingGoal;

  std::function<void()> onUse;
  std::function<void()> onStart;
  std::function<void()> onTick;
  std::function<void(World &)> onStop;

  bool canUse(World &world) override {
    if (onUse)
      onUse();
    return RecordingGoal::canUse(world);
  }
  void start(World &world) override {
    RecordingGoal::start(world);
    if (onStart)
      onStart();
  }
  void tick(World &world) override {
    RecordingGoal::tick(world);
    if (onTick)
      onTick();
  }
  void stop(World &world) override {
    RecordingGoal::stop(world);
    if (onStop)
      onStop(world);
  }
};

void testGoalSelectorReentrantChanges() {
  World world;
  GoalSelector selector;
  int selfTicks = 0;
  int selfStops = 0;
  int replacementStops = 0;
  auto goal = std::make_unique<CallbackGoal>(Goal::Flag::Move);
  auto *self = goal.get();
  goal->onUse = [&] { selector.removeGoal(self); };
  goal->onStart = [&] {
    auto temporary = std::make_unique<RecordingGoal>(Goal::Flag::Look);
    const Goal *temporaryGoal = temporary.get();
    selector.addGoal(0, std::move(temporary));
    selector.removeAllGoals([&](const Goal &candidate) {
      return &candidate == temporaryGoal;
    });
  };
  goal->onTick = [&] {
    ++selfTicks;
    selector.removeGoal(self, world);
  };
  goal->onStop = [&](World &stoppedIn) {
    AI_CHECK(&stoppedIn == &world);
    ++selfStops;
    auto replacement =
        std::make_unique<CallbackGoal>(Goal::Flag::Move, true, true);
    replacement->onStop = [&replacementStops](World &) { ++replacementStops; };
    selector.addGoal(10, std::move(replacement));
  };
  selector.addGoal(0, std::move(goal));

  selector.tick(world);
  AI_CHECK(selfTicks == 1 && selfStops == 1);
  AI_CHECK(selector.availableGoals().size() == 1);
  AI_CHECK(!selector.hasRunningGoalWithFlag(Goal::Flag::Move));
  selector.tick(world);
  AI_CHECK(selector.hasRunningGoalWithFlag(Goal::Flag::Move));
  selector.removeGoal(selector.availableGoals().front()->getGoal());
  AI_CHECK(selector.availableGoals().empty() && replacementStops == 1);

  auto standalone = std::make_unique<CallbackGoal>(Goal::Flag::Move, true, true);
  auto *standaloneGoal = standalone.get();
  standalone->onStop = [&replacementStops](World &) { ++replacementStops; };
  selector.addGoal(0, std::move(standalone));
  selector.tick(world);
  standaloneGoal->onTick = [&] {
    selector.removeAllGoals([](const Goal &) { return true; });
  };
  selector.tickRunningGoals(world, false);
  // 26.1 GoalSelector.removeAllGoals erases matching wrappers directly without
  // calling stop() (GoalSelector.java:33-44).
  AI_CHECK(selector.availableGoals().empty() &&
           !selector.hasRunningGoalWithFlag(Goal::Flag::Move) &&
           replacementStops == 1);

  GoalSelector unticked;
  auto first = std::make_unique<CallbackGoal>(Goal::Flag::Move);
  auto second = std::make_unique<CallbackGoal>(Goal::Flag::Look);
  const Goal *firstGoal = first.get();
  const Goal *secondGoal = second.get();
  first->onStop = [&](World &) { unticked.removeGoal(secondGoal); };
  second->onStop = [&](World &stoppedIn) {
    AI_CHECK(&stoppedIn == &world);
    ++replacementStops;
  };
  unticked.addGoal(0, std::move(first));
  unticked.addGoal(0, std::move(second));
  for (const auto &wrapper : unticked.availableGoals())
    wrapper->start(world);
  unticked.removeGoal(firstGoal, world);
  AI_CHECK(unticked.availableGoals().empty() && replacementStops == 2);
}

void testBinaryHeapStaleIndex() {
  BinaryHeap heap;
  Node stale;
  stale.f = 3.0f;
  heap.insert(&stale);
  heap.clear();
  AI_CHECK(!heap.inOpenSet(&stale));
  heap.changeCost(&stale, 1.0f);
  heap.remove(&stale);

  Node current;
  current.f = 5.0f;
  heap.insert(&current);
  AI_CHECK(!heap.inOpenSet(&stale) && heap.inOpenSet(&current));
  heap.changeCost(&stale, 0.0f);
  heap.remove(&stale);
  AI_CHECK(stale.f == 3.0f && current.f == 5.0f);
  AI_CHECK(heap.size() == 1 && heap.pop() == &current);

  auto released = std::make_unique<Node>();
  heap.insert(released.get());
  released.reset();
  heap.clear();
  AI_CHECK(heap.isEmpty());
}

void testStandaloneSwimPathType() {
  World world;
  world.loadChunk(0, 0);
  const Pos water{1, 64, 1};
  const Pos surface = water.relative(Direction::Up);
  world.setBlock(water, Blocks::WATER.defaultState());
  world.setBlock(surface, Blocks::WATER.defaultState());
  auto mob = createMob("minecraft:zombie");
  AI_CHECK(mob != nullptr);
  SwimNodeEvaluator swim;
  NodeEvaluator &evaluator = swim;

  AI_CHECK(swim.getStart() == nullptr);
  AI_CHECK(evaluator.getPathType(world, *mob, water) == PathType::WATER);
  AI_CHECK(evaluator.getPathType(world, *mob, surface.relative(Direction::Up)) ==
           PathType::BREACH);
  swim.prepare(world, *mob);
  swim.done();
  AI_CHECK(swim.getStart() == nullptr);
  AI_CHECK(swim.getPathType(world, *mob, water) == PathType::WATER);
}

void testLargeGossipValues() {
  const EntityUuid target{1, 2, 3, 4};
  constexpr auto maxValue = std::numeric_limits<std::int32_t>::max();
  auto saved = nbt::Tag::makeList(10);
  const auto append = [&](GossipType type, std::int32_t value) {
    auto entry = nbt::Tag::makeCompound();
    entry.put("Target", nbt::Tag::makeIntArray({1, 2, 3, 4}));
    entry.put("Type", nbt::Tag::makeString(gossipTypeName(type)));
    entry.put("Value", nbt::Tag::makeInt(value));
    saved.asList().push_back(std::move(entry));
  };
  append(GossipType::Trading, maxValue);
  append(GossipType::MajorPositive, maxValue);

  GossipContainer gossip;
  gossip.load(saved);
  AI_CHECK(gossip.getReputation(target) == -6);
  AI_CHECK(gossip.getCountForType(GossipType::MajorPositive, [](double value) {
    return value == maxValue - 4;
  }) == 1);

  Random random(123);
  GossipContainer recipient;
  recipient.transferFrom(gossip, random, 1);
  AI_CHECK(recipient.empty());
  gossip.add(target, GossipType::MajorPositive, 1);
  AI_CHECK(gossip.getReputation(target) == maxValue);
  recipient.transferFrom(gossip, random, 1);
  AI_CHECK(recipient.getReputation(target) == maxValue - 20);
  gossip.remove(target, GossipType::Trading,
                std::numeric_limits<std::int32_t>::min());
  AI_CHECK(gossip.empty());

  constexpr std::int32_t largeRange = 1'500'000'000;
  saved.asList().clear();
  append(GossipType::Trading, largeRange);
  gossip.load(saved);
  recipient.clear();
  Random rejectingRandom(0);
  recipient.transferFrom(gossip, rejectingRandom, 1);
  AI_CHECK(recipient.getReputation(target) == largeRange - 20);
}

int countDroppedItems(const World &world, std::string_view itemId) {
  int count = 0;
  for (const auto &entity : world.entities) {
    if (const auto *drop = dynamic_cast<const ItemEntity *>(entity.get());
        drop && !drop->isRemoved() && drop->item.is(itemId)) {
      count += drop->item.count;
    }
  }
  return count;
}

void testItemFrameSupportDrops() {
  const auto checkDrops = [](bool glow, bool entityDrops, float dropChance) {
    World world;
    world.loadChunk(0, 0);
    world.rules.entityDrops = entityDrops;
    const Pos attach{1, 64, 1};
    const Pos support = attach.relative(Direction::West);
    world.setBlock(support, Blocks::STONE.defaultState());
    std::shared_ptr<ItemFrame> frame;
    if (glow)
      frame = std::make_shared<GlowItemFrame>(attach, Direction::East);
    else
      frame = std::make_shared<ItemFrame>(attach, Direction::East);
    frame->dropChance = dropChance;
    world.addEntity(frame);
    frame->setFramedItem(world, itemStack(Items::LEAD, 1));
    AI_CHECK(frame->survives(world));
    world.setBlock(support, Blocks::AIR.defaultState());

    for (int tick = 0; tick < 220; ++tick)
      frame->tick(world);
    AI_CHECK(frame->isRemoved() && frame->framedItem().empty());
    AI_CHECK(countDroppedItems(world, frame->frameItemId()) ==
             static_cast<int>(entityDrops));
    AI_CHECK(countDroppedItems(world, "minecraft:lead") ==
             static_cast<int>(entityDrops && dropChance == 1.0f));
  };
  checkDrops(false, true, 1.0f);
  checkDrops(true, true, 1.0f);
  checkDrops(false, true, 0.0f);
  checkDrops(true, false, 1.0f);
}

void testLeashKnotDetachesAllMobs() {
  World world;
  world.loadChunk(0, 0);
  world.rules.entityDrops = true;
  auto knot = LeashFenceKnotEntity::createKnot(world, Pos{1, 64, 1});
  auto first = createMob("minecraft:cow");
  auto second = createMob("minecraft:cow");
  AI_CHECK(first && second);
  first->setPos({1.5, 64.0, 1.5});
  second->setPos({2.5, 64.0, 1.5});
  world.addEntity(first);
  world.addEntity(second);
  first->setLeashedTo(*knot);
  second->setLeashHolderUuid(knot->uuid);
  world.entities.shrink_to_fit();

  AI_CHECK(knot->hurt(world, DamageKind::Generic, 1.0f));
  AI_CHECK(knot->isRemoved());
  AI_CHECK(!first->isLeashed() && !first->hasLeash() && !second->isLeashed());
  AI_CHECK(countDroppedItems(world, "minecraft:lead") == 2);
}

class CountingMeleeGoal final : public MeleeAttackGoal {
public:
  using MeleeAttackGoal::MeleeAttackGoal;
  using MeleeAttackGoal::getAttackInterval;
  using MeleeAttackGoal::getTicksUntilNextAttack;

  int pathDelay() const noexcept { return ticksUntilNextPathRecalculation_; }
  int attacks = 0;

protected:
  void checkAndPerformAttack(World &world, LivingEntity &target) override {
    if (canPerformAttack(world, target)) {
      resetAttackCooldown();
      ++attacks;
    }
  }
};

void testMeleeAttackCooldown() {
  World world;
  world.loadChunk(0, 0);
  auto attacker =
      std::dynamic_pointer_cast<PathfinderMob>(createMob("minecraft:zombie"));
  auto target = createMob("minecraft:cow");
  AI_CHECK(attacker && target);
  attacker->setPos({1.5, 64.0, 1.5});
  target->setPos({2.0, 64.0, 1.5});
  world.addEntity(attacker);
  world.addEntity(target);
  attacker->setTarget(target);

  CountingMeleeGoal goal(*attacker, 1.0, true);
  goal.start(world);
  Random expectedRandom = world.random;
  const int basePathDelay = 4 + expectedRandom.nextInt(7);
  goal.tick(world);
  AI_CHECK(goal.pathDelay() == basePathDelay ||
           goal.pathDelay() == basePathDelay + 15);
  AI_CHECK(goal.getAttackInterval() == 20);
  AI_CHECK(goal.attacks == 1 && goal.getTicksUntilNextAttack() == 20);
  for (int tick = 1; tick < 20; ++tick) {
    goal.tick(world);
    AI_CHECK(goal.attacks == 1);
  }
  goal.tick(world);
  AI_CHECK(goal.attacks == 2);
}

void testTargetAcquisitionAndRetaliation() {
  World world;
  world.loadChunk(0, 0);
  auto mob = std::dynamic_pointer_cast<PathfinderMob>(createMob("minecraft:zombie"));
  AI_CHECK(mob != nullptr);
  mob->setPos(1.5, 64.0, 1.5);
  world.addEntity(mob);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{5.5, 64.0, 1.5});
  player->creative = false;
  world.addEntity(player);
  auto cow = createMob("minecraft:cow");
  AI_CHECK(cow != nullptr);
  cow->setPos(6.5, 64.0, 1.5);
  world.addEntity(cow);
  const auto setWall = [&](const BlockState &state) {
    for (int y = 64; y <= 66; ++y)
      world.setBlock({3, y, 1}, state);
    mob->sensing().tick();
  };

  NearestAttackableTargetGoal nearest(
      *mob, NearestAttackableTargetGoal::TargetClass::Player, 0, false, false, {});
  LookAtPlayerGoal lookAtPlayer(*mob, 8.0f, 1.0f);
  LookAtPlayerGoal lookAtLiving(*mob, 8.0f, 1.0f, false, false);
  setWall(Blocks::STONE.defaultState());
  AI_CHECK(!nearest.canUse(world));
  AI_CHECK(!lookAtPlayer.canUse(world));
  AI_CHECK(!lookAtLiving.canUse(world));
  setWall(Blocks::AIR.defaultState());
  AI_CHECK(nearest.canUse(world));
  AI_CHECK(lookAtPlayer.canUse(world));
  AI_CHECK(lookAtLiving.canUse(world));
  nearest.start(world);
  setWall(Blocks::STONE.defaultState());
  for (int tick = 0; tick < 65; ++tick)
    AI_CHECK(nearest.canContinueToUse(world));

  mob->tickCount = 1;
  mob->setLastHurtByMob(player);
  HurtByTargetGoal retaliate(*mob);
  world.rules.universalAnger = true;
  AI_CHECK(!retaliate.canUse(world));
  world.rules.universalAnger = false;
  AI_CHECK(retaliate.canUse(world));
}

void testLiveTemptRange() {
  World world;
  world.loadChunk(0, 0);
  auto mob = std::dynamic_pointer_cast<PathfinderMob>(createMob("minecraft:cow"));
  AI_CHECK(mob != nullptr);
  mob->setPos(1.5, 64.0, 1.5);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{14.5, 64.0, 1.5});
  player->setItemSlot(EquipmentSlot::OffHand, itemStack(Items::WHEAT, 1));
  world.addEntity(player);
  TemptGoal goal(*mob, 1.0, [](const ItemStack &stack) {
    return stack.is(Items::WHEAT);
  }, false);
  mob->attributes().setBaseValue(AttributeId::TemptRange, 14.0);
  AI_CHECK(goal.canUse(world));
  mob->attributes().setBaseValue(AttributeId::TemptRange, 12.0);
  AI_CHECK(!goal.canUse(world));
}

void testPanicDamageAndTargetVisibility() {
  World world;
  world.loadChunk(0, 0);
  auto cow = std::dynamic_pointer_cast<PathfinderMob>(createMob("minecraft:cow"));
  auto zombie = createMob("minecraft:zombie");
  AI_CHECK(cow && zombie);
  cow->setPos(5.5, 64.0, 5.5);
  world.setBlock({6, 64, 5}, Blocks::WATER.defaultState());
  world.setGameTime(100);
  cow->igniteForTicks(100);
  PanicGoal panic(*cow, 1.0);
  AI_CHECK(!panic.canUse(world));
  cow->recordLastDamageSource(world, DamageSource::fromKind(DamageKind::Generic));
  AI_CHECK(!panic.canUse(world));
  cow->recordLastDamageSource(world, DamageSource::fromKind(DamageKind::OnFire));
  AI_CHECK(panic.canUse(world));
  world.setGameTime(140);
  AI_CHECK(panic.canUse(world));
  world.setGameTime(141);
  AI_CHECK(!panic.canUse(world));

  zombie->setPos(1.5, 64.0, 1.5);
  ServerPlayer player(world, Vec3{10.5, 64.0, 1.5});
  auto condition = TargetingConditions::forNonCombat();
  condition.setRange(10.0).ignoreLineOfSight();
  AI_CHECK(condition.test(world, zombie.get(), player));
  player.setPose(Pose::Crouching);
  AI_CHECK(!condition.test(world, zombie.get(), player));
  player.setPose(Pose::Standing);
  player.setItemSlot(EquipmentSlot::Head, itemStack(Items::ZOMBIE_HEAD, 1));
  AI_CHECK(!condition.test(world, zombie.get(), player));
  player.setPos(4.5, 64.0, 1.5);
  player.setInvisible(true);
  AI_CHECK(!condition.test(world, zombie.get(), player));
  player.setItemSlot(EquipmentSlot::Head, itemStack(Items::IRON_HELMET, 1));
  player.setItemSlot(EquipmentSlot::Chest, itemStack(Items::IRON_CHESTPLATE, 1));
  AI_CHECK(condition.test(world, zombie.get(), player));
}

void testInteractionEntityAttack() {
  class TestProjectile : public Projectile {
  public:
    TestProjectile() : Projectile("minecraft:snowball") {}
    using Projectile::canHitEntity;
  };
  World world;
  world.setGameTime(37);
  ServerPlayer player(world, Vec3{4.5, 64.0, 4.5});
  InteractionEntity interaction;
  interaction.setPos(5.5, 64.0, 4.5);
  (void)player.attack(world, interaction);
  AI_CHECK(interaction.attackRecord().has_value());
  AI_CHECK(interaction.attackRecord()->player == player.uuid);
  AI_CHECK(interaction.attackRecord()->timestamp == 37);
  AI_CHECK(!TestProjectile().canHitEntity(interaction));
}

class BowTestMob final : public Mob, public RangedAttackMob {
public:
  BowTestMob() : Mob("minecraft:zombie") {}
  using LivingEntity::updatingUsingItem;

  void performRangedAttack(World &, LivingEntity &, float power) override {
    AI_CHECK(power == 1.0f);
    AI_CHECK(!isUsingItem() && usedItemHand() == EquipmentSlot::OffHand);
    ++shots;
  }

  int shots = 0;
};

void testOffhandBowDrawAndRelease() {
  World world;
  world.loadChunk(0, 0);
  BowTestMob mob;
  auto target = createMob("minecraft:cow");
  AI_CHECK(target != nullptr);
  mob.setPos(1.5, 64.0, 1.5);
  target->setPos(5.5, 64.0, 1.5);
  world.addEntity(target);
  mob.setTarget(target);
  mob.setItemSlot(EquipmentSlot::OffHand, itemStack(Items::BOW, 1));
  RangedBowAttackGoal goal(mob, mob, 1.0, 20, 15.0f);
  AI_CHECK(goal.canUse(world));
  goal.start(world);
  goal.tick(world);
  AI_CHECK(mob.isUsingOffHand() && mob.useItem().is(Items::BOW));
  for (int tick = 1; tick <= 20; ++tick) {
    AI_CHECK(mob.shots == 0);
    mob.updatingUsingItem(world);
    goal.tick(world);
  }
  AI_CHECK(mob.shots == 1);
}

void testTryFindWaterOrder() {
  World world;
  world.loadChunk(0, 0);
  auto mob = std::dynamic_pointer_cast<PathfinderMob>(createMob("minecraft:cod"));
  AI_CHECK(mob != nullptr);
  mob->setPos(5.5, 64.5, 5.5);
  mob->onGround = true;
  world.setBlock({5, 65, 5}, Blocks::WATER.defaultState());
  TryFindWaterGoal goal(*mob);
  AI_CHECK(goal.getFlags() == 0 && goal.canUse(world));
  goal.start(world);
  AI_CHECK(!mob->moveControl().hasWanted());

  world.setBlock({3, 64, 3}, Blocks::WATER.defaultState());
  world.setBlock({4, 63, 3}, Blocks::WATER.defaultState());
  world.setBlock({5, 63, 3}, Blocks::WATER.defaultState());
  world.setBlock({5, 62, 4}, Blocks::WATER.defaultState());
  goal.start(world);
  AI_CHECK(mob->moveControl().hasWanted());
  AI_CHECK(mob->moveControl().getWantedX() == 4.0);
  AI_CHECK(mob->moveControl().getWantedY() == 63.0);
  AI_CHECK(mob->moveControl().getWantedZ() == 3.0);
}

void testBreathAirAndSwimmingSearch() {
  class RecordingNavigation : public GroundPathNavigation {
  public:
    using GroundPathNavigation::GroundPathNavigation;
    std::unique_ptr<Path> createPath(World &, Pos pos, int) override {
      requested = pos;
      return nullptr;
    }
    Pos requested{};
  };
  class TestSwimmer : public PathfinderMob {
  public:
    TestSwimmer() : PathfinderMob("minecraft:cod") {}
  protected:
    std::unique_ptr<PathNavigation> createNavigation() override {
      return std::make_unique<RecordingNavigation>(*this);
    }
  };
  class SwimmingGoal : public RandomSwimmingGoal {
  public:
    using RandomSwimmingGoal::RandomSwimmingGoal;
    using RandomSwimmingGoal::getPosition;
  };

  World world;
  world.loadChunk(0, 0);
  TestSwimmer mob;
  mob.setPos(5.5, 64.0, 5.5);
  BreathAirGoal air(mob);
  air.start(world);
  const auto &navigation =
      static_cast<const RecordingNavigation &>(mob.navigation());
  AI_CHECK(navigation.requested == (Pos{4, 65, 4}));

  world.random.setSeed(31);
  auto expected = DefaultRandomPos::getPos(world, mob, 10, 7);
  for (int i = 0; i < 10 && expected; ++i)
    expected = DefaultRandomPos::getPos(world, mob, 10, 7);
  const int next = world.random.nextInt();
  world.random.setSeed(31);
  const auto found = SwimmingGoal(mob, 1.0).getPosition(world);
  AI_CHECK(found.has_value() == expected.has_value());
  if (found && expected)
    AI_CHECK((*found - *expected).lengthSqr() == 0.0);
  AI_CHECK(world.random.nextInt() == next);
}

void testClimberAndCauldronNavigation() {
  World world;
  world.loadChunk(0, 0);
  auto mob = createMob("minecraft:zombie");
  AI_CHECK(mob != nullptr);
  mob->onGround = false;
  mob->setPos(3.25, 64.5, 2.5);
  WallClimberNavigation climber(*mob);
  (void)climber.createPath(world, Pos{2, 64, 2}, 0);
  climber.tick(world);
  AI_CHECK(mob->moveControl().hasWanted());
  mob->moveControl().setWait();
  mob->setPos(2.5, 70.5, 2.5);
  climber.tick(world);
  mob->setPos(3.25, 64.5, 2.5);
  climber.tick(world);
  AI_CHECK(!mob->moveControl().hasWanted());

  world.setBlock({2, 64, 2}, Blocks::CAULDRON.defaultState());
  GroundPathNavigation ground(*mob);
  const Node cauldron(2, 64, 2);
  Node next(3, 65, 2);
  next.type = PathType::WALKABLE;
  AI_CHECK(ground.moveTo(world, std::make_unique<Path>(
      std::vector<Node>{cauldron, next}, next.asBlockPos(), true), 1.0));
  AI_CHECK(ground.getPath()->getNode(0).y == 65);
  AI_CHECK(ground.getPath()->getNode(1).type == PathType::WALKABLE);
}

void testSwimWaypointsAndWaterloggedStairs() {
  World world;
  world.loadChunk(0, 0);
  auto mob = createMob("minecraft:cod");
  AI_CHECK(mob != nullptr);
  mob->setPos(2.75, 64.0, 1.5);
  WaterBoundPathNavigation navigation(*mob, true);
  Node first(4, 64, 1);
  first.type = PathType::WATER;
  Node second(5, 64, 1);
  second.type = PathType::WATER;
  AI_CHECK(navigation.moveTo(std::make_unique<Path>(
      std::vector<Node>{first, second}, second.asBlockPos(), true), 1.0));
  const Pos obstruction{3, 64, 1};
  world.setBlock(obstruction, Blocks::STONE.defaultState());
  navigation.tick(world);
  AI_CHECK(navigation.getPath()->getNextNodeIndex() == 0);
  world.setBlock(obstruction, Blocks::WATER.defaultState());
  navigation.tick(world);
  AI_CHECK(navigation.getPath()->getNextNodeIndex() == 1);
  mob->setPos(5.5, 64.8, 1.5);
  navigation.tick(world);
  AI_CHECK(navigation.isDone());

  const Pos probe{7, 64, 1};
  SwimNodeEvaluator swim;
  world.setBlock(probe, Blocks::OAK_STAIRS.defaultState().with("waterlogged", "true"));
  AI_CHECK(swim.getPathType(world, *mob, probe) == PathType::BLOCKED);
  AI_CHECK(swim.getPathType(world, *mob, probe.relative(Direction::Up)) == PathType::BLOCKED);
  world.setBlock(probe, Blocks::OAK_SLAB.defaultState().with("waterlogged", "true"));
  AI_CHECK(swim.getPathType(world, *mob, probe) == PathType::WATER);
  AI_CHECK(swim.getPathType(world, *mob, probe.relative(Direction::Up)) == PathType::BREACH);
}

} // namespace

int main() {
  testGoalSelector();
  testLookControl();
  testJumpControl();
  testBodyRotationControl();
  testSensing();
  testBrain();
  testBrainRandomAndVisibilitySnapshot();
  testBrainReentrantChanges();
  testGoalSelectorReentrantChanges();
  testBinaryHeapStaleIndex();
  testStandaloneSwimPathType();
  testLargeGossipValues();
  testItemFrameSupportDrops();
  testLeashKnotDetachesAllMobs();
  testMeleeAttackCooldown();
  testTargetAcquisitionAndRetaliation();
  testPanicDamageAndTargetVisibility();
  testInteractionEntityAttack();
  testLiveTemptRange();
  testOffhandBowDrawAndRelease();
  testTryFindWaterOrder();
  testBreathAirAndSwimmingSearch();
  testClimberAndCauldronNavigation();
  testSwimWaypointsAndWaterloggedStairs();
  return 0;
}
