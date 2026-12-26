#pragma once

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/goal/goal.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"

#include <array>
#include <optional>

namespace tuff {

// 26.1 Zombie.ZombieAttackTurtleEggGoal -> RemoveBlockGoal -> MoveToBlockGoal.
// Kept internal: the three C++ Zombie goal-registration paths share this goal,
// without adding World dependencies to a lightweight host or changing CMake.
class ZombieAttackTurtleEggGoal final : public Goal {
public:
  explicit ZombieAttackTurtleEggGoal(PathfinderMob &mob) : mob_(mob) {
    setFlags(Flag::Move | Flag::Jump);
  }

  bool canUse(World &world) override {
    if (!world.rules.mobGriefing)
      return false;
    if (nextStartTick_ > 0) {
      --nextStartTick_;
      return false;
    }
    if (findNearestBlock(world)) {
      nextStartTick_ = reducedTickDelay(20);
      return true;
    }
    nextStartTick_ = reducedTickDelay(200 + mob_.getRandom().nextInt(200));
    return false;
  }

  bool canContinueToUse(World &world) override {
    // Vanilla only checks mobGriefing on entry, not while stomping.
    return tryTicks_ >= -maxStayTicks_ && tryTicks_ <= 1200 &&
           isValidTarget(world, blockPos_);
  }

  void start(World &world) override {
    moveToBlock(world);
    tryTicks_ = 0;
    auto &random = mob_.getRandom();
    const int bound = random.nextInt(1200) + 1200;
    maxStayTicks_ = random.nextInt(bound) + 1200;
    ticksSinceReachedGoal_ = 0;
  }

  void stop(World &) override {
    // MoveToBlockGoal/Goal.stop are no-ops: do not stop navigation here.
    mob_.fallDistance = 1.0;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    // closerToCenterThan uses the center of blockPos.above(), including Y+.5.
    const Vec3 target{blockPos_.x + 0.5, blockPos_.y + 1.5,
                      blockPos_.z + 0.5};
    const bool reached = (mob_.position - target).lengthSqr() < 1.14 * 1.14;
    if (!reached) {
      ++tryTicks_;
      if (tryTicks_ % 40 == 0)
        moveToBlock(world);
    } else {
      --tryTicks_;
    }

    const auto eatPos = getPosWithBlock(world, mob_.blockPosition());
    if (!reached || !eatPos)
      return;

    auto &random = mob_.getRandom();
    if (ticksSinceReachedGoal_ > 0) {
      mob_.deltaMovement.y = 0.3;
      const Vec3 spread{(random.nextFloat() - 0.5) * 0.08,
                        (random.nextFloat() - 0.5) * 0.08,
                        (random.nextFloat() - 0.5) * 0.08};
      world.sendParticles("minecraft:item",
                          {eatPos->x + 0.5, eatPos->y + 0.7, eatPos->z + 0.5},
                          3, spread, 0.15f,
                          ItemParticlePayload{ItemStack(Items::EGG, 1)});
    }
    if (ticksSinceReachedGoal_ % 2 == 0) {
      mob_.deltaMovement.y = -0.3;
      if (ticksSinceReachedGoal_ % 6 == 0)
        world.playSound("minecraft:entity.zombie.destroy_egg",
                        SoundSource::Hostile, blockPos_, 0.5f,
                        0.9f + random.nextFloat() * 0.2f);
    }
    if (ticksSinceReachedGoal_ > 60) {
      // RemoveBlockGoal removes the entire block, without drops, a block break
      // level event or a BLOCK_DESTROY game event. Do not use destroyBlock or
      // TurtleEggBlock.decreaseEggs (the separate step/fall-on behavior).
      world.removeBlock(*eatPos, false);
      for (int i = 0; i < 20; ++i) {
        const Vec3 spread{random.nextGaussian() * 0.02,
                          random.nextGaussian() * 0.02,
                          random.nextGaussian() * 0.02};
        world.sendParticles("minecraft:poof",
                            {eatPos->x + 0.5, static_cast<double>(eatPos->y),
                             eatPos->z + 0.5},
                            1, spread, 0.15f);
      }
      world.playSound("minecraft:entity.turtle.egg_break", SoundSource::Blocks,
                      *eatPos, 0.7f, 0.9f + world.random.nextFloat() * 0.2f);
    }
    ++ticksSinceReachedGoal_;
  }

private:
  bool isValidTarget(World &world, Pos pos) const {
    // Like getChunk(FULL, false): never load chunks as a side effect of search.
    return world.isChunkLoaded(pos.x >> 4, pos.z >> 4) &&
           world.getBlock(pos).is(Blocks::TURTLE_EGG) &&
           world.getBlock(pos.offset(0, 1, 0)).isAir() &&
           world.getBlock(pos.offset(0, 2, 0)).isAir();
  }

  bool findNearestBlock(World &world) {
    const Pos origin = mob_.blockPosition();
    // Preserve vanilla's alternating Y, square-ring and X/Z visitation order.
    // Range is exclusive horizontally (0..23), inclusive vertically (0..3).
    for (int y = 0; y <= 3; y = y > 0 ? -y : 1 - y)
      for (int r = 0; r < 24; ++r)
        for (int x = 0; x <= r; x = x > 0 ? -x : 1 - x)
          for (int z = x < r && x > -r ? r : 0; z <= r;
               z = z > 0 ? -z : 1 - z) {
            const Pos pos = origin.offset(x, y - 1, z);
            if (mob_.isWithinHome(pos) && isValidTarget(world, pos)) {
              blockPos_ = pos;
              return true;
            }
          }
    return false;
  }

  void moveToBlock(World &world) {
    // No direct MoveControl fallback when pathfinding fails in vanilla.
    mob_.navigation().moveTo(world, blockPos_.x + 0.5, blockPos_.y + 1.0,
                             blockPos_.z + 0.5, 1.0);
  }

  static std::optional<Pos> getPosWithBlock(World &world, Pos pos) {
    const std::array candidates{pos, pos.offset(0, -1, 0),
                                pos.offset(-1, 0, 0), pos.offset(1, 0, 0),
                                pos.offset(0, 0, -1), pos.offset(0, 0, 1),
                                pos.offset(0, -2, 0)};
    for (Pos candidate : candidates)
      if (world.getBlock(candidate).is(Blocks::TURTLE_EGG))
        return candidate;
    return std::nullopt;
  }

  PathfinderMob &mob_;
  Pos blockPos_{};
  int nextStartTick_ = 0;
  int tryTicks_ = 0;
  int maxStayTicks_ = 0;
  int ticksSinceReachedGoal_ = 0;
};

} // namespace tuff
