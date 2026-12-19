#pragma once
/// @file brain.hpp
/// @brief 26.1 生物大脑 AI 框架：`Brain`、`Sensor`、`Behavior`、`Activity` 与记忆模块系统。
///
/// 源码对照：`net.minecraft.world.entity.ai.Brain`、
/// `memory/MemoryModuleType.java`、`memory/ExpirableValue.java`、
/// `memory/MemorySlot.java`、`memory/MemoryStatus.java`、
/// `sensing/Sensor.java`、`behavior/Behavior.java`、`schedule/Activity.java`。

#include "tuff/core/hash.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <array>
#include <concepts>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace tuff {

class Brain;
class Entity;
class LivingEntity;
class World;

/// 记忆模块标识枚举，对应原版 26.1 `MemoryModuleType`。
enum class MemoryModuleType : std::uint16_t {
  Dummy = 0,
  Home,
  JobSite,
  PotentialJobSite,
  MeetingPoint,
  SecondaryJobSite,
  NearestLivingEntities,
  NearestVisibleLivingEntities,
  VisibleVillagerBabies,
  NearestPlayers,
  NearestVisiblePlayer,
  NearestVisibleAttackablePlayer,
  NearestVisibleAttackablePlayers,
  WalkTarget,
  LookTarget,
  AttackTarget,
  AttackCoolingDown,
  InteractTarget,
  BreedTarget,
  RideTarget,
  Path,
  DoorsToClose,
  NearestBed,
  HurtBy,
  HurtByEntity,
  AvoidTarget,
  NearestHostile,
  NearestAttackable,
  HidingPlace,
  HeardBellTime,
  CantReachWalkTargetSince,
  GolemDetectedRecently,
  DangerDetectedRecently,
  LastSlept,
  LastWoken,
  LastWorkedAtPoi,
  NearestVisibleAdult,
  NearestVisibleWantedItem,
  NearestVisibleNemesis,
  TemptingPlayer,
  TemptationCooldownTicks,
  GazeCooldownTicks,
  IsTempted,
  LongJumpCooldownTicks,
  LongJumpMidJump,
  HasHuntingCooldown,
  RamCooldownTicks,
  RamTarget,
  IsInWater,
  IsPregnant,
  IsPanicking,
  AngryAt,
  UniversalAnger,
  AdmiringItem,
  AdmiringDisabled,
  HuntedRecently,
  CelebrateLocation,
  Dancing,
  AteRecently,
  NearestRepellent,
  Pacified,
  DisturbanceLocation,
  ItemPickupCooldownTicks,
  NearestVisibleAdultPiglins,
  NearbyAdultPiglins,
  NearestPlayerHoldingWantedItem,
  NearestTargetablePlayerNotWearingGold,
  NearestVisibleZombified,
  NearestVisibleHuntableHoglin,
  NearestVisibleBabyHoglin,
  VisibleAdultPiglinCount,
  VisibleAdultHoglinCount,
  TimeTryingToReachAdmireItem,
  DisableWalkToAdmireItem,
  IsEmerging,
  RoarTarget,
  RoarSoundDelay,
  RoarSoundCooldown,
  IsSniffing,
  SniffCooldown,
  DigCooldown,
  TouchCooldown,
  VibrationCooldown,
  RecentProjectile,
  SonicBoomCooldown,
  SonicBoomSoundCooldown,
  SonicBoomSoundDelay,
  BreezeJumpCooldown,
  BreezeJumpInhaling,
  BreezeJumpTarget,
  BreezeLeavingWater,
  BreezeShoot,
  BreezeShootCharging,
  BreezeShootRecovering,
  BreezeShootCooldown,
  LikedPlayer,
  LikedNoteblockPosition,
  LikedNoteblockCooldownTicks,
  SnifferSniffingTarget,
  SnifferDigging,
  SnifferHappy,
};

/// 记忆槽位前置状态条件，对应原版 26.1 `MemoryStatus`。
enum class MemoryStatus : std::uint8_t {
  ValuePresent,
  ValueAbsent,
  Registered,
};

/// 生物行为活动状态，对应原版 26.1 `net.minecraft.world.entity.schedule.Activity`。
enum class Activity : std::uint8_t {
  Core = 0,
  Idle,
  Work,
  Play,
  Rest,
  Meet,
  Panic,
  Raid,
  PreRaid,
  Hide,
  Fight,
  Celebrate,
  AdmireItem,
  Avoid,
  Ride,
  PlayDead,
  LongJump,
  Ram,
  Tongue,
  Swim,
  LaySpawn,
  Sniff,
  Investigate,
  Roar,
  Emerge,
  Dig,
};

/// 懒加载可见生物列表缓存，对应原版 26.1
/// `net.minecraft.world.entity.ai.memory.NearestVisibleLivingEntities`。
/// 保存按距离升序排列的邻近存活生物弱引用列表，并按需以实体 ID 懒缓存
/// `body.hasLineOfSight(world, target)` 结果；查询方法一律先评估廉价谓词再判定视线。
class NearestVisibleLivingEntities {
public:
  NearestVisibleLivingEntities() = default;
  explicit NearestVisibleLivingEntities(
      std::vector<std::weak_ptr<Entity>> nearby)
      : nearbyEntities_(std::move(nearby)) {}

  static std::shared_ptr<NearestVisibleLivingEntities> emptyInstance();

  bool empty() const noexcept { return nearbyEntities_.empty(); }
  std::size_t nearbyCount() const noexcept { return nearbyEntities_.size(); }
  const std::vector<std::weak_ptr<Entity>> &nearbyEntities() const noexcept {
    return nearbyEntities_;
  }

  std::size_t losCacheSize() const noexcept {
    return static_cast<std::size_t>(inlineCount_) +
           (overflowCache_ ? overflowCache_->size() : 0u);
  }
  std::size_t losComputedCount() const noexcept { return losComputedCount_; }

  bool hasLineOfSight(World &world, const LivingEntity &body,
                      const Entity &target);

  bool contains(World &world, const LivingEntity &body, const Entity &target);

  template <class Pred>
    requires std::predicate<Pred &, const Entity &>
  bool contains(World &world, const LivingEntity &body, Pred &&pred) {
    for (const auto &wp : nearbyEntities_) {
      auto sp = wp.lock();
      if (!sp || !isEntityVisibleCandidate(*sp))
        continue;
      if (pred(*sp) && hasLineOfSight(world, body, *sp))
        return true;
    }
    return false;
  }

  template <class Pred>
    requires std::predicate<Pred &, const Entity &>
  std::shared_ptr<Entity> findClosest(World &world, const LivingEntity &body,
                                      Pred &&pred) {
    for (const auto &wp : nearbyEntities_) {
      auto sp = wp.lock();
      if (!sp || !isEntityVisibleCandidate(*sp))
        continue;
      if (pred(*sp) && hasLineOfSight(world, body, *sp))
        return sp;
    }
    return nullptr;
  }

  template <class Pred>
    requires std::predicate<Pred &, const Entity &>
  std::vector<std::weak_ptr<Entity>>
  findAll(World &world, const LivingEntity &body, Pred &&pred) {
    std::vector<std::weak_ptr<Entity>> result;
    for (const auto &wp : nearbyEntities_) {
      auto sp = wp.lock();
      if (!sp || !isEntityVisibleCandidate(*sp))
        continue;
      if (pred(*sp) && hasLineOfSight(world, body, *sp))
        result.emplace_back(std::move(sp));
    }
    return result;
  }

  template <class Pred, class Fn>
    requires std::predicate<Pred &, const Entity &> &&
             std::invocable<Fn &, const std::shared_ptr<Entity> &>
  void forEachVisible(World &world, const LivingEntity &body, Pred &&pred,
                      Fn &&fn) {
    for (const auto &wp : nearbyEntities_) {
      auto sp = wp.lock();
      if (!sp || !isEntityVisibleCandidate(*sp))
        continue;
      if (pred(*sp) && hasLineOfSight(world, body, *sp))
        fn(sp);
    }
  }

private:
  static bool isEntityVisibleCandidate(const Entity &entity) noexcept;

  static constexpr std::size_t kInlineCacheCap = 8;
  struct CacheEntry {
    int id = 0;
    bool visible = false;
  };

  std::vector<std::weak_ptr<Entity>> nearbyEntities_;
  std::array<CacheEntry, kInlineCacheCap> inlineCache_{};
  std::uint8_t inlineCount_ = 0;
  std::size_t losComputedCount_ = 0;
  std::unique_ptr<phmap::flat_hash_map<int, bool>> overflowCache_;
};

/// 跨维度方块坐标记忆项，对应原版 26.1 `net.minecraft.core.GlobalPos`。
struct BrainGlobalPos {
  std::string dimension;
  Pos pos{};
  bool operator==(const BrainGlobalPos &) const = default;
};

/// 记忆值多态容器。
using MemoryValue =
    std::variant<std::monostate, bool, int, std::int64_t, float, double, Pos,
                 Vec3, std::array<std::int32_t, 4>, std::weak_ptr<Entity>,
                 std::vector<std::weak_ptr<Entity>>,
                 std::shared_ptr<NearestVisibleLivingEntities>, BrainGlobalPos,
                 std::vector<BrainGlobalPos>>;

/// 带过期时间（TTL）的记忆槽位值，对应原版 `ExpirableValue` 与 `MemorySlot`。
struct ExpirableValue {
  static constexpr std::int64_t kNeverExpire =
      std::numeric_limits<std::int64_t>::max();

  MemoryValue value{std::monostate{}};
  std::int64_t ttl = kNeverExpire;

  static ExpirableValue of(MemoryValue v) {
    return ExpirableValue{std::move(v), kNeverExpire};
  }

  static ExpirableValue of(MemoryValue v, std::int64_t timeToLive) {
    return ExpirableValue{std::move(v), timeToLive};
  }

  bool hasValue() const noexcept {
    return !std::holds_alternative<std::monostate>(value);
  }

  bool canExpire() const noexcept { return ttl != kNeverExpire; }

  bool hasExpired() const noexcept { return canExpire() && ttl <= 0; }

  void tick() noexcept {
    if (hasValue() && canExpire()) {
      if (hasExpired()) {
        clear();
      } else {
        --ttl;
      }
    }
  }

  void set(MemoryValue v, std::int64_t timeToLive = kNeverExpire) noexcept {
    value = std::move(v);
    ttl = timeToLive;
  }

  void clear() noexcept {
    value = std::monostate{};
    ttl = kNeverExpire;
  }
};

/// 传感器抽象基类，对应原版 26.1 `net.minecraft.world.entity.ai.sensing.Sensor`。
class Sensor {
public:
  static constexpr int kDefaultScanRate = 20;

  explicit Sensor(int scanRate = kDefaultScanRate);
  virtual ~Sensor() = default;

  void randomlyDelayStart(Random &random);
  void tick(World &world, LivingEntity &body);

  virtual void doTick(World &world, LivingEntity &body) = 0;
  /// 对应原版 `Sensor.requires()`（因 `requires` 是 C++20 关键字，命名为 `requiredMemories`）。
  virtual std::vector<MemoryModuleType> requiredMemories() const = 0;

  int scanRate() const noexcept { return scanRate_; }
  std::int64_t timeToTick() const noexcept { return timeToTick_; }

  void attachBrain(Brain *brain) noexcept { brain_ = brain; }
  Brain *brain() const noexcept { return brain_; }

protected:
  int scanRate_ = kDefaultScanRate;
  std::int64_t timeToTick_ = 0;
  Brain *brain_ = nullptr;
};

/// 行为节点抽象基类，对应原版 26.1 `Behavior` 与 `BehaviorControl`。
class Behavior {
public:
  enum class Status : std::uint8_t {
    Stopped = 0,
    Running = 1,
  };

  static constexpr int kDefaultDuration = 60;
  using EntryCondition = std::vector<std::pair<MemoryModuleType, MemoryStatus>>;

  explicit Behavior(EntryCondition entryCondition,
                    int duration = kDefaultDuration);
  Behavior(EntryCondition entryCondition, int minDuration, int maxDuration);
  virtual ~Behavior() = default;

  Status getStatus() const noexcept { return status_; }
  std::vector<MemoryModuleType> getRequiredMemories() const;
  const EntryCondition &entryCondition() const noexcept {
    return entryCondition_;
  }
  std::int64_t endTimestamp() const noexcept { return endTimestamp_; }
  int minDuration() const noexcept { return minDuration_; }
  int maxDuration() const noexcept { return maxDuration_; }

  bool tryStart(World &world, LivingEntity &body, std::int64_t timestamp);
  bool tryStart(World &world, LivingEntity &body, Brain &brain,
                std::int64_t timestamp);

  void tickOrStop(World &world, LivingEntity &body, std::int64_t timestamp);
  void tickOrStop(World &world, LivingEntity &body, Brain &brain,
                  std::int64_t timestamp);

  void doStop(World &world, LivingEntity &body, std::int64_t timestamp);
  void doStop(World &world, LivingEntity &body, Brain &brain,
              std::int64_t timestamp);

  void attachBrain(Brain *brain) noexcept { brain_ = brain; }
  Brain *brain() const noexcept { return brain_; }

protected:
  virtual bool checkExtraStartConditions(World &world, LivingEntity &body) {
    (void)world;
    (void)body;
    return true;
  }

  virtual bool canStillUse(World &world, LivingEntity &body,
                           std::int64_t timestamp) {
    (void)world;
    (void)body;
    (void)timestamp;
    return false;
  }

  virtual void start(World &world, LivingEntity &body, std::int64_t timestamp) {
    (void)world;
    (void)body;
    (void)timestamp;
  }

  virtual void tick(World &world, LivingEntity &body, std::int64_t timestamp) {
    (void)world;
    (void)body;
    (void)timestamp;
  }

  virtual void stop(World &world, LivingEntity &body, std::int64_t timestamp) {
    (void)world;
    (void)body;
    (void)timestamp;
  }

  bool timedOut(std::int64_t timestamp) const noexcept {
    return timestamp > endTimestamp_;
  }

  bool hasRequiredMemories(const Brain &brain) const;

  EntryCondition entryCondition_;
  Status status_ = Status::Stopped;
  std::int64_t endTimestamp_ = 0;
  int minDuration_ = kDefaultDuration;
  int maxDuration_ = kDefaultDuration;
  Brain *brain_ = nullptr;
};

/// 生物大脑调度器，对应原版 26.1 `net.minecraft.world.entity.ai.Brain`。
class Brain {
public:
  Brain();
  ~Brain();
  Brain(Brain &&) noexcept;
  Brain &operator=(Brain &&) noexcept;

  void registerMemory(MemoryModuleType type);
  bool isMemoryRegistered(MemoryModuleType type) const noexcept;
  bool hasMemoryValue(MemoryModuleType type) const;
  void clearMemories();
  void eraseMemory(MemoryModuleType type);
  void setMemory(MemoryModuleType type, MemoryValue value);
  void setMemoryWithExpiry(MemoryModuleType type, MemoryValue value,
                           std::int64_t timeToLive);

  std::optional<MemoryValue> getMemory(MemoryModuleType type) const;

  template <class T> std::optional<T> getMemoryAs(MemoryModuleType type) const {
    const MemoryValue *val = findMemoryValue(type);
    if (!val)
      return std::nullopt;
    if (const T *ptr = std::get_if<T>(val))
      return *ptr;
    return std::nullopt;
  }

  std::shared_ptr<NearestVisibleLivingEntities>
  nearestVisibleLivingEntities() const;

  std::int64_t getTimeUntilExpiry(MemoryModuleType type) const;
  bool isMemoryValue(MemoryModuleType type, const MemoryValue &value) const;
  bool checkMemory(MemoryModuleType type, MemoryStatus status) const;

  void addSensor(std::unique_ptr<Sensor> sensor);
  void addSensor(std::unique_ptr<Sensor> sensor, Random *random);
  const std::vector<std::unique_ptr<Sensor>> &sensors() const noexcept {
    return sensors_;
  }

  void setCoreActivities(std::vector<Activity> activities);
  void setDefaultActivity(Activity activity) noexcept;
  Activity defaultActivity() const noexcept { return defaultActivity_; }
  void useDefaultActivity();
  bool isActive(Activity activity) const;
  std::optional<Activity> getActiveNonCoreActivity() const;
  const phmap::flat_hash_set<Activity> &getActiveActivities() const noexcept {
    return activeActivities_;
  }
  void setActiveActivityIfPossible(Activity activity);
  void setActiveActivityToFirstValid(std::span<const Activity> activities);

  void addActivity(
      Activity activity,
      std::vector<std::pair<int, std::unique_ptr<Behavior>>> behaviors,
      std::vector<std::pair<MemoryModuleType, MemoryStatus>> conditions = {},
      std::vector<MemoryModuleType> memoriesToEraseWhenStopped = {});

  void addBehavior(Activity activity, int priority,
                   std::unique_ptr<Behavior> behavior);

  void removeAllBehaviors();
  std::vector<std::shared_ptr<Behavior>> getRunningBehaviors() const;
  std::size_t runningBehaviorCount() const noexcept;
  bool isBrainDead() const noexcept;

  // TODO(Wave2): port schedule EnvironmentAttribute timeline updates
  // (updateActivityFromSchedule), villager gossip, and Brain::Packed NBT codecs
  // once Schedule / EnvironmentAttributeSystem and GossipContainer are ported.
  void tick(World &world, LivingEntity &body);
  void stopAll(World &world, LivingEntity &body);

private:
  const MemoryValue *findMemoryValue(MemoryModuleType type) const noexcept;

  struct AddBehavior {
    Activity activity;
    int priority;
    std::unique_ptr<Behavior> behavior;
  };

  struct AddActivity {
    Activity activity;
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> behaviors;
    std::vector<std::pair<MemoryModuleType, MemoryStatus>> conditions;
    std::vector<MemoryModuleType> memoriesToEraseWhenStopped;
  };

  struct ClearBehaviors {};
  using BehaviorChange = std::variant<AddBehavior, AddActivity, ClearBehaviors>;

  template <class Callback> void dispatchBehaviors(Callback &&callback);
  void changeBehaviors(BehaviorChange change);
  void applyBehaviorChange(AddBehavior change);
  void applyBehaviorChange(AddActivity change);
  void applyBehaviorChange(ClearBehaviors);
  void registerBehavior(Activity activity, int priority,
                        std::unique_ptr<Behavior> behavior);
  void forgetOutdatedMemories();
  void tickSensors(World &world, LivingEntity &body);
  void startEachNonRunningBehavior(World &world, LivingEntity &body);
  void tickEachRunningBehavior(World &world, LivingEntity &body);
  void setActiveActivity(Activity activity);
  void eraseMemoriesForOtherActivitiesThan(Activity activity);
  bool activityRequirementsAreMet(Activity activity) const;

  using ActivityBehaviorMap =
      phmap::flat_hash_map<Activity, std::vector<std::shared_ptr<Behavior>>>;

  phmap::flat_hash_map<MemoryModuleType, ExpirableValue> memories_;
  std::vector<std::unique_ptr<Sensor>> sensors_;
  std::map<int, ActivityBehaviorMap> availableBehaviorsByPriority_;
  std::deque<BehaviorChange> pendingBehaviorChanges_;
  std::size_t dispatchDepth_ = 0;
  phmap::flat_hash_map<Activity,
                       std::vector<std::pair<MemoryModuleType, MemoryStatus>>>
      activityRequirements_;
  phmap::flat_hash_map<Activity, std::vector<MemoryModuleType>>
      activityMemoriesToEraseWhenStopped_;
  phmap::flat_hash_set<Activity> coreActivities_;
  phmap::flat_hash_set<Activity> activeActivities_;
  Activity defaultActivity_ = Activity::Idle;
};

} // namespace tuff
