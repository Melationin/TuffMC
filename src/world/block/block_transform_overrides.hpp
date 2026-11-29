#pragma once
// 族级旋转/镜像覆写的注册钩子（对应 26.1 中 StairBlock / DoorBlock /
// CrossCollisionBlock 等类的 rotate/mirror 覆写）。
//
// 由 bindBlockBehaviours 在登记默认通用变换之后调用，使族级覆写覆盖默认槽位；
// 这样默认槽位可以放心表达“通用属性变换”，而族级特例集中在
// src/world/block/block_transform_overrides.cpp 一处。

namespace redstone {

class Block;

namespace detail {
void bindBlockTransformOverrides(Block &block);
} // namespace detail

} // namespace redstone
