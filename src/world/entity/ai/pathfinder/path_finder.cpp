#include "tuff/world/entity/ai/pathfinder/path_finder.hpp"

#include "node_budget.hpp"
#include "tuff/core/flat_hash_map.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace tuff {

namespace {

struct DoneGuard {
  NodeEvaluator &evaluator;
  ~DoneGuard() { evaluator.done(); }
};

} // namespace

PathFinder::PathFinder(std::unique_ptr<NodeEvaluator> nodeEvaluator,
                       int maxVisitedNodes)
    : maxVisitedNodes_(maxVisitedNodes),
      nodeEvaluator_(std::move(nodeEvaluator)) {}

std::unique_ptr<Path>
PathFinder::findPath(World &world, const Mob &mob,
                     const std::vector<Pos> &targets, float maxRange,
                     int accuracy, float searchDepthMultiplier,
                     const PathfindingMalusTable *malus) {
  if (!nodeEvaluator_ || targets.empty()) {
    return nullptr;
  }

  openSet_.clear();
  nodeEvaluator_->prepare(world, mob, malus);
  DoneGuard doneGuard{*nodeEvaluator_};

  Node *from = nodeEvaluator_->getStart();
  if (from == nullptr) {
    return nullptr;
  }

  std::vector<TargetEntry> targetEntries;
  targetEntries.reserve(targets.size());
  PosMap<bool> seenTargets;
  seenTargets.reserve(targets.size());
  for (const Pos &pos : targets) {
    Target t = nodeEvaluator_->getTarget(static_cast<double>(pos.x),
                                         static_cast<double>(pos.y),
                                         static_cast<double>(pos.z));
    const Pos tPos = t.asBlockPos();
    if (seenTargets.emplace(tPos, true).second) {
      targetEntries.push_back(TargetEntry{t, pos});
    }
  }

  return findPath(from, targetEntries, maxRange, accuracy,
                  searchDepthMultiplier);
}

std::unique_ptr<Path>
PathFinder::findPath(Node *from, std::vector<TargetEntry> &targetEntries,
                     float maxPathLength, int reachRange,
                     float maxVisitedNodesMultiplier) {
  from->g = 0.0f;
  from->h = getBestH(from, targetEntries);
  from->f = from->h;
  openSet_.clear();
  openSet_.insert(from);

  int count = 0;
  std::vector<TargetEntry *> reachedTargets;
  const int maxVisitedNodesAdjusted = pathfinding::narrowNodeBudget(
      static_cast<float>(maxVisitedNodes_) * maxVisitedNodesMultiplier);

  while (!openSet_.isEmpty()) {
    if (++count >= maxVisitedNodesAdjusted) {
      break;
    }

    Node *current = openSet_.pop();
    current->closed = true;

    for (TargetEntry &entry : targetEntries) {
      if (current->distanceManhattan(entry.target) <=
          static_cast<float>(reachRange)) {
        entry.target.setReached();
        reachedTargets.push_back(&entry);
      }
    }

    if (!reachedTargets.empty()) {
      break;
    }

    if (!(current->distanceTo(*from) >= maxPathLength)) {
      const int neighborCount =
          nodeEvaluator_->getNeighbors(neighbors_, *current);

      for (int i = 0; i < neighborCount; ++i) {
        Node *neighbor = neighbors_[static_cast<std::size_t>(i)];
        const float dist = distance(*current, *neighbor);
        neighbor->walkedDistance = current->walkedDistance + dist;
        const float tentativeGScore = current->g + dist + neighbor->costMalus;
        if (neighbor->walkedDistance < maxPathLength &&
            (!neighbor->inOpenSet() || tentativeGScore < neighbor->g)) {
          neighbor->cameFrom = current;
          neighbor->g = tentativeGScore;
          neighbor->h = getBestH(neighbor, targetEntries) * kFudging;
          if (neighbor->inOpenSet()) {
            openSet_.changeCost(neighbor, neighbor->g + neighbor->h);
          } else {
            neighbor->f = neighbor->g + neighbor->h;
            openSet_.insert(neighbor);
          }
        }
      }
    }
  }

  std::unique_ptr<Path> bestPath;
  if (!reachedTargets.empty()) {
    for (TargetEntry *entry : reachedTargets) {
      if (entry->target.getBestNode() == nullptr) {
        continue;
      }
      auto candidate = reconstructPath(entry->target.getBestNode(),
                                       entry->originalPos, true);
      if (!bestPath ||
          candidate->getNodeCount() < bestPath->getNodeCount()) {
        bestPath = std::move(candidate);
      }
    }
  } else {
    for (const TargetEntry &entry : targetEntries) {
      if (entry.target.getBestNode() == nullptr) {
        continue;
      }
      auto candidate = reconstructPath(entry.target.getBestNode(),
                                       entry.originalPos, false);
      if (!bestPath ||
          candidate->getDistToTarget() < bestPath->getDistToTarget() ||
          (candidate->getDistToTarget() == bestPath->getDistToTarget() &&
           candidate->getNodeCount() < bestPath->getNodeCount())) {
        bestPath = std::move(candidate);
      }
    }
  }

  return bestPath;
}

float PathFinder::getBestH(
    Node *from, std::vector<TargetEntry> &targetEntries) const noexcept {
  float bestH = std::numeric_limits<float>::max();
  for (TargetEntry &entry : targetEntries) {
    const float h = from->distanceTo(entry.target);
    entry.target.updateBest(h, from);
    bestH = std::min(h, bestH);
  }
  return bestH;
}

std::unique_ptr<Path> PathFinder::reconstructPath(const Node *closest,
                                                  Pos target,
                                                  bool reached) const {
  std::vector<Node> nodes;
  const Node *cursor = closest;
  while (cursor != nullptr) {
    Node copy = *cursor;
    // 清空指向评估器节点池的指针与堆下标，确保返回的 Path 完全自持有。
    copy.cameFrom = nullptr;
    copy.heapIdx = -1;
    nodes.push_back(copy);
    cursor = cursor->cameFrom;
  }
  std::reverse(nodes.begin(), nodes.end());
  return std::make_unique<Path>(std::move(nodes), target, reached);
}

} // namespace tuff
