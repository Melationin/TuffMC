#pragma once
/// @file water_bound_path_navigation.hpp
/// @brief 26.1 水生生物 3D 寻路导航器 `WaterBoundPathNavigation`。
///
/// 源码对照：`net.minecraft.world.entity.ai.navigation.WaterBoundPathNavigation`。

#include "tuff/world/entity/ai/navigation/path_navigation.hpp"

namespace tuff {

/// 水生生物路径导航器，对应原版 26.1 `net.minecraft.world.entity.ai.navigation.WaterBoundPathNavigation`。
class WaterBoundPathNavigation : public PathNavigation {
public:
  explicit WaterBoundPathNavigation(Mob &mob, bool allowBreaching = false);

  bool isStableDestination(World &world, Pos pos) const override;
  bool canNavigateGround() const noexcept override { return false; }

  bool allowBreaching() const noexcept { return allowBreaching_; }

protected:
  std::unique_ptr<PathFinder> createPathFinder(int maxVisitedNodes) override;
  bool canUpdatePath() const override;
  Vec3 getTempMobPos(World &world) const override;
  double getGroundY(World &world, const Vec3 &target) const override;
  void followThePath(World &world) override;
  bool canMoveDirectly(const Vec3 &startPos, const Vec3 &stopPos) const override;

private:
  bool allowBreaching_ = false;
  World *pathFollowingWorld_ = nullptr;
};

} // namespace tuff
