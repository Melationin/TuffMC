#include "placement.hpp"
#include <tuff/world/level/world.hpp>

#include <bit>

namespace tuff::servux {
namespace {
// Servux V3 sorts property names, then uses Java Comparable order for
// values (enum declaration order, not alphabetical or global state IDs).
using Values = std::span<const std::string_view>;
Values options(const Property &property) {
  static constexpr std::string_view boolean[]{"false", "true"};
  static constexpr std::string_view attachment[]{"floor", "ceiling",
                                                 "single_wall", "double_wall"};
  static constexpr std::string_view axis[]{"x", "y", "z"};
  static constexpr std::string_view half[]{"top", "bottom"};
  static constexpr std::string_view face[]{"floor", "wall", "ceiling"};
  static constexpr std::string_view chest[]{"single", "left", "right"};
  static constexpr std::string_view comparator[]{"compare", "subtract"};
  static constexpr std::string_view hinge[]{"left", "right"};
  static constexpr std::string_view orientation[]{
      "down_east", "down_north", "down_south", "down_west",
      "up_east",   "up_north",   "up_south",   "up_west",
      "west_up",   "east_up",    "north_up",   "south_up"};
  static constexpr std::string_view rail[]{
      "north_south",     "east_west",       "ascending_east", "ascending_west",
      "ascending_north", "ascending_south", "south_east",     "south_west",
      "north_west",      "north_east"};
  static constexpr std::string_view slab[]{"top", "bottom", "double"};
  static constexpr std::string_view stairs[]{
      "straight", "inner_left", "inner_right", "outer_left", "outer_right"};
  static constexpr std::string_view pose[]{"standing", "sitting", "running",
                                           "star"};
  const auto &key = property.name();
  auto supports = [&](std::string_view value) {
    std::uint32_t index;
    return property.indexOf(value, index);
  };
  if (key == "open" || key == "inverted")
    return boolean;
  if (key == "attachment" && supports("single_wall"))
    return attachment;
  if (key == "axis" && supports("y"))
    return axis;
  if (key == "half" && supports("top"))
    return half;
  if (key == "face")
    return face;
  if (key == "type" && supports("single"))
    return chest;
  if (key == "type" && supports("double"))
    return slab;
  if (key == "mode" && supports("compare"))
    return comparator;
  if (key == "hinge")
    return hinge;
  if (key == "orientation")
    return orientation;
  if (key == "shape" && supports("north_south"))
    return Values(rail).first(supports("south_east") ? 10 : 6);
  if (key == "shape" && supports("straight"))
    return stairs;
  if (key == "copper_golem_pose")
    return pose;
  return {};
}
} // namespace

std::optional<BlockState> applyPlacement(World &world,
                                         const BlockPlaceContext &ctx,
                                         BlockState state, double encodedX) {
  int code = int(encodedX + (ctx.clickedPos.x - ctx.targetPos.x)) - 2;
  if (code < 0)
    return state;
  unsigned bits = unsigned(code);
  auto apply = [&](std::string_view key, std::string_view value) {
    std::uint32_t index;
    auto *property = state.block().stateDefinition().find(key);
    if (!property || !property->indexOf(value, index))
      return;
    auto candidate = state.with(key, value);
    if (candidate.block().canSurvive(world, ctx.targetPos, candidate))
      state = candidate;
  };

  const auto &definition = state.block().stateDefinition();
  if (auto *prop = definition.find("facing")) {
    auto original = directionFromString(state.getView("facing"));
    unsigned raw = (bits >> 1) & 7;
    auto direction = raw == 6   ? opposite(original)
                     : raw == 7 ? original
                                : Direction(raw);
    std::uint32_t index;
    if (raw < 6 && !prop->indexOf(directionNameView(direction), index))
      direction = opposite(ctx.horizontalFacing);
    if (direction != original &&
        prop->indexOf(directionNameView(direction), index)) {
      if (state.block().isBed()) {
        auto head = ctx.targetPos.relative(direction);
        if (!world.isLoaded(head))
          return std::nullopt;
        auto current = world.getBlock(head);
        if (!current.block().canBeReplaced(current, ctx))
          return std::nullopt;
      }
      apply("facing", directionNameView(direction));
    }
    bits >>= 3;
  }
  bits >>= 1;
  for (const auto &prop : definition.properties()) {
    const auto &key = prop.name();
    auto choices = options(prop);
    const bool numeric =
        key == "bites" || key == "delay" || key == "note" || key == "rotation";
    auto count = numeric ? prop.values().size() : choices.size();
    if (count < 2 || count != prop.values().size())
      continue;
    auto width = std::bit_width(count - 1);
    auto idx = bits & ((1u << width) - 1);
    if (idx >= count)
      continue;
    if (numeric)
      apply(key, std::to_string(idx + (key == "delay")));
    else if (choices[idx] != "double")
      apply(key, choices[idx]);
    bits >>= width;
  }
  // Never force waterlogging, double slabs or powered states.
  if (state.hasProperty("powered"))
    state = state.with("powered", "false");
  return state;
}
} // namespace tuff::servux
