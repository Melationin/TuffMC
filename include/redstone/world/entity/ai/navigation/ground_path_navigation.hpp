#pragma once
/// @file ground_path_navigation.hpp
/// @brief 26.1 陆行生物寻路导航器 `GroundPathNavigation`。
///
/// 源码对照：`net.minecraft.world.entity.ai.navigation.GroundPathNavigation`。

#include "redstone/world/entity/ai/navigation/path_navigation.hpp"

namespace redstone {

/// 陆行生物寻路导航器，对应原版 26.1 `net.minecraft.world.entity.ai.navigation.GroundPathNavigation`。
class GroundPathNavigation : public PathNavigation {
public:
  explicit GroundPathNavigation(Mob &mob);

  using PathNavigation::createPath;
  std::unique_ptr<Path> createPath(World &world, Pos pos,
                                   int accuracy) override;
  std::unique_ptr<Path> createPath(World &world, const Entity &target,
                                   int accuracy) override;

  bool canNavigateGround() const noexcept override { return true; }

  void setAvoidSun(bool avoidSun) noexcept { avoidSun_ = avoidSun; }
  void setCanWalkOverFences(bool canWalkOverFences);
  void setCanPathToTargetsBelowSurface(bool value) noexcept {
    canPathToTargetsBelowSurface_ = value;
  }

protected:
  std::unique_ptr<PathFinder> createPathFinder(int maxVisitedNodes) override;
  bool canUpdatePath() const override;
  Vec3 getTempMobPos(World &world) const override;
  void trimPath(World &world) override;
  bool hasValidPathType(PathType pathType) const noexcept;

private:
  Pos findSurfacePosition(World &world, Pos pos, int accuracy) const;
  int getSurfaceY(World &world) const;

  bool avoidSun_ = false;
  bool canPathToTargetsBelowSurface_ = false;
};

} // namespace redstone
