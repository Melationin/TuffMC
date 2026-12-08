#pragma once
/// @file end_dragon_fight.hpp
/// @brief 26.1 末地龙战管理器（`EndDragonFight`）与四水晶重生动画（`DragonRespawnStage`），
///        含返回传送门/龙蛋生成、20 折跃门洗牌派发与 `DragonFight` NBT 持久化。
///
/// 源码对照：`net.minecraft.world.level.dimension.end.{EnderDragonFight,DragonRespawnStage}`
/// 与 `EndPodiumFeature.java`、`EndSpikeFeature.java`。

#include "tuff/core/nbt.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/saved_data.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tuff {

class EndCrystal;
class EnderDragon;
class World;
struct DamageSource;

/// 末地黑曜石柱描述（对应 `EndSpikeFeature.EndSpike`）。
struct EndSpikeDef {
  int centerX = 0;
  int centerZ = 0;
  int radius = 2;
  int height = 76;
  bool guarded = false;

  Aabb topBoundingBox(int minY = 0, int maxY = 256) const noexcept {
    return Aabb{static_cast<double>(centerX - radius),
                static_cast<double>(minY),
                static_cast<double>(centerZ - radius),
                static_cast<double>(centerX + radius),
                static_cast<double>(maxY),
                static_cast<double>(centerZ + radius)};
  }
};

/// 4 末影水晶重召唤末影龙阶段机（对应 `DragonRespawnStage.java`）。
enum class DragonRespawnStage : std::uint8_t {
  Start = 0,
  PreparingToSummonPillars = 1,
  SummoningPillars = 2,
  SummoningDragon = 3,
  End = 4,
};

/// 根据世界种子生成 26.1 一致的 10 根末地黑曜石柱规格。
std::vector<EndSpikeDef> endSpikesForSeed(std::int64_t seed);

/// 在世界中建造末地返回祭坛/传送门（`EndPodiumFeature`）。
void placeEndPodium(World &world, Pos origin, bool active);

/// 在世界中建造单根黑曜石柱及顶部水晶（`EndSpikeFeature`）。
void placeEndSpike(World &world, const EndSpikeDef &spike,
                   std::optional<Pos> beamTarget, bool crystalInvulnerable);

/// 末地龙战管理器，对应原版 26.1 `net.minecraft.world.level.dimension.end.EnderDragonFight`。
class EndDragonFight final : public SavedData {
public:
  static constexpr int kMaxTicksBeforeDragonRespawn = 1200;
  static constexpr int kTimeBetweenCrystalScans = 100;
  static constexpr int kTimeBetweenPlayerScans = 20;
  static constexpr int kArenaSizeChunks = 8;
  static constexpr int kGatewayCount = 20;
  static constexpr int kGatewayDistance = 96;
  static constexpr int kDragonSpawnY = 128;

  using EntityUuid = std::array<std::int32_t, 4>;

  EndDragonFight() = default;
  ~EndDragonFight() override = default;

  void init(World &world, std::int64_t seed, Pos origin = Pos{0, 0, 0});
  void skipArenaLoadedCheck(bool skip = true) noexcept {
    skipArenaLoadedCheck_ = skip;
  }

  void tick(World &world);
  void updateDragon(World &world, EnderDragon &dragon);
  void setDragonKilled(World &world, EnderDragon &dragon);
  void onCrystalDestroyed(World &world, EndCrystal &crystal,
                          const DamageSource &source);
  void tryRespawn(World &world);
  void resetSpikeCrystals(World &world);

  // 状态查询与测试控制接口
  bool needsStateScanning() const noexcept { return needsStateScanning_; }
  void setNeedsStateScanning(bool value) noexcept {
    needsStateScanning_ = value;
  }
  bool isDragonKilled() const noexcept { return dragonKilled_; }
  void setDragonKilledFlag(bool value) noexcept { dragonKilled_ = value; }
  bool hasPreviouslyKilledDragon() const noexcept {
    return hasPreviouslyKilledDragon_;
  }
  void setPreviouslyKilledDragon(bool value) noexcept {
    hasPreviouslyKilledDragon_ = value;
  }
  bool isRespawning() const noexcept { return respawnStage_.has_value(); }
  std::optional<DragonRespawnStage> respawnStage() const noexcept {
    return respawnStage_;
  }
  int respawnTime() const noexcept { return respawnTime_; }
  std::optional<EntityUuid> dragonUuid() const noexcept { return dragonUuid_; }
  void setDragonUuid(std::optional<EntityUuid> uuid) noexcept {
    dragonUuid_ = uuid;
  }
  std::optional<Pos> exitPortalLocation() const noexcept {
    return exitPortalLocation_;
  }
  void setExitPortalLocation(std::optional<Pos> pos) noexcept {
    exitPortalLocation_ = pos;
  }
  const std::vector<int> &gateways() const noexcept { return gateways_; }
  void setGateways(std::vector<int> gateways) {
    gateways_ = std::move(gateways);
  }
  int aliveCrystals() const noexcept { return aliveCrystals_; }
  void updateCrystalCount(World &world);
  Pos origin() const noexcept { return origin_; }
  void setOrigin(Pos origin) noexcept { origin_ = origin; }

  float bossBarProgress() const noexcept { return bossBarProgress_; }
  bool isBossBarVisible() const noexcept { return bossBarVisible_; }
  const std::vector<int> &bossBarPlayerIds() const noexcept {
    return bossBarPlayerIds_;
  }

  void setRespawnStage(World &world, DragonRespawnStage stage);

  nbt::Tag saveNbt() const;
  void loadNbt(const nbt::Tag &tag);
  void loadFromDocument(const nbt::RootTag &root) override;
  void saveToDocument(nbt::RootTag &document) const override;

  // 允许手动生成/恢复龙与祭坛
  std::shared_ptr<EnderDragon> createNewDragon(World &world);
  void spawnExitPortal(World &world, bool active);
  bool findExitPortal(World &world);

private:
  void scanState(World &world);
  void findOrCreateDragon(World &world);
  bool isArenaLoaded(const World &world) const;
  void updatePlayers(World &world);
  void spawnNewGateway(World &world);
  void spawnNewGatewayAt(World &world, Pos pos);
  void abortRespawnSequence(World &world);
  void respawnDragon(World &world,
                     const std::vector<std::shared_ptr<EndCrystal>> &crystals);
  bool hasActiveExitPortal(const World &world) const;
  std::optional<Pos> findExitPortalCenter(World &world);
  bool matchesExitPortalPattern(const World &world, Pos corner) const;
  void tickRespawnStage(World &world,
                        const std::vector<std::shared_ptr<EndCrystal>> &crystals);

  Pos origin_{0, 0, 0};
  std::vector<int> gateways_;
  int ticksSinceDragonSeen_ = 0;
  int aliveCrystals_ = 0;
  int ticksSinceCrystalsScanned_ = 0;
  int ticksSinceLastPlayerScan_ = 21;
  bool dragonKilled_ = false;
  bool hasPreviouslyKilledDragon_ = false;
  bool skipArenaLoadedCheck_ = false;
  std::optional<EntityUuid> dragonUuid_;
  bool needsStateScanning_ = true;
  std::optional<Pos> exitPortalLocation_;
  std::optional<DragonRespawnStage> respawnStage_;
  int respawnTime_ = 0;
  std::vector<EntityUuid> respawnCrystals_;

  std::vector<int> bossBarPlayerIds_;
  float bossBarProgress_ = 1.0f;
  bool bossBarVisible_ = false;
  nbt::RootTag document_{};
};

} // namespace tuff
