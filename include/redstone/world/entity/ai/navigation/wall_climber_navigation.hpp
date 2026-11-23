#pragma once
/// @file wall_climber_navigation.hpp
/// @brief 26.1 攀墙生物寻路导航器 `WallClimberNavigation`（用于蜘蛛/洞穴蜘蛛）。
///
/// 源码对照：`net.minecraft.world.entity.ai.navigation.WallClimberNavigation`。

#include "redstone/world/entity/ai/navigation/ground_path_navigation.hpp"

#include <optional>

namespace redstone {

/// 攀墙生物寻路导航器，对应原版 26.1 `net.minecraft.world.entity.ai.navigation.WallClimberNavigation`。
/// 当常规陆行路径完成或无法规划完整路径时，沿直线水平与纵向驱动 `MoveControl` 攀爬靠近目标。
class WallClimberNavigation : public GroundPathNavigation {
public:
  explicit WallClimberNavigation(Mob &mob);

  using GroundPathNavigation::createPath;
  std::unique_ptr<Path> createPath(World &world, Pos pos,
                                   int accuracy) override;
  std::unique_ptr<Path> createPath(World &world, const Entity &target,
                                   int accuracy) override;

  using GroundPathNavigation::moveTo;
  bool moveTo(World &world, const Entity &target, double speed) override;

  void tick(World &world) override;

  const std::optional<Pos> &pathToPosition() const noexcept {
    return pathToPosition_;
  }

private:
  std::optional<Pos> pathToPosition_;
};

} // namespace redstone
