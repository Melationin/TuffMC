#pragma once
// 铁轨方块系统：提供 `RailShape` 形状辅助查询、矿车沿轨寻路出口计算，
// 以及普通/动力/探测/激活铁轨的放置、信号与交互回调。
#include "tuff/simulation/rail_core.hpp"
#include "tuff/world/level/world.hpp"
#include <string>

namespace tuff {
// 对应原版 `BaseRailBlock` / `PoweredRailBlock` / `DetectorRailBlock` / `RailBlock` 回调：
// 分别负责铁轨放置连接、邻接红石/方块变化、移除后邻居刷新与探测铁轨计划刻。
void railOnPlace(World &world, Pos pos, const BlockState &state,
                 const BlockState &oldState, bool movedByPiston);
void railNeighborChanged(World &world, Pos pos, const BlockState &state,
                         const BlockRef &sourceBlock,
                         bool movedByPiston = false);
void railAffectNeighborsAfterRemoval(World &world, Pos pos,
                                     const BlockState &state,
                                     bool movedByPiston);
void railScheduledTick(World &world, Pos pos, const BlockState &state,
                       Random &random);
// 检查当前位置下方方块是否满足铁轨的 `SupportType::Rigid` 刚性支撑要求。
bool railCanSurvive(World &world, Pos pos, const BlockState &state);
// 根据玩家水平朝向与周围已有铁轨计算放置时的初始连接形状。
BlockState railPlacementState(World &world, Pos pos, Direction horizontalFacing);
// 矿车等实体进入铁轨格时的触发回调（用于激活探测铁轨）。
void railEntityInside(World &world, Pos pos, const BlockState &state,
                      Entity &entity);
} // namespace tuff
