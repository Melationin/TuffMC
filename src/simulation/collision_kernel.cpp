#include "tuff/simulation/collision_kernel.hpp"

#include <algorithm>
#include <array>

namespace tuff {

static_assert(kCollisionEps == 1.0e-7);

std::vector<float> collectCandidateStepUpHeights(
    const Aabb &box, std::span<const ShapeBox> colliders,
    float maxStepHeight, float stepHeightToSkip) {
  std::vector<float> candidates;
  candidates.reserve(8);
  for (const auto &c : colliders) {
    for (double coord : {c.y0, c.y1}) {
      const float rel = static_cast<float>(coord - box.minY);
      if (rel >= 0.0f && rel != stepHeightToSkip && rel <= maxStepHeight) {
        if (std::find(candidates.begin(), candidates.end(), rel) ==
            candidates.end())
          candidates.push_back(rel);
      }
    }
  }
  std::sort(candidates.begin(), candidates.end());
  return candidates;
}

} // namespace tuff
