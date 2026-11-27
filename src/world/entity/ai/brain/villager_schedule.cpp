#include "redstone/world/entity/ai/brain/villager_schedule.hpp"

#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/level/engine.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace redstone {
namespace {

constexpr std::int64_t kTicksPerDay = 24000;
constexpr double kSensorSearchRadius = 16.0;

constexpr std::array<std::pair<std::string_view, float>, 11>
    kAcceptableDistanceFromHostiles{{
        {"drowned", 8.0f},
        {"evoker", 12.0f},
        {"husk", 8.0f},
        {"illusioner", 12.0f},
        {"pillager", 15.0f},
        {"ravager", 12.0f},
        {"vex", 8.0f},
        {"vindicator", 10.0f},
        {"zoglin", 10.0f},
        {"zombie", 8.0f},
        {"zombie_villager", 8.0f},
    }};

constexpr std::string_view
stripMinecraftNamespace(std::string_view entityTypeId) noexcept {
  constexpr std::string_view kMinecraftPrefix = "minecraft:";
  if (entityTypeId.starts_with(kMinecraftPrefix))
    entityTypeId.remove_prefix(kMinecraftPrefix.size());
  return entityTypeId;
}

} // namespace

Activity villagerActivityAtDayTime(std::int64_t dayTime, bool isBaby) noexcept {
  const std::int64_t t =
      ((dayTime % kTicksPerDay) + kTicksPerDay) % kTicksPerDay;
  if (isBaby) {
    if (t < 10)
      return Activity::Rest;
    if (t < 3000)
      return Activity::Idle;
    if (t < 6000)
      return Activity::Play;
    if (t < 10000)
      return Activity::Idle;
    if (t < 12000)
      return Activity::Play;
    return Activity::Rest;
  }

  if (t < 10)
    return Activity::Rest;
  if (t < 2000)
    return Activity::Idle;
  if (t < 9000)
    return Activity::Work;
  if (t < 11000)
    return Activity::Meet;
  if (t < 12000)
    return Activity::Idle;
  return Activity::Rest;
}

// ===========================================================================
// VillagerHostilesSensor
// ===========================================================================

VillagerHostilesSensor::VillagerHostilesSensor(int scanRate)
    : Sensor(scanRate) {}

std::vector<MemoryModuleType> VillagerHostilesSensor::requiredMemories() const {
  return {MemoryModuleType::NearestHostile};
}

std::optional<float> VillagerHostilesSensor::acceptableDistanceFromHostile(
    std::string_view entityTypeId) noexcept {
  const std::string_view id = stripMinecraftNamespace(entityTypeId);
  for (const auto &[hostileId, dist] : kAcceptableDistanceFromHostiles) {
    if (id == hostileId)
      return dist;
  }
  return std::nullopt;
}

void VillagerHostilesSensor::doTick(World &world, LivingEntity &body) {
  Brain *b = brain();
  if (!b)
    return;

  std::shared_ptr<Entity> nearestHostile;
  if (const auto visible = b->nearestVisibleLivingEntities()) {
    nearestHostile = visible->findClosest(world, body, [&](const Entity &e) {
      if (&e == &body || !e.isLiving() || e.isSpectator())
        return false;
      const std::optional<float> acceptableDist =
          acceptableDistanceFromHostile(e.typeName());
      if (!acceptableDist.has_value())
        return false;
      const double maxDist = static_cast<double>(*acceptableDist);
      return body.distanceToSqr(e) <= maxDist * maxDist;
    });
  } else {
    const Aabb box = body.boundingBox().inflate(
        kSensorSearchRadius, kSensorSearchRadius, kSensorSearchRadius);
    double bestDistSqr = std::numeric_limits<double>::max();

    for (Entity *e : world.entitiesIn(box)) {
      if (!e || e == &body || e->isRemoved() || !e->isLiving() ||
          !e->isAlive() || e->isSpectator()) {
        continue;
      }
      const std::optional<float> acceptableDist =
          acceptableDistanceFromHostile(e->typeName());
      if (!acceptableDist.has_value())
        continue;

      const double maxDist = static_cast<double>(*acceptableDist);
      const double dSqr = body.distanceToSqr(*e);
      if (dSqr > maxDist * maxDist || dSqr >= bestDistSqr)
        continue;

      if (!body.hasLineOfSight(world, *e))
        continue;

      if (auto sp = e->weak_from_this().lock()) {
        bestDistSqr = dSqr;
        nearestHostile = std::move(sp);
      }
    }
  }

  if (nearestHostile) {
    b->setMemory(MemoryModuleType::NearestHostile,
                 std::weak_ptr<Entity>(nearestHostile));
  } else {
    b->eraseMemory(MemoryModuleType::NearestHostile);
  }
}

// ===========================================================================
// GolemSensor
// ===========================================================================

GolemSensor::GolemSensor(int scanRate) : Sensor(scanRate) {}

std::vector<MemoryModuleType> GolemSensor::requiredMemories() const {
  return {MemoryModuleType::GolemDetectedRecently};
}

void GolemSensor::golemDetected(Brain &brain) {
  brain.setMemoryWithExpiry(MemoryModuleType::GolemDetectedRecently, true,
                            kGolemDetectedTtl);
}

void GolemSensor::checkForNearbyGolem(World &world, LivingEntity &body,
                                      Brain &brain) {
  const Aabb box = body.boundingBox().inflate(
      kSensorSearchRadius, kSensorSearchRadius, kSensorSearchRadius);
  for (Entity *e : world.entitiesIn(box)) {
    if (!e || e == &body || e->isRemoved() || !e->isAlive())
      continue;
    if (stripMinecraftNamespace(e->typeName()) == "iron_golem") {
      golemDetected(brain);
      return;
    }
  }
}

void GolemSensor::doTick(World &world, LivingEntity &body) {
  if (!brain_)
    return;
  checkForNearbyGolem(world, body, *brain_);
}

// ===========================================================================
// VillagerBabiesSensor
// ===========================================================================

VillagerBabiesSensor::VillagerBabiesSensor(int scanRate) : Sensor(scanRate) {}

std::vector<MemoryModuleType> VillagerBabiesSensor::requiredMemories() const {
  return {MemoryModuleType::VisibleVillagerBabies};
}

void VillagerBabiesSensor::doTick(World &world, LivingEntity &body) {
  Brain *b = brain();
  if (!b)
    return;

  const auto isVillagerBaby = [&body](const Entity &e) {
    if (&e == &body || e.isSpectator())
      return false;
    if (stripMinecraftNamespace(e.typeName()) != "villager")
      return false;
    const auto *mob = dynamic_cast<const Mob *>(&e);
    return mob != nullptr && mob->isBaby();
  };

  std::vector<std::weak_ptr<Entity>> weakBabies;
  if (const auto visible = b->nearestVisibleLivingEntities()) {
    weakBabies = visible->findAll(world, body, isVillagerBaby);
  } else {
    const Aabb box = body.boundingBox().inflate(
        kSensorSearchRadius, kSensorSearchRadius, kSensorSearchRadius);
    std::vector<std::shared_ptr<Entity>> babies;

    for (Entity *e : world.entitiesIn(box)) {
      if (!e || e->isRemoved() || !e->isAlive() || !isVillagerBaby(*e))
        continue;
      if (!body.hasLineOfSight(world, *e))
        continue;
      if (auto sp = e->weak_from_this().lock())
        babies.push_back(std::move(sp));
    }

    std::sort(babies.begin(), babies.end(),
              [&body](const std::shared_ptr<Entity> &a,
                      const std::shared_ptr<Entity> &c) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*c);
              });

    weakBabies.reserve(babies.size());
    for (const auto &sp : babies)
      weakBabies.emplace_back(sp);
  }

  if (weakBabies.empty()) {
    b->eraseMemory(MemoryModuleType::VisibleVillagerBabies);
  } else {
    b->setMemory(MemoryModuleType::VisibleVillagerBabies,
                 std::move(weakBabies));
  }
}

// ===========================================================================
// SecondaryPoiSensor
// ===========================================================================

SecondaryPoiSensor::SecondaryPoiSensor(int scanRate) : Sensor(scanRate) {}

SecondaryPoiSensor::SecondaryPoiSensor(EntityPredicate shouldScan,
                                       BlockPredicate isSecondaryPoi,
                                       int scanRate)
    : Sensor(scanRate), shouldScan_(std::move(shouldScan)),
      isSecondaryPoi_(std::move(isSecondaryPoi)) {}

SecondaryPoiSensor::SecondaryPoiSensor(BlockPredicate isSecondaryPoi,
                                       int scanRate)
    : Sensor(scanRate), isSecondaryPoi_(std::move(isSecondaryPoi)) {}

std::vector<MemoryModuleType> SecondaryPoiSensor::requiredMemories() const {
  return {MemoryModuleType::SecondaryJobSite};
}

void SecondaryPoiSensor::doTick(World &world, LivingEntity &body) {
  Brain *b = brain();
  if (!b)
    return;

  if (shouldScan_ && !shouldScan_(body)) {
    b->eraseMemory(MemoryModuleType::SecondaryJobSite);
    return;
  }

  const Pos center = body.blockPosition();
  std::optional<Pos> bestPos;
  int bestDistSqr = std::numeric_limits<int>::max();

  for (int dx = -kHorizontalRange; dx <= kHorizontalRange; ++dx) {
    for (int dy = -kVerticalRange; dy <= kVerticalRange; ++dy) {
      for (int dz = -kHorizontalRange; dz <= kHorizontalRange; ++dz) {
        const Pos pos{center.x + dx, center.y + dy, center.z + dz};
        if (!world.isLoaded(pos))
          continue;
        const BlockState state = world.getBlock(pos);
        const bool matches = isSecondaryPoi_ ? isSecondaryPoi_(state)
                                             : state.is(Blocks::FARMLAND);
        if (!matches)
          continue;
        const int distSqr = dx * dx + dy * dy + dz * dz;
        if (distSqr < bestDistSqr) {
          bestDistSqr = distSqr;
          bestPos = pos;
        }
      }
    }
  }

  if (bestPos.has_value()) {
    b->setMemory(MemoryModuleType::SecondaryJobSite, *bestPos);
  } else {
    b->eraseMemory(MemoryModuleType::SecondaryJobSite);
  }
}

} // namespace redstone
