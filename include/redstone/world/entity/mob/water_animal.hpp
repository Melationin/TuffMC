#pragma once
/// @file water_animal.hpp
/// @brief 定义水生生物体系（`WaterAnimal`、`AgeableWaterCreature`）。

namespace redstone {

/// 水生生物基类（鱼类、守卫者等），覆写 `canBreatheUnderwater()` 返回 `true`。
class WaterAnimal : public PathfinderMob {
public:
  explicit WaterAnimal(std::string_view typeId);

  bool canBreatheUnderwater() const override { return true; }
};

/// 可成长水生生物（海豚、鱿鱼、发光鱿鱼、美西螈、鹦鹉螺等），兼具幼体槽位 16 与水下呼吸能力。
class AgeableWaterCreature : public AgeableMob {
public:
  explicit AgeableWaterCreature(std::string_view typeId);

  bool canBreatheUnderwater() const override { return true; }
};

} // namespace redstone
