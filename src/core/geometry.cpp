#include "tuff/core/geometry.hpp"

#include <algorithm>
#include <cmath>

namespace tuff {

double Vec3::length() const { return std::sqrt(lengthSqr()); }

double Vec3::horizontalDistance() const {
  return std::sqrt(horizontalDistanceSqr());
}

Vec3 Vec3::normalize() const {
  const double len = this->length();
  return len < 1.0e-4 ? Vec3{} : *this * (1.0 / len);
}

bool Vec3::isFinite() const {
  return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

Aabb Aabb::ofSize(Vec3 center, double width, double height) {
  const double half = width / 2.0;
  return {center.x - half, center.y, center.z - half,
          center.x + half, center.y + height, center.z + half};
}

Aabb Aabb::ofSize(Vec3 center, double dx, double dy, double dz) {
  return {center.x - dx * 0.5, center.y - dy * 0.5, center.z - dz * 0.5,
          center.x + dx * 0.5, center.y + dy * 0.5, center.z + dz * 0.5};
}

Aabb Aabb::inflate(double x, double y, double z) const {
  return {minX - x, minY - y, minZ - z, maxX + x, maxY + y, maxZ + z};
}

Aabb Aabb::inflate(double amount) const {
  return inflate(amount, amount, amount);
}

Aabb Aabb::deflate(double amount) const {
  return inflate(-amount, -amount, -amount);
}

bool Aabb::intersects(Pos pos) const {
  return minX < pos.x + 1 && maxX > pos.x && minY < pos.y + 1 &&
         maxY > pos.y && minZ < pos.z + 1 && maxZ > pos.z;
}

bool Aabb::contains(Vec3 p) const {
  return p.x >= minX && p.x < maxX && p.y >= minY && p.y < maxY &&
         p.z >= minZ && p.z < maxZ;
}

Vec3 Aabb::getCenter() const {
  return {(minX + maxX) * 0.5, (minY + maxY) * 0.5, (minZ + maxZ) * 0.5};
}

} // namespace tuff
