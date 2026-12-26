#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>

namespace tuff {
namespace {

bool isEmptyMemoryCollection(const MemoryValue &value) noexcept {
  if (const auto *entities =
          std::get_if<std::vector<std::weak_ptr<Entity>>>(&value)) {
    return entities->empty();
  }
  if (const auto *visible =
          std::get_if<std::shared_ptr<NearestVisibleLivingEntities>>(&value)) {
    return !*visible;
  }
  return false;
}

bool weakPtrsEqual(const std::weak_ptr<Entity> &a,
                   const std::weak_ptr<Entity> &b) noexcept {
  return !a.owner_before(b) && !b.owner_before(a);
}

bool memoryValuesEqual(const MemoryValue &a, const MemoryValue &b) noexcept {
  if (a.index() != b.index())
    return false;
  return std::visit(
      [&](const auto &lhs) -> bool {
        using T = std::decay_t<decltype(lhs)>;
        const auto &rhs = std::get<T>(b);
        if constexpr (std::is_same_v<T, std::monostate>) {
          return true;
        } else if constexpr (std::is_same_v<T, Vec3>) {
          return lhs.x == rhs.x && lhs.y == rhs.y && lhs.z == rhs.z;
        } else if constexpr (std::is_same_v<T, std::weak_ptr<Entity>>) {
          return weakPtrsEqual(lhs, rhs);
        } else if constexpr (std::is_same_v<
                                 T, std::vector<std::weak_ptr<Entity>>>) {
          if (lhs.size() != rhs.size())
            return false;
          for (std::size_t i = 0; i < lhs.size(); ++i) {
            if (!weakPtrsEqual(lhs[i], rhs[i]))
              return false;
          }
          return true;
        } else {
          return lhs == rhs;
        }
      },
      a);
}

} // namespace

std::shared_ptr<NearestVisibleLivingEntities>
NearestVisibleLivingEntities::emptyInstance() {
  static const auto kEmpty = std::make_shared<NearestVisibleLivingEntities>();
  return kEmpty;
}

bool NearestVisibleLivingEntities::isEntityVisibleCandidate(
    const Entity &entity) noexcept {
  return !entity.isRemoved() && entity.isAlive();
}

bool NearestVisibleLivingEntities::hasLineOfSight(World &world,
                                                  const LivingEntity &body,
                                                  const Entity &target) {
  const int targetId = target.id;
  for (std::uint8_t i = 0; i < inlineCount_; ++i) {
    if (inlineCache_[i].id == targetId)
      return inlineCache_[i].visible;
  }
  if (overflowCache_) {
    if (const auto it = overflowCache_->find(targetId);
        it != overflowCache_->end()) {
      return it->second;
    }
  }

  // Sensor.isEntityTargetable uses non-combat conditions. An AABB hit
  // alone does not establish range, especially for an invisible entity.
  const auto *living = dynamic_cast<const LivingEntity *>(&target);
  bool visible = living && living != &body && living->canBeSeenByAnyone();
  const double range = body.attributeValue(AttributeId::FollowRange);
  if (visible && range > 0.0) {
    double modifier = living->getVisibilityPercent(&body);
    if (modifier != 1.0) {
      // Of the sensors producing this memory, only these brains also
      // register ATTACK_TARGET. Read it lazily, before caching the result.
      const Brain *brain = nullptr;
      if (const auto *piglin = dynamic_cast<const AbstractPiglin *>(&body))
        brain = &piglin->brain();
      else if (const auto *zoglin = dynamic_cast<const Zoglin *>(&body))
        brain = &zoglin->brain();
      if (brain) {
        const auto attack = brain->getMemoryAs<std::weak_ptr<Entity>>(
            MemoryModuleType::AttackTarget);
        if (attack && attack->lock().get() == living)
          modifier = 1.0;
      }
    }
    const double limit = std::max(2.0, range * modifier);
    visible = body.distanceToSqr(target) <= limit * limit;
  }
  visible = visible && body.hasLineOfSight(world, target);
  ++losComputedCount_;
  if (inlineCount_ < kInlineCacheCap) {
    inlineCache_[inlineCount_++] = CacheEntry{targetId, visible};
  } else {
    if (!overflowCache_)
      overflowCache_ = std::make_unique<phmap::flat_hash_map<int, bool>>();
    overflowCache_->emplace(targetId, visible);
  }
  return visible;
}

bool NearestVisibleLivingEntities::contains(World &world,
                                            const LivingEntity &body,
                                            const Entity &target) {
  if (!isEntityVisibleCandidate(target))
    return false;
  const std::weak_ptr<const Entity> targetWeak = target.weak_from_this();
  if (targetWeak.expired())
    return false;
  for (const auto &wp : nearbyEntities_) {
    if (!wp.owner_before(targetWeak) && !targetWeak.owner_before(wp)) {
      return hasLineOfSight(world, body, target);
    }
  }
  return false;
}

Sensor::Sensor(int scanRate) : scanRate_(scanRate) {}

void Sensor::randomlyDelayStart(Random &random) {
  timeToTick_ = scanRate_ > 0 ? random.nextInt(scanRate_) : 0;
}

void Sensor::tick(World &world, LivingEntity &body) {
  if (--timeToTick_ <= 0) {
    timeToTick_ = scanRate_;
    // TODO(Wave2): update TargetingConditions ranges from body's FollowRange
    // attribute and expose static isEntityTargetable/isEntityAttackable helpers.
    doTick(world, body);
  }
}

Behavior::Behavior(EntryCondition entryCondition, int duration)
    : Behavior(std::move(entryCondition), duration, duration) {}

Behavior::Behavior(EntryCondition entryCondition, int minDuration,
                   int maxDuration)
    : entryCondition_(std::move(entryCondition)), minDuration_(minDuration),
      maxDuration_(std::max(minDuration, maxDuration)) {}

std::vector<MemoryModuleType> Behavior::getRequiredMemories() const {
  std::vector<MemoryModuleType> required;
  required.reserve(entryCondition_.size());
  for (const auto &[type, status] : entryCondition_) {
    (void)status;
    required.push_back(type);
  }
  return required;
}

bool Behavior::tryStart(World &world, LivingEntity &body,
                        std::int64_t timestamp) {
  if (!brain_)
    return false;
  return tryStart(world, body, *brain_, timestamp);
}

bool Behavior::tryStart(World &world, LivingEntity &body, Brain &brain,
                        std::int64_t timestamp) {
  brain_ = &brain;
  if (hasRequiredMemories(brain) && checkExtraStartConditions(world, body)) {
    status_ = Status::Running;
    const int span = static_cast<int>(
        static_cast<std::int64_t>(maxDuration_) - minDuration_ + 1);
    const int duration = minDuration_ + world.random.nextInt(span);
    endTimestamp_ = timestamp + duration;
    start(world, body, timestamp);
    return true;
  }
  return false;
}

void Behavior::tickOrStop(World &world, LivingEntity &body,
                          std::int64_t timestamp) {
  if (!timedOut(timestamp) && canStillUse(world, body, timestamp)) {
    tick(world, body, timestamp);
  } else {
    doStop(world, body, timestamp);
  }
}

void Behavior::tickOrStop(World &world, LivingEntity &body, Brain &brain,
                          std::int64_t timestamp) {
  brain_ = &brain;
  tickOrStop(world, body, timestamp);
}

void Behavior::doStop(World &world, LivingEntity &body,
                      std::int64_t timestamp) {
  status_ = Status::Stopped;
  stop(world, body, timestamp);
}

void Behavior::doStop(World &world, LivingEntity &body, Brain &brain,
                      std::int64_t timestamp) {
  brain_ = &brain;
  doStop(world, body, timestamp);
}

bool Behavior::hasRequiredMemories(const Brain &brain) const {
  for (const auto &[type, requiredStatus] : entryCondition_) {
    if (!brain.checkMemory(type, requiredStatus))
      return false;
  }
  return true;
}

Brain::Brain() {
  coreActivities_.insert(Activity::Core);
  useDefaultActivity();
}

Brain::~Brain() = default;
Brain::Brain(Brain &&) noexcept = default;
Brain &Brain::operator=(Brain &&) noexcept = default;

const MemoryValue *Brain::findMemoryValue(MemoryModuleType type) const noexcept {
  const auto it = memories_.find(type);
  if (it == memories_.end() || !it->second.hasValue())
    return nullptr;
  return &it->second.value;
}

void Brain::registerMemory(MemoryModuleType type) {
  memories_.try_emplace(type, ExpirableValue{});
}

bool Brain::isMemoryRegistered(MemoryModuleType type) const noexcept {
  return memories_.contains(type);
}

bool Brain::hasMemoryValue(MemoryModuleType type) const {
  return checkMemory(type, MemoryStatus::ValuePresent);
}

void Brain::clearMemories() {
  for (auto &[type, slot] : memories_) {
    (void)type;
    slot.clear();
  }
}

void Brain::eraseMemory(MemoryModuleType type) {
  const auto it = memories_.find(type);
  if (it != memories_.end())
    it->second.clear();
}

void Brain::setMemory(MemoryModuleType type, MemoryValue value) {
  const auto it = memories_.find(type);
  if (it == memories_.end())
    return;
  if (std::holds_alternative<std::monostate>(value) ||
      isEmptyMemoryCollection(value)) {
    it->second.clear();
  } else {
    it->second.set(std::move(value));
  }
}

void Brain::setMemoryWithExpiry(MemoryModuleType type, MemoryValue value,
                                std::int64_t timeToLive) {
  const auto it = memories_.find(type);
  if (it == memories_.end())
    return;
  if (std::holds_alternative<std::monostate>(value) ||
      isEmptyMemoryCollection(value)) {
    it->second.clear();
  } else {
    it->second.set(std::move(value), timeToLive);
  }
}

std::optional<MemoryValue> Brain::getMemory(MemoryModuleType type) const {
  const auto it = memories_.find(type);
  if (it == memories_.end() || !it->second.hasValue())
    return std::nullopt;
  return it->second.value;
}

std::shared_ptr<NearestVisibleLivingEntities>
Brain::nearestVisibleLivingEntities() const {
  const auto it = memories_.find(MemoryModuleType::NearestVisibleLivingEntities);
  if (it == memories_.end() || !it->second.hasValue())
    return nullptr;
  if (const auto *ptr =
          std::get_if<std::shared_ptr<NearestVisibleLivingEntities>>(
              &it->second.value)) {
    return *ptr;
  }
  return nullptr;
}

std::int64_t Brain::getTimeUntilExpiry(MemoryModuleType type) const {
  const auto it = memories_.find(type);
  if (it == memories_.end())
    return 0;
  return it->second.ttl;
}

bool Brain::isMemoryValue(MemoryModuleType type,
                          const MemoryValue &value) const {
  const auto it = memories_.find(type);
  if (it == memories_.end())
    return false;
  return memoryValuesEqual(it->second.value, value);
}

bool Brain::checkMemory(MemoryModuleType type, MemoryStatus status) const {
  const auto it = memories_.find(type);
  if (it == memories_.end())
    return false;
  switch (status) {
  case MemoryStatus::Registered:
    return true;
  case MemoryStatus::ValuePresent:
    return it->second.hasValue();
  case MemoryStatus::ValueAbsent:
    return !it->second.hasValue();
  }
  return false;
}

void Brain::addSensor(std::unique_ptr<Sensor> sensor) {
  addSensor(std::move(sensor), nullptr);
}

void Brain::addSensor(std::unique_ptr<Sensor> sensor, Random *random) {
  if (!sensor)
    return;
  if (random) {
    sensor->randomlyDelayStart(*random);
  } else {
    static thread_local Random fallbackRandom;
    sensor->randomlyDelayStart(fallbackRandom);
  }
  sensor->attachBrain(this);
  for (MemoryModuleType required : sensor->requiredMemories())
    registerMemory(required);
  sensors_.push_back(std::move(sensor));
}

void Brain::setCoreActivities(std::vector<Activity> activities) {
  coreActivities_.clear();
  for (Activity activity : activities)
    coreActivities_.insert(activity);
}

void Brain::setDefaultActivity(Activity activity) noexcept {
  defaultActivity_ = activity;
}

void Brain::useDefaultActivity() { setActiveActivity(defaultActivity_); }

bool Brain::isActive(Activity activity) const {
  return activeActivities_.contains(activity);
}

std::optional<Activity> Brain::getActiveNonCoreActivity() const {
  for (Activity activity : activeActivities_) {
    if (!coreActivities_.contains(activity))
      return activity;
  }
  return std::nullopt;
}

void Brain::setActiveActivityIfPossible(Activity activity) {
  if (activityRequirementsAreMet(activity)) {
    setActiveActivity(activity);
  } else {
    useDefaultActivity();
  }
}

void Brain::setActiveActivityToFirstValid(std::span<const Activity> activities) {
  for (Activity activity : activities) {
    if (activityRequirementsAreMet(activity)) {
      setActiveActivity(activity);
      break;
    }
  }
}

void Brain::addActivity(
    Activity activity,
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> behaviors,
    std::vector<std::pair<MemoryModuleType, MemoryStatus>> conditions,
    std::vector<MemoryModuleType> memoriesToEraseWhenStopped) {
  changeBehaviors(AddActivity{activity, std::move(behaviors),
                              std::move(conditions),
                              std::move(memoriesToEraseWhenStopped)});
}

void Brain::addBehavior(Activity activity, int priority,
                         std::unique_ptr<Behavior> behavior) {
  if (behavior)
    changeBehaviors(AddBehavior{activity, priority, std::move(behavior)});
}

void Brain::removeAllBehaviors() { changeBehaviors(ClearBehaviors{}); }

template <class Callback>
void Brain::dispatchBehaviors(Callback &&callback) {
  ++dispatchDepth_;
  try {
    callback();
    if (dispatchDepth_ == 1) {
      while (!pendingBehaviorChanges_.empty()) {
        auto change = std::move(pendingBehaviorChanges_.front());
        pendingBehaviorChanges_.pop_front();
        std::visit([this](auto &entry) { applyBehaviorChange(std::move(entry)); },
                   change);
      }
    }
  } catch (...) {
    if (--dispatchDepth_ == 0)
      pendingBehaviorChanges_.clear();
    throw;
  }
  --dispatchDepth_;
}

void Brain::changeBehaviors(BehaviorChange change) {
  pendingBehaviorChanges_.push_back(std::move(change));
  if (dispatchDepth_ == 0)
    dispatchBehaviors([] {});
}

void Brain::applyBehaviorChange(AddActivity change) {
  activityRequirements_[change.activity] = std::move(change.conditions);
  if (!change.memoriesToEraseWhenStopped.empty()) {
    activityMemoriesToEraseWhenStopped_[change.activity] =
        std::move(change.memoriesToEraseWhenStopped);
  }
  for (auto &[priority, behavior] : change.behaviors)
    registerBehavior(change.activity, priority, std::move(behavior));
}

void Brain::applyBehaviorChange(AddBehavior change) {
  activityRequirements_.try_emplace(change.activity);
  registerBehavior(change.activity, change.priority, std::move(change.behavior));
}

void Brain::applyBehaviorChange(ClearBehaviors) {
  decltype(availableBehaviorsByPriority_) removed;
  removed.swap(availableBehaviorsByPriority_);
}

void Brain::registerBehavior(Activity activity, int priority,
                             std::unique_ptr<Behavior> behavior) {
  if (!behavior)
    return;
  behavior->attachBrain(this);
  for (MemoryModuleType requiredMemory : behavior->getRequiredMemories())
    registerMemory(requiredMemory);
  availableBehaviorsByPriority_[priority][activity].push_back(
      std::move(behavior));
}

std::vector<std::shared_ptr<Behavior>> Brain::getRunningBehaviors() const {
  std::vector<std::shared_ptr<Behavior>> running;
  for (const auto &[priority, byActivity] : availableBehaviorsByPriority_) {
    (void)priority;
    for (const auto &[activity, behaviors] : byActivity) {
      (void)activity;
      for (const auto &behavior : behaviors) {
        if (behavior && behavior->getStatus() == Behavior::Status::Running)
          running.push_back(behavior);
      }
    }
  }
  return running;
}

std::size_t Brain::runningBehaviorCount() const noexcept {
  std::size_t count = 0;
  for (const auto &[priority, byActivity] : availableBehaviorsByPriority_) {
    (void)priority;
    for (const auto &[activity, behaviors] : byActivity) {
      (void)activity;
      for (const auto &behavior : behaviors) {
        if (behavior && behavior->getStatus() == Behavior::Status::Running)
          ++count;
      }
    }
  }
  return count;
}

bool Brain::isBrainDead() const noexcept {
  return memories_.empty() && sensors_.empty() &&
         availableBehaviorsByPriority_.empty();
}

void Brain::tick(World &world, LivingEntity &body) {
  forgetOutdatedMemories();
  tickSensors(world, body);
  startEachNonRunningBehavior(world, body);
  tickEachRunningBehavior(world, body);
}

void Brain::stopAll(World &world, LivingEntity &body) {
  const std::int64_t timestamp = world.gameTime();
  dispatchBehaviors([&] {
    for (const auto &behavior : getRunningBehaviors()) {
      if (behavior->getStatus() == Behavior::Status::Running)
        behavior->doStop(world, body, *this, timestamp);
    }
  });
}

void Brain::forgetOutdatedMemories() {
  for (auto &[type, slot] : memories_) {
    (void)type;
    slot.tick();
  }
}

void Brain::tickSensors(World &world, LivingEntity &body) {
  for (const auto &sensor : sensors_) {
    if (sensor) {
      sensor->attachBrain(this);
      sensor->tick(world, body);
    }
  }
}

void Brain::startEachNonRunningBehavior(World &world, LivingEntity &body) {
  const std::int64_t time = world.gameTime();
  dispatchBehaviors([&] {
    for (const auto &[priority, byActivity] : availableBehaviorsByPriority_) {
      (void)priority;
      for (const auto &[activity, behaviors] : byActivity) {
        if (!activeActivities_.contains(activity))
          continue;
        for (const auto &behavior : behaviors) {
          if (behavior && behavior->getStatus() == Behavior::Status::Stopped)
            behavior->tryStart(world, body, *this, time);
        }
      }
    }
  });
}

void Brain::tickEachRunningBehavior(World &world, LivingEntity &body) {
  const std::int64_t timestamp = world.gameTime();
  dispatchBehaviors([&] {
    for (const auto &behavior : getRunningBehaviors()) {
      if (behavior->getStatus() == Behavior::Status::Running)
        behavior->tickOrStop(world, body, *this, timestamp);
    }
  });
}

void Brain::setActiveActivity(Activity activity) {
  if (isActive(activity))
    return;
  eraseMemoriesForOtherActivitiesThan(activity);
  activeActivities_.clear();
  for (Activity core : coreActivities_)
    activeActivities_.insert(core);
  activeActivities_.insert(activity);
}

void Brain::eraseMemoriesForOtherActivitiesThan(Activity activity) {
  for (Activity oldActivity : activeActivities_) {
    if (oldActivity == activity)
      continue;
    const auto it = activityMemoriesToEraseWhenStopped_.find(oldActivity);
    if (it == activityMemoriesToEraseWhenStopped_.end())
      continue;
    for (MemoryModuleType type : it->second)
      eraseMemory(type);
  }
}

bool Brain::activityRequirementsAreMet(Activity activity) const {
  const auto it = activityRequirements_.find(activity);
  if (it == activityRequirements_.end())
    return false;
  for (const auto &[type, status] : it->second) {
    if (!checkMemory(type, status))
      return false;
  }
  return true;
}

} // namespace tuff
