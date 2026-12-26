#pragma once

#include "tuff/core/geometry.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace tuff::navigation_detail {

// Shapes.joinIsNotEmpty(a, b, NOT_SAME): compare occupied volume, not the
// decomposition/order of boxes. Reconstruct each shape's coordinate grid and
// merge indices as IndirectMerger does for NOT_SAME (both exclusive regions
// matter). ShapeBox uses pixels, so Java's 1e-7 block epsilon is scaled by 16.
inline bool collisionShapesDiffer(const VoxelShape &a, const VoxelShape &b) {
  if (a == b)
    return false;
  if (a.empty() || b.empty())
    return a.empty() != b.empty();
  constexpr double eps = 16.0e-7;
  struct Axis {
    std::array<std::vector<double>, 2> coords;
    std::vector<std::array<int, 2>> indices;
  };
  const auto mergeAxis = [&](double ShapeBox::*lo, double ShapeBox::*hi) {
    Axis axis;
    const std::array<const VoxelShape *, 2> shapes{&a, &b};
    for (int side = 0; side < 2; ++side) {
      auto &coords = axis.coords[side];
      coords.reserve(shapes[side]->size() * 2);
      for (const ShapeBox &box : *shapes[side]) {
        coords.push_back(box.*lo);
        coords.push_back(box.*hi);
      }
      std::sort(coords.begin(), coords.end());
      coords.erase(std::unique(coords.begin(), coords.end()), coords.end());
    }
    const auto &first = axis.coords[0];
    const auto &second = axis.coords[1];
    std::size_t i = 0, j = 0;
    double last = 0;
    axis.indices.reserve(first.size() + second.size());
    while (i < first.size() || j < second.size()) {
      const bool choseFirst = i < first.size() &&
          (j == second.size() || first[i] < second[j] + eps);
      const double value = choseFirst ? first[i++] : second[j++];
      const std::array<int, 2> indices{static_cast<int>(i) - 1,
                                       static_cast<int>(j) - 1};
      if (axis.indices.empty() || !(last >= value - eps)) {
        axis.indices.push_back(indices);
        last = value;
      } else {
        axis.indices.back() = indices;
      }
    }
    // The final boundary has no interval to its right.
    if (!axis.indices.empty())
      axis.indices.pop_back();
    return axis;
  };
  const Axis x = mergeAxis(&ShapeBox::x0, &ShapeBox::x1);
  const Axis y = mergeAxis(&ShapeBox::y0, &ShapeBox::y1);
  const Axis z = mergeAxis(&ShapeBox::z0, &ShapeBox::z1);
  const auto occupied = [&](const VoxelShape &shape, int side,
                             int ix, int iy, int iz) {
    if (ix < 0 || iy < 0 || iz < 0 ||
        static_cast<std::size_t>(ix + 1) >= x.coords[side].size() ||
        static_cast<std::size_t>(iy + 1) >= y.coords[side].size() ||
        static_cast<std::size_t>(iz + 1) >= z.coords[side].size())
      return false;
    const double px = x.coords[side][ix];
    const double py = y.coords[side][iy];
    const double pz = z.coords[side][iz];
    return std::any_of(shape.begin(), shape.end(), [&](const ShapeBox &box) {
      return box.x0 <= px && px < box.x1 && box.y0 <= py && py < box.y1 &&
             box.z0 <= pz && pz < box.z1;
    });
  };
  for (const auto &ix : x.indices)
    for (const auto &iy : y.indices)
      for (const auto &iz : z.indices)
        if (occupied(a, 0, ix[0], iy[0], iz[0]) !=
            occupied(b, 1, ix[1], iy[1], iz[1]))
          return true;
  return false;
}

} // namespace tuff::navigation_detail
