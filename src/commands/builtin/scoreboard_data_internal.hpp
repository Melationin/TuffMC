#pragma once
#include "tuff/commands/command.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace tuff {
class Entity;
class ServerPlayer;
class World;
} // namespace tuff

namespace tuff::command::sb_detail {

World *resolveWorld(const Context &ctx, const Source &src) noexcept;
Scoreboard *resolveScoreboard(const Context &ctx, const Source &src) noexcept;
BossBarManager *resolveBossBarManager(const Context &ctx, const Source &src);
std::vector<ServerPlayer *>
collectOnlineBossBarPlayers(const Context &ctx, const Source &src,
                            const CustomBossBar &bar);
std::string normalizeResourceId(std::string_view id);
World *findEntityWorld(const Context &ctx, const Source &src,
                       const Entity *target);
std::string componentToPlainText(const nbt::Tag &tag);


inline int wrapInt32Add(int a, int b) noexcept {
  return static_cast<int>(static_cast<std::int64_t>(a) +
                          static_cast<std::int64_t>(b));
}

inline int wrapInt32Sub(int a, int b) noexcept {
  return static_cast<int>(static_cast<std::int64_t>(a) -
                          static_cast<std::int64_t>(b));
}

inline int wrapInt32Mul(int a, int b) noexcept {
  return static_cast<int>(static_cast<std::int64_t>(a) *
                          static_cast<std::int64_t>(b));
}

inline int floorDivInt(int a, int b) noexcept {
  if (b == 0)
    return a;
  const std::int64_t q = static_cast<std::int64_t>(a) / b;
  const std::int64_t r = static_cast<std::int64_t>(a) % b;
  return static_cast<int>((r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q);
}

inline int floorModInt(int a, int b) noexcept {
  if (b == 0)
    return a;
  return static_cast<int>(static_cast<std::int64_t>(a) -
                          static_cast<std::int64_t>(floorDivInt(a, b)) * b);
}

} // namespace tuff::command::sb_detail
