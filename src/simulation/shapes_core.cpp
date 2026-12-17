#include "tuff/simulation/shapes_core.hpp"
#include "world/block/block_state_info.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tuff {
namespace {

bool isHorizontalDir(Direction d) noexcept {
  return d == Direction::North || d == Direction::South ||
         d == Direction::East || d == Direction::West;
}

VoxelShape spanToShape(std::uint16_t spanIndex) {
  const auto boxes = detail::blockShapeBoxesForSpan(spanIndex);
  VoxelShape out;
  out.reserve(boxes.size());
  for (const ShapeBox &box : boxes)
    out.push_back(box);
  return out;
}

std::vector<VoxelShape> buildCollisionSpanShapes() {
  std::vector<VoxelShape> shapes(detail::blockShapeSpanCount());
  for (std::size_t i = 0; i < shapes.size(); ++i)
    shapes[i] = spanToShape(static_cast<std::uint16_t>(i));
  return shapes;
}

const std::vector<VoxelShape> &collisionSpanShapes() {
  static const std::vector<VoxelShape> shapes = buildCollisionSpanShapes();
  return shapes;
}

const VoxelShape &fullCubeShape() {
  static const VoxelShape shape{ShapeBox{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
  return shape;
}

} // namespace

namespace shapes_detail {

std::vector<ShapeFaceRect> extractFaceRects(const VoxelShape &shape,
                                            Direction d) {
  std::vector<ShapeFaceRect> r;
  for (auto b : shape) {
    switch (d) {
    case Direction::Down:
      if (b.y0 <= 0 && b.y1 > 0)
        r.push_back({b.x0, b.z0, b.x1, b.z1});
      break;
    case Direction::Up:
      if (b.y0 < 16 && b.y1 >= 16)
        r.push_back({b.x0, b.z0, b.x1, b.z1});
      break;
    case Direction::North:
      if (b.z0 <= 0 && b.z1 > 0)
        r.push_back({b.x0, b.y0, b.x1, b.y1});
      break;
    case Direction::South:
      if (b.z0 < 16 && b.z1 >= 16)
        r.push_back({b.x0, b.y0, b.x1, b.y1});
      break;
    case Direction::West:
      if (b.x0 <= 0 && b.x1 > 0)
        r.push_back({b.z0, b.y0, b.z1, b.y1});
      break;
    case Direction::East:
      if (b.x0 < 16 && b.x1 >= 16)
        r.push_back({b.z0, b.y0, b.z1, b.y1});
      break;
    }
  }
  return r;
}

bool rectsCover(const std::vector<ShapeFaceRect> &rs, ShapeFaceRect target) {
  if (rs.empty())
    return false;
  if (rs.size() == 1) {
    const auto &r = rs.front();
    return r.a <= target.a && r.b <= target.b && r.c >= target.c &&
           r.d >= target.d;
  }
  std::vector<double> xs{target.a, target.c}, ys{target.b, target.d};
  for (auto r : rs) {
    xs.push_back(std::clamp(r.a, target.a, target.c));
    xs.push_back(std::clamp(r.c, target.a, target.c));
    ys.push_back(std::clamp(r.b, target.b, target.d));
    ys.push_back(std::clamp(r.d, target.b, target.d));
  }
  std::sort(xs.begin(), xs.end());
  std::sort(ys.begin(), ys.end());
  for (size_t i = 1; i < xs.size(); ++i)
    for (size_t j = 1; j < ys.size(); ++j) {
      if (xs[i] == xs[i - 1] || ys[j] == ys[j - 1])
        continue;
      double x = (xs[i] + xs[i - 1]) / 2, y = (ys[j] + ys[j - 1]) / 2;
      bool hit = false;
      for (auto r : rs)
        if (x >= r.a && x <= r.c && y >= r.b && y <= r.d) {
          hit = true;
          break;
        }
      if (!hit)
        return false;
    }
  return true;
}

} // namespace shapes_detail

bool sturdyShape(const VoxelShape &shape, Direction d, SupportType type) {
  if (shape.empty())
    return false;
  if (type == SupportType::Full) {
    if (shape.size() != 1)
      return shapes_detail::rectsCover(shapes_detail::extractFaceRects(shape, d),
                                       {0, 0, 16, 16});
    const auto &b = shape.front();
    switch (d) {
    case Direction::Down:
      return b.y0 <= 0 && b.y1 > 0 && b.x0 <= 0 && b.z0 <= 0 &&
             b.x1 >= 16 && b.z1 >= 16;
    case Direction::Up:
      return b.y0 < 16 && b.y1 >= 16 && b.x0 <= 0 && b.z0 <= 0 &&
             b.x1 >= 16 && b.z1 >= 16;
    case Direction::North:
      return b.z0 <= 0 && b.z1 > 0 && b.x0 <= 0 && b.y0 <= 0 &&
             b.x1 >= 16 && b.y1 >= 16;
    case Direction::South:
      return b.z0 < 16 && b.z1 >= 16 && b.x0 <= 0 && b.y0 <= 0 &&
             b.x1 >= 16 && b.y1 >= 16;
    case Direction::West:
      return b.x0 <= 0 && b.x1 > 0 && b.z0 <= 0 && b.y0 <= 0 &&
             b.z1 >= 16 && b.y1 >= 16;
    case Direction::East:
      return b.x0 < 16 && b.x1 >= 16 && b.z0 <= 0 && b.y0 <= 0 &&
             b.z1 >= 16 && b.y1 >= 16;
    }
    return false;
  }
  const auto rects = shapes_detail::extractFaceRects(shape, d);
  if (type == SupportType::Center)
    return shapes_detail::rectsCover(rects, {7, 7, 9, 9});
  return shapes_detail::rectsCover(rects, {0, 0, 16, 2}) &&
         shapes_detail::rectsCover(rects, {0, 14, 16, 16}) &&
         shapes_detail::rectsCover(rects, {0, 2, 2, 14}) &&
         shapes_detail::rectsCover(rects, {14, 2, 16, 14});
}

VoxelShape outlineShape(const BlockState &s) {
  if (s.isSchemaState() && s.id() < detail::stateBasicInfoCount())
    return spanToShape(detail::stateOutlineShapeSpan(s.id()));
  return collisionShape(s);
}

const VoxelShape &collisionShape(const BlockState &s) {
  const auto id = static_cast<std::size_t>(s.id());
  if (s.isSchemaState() && id < detail::stateBasicInfoCount()) {
    const std::uint16_t span =
        detail::stateCollisionShapeSpan(static_cast<std::uint32_t>(id));
    const auto &shapes = collisionSpanShapes();
    if (span < shapes.size())
      return shapes[span];
  }
  return fullCubeShape();
}

bool faceSturdy(const BlockState &s, Direction d, SupportType type) {
  if (s.block().isLeaves())
    return false;
  if (s.is(Blocks::MUD) || s.is(Blocks::SOUL_SAND))
    return true;
  return sturdyShape(collisionShape(s), d, type);
}

bool blocksMotion(const BlockState &state) {
  if (state.isSchemaState())
    return stateBlocksMotion(state);
  if (blockMetadata(state).forceSolid || state.block().isFenceGate())
    return true;
  // TODO: forceSolidOff has no registered user yet.
  const VoxelShape &shape = collisionShape(state);
  if (shape.empty())
    return false;
  double x0 = 16.0, y0 = 16.0, z0 = 16.0, x1 = 0.0, y1 = 0.0, z1 = 0.0;
  for (const ShapeBox &box : shape) {
    x0 = std::min(x0, box.x0);
    y0 = std::min(y0, box.y0);
    z0 = std::min(z0, box.z0);
    x1 = std::max(x1, box.x1);
    y1 = std::max(y1, box.y1);
    z1 = std::max(z1, box.z1);
  }
  const double xs = (x1 - x0) / 16.0;
  const double ys = (y1 - y0) / 16.0;
  const double zs = (z1 - z0) / 16.0;
  return (xs + ys + zs) / 3.0 >= 0.7291666666666666 || ys >= 1.0;
}

bool isIronBarsBlock(const BlockState &s) { return s.block().isIronBars(); }

bool isExceptionForConnection(const BlockState &s) {
  return s.block().isLeaves() || s.is(Blocks::BARRIER) ||
         s.is(Blocks::CARVED_PUMPKIN) || s.is(Blocks::JACK_O_LANTERN) ||
         s.is(Blocks::MELON) || s.is(Blocks::PUMPKIN) ||
         s.block().isShulkerBox();
}

bool isCopperGrate(const Block &block) {
  return block.is(Blocks::COPPER_GRATE) ||
         block.is(Blocks::EXPOSED_COPPER_GRATE) ||
         block.is(Blocks::WEATHERED_COPPER_GRATE) ||
         block.is(Blocks::OXIDIZED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_EXPOSED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_WEATHERED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_OXIDIZED_COPPER_GRATE);
}

bool isStainedGlass(const Block &block) {
  return block.is(Blocks::WHITE_STAINED_GLASS) ||
         block.is(Blocks::ORANGE_STAINED_GLASS) ||
         block.is(Blocks::MAGENTA_STAINED_GLASS) ||
         block.is(Blocks::LIGHT_BLUE_STAINED_GLASS) ||
         block.is(Blocks::YELLOW_STAINED_GLASS) ||
         block.is(Blocks::LIME_STAINED_GLASS) ||
         block.is(Blocks::PINK_STAINED_GLASS) ||
         block.is(Blocks::GRAY_STAINED_GLASS) ||
         block.is(Blocks::LIGHT_GRAY_STAINED_GLASS) ||
         block.is(Blocks::CYAN_STAINED_GLASS) ||
         block.is(Blocks::PURPLE_STAINED_GLASS) ||
         block.is(Blocks::BLUE_STAINED_GLASS) ||
         block.is(Blocks::BROWN_STAINED_GLASS) ||
         block.is(Blocks::GREEN_STAINED_GLASS) ||
         block.is(Blocks::RED_STAINED_GLASS) ||
         block.is(Blocks::BLACK_STAINED_GLASS);
}

bool fenceGateConnectsToDirection(const BlockState &s, Direction d) {
  if (!isFenceGate(s) || !isHorizontalDir(d))
    return false;
  const auto gateFacing = directionFromString(s.getView("facing", "north"));
  return (gateFacing == Direction::North || gateFacing == Direction::South) !=
         (d == Direction::North || d == Direction::South);
}

} // namespace tuff
