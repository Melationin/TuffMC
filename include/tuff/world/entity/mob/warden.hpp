#pragma once
/// @file warden.hpp
/// @brief 26.1 监守者实体（`minecraft:warden`）、愤怒分级与管理（`AngerLevel` / `AngerManagement`）。
///
/// 源码对照：`net.minecraft.world.entity.monster.warden.Warden`、
/// `AngerLevel.java`、`AngerManagement.java`、`WardenAi.java`、`SonicBoom.java`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/level/gameevent/vibration_system.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff {

/// 26.1 监守者愤怒等级枚举，对应 `net.minecraft.world.entity.monster.warden.AngerLevel`。
enum class AngerLevel : std::uint8_t {
  Calm = 0,
  Agitated = 1,
  Angry = 2,
};

constexpr int angerLevelMinimum(AngerLevel level) noexcept {
  switch (level) {
  case AngerLevel::Calm:
    return 0;
  case AngerLevel::Agitated:
    return 40;
  case AngerLevel::Angry:
    return 80;
  }
  return 0;
}

constexpr AngerLevel angerLevelByAnger(int anger) noexcept {
  if (anger >= angerLevelMinimum(AngerLevel::Angry))
    return AngerLevel::Angry;
  if (anger >= angerLevelMinimum(AngerLevel::Agitated))
    return AngerLevel::Agitated;
  return AngerLevel::Calm;
}

constexpr std::string_view angerLevelAmbientSound(AngerLevel level) noexcept {
  switch (level) {
  case AngerLevel::Calm:
    return "minecraft:entity.warden.ambient";
  case AngerLevel::Agitated:
    return "minecraft:entity.warden.agitated";
  case AngerLevel::Angry:
    return "minecraft:entity.warden.angry";
  }
  return "minecraft:entity.warden.ambient";
}

constexpr std::string_view angerLevelListeningSound(AngerLevel level) noexcept {
  switch (level) {
  case AngerLevel::Calm:
    return "minecraft:entity.warden.listening";
  case AngerLevel::Agitated:
  case AngerLevel::Angry:
    return "minecraft:entity.warden.listening_angry";
  }
  return "minecraft:entity.warden.listening";
}

/// 26.1 监守者多目标愤怒追踪与衰减表，对应 `AngerManagement.java`。
/// 维护已解析实体与离线 UUID 两个表，每 20 刻（由 `Warden::customServerAiStep` 驱动）衰减 1 点，
/// 并按「是否愤怒 >= 80 -> 是否玩家 -> 愤怒值降序」排序嫌疑目标。
class AngerManagement {
public:
  static constexpr int kConversionDelay = 2;
  static constexpr int kMaxAnger = 150;

  struct SuspectEntry {
    // Keep the entity alive until the next anger tick can observe its removal.
    std::shared_ptr<Entity> entity;
    EntityUuid uuid{};
    int anger = 0;
  };

  using UuidAngerPair = std::pair<std::array<std::int32_t, 4>, int>;
  using EntityFilter = std::function<bool(const Entity &)>;

  AngerManagement() = default;
  explicit AngerManagement(EntityFilter filter,
                           std::vector<UuidAngerPair> initialUuids = {});

  void setFilter(EntityFilter filter) { filter_ = std::move(filter); }

  void tick(World &world);
  int increaseAnger(const std::shared_ptr<Entity> &entity, int increment);
  void clearAnger(const Entity &entity);

  int getActiveAnger(const LivingEntity *currentTarget) const noexcept;
  int getAngerFor(const Entity &entity) const noexcept;
  std::shared_ptr<LivingEntity> getActiveEntity() const;

  const std::vector<SuspectEntry> &suspects() const noexcept {
    return suspects_;
  }
  const std::vector<UuidAngerPair> &angerByUuid() const noexcept {
    return angerByUuid_;
  }

  void save(nbt::Tag &compound) const;
  void load(const nbt::Tag &compound);

private:
  void convertFromUuids(World &world);
  void sortAndUpdateHighestAnger();
  std::shared_ptr<Entity> getTopSuspect() const;

  EntityFilter filter_;
  std::vector<SuspectEntry> suspects_;
  std::vector<UuidAngerPair> angerByUuid_;
  int conversionDelay_ = kConversionDelay;
  int highestAnger_ = 0;
};

/// 26.1 监守者实体（`minecraft:warden`），对应 `Warden.java`、`WardenAi.java`、`SonicBoom.java`。
/// 支持：500 HP + 击退抗性 1.0、`AngerManagement`（振动 +35 / 投射物 +10 / 受击 +100 / 触碰 +35）、
/// 20 刻愤怒衰减、`CLIENT_ANGER_LEVEL` 同步、134 刻钻出 / 84 刻咆哮 / 84 刻嗅探 / 100 刻钻地、
/// 周期黑暗脉冲（120t / 半径 20 / 260t）、近战破盾（5 秒）与 `SonicBoom` 穿透音波攻击，
/// 以及 `VibrationSystem` 监听（半径 16 / 40t 冷却）。
class Warden final : public Monster {
public:
  static constexpr std::uint8_t kDataClientAngerLevelId = 16;
  static constexpr int kVibrationRadius = 16;
  static constexpr int kVibrationCooldownTicks = 40;
  static constexpr int kTimeToUseMeleeUntilSonicBoom = 200;
  static constexpr int kDarknessDisplayLimit = 200;
  static constexpr int kDarknessDuration = 260;
  static constexpr int kDarknessRadius = 20;
  static constexpr int kDarknessInterval = 120;
  static constexpr int kAngerManagementTickDelay = 20;
  static constexpr int kDefaultAnger = 35;
  static constexpr int kProjectileAnger = 10;
  static constexpr int kOnHurtAngerBoost = 20;
  static constexpr int kRecentProjectileTickThreshold = 100;
  static constexpr int kTouchCooldownTicks = 20;
  static constexpr int kEmergeDuration = 134;
  static constexpr int kDiggingDuration = 100;
  static constexpr int kRoarDuration = 84;
  static constexpr int kSniffingDuration = 84;
  static constexpr int kDiggingCooldown = 1200;
  static constexpr int kDisturbanceLocationExpiryTime = 100;

  explicit Warden(std::string_view typeId = "minecraft:warden");
  ~Warden() override = default;

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  AngerManagement &angerManagement() noexcept { return angerManagement_; }
  const AngerManagement &angerManagement() const noexcept {
    return angerManagement_;
  }

  VibrationData &vibrationData() noexcept { return vibrationData_; }
  const VibrationData &vibrationData() const noexcept { return vibrationData_; }
  VibrationUserCallbacks makeVibrationUser();

  int getClientAngerLevel() const;
  AngerLevel getAngerLevel() const noexcept {
    return angerLevelByAnger(getActiveAnger());
  }
  int getActiveAnger() const noexcept;
  std::shared_ptr<LivingEntity> getEntityAngryAt() const;

  void clearAnger(const Entity &entity);
  void increaseAngerAt(World *world, Entity *entity,
                       int amount = kDefaultAnger, bool playSound = true);
  void increaseAngerAt(Entity *entity, int amount = kDefaultAnger,
                       bool playSound = true) {
    increaseAngerAt(lastWorld_, entity, amount, playSound);
  }
  void setAttackTarget(const std::shared_ptr<LivingEntity> &target);
  void setDigCooldown();
  void setDisturbanceLocation(const World &world, Pos position);

  bool canTargetEntity(const Entity *entity) const;
  bool isDiggingOrEmerging() const noexcept {
    return pose() == Pose::Digging || pose() == Pose::Emerging;
  }

  static void applyDarknessAround(World &world, Vec3 position, Entity *source,
                                  int darknessRadius);

  void onAddedToWorld(World &world) override;
  void onRemovedFromWorld(World &world) override;

  bool dampensVibrations() const override { return true; }
  float computeNextStep() const override {
    return static_cast<float>(moveDist) + 0.55f;
  }
  float getSecondsToDisableBlocking() const override { return 5.0f; }
  bool canRide(const Entity &vehicle) const override {
    (void)vehicle;
    return false;
  }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  bool checkSpawnObstruction(World &world) const override;
  float getWalkTargetValue(World &world, Pos pos) const override {
    (void)world;
    (void)pos;
    return 0.0f;
  }
  bool ignoreExplosion(World &world) const override {
    (void)world;
    return isDiggingOrEmerging();
  }
  bool isPushable() const override {
    return !isDiggingOrEmerging() && Monster::isPushable();
  }
  EntityDimensions getDimensions(Pose pose) const override;

  void tick(World &world) override;
  void customServerAiStep(World &world) override;
  bool doHurtTarget(World &world, Entity &target) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void doPush(Entity &other) override;

  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override {}
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void initBrain();
  void syncClientAngerLevel();
  void playListeningSound(World &world);
  void refreshVibrationListener(World &world);

  Brain brain_;
  AngerManagement angerManagement_;
  VibrationData vibrationData_{};
  GameEventListenerHandle listenerHandle_{};
};

} // namespace tuff
