// Batch 1 A2 回归测试：`Block::rotate` / `Block::mirror` 公共接口。
//
// 逐条对照 26.1 源码：
//   - `StairBlock.rotate/mirror`           （楼梯 shape + half）
//   - `DoorBlock.rotate/mirror`            （facing + hinge cycle）
//   - `BaseRailBlock.rotate/mirror`        （RailShape 表）
//   - `VineBlock.rotate/mirror`            （四向布尔连接）
//   - `StandingSignBlock` / `SkullBlock` / `BannerBlock`（rotation / ROTATION_16）
//   - `WallSignBlock` / `WallSkullBlock` / `BaseCoralWallFanBlock` / `AmethystClusterBlock`
//   - `HorizontalDirectionalBlock`（床 / 熔炉 / 活板门 / 栅栏门）
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/level/world.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

void requireView(const BlockState &state, std::string_view key,
                 std::string_view expected, const std::string &message) {
  const std::string_view actual = state.getView(key, "<absent>");
  require(actual == expected,
          message + " (got '" + std::string(actual) + "', expected '" +
              std::string(expected) + "')");
}

// ---- 楼梯：`StairBlock.rotate` 只旋转 FACING；`mirror` 额外翻转 SHAPE ----
void testStairsRotateAndMirror() {
  // rotate: 只改 facing，shape 不变（StairBlock.java:165-167）。
  const BlockState stair = Blocks::OAK_STAIRS.defaultState()
                               .with("facing", "north")
                               .with("shape", "outer_left");
  const BlockState cw90 = Blocks::OAK_STAIRS.rotate(stair, Rotation::Clockwise90);
  requireView(cw90, "facing", "east", "stairs CLOCKWISE_90 rotates facing");
  requireView(cw90, "shape", "outer_left",
              "stairs CLOCKWISE_90 keeps shape (StairBlock.rotate only maps FACING)");

  const BlockState cw180 =
      Blocks::OAK_STAIRS.rotate(stair, Rotation::Clockwise180);
  requireView(cw180, "facing", "south", "stairs CLOCKWISE_180 rotates facing");

  const BlockState ccw90 =
      Blocks::OAK_STAIRS.rotate(stair, Rotation::Counterclockwise90);
  requireView(ccw90, "facing", "west",
              "stairs COUNTERCLOCKWISE_90 rotates facing");

  // mirror LEFT_RIGHT + facing on Z axis: OUTER_LEFT -> OUTER_RIGHT,
  // 并把 facing 转 180（StairBlock.java:170-190）。
  const BlockState leftRight =
      Blocks::OAK_STAIRS.mirror(stair, Mirror::LeftRight);
  requireView(leftRight, "facing", "south",
              "stairs LEFT_RIGHT mirror flips a Z-axis facing by 180");
  requireView(leftRight, "shape", "outer_right",
              "stairs LEFT_RIGHT mirror swaps OUTER_LEFT to OUTER_RIGHT");

  // mirror LEFT_RIGHT + facing on X axis: 落到 super.mirror -> 通用 facing 镜像，
  // 只有 facing 变换，shape 保持不变。
  const BlockState stairEast = Blocks::OAK_STAIRS.defaultState()
                                   .with("facing", "east")
                                   .with("shape", "outer_left");
  const BlockState eastMirrored =
      Blocks::OAK_STAIRS.mirror(stairEast, Mirror::LeftRight);
  requireView(eastMirrored, "facing", "east",
              "stairs LEFT_RIGHT leaves an X-axis facing unchanged");
  requireView(eastMirrored, "shape", "outer_left",
              "stairs LEFT_RIGHT on X-axis facing keeps shape");

  // mirror FRONT_BACK + facing on X axis: OUTER_LEFT -> OUTER_RIGHT。
  const BlockState frontBack =
      Blocks::OAK_STAIRS.mirror(stairEast, Mirror::FrontBack);
  requireView(frontBack, "facing", "west",
              "stairs FRONT_BACK mirror flips an X-axis facing");
  requireView(frontBack, "shape", "outer_right",
              "stairs FRONT_BACK mirror swaps OUTER_LEFT to OUTER_RIGHT");

  // INNER_* 在 FRONT_BACK 下保持不变（StairBlock.java:191-196）。
  const BlockState innerEast = Blocks::OAK_STAIRS.defaultState()
                                   .with("facing", "east")
                                   .with("shape", "inner_left");
  const BlockState innerMirrored =
      Blocks::OAK_STAIRS.mirror(innerEast, Mirror::FrontBack);
  requireView(innerMirrored, "facing", "west",
              "stairs FRONT_BACK mirror flips inner facing");
  requireView(innerMirrored, "shape", "inner_left",
              "stairs FRONT_BACK keeps INNER_LEFT (StairBlock.java:191-196)");
}

// ---- 门：`DoorBlock.mirror` = rotate + cycle(HINGE) ----
void testDoorRotateAndMirror() {
  const BlockState door = Blocks::OAK_DOOR.defaultState()
                              .with("facing", "north")
                              .with("hinge", "left")
                              .with("open", "true");
  const BlockState rotated = Blocks::OAK_DOOR.rotate(door, Rotation::Clockwise90);
  requireView(rotated, "facing", "east", "door CLOCKWISE_90 rotates facing");
  requireView(rotated, "hinge", "left", "door rotate leaves hinge untouched");
  requireView(rotated, "open", "true", "door rotate leaves open untouched");

  // LEFT_RIGHT + Z 轴 facing -> 旋转 180 并翻转 hinge（DoorBlock.java:259-261）。
  const BlockState leftRight = Blocks::OAK_DOOR.mirror(door, Mirror::LeftRight);
  requireView(leftRight, "facing", "south",
              "door LEFT_RIGHT mirror rotates a Z-axis facing by 180");
  requireView(leftRight, "hinge", "right",
              "door LEFT_RIGHT mirror cycles HINGE left -> right");

  // FRONT_BACK + Z 轴 facing -> getRotation() 为 NONE，facing 不变；
  // 但 DoorBlock.mirror 对任何非 NONE 镜像都会无条件 `cycle(HINGE)`
  // （DoorBlock.java:259-261），因此 hinge 仍然翻转。
  const BlockState frontBack = Blocks::OAK_DOOR.mirror(door, Mirror::FrontBack);
  requireView(frontBack, "facing", "north",
              "door FRONT_BACK mirror leaves a Z-axis facing unchanged");
  requireView(frontBack, "hinge", "right",
              "door FRONT_BACK mirror still cycles HINGE (DoorBlock.java:259-261)");

  // 幂等性：镜像两次回到起点。
  const BlockState twice =
      Blocks::OAK_DOOR.mirror(Blocks::OAK_DOOR.mirror(door, Mirror::LeftRight),
                              Mirror::LeftRight);
  require(twice == door, "door LEFT_RIGHT mirror is an involution");
}

// ---- 铁轨：`BaseRailBlock.rotate/mirror` 的 RailShape 表 ----
void testRailShapeRotateAndMirror() {
  struct Case {
    const char *from;
    Rotation rotation;
    const char *to;
  };
  const Case rotateCases[] = {
      // RailBlock.rotate -> BaseRailBlock.rotate (BaseRailBlock.java:151-233)
      {"north_south", Rotation::Clockwise90, "east_west"},
      {"east_west", Rotation::Clockwise90, "north_south"},
      {"ascending_east", Rotation::Clockwise90, "ascending_south"},
      {"ascending_north", Rotation::Clockwise90, "ascending_east"},
      {"south_east", Rotation::Clockwise90, "south_west"},
      {"north_west", Rotation::Clockwise90, "north_east"},
      {"north_south", Rotation::Counterclockwise90, "east_west"},
      {"ascending_east", Rotation::Counterclockwise90, "ascending_north"},
      {"south_east", Rotation::Counterclockwise90, "north_east"},
      {"ascending_east", Rotation::Clockwise180, "ascending_west"},
      {"south_east", Rotation::Clockwise180, "north_west"},
      {"north_south", Rotation::Clockwise180, "north_south"},
  };
  for (const Case &c : rotateCases) {
    const BlockState rail =
        Blocks::RAIL.defaultState().with("shape", c.from);
    const BlockState rotated = Blocks::RAIL.rotate(rail, c.rotation);
    requireView(rotated, "shape", c.to,
                std::string("rail rotate ") + c.from + " -> " + c.to);
  }

  struct MirrorCase {
    const char *from;
    Mirror mirror;
    const char *to;
  };
  const MirrorCase mirrorCases[] = {
      // BaseRailBlock.mirror (BaseRailBlock.java:235-284)
      {"ascending_north", Mirror::LeftRight, "ascending_south"},
      {"south_east", Mirror::LeftRight, "north_east"},
      {"north_west", Mirror::LeftRight, "south_west"},
      {"north_south", Mirror::LeftRight, "north_south"},
      {"east_west", Mirror::LeftRight, "east_west"},
      {"ascending_east", Mirror::FrontBack, "ascending_west"},
      {"south_east", Mirror::FrontBack, "south_west"},
      {"north_west", Mirror::FrontBack, "north_east"},
      {"ascending_north", Mirror::FrontBack, "ascending_north"},
      {"north_south", Mirror::FrontBack, "north_south"},
  };
  for (const MirrorCase &c : mirrorCases) {
    const BlockState rail =
        Blocks::RAIL.defaultState().with("shape", c.from);
    const BlockState mirrored = Blocks::RAIL.mirror(rail, c.mirror);
    requireView(mirrored, "shape", c.to,
                std::string("rail mirror ") + c.from + " -> " + c.to);
  }

  // 动力铁轨 / 探测铁轨 / 激活铁轨复用同一张表。
  for (const Block *rail : {&Blocks::POWERED_RAIL, &Blocks::DETECTOR_RAIL,
                            &Blocks::ACTIVATOR_RAIL}) {
    const BlockState s = rail->defaultState().with("shape", "ascending_east");
    const BlockState rotated = rail->rotate(s, Rotation::Clockwise90);
    requireView(rotated, "shape", "ascending_south",
                "every rail variant rotates with BaseRailBlock.rotate");
  }
}

// ---- 藤蔓与其它四向布尔连接方块 ----
void testVineAndQuadConnectionRotate() {
  const BlockState vine = Blocks::VINE.defaultState()
                              .with("north", "true")
                              .with("east", "false")
                              .with("south", "false")
                              .with("west", "false");
  const BlockState cw90 = Blocks::VINE.rotate(vine, Rotation::Clockwise90);
  requireView(cw90, "north", "false", "vine CLOCKWISE_90 moves NORTH away");
  requireView(cw90, "east", "true", "vine CLOCKWISE_90 moves NORTH -> EAST");

  const BlockState cw180 = Blocks::VINE.rotate(vine, Rotation::Clockwise180);
  requireView(cw180, "north", "false", "vine CLOCKWISE_180 moves NORTH away");
  requireView(cw180, "south", "true", "vine CLOCKWISE_180 moves NORTH -> SOUTH");

  const BlockState ccw90 =
      Blocks::VINE.rotate(vine, Rotation::Counterclockwise90);
  requireView(ccw90, "north", "false", "vine COUNTERCLOCKWISE_90 moves NORTH away");
  requireView(ccw90, "west", "true",
              "vine COUNTERCLOCKWISE_90 moves NORTH -> WEST");

  const BlockState mirrored = Blocks::VINE.mirror(vine, Mirror::LeftRight);
  requireView(mirrored, "north", "false", "vine LEFT_RIGHT moves NORTH away");
  requireView(mirrored, "south", "true", "vine LEFT_RIGHT moves NORTH -> SOUTH");

  // 墙方块的连接属性同样是四向布尔，共用同一套旋转。
  const BlockState wall = Blocks::COBBLESTONE_WALL.defaultState()
                              .with("north", "tall")
                              .with("east", "low")
                              .with("south", "none")
                              .with("west", "none");
  const BlockState wallCw90 = Blocks::COBBLESTONE_WALL.rotate(wall, Rotation::Clockwise90);
  requireView(wallCw90, "east", "tall",
              "wall CLOCKWISE_90 moves NORTH(tall) -> EAST");
  requireView(wallCw90, "south", "low",
              "wall CLOCKWISE_90 moves EAST(low) -> SOUTH");
}

// ---- 旋转索引属性：告示牌 / 头颅 / 旗帜 ----
void testIndexedRotationBlocks() {
  // StandingSignBlock / BannerBlock / SkullBlock: (index + 4) % 16 等（Rotation.rotate(int,int)）
  const BlockState sign = Blocks::OAK_SIGN.defaultState().with("rotation", "0");
  requireView(Blocks::OAK_SIGN.rotate(sign, Rotation::Clockwise90), "rotation",
              "4", "standing sign CLOCKWISE_90 adds 4 to ROTATION_16");
  requireView(Blocks::OAK_SIGN.rotate(sign, Rotation::Clockwise180), "rotation",
              "8", "standing sign CLOCKWISE_180 adds 8 to ROTATION_16");
  requireView(Blocks::OAK_SIGN.rotate(sign, Rotation::Counterclockwise90),
              "rotation", "12",
              "standing sign COUNTERCLOCKWISE_90 adds 12 to ROTATION_16");
  // Mirror.mirror(int, steps): LEFT_RIGHT -> (8 - corrected + 16) % 16 = 8
  requireView(Blocks::OAK_SIGN.mirror(sign, Mirror::LeftRight), "rotation", "8",
              "standing sign LEFT_RIGHT mirror maps 0 -> 8");
  requireView(Blocks::OAK_SIGN.mirror(sign, Mirror::FrontBack), "rotation", "0",
              "standing sign FRONT_BACK mirror maps 0 -> 0");

  const BlockState skull =
      Blocks::SKELETON_SKULL.defaultState().with("rotation", "5");
  requireView(Blocks::SKELETON_SKULL.rotate(skull, Rotation::Clockwise90),
              "rotation", "9", "skull CLOCKWISE_90 adds 4 to ROTATION_16");
  requireView(Blocks::SKELETON_SKULL.mirror(skull, Mirror::FrontBack),
              "rotation", "11", "skull FRONT_BACK mirror maps 5 -> 11");

  const BlockState banner = Blocks::WHITE_BANNER.defaultState().with("rotation", "3");
  requireView(Blocks::WHITE_BANNER.rotate(banner, Rotation::Clockwise180),
              "rotation", "11",
              "standing banner CLOCKWISE_180 adds 8 to ROTATION_16");
}

// ---- 水平朝向族：床 / 熔炉 / 活板门 / 栅栏门 / 珊瑚墙扇 / 紫水晶簇 ----
void testHorizontalDirectionalFamily() {
  const BlockState bed = Blocks::WHITE_BED.defaultState()
                             .with("facing", "north")
                             .with("part", "head");
  const BlockState bedRotated = Blocks::WHITE_BED.rotate(bed, Rotation::Clockwise90);
  requireView(bedRotated, "facing", "east",
              "bed CLOCKWISE_90 rotates HORIZONTAL_FACING");
  requireView(bedRotated, "part", "head", "bed rotate leaves PART untouched");
  requireView(Blocks::WHITE_BED.mirror(bed, Mirror::LeftRight), "facing",
              "south", "bed LEFT_RIGHT mirror flips a Z-axis facing");

  const BlockState furnace = Blocks::FURNACE.defaultState().with("facing", "west");
  requireView(Blocks::FURNACE.rotate(furnace, Rotation::Clockwise90), "facing",
              "north", "furnace CLOCKWISE_90 rotates facing");
  requireView(Blocks::FURNACE.mirror(furnace, Mirror::FrontBack), "facing",
              "east", "furnace FRONT_BACK mirror flips an X-axis facing");

  const BlockState trapdoor =
      Blocks::OAK_TRAPDOOR.defaultState().with("facing", "south").with("half", "top");
  const BlockState trapdoorRotated =
      Blocks::OAK_TRAPDOOR.rotate(trapdoor, Rotation::Counterclockwise90);
  requireView(trapdoorRotated, "facing", "east",
              "trapdoor COUNTERCLOCKWISE_90 rotates facing");
  requireView(trapdoorRotated, "half", "top",
              "trapdoor rotate leaves HALF untouched");

  const BlockState gate =
      Blocks::OAK_FENCE_GATE.defaultState().with("facing", "north");
  requireView(Blocks::OAK_FENCE_GATE.rotate(gate, Rotation::Clockwise180),
              "facing", "south",
              "fence gate CLOCKWISE_180 rotates facing by 180");

  // BaseCoralWallFanBlock / AmethystClusterBlock: facing 含垂直方向，
  // 垂直朝向在绕 Y 旋转下保持不变。
  const BlockState wallFan =
      Blocks::TUBE_CORAL_WALL_FAN.defaultState().with("facing", "north");
  requireView(Blocks::TUBE_CORAL_WALL_FAN.rotate(wallFan, Rotation::Clockwise90),
              "facing", "east",
              "coral wall fan CLOCKWISE_90 rotates facing");

  const BlockState cluster =
      Blocks::AMETHYST_CLUSTER.defaultState().with("facing", "up");
  requireView(Blocks::AMETHYST_CLUSTER.rotate(cluster, Rotation::Clockwise90),
              "facing", "up",
              "amethyst cluster keeps a vertical facing under rotation");
  requireView(Blocks::AMETHYST_CLUSTER.mirror(cluster, Mirror::LeftRight),
              "facing", "up",
              "amethyst cluster keeps a vertical facing under mirror");
}

BlockState stair() {
  return Blocks::OAK_STAIRS.defaultState()
      .with("facing", "north")
      .with("shape", "outer_left");
}

// ---- 通用层：轴 / orientation / 无属性方块 ----
void testGenericTransformLayer() {
  // RotatedPillarBlock.rotatePillar: 只有 90 度旋转交换 x/z。
  const BlockState log = Blocks::OAK_LOG.defaultState().with("axis", "x");
  requireView(Blocks::OAK_LOG.rotate(log, Rotation::Clockwise90), "axis", "z",
              "log CLOCKWISE_90 swaps axis x -> z");
  requireView(Blocks::OAK_LOG.rotate(log, Rotation::Clockwise180), "axis", "x",
              "log CLOCKWISE_180 keeps axis x");

  // JigsawBlock / CrafterBlock 的 FrontAndTop 编码（front_top 顺序是固定枚举表）。
  const BlockState jigsaw =
      Blocks::JIGSAW.defaultState().with("orientation", "north_up");
  requireView(Blocks::JIGSAW.rotate(jigsaw, Rotation::Clockwise90),
              "orientation", "east_up",
              "jigsaw CLOCKWISE_90 maps north_up -> east_up");
  requireView(Blocks::JIGSAW.rotate(jigsaw, Rotation::Clockwise180),
              "orientation", "south_up",
              "jigsaw CLOCKWISE_180 maps north_up -> south_up");
  const BlockState jigsawDown =
      Blocks::JIGSAW.defaultState().with("orientation", "down_east");
  requireView(Blocks::JIGSAW.rotate(jigsawDown, Rotation::Clockwise90),
              "orientation", "down_south",
              "jigsaw CLOCKWISE_90 keeps a DOWN front and rotates its top");
  requireView(Blocks::JIGSAW.mirror(jigsawDown, Mirror::FrontBack),
              "orientation", "down_west",
              "jigsaw FRONT_BACK mirror flips an X-axis top");

  // 无属性方块与空气保持原状态。
  const BlockState stone = Blocks::STONE.defaultState();
  require(Blocks::STONE.rotate(stone, Rotation::Clockwise90) == stone,
          "property-less block is unchanged by rotate");
  require(Blocks::STONE.mirror(stone, Mirror::LeftRight) == stone,
          "property-less block is unchanged by mirror");
  const BlockState air = airState();
  require(Blocks::AIR.rotate(air, Rotation::Clockwise90) == air,
          "air is unchanged by rotate");

  // Mirror::None / Rotation::None 是恒等变换。
  require(Blocks::OAK_STAIRS.rotate(stair(), Rotation::None) == stair(),
          "Rotation::None is identity");
  require(Blocks::OAK_STAIRS.mirror(stair(), Mirror::None) == stair(),
          "Mirror::None is identity");
}

// ---- 公共变换与结构模板变换的关系 ----
//
// 结构模板（Jigsaw）走的是 blockTransformRotate/blockTransformMirror，即原版
// BlockBehaviour 的通用默认实现；而 Block::rotate/mirror 分派的是“族级覆写优先、
// 通用实现兜底”的结果。两者在没有族级覆写的方块上必须逐值一致；在有族级覆写的
// 方块（楼梯 / 门 / 栅栏 / 墙 / 铁栏杆）上，族级语义只影响 mirror 的少数分支。
void testPublicTransformMatchesStructureTemplate() {
  // 无族级覆写的方块：两条路径必须完全等价。
  const BlockState genericStates[] = {
      Blocks::RAIL.defaultState().with("shape", "ascending_west"),
      Blocks::VINE.defaultState().with("north", "true").with("west", "true"),
      Blocks::JIGSAW.defaultState().with("orientation", "west_up"),
      Blocks::OAK_SIGN.defaultState().with("rotation", "13"),
      Blocks::SKELETON_SKULL.defaultState().with("rotation", "7"),
      Blocks::OAK_LOG.defaultState().with("axis", "z"),
      Blocks::WHITE_BED.defaultState().with("facing", "east"),
      Blocks::FURNACE.defaultState().with("facing", "south"),
  };
  const Rotation rotations[] = {Rotation::None, Rotation::Clockwise90,
                                Rotation::Clockwise180,
                                Rotation::Counterclockwise90};
  const Mirror mirrors[] = {Mirror::None, Mirror::LeftRight, Mirror::FrontBack};
  for (const BlockState &state : genericStates) {
    for (const Rotation r : rotations) {
      require(blockTransformRotate(state, r) == state.block().rotate(state, r),
              "generic block: public rotate dispatch == blockTransformRotate");
    }
    for (const Mirror m : mirrors) {
      require(blockTransformMirror(state, m) == state.block().mirror(state, m),
              "generic block: public mirror dispatch == blockTransformMirror");
      for (const Rotation r : rotations) {
        require(blockTransformApply(state, m, r) ==
                    blockTransformRotate(blockTransformMirror(state, m), r),
                "blockTransformApply == mirror then rotate");
      }
    }
  }
  // 族级覆写方块：blockTransformRotate / blockTransformMirror / blockTransformApply
  // 都应分派到方块自身注册的覆写（S3A-P1-13），使结构模板放置获得原版的门铰链翻转与
  // 楼梯 INNER_* 保留语义，同时不发生递归。
  const BlockState overriddenStates[] = {
      Blocks::OAK_STAIRS.defaultState().with("facing", "west").with("shape", "outer_right"),
      Blocks::OAK_STAIRS.defaultState().with("facing", "east").with("shape", "inner_left"),
      Blocks::OAK_DOOR.defaultState().with("facing", "north").with("hinge", "left"),
      Blocks::OAK_DOOR.defaultState().with("facing", "east").with("hinge", "right"),
      Blocks::OAK_TRAPDOOR.defaultState().with("facing", "north"),
      Blocks::OAK_FENCE_GATE.defaultState().with("facing", "south"),
      Blocks::COBBLESTONE_WALL.defaultState().with("north", "tall"),
  };
  for (const BlockState &state : overriddenStates) {
    for (const Rotation r : rotations) {
      require(blockTransformRotate(state, r) == state.block().rotate(state, r),
              "family override: blockTransformRotate matches Block::rotate");
    }
    for (const Mirror m : mirrors) {
      require(blockTransformMirror(state, m) == state.block().mirror(state, m),
              "family override: blockTransformMirror matches Block::mirror");
      for (const Rotation r : rotations) {
        require(blockTransformApply(state, m, r) ==
                    state.block().rotate(state.block().mirror(state, m), r),
                "family override: blockTransformApply matches mirror then rotate");
      }
    }
  }
  // S3A-P1-13 explicit regressions:
  {
    const BlockState northLeftDoor = Blocks::OAK_DOOR.defaultState()
                                         .with("facing", "north")
                                         .with("hinge", "left");
    const BlockState mirroredDoor =
        blockTransformApply(northLeftDoor, Mirror::FrontBack, Rotation::None);
    requireView(mirroredDoor, "facing", "north",
                "S3A-P1-13: structure FRONT_BACK mirror keeps Z-axis door facing");
    requireView(mirroredDoor, "hinge", "right",
                "S3A-P1-13: structure FRONT_BACK mirror still flips door hinge");

    const BlockState eastInnerStair = Blocks::OAK_STAIRS.defaultState()
                                          .with("facing", "east")
                                          .with("shape", "inner_left");
    const BlockState mirroredStair =
        blockTransformApply(eastInnerStair, Mirror::FrontBack, Rotation::None);
    requireView(mirroredStair, "facing", "west",
                "S3A-P1-13: structure FRONT_BACK mirror flips X-axis stair facing");
    requireView(mirroredStair, "shape", "inner_left",
                "S3A-P1-13: structure FRONT_BACK mirror preserves INNER_LEFT");

    const BlockState eastOuterStair = Blocks::OAK_STAIRS.defaultState()
                                          .with("facing", "east")
                                          .with("shape", "outer_left");
    const BlockState mirroredUnchanged =
        blockTransformMirror(eastOuterStair, Mirror::LeftRight);
    requireView(mirroredUnchanged, "facing", "east",
                "S3A-P1-13: stairs fallback mirror does not recurse");
    requireView(mirroredUnchanged, "shape", "outer_left",
                "S3A-P1-13: stairs LEFT_RIGHT on X-axis keeps shape");
  }
}

void testRotationPrimitives() {
  // Rotation.rotate(Direction)：Y 轴不变。
  require(rotateDirection(Direction::Up, Rotation::Clockwise90) == Direction::Up,
          "rotation keeps UP");
  require(rotateDirection(Direction::Down, Rotation::Counterclockwise90) ==
              Direction::Down,
          "rotation keeps DOWN");
  require(rotateDirection(Direction::North, Rotation::Clockwise90) ==
              Direction::East,
          "CLOCKWISE_90 maps NORTH -> EAST");
  require(rotateDirection(Direction::North, Rotation::Counterclockwise90) ==
              Direction::West,
          "COUNTERCLOCKWISE_90 maps NORTH -> WEST");

  // Mirror.mirror(Direction)
  require(mirrorDirection(Direction::North, Mirror::LeftRight) ==
              Direction::South,
          "LEFT_RIGHT flips Z-axis directions");
  require(mirrorDirection(Direction::North, Mirror::FrontBack) ==
              Direction::North,
          "FRONT_BACK keeps Z-axis directions");
  require(mirrorDirection(Direction::East, Mirror::FrontBack) ==
              Direction::West,
          "FRONT_BACK flips X-axis directions");

  // Mirror.getRotation(Direction)
  require(mirrorRotationOf(Direction::North, Mirror::LeftRight) ==
              Rotation::Clockwise180,
          "LEFT_RIGHT on Z-axis facing needs a 180 rotation");
  require(mirrorRotationOf(Direction::North, Mirror::FrontBack) ==
              Rotation::None,
          "FRONT_BACK on Z-axis facing needs no rotation");
  require(mirrorRotationOf(Direction::Up, Mirror::LeftRight) == Rotation::None,
          "mirror rotation never applies to a vertical facing");

  // Mirror.mirror(int, steps) / Rotation.rotate(int, steps)
  require(mirrorIndexedRotation(0, 16, Mirror::LeftRight) == 8,
          "LEFT_RIGHT maps index 0 -> 8");
  require(mirrorIndexedRotation(3, 16, Mirror::FrontBack) == 13,
          "FRONT_BACK maps index 3 -> 13");
  require(mirrorIndexedRotation(11, 16, Mirror::LeftRight) == 13,
          "LEFT_RIGHT maps index 11 -> 13");
  require(rotateIndexedRotation(15, 16, Rotation::Clockwise90) == 3,
          "CLOCKWISE_90 wraps index 15 -> 3");
  require(rotateIndexedRotation(0, 16, Rotation::Counterclockwise90) == 12,
          "COUNTERCLOCKWISE_90 maps index 0 -> 12");
}

} // namespace

int main() {
  try {
    testStairsRotateAndMirror();
    testDoorRotateAndMirror();
    testRailShapeRotateAndMirror();
    testVineAndQuadConnectionRotate();
    testIndexedRotationBlocks();
    testHorizontalDirectionalFamily();
    testGenericTransformLayer();
    testPublicTransformMatchesStructureTemplate();
    testRotationPrimitives();
    std::cout << "block transform tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "block transform test failed: " << e.what() << '\n';
    return 1;
  }
}
