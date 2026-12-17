#include "tuff/world/block/block_transform.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"
#include "world/block/block_transform_overrides.hpp"

#include <string>
#include <string_view>

namespace tuff {

BlockState rotatePillar(BlockState state, Rotation rotation) {
  if (rotation != Rotation::Clockwise90 &&
      rotation != Rotation::Counterclockwise90)
    return state;
  const auto axis = state.getView("axis");
  if (axis == "x")
    return state.with("axis", "z");
  if (axis == "z")
    return state.with("axis", "x");
  return state;
}

namespace {

// 对应 Rotation.rotate(Direction)：Y 轴朝向不随绕 Y 旋转改变。
Direction rotateHorizontal(Direction d, Rotation rotation) noexcept {
  switch (rotation) {
  case Rotation::None:
    return d;
  case Rotation::Clockwise90:
    switch (d) {
    case Direction::North:
      return Direction::East;
    case Direction::East:
      return Direction::South;
    case Direction::South:
      return Direction::West;
    case Direction::West:
      return Direction::North;
    default:
      return d;
    }
  case Rotation::Clockwise180:
    return opposite(d);
  case Rotation::Counterclockwise90:
    switch (d) {
    case Direction::North:
      return Direction::West;
    case Direction::West:
      return Direction::South;
    case Direction::South:
      return Direction::East;
    case Direction::East:
      return Direction::North;
    default:
      return d;
    }
  }
  return d;
}

// 对应 Rotation.rotate(int rotation, int steps)。
int rotateIndexed(int rotationIndex, int steps, Rotation rotation) noexcept {
  if (steps == 0)
    return rotationIndex;
  const int value = rotationIndex % steps;
  switch (rotation) {
  case Rotation::Clockwise90:
    return (value + steps / 4) % steps;
  case Rotation::Clockwise180:
    return (value + steps / 2) % steps;
  case Rotation::Counterclockwise90:
    return (value + steps * 3 / 4) % steps;
  case Rotation::None:
    break;
  }
  return value;
}

void parseFrontAndTop(std::string_view orientation, Direction &front,
                      Direction &top) noexcept {
  const auto sep = orientation.find('_');
  if (sep == std::string_view::npos) {
    front = Direction::North;
    top = Direction::Up;
    return;
  }
  front = directionFromString(orientation.substr(0, sep));
  top = directionFromString(orientation.substr(sep + 1));
}

// 对应 `FrontAndTop.fromFrontAndTop(front, top)`：枚举名并非 "front_top" 的字面拼接，
// 而是 `FrontAndTop` 的固定 12 项枚举常量（见 `net/minecraft/core/FrontAndTop.java`）：
//   DOWN_EAST, DOWN_NORTH, DOWN_SOUTH, DOWN_WEST,
//   UP_EAST,   UP_NORTH,   UP_SOUTH,   UP_WEST,
//   WEST_UP,   EAST_UP,    NORTH_UP,   SOUTH_UP
// 只有前 8 项是 "垂直朝向 + 水平朝向"，其余 4 项是 "水平朝向 + UP"。
std::string formatFrontAndTop(Direction front, Direction top) {
  if (front == Direction::Down || front == Direction::Up) {
    if (top == Direction::Down || top == Direction::Up)
      return {}; // 非法组合（FrontAndTop 不含垂直 + 垂直）
    return std::string(directionName(front)) + "_" + std::string(directionName(top));
  }
  if (top != Direction::Up)
    return {}; // 水平 front 只允许 top = UP
  return std::string(directionName(front)) + "_up";
}

// 仅当 `formatFrontAndTop` 给出本方块 `orientation` 属性真实接受的取值时才写入；
// 否则保持原状态，避免 `BlockState::with` 抛出（原版 `FrontAndTop` 只可能产生合法枚举）。
BlockState withOrientation(const BlockState &state, Direction front,
                           Direction top) {
  const std::string next = formatFrontAndTop(front, top);
  if (next.empty())
    return state;
  const Property *prop = state.block().stateDefinition().find("orientation");
  if (!prop)
    return state;
  std::uint32_t index = 0;
  if (!prop->indexOf(next, index))
    return state;
  return state.with(std::string_view("orientation"), next);
}

// 对应 BaseRailBlock.rotate(RailShape, Rotation)（逐条对照 26.1 源码）。
std::string_view rotateRailShape(std::string_view shape,
                                 Rotation rotation) noexcept {
  if (rotation == Rotation::None)
    return shape;
  if (rotation == Rotation::Clockwise180) {
    if (shape == "ascending_east")
      return "ascending_west";
    if (shape == "ascending_west")
      return "ascending_east";
    if (shape == "ascending_north")
      return "ascending_south";
    if (shape == "ascending_south")
      return "ascending_north";
    if (shape == "north_south")
      return "north_south";
    if (shape == "east_west")
      return "east_west";
    if (shape == "south_east")
      return "north_west";
    if (shape == "south_west")
      return "north_east";
    if (shape == "north_west")
      return "south_east";
    if (shape == "north_east")
      return "south_west";
    return shape;
  }
  if (rotation == Rotation::Counterclockwise90) {
    if (shape == "ascending_east")
      return "ascending_north";
    if (shape == "ascending_west")
      return "ascending_south";
    if (shape == "ascending_north")
      return "ascending_west";
    if (shape == "ascending_south")
      return "ascending_east";
    if (shape == "north_south")
      return "east_west";
    if (shape == "east_west")
      return "north_south";
    if (shape == "south_east")
      return "north_east";
    if (shape == "south_west")
      return "south_east";
    if (shape == "north_west")
      return "south_west";
    if (shape == "north_east")
      return "north_west";
    return shape;
  }
  // Clockwise90
  if (shape == "ascending_east")
    return "ascending_south";
  if (shape == "ascending_west")
    return "ascending_north";
  if (shape == "ascending_north")
    return "ascending_east";
  if (shape == "ascending_south")
    return "ascending_west";
  if (shape == "north_south")
    return "east_west";
  if (shape == "east_west")
    return "north_south";
  if (shape == "south_east")
    return "south_west";
  if (shape == "south_west")
    return "north_west";
  if (shape == "north_west")
    return "north_east";
  if (shape == "north_east")
    return "south_east";
  return shape;
}

// 对应 BaseRailBlock.mirror(RailShape, Mirror)（逐条对照 26.1 源码）。
std::string_view mirrorRailShape(std::string_view shape,
                                 Mirror mirror) noexcept {
  if (mirror == Mirror::LeftRight) {
    if (shape == "ascending_north")
      return "ascending_south";
    if (shape == "ascending_south")
      return "ascending_north";
    if (shape == "south_east")
      return "north_east";
    if (shape == "south_west")
      return "north_west";
    if (shape == "north_west")
      return "south_west";
    if (shape == "north_east")
      return "south_east";
    return shape;
  }
  if (mirror == Mirror::FrontBack) {
    if (shape == "ascending_east")
      return "ascending_west";
    if (shape == "ascending_west")
      return "ascending_east";
    if (shape == "south_east")
      return "south_west";
    if (shape == "south_west")
      return "south_east";
    if (shape == "north_west")
      return "north_east";
    if (shape == "north_east")
      return "north_west";
    return shape;
  }
  return shape;
}

bool hasRailShapeProperty(const BlockState &state) {
  return state.is(Blocks::RAIL) || state.is(Blocks::POWERED_RAIL) ||
         state.is(Blocks::DETECTOR_RAIL) || state.is(Blocks::ACTIVATOR_RAIL);
}

} // namespace

Direction rotateDirection(Direction d, Rotation rotation) noexcept {
  if (d == Direction::Up || d == Direction::Down)
    return d;
  return rotateHorizontal(d, rotation);
}

Direction mirrorDirection(Direction d, Mirror mirror) noexcept {
  if (mirror == Mirror::FrontBack &&
      (d == Direction::East || d == Direction::West))
    return opposite(d);
  if (mirror == Mirror::LeftRight &&
      (d == Direction::North || d == Direction::South))
    return opposite(d);
  return d;
}

Rotation mirrorRotationOf(Direction facing, Mirror mirror) noexcept {
  if (mirror == Mirror::LeftRight &&
      (facing == Direction::North || facing == Direction::South))
    return Rotation::Clockwise180;
  if (mirror == Mirror::FrontBack &&
      (facing == Direction::East || facing == Direction::West))
    return Rotation::Clockwise180;
  return Rotation::None;
}

int mirrorIndexedRotation(int rotationIndex, int steps, Mirror mirror) noexcept {
  if (steps == 0 || mirror == Mirror::None)
    return rotationIndex;
  const int halfSteps = steps / 2;
  const int corrected =
      rotationIndex > halfSteps ? rotationIndex - steps : rotationIndex;
  if (mirror == Mirror::LeftRight)
    return ((halfSteps - corrected + steps) % steps + steps) % steps;
  return ((steps - corrected) % steps + steps) % steps;
}

int rotateIndexedRotation(int rotationIndex, int steps,
                          Rotation rotation) noexcept {
  return rotateIndexed(rotationIndex, steps, rotation);
}

namespace detail {

BlockState blockTransformRotateGeneric(const BlockState &input,
                                       Rotation rotation) {
  if (rotation == Rotation::None || input.isAir())
    return input;
  BlockState state = input;

  if (state.hasProperty("axis"))
    state = rotatePillar(state, rotation);
  if (state.hasProperty("facing")) {
    const Direction f = directionFromString(state.getView("facing", "north"));
    // 使用 rotateDirection：垂直朝向在绕 Y 旋转下保持不变（Rotation.rotate(Direction)）。
    state = state.with(std::string_view("facing"),
                       directionName(rotateDirection(f, rotation)));
  }
  if (state.hasProperty("orientation")) {
    Direction front = Direction::North;
    Direction top = Direction::Up;
    parseFrontAndTop(state.getView("orientation", "north_up"), front, top);
    // front 与 top 都必须走 rotateDirection：top 常常是 UP，而绕 Y 旋转不影响垂直朝向。
    state = withOrientation(state, rotateDirection(front, rotation),
                            rotateDirection(top, rotation));
  }
  if (state.hasProperty("rotation")) {
    const int index = std::stoi(std::string(state.getView("rotation", "0")));
    state = state.with(std::string_view("rotation"),
                       std::to_string(rotateIndexed(index, 16, rotation)));
  }
  if (state.hasProperty("north") && state.hasProperty("south") &&
      state.hasProperty("east") && state.hasProperty("west")) {
    const std::string n(state.getView("north"));
    const std::string e(state.getView("east"));
    const std::string s(state.getView("south"));
    const std::string w(state.getView("west"));
    if (rotation == Rotation::Clockwise90) {
      state = state.with("north", w).with("east", n).with("south", e).with(
          "west", s);
    } else if (rotation == Rotation::Clockwise180) {
      state = state.with("north", s).with("east", w).with("south", n).with(
          "west", e);
    } else {
      state = state.with("north", e).with("east", s).with("south", w).with(
          "west", n);
    }
  }
  if (hasRailShapeProperty(state) && state.hasProperty("shape")) {
    state = state.with(std::string_view("shape"),
                       rotateRailShape(state.getView("shape"), rotation));
  }
  return state;
}

BlockState blockTransformMirrorGeneric(const BlockState &input, Mirror mirror) {
  if (mirror == Mirror::None || input.isAir())
    return input;
  BlockState state = input;

  if (state.hasProperty("facing")) {
    const Direction f = directionFromString(state.getView("facing", "north"));
    const Rotation adjustment = mirrorRotationOf(f, mirror);
    if (adjustment != Rotation::None) {
      state = blockTransformRotateGeneric(state, adjustment);
      if (state.hasProperty("hinge")) {
        const std::string_view hinge = state.getView("hinge", "left");
        state = state.with(std::string_view("hinge"),
                           hinge == "left" ? "right" : "left");
      }
      if (state.hasProperty("shape")) {
        const std::string_view shape = state.getView("shape", "straight");
        if (shape == "inner_left")
          state = state.with("shape", "inner_right");
        else if (shape == "inner_right")
          state = state.with("shape", "inner_left");
        else if (shape == "outer_left")
          state = state.with("shape", "outer_right");
        else if (shape == "outer_right")
          state = state.with("shape", "outer_left");
      }
    }
  } else if (state.hasProperty("rotation")) {
    const int index = std::stoi(std::string(state.getView("rotation", "0")));
    state = state.with(
        std::string_view("rotation"),
        std::to_string(mirrorIndexedRotation(index, 16, mirror)));
  }

  if (state.hasProperty("orientation")) {
    Direction front = Direction::North;
    Direction top = Direction::Up;
    parseFrontAndTop(state.getView("orientation", "north_up"), front, top);
    state = withOrientation(state, mirrorDirection(front, mirror),
                            mirrorDirection(top, mirror));
  }

  if (state.hasProperty("north") && state.hasProperty("south") &&
      state.hasProperty("east") && state.hasProperty("west")) {
    if (mirror == Mirror::LeftRight) {
      const std::string n(state.getView("north"));
      const std::string s(state.getView("south"));
      state = state.with("north", s).with("south", n);
    } else {
      const std::string e(state.getView("east"));
      const std::string w(state.getView("west"));
      state = state.with("east", w).with("west", e);
    }
  }
  if (hasRailShapeProperty(state) && state.hasProperty("shape")) {
    state = state.with(std::string_view("shape"),
                       mirrorRailShape(state.getView("shape"), mirror));
  }
  return state;
}

} // namespace detail

BlockState blockTransformRotate(const BlockState &input, Rotation rotation) {
  if (rotation == Rotation::None || input.isAir())
    return input;
  const Block &blk = input.block();
  const auto fn = blk.behaviours().rotate;
  if (fn && fn != &blockTransformRotate)
    return fn(input, rotation);
  if (!fn) {
    if (blk.isStairs())
      return detail::stairsRotate(input, rotation);
    if (blk.isDoor())
      return detail::doorRotate(input, rotation);
    if (blk.isTrapdoor() || blk.isFenceGate())
      return detail::horizontalRotate(input, rotation);
    if (blk.isFence() || blk.isWall() || blk.isIronBars())
      return detail::crossCollisionRotate(input, rotation);
  }
  return detail::blockTransformRotateGeneric(input, rotation);
}

BlockState blockTransformMirror(const BlockState &input, Mirror mirror) {
  if (mirror == Mirror::None || input.isAir())
    return input;
  const Block &blk = input.block();
  const auto fn = blk.behaviours().mirror;
  if (fn && fn != &blockTransformMirror)
    return fn(input, mirror);
  if (!fn) {
    if (blk.isStairs())
      return detail::stairsMirror(input, mirror);
    if (blk.isDoor())
      return detail::doorMirror(input, mirror);
    if (blk.isTrapdoor() || blk.isFenceGate())
      return detail::horizontalMirror(input, mirror);
    if (blk.isFence() || blk.isWall() || blk.isIronBars())
      return detail::crossCollisionMirror(input, mirror);
  }
  return detail::blockTransformMirrorGeneric(input, mirror);
}

BlockState blockTransformApply(const BlockState &state, Mirror mirror,
                               Rotation rotation) {
  return blockTransformRotate(blockTransformMirror(state, mirror), rotation);
}

} // namespace tuff
