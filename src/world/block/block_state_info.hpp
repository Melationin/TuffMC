#pragma once
// 内部共享头：由 `block_state_info.cpp` 提供编译期 `block_shapes.inc` 的只读跨度访问器，
// 使 `shapes.cpp` 无需重复编译 3 万行静态表格即可构造 `VoxelShape` 缓存。
#include <cstddef>
#include <cstdint>
#include <span>

#include "tuff/world/level/engine_types.hpp"

namespace tuff::detail {

std::size_t stateBasicInfoCount() noexcept;
std::uint16_t stateCollisionShapeSpan(std::uint32_t stateId) noexcept;
std::uint16_t stateOutlineShapeSpan(std::uint32_t stateId) noexcept;
std::size_t blockShapeSpanCount() noexcept;
std::span<const ShapeBox> blockShapeBoxesForSpan(std::uint16_t spanIndex) noexcept;

} // namespace tuff::detail
