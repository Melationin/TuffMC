#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/ai/brain/villager_schedule.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/level/world.hpp"

#include <array>
#include <utility>

namespace tuff {
namespace {

constexpr std::int64_t kTicksPerDay = 24000;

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
  return {MemoryModuleType::NearestHostile,
          MemoryModuleType::NearestVisibleLivingEntities};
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
  return {MemoryModuleType::NearestLivingEntities,
          MemoryModuleType::GolemDetectedRecently};
}

void GolemSensor::golemDetected(Brain &brain) {
  brain.setMemoryWithExpiry(MemoryModuleType::GolemDetectedRecently, true,
                            kGolemDetectedTtl);
}

void GolemSensor::checkForNearbyGolem(Brain &brain) {
  const auto nearby = brain.getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
      MemoryModuleType::NearestLivingEntities);
  if (!nearby)
    return;
  for (const auto &entry : *nearby) {
    if (const auto entity = entry.lock();
        entity && entity->isAlive() &&
        entity->typeName() == "minecraft:iron_golem") {
      golemDetected(brain);
      return;
    }
  }
}

void GolemSensor::doTick(World &, LivingEntity &) {
  if (brain_)
    checkForNearbyGolem(*brain_);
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

  if (const auto visible = b->nearestVisibleLivingEntities()) {
    b->setMemory(MemoryModuleType::VisibleVillagerBabies,
                 visible->findAll(world, body, isVillagerBaby));
  } else {
    b->eraseMemory(MemoryModuleType::VisibleVillagerBabies);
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
  const auto *villager = dynamic_cast<const Villager *>(&body);
  std::vector<BrainGlobalPos> matches;

  for (int dx = -kHorizontalRange; dx <= kHorizontalRange; ++dx) {
    for (int dy = -kVerticalRange; dy <= kVerticalRange; ++dy) {
      for (int dz = -kHorizontalRange; dz <= kHorizontalRange; ++dz) {
        const Pos pos{center.x + dx, center.y + dy, center.z + dz};
        if (!world.isLoaded(pos))
          continue;
        const BlockState state = world.getBlock(pos);
        const bool isMatch =
            isSecondaryPoi_
                ? isSecondaryPoi_(state)
                : villager &&
                      villager->profession() == VillagerProfessionId::Farmer &&
                      state.is(Blocks::FARMLAND);
        if (isMatch)
          matches.push_back({world.dimensionId(), pos});
      }
    }
  }

  if (!matches.empty()) {
    b->setMemory(MemoryModuleType::SecondaryJobSite, std::move(matches));
  } else {
    b->eraseMemory(MemoryModuleType::SecondaryJobSite);
  }
}

} // namespace tuff
