#pragma once
/// @file raid.hpp
/// @brief 26.1 村庄袭击（`Raid`）与维度袭击管理器（`Raids`），对应原版
///        `net.minecraft.world.entity.raid.{Raid,Raids}` 与
///        `net.minecraft.world.effect.{BadOmenMobEffect,RaidOmenMobEffect}`。

#include "tuff/core/nbt.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/saved_data.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

namespace tuff {

class Entity;
class Raider;
class ServerPlayer;
class World;

/// 26.1 `Raid.RaidStatus`。
enum class RaidStatus : std::uint8_t {
  Ongoing = 0,
  Victory = 1,
  Loss = 2,
  Stopped = 3,
};

/// 26.1 `Raid.RaiderType`：定义每波袭击生物类型及各波次基础生成数量表。
enum class RaiderType : std::uint8_t {
  Vindicator = 0,
  Evoker = 1,
  Pillager = 2,
  Witch = 3,
  Ravager = 4,
};

/// 26.1 村庄袭击状态机（`net.minecraft.world.entity.raid.Raid`）。
class Raid : public std::enable_shared_from_this<Raid> {
public:
  static constexpr int kVillageRadiusBuffer = 16;
  static constexpr int kPostRaidTickLimit = 40;
  static constexpr int kDefaultPreRaidTicks = 300;
  static constexpr int kMaxNoActionTime = 2400;
  static constexpr int kMaxCelebrationTicks = 600;
  static constexpr int kOutsideRaidBoundsTimeout = 30;
  static constexpr int kDefaultMaxRaidOmenLevel = 5;
  static constexpr int kLowMobThreshold = 2;
  static constexpr int kHeroOfTheVillageDuration = 48000;
  static constexpr int kValidRaidRadius = 96;
  static constexpr int kValidRaidRadiusSqr = 9216;
  static constexpr int kRaidRemovalThresholdSqr = 12544;
  static constexpr std::int64_t kRaidTimeoutTicks = 48000;

  Raid(Pos center, Difficulty difficulty);
  Raid(bool started, bool active, std::int64_t ticksActive, int raidOmenLevel,
       int groupsSpawned, int raidCooldownTicks, int postRaidTicks,
       float totalHealth, int numGroups, RaidStatus status, Pos center,
       std::set<std::array<std::int32_t, 4>> heroesOfTheVillage);

  bool isOver() const noexcept { return isVictory() || isLoss(); }
  bool isBetweenWaves() const noexcept {
    return hasFirstWaveSpawned() && getTotalRaidersAlive() == 0 &&
           raidCooldownTicks_ > 0;
  }
  bool hasFirstWaveSpawned() const noexcept { return groupsSpawned_ > 0; }
  bool isStarted() const noexcept { return started_; }
  bool isStopped() const noexcept { return status_ == RaidStatus::Stopped; }
  bool isVictory() const noexcept { return status_ == RaidStatus::Victory; }
  bool isLoss() const noexcept { return status_ == RaidStatus::Loss; }
  bool isActive() const noexcept { return active_; }
  RaidStatus status() const noexcept { return status_; }

  float totalHealth() const noexcept { return totalHealth_; }
  int groupsSpawned() const noexcept { return groupsSpawned_; }
  int numGroups() const noexcept { return numGroups_; }
  int raidCooldownTicks() const noexcept { return raidCooldownTicks_; }
  int postRaidTicks() const noexcept { return postRaidTicks_; }
  std::int64_t ticksActive() const noexcept { return ticksActive_; }
  int celebrationTicks() const noexcept { return celebrationTicks_; }
  Pos center() const noexcept { return center_; }
  float bossbarProgress() const noexcept { return bossbarProgress_; }
  const std::set<std::array<std::int32_t, 4>> &heroesOfTheVillage() const noexcept {
    return heroesOfTheVillage_;
  }

  int getMaxRaidOmenLevel() const noexcept { return kDefaultMaxRaidOmenLevel; }
  int raidOmenLevel() const noexcept { return raidOmenLevel_; }
  void setRaidOmenLevel(int level) noexcept { raidOmenLevel_ = level; }
  bool absorbRaidOmen(ServerPlayer &player);

  std::vector<std::shared_ptr<Raider>> getAllRaiders() const;
  int getTotalRaidersAlive() const;
  float getHealthOfLivingRaiders() const;

  void stop() noexcept;
  void tick(World &world);

  void joinRaid(World &world, int groupNumber,
                const std::shared_ptr<Raider> &raider,
                std::optional<Pos> pos, bool exists);
  bool addWaveMob(World &world, int wave,
                  const std::shared_ptr<Raider> &raider,
                  bool updateHealth = true);
  void removeFromRaid(World &world, Raider &raider,
                      bool removeFromTotalHealth);
  void setLeader(int wave, const std::shared_ptr<Raider> &raider);
  void removeLeader(int wave);
  std::shared_ptr<Raider> getLeader(int wave) const;

  void updateBossbar();
  void addHeroOfTheVillage(const Entity &killer);

  static int getNumGroups(Difficulty difficulty) noexcept;
  float getEnchantOdds() const noexcept;

  static ItemStack getOminousBannerInstance();
  static bool isOminousBanner(const ItemStack &stack);

  nbt::Tag saveNbt() const;
  static std::optional<Raid> loadNbt(const nbt::Tag &tag);

private:
  void moveRaidCenterToNearbyVillageSection(const World &world);
  std::optional<Pos> getValidSpawnPos(World &world);
  std::optional<Pos> findRandomSpawnPos(World &world, int maxTries);
  void updateRaiders(World &world);
  void spawnGroup(World &world, Pos pos);
  bool shouldSpawnGroup() const noexcept;
  bool hasMoreWaves() const noexcept;
  bool isFinalWave() const noexcept { return groupsSpawned_ == numGroups_; }
  bool hasBonusWave() const noexcept { return raidOmenLevel_ > 1; }
  bool hasSpawnedBonusWave() const noexcept {
    return groupsSpawned_ > numGroups_;
  }
  bool shouldSpawnBonusGroup() const noexcept {
    return isFinalWave() && getTotalRaidersAlive() == 0 && hasBonusWave();
  }
  static int getDefaultNumSpawns(RaiderType type, int wave, int numGroups,
                                 bool isBonusWave) noexcept;
  static int getPotentialBonusSpawns(RaiderType type, Random &random, int wave,
                                     const DifficultyInstance &difficulty,
                                     bool isBonusWave) noexcept;

  std::map<int, std::weak_ptr<Raider>> groupToLeaderMap_;
  std::map<int, std::vector<std::weak_ptr<Raider>>> groupRaiderMap_;
  std::set<std::array<std::int32_t, 4>> heroesOfTheVillage_;
  std::int64_t ticksActive_ = 0;
  Pos center_{};
  bool started_ = false;
  float totalHealth_ = 0.0f;
  int raidOmenLevel_ = 0;
  bool active_ = true;
  int groupsSpawned_ = 0;
  int postRaidTicks_ = 0;
  int raidCooldownTicks_ = kDefaultPreRaidTicks;
  int numGroups_ = 5;
  RaidStatus status_ = RaidStatus::Ongoing;
  int celebrationTicks_ = 0;
  float bossbarProgress_ = 0.0f;
  std::optional<Pos> waveSpawnPos_;
};

/// 维度袭击管理器与 `data/minecraft/raids.dat` SavedData 持久化（`net.minecraft.world.entity.raid.Raids`）。
class Raids final : public SavedData {
public:
  Raids();

  Raid *get(int raidId);
  const Raid *get(int raidId) const;
  std::shared_ptr<Raid> getShared(int raidId);
  std::shared_ptr<const Raid> getShared(int raidId) const;
  std::optional<int> getId(const Raid *raid) const;

  void tick(World &world);
  static bool canJoinRaid(const Raider &raider);

  Raid *createOrExtendRaid(World &world, ServerPlayer &player,
                           Pos raidPosition);
  Raid *getNearbyRaid(Pos pos, int maxDistSqr);
  const Raid *getNearbyRaid(Pos pos, int maxDistSqr) const;

  std::size_t activeRaidCount() const noexcept { return raidMap_.size(); }
  int nextId() const noexcept { return nextId_; }
  int tickCount() const noexcept { return tick_; }

  nbt::Tag saveNbt() const;
  void loadNbt(const nbt::Tag &tag);

  void loadFromDocument(const nbt::RootTag &root) override;
  void saveToDocument(nbt::RootTag &document) const override;

  static bool isVillage(const World &world, Pos pos);
  static bool isCloseToVillage(const World &world, Pos pos,
                               int sectionDistance);

private:
  Raid &getOrCreateRaid(World &world, Pos pos, int *outId = nullptr);

  std::map<int, std::shared_ptr<Raid>> raidMap_;
  int nextId_ = 1;
  int tick_ = 0;
};

} // namespace tuff
