#pragma once
// 基础几何原语（零 World/Entity 依赖）：提供双精度三维向量 `Vec3`、
// 体素长方体 `ShapeBox`、内联小缓冲组合体素形状 `VoxelShape`，以及轴对齐包围盒 `Aabb`。
#include "tuff/core/pos.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace tuff {

// 双精度三维向量：用于实体位置、速度、射线检测与位移计算（对应原版 `Vec3`）。
struct Vec3 {
  double x = 0, y = 0, z = 0;

  Vec3 operator+(const Vec3 &o) const noexcept {
    return {x + o.x, y + o.y, z + o.z};
  }
  Vec3 operator-(const Vec3 &o) const noexcept {
    return {x - o.x, y - o.y, z - o.z};
  }
  Vec3 operator*(double s) const noexcept { return {x * s, y * s, z * s}; }
  Vec3 &operator+=(const Vec3 &o) noexcept {
    x += o.x;
    y += o.y;
    z += o.z;
    return *this;
  }
  double lengthSqr() const noexcept { return x * x + y * y + z * z; }
  double length() const;
  double horizontalDistanceSqr() const noexcept { return x * x + z * z; }
  double horizontalDistance() const;
  Vec3 normalize() const;
  Vec3 multiply(double mx, double my, double mz) const noexcept {
    return {x * mx, y * my, z * mz};
  }
  Vec3 with(double nx, double ny, double nz) const noexcept {
    return {nx, ny, nz};
  }
  bool isFinite() const;
};

// 方块体素盒（以 0..16 像素为单位的局部坐标表示单个长方体）。
struct ShapeBox {
  double x0, y0, z0, x1, y1, z1;
  friend bool operator==(const ShapeBox &, const ShapeBox &) = default;
};

// 组合体素形状（由若干 `ShapeBox` 组成，对应原版 `VoxelShape`）。
// 内联存储至多 2 个 `ShapeBox`（零堆分配），仅当盒子数 > 2 时才退回 `overflow_` 堆向量。
class VoxelShape {
public:
  using value_type = ShapeBox;
  using size_type = std::size_t;
  using reference = ShapeBox &;
  using const_reference = const ShapeBox &;
  using iterator = ShapeBox *;
  using const_iterator = const ShapeBox *;

  static constexpr std::uint8_t kOverflowCount = 255;

  VoxelShape() noexcept = default;
  VoxelShape(std::initializer_list<ShapeBox> init) {
    if (init.size() <= 2) {
      count_ = static_cast<std::uint8_t>(init.size());
      std::size_t i = 0;
      for (const ShapeBox &box : init)
        inlineBoxes_[i++] = box;
    } else {
      overflow_.assign(init.begin(), init.end());
      count_ = kOverflowCount;
    }
  }
  VoxelShape(const VoxelShape &other)
      : count_(other.count_), inlineBoxes_(other.inlineBoxes_) {
    if (other.count_ == kOverflowCount)
      overflow_ = other.overflow_;
  }
  VoxelShape(VoxelShape &&other) noexcept
      : count_(other.count_), inlineBoxes_(other.inlineBoxes_) {
    if (other.count_ == kOverflowCount)
      overflow_ = std::move(other.overflow_);
    other.count_ = 0;
  }
  VoxelShape &operator=(const VoxelShape &other) {
    if (this == &other)
      return *this;
    if (other.count_ == kOverflowCount) {
      overflow_ = other.overflow_;
      count_ = kOverflowCount;
    } else {
      inlineBoxes_ = other.inlineBoxes_;
      count_ = other.count_;
      if (!overflow_.empty())
        overflow_.clear();
    }
    return *this;
  }
  VoxelShape &operator=(VoxelShape &&other) noexcept {
    if (this == &other)
      return *this;
    if (other.count_ == kOverflowCount) {
      overflow_ = std::move(other.overflow_);
      count_ = kOverflowCount;
    } else {
      inlineBoxes_ = other.inlineBoxes_;
      count_ = other.count_;
      if (!overflow_.empty())
        overflow_.clear();
    }
    other.count_ = 0;
    return *this;
  }
  ~VoxelShape() = default;

  bool empty() const noexcept { return count_ == 0; }
  std::size_t size() const noexcept {
    return count_ == kOverflowCount ? overflow_.size()
                                    : static_cast<std::size_t>(count_);
  }

  ShapeBox *data() noexcept {
    return count_ == kOverflowCount ? overflow_.data() : inlineBoxes_.data();
  }
  const ShapeBox *data() const noexcept {
    return count_ == kOverflowCount ? overflow_.data() : inlineBoxes_.data();
  }

  iterator begin() noexcept { return data(); }
  iterator end() noexcept { return data() + size(); }
  const_iterator begin() const noexcept { return data(); }
  const_iterator end() const noexcept { return data() + size(); }
  const_iterator cbegin() const noexcept { return data(); }
  const_iterator cend() const noexcept { return data() + size(); }

  ShapeBox &operator[](std::size_t i) noexcept { return data()[i]; }
  const ShapeBox &operator[](std::size_t i) const noexcept { return data()[i]; }

  ShapeBox &front() noexcept { return data()[0]; }
  const ShapeBox &front() const noexcept { return data()[0]; }
  ShapeBox &back() noexcept { return data()[size() - 1]; }
  const ShapeBox &back() const noexcept { return data()[size() - 1]; }

  void push_back(const ShapeBox &box) {
    if (count_ < 2) {
      inlineBoxes_[count_++] = box;
    } else if (count_ == 2) {
      if (overflow_.capacity() < 3)
        overflow_.reserve(4);
      overflow_.push_back(inlineBoxes_[0]);
      overflow_.push_back(inlineBoxes_[1]);
      overflow_.push_back(box);
      count_ = kOverflowCount;
    } else {
      overflow_.push_back(box);
    }
  }

  void emplace_back(double x0, double y0, double z0, double x1, double y1,
                    double z1) {
    push_back(ShapeBox{x0, y0, z0, x1, y1, z1});
  }

  void reserve(std::size_t n) {
    if (count_ == kOverflowCount || n > 2)
      overflow_.reserve(n);
  }

  void clear() noexcept {
    count_ = 0;
    if (!overflow_.empty())
      overflow_.clear();
  }

  bool usesHeap() const noexcept { return count_ == kOverflowCount; }

  bool operator==(const VoxelShape &other) const noexcept {
    const std::size_t n = size();
    if (n != other.size())
      return false;
    const ShapeBox *a = data();
    const ShapeBox *b = other.data();
    for (std::size_t i = 0; i < n; ++i) {
      if (!(a[i] == b[i]))
        return false;
    }
    return true;
  }

private:
  std::uint8_t count_ = 0;
  std::array<ShapeBox, 2> inlineBoxes_{};
  std::vector<ShapeBox> overflow_;
};

// 世界坐标轴对齐包围盒（对应原版 `AABB`，用于实体碰撞箱与空间相交查询）。
struct Aabb {
  double minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;

  static Aabb ofSize(Vec3 center, double width, double height);
  static Aabb ofSize(Vec3 center, double dx, double dy, double dz);
  Aabb move(double x, double y, double z) const noexcept {
    return {minX + x, minY + y, minZ + z, maxX + x, maxY + y, maxZ + z};
  }
  Aabb move(const Vec3 &v) const noexcept { return move(v.x, v.y, v.z); }
  Aabb expandTowards(const Vec3 &v) const noexcept {
    const double nx0 = minX + v.x;
    const double ny0 = minY + v.y;
    const double nz0 = minZ + v.z;
    const double nx1 = maxX + v.x;
    const double ny1 = maxY + v.y;
    const double nz1 = maxZ + v.z;
    return {nx0 < minX ? nx0 : minX, ny0 < minY ? ny0 : minY,
            nz0 < minZ ? nz0 : minZ, nx1 > maxX ? nx1 : maxX,
            ny1 > maxY ? ny1 : maxY, nz1 > maxZ ? nz1 : maxZ};
  }
  Aabb inflate(double x, double y, double z) const;
  Aabb inflate(double amount) const;
  Aabb deflate(double amount) const;
  bool intersects(const Aabb &o) const noexcept {
    return minX < o.maxX && maxX > o.minX && minY < o.maxY && maxY > o.minY &&
           minZ < o.maxZ && maxZ > o.minZ;
  }
  bool intersects(Pos pos) const;
  bool contains(Vec3 point) const;
  Vec3 getCenter() const;
  double getXsize() const noexcept { return maxX - minX; }
  double getYsize() const noexcept { return maxY - minY; }
  double getZsize() const noexcept { return maxZ - minZ; }
};

} // namespace tuff
