#pragma once
/// @file random_pos.hpp
/// @brief 26.1 随机寻路目标位置生成工具：`RandomPos`、`DefaultRandomPos`、`LandRandomPos`、`GoalUtils`。
///
/// 源码对照：`net.minecraft.world.entity.ai.util.{RandomPos,DefaultRandomPos,LandRandomPos,GoalUtils}`。

#include "redstone/world/level/engine_types.hpp"

#include <functional>
#include <optional>

namespace redstone {

class Mob;
class PathfinderMob;
class PathNavigation;
class Random;
class World;

/// 寻路目标验证辅助函数，对应原版 `net.minecraft.world.entity.ai.util.GoalUtils`。
struct GoalUtils {
  static bool hasGroundPathNavigation(const Mob &mob);
  static bool mobRestricted(const PathfinderMob &mob, double horizontalDist);
  static bool isOutsideLimits(const World &world, Pos pos);
  static bool isRestricted(bool restrict, const PathfinderMob &mob, Pos pos);
  static bool isRestricted(bool restrict, const PathfinderMob &mob, Vec3 pos);
  static bool isNotStable(World &world, const PathNavigation &navigation,
                          Pos pos);
  static bool isWater(const World &world, Pos pos);
  static bool hasMalus(World &world, const PathfinderMob &mob, Pos pos);
  static bool isSolid(const World &world, Pos pos);
};

/// 通用随机目标生成原语，对应原版 `net.minecraft.world.entity.ai.util.RandomPos`。
struct RandomPos {
  static constexpr int kRandomPosAttempts = 10;

  static Pos generateRandomDirection(Random &random, int horizontalDist,
                                     int verticalDist);

  static std::optional<Pos> generateRandomDirectionWithinRadians(
      Random &random, double minHorizontalDist, double maxHorizontalDist,
      int verticalDist, int flyingHeight, double xDir, double zDir,
      double maxXzRadiansFromDir);

  static Pos moveUpOutOfSolid(
      Pos pos, int maxY, const std::function<bool(Pos)> &solidityTester);

  static Pos moveUpToAboveSolid(
      Pos pos, int aboveSolidAmount, int maxY,
      const std::function<bool(Pos)> &solidityTester);

  static std::optional<Vec3>
  generateRandomPos(World &world, PathfinderMob &mob,
                    const std::function<std::optional<Pos>()> &posSupplier);

  static std::optional<Vec3> generateRandomPos(
      const std::function<std::optional<Pos>()> &posSupplier,
      const std::function<double(Pos)> &positionWeightFunction);

  static Pos generateRandomPosTowardDirection(const PathfinderMob &mob,
                                              double xzDist, Random &random,
                                              Pos direction);
};

/// 默认随机目标生成，对应原版 `net.minecraft.world.entity.ai.util.DefaultRandomPos`。
struct DefaultRandomPos {
  static std::optional<Vec3> getPos(World &world, PathfinderMob &mob,
                                    int horizontalDist, int verticalDist);

  static std::optional<Vec3> getPosTowards(World &world, PathfinderMob &mob,
                                           int horizontalDist, int verticalDist,
                                           Vec3 towardsPos,
                                           double maxXzRadiansFromDir);

  static std::optional<Vec3> getPosAway(World &world, PathfinderMob &mob,
                                        int horizontalDist, int verticalDist,
                                        Vec3 avoidPos);
};

/// 陆行避水随机目标生成，对应原版 `net.minecraft.world.entity.ai.util.LandRandomPos`。
struct LandRandomPos {
  static std::optional<Vec3> getPos(World &world, PathfinderMob &mob,
                                    int horizontalDist, int verticalDist);

  static std::optional<Vec3>
  getPos(World &world, PathfinderMob &mob, int horizontalDist, int verticalDist,
         const std::function<double(Pos)> &positionWeight);

  static std::optional<Vec3> getPosTowards(World &world, PathfinderMob &mob,
                                           int horizontalDist, int verticalDist,
                                           Vec3 towardsPos);

  static std::optional<Vec3> getPosAway(World &world, PathfinderMob &mob,
                                        int horizontalDist, int verticalDist,
                                        Vec3 avoidPos);

  static std::optional<Vec3> getPosAway(World &world, PathfinderMob &mob,
                                        double minHorizontalDist,
                                        double maxHorizontalDist,
                                        int verticalDist, Vec3 avoidPos);

  static std::optional<Pos> movePosUpOutOfSolid(World &world,
                                                PathfinderMob &mob, Pos pos);
};

} // namespace redstone
