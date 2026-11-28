#include "redstone/world/entity/ai/brain/brain.hpp"
#include "redstone/world/entity/ai/control/body_rotation_control.hpp"
#include "redstone/world/entity/ai/control/jump_control.hpp"
#include "redstone/world/entity/ai/control/look_control.hpp"
#include "redstone/world/entity/ai/goal/goal.hpp"
#include "redstone/world/entity/ai/goal/goal_selector.hpp"
#include "redstone/world/entity/ai/sensing/sensing.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/level/engine.hpp"
#include "redstone/world/level/world_diagnostics.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {
using namespace redstone;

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

  // Sensor cadence: scanRate = 3 fires on tick 1 (timeToTick 0->-1<=0 -> reset 3),
  // then skips ticks 2 and 3, fires again on tick 4.
  auto sensorPtr = std::make_unique<PulseSensor>(3);
  auto *sensor = sensorPtr.get();
  brain.addSensor(std::move(sensorPtr));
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

} // namespace

int main() {
  testGoalSelector();
  testLookControl();
  testJumpControl();
  testBodyRotationControl();
  testSensing();
  testBrain();
  return 0;
}
