#pragma once

#include "tuff/core/pos.hpp"

namespace tuff::carpet {
inline bool rotatorBlock = false;

// Carpet BlockRotator.dispenserRotate, Direction.getClockWise(Axis).
// Each row is a positive-axis quarter turn in Java 3D data order.
inline constexpr Direction dispenserRotation(Direction source, Direction face) {
  using enum Direction;
  constexpr Direction turns[3][6] = {
      {Down, Up, East, West, North, South}, // Y
      {West, East, North, South, Up, Down}, // Z
      {South, North, Down, Up, West, East}, // X
  };
  const int index = static_cast<int>(source);
  const Direction next = turns[index / 2][static_cast<int>(face)];
  return (index % 2 == 0 || next == face) ? opposite(next) : next;
}
} // namespace tuff::carpet
