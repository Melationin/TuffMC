#pragma once
// 独立火焰方块模拟模板核心（零 World / Entity / Portal / GameEvent / tuff_core 依赖）：
// 精确复刻 MC Java 26.1 `BaseFireBlock`、`FireBlock` 与 `SoulFireBlock` 的可燃性查表、
// 放置朝向计算、存活判定、随机衰减与蔓延烧毁/引燃 TNT 逻辑。
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace tuff::fire_sim {

struct FireOdds {
  int ignite = 0;
  int burn = 0;
};

FireOdds fireFlammability(const BlockState &state);
std::span<const Block *const> allFlammableBlocks() noexcept;

inline bool fireCanBurn(const BlockState &state) {
  return tuff::fire_sim::fireFlammability(state).ignite > 0;
}

template <class W> struct FireWorldTraits {
  static bool doFireTick(const W &w) noexcept {
    if constexpr (requires { w.rules.doFireTick; }) {
      return w.rules.doFireTick;
    } else {
      return true;
    }
  }

  static bool tntExplodes(const W &w) noexcept {
    if constexpr (requires { w.rules.tntExplodes; }) {
      return w.rules.tntExplodes;
    } else {
      return true;
    }
  }

  static bool isRaining(const W &w) noexcept {
    if constexpr (requires { w.isRaining(); }) {
      return w.isRaining();
    } else {
      return false;
    }
  }

  static bool isRainingAt(const W &w, Pos pos) noexcept {
    if constexpr (requires { w.isRainingAt(pos); }) {
      return w.isRainingAt(pos);
    } else {
      return false;
    }
  }

  static bool infiniburn(const W &w, const BlockState &state) noexcept {
    if constexpr (requires { w.hasTag(state, BlockTag::InfiniburnOverworld); }) {
      if (w.hasTag(state, BlockTag::InfiniburnOverworld))
        return true;
    }
    return state.is(Blocks::NETHERRACK) || state.is(Blocks::MAGMA_BLOCK);
  }

  static bool hasSoulFireBase(const W &w, const BlockState &state) noexcept {
    if constexpr (requires { w.hasBlockTag(state, "minecraft:soul_fire_base_blocks"); }) {
      if (const auto r = w.hasBlockTag(state, "minecraft:soul_fire_base_blocks"))
        return *r;
    }
    if constexpr (requires { w.hasTag(state, BlockTag::SoulFireBaseBlocks); }) {
      if (w.hasTag(state, BlockTag::SoulFireBaseBlocks))
        return true;
    }
    return state.is(Blocks::SOUL_SAND) || state.is(Blocks::SOUL_SOIL);
  }

  static int difficultyId(const W &w) noexcept {
    if constexpr (requires { w.difficultyId(); }) {
      return w.difficultyId();
    } else {
      return 1;
    }
  }

  static bool isHumidBiome(const W &w, Pos pos) noexcept {
    if constexpr (requires { w.isHumidBiome(pos); }) {
      return w.isHumidBiome(pos);
    } else {
      return false;
    }
  }

  static bool anyPlayerCloseEnough(const W &, Pos) noexcept { return true; }

  static bool tryIgniteNetherPortal(W &, Pos) noexcept { return false; }

  static void spawnPrimedTnt(W &w, Pos pos) {
    if constexpr (requires { w.spawnPrimedTntOnly(pos); }) {
      w.spawnPrimedTntOnly(pos, 80);
    } else if constexpr (requires { w.primeTntBlock(pos); }) {
      w.primeTntBlock(pos);
    }
  }

  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static void playSound(W &, std::string_view, Pos, float, float) noexcept {}

  static void gameEventPrimeFuse(W &, Pos) noexcept {}
};

namespace detail {

inline constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

inline std::string_view facePropertyName(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  case Direction::Up:
    return "up";
  default:
    return {};
  }
}

inline int parseIntProp(const BlockState &state, std::string_view key,
                        int fallback) noexcept {
  const std::string_view view = state.getView(key);
  if (view.empty())
    return fallback;
  int out = 0;
  for (char c : view) {
    if (c < '0' || c > '9')
      return fallback;
    out = out * 10 + (c - '0');
  }
  return out;
}

inline int parseFireAge(const BlockState &state) noexcept {
  return std::clamp(parseIntProp(state, "age", 0), 0, 15);
}

template <class W> inline bool fireIsValidLocation(W &world, Pos p) {
  for (Direction d : kAllDirections) {
    if (tuff::fire_sim::fireFlammability(world.getBlock(p.relative(d))).ignite > 0)
      return true;
  }
  return false;
}

template <class W> inline bool fireIsNearRain(const W &world, Pos pos) {
  return FireWorldTraits<W>::isRainingAt(world, pos) ||
         FireWorldTraits<W>::isRainingAt(world, pos.relative(Direction::West)) ||
         FireWorldTraits<W>::isRainingAt(world, pos.relative(Direction::East)) ||
         FireWorldTraits<W>::isRainingAt(world, pos.relative(Direction::North)) ||
         FireWorldTraits<W>::isRainingAt(world, pos.relative(Direction::South));
}

template <class W> inline int fireIgniteOddsAt(const W &world, Pos pos) {
  if (!world.getBlock(pos).isAir())
    return 0;
  int odds = 0;
  for (Direction d : kAllDirections) {
    odds = std::max(
        tuff::fire_sim::fireFlammability(world.getBlock(pos.relative(d))).ignite,
        odds);
  }
  return odds;
}

} // namespace detail

template <class W> inline bool fireCanSurviveT(W &world, Pos p) {
  const Pos below = p.relative(Direction::Down);
  const BlockState belowState = world.getBlock(below);
  if (FireWorldTraits<W>::faceSturdy(world, below, belowState, Direction::Up,
                                     SupportType::Full)) {
    return true;
  }
  return detail::fireIsValidLocation(world, p);
}

template <class W> inline bool soulFireCanSurviveT(W &world, Pos p) {
  const BlockState belowState = world.getBlock(p.relative(Direction::Down));
  return FireWorldTraits<W>::hasSoulFireBase(world, belowState);
}

template <class W, class FaceSturdyFn>
inline BlockState fireGetStateForPlacementT(W &world, Pos pos,
                                            FaceSturdyFn &&faceSturdyFn) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  if (!tuff::fire_sim::fireCanBurn(belowState) &&
      !faceSturdyFn(world, belowPos, belowState, Direction::Up)) {
    BlockState result = Blocks::FIRE.defaultState();
    for (Direction dir : detail::kAllDirections) {
      const std::string_view prop = detail::facePropertyName(dir);
      if (!prop.empty()) {
        const bool burn =
            tuff::fire_sim::fireCanBurn(world.getBlock(pos.relative(dir)));
        result = result.with(prop, burn ? "true" : "false");
      }
    }
    return result;
  }
  return Blocks::FIRE.defaultState();
}

template <class W> inline BlockState firePlacementStateT(W &world, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  if (FireWorldTraits<W>::hasSoulFireBase(world, belowState))
    return Blocks::SOUL_FIRE.defaultState();
  return fireGetStateForPlacementT(
      world, pos, [](W &w, Pos p, const BlockState &s, Direction d) {
        return FireWorldTraits<W>::faceSturdy(w, p, s, d, SupportType::Full);
      });
}

template <class W>
inline BlockState fireStateWithAgeT(W &world, Pos pos, int age) {
  BlockState placed = firePlacementStateT(world, pos);
  if (placed.is(Blocks::FIRE)) {
    const int clamped = std::clamp(age, 0, 15);
    return placed.with("age", std::to_string(clamped));
  }
  return placed;
}

template <class W>
inline void fireCheckBurnOutT(W &world, Pos pos, int chance, int age) {
  const int odds = tuff::fire_sim::fireFlammability(world.getBlock(pos)).burn;
  if (chance > 0 && world.random.nextInt(chance) < odds) {
    const BlockState oldState = world.getBlock(pos);
    if (world.random.nextInt(age + 10) < 5 &&
        !FireWorldTraits<W>::isRainingAt(world, pos)) {
      const int newAge = std::min(age + world.random.nextInt(5) / 4, 15);
      world.setBlock(pos, fireStateWithAgeT(world, pos, newAge), 3);
    } else {
      world.removeBlock(pos, false);
    }
    if (oldState.is(Blocks::TNT) && FireWorldTraits<W>::tntExplodes(world)) {
      FireWorldTraits<W>::spawnPrimedTnt(world, pos);
      FireWorldTraits<W>::playSound(world, "minecraft:entity.tnt.primed", pos,
                                    1.0f, 1.0f);
      FireWorldTraits<W>::gameEventPrimeFuse(world, pos);
    }
  }
}

template <class W>
inline void fireOnPlaceT(W &world, Pos p, const BlockState &state,
                         const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state)) {
    if (FireWorldTraits<W>::tryIgniteNetherPortal(world, p))
      return;
    const bool survives = state.is(Blocks::SOUL_FIRE)
                              ? soulFireCanSurviveT(world, p)
                              : fireCanSurviveT(world, p);
    if (!survives)
      world.removeBlock(p, false);
  }
  if (state.is(Blocks::FIRE)) {
    world.scheduleTick(p, state.block(), 30 + world.random.nextInt(10));
  }
}

template <class W>
inline BlockState fireUpdateShapeT(W &world, Pos p, const BlockState &state,
                                   Direction, Pos, const BlockState &) {
  return fireCanSurviveT(world, p)
             ? fireStateWithAgeT(world, p, detail::parseFireAge(state))
             : airState();
}

template <class W>
inline void fireTickT(W &world, Pos pos, const BlockState &initialState) {
  world.scheduleTick(pos, initialState.block(), 30 + world.random.nextInt(10));
  if (!FireWorldTraits<W>::doFireTick(world) ||
      !FireWorldTraits<W>::anyPlayerCloseEnough(world, pos)) {
    return;
  }
  if (!fireCanSurviveT(world, pos))
    world.removeBlock(pos, false);

  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const bool infiniBurn = FireWorldTraits<W>::infiniburn(world, belowState);
  const int age = detail::parseFireAge(initialState);
  if (!infiniBurn && FireWorldTraits<W>::isRaining(world) &&
      detail::fireIsNearRain(world, pos) &&
      world.random.nextFloat() < 0.2f + static_cast<float>(age) * 0.03f) {
    world.removeBlock(pos, false);
    return;
  }

  const int newAge = std::min(15, age + world.random.nextInt(3) / 2);
  if (age != newAge) {
    world.setBlock(pos, initialState.with("age", std::to_string(newAge)), 260);
  }

  if (!infiniBurn) {
    if (!detail::fireIsValidLocation(world, pos)) {
      const Pos below = pos.relative(Direction::Down);
      if (!FireWorldTraits<W>::faceSturdy(world, below, world.getBlock(below),
                                          Direction::Up, SupportType::Full) ||
          age > 3) {
        world.removeBlock(pos, false);
      }
      return;
    }
    if (age == 15 && world.random.nextInt(4) == 0 &&
        tuff::fire_sim::fireFlammability(
            world.getBlock(pos.relative(Direction::Down)))
                .ignite <= 0) {
      world.removeBlock(pos, false);
      return;
    }
  }

  const bool increasedBurnout = FireWorldTraits<W>::isHumidBiome(world, pos);
  const int extra = increasedBurnout ? -50 : 0;
  fireCheckBurnOutT(world, pos.relative(Direction::East), 300 + extra, age);
  fireCheckBurnOutT(world, pos.relative(Direction::West), 300 + extra, age);
  fireCheckBurnOutT(world, pos.relative(Direction::Down), 250 + extra, age);
  fireCheckBurnOutT(world, pos.relative(Direction::Up), 250 + extra, age);
  fireCheckBurnOutT(world, pos.relative(Direction::North), 300 + extra, age);
  fireCheckBurnOutT(world, pos.relative(Direction::South), 300 + extra, age);

  const int diffId = FireWorldTraits<W>::difficultyId(world);
  const bool raining = FireWorldTraits<W>::isRaining(world);
  for (int xx = -1; xx <= 1; ++xx) {
    for (int zz = -1; zz <= 1; ++zz) {
      for (int yy = -1; yy <= 4; ++yy) {
        if (xx == 0 && yy == 0 && zz == 0)
          continue;
        int rate = 100;
        if (yy > 1)
          rate += (yy - 1) * 100;
        const Pos testPos{pos.x + xx, pos.y + yy, pos.z + zz};
        const int igniteOdds = detail::fireIgniteOddsAt(world, testPos);
        if (igniteOdds > 0) {
          int odds = (igniteOdds + 40 + diffId * 7) / (age + 30);
          if (increasedBurnout)
            odds /= 2;
          if (odds > 0 && world.random.nextInt(rate) <= odds &&
              (!raining || !detail::fireIsNearRain(world, testPos))) {
            const int spreadAge =
                std::min(15, age + world.random.nextInt(5) / 4);
            world.setBlock(testPos, fireStateWithAgeT(world, testPos, spreadAge),
                           3);
          }
        }
      }
    }
  }
}

template <class W>
inline BlockState soulFireUpdateShapeT(W &world, Pos p, const BlockState &state,
                                       Direction, Pos, const BlockState &) {
  return soulFireCanSurviveT(world, p) ? state : airState();
}

} // namespace tuff::fire_sim
