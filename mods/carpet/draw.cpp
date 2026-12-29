#include "building.hpp"
#include "common.hpp"
#include "rules.hpp"
#include <tuff/world/block/entity/containers.hpp>
#include <cmath>

namespace tuff::carpet {
namespace {
enum class Shape { Sphere, Ball, Diamond, Pyramid, Cone, Cylinder, Cuboid };

int draw(Shape shape, const Context &ctx, Source &src, const Args &args) {
  auto *w = src.world ? src.world : ctx.world;
  if (!w)
    return fail(src, "World unavailable");
  const Pos center = args.getCoords("center").resolveBlockPos(src);
  const int radius = args.getInt("radius");
  const int height = args.has("height") ? args.getInt("height") : 1;
  auto axis = args.has("orientation") ? args.getString("orientation") : "y";
  if (axis == "X" || axis == "Y" || axis == "Z")
    axis[0] += 'a' - 'A';
  if (axis != "x" && axis != "y" && axis != "z")
    return fail(src, "Expected x, y or z");
  const bool pointed = args.has("pointing");
  const bool up = pointed && args.getString("pointing") == "up";
  if (pointed && !up && args.getString("pointing") != "down")
    return fail(src, "Expected up or down");
  // TUFF modifies resident chunks only. Clip each iteration to the world,
  // and bound arithmetic before converting relative offsets to world positions.
  if (radius > 30000000 || height > 60000000 ||
      center.x < -30000000 || center.x >= 30000000 ||
      center.z < -30000000 || center.z >= 30000000 ||
      center.y < -20000000 || center.y >= 20000000)
    return fail(src, "Position outside world");
  const double side = 2.0 * radius + 1;
  const auto budget = ctx.gameRules ? ctx.gameRules->maxBlockModifications : w->rules.maxBlockModifications;
  // Bound synchronous work using the host's existing block-command budget.
  const double estimate = shape == Shape::Diamond ? 4.0 * radius * radius :
                          side * side * (args.has("height") ? height : side);
  if (estimate > std::max(1, budget))
    return fail(src, "Drawing bounds exceed maxBlockModifications");
  auto &block = args.getBlockState("block");
  const auto *filter = args.has("filter") ? &args.getBlockPredicate("filter") : nullptr;
  std::vector<Pos> updates;
  int count = 0;
  auto put = [&](int x, int y, int z) {
    const Pos pos{center.x + x, center.y + y, center.z + z};
    if (pos.y < w->minY() || pos.y >= w->maxY() || !w->isLoaded(pos) ||
        (filter && !filter->matches(*w, pos)))
      return;
    if (auto be = w->getBlockEntity<ContainerBlockEntity>(pos)) {
      be->unpackLootTable(*w);
      for (int slot = 0; slot < be->containerSize(); ++slot)
        be->removeItemNoUpdate(slot);
      be->setChanged(*w);
    }
    if (block.place(*w, pos, fillUpdates ? 2 : quietFlags(2))) {
      ++count;
      if (fillUpdates)
        updates.push_back(pos);
    }
  };
  // Carpet's DrawCommand deliberately visits reflected axes more than once.
  const double r = radius + 0.5;
  if (shape == Shape::Sphere || shape == Shape::Ball) {
    const double inv = 1 / r;
    auto inside = [inv](int i, int j, int k) {
      double x = i * inv, y = j * inv, z = k * inv;
      return x*x + y*y + z*z <= 1;
    };
    for (int x = 0; x <= radius; ++x)
      for (int y = 0; inside(x, y, 0); ++y)
        for (int z = 0; inside(x, y, z); ++z) {
          if (shape == Shape::Sphere && inside(x+1, y, z) &&
              inside(x, y+1, z) && inside(x, y, z+1))
            continue;
          for (int sx : {-1, 1})
            for (int sy : {-1, 1})
              for (int sz : {-1, 1})
                put(sx*x, sy*y, sz*z);
        }
  } else if (shape == Shape::Diamond) {
    for (int i = 0; i < radius; ++i)
      for (int x = -i; x <= i; ++x) {
        const int y = i - radius + 1, z = i - std::abs(x);
        put(x, -y, z);
        put(x, -y, -z);
        put(x, y, z);
        put(x, y, -z);
      }
  } else {
    const bool square = shape == Shape::Pyramid || shape == Shape::Cuboid;
    for (int i = 0; i < height; ++i) {
      const double dr = !pointed ? r : up ? r - r*i/height - 1 : r*i/height;
      const int n = static_cast<int>(std::floor(dr));
      for (int a = -n; a <= n; ++a)
        for (int b = -n; b <= n; ++b) {
          if (!square && double(a)*a + double(b)*b > dr*dr)
            continue;
          if (axis == "x") put(i, a, b);
          else if (axis == "y") put(a, i, b);
          else put(b, a, i);
        }
    }
  }
  for (auto pos : updates)
    w->updateNeighborsAt(pos, w->getBlock(pos).block());
  src.success("Filled " + std::to_string(count) + " blocks");
  return count;
}
} // namespace

void installDraw(Dispatcher &dispatcher) {
  auto root = literal("draw");
  root.require([](const Source &src) { return enabled(commandDraw, src); });
  auto add = [&](const char *name, Shape shape) {
    auto execute = [shape](const Context &ctx, Source &src, const Args &args) {
      return draw(shape, ctx, src, args);
    };
    auto block = argument("block", Kind::BlockState);
    block.executes(execute).then(literal("replace").then(
        argument("filter", Kind::BlockPredicate).executes(execute)));
    auto radius = argument("radius", Kind::Integer).min(1);
    if (shape == Shape::Sphere || shape == Shape::Ball || shape == Shape::Diamond)
      radius.then(std::move(block));
    else {
      auto axis = argument("orientation", Kind::StringWord).suggests({"y", "x", "z"}).then(std::move(block));
      auto height = argument("height", Kind::Integer).min(1);
      if (shape == Shape::Cone || shape == Shape::Pyramid)
        height.then(argument("pointing", Kind::StringWord).suggests({"up", "down"}).then(std::move(axis)));
      else
        height.then(std::move(axis));
      radius.then(std::move(height));
    }
    root.then(literal(name).then(argument("center", Kind::BlockPos).then(std::move(radius))));
  };
  add("sphere", Shape::Sphere);
  add("ball", Shape::Ball);
  add("diamond", Shape::Diamond);
  add("pyramid", Shape::Pyramid);
  add("cone", Shape::Cone);
  add("cylinder", Shape::Cylinder);
  add("cuboid", Shape::Cuboid);
  dispatcher.registerCommand(std::move(root));
}
} // namespace tuff::carpet
