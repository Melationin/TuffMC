#include "tuff/simulation/entity_spatial_index.hpp"

#include <type_traits>

namespace tuff {

namespace {
struct SpatialIndexCompileProbe {
  std::uint64_t section = 0;
  void *bucket = nullptr;
  std::uint32_t index = 0;
};

struct SpatialProbeTraits {
  static void
  bindSlot(SpatialIndexCompileProbe &entity, std::uint64_t sectionKey,
           EntitySectionBucketOf<SpatialIndexCompileProbe, SpatialProbeTraits>
               *bucket,
           std::uint32_t index) noexcept {
    entity.section = sectionKey;
    entity.bucket = bucket;
    entity.index = index;
  }
  static void updateSlotIndex(SpatialIndexCompileProbe &entity,
                              std::uint32_t index) noexcept {
    entity.index = index;
  }
  static void clearSlotIfMatches(
      SpatialIndexCompileProbe &entity,
      const EntitySectionBucketOf<SpatialIndexCompileProbe, SpatialProbeTraits>
          *bucket) noexcept {
    if (entity.bucket == bucket) {
      entity.bucket = nullptr;
      entity.index = 0xFFFFFFFFu;
    }
  }
  static void clearSlot(SpatialIndexCompileProbe &entity) noexcept {
    entity.bucket = nullptr;
    entity.index = 0xFFFFFFFFu;
  }
  static std::uint32_t
  slotIndex(const SpatialIndexCompileProbe &entity) noexcept {
    return entity.index;
  }
  static EntitySpatialState
  captureState(const SpatialIndexCompileProbe &) noexcept {
    return EntitySpatialState{};
  }
};

using ProbeBucket =
    EntitySectionBucketOf<SpatialIndexCompileProbe, SpatialProbeTraits>;
using ProbeStorage =
    EntitySectionStorageOf<SpatialIndexCompileProbe, SpatialProbeTraits>;
} // namespace

static_assert(sectionKeyX(sectionPosKey(0, 0, 0)) == 0);
static_assert(sectionKeyY(sectionPosKey(0, 0, 0)) == 0);
static_assert(sectionKeyZ(sectionPosKey(0, 0, 0)) == 0);
static_assert(sectionKeyX(sectionPosKey(-1, -1, -1)) == -1);
static_assert(sectionKeyY(sectionPosKey(-1, -1, -1)) == -1);
static_assert(sectionKeyZ(sectionPosKey(-1, -1, -1)) == -1);
static_assert(sectionKeyX(sectionPosKey(-(1 << 25), -2048, -(1 << 25))) ==
              -(1 << 25));
static_assert(sectionKeyY(sectionPosKey(-(1 << 25), -2048, -(1 << 25))) ==
              -2048);
static_assert(sectionKeyZ(sectionPosKey(-(1 << 25), -2048, -(1 << 25))) ==
              -(1 << 25));
static_assert(sectionKeyX(sectionPosKey((1 << 25) - 1, 2047, (1 << 25) - 1)) ==
              (1 << 25) - 1);
static_assert(sectionKeyY(sectionPosKey((1 << 25) - 1, 2047, (1 << 25) - 1)) ==
              2047);
static_assert(sectionKeyZ(sectionPosKey((1 << 25) - 1, 2047, (1 << 25) - 1)) ==
              (1 << 25) - 1);

static_assert(static_cast<std::uint8_t>(EntitySectionVisibility::Hidden) == 0u);
static_assert(static_cast<std::uint8_t>(EntitySectionVisibility::Tracked) ==
              1u);
static_assert(static_cast<std::uint8_t>(EntitySectionVisibility::Ticking) ==
              2u);
static_assert(!isEntitySectionAccessible(EntitySectionVisibility::Hidden));
static_assert(isEntitySectionAccessible(EntitySectionVisibility::Tracked));
static_assert(isEntitySectionAccessible(EntitySectionVisibility::Ticking));

static_assert(static_cast<std::uint8_t>(EntitySectionFlag::Active) == 1u);
static_assert(static_cast<std::uint8_t>(EntitySectionFlag::Pushable) == 2u);
static_assert(static_cast<std::uint8_t>(EntitySectionFlag::HardCollider) == 4u);
static_assert(static_cast<std::uint8_t>(EntitySectionFlag::Minecart) == 8u);
static_assert(static_cast<std::uint8_t>(EntitySectionFlag::Item) == 16u);

static_assert(!std::is_copy_constructible_v<ProbeBucket>);
static_assert(!std::is_copy_assignable_v<ProbeBucket>);
static_assert(!std::is_move_constructible_v<ProbeBucket>);
static_assert(!std::is_move_assignable_v<ProbeBucket>);

static_assert(!std::is_copy_constructible_v<ProbeStorage>);
static_assert(!std::is_copy_assignable_v<ProbeStorage>);
static_assert(!std::is_move_constructible_v<ProbeStorage>);
static_assert(!std::is_move_assignable_v<ProbeStorage>);

int entitySpatialIndexVersion() noexcept { return 1; }

} // namespace tuff
