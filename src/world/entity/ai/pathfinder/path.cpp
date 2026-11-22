#include "redstone/world/entity/ai/pathfinder/path.hpp"

#include "redstone/world/entity/entity.hpp"

namespace redstone {

Path::Path(std::vector<Node> nodes, Pos target, bool reached)
    : nodes_(std::move(nodes)), target_(target), reached_(reached) {
  distToTarget_ = nodes_.empty() ? std::numeric_limits<float>::max()
                                 : nodes_.back().distanceManhattan(target_);
}

void Path::truncateNodes(int index) {
  if (index >= 0 && static_cast<std::size_t>(index) < nodes_.size()) {
    nodes_.resize(static_cast<std::size_t>(index));
  }
}

void Path::replaceNode(int index, const Node &replaceWith) {
  nodes_.at(static_cast<std::size_t>(index)) = replaceWith;
}

Vec3 Path::getEntityPosAtNode(const Entity &entity, int index) const {
  const Node &node = getNode(index);
  const double halfOffset =
      static_cast<int>(entity.dimensions().width + 1.0f) * 0.5;
  return Vec3{static_cast<double>(node.x) + halfOffset,
              static_cast<double>(node.y),
              static_cast<double>(node.z) + halfOffset};
}

bool Path::sameAs(const Path *path) const noexcept {
  if (path == nullptr || nodes_.size() != path->nodes_.size()) {
    return false;
  }
  for (std::size_t i = 0; i < nodes_.size(); ++i) {
    if (!(nodes_[i] == path->nodes_[i])) {
      return false;
    }
  }
  return true;
}

Path Path::copy() const {
  Path result(nodes_, target_, reached_);
  result.nextNodeIndex_ = nextNodeIndex_;
  return result;
}

} // namespace redstone
