// 方块旋转/镜像的族级覆写：逐条对照 26.1 的 rotate/mirror 覆写实现。
//
// 默认槽位（blockTransformRotate / blockTransformMirror）覆盖了原版最常见的
// 通用形态（facing / axis / orientation / rotation / 四向布尔连接 / rail shape），
// 但楼梯、门与十字碰撞方块的 mirror 在原版里有非对称的特例分支，必须逐族复刻，
// 不能靠通用推断。
#include "world/block/block_transform_overrides.hpp"

#include "world/level/internal.hpp"
#include "tuff/world/block/block_transform.hpp"

#include <string>
#include <string_view>

namespace tuff {
namespace detail {
BlockState blockTransformRotateGeneric(const BlockState &input,
                                       Rotation rotation);
BlockState blockTransformMirrorGeneric(const BlockState &input, Mirror mirror);
} // namespace detail
namespace {

void setShape(BlockState &state, std::string_view shape) {
  const Property *prop = state.block().stateDefinition().find("shape");
  if (!prop)
    return;
  std::uint32_t index = 0;
  if (!prop->indexOf(shape, index))
    return;
  state = state.with(std::string_view("shape"), shape);
}

void setHinge(BlockState &state, std::string_view hinge) {
  const Property *prop = state.block().stateDefinition().find("hinge");
  if (!prop)
    return;
  std::uint32_t index = 0;
  if (!prop->indexOf(hinge, index))
    return;
  state = state.with(std::string_view("hinge"), hinge);
}

// 对应 StairBlock.rotate：只旋转 FACING。
BlockState stairsRotate(const BlockState &state, Rotation rotation) {
  const Direction f = directionOf(state, Direction::North);
  const Direction next = rotateDirection(f, rotation);
  return state.with(std::string_view("facing"), directionName(next));
}

// 对应 StairBlock.mirror（StairBlock.java:170-208）：
//   LEFT_RIGHT + FACING 在 Z 轴：转 180，并按 OUTER_LEFT<->OUTER_RIGHT、
//                                INNER_LEFT<->INNER_RIGHT 交换 SHAPE。
//   FRONT_BACK + FACING 在 X 轴：转 180，SHAPE 只交换 OUTER_*，
//                                INNER_* 与 STRAIGHT 保持不变（原版的非对称点）。
//   其它情况落到 super.mirror，即通用 facing 镜像。
BlockState stairsMirror(const BlockState &state, Mirror mirror) {
  const Direction facing = directionOf(state, Direction::North);
  const std::string_view shape = state.getView("shape", "straight");
  const bool facingZ =
      facing == Direction::North || facing == Direction::South;
  const bool facingX = facing == Direction::East || facing == Direction::West;
  if (mirror == Mirror::LeftRight && facingZ) {
    BlockState next = stairsRotate(state, Rotation::Clockwise180);
    if (shape == "outer_left")
      setShape(next, "outer_right");
    else if (shape == "inner_right")
      setShape(next, "inner_left");
    else if (shape == "inner_left")
      setShape(next, "inner_right");
    else if (shape == "outer_right")
      setShape(next, "outer_left");
    return next;
  }
  if (mirror == Mirror::FrontBack && facingX) {
    BlockState next = stairsRotate(state, Rotation::Clockwise180);
    if (shape == "outer_left")
      setShape(next, "outer_right");
    else if (shape == "outer_right")
      setShape(next, "outer_left");
    // STRAIGHT / INNER_LEFT / INNER_RIGHT 保持不变。
    return next;
  }
  return detail::blockTransformMirrorGeneric(state, mirror);
}

// 对应 DoorBlock.rotate：只旋转 FACING。
BlockState doorRotate(const BlockState &state, Rotation rotation) {
  const Direction f = directionOf(state, Direction::North);
  const Direction next = rotateDirection(f, rotation);
  return state.with(std::string_view("facing"), directionName(next));
}

// 对应 DoorBlock.mirror：mirror == NONE ? state :
//   state.rotate(mirror.getRotation(FACING)).cycle(HINGE)。
BlockState doorMirror(const BlockState &state, Mirror mirror) {
  if (mirror == Mirror::None)
    return state;
  const Direction facing = directionOf(state, Direction::North);
  auto next = doorRotate(state, mirrorRotationOf(facing, mirror));
  const std::string_view hinge = next.getView("hinge", "left");
  setHinge(next, hinge == "left" ? "right" : "left");
  return next;
}

// TrapDoorBlock / FenceGateBlock 继承 HorizontalDirectionalBlock 的 rotate/mirror，
// 与通用实现一致；这里显式登记以固定“族级覆写先于通用层”的顺序，
// 并避免将来通用层改动时静默改变这两族的行为。
BlockState horizontalRotate(const BlockState &state, Rotation rotation) {
  const Direction f = directionOf(state, Direction::North);
  const Direction next = rotateDirection(f, rotation);
  return state.with(std::string_view("facing"), directionName(next));
}

BlockState horizontalMirror(const BlockState &state, Mirror mirror) {
  const Direction facing = directionOf(state, Direction::North);
  return horizontalRotate(state, mirrorRotationOf(facing, mirror));
}

// 对应 CrossCollisionBlock.rotate/mirror（栅栏 / 墙 / 铁栏杆共用）。
BlockState crossCollisionRotate(const BlockState &state, Rotation rotation) {
  return detail::blockTransformRotateGeneric(state, rotation);
}

BlockState crossCollisionMirror(const BlockState &state, Mirror mirror) {
  if (mirror == Mirror::None)
    return state;
  return detail::blockTransformMirrorGeneric(state, mirror);
}

} // namespace

namespace detail {
void bindBlockTransformOverrides(Block &block) {
  auto &b = block.behaviours_;
  if (block.isStairs()) {
    b.rotate = &stairsRotate;
    b.mirror = &stairsMirror;
  } else if (block.isDoor()) {
    b.rotate = &doorRotate;
    b.mirror = &doorMirror;
  } else if (block.isTrapdoor() || block.isFenceGate()) {
    b.rotate = &horizontalRotate;
    b.mirror = &horizontalMirror;
  } else if (block.isFence() || block.isWall() || block.isIronBars()) {
    b.rotate = &crossCollisionRotate;
    b.mirror = &crossCollisionMirror;
  }
  // 其余方块沿用 bindBlockBehaviours 里登记的默认通用变换。
}
} // namespace detail

} // namespace tuff
