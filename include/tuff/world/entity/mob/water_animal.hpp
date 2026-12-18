#pragma once
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/mob/ageable_mob.hpp"
/// @file water_animal.hpp
/// @brief 定义水生生物体系（`WaterAnimal`、`AgeableWaterCreature`）。

namespace tuff {

ItemStack makeAquaticMobBucket(const Mob &mob, ItemStack bucket, nbt::Tag data);
void giveAquaticMobBucket(World &world, ServerPlayer &player, ItemStack filled);

/// 水生生物基类（鱼类、守卫者等），覆写 `canBreatheUnderwater()` 返回 `true`。
// TODO: WaterBoundPathNavigation / SmoothSwimmingMoveControl for Fish/WaterAnimal
class WaterAnimal : public PathfinderMob {
public:
  explicit WaterAnimal(std::string_view typeId);

  bool canBreatheUnderwater() const override { return true; }
  bool isPushedByFluid() const override { return false; }
  void tick(World &world) override;
  /// 对应 26.1 `WaterAnimal.checkSpawnObstruction` / `Guardian.checkSpawnObstruction`：
  /// 允许在液体内生成，仅检查 `Level.isUnobstructed(this)`。
  bool checkSpawnObstruction(World &world) const override;
  int getBaseExperienceReward(World &world) const override;

protected:
  virtual void handleAirSupply(World &world, int preTickAirSupply);
};

/// 可成长水生生物（海豚、鱿鱼、发光鱿鱼、美西螈、鹦鹉螺等），兼具幼体槽位 16 与水下呼吸能力。
class AgeableWaterCreature : public AgeableMob {
public:
  explicit AgeableWaterCreature(std::string_view typeId);

  bool canBreatheUnderwater() const override { return true; }
  bool isPushedByFluid() const override { return false; }
  void tick(World &world) override;
  /// 对应 26.1 `AgeableWaterCreature.checkSpawnObstruction` / `Axolotl` / `AbstractNautilus`：
  /// 允许在液体内生成，仅检查 `Level.isUnobstructed(this)`。
  bool checkSpawnObstruction(World &world) const override;
  int getBaseExperienceReward(World &world) const override;

protected:
  virtual void handleAirSupply(World &world, int preTickAirSupply);
};

} // namespace tuff
