#pragma once
/// @file ageable_mob.hpp
/// @brief 定义可成长生物体系（`AgeableMob`、`Animal`、`CatOcelot`）。

#include <memory>
#include <string_view>

namespace redstone {

class ServerPlayer;

/// 支持年龄与幼体形态的生物基类，持有槽位 16 幼体同步字段与 `Age` NBT 持久化。
class AgeableMob : public PathfinderMob {
public:
  explicit AgeableMob(std::string_view typeId);

  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  void aiStep(World &world) override;
  using PathfinderMob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  void ageUp(int seconds, bool forced = false);
  static int getSpeedUpSecondsWhenFeeding(int ticksUntilAdult);

protected:
  int forcedAge_ = 0;
  int forcedAgeTimer_ = 0;
};

/// 被动动物基类（`Creature` 分类），默认不因距离过远而自然清除。
class Animal : public AgeableMob {
public:
  explicit Animal(std::string_view typeId);

  bool removeWhenFarAway(double distSqr) const override;
  void aiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  void setInLove(World &world, const ServerPlayer *player = nullptr);
  bool isInLove() const noexcept { return inLove_ > 0; }
  int getInLoveTime() const noexcept { return inLove_; }
  void setInLoveTime(int time) noexcept { inLove_ = time; }
  bool canFallInLove() const noexcept { return inLove_ <= 0; }
  void resetLove() noexcept { inLove_ = 0; }

  virtual bool isFood(const ItemStack &stack) const {
    (void)stack;
    return false;
  }
  virtual bool canMate(const Animal &other) const;
  virtual std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  void spawnChildFromBreeding(World &world, Animal &partner);

protected:
  void registerGoals() override;
  void actuallyHurt(World &world, const DamageSource &source,
                    float damage) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  int inLove_ = 0;
  std::weak_ptr<ServerPlayer> loveCause_;
};

/// 猫与豹猫子类（`minecraft:cat` / `minecraft:ocelot`），未驯服且存活超过 2400 刻后可按距离清除。
class CatOcelot final : public Animal {
public:
  explicit CatOcelot(std::string_view typeId);

  bool removeWhenFarAway(double distSqr) const override;
};

/// 炽足兽（`minecraft:strider`），对应 26.1 `Strider.checkSpawnObstruction`：允许在岩浆液体内生成。
class Strider final : public Animal {
public:
  explicit Strider(std::string_view typeId = "minecraft:strider");

  bool checkSpawnObstruction(World &world) const override;
};

} // namespace redstone
