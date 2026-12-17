#pragma once
// 族级旋转/镜像覆写的注册钩子与纯函数实现声明（对应 26.1 中 StairBlock / DoorBlock /
// CrossCollisionBlock 等类的 rotate/mirror 覆写）。
//
// 纯函数实现位于 tuff_simulation（src/world/block/block_transform_overrides.cpp），
// `bindBlockTransformOverrides` 注册包装位于 tuff_core（src/world/block/block_behaviours.cpp）。

#include "tuff/world/block/property.hpp"

namespace tuff {

class Block;
class BlockState;

namespace detail {
BlockState stairsRotate(const BlockState &state, Rotation rotation);
BlockState stairsMirror(const BlockState &state, Mirror mirror);
BlockState doorRotate(const BlockState &state, Rotation rotation);
BlockState doorMirror(const BlockState &state, Mirror mirror);
BlockState horizontalRotate(const BlockState &state, Rotation rotation);
BlockState horizontalMirror(const BlockState &state, Mirror mirror);
BlockState crossCollisionRotate(const BlockState &state, Rotation rotation);
BlockState crossCollisionMirror(const BlockState &state, Mirror mirror);
void bindBlockTransformOverrides(Block &block);
} // namespace detail

} // namespace tuff
