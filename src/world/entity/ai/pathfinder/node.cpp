#include "redstone/world/entity/ai/pathfinder/node.hpp"

#include <cmath>
#include <cstdint>

namespace redstone {

Node::Node(int x, int y, int z) noexcept
    : x(x), y(y), z(z), hash(createHash(x, y, z)) {}

int Node::createHash(int x, int y, int z) noexcept {
  const std::uint32_t ux = static_cast<std::uint32_t>(x);
  const std::uint32_t uy = static_cast<std::uint32_t>(y);
  const std::uint32_t uz = static_cast<std::uint32_t>(z);
  const std::uint32_t h = (uy & 0xFFu) | ((ux & 32767u) << 8) |
                          ((uz & 32767u) << 24) |
                          (x < 0 ? 0x80000000u : 0u) |
                          (z < 0 ? 32768u : 0u);
  return static_cast<int>(h);
}

Node Node::cloneAndMove(int nx, int ny, int nz) const noexcept {
  Node node(nx, ny, nz);
  node.heapIdx = heapIdx;
  node.g = g;
  node.h = h;
  node.f = f;
  node.cameFrom = cameFrom;
  node.closed = closed;
  node.walkedDistance = walkedDistance;
  node.costMalus = costMalus;
  node.type = type;
  return node;
}

float Node::distanceTo(const Node &to) const noexcept {
  return std::sqrt(distanceToSqr(to));
}

float Node::distanceToXZ(const Node &to) const noexcept {
  const float xd = static_cast<float>(to.x - x);
  const float zd = static_cast<float>(to.z - z);
  return std::sqrt(xd * xd + zd * zd);
}

float Node::distanceTo(const Pos &pos) const noexcept {
  return std::sqrt(distanceToSqr(pos));
}

float Node::distanceToSqr(const Node &to) const noexcept {
  const float xd = static_cast<float>(to.x - x);
  const float yd = static_cast<float>(to.y - y);
  const float zd = static_cast<float>(to.z - z);
  return xd * xd + yd * yd + zd * zd;
}

float Node::distanceToSqr(const Pos &pos) const noexcept {
  const float xd = static_cast<float>(pos.x - x);
  const float yd = static_cast<float>(pos.y - y);
  const float zd = static_cast<float>(pos.z - z);
  return xd * xd + yd * yd + zd * zd;
}

float Node::distanceManhattan(const Node &to) const noexcept {
  const float xd = static_cast<float>(std::abs(to.x - x));
  const float yd = static_cast<float>(std::abs(to.y - y));
  const float zd = static_cast<float>(std::abs(to.z - z));
  return xd + yd + zd;
}

float Node::distanceManhattan(const Pos &pos) const noexcept {
  const float xd = static_cast<float>(std::abs(pos.x - x));
  const float yd = static_cast<float>(std::abs(pos.y - y));
  const float zd = static_cast<float>(std::abs(pos.z - z));
  return xd + yd + zd;
}

} // namespace redstone
