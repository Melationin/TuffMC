#include "tuff/world/level/raid.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <utility>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;

bool isPositionEntityTicking(const World &world, Pos pos) {
  if (world.observers().entityTickPositionReady)
    return world.observers().entityTickPositionReady(pos);
  return world.isChunkLoaded(pos.x >> 4, pos.z >> 4);
}

void playRaidHorn(World &world, Pos soundOrigin, const Raid &raid) {
  // 对应 Raid.java:499-515 (`playSound` / `SoundEvents.RAID_HORN`)。
  constexpr double kDistAway = 13.0;
  constexpr double kRange = 64.0;
  const Vec3 raidLoc{static_cast<double>(soundOrigin.x) + 0.5,
                     static_cast<double>(soundOrigin.y) + 0.5,
                     static_cast<double>(soundOrigin.z) + 0.5};
  const auto players = world.players();
  if (players.empty()) {
    world.playSound("minecraft:event.raid.horn", SoundSource::Neutral,
                    soundOrigin, 64.0f, 1.0f);
    return;
  }
  for (Entity *ent : players) {
    if (!ent || ent->isRemoved())
      continue;
    const Vec3 playerLoc = ent->position;
    const double dx = raidLoc.x - playerLoc.x;
    const double dz = raidLoc.z - playerLoc.z;
    const double distBtwn = std::sqrt(dx * dx + dz * dz);
    const bool inRaid =
        ent->isAlive() && world.getRaidAt(ent->blockPosition()) == &raid;
    if (distBtwn <= kRange || inRaid) {
      const double x3 =
          distBtwn > 1e-6 ? playerLoc.x + (kDistAway / distBtwn) * dx : raidLoc.x;
      const double z3 =
          distBtwn > 1e-6 ? playerLoc.z + (kDistAway / distBtwn) * dz : raidLoc.z;
      world.playSound("minecraft:event.raid.horn", SoundSource::Neutral,
                      Vec3{x3, playerLoc.y, z3}, 64.0f, 1.0f);
    }
  }
}

std::string_view raidStatusName(RaidStatus status) noexcept {
  switch (status) {
  case RaidStatus::Ongoing:
    return "ongoing";
  case RaidStatus::Victory:
    return "victory";
  case RaidStatus::Loss:
    return "loss";
  case RaidStatus::Stopped:
    return "stopped";
  }
  return "ongoing";
}

RaidStatus parseRaidStatus(std::string_view name) noexcept {
  if (name == "victory")
    return RaidStatus::Victory;
  if (name == "loss")
    return RaidStatus::Loss;
  if (name == "stopped")
    return RaidStatus::Stopped;
  return RaidStatus::Ongoing;
}

std::string_view raiderTypeEntityId(RaiderType type) noexcept {
  switch (type) {
  case RaiderType::Vindicator:
    return "minecraft:vindicator";
  case RaiderType::Evoker:
    return "minecraft:evoker";
  case RaiderType::Pillager:
    return "minecraft:pillager";
  case RaiderType::Witch:
    return "minecraft:witch";
  case RaiderType::Ravager:
    return "minecraft:ravager";
  }
  return "minecraft:pillager";
}

const std::array<std::pair<std::string_view, std::string_view>, 8> &
ominousBannerLayers() noexcept {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 8>
      kLayers{{
          {"minecraft:rhombus", "cyan"},
          {"minecraft:stripe_bottom", "light_gray"},
          {"minecraft:stripe_center", "gray"},
          {"minecraft:border", "light_gray"},
          {"minecraft:stripe_middle", "black"},
          {"minecraft:half_horizontal", "light_gray"},
          {"minecraft:circle", "light_gray"},
          {"minecraft:border", "black"},
      }};
  return kLayers;
}

std::string normalizePatternId(std::string_view id) {
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

const nbt::Tag *findField(const nbt::Tag &compound, std::string_view a,
                          std::string_view b = {}) {
  if (!compound.isCompound())
    return nullptr;
  if (const nbt::Tag *t = compound.get(a))
    return t;
  if (!b.empty())
    return compound.get(b);
  return nullptr;
}

bool boolField(const nbt::Tag &compound, std::string_view a,
               std::string_view b, bool fallback) {
  if (const nbt::Tag *t = findField(compound, a, b); t && t->isInteger()) {
    return t->asNumber() != 0;
  }
  return fallback;
}

std::int64_t intField(const nbt::Tag &compound, std::string_view a,
                      std::string_view b, std::int64_t fallback) {
  if (const nbt::Tag *t = findField(compound, a, b); t && t->isInteger()) {
    return t->asNumber();
  }
  return fallback;
}

float floatField(const nbt::Tag &compound, std::string_view a,
                 std::string_view b, float fallback) {
  if (const nbt::Tag *t = findField(compound, a, b);
      t && (t->isFloat() || t->isDouble())) {
    return static_cast<float>(t->asReal());
  }
  return fallback;
}

bool poiSectionHasOccupiedVillage(const PoiStorage &pois, int chunkX,
                                  int sectionY, int chunkZ) noexcept {
  const int secIdx = sectionY - pois.minSectionY();
  if (secIdx < 0 || secIdx >= pois.sectionCount())
    return false;
  const PoiChunkColumn *col = pois.findColumn(chunkX, chunkZ);
  if (!col)
    return false;
  if (!col->hasCandidateSection(kVillagePoiMask, secIdx)) {
    return false;
  }
  const PoiSection *sec = col->sectionAt(secIdx);
  if (!sec)
    return false;
  for (const PackedPoiEntry entry : sec->entries) {
    if ((poiTypeMask(entry.type()) & kVillagePoiMask) != 0 &&
        PoiSection::matchesOccupancy(entry, PoiOccupancy::IsOccupied)) {
      return true;
    }
  }
  return false;
}

} // namespace

// ===========================================================================
// Raid
// ===========================================================================

Raid::Raid(Pos center, Difficulty difficulty)
    : center_(center), numGroups_(getNumGroups(difficulty)) {}

Raid::Raid(bool started, bool active, std::int64_t ticksActive,
           int raidOmenLevel, int groupsSpawned, int raidCooldownTicks,
           int postRaidTicks, float totalHealth, int numGroups,
           RaidStatus status, Pos center,
           std::set<std::array<std::int32_t, 4>> heroesOfTheVillage)
    : heroesOfTheVillage_(std::move(heroesOfTheVillage)),
      ticksActive_(ticksActive), center_(center), started_(started),
      totalHealth_(totalHealth), raidOmenLevel_(raidOmenLevel), active_(active),
      groupsSpawned_(groupsSpawned), postRaidTicks_(postRaidTicks),
      raidCooldownTicks_(raidCooldownTicks), numGroups_(numGroups),
      status_(status) {}

ItemStack Raid::getOminousBannerInstance() {
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &items = list.asList();
  for (const auto &[pattern, color] : ominousBannerLayers()) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("pattern", nbt::Tag::makeString(std::string(pattern)));
    entry.put("color", nbt::Tag::makeString(std::string(color)));
    items.push_back(std::move(entry));
  }
  ItemComponentData comp;
  comp.itemName = "block.minecraft.ominous_banner";
  comp.extraComponents.emplace("minecraft:banner_patterns", std::move(list));
  comp.extraComponents.emplace("minecraft:rarity",
                               nbt::Tag::makeString("uncommon"));
  return withItemComponents(ItemStack(Items::WHITE_BANNER, 1), std::move(comp));
}

bool Raid::isOminousBanner(const ItemStack &stack) {
  if (!stack.is(Items::WHITE_BANNER) || !stack.components)
    return false;
  if (stack.components->itemName.has_value() &&
      *stack.components->itemName != "block.minecraft.ominous_banner") {
    return false;
  }
  const auto it =
      stack.components->extraComponents.find("minecraft:banner_patterns");
  if (it == stack.components->extraComponents.end() || !it->second.isList())
    return false;
  const auto &list = it->second.asList();
  const auto &expected = ominousBannerLayers();
  if (list.size() != expected.size())
    return false;
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (!list[i].isCompound())
      return false;
    const nbt::Tag *p = list[i].get("pattern");
    const nbt::Tag *c = list[i].get("color");
    if (!p || !p->isString() || !c || !c->isString())
      return false;
    if (normalizePatternId(p->asStringView()) != expected[i].first ||
        c->asStringView() != expected[i].second) {
      return false;
    }
  }
  return true;
}

int Raid::getNumGroups(Difficulty difficulty) noexcept {
  switch (difficulty) {
  case Difficulty::Peaceful:
    return 0;
  case Difficulty::Easy:
    return 3;
  case Difficulty::Normal:
    return 5;
  case Difficulty::Hard:
    return 7;
  }
  return 5;
}

float Raid::getEnchantOdds() const noexcept {
  switch (raidOmenLevel_) {
  case 2:
    return 0.1f;
  case 3:
    return 0.25f;
  case 4:
    return 0.5f;
  case 5:
    return 0.75f;
  default:
    return 0.0f;
  }
}

bool Raid::absorbRaidOmen(ServerPlayer &player) {
  const MobEffectInstance *effect = player.getEffect(MobEffectId::RaidOmen);
  if (!effect)
    return false;
  raidOmenLevel_ = std::clamp(raidOmenLevel_ + effect->amplifier + 1, 0,
                              getMaxRaidOmenLevel());
  return true;
}

std::vector<std::shared_ptr<Raider>> Raid::getAllRaiders() const {
  std::vector<std::shared_ptr<Raider>> out;
  for (const auto &[wave, raiders] : groupRaiderMap_) {
    (void)wave;
    for (const auto &wp : raiders) {
      if (auto sp = wp.lock(); sp && !sp->isRemoved())
        out.push_back(std::move(sp));
    }
  }
  return out;
}

int Raid::getTotalRaidersAlive() const {
  int count = 0;
  for (const auto &[wave, raiders] : groupRaiderMap_) {
    (void)wave;
    for (const auto &wp : raiders) {
      if (auto sp = wp.lock(); sp && !sp->isRemoved() && sp->isAlive())
        ++count;
    }
  }
  return count;
}

float Raid::getHealthOfLivingRaiders() const {
  float health = 0.0f;
  for (const auto &[wave, raiders] : groupRaiderMap_) {
    (void)wave;
    for (const auto &wp : raiders) {
      if (auto sp = wp.lock(); sp && !sp->isRemoved() && sp->isAlive())
        health += sp->health();
    }
  }
  return health;
}

void Raid::stop() noexcept {
  active_ = false;
  status_ = RaidStatus::Stopped;
  for (auto &[wave, vec] : groupRaiderMap_) {
    (void)wave;
    for (const auto &wp : vec) {
      if (auto sp = wp.lock()) {
        if (sp->isBoundToRaid(this))
          sp->clearCurrentRaid();
      }
    }
  }
  for (auto &[wave, wp] : groupToLeaderMap_) {
    (void)wave;
    if (auto sp = wp.lock()) {
      if (sp->isBoundToRaid(this))
        sp->clearCurrentRaid();
    }
  }
  groupRaiderMap_.clear();
  groupToLeaderMap_.clear();
}

bool Raid::hasMoreWaves() const noexcept {
  return hasBonusWave() ? !hasSpawnedBonusWave() : !isFinalWave();
}

bool Raid::shouldSpawnGroup() const noexcept {
  return raidCooldownTicks_ == 0 &&
         (groupsSpawned_ < numGroups_ || shouldSpawnBonusGroup()) &&
         getTotalRaidersAlive() == 0;
}

void Raid::updateBossbar() {
  if (totalHealth_ <= 0.0f) {
    bossbarProgress_ = 0.0f;
    return;
  }
  bossbarProgress_ =
      std::clamp(getHealthOfLivingRaiders() / totalHealth_, 0.0f, 1.0f);
}

void Raid::addHeroOfTheVillage(const Entity &killer) {
  heroesOfTheVillage_.insert(killer.uuid);
}

void Raid::setLeader(int wave, const std::shared_ptr<Raider> &raider) {
  if (!raider)
    return;
  groupToLeaderMap_[wave] = raider;
  raider->setItemSlot(EquipmentSlot::Head, getOminousBannerInstance());
  raider->setDropChance(EquipmentSlot::Head, 2.0f);
}

void Raid::removeLeader(int wave) { groupToLeaderMap_.erase(wave); }

std::shared_ptr<Raider> Raid::getLeader(int wave) const {
  auto it = groupToLeaderMap_.find(wave);
  if (it == groupToLeaderMap_.end())
    return nullptr;
  return it->second.lock();
}

bool Raid::addWaveMob(World &world, int wave,
                      const std::shared_ptr<Raider> &raider,
                      bool updateHealth) {
  (void)world;
  if (!raider)
    return false;
  auto &vec = groupRaiderMap_[wave];
  vec.erase(
      std::remove_if(vec.begin(), vec.end(),
                     [&](const std::weak_ptr<Raider> &wp) {
                       auto sp = wp.lock();
                       return !sp || sp->uuid == raider->uuid;
                     }),
      vec.end());
  vec.push_back(raider);
  if (updateHealth)
    totalHealth_ += raider->health();
  updateBossbar();
  return true;
}

void Raid::joinRaid(World &world, int groupNumber,
                    const std::shared_ptr<Raider> &raider,
                    std::optional<Pos> pos, bool exists) {
  if (!raider)
    return;
  if (addWaveMob(world, groupNumber, raider)) {
    raider->setCurrentRaid(this);
    raider->setWave(groupNumber);
    raider->setCanJoinRaid(true);
    raider->setTicksOutsideRaid(0);
    if (!exists && pos.has_value()) {
      raider->setPos(static_cast<double>(pos->x) + 0.5,
                     static_cast<double>(pos->y) + 1.0,
                     static_cast<double>(pos->z) + 0.5);
      raider->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Event);
      raider->applyRaidBuffs(world, groupNumber, false);
      raider->onGround = true;
      world.addEntity(raider);
    }
  }
}

void Raid::removeFromRaid(World &world, Raider &raider,
                          bool removeFromTotalHealth) {
  (void)world;
  auto it = groupRaiderMap_.find(raider.wave());
  if (it != groupRaiderMap_.end()) {
    auto &vec = it->second;
    const auto oldSize = vec.size();
    vec.erase(std::remove_if(vec.begin(), vec.end(),
                             [&](const std::weak_ptr<Raider> &wp) {
                               auto sp = wp.lock();
                               return !sp || sp.get() == &raider;
                             }),
              vec.end());
    if (vec.size() != oldSize) {
      if (removeFromTotalHealth)
        totalHealth_ -= raider.health();
      raider.setCurrentRaid(nullptr);
      updateBossbar();
    }
  } else {
    raider.setCurrentRaid(nullptr);
  }
}

void Raid::moveRaidCenterToNearbyVillageSection(const World &world) {
  const int baseSx = center_.x >> 4;
  const int baseSy = center_.y >> 4;
  const int baseSz = center_.z >> 4;
  Pos bestPos{};
  double bestDistSqr = std::numeric_limits<double>::max();
  bool found = false;

  for (int sx = baseSx - 2; sx <= baseSx + 2; ++sx) {
    for (int sy = baseSy - 2; sy <= baseSy + 2; ++sy) {
      for (int sz = baseSz - 2; sz <= baseSz + 2; ++sz) {
        const Pos candidate{(sx << 4) + 8, (sy << 4) + 8, (sz << 4) + 8};
        if (!world.isVillage(candidate))
          continue;
        const double dx = static_cast<double>(candidate.x - center_.x);
        const double dy = static_cast<double>(candidate.y - center_.y);
        const double dz = static_cast<double>(candidate.z - center_.z);
        const double dSq = dx * dx + dy * dy + dz * dz;
        if (!found || dSq < bestDistSqr) {
          bestDistSqr = dSq;
          bestPos = candidate;
          found = true;
        }
      }
    }
  }
  if (found)
    center_ = bestPos;
}

std::optional<Pos> Raid::getValidSpawnPos(World &world) {
  return findRandomSpawnPos(world, 8);
}

std::optional<Pos> Raid::findRandomSpawnPos(World &world, int maxTries) {
  const int secondsRemaining = raidCooldownTicks_ / 20;
  const float howFar = 0.22f * static_cast<float>(secondsRemaining) - 0.24f;
  const float startAngle = world.random.nextFloat() * static_cast<float>(2.0 * kPi);
  const EntityType *ravagerType = entityType("minecraft:ravager");

  for (int i = 0; i < maxTries; ++i) {
    const float angle =
        startAngle + static_cast<float>(kPi) * static_cast<float>(i) / 8.0f;
    const int farInt = static_cast<int>(std::floor(howFar));
    const int jitterX =
        farInt > 0 ? world.random.nextInt(3) * farInt : 0;
    const int jitterZ =
        farInt > 0 ? world.random.nextInt(3) * farInt : 0;
    const int spawnX =
        center_.x + static_cast<int>(std::floor(std::cos(angle) * 32.0f * howFar)) +
        jitterX;
    const int spawnZ =
        center_.z + static_cast<int>(std::floor(std::sin(angle) * 32.0f * howFar)) +
        jitterZ;
    if (!world.isChunkLoaded(spawnX >> 4, spawnZ >> 4))
      continue;
    const int spawnY = world.height(HeightmapType::WorldSurface, spawnX, spawnZ) + 1;
    if (std::abs(spawnY - center_.y) > 96)
      continue;
    const Pos spawnPos{spawnX, spawnY, spawnZ};
    if (!world.isVillage(spawnPos) ||
        secondsRemaining <= 7) {
      bool chunksOk = true;
      for (int cx = (spawnX - 10) >> 4; cx <= (spawnX + 10) >> 4 && chunksOk;
           ++cx) {
        for (int cz = (spawnZ - 10) >> 4; cz <= (spawnZ + 10) >> 4; ++cz) {
          if (!world.isChunkLoaded(cx, cz)) {
            chunksOk = false;
            break;
          }
        }
      }
      if (!chunksOk || !isPositionEntityTicking(world, spawnPos))
        continue;
      const Pos below{spawnPos.x, spawnPos.y - 1, spawnPos.z};
      const bool okPlacement =
          (ravagerType != nullptr &&
           isSpawnPositionOk(world, spawnPos, *ravagerType)) ||
          (world.getBlock(below).is(Blocks::SNOW) &&
           world.getBlock(spawnPos).isAir());
      if (okPlacement)
        return spawnPos;
    }
  }
  return std::nullopt;
}

void Raid::updateRaiders(World &world) {
  std::vector<std::shared_ptr<Raider>> toRemove;
  for (auto &[wave, vec] : groupRaiderMap_) {
    (void)wave;
    vec.erase(std::remove_if(vec.begin(), vec.end(),
                             [](const std::weak_ptr<Raider> &wp) {
                               return wp.expired();
                             }),
              vec.end());
    for (const auto &wp : vec) {
      auto raider = wp.lock();
      if (!raider)
        continue;
      const Pos rpos = raider->blockPosition();
      const double dx = static_cast<double>(center_.x - rpos.x);
      const double dy = static_cast<double>(center_.y - rpos.y);
      const double dz = static_cast<double>(center_.z - rpos.z);
      const double distSqr = dx * dx + dy * dy + dz * dz;
      const bool wrongWorld =
          (raider->lastWorldPtr() != nullptr &&
           raider->lastWorldPtr() != &world) ||
          (raider->lastWorldPtr() == nullptr && raider->id > 0 &&
           !world.hasEntityUuid(raider->uuid));
      if (raider->isRemoved() || !raider->isAlive() || wrongWorld ||
          distSqr >= static_cast<double>(kRaidRemovalThresholdSqr)) {
        toRemove.push_back(raider);
      } else if (raider->tickCount > 600) {
        if (!world.isVillage(rpos) &&
            raider->noActionTime > kMaxNoActionTime) {
          raider->setTicksOutsideRaid(raider->ticksOutsideRaid() + 1);
        }
        if (raider->ticksOutsideRaid() >= kOutsideRaidBoundsTimeout) {
          toRemove.push_back(raider);
        }
      }
    }
  }
  for (const auto &r : toRemove) {
    removeFromRaid(world, *r, true);
    if (r->isPatrolLeader())
      removeLeader(r->wave());
  }
}

int Raid::getDefaultNumSpawns(RaiderType type, int wave, int numGroups,
                              bool isBonusWave) noexcept {
  static constexpr std::array<int, 8> kVindicator{0, 0, 2, 0, 1, 4, 2, 5};
  static constexpr std::array<int, 8> kEvoker{0, 0, 0, 0, 0, 1, 1, 2};
  static constexpr std::array<int, 8> kPillager{0, 4, 3, 3, 4, 4, 4, 2};
  static constexpr std::array<int, 8> kWitch{0, 0, 0, 0, 3, 0, 0, 1};
  static constexpr std::array<int, 8> kRavager{0, 0, 0, 1, 0, 1, 0, 2};

  const int idx = std::clamp(isBonusWave ? numGroups : wave, 0, 7);
  switch (type) {
  case RaiderType::Vindicator:
    return kVindicator[idx];
  case RaiderType::Evoker:
    return kEvoker[idx];
  case RaiderType::Pillager:
    return kPillager[idx];
  case RaiderType::Witch:
    return kWitch[idx];
  case RaiderType::Ravager:
    return kRavager[idx];
  }
  return 0;
}

int Raid::getPotentialBonusSpawns(RaiderType type, Random &random, int wave,
                                  const DifficultyInstance &difficulty,
                                  bool isBonusWave) noexcept {
  const Difficulty d = difficulty.difficulty();
  const bool isEasy = d == Difficulty::Easy;
  const bool isNormal = d == Difficulty::Normal;
  int bonusSpawns = 0;
  switch (type) {
  case RaiderType::Vindicator:
  case RaiderType::Pillager:
    if (isEasy)
      bonusSpawns = random.nextInt(2);
    else if (isNormal)
      bonusSpawns = 1;
    else
      bonusSpawns = 2;
    break;
  case RaiderType::Evoker:
    return 0;
  case RaiderType::Witch:
    if (isEasy || wave <= 2 || wave == 4)
      return 0;
    bonusSpawns = 1;
    break;
  case RaiderType::Ravager:
    bonusSpawns = (!isEasy && isBonusWave) ? 1 : 0;
    break;
  }
  return bonusSpawns > 0 ? random.nextInt(bonusSpawns + 1) : 0;
}

void Raid::spawnGroup(World &world, Pos pos) {
  bool leaderSet = false;
  const int groupNumber = groupsSpawned_ + 1;
  totalHealth_ = 0.0f;
  const DifficultyInstance diff = world.currentDifficultyAt(pos);
  const bool isBonusGroup = shouldSpawnBonusGroup();

  static constexpr std::array<RaiderType, 5> kTypes{
      RaiderType::Vindicator, RaiderType::Evoker, RaiderType::Pillager,
      RaiderType::Witch, RaiderType::Ravager};

  for (RaiderType raiderType : kTypes) {
    const int numSpawns =
        getDefaultNumSpawns(raiderType, groupNumber, numGroups_, isBonusGroup) +
        getPotentialBonusSpawns(raiderType, world.random, groupNumber, diff,
                                isBonusGroup);
    int ravagersSpawned = 0;

    for (int i = 0; i < numSpawns; ++i) {
      auto raider = std::dynamic_pointer_cast<Raider>(
          createMob(world, raiderTypeEntityId(raiderType)));
      if (!raider)
        break;
      if (!leaderSet && raider->canBeLeader()) {
        raider->setPatrolLeader(true);
        setLeader(groupNumber, raider);
        leaderSet = true;
      }
      joinRaid(world, groupNumber, raider, pos, false);

      if (raiderType == RaiderType::Ravager) {
        std::shared_ptr<Raider> ridingRaider;
        if (groupNumber == getNumGroups(Difficulty::Normal)) {
          ridingRaider = std::dynamic_pointer_cast<Raider>(
              createMob(world, "minecraft:pillager"));
        } else if (groupNumber >= getNumGroups(Difficulty::Hard)) {
          ridingRaider = std::dynamic_pointer_cast<Raider>(createMob(
              world, ravagersSpawned == 0 ? "minecraft:evoker"
                                          : "minecraft:vindicator"));
        }
        ++ravagersSpawned;
        if (ridingRaider) {
          joinRaid(world, groupNumber, ridingRaider, pos, false);
          ridingRaider->startRiding(*raider, false, false);
        }
      }
    }
  }

  waveSpawnPos_.reset();
  ++groupsSpawned_;
  updateBossbar();
  world.raids().setDirty();
}

void Raid::tick(World &world) {
  if (isStopped())
    return;

  if (status_ == RaidStatus::Ongoing) {
    active_ = world.isChunkLoaded(center_.x >> 4, center_.z >> 4);
    if (world.difficulty == Difficulty::Peaceful) {
      stop();
      return;
    }
    if (!active_)
      return;

    if (!world.isVillage(center_))
      moveRaidCenterToNearbyVillageSection(world);
    if (!world.isVillage(center_)) {
      if (groupsSpawned_ > 0) {
        status_ = RaidStatus::Loss;
      } else {
        stop();
        return;
      }
    }
    if (status_ != RaidStatus::Ongoing) {
      world.raids().setDirty();
      return;
    }

    ++ticksActive_;
    if (ticksActive_ >= kRaidTimeoutTicks) {
      stop();
      return;
    }

    const int raidersAlive = getTotalRaidersAlive();
    if (raidersAlive == 0 && hasMoreWaves()) {
      if (raidCooldownTicks_ <= 0) {
        if (raidCooldownTicks_ == 0 && groupsSpawned_ > 0) {
          raidCooldownTicks_ = kDefaultPreRaidTicks;
          bossbarProgress_ = 0.0f;
          return;
        }
      } else {
        const bool hasCached = waveSpawnPos_.has_value();
        bool shouldTry = !hasCached && (raidCooldownTicks_ % 5 == 0);
        if (hasCached && !isPositionEntityTicking(world, *waveSpawnPos_)) {
          shouldTry = true;
        }
        if (shouldTry)
          waveSpawnPos_ = getValidSpawnPos(world);

        --raidCooldownTicks_;
        bossbarProgress_ = std::clamp(
            static_cast<float>(kDefaultPreRaidTicks - raidCooldownTicks_) /
                static_cast<float>(kDefaultPreRaidTicks),
            0.0f, 1.0f);
      }
    }

    if (ticksActive_ % 20 == 0)
      updateRaiders(world);

    bool soundPlayed = false;
    int attempt = 0;
    while (shouldSpawnGroup()) {
      std::optional<Pos> spawnPos = waveSpawnPos_;
      if (!spawnPos.has_value())
        spawnPos = findRandomSpawnPos(world, 20);
      if (spawnPos.has_value()) {
        started_ = true;
        spawnGroup(world, *spawnPos);
        if (!soundPlayed) {
          playRaidHorn(world, *spawnPos, *this);
          soundPlayed = true;
        }
      } else {
        ++attempt;
      }
      if (attempt > 5) {
        stop();
        break;
      }
    }

    if (isStarted() && !hasMoreWaves() && getTotalRaidersAlive() == 0) {
      if (postRaidTicks_ < kPostRaidTickLimit) {
        ++postRaidTicks_;
      } else {
        status_ = RaidStatus::Victory;
        const int hotvAmp = std::max(0, raidOmenLevel_ - 1);
        for (const auto &heroUuid : heroesOfTheVillage_) {
          for (const auto &ent : world.entities) {
            if (!ent || ent->isRemoved() || ent->uuid != heroUuid)
              continue;
            if (auto *living = dynamic_cast<LivingEntity *>(ent.get())) {
              if (!living->isSpectator()) {
                living->addEffect(MobEffectInstance{
                    MobEffectId::HeroOfTheVillage, kHeroOfTheVillageDuration,
                    hotvAmp, false, false, true});
              }
            }
          }
        }
      }
    }
    world.raids().setDirty();
  } else if (isOver()) {
    ++celebrationTicks_;
    if (celebrationTicks_ >= kMaxCelebrationTicks) {
      stop();
      return;
    }
    if (celebrationTicks_ % 20 == 0 && isVictory())
      bossbarProgress_ = 0.0f;
  }
}

nbt::Tag Raid::saveNbt() const {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("started", nbt::Tag::makeByte(started_ ? 1 : 0));
  tag.put("active", nbt::Tag::makeByte(active_ ? 1 : 0));
  tag.put("ticks_active", nbt::Tag::makeLong(ticksActive_));
  tag.put("raid_omen_level", nbt::Tag::makeInt(raidOmenLevel_));
  tag.put("groups_spawned", nbt::Tag::makeInt(groupsSpawned_));
  tag.put("cooldown_ticks", nbt::Tag::makeInt(raidCooldownTicks_));
  tag.put("post_raid_ticks", nbt::Tag::makeInt(postRaidTicks_));
  tag.put("total_health", nbt::Tag::makeFloat(totalHealth_));
  tag.put("group_count", nbt::Tag::makeInt(numGroups_));
  tag.put("status", nbt::Tag::makeString(std::string(raidStatusName(status_))));
  tag.put("center",
          nbt::Tag::makeIntArray({center_.x, center_.y, center_.z}));
  nbt::Tag heroes = nbt::Tag::makeList(11);
  auto &hItems = heroes.asList();
  for (const auto &u : heroesOfTheVillage_) {
    hItems.push_back(nbt::Tag::makeIntArray({u[0], u[1], u[2], u[3]}));
  }
  tag.put("heroes_of_the_village", std::move(heroes));
  return tag;
}

std::optional<Raid> Raid::loadNbt(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const bool started = boolField(tag, "started", "Started", false);
  const bool active = boolField(tag, "active", "Active", true);
  const std::int64_t ticksActive =
      intField(tag, "ticks_active", "TicksActive", 0);
  const int raidOmenLevel =
      static_cast<int>(intField(tag, "raid_omen_level", "BadOmenLevel", 0));
  const int groupsSpawned =
      static_cast<int>(intField(tag, "groups_spawned", "GroupsSpawned", 0));
  const int cooldownTicks = static_cast<int>(
      intField(tag, "cooldown_ticks", "PreRaidTicks", kDefaultPreRaidTicks));
  const int postRaidTicks =
      static_cast<int>(intField(tag, "post_raid_ticks", "PostRaidTicks", 0));
  const float totalHealth =
      floatField(tag, "total_health", "TotalHealth", 0.0f);
  const int numGroups =
      static_cast<int>(intField(tag, "group_count", "NumGroups", 5));

  RaidStatus status = RaidStatus::Ongoing;
  if (const nbt::Tag *s = findField(tag, "status", "Status");
      s && s->isString()) {
    status = parseRaidStatus(s->asStringView());
  }

  Pos center{};
  if (const nbt::Tag *c = findField(tag, "center", "Center");
      c && c->isIntArray() && c->asInts().size() == 3) {
    center = Pos{c->asInts()[0], c->asInts()[1], c->asInts()[2]};
  } else {
    center.x = static_cast<int>(intField(tag, "CX", "", 0));
    center.y = static_cast<int>(intField(tag, "CY", "", 0));
    center.z = static_cast<int>(intField(tag, "CZ", "", 0));
  }

  std::set<std::array<std::int32_t, 4>> heroes;
  if (const nbt::Tag *h =
          findField(tag, "heroes_of_the_village", "HeroesOfTheVillage");
      h && h->isList()) {
    for (const nbt::Tag &entry : h->asList()) {
      if (entry.isIntArray() && entry.asInts().size() == 4) {
        const auto &a = entry.asInts();
        heroes.insert(std::array<std::int32_t, 4>{a[0], a[1], a[2], a[3]});
      }
    }
  }

  return Raid(started, active, ticksActive, raidOmenLevel, groupsSpawned,
              cooldownTicks, postRaidTicks, totalHealth, numGroups, status,
              center, std::move(heroes));
}

// ===========================================================================
// Raids
// ===========================================================================

Raids::Raids() {
  nbt::RootTag doc;
  doc.value = nbt::Tag::makeCompound();
  doc.value.put("DataVersion", nbt::Tag::makeInt(kDefaultDataVersion));
  doc.value.put("data", saveNbt());
  document_ = std::move(doc);
}

Raid *Raids::get(int raidId) {
  auto it = raidMap_.find(raidId);
  return it != raidMap_.end() ? it->second.get() : nullptr;
}

const Raid *Raids::get(int raidId) const {
  auto it = raidMap_.find(raidId);
  return it != raidMap_.end() ? it->second.get() : nullptr;
}

std::shared_ptr<Raid> Raids::getShared(int raidId) {
  auto it = raidMap_.find(raidId);
  return it != raidMap_.end() ? it->second : nullptr;
}

std::shared_ptr<const Raid> Raids::getShared(int raidId) const {
  auto it = raidMap_.find(raidId);
  return it != raidMap_.end() ? it->second : nullptr;
}

std::optional<int> Raids::getId(const Raid *raid) const {
  for (const auto &[id, ptr] : raidMap_) {
    if (ptr.get() == raid)
      return id;
  }
  return std::nullopt;
}

bool Raids::canJoinRaid(const Raider &raider) {
  return raider.isAlive() && raider.canJoinRaid() &&
         raider.noActionTime <= Raid::kMaxNoActionTime;
}

void Raids::tick(World &world) {
  ++tick_;
  for (auto it = raidMap_.begin(); it != raidMap_.end();) {
    Raid &raid = *it->second;
    if (!world.rules.raids)
      raid.stop();
    if (raid.isStopped()) {
      it = raidMap_.erase(it);
      setDirty();
    } else {
      raid.tick(world);
      ++it;
    }
  }
  if (tick_ % 200 == 0)
    setDirty();
}

Raid &Raids::getOrCreateRaid(World &world, Pos pos, int *outId) {
  if (Raid *existing = world.getRaidAt(pos)) {
    if (outId)
      *outId = getId(existing).value_or(0);
    return *existing;
  }
  const int newId = ++nextId_;
  auto inserted =
      raidMap_.emplace(newId, std::make_shared<Raid>(pos, world.difficulty));
  if (outId)
    *outId = newId;
  return *inserted.first->second;
}

Raid *Raids::createOrExtendRaid(World &world, ServerPlayer &player,
                                Pos raidPosition) {
  if (player.isSpectator())
    return nullptr;
  if (!world.rules.raids)
    return nullptr;
  if (!world.canStartRaidAt(raidPosition))
    return nullptr;

  std::vector<PoiMatch> villagePois;
  world.pois().collectInRange(
      PoiPos{raidPosition.x, raidPosition.y, raidPosition.z}, 64,
      kVillagePoiMask, PoiOccupancy::IsOccupied, villagePois);
  Pos raidCenterPos = raidPosition;
  if (!villagePois.empty()) {
    Vec3 sum{};
    for (const PoiMatch &m : villagePois) {
      sum.x += static_cast<double>(m.pos.x);
      sum.y += static_cast<double>(m.pos.y);
      sum.z += static_cast<double>(m.pos.z);
    }
    const double inv = 1.0 / static_cast<double>(villagePois.size());
    raidCenterPos = Pos{
        static_cast<int>(std::floor(sum.x * inv)),
        static_cast<int>(std::floor(sum.y * inv)),
        static_cast<int>(std::floor(sum.z * inv)),
    };
  }

  Raid &raid = getOrCreateRaid(world, raidCenterPos);
  if (!raid.isStarted() || raid.raidOmenLevel() < raid.getMaxRaidOmenLevel()) {
    raid.absorbRaidOmen(player);
  }
  setDirty();
  return &raid;
}

Raid *Raids::getNearbyRaid(Pos pos, int maxDistSqr) {
  Raid *closest = nullptr;
  double closestDistSqr = static_cast<double>(maxDistSqr);
  for (const auto &[id, ptr] : raidMap_) {
    (void)id;
    const Pos c = ptr->center();
    const double dx = static_cast<double>(c.x - pos.x);
    const double dy = static_cast<double>(c.y - pos.y);
    const double dz = static_cast<double>(c.z - pos.z);
    const double dSq = dx * dx + dy * dy + dz * dz;
    if (ptr->isActive() && dSq < closestDistSqr) {
      closest = ptr.get();
      closestDistSqr = dSq;
    }
  }
  return closest;
}

const Raid *Raids::getNearbyRaid(Pos pos, int maxDistSqr) const {
  return const_cast<Raids *>(this)->getNearbyRaid(pos, maxDistSqr);
}

bool Raids::isVillage(const World &world, Pos pos) {
  return isCloseToVillage(world, pos, 1);
}

bool Raids::isCloseToVillage(const World &world, Pos pos,
                             int sectionDistance) {
  if (sectionDistance < 0 || sectionDistance > 6)
    return false;
  const int sx = pos.x >> 4;
  const int sy = pos.y >> 4;
  const int sz = pos.z >> 4;
  const PoiStorage &pois = world.pois();
  const int minSy = pois.minSectionY();
  const int maxSy = minSy + pois.sectionCount() - 1;
  for (int cx = sx - sectionDistance; cx <= sx + sectionDistance; ++cx) {
    for (int cz = sz - sectionDistance; cz <= sz + sectionDistance; ++cz) {
      for (int secY = std::max(minSy, sy - sectionDistance);
           secY <= std::min(maxSy, sy + sectionDistance); ++secY) {
        if (poiSectionHasOccupiedVillage(pois, cx, secY, cz))
          return true;
      }
    }
  }
  return false;
}

nbt::Tag Raids::saveNbt() const {
  nbt::Tag tag = nbt::Tag::makeCompound();
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &items = list.asList();
  for (const auto &[id, ptr] : raidMap_) {
    if (!ptr)
      continue;
    nbt::Tag entry = ptr->saveNbt();
    entry.put("id", nbt::Tag::makeInt(id));
    items.push_back(std::move(entry));
  }
  tag.put("raids", std::move(list));
  tag.put("next_id", nbt::Tag::makeInt(nextId_));
  tag.put("tick", nbt::Tag::makeInt(tick_));
  return tag;
}

void Raids::loadNbt(const nbt::Tag &tag) {
  for (auto &[id, ptr] : raidMap_) {
    (void)id;
    if (ptr)
      ptr->stop();
  }
  raidMap_.clear();
  nextId_ = 1;
  tick_ = 0;
  if (!tag.isCompound())
    return;
  nextId_ = static_cast<int>(intField(tag, "next_id", "NextAvailableID", 1));
  tick_ = static_cast<int>(intField(tag, "tick", "Tick", 0));
  if (const nbt::Tag *list = findField(tag, "raids", "Raids");
      list && list->isList()) {
    for (const nbt::Tag &entry : list->asList()) {
      auto parsed = Raid::loadNbt(entry);
      if (!parsed.has_value())
        continue;
      int id = static_cast<int>(intField(entry, "id", "Id", 0));
      if (id <= 0)
        id = ++nextId_;
      nextId_ = std::max(nextId_, id);
      raidMap_[id] = std::make_shared<Raid>(std::move(*parsed));
    }
  }
}

void Raids::loadFromDocument(const nbt::RootTag &root) {
  document_ = root;
  const nbt::Tag *data = root.value.get("data");
  if (data && data->isCompound()) {
    loadNbt(*data);
  } else {
    loadNbt(root.value);
  }
}

void Raids::saveToDocument(nbt::RootTag &document) const {
  if (!document.value.isCompound())
    document.value = nbt::Tag::makeCompound();
  document.value.put("DataVersion", nbt::Tag::makeInt(expectedDataVersion()));
  document.value.put("data", saveNbt());
}

// ===========================================================================
// World Raid / Village Bridges
// ===========================================================================

Raid *World::getRaidAt(Pos pos) {
  return raids_ ? raids_->getNearbyRaid(pos, Raid::kValidRaidRadiusSqr)
                : nullptr;
}

const Raid *World::getRaidAt(Pos pos) const {
  return raids_ ? raids_->getNearbyRaid(pos, Raid::kValidRaidRadiusSqr)
                : nullptr;
}

bool World::isRaided(Pos pos) const { return getRaidAt(pos) != nullptr; }

bool World::isVillage(Pos pos) const { return Raids::isVillage(*this, pos); }

bool World::isCloseToVillage(Pos pos, int sectionDistance) const {
  return Raids::isCloseToVillage(*this, pos, sectionDistance);
}

} // namespace tuff
