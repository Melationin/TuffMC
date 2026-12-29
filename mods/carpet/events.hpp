#pragma once
#include <tuff/core/geometry.hpp>
#include <cstdint>
#include <string_view>
namespace tuff {
class Entity;
namespace carpet::monitor {
struct Audiences {
  bool tnt{}, explosions{}, projectiles{}, fallingBlocks{}, pathfinding{};
};
inline Audiences audience;
void sampleTrajectory(const Entity &, bool falling);
void finishTrajectory(const Entity &);
void tntPrimed(const Entity &);
void tntExploded(const Entity &, std::int64_t time);
void explosion(Vec3, float, bool, int, int, std::int64_t);
void slowPath(const Entity &, Vec3, float ms, bool success);
} // namespace carpet::monitor
} // namespace tuff
