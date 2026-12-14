#include "world/block/block_state_info.hpp"
#include "tuff/world/block/block.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

namespace tuff {
namespace {
#include "generated/block_shapes.inc"

constexpr std::size_t kRandomTickFlagCount = std::size(kStateBasicInfo);

consteval std::array<std::uint8_t, kRandomTickFlagCount> makeRandomTickFlags() {
  std::array<std::uint8_t, kRandomTickFlagCount> flags{};
  for (std::size_t i = 0; i < kRandomTickFlagCount; ++i)
    flags[i] = static_cast<std::uint8_t>(kStateBasicInfo[i].flags & 1u);
  return flags;
}

inline constexpr auto kRandomTickFlags = makeRandomTickFlags();

consteval std::array<std::uint8_t, kRandomTickFlagCount>
makeCollisionKindFlags() {
  std::array<std::uint8_t, kRandomTickFlagCount> flags{};
  for (std::size_t i = 0; i < kRandomTickFlagCount; ++i) {
    const ShapeSpan span = kBlockShapeSpans[kStateBasicInfo[i].collisionShape];
    if (span.count == 0u) {
      flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::Empty);
      continue;
    }
    bool oversized = false;
    for (std::uint16_t j = 0; j < span.count; ++j) {
      const ShapeBox &b = kBlockShapeBoxes[span.offset + j];
      if (b.x0 < 0.0 || b.y0 < 0.0 || b.z0 < 0.0 || b.x1 > 16.0 ||
          b.y1 > 16.0 || b.z1 > 16.0) {
        oversized = true;
        break;
      }
    }
    if (oversized) {
      flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::Oversized);
      continue;
    }
    if (span.count == 1u) {
      const ShapeBox &b = kBlockShapeBoxes[span.offset];
      if (b.x0 <= 0.0 && b.y0 <= 0.0 && b.z0 <= 0.0 && b.x1 >= 16.0 &&
          b.y1 >= 16.0 && b.z1 >= 16.0) {
        flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::FullCube);
        continue;
      }
    }
    flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::Partial);
  }
  return flags;
}

constinit auto gCollisionKindStorage = makeCollisionKindFlags();
} // namespace

namespace detail {
const std::uint8_t *const gRandomTickStateFlags = kRandomTickFlags.data();
const std::uint32_t gRandomTickStateCount =
    static_cast<std::uint32_t>(kRandomTickFlags.size());
const std::uint8_t *const gCollisionKindFlags = gCollisionKindStorage.data();
const std::uint32_t gCollisionKindCount =
    static_cast<std::uint32_t>(gCollisionKindStorage.size());

void markDynamicCollisionStateRange(std::uint32_t first, std::uint32_t count) {
  if (first >= gCollisionKindCount)
    return;
  const auto end = first + std::min(count, gCollisionKindCount - first);
  for (std::uint32_t id = first; id < end; ++id)
    gCollisionKindStorage[id] =
        static_cast<std::uint8_t>(BlockCollisionKind::Dynamic);
}

std::size_t stateBasicInfoCount() noexcept {
  return std::size(kStateBasicInfo);
}

std::uint16_t stateCollisionShapeSpan(std::uint32_t stateId) noexcept {
  return stateId < std::size(kStateBasicInfo)
             ? kStateBasicInfo[stateId].collisionShape
             : 0u;
}

std::uint16_t stateOutlineShapeSpan(std::uint32_t stateId) noexcept {
  return stateId < std::size(kStateBasicInfo)
             ? kStateBasicInfo[stateId].outlineShape
             : 0u;
}

std::size_t blockShapeSpanCount() noexcept {
  return std::size(kBlockShapeSpans);
}

std::span<const ShapeBox>
blockShapeBoxesForSpan(std::uint16_t spanIndex) noexcept {
  if (spanIndex >= std::size(kBlockShapeSpans))
    return {};
  const ShapeSpan span = kBlockShapeSpans[spanIndex];
  return {kBlockShapeBoxes + span.offset, span.count};
}
} // namespace detail

bool stateIsRandomlyTicking(const BlockState &state) {
  return state.isSchemaState() && state.id() < std::size(kStateBasicInfo) &&
         (kStateBasicInfo[state.id()].flags & 1u) != 0;
}

bool stateBlocksMotion(const BlockState &state) {
  return state.isSchemaState() && state.id() < std::size(kStateBasicInfo) &&
         (kStateBasicInfo[state.id()].flags & 2u) != 0;
}

bool stateIsRedstoneConductor(const BlockState &state) {
  return state.isSchemaState() && state.id() < std::size(kStateBasicInfo) &&
         (kStateBasicInfo[state.id()].flags & 4u) != 0;
}

} // namespace tuff
