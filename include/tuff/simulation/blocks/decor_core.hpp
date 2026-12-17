#pragma once
// 独立装饰与家居方块模拟模板核心（零 World / Entity / Fluid / tuff_core 依赖）：
// 覆盖 `Candle`、`Cake`、`CandleCake`、`Banner`、`WallBanner`、`ConcretePowder`、
// `Skull`、`Lantern`、`Torch`、`WallTorch` 与 `Ladder` 的 26.1 模拟与存活判定。
#include "tuff/simulation/blocks/building_core.hpp"
#include "tuff/simulation/blocks/common.hpp"

#include <array>
#include <cstdint>

namespace tuff::building_sim {

template <class W>
inline bool canSupportCenterT(W &world, Pos supportPos, Direction face) {
  const BlockState support = world.getBlock(supportPos);
  return !BuildingWorldTraits<W>::hasTag(world, support,
                                         BlockTag::UnstableBottomCenter) &&
         BuildingWorldTraits<W>::faceSturdy(world, supportPos, support, face,
                                            SupportType::Center);
}

// ---- Candle, Cake, CandleCake ----
template <class W>
inline bool candleCanSurviveT(W &world, Pos pos, const BlockState &) {
  return canSupportCenterT(world, pos.relative(Direction::Down), Direction::Up);
}

template <class W>
inline BlockState candleUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                     Direction, Pos, const BlockState &) {
  if (waterloggedOf(state))
    BuildingWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

template <class W>
inline bool cakeCanSurviveT(W &world, Pos pos, const BlockState &) {
  return blocksMotion(world.getBlock(pos.relative(Direction::Down)));
}

template <class W>
inline BlockState cakeUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                   Direction dir, Pos, const BlockState &) {
  if (dir == Direction::Down && !cakeCanSurviveT(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

template <class W>
inline bool candleCakeCanSurviveT(W &world, Pos pos, const BlockState &) {
  return blocksMotion(world.getBlock(pos.relative(Direction::Down)));
}

template <class W>
inline BlockState candleCakeUpdateShapeT(W &world, Pos pos,
                                         const BlockState &state, Direction dir,
                                         Pos, const BlockState &) {
  if (dir == Direction::Down && !candleCakeCanSurviveT(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

// ---- BannerBlock & WallBannerBlock ----
template <class W>
inline bool bannerCanSurviveT(W &world, Pos pos, const BlockState &) {
  return blocksMotion(world.getBlock(pos.relative(Direction::Down)));
}

template <class W>
inline BlockState bannerUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                     Direction dir, Pos, const BlockState &) {
  if (dir == Direction::Down && !bannerCanSurviveT(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

template <class W>
inline bool wallBannerCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Direction facing = dirOf(state, Direction::North);
  return blocksMotion(world.getBlock(pos.relative(opposite(facing))));
}

template <class W>
inline BlockState wallBannerUpdateShapeT(W &world, Pos pos,
                                         const BlockState &state, Direction dir,
                                         Pos, const BlockState &) {
  const Direction facing = dirOf(state, Direction::North);
  if (dir == opposite(facing) && !wallBannerCanSurviveT(world, pos, state)) {
    return Blocks::AIR.defaultState();
  }
  return state;
}

// ---- ConcretePowderBlock ----
struct ConcretePowderPair {
  const Block *powder = nullptr;
  const Block *concrete = nullptr;
};

inline constexpr std::array<ConcretePowderPair, 16> kConcretePowderPairs = {{
    {&Blocks::WHITE_CONCRETE_POWDER, &Blocks::WHITE_CONCRETE},
    {&Blocks::ORANGE_CONCRETE_POWDER, &Blocks::ORANGE_CONCRETE},
    {&Blocks::MAGENTA_CONCRETE_POWDER, &Blocks::MAGENTA_CONCRETE},
    {&Blocks::LIGHT_BLUE_CONCRETE_POWDER, &Blocks::LIGHT_BLUE_CONCRETE},
    {&Blocks::YELLOW_CONCRETE_POWDER, &Blocks::YELLOW_CONCRETE},
    {&Blocks::LIME_CONCRETE_POWDER, &Blocks::LIME_CONCRETE},
    {&Blocks::PINK_CONCRETE_POWDER, &Blocks::PINK_CONCRETE},
    {&Blocks::GRAY_CONCRETE_POWDER, &Blocks::GRAY_CONCRETE},
    {&Blocks::LIGHT_GRAY_CONCRETE_POWDER, &Blocks::LIGHT_GRAY_CONCRETE},
    {&Blocks::CYAN_CONCRETE_POWDER, &Blocks::CYAN_CONCRETE},
    {&Blocks::PURPLE_CONCRETE_POWDER, &Blocks::PURPLE_CONCRETE},
    {&Blocks::BLUE_CONCRETE_POWDER, &Blocks::BLUE_CONCRETE},
    {&Blocks::BROWN_CONCRETE_POWDER, &Blocks::BROWN_CONCRETE},
    {&Blocks::GREEN_CONCRETE_POWDER, &Blocks::GREEN_CONCRETE},
    {&Blocks::RED_CONCRETE_POWDER, &Blocks::RED_CONCRETE},
    {&Blocks::BLACK_CONCRETE_POWDER, &Blocks::BLACK_CONCRETE},
}};

inline const Block *findConcreteForPowder(const Block &powder) noexcept {
  for (const auto &entry : kConcretePowderPairs) {
    if (entry.powder == &powder)
      return entry.concrete;
  }
  return nullptr;
}

template <class W>
inline bool concretePowderTouchesWaterT(W &world, Pos pos) {
  Pos testPos = pos;
  for (Direction direction : kJavaDirectionValues) {
    BlockState blockState = world.getBlock(testPos);
    if (direction != Direction::Down ||
        BuildingWorldTraits<W>::isWaterAt(world, testPos, blockState)) {
      testPos = pos.relative(direction);
      blockState = world.getBlock(testPos);
      if (BuildingWorldTraits<W>::isWaterAt(world, testPos, blockState) &&
          !BuildingWorldTraits<W>::faceSturdy(world, testPos, blockState,
                                              opposite(direction))) {
        return true;
      }
    }
  }
  return false;
}

template <class W>
inline BlockState concretePowderUpdateShapeT(W &world, Pos pos,
                                             const BlockState &state,
                                             Direction dir, Pos neighborPos,
                                             const BlockState &neighborState) {
  if (concretePowderTouchesWaterT(world, pos)) {
    if (const Block *concrete = findConcreteForPowder(state.block()))
      return concrete->defaultState();
  }
  return fallingBlockUpdateShapeT(world, pos, state, dir, neighborPos,
                                  neighborState);
}

// ---- SkullBlock & WallSkullBlock ----
template <class W>
inline void skullNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                  const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    world.setBlock(pos,
                   state.with(PropertyKind::Powered,
                              signal ? std::uint8_t{1} : std::uint8_t{0}),
                   2);
  }
}

// ---- LanternBlock & WeatheringLanternBlock ----
template <class W>
inline bool lanternCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Direction attachDir = (state.getView("hanging", "false") == "true")
                                  ? Direction::Up
                                  : Direction::Down;
  return canSupportCenterT(world, pos.relative(attachDir), opposite(attachDir));
}

template <class W>
inline BlockState lanternUpdateShapeT(W &world, Pos pos,
                                      const BlockState &state, Direction dir,
                                      Pos, const BlockState &) {
  if (waterloggedOf(state))
    BuildingWorldTraits<W>::scheduleWaterTick(world, pos);
  const Direction attachDir = (state.getView("hanging", "false") == "true")
                                  ? Direction::Up
                                  : Direction::Down;
  if (dir == attachDir && !lanternCanSurviveT(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

// ---- TorchBlock & WallTorchBlock ----
template <class W>
inline bool torchCanSurviveT(W &world, Pos pos, const BlockState &) {
  return canSupportCenterT(world, pos.relative(Direction::Down), Direction::Up);
}

template <class W>
inline BlockState torchUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                    Direction dir, Pos, const BlockState &) {
  if (dir == Direction::Down && !torchCanSurviveT(world, pos, state))
    return Blocks::AIR.defaultState();
  return state;
}

template <class W>
inline bool wallTorchCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Direction facing = dirOf(state, Direction::North);
  const Pos supportPos = pos.relative(opposite(facing));
  return BuildingWorldTraits<W>::faceSturdy(world, supportPos,
                                            world.getBlock(supportPos), facing);
}

template <class W>
inline BlockState wallTorchUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state, Direction dir,
                                        Pos, const BlockState &) {
  const Direction facing = dirOf(state, Direction::North);
  if (dir == opposite(facing) && !wallTorchCanSurviveT(world, pos, state)) {
    return Blocks::AIR.defaultState();
  }
  return state;
}

// ---- LadderBlock ----
template <class W>
inline bool ladderCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Direction facing = dirOf(state, Direction::North);
  const Pos supportPos = pos.relative(opposite(facing));
  return BuildingWorldTraits<W>::faceSturdy(world, supportPos,
                                            world.getBlock(supportPos), facing);
}

template <class W>
inline BlockState ladderUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                     Direction dir, Pos, const BlockState &) {
  const Direction facing = dirOf(state, Direction::North);
  if (dir == opposite(facing) && !ladderCanSurviveT(world, pos, state)) {
    return Blocks::AIR.defaultState();
  }
  if (waterloggedOf(state))
    BuildingWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

} // namespace tuff::building_sim
