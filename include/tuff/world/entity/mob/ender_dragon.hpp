#pragma once
/// @file ender_dragon.hpp
/// @brief 26.1 末影龙 Boss、8 个多部分碰撞箱（`EnderDragonPart`）、64 帧飞行历史缓冲与 11 阶段行为状态机。
///
/// 源码对照：`net.minecraft.world.entity.boss.enderdragon.{EnderDragon,EnderDragonPart,DragonFlightHistory}`
/// 及 `net.minecraft.world.entity.boss.enderdragon.phases.*`。

#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob_base.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tuff {

class EndCrystal;
class EndDragonFight;
class EnderDragon;
class ServerPlayer;

/// 64 帧循环飞行姿态缓冲（`DragonFlightHistory.java`），驱动末影龙头部/颈部/尾巴延迟摆动与俯仰。
class DragonFlightHistory {
public:
  static constexpr int kLength = 64;
  static constexpr int kMask = 63;

  struct Sample {
    double y = 0.0;
    float yRot = 0.0f;
  };

  DragonFlightHistory() { samples_.fill(Sample{}); }

  void copyFrom(const DragonFlightHistory &other) noexcept {
    samples_ = other.samples_;
    head_ = other.head_;
  }

  void record(double y, float yRot) noexcept;
  Sample get(int delay) const noexcept;
  Sample get(int delay, float partialTicks) const noexcept;

private:
  std::array<Sample, kLength> samples_{};
  int head_ = -1;
};

/// 末影龙子碰撞箱实体（`EnderDragonPart.java`）：不单独存盘，但注册于世界空间查询，将伤害按部位折算并转发给本体。
class EnderDragonPart final : public Entity {
public:
  EnderDragonPart(EnderDragon &parent, std::string name, float width,
                  float height);

  EnderDragon &parentMob() noexcept { return parent_; }
  const EnderDragon &parentMob() const noexcept { return parent_; }
  const std::string &partName() const noexcept { return partName_; }

  void tick(World &world) override { (void)world; }
  bool isPickable() const override { return true; }
  bool canSerialize() const override { return false; }
  bool is(const Entity &other) const override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  EntityDimensions getDimensions(Pose pose) const override {
    (void)pose;
    return partDimensions_;
  }

private:
  EnderDragon &parent_;
  std::string partName_;
  EntityDimensions partDimensions_;
};

/// 26.1 `EnderDragonPhase` 精确枚举 ID（0..10，对应客户端 `DATA_PHASE` 同步槽位）。
enum class EnderDragonPhaseId : int {
  HoldingPattern = 0,
  StrafePlayer = 1,
  LandingApproach = 2,
  Landing = 3,
  Takeoff = 4,
  SittingFlaming = 5,
  SittingScanning = 6,
  SittingAttacking = 7,
  ChargingPlayer = 8,
  Dying = 9,
  Hovering = 10,
};

/// 末影龙 AI 阶段实例基类，对应 `DragonPhaseInstance` / `AbstractDragonPhaseInstance`。
class EnderDragonPhaseInstance {
public:
  explicit EnderDragonPhaseInstance(EnderDragon &dragon) : dragon_(dragon) {}
  virtual ~EnderDragonPhaseInstance() = default;

  virtual EnderDragonPhaseId phaseId() const noexcept = 0;
  virtual bool isSitting() const noexcept { return false; }
  virtual void begin() {}
  virtual void end() {}
  virtual void doServerTick(World &world) { (void)world; }
  virtual void onCrystalDestroyed(World &world, EndCrystal &crystal, Pos pos,
                                  const DamageSource &source,
                                  ServerPlayer *player) {
    (void)world;
    (void)crystal;
    (void)pos;
    (void)source;
    (void)player;
  }
  virtual float getFlySpeed() const { return 0.6f; }
  virtual std::optional<Vec3> getFlyTargetLocation() const {
    return std::nullopt;
  }
  virtual float onHurt(const DamageSource &source, float damage) {
    (void)source;
    return damage;
  }
  virtual float getTurnSpeed() const;

protected:
  EnderDragon &dragon_;
};

/// 管理末影龙 11 个阶段单例与状态切换，并在切换时自动同步 `DATA_PHASE` 元数据槽位。
class EnderDragonPhaseManager {
public:
  explicit EnderDragonPhaseManager(EnderDragon &dragon);
  ~EnderDragonPhaseManager();

  void setPhase(EnderDragonPhaseId phase);
  EnderDragonPhaseInstance &currentPhase() noexcept { return *currentPhase_; }
  const EnderDragonPhaseInstance &currentPhase() const noexcept {
    return *currentPhase_;
  }
  EnderDragonPhaseInstance &phase(EnderDragonPhaseId id);

  void setStrafeTarget(World &world, LivingEntity *target);
  void setChargeTarget(Vec3 target);
  void resetSittingFlameCount();

private:
  EnderDragon &dragon_;
  std::array<std::unique_ptr<EnderDragonPhaseInstance>, 11> phases_;
  EnderDragonPhaseInstance *currentPhase_ = nullptr;
};

/// 末影龙实体（`minecraft:ender_dragon`），对应原版 26.1 `EnderDragon.java`。
class EnderDragon final : public Mob {
public:
  static constexpr std::uint8_t kDataPhaseId = 16;
  static constexpr float kSittingAllowedDamagePercentage = 0.25f;

  struct FlightNode {
    int x = 0;
    int y = 0;
    int z = 0;
    int heapIdx = -1;
    float g = 0.0f;
    float h = 0.0f;
    float f = 0.0f;
    int cameFrom = -1;
    bool closed = false;
  };

  struct FlightPath {
    std::vector<Pos> nodes;
    int index = 0;
    bool isDone() const noexcept { return index >= static_cast<int>(nodes.size()); }
    void advance() noexcept {
      if (index < static_cast<int>(nodes.size()))
        ++index;
    }
    Pos currentPos() const noexcept { return nodes[static_cast<std::size_t>(index)]; }
  };

  explicit EnderDragon(std::string_view typeId = "minecraft:ender_dragon");
  ~EnderDragon() override;

  EnderDragonPart &head() noexcept { return *head_; }
  const EnderDragonPart &head() const noexcept { return *head_; }
  EnderDragonPart &neck() noexcept { return *neck_; }
  const EnderDragonPart &neck() const noexcept { return *neck_; }
  EnderDragonPart &body() noexcept { return *body_; }
  const EnderDragonPart &body() const noexcept { return *body_; }
  EnderDragonPart &tail1() noexcept { return *tail1_; }
  EnderDragonPart &tail2() noexcept { return *tail2_; }
  EnderDragonPart &tail3() noexcept { return *tail3_; }
  EnderDragonPart &wing1() noexcept { return *wing1_; }
  EnderDragonPart &wing2() noexcept { return *wing2_; }
  std::array<EnderDragonPart *, 8> subEntities() noexcept { return subEntities_; }

  EnderDragonPhaseManager &phaseManager() noexcept { return phaseManager_; }
  const EnderDragonPhaseManager &phaseManager() const noexcept {
    return phaseManager_;
  }
  EnderDragonPhaseId currentPhaseId() const noexcept {
    return phaseManager_.currentPhase().phaseId();
  }

  DragonFlightHistory &flightHistory() noexcept { return flightHistory_; }
  const DragonFlightHistory &flightHistory() const noexcept {
    return flightHistory_;
  }

  void setDragonFight(EndDragonFight *fight) noexcept { dragonFight_ = fight; }
  EndDragonFight *dragonFight() const noexcept { return dragonFight_; }
  void setFightOrigin(Pos origin) noexcept { fightOrigin_ = origin; }
  Pos fightOrigin() const noexcept { return fightOrigin_; }

  EndCrystal *nearestCrystal() const noexcept { return nearestCrystal_.lock().get(); }
  void setNearestCrystal(std::shared_ptr<EndCrystal> crystal) noexcept {
    nearestCrystal_ = std::move(crystal);
  }
  int dragonDeathTime() const noexcept { return dragonDeathTime_; }
  void setDragonDeathTime(int ticks) noexcept { dragonDeathTime_ = ticks; }
  float sittingDamageReceived() const noexcept { return sittingDamageReceived_; }

  bool isPickable() const override { return false; }
  bool fireImmune() const override { return true; }
  bool canBeAffected(MobEffectId id) const override {
    (void)id;
    return false;
  }
  bool canRide(const Entity &vehicle) const override {
    (void)vehicle;
    return false;
  }
  bool canUsePortal(bool allowVehicles = false) const override {
    (void)allowVehicles;
    return false;
  }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  void checkDespawn(World &world) override { (void)world; }
  bool canAttack(const LivingEntity &target) const override {
    return !target.isSpectator();
  }

  bool hurt(World &world, EnderDragonPart &part, const DamageSource &source,
            float damage);
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void knockback(World &world, double power, double xd, double zd) override;
  void kill(World &world);

  void onCrystalDestroyed(World &world, EndCrystal &crystal, Pos pos,
                          const DamageSource &source);

  int findClosestNode(World &world);
  int findClosestNode(World &world, double x, double y, double z);
  std::optional<FlightPath> findPath(World &world, int startIndex, int endIndex,
                                     std::optional<Pos> finalNodePos);
  Vec3 getHeadLookVector(World &world) const;

  void aiStep(World &world) override;
  bool isFlapping() const override;
  bool shouldDropExperience() const override { return false; }
  void syncDataFields() override;
  void onSyncedDataUpdated(std::uint8_t id) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  void onAddedToWorld(World &world) override;
  void onRemovedFromWorld(World &world) override;

  float oFlapTime = 0.0f;
  float flapTime = 0.0f;
  bool inWall = false;
  float yRotA = 0.0f;

protected:
  void registerGoals() override {}
  void tickDeath(World &world) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  friend class EnderDragonPhaseManager;
  void tickPart(EnderDragonPart &part, double dx, double dy, double dz);
  float getHeadYOffset() const noexcept;
  void checkCrystals(World &world);
  void knockBack(World &world, const std::vector<Entity *> &entities);
  void hurtEntities(World &world, const std::vector<Entity *> &entities);
  bool checkWalls(World &world, const Aabb &bb);
  bool reallyHurt(World &world, const DamageSource &source, float damage);
  void ensureNodes(World &world);

  DragonFlightHistory flightHistory_;
  std::unique_ptr<EnderDragonPart> head_;
  std::unique_ptr<EnderDragonPart> neck_;
  std::unique_ptr<EnderDragonPart> body_;
  std::unique_ptr<EnderDragonPart> tail1_;
  std::unique_ptr<EnderDragonPart> tail2_;
  std::unique_ptr<EnderDragonPart> tail3_;
  std::unique_ptr<EnderDragonPart> wing1_;
  std::unique_ptr<EnderDragonPart> wing2_;
  std::array<EnderDragonPart *, 8> subEntities_{};

  EnderDragonPhaseManager phaseManager_;
  EndDragonFight *dragonFight_ = nullptr;
  Pos fightOrigin_{0, 0, 0};
  std::weak_ptr<EndCrystal> nearestCrystal_;
  int dragonDeathTime_ = 0;
  float sittingDamageReceived_ = 0.0f;

  bool nodesInitialized_ = false;
  std::array<FlightNode, 24> nodes_{};
  std::array<int, 24> nodeAdjacency_{};
};

} // namespace tuff
