#pragma once
// 方块状态几何变换接口：对应 26.1 `BlockBehaviour.rotate` / `mirror` 以及
// `BlockState.rotate(Rotation)` / `BlockState.mirror(Mirror)`。
//
// 原版有 66 个方块类覆写 `rotate`、60 个覆写 `mirror`；本引擎在 `BlockBehaviours`
// 中提供同名函数指针槽，默认槽位指向本文件的通用属性变换
// （`blockTransformRotate` / `blockTransformMirror`），
// 结构与 Jigsaw 生成期的批量模板变换则复用同一份纯函数实现，
// 保证「世界内旋转方块」与「结构模板旋转」对同一状态给出一致结果。
#include <cstdint>

#include "tuff/world/block/property.hpp"

namespace tuff {

class BlockState;
enum class Direction;
enum class Rotation;

// ---------------------------------------------------------------------------
// 方向与索引旋转基元（对应 `Rotation.rotate(Direction)` / `Mirror.mirror(Direction)`
// / `Mirror.getRotation` / `Mirror.mirror(int rotation, int steps)`）。
// ---------------------------------------------------------------------------
Direction rotateDirection(Direction d, Rotation rotation) noexcept;
Direction mirrorDirection(Direction d, Mirror mirror) noexcept;
// 对应 `Mirror.getRotation(Direction)`：仅当镜像轴与该朝向所在轴一致时返回 180° 旋转。
Rotation mirrorRotationOf(Direction facing, Mirror mirror) noexcept;
// 对应 `Mirror.mirror(int rotation, int steps)`：用于 `rotation` / `ROTATION_16` 索引属性。
int mirrorIndexedRotation(int rotation, int steps, Mirror mirror) noexcept;
// 对应 `Rotation.rotate(int rotation, int steps)`：用于 `rotation` / `ROTATION_16` 索引属性。
int rotateIndexedRotation(int rotationIndex, int steps,
                            Rotation rotation) noexcept;

// ---------------------------------------------------------------------------
// 通用属性变换：`BlockBehaviour` 的默认实现返回状态本身，而本引擎保留了一份
// 覆盖原版最常见覆写形态的通用实现（facing / axis / orientation / rotation /
// 四向布尔连接 / rail shape）。它同时是 Jigsaw 结构模板变换的唯一实现，
// 因此这里的语义必须与 `jigsaw.cpp` 历史行为严格一致。
// ---------------------------------------------------------------------------
BlockState blockTransformRotate(const BlockState &state, Rotation rotation);
BlockState blockTransformMirror(const BlockState &state, Mirror mirror);
// 对应 `StructureTemplate` 的 `mirror` 后 `rotate` 组合变换顺序。
BlockState blockTransformApply(const BlockState &state, Mirror mirror,
                               Rotation rotation);
// 对应 `RotatedPillarBlock.rotatePillar`；传入状态必须拥有 `axis` 属性。
BlockState rotatePillar(BlockState state, Rotation rotation);

} // namespace tuff
