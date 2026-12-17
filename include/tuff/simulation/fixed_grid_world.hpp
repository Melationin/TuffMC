#pragma once
// 独立固定三维网格世界（`FixedGridWorld<SizeX, SizeZ>`，零 World/Entity/ChunkMap/
// LightService/WorldGen/Storage/Protocol/tuff_core 依赖）：
// 组合 `BlockBehaviourTable`、`TickQueueOf<Block>`、`BlockEventQueue`、
// `CollectingNeighborUpdater` 与 `executeSetBlock` / `executeUpdateOrDestroy`，
// 以扁平连续数组提供与完整 `World` 一致的 26.1 红石更新顺序与信号语义。
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/block_event.hpp"
#include "tuff/simulation/block_event_queue.hpp"
#include "tuff/simulation/block_mutation.hpp"
#include "tuff/simulation/fluid/fluid_flow_core.hpp"
#include "tuff/simulation/grid_entities.hpp"
#include "tuff/simulation/neighbor_updater.hpp"
#include "tuff/simulation/piston_core.hpp"
#include "tuff/simulation/redstone/common.hpp"
#include "tuff/simulation/scheduled_tick.hpp"
#include "tuff/simulation/tick_queue.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

[[nodiscard]] int fixedGridWorldApiVersion() noexcept;

struct GridTraceEntry {
  std::string kind;
  Pos pos{};
  std::string detail;
  bool operator==(const GridTraceEntry &) const = default;
};

template <std::size_t SizeX, std::size_t SizeZ> class FixedGridWorld {
  static_assert(SizeX > 0 && SizeZ > 0,
                "FixedGridWorld SizeX and SizeZ must be positive");

public:
  // 对齐 MC 26/12 位打包坐标域（`packTickPos`/`unpackTickPos` 无损往返，且任意界内坐标
  // 邻接偏移 `p.relative(d)` 距 `INT_MIN`/`INT_MAX` 有极大余量，永不发生有符号溢出）。
  static constexpr std::int64_t kMinPackableXZ = -(std::int64_t{1} << 25);
  static constexpr std::int64_t kMaxPackableXZ = (std::int64_t{1} << 25) - 1;
  static constexpr std::int64_t kMinPackableY = -(std::int64_t{1} << 11);
  static constexpr std::int64_t kMaxPackableY = (std::int64_t{1} << 11) - 1;

  explicit FixedGridWorld(int minY = -64, int maxY = 320, int originX = 0,
                          int originZ = 0, int maxNeighborUpdates = 1000000)
      : minY_(minY), maxY_(maxY), originX_(originX), originZ_(originZ),
        neighborUpdater_(maxNeighborUpdates) {
    const std::int64_t spanY =
        static_cast<std::int64_t>(maxY_) - static_cast<std::int64_t>(minY_);
    if (spanY <= 0) {
      throw std::invalid_argument(
          "FixedGridWorld: maxY must be greater than minY");
    }
    const std::int64_t minX = static_cast<std::int64_t>(originX_);
    const std::int64_t maxX =
        minX + static_cast<std::int64_t>(SizeX) - 1;
    const std::int64_t minZ = static_cast<std::int64_t>(originZ_);
    const std::int64_t maxZ =
        minZ + static_cast<std::int64_t>(SizeZ) - 1;
    const std::int64_t minY64 = static_cast<std::int64_t>(minY_);
    const std::int64_t maxYInclusive = static_cast<std::int64_t>(maxY_) - 1;
    if (SizeX > static_cast<std::size_t>(kMaxPackableXZ - kMinPackableXZ + 1) ||
        SizeZ > static_cast<std::size_t>(kMaxPackableXZ - kMinPackableXZ + 1) ||
        minX < kMinPackableXZ || maxX > kMaxPackableXZ ||
        minZ < kMinPackableXZ || maxZ > kMaxPackableXZ ||
        minY64 < kMinPackableY || maxYInclusive > kMaxPackableY) {
      throw std::invalid_argument(
          "FixedGridWorld: coordinate domain exceeds packable 26/12-bit range");
    }
    const std::uint64_t heightU64 = static_cast<std::uint64_t>(spanY);
    constexpr std::size_t kMaxSize = std::numeric_limits<std::size_t>::max();
    if (heightU64 > kMaxSize) {
      throw std::invalid_argument(
          "FixedGridWorld: world height exceeds size_t");
    }
    height_ = static_cast<std::size_t>(heightU64);
    if (SizeX > kMaxSize / SizeZ) {
      throw std::invalid_argument(
          "FixedGridWorld: SizeX * SizeZ overflows size_t");
    }
    const std::size_t xzArea = SizeX * SizeZ;
    const std::size_t allocatedHeight =
        ((SizeX % 16 == 0) && (SizeZ % 16 == 0))
            ? (((height_ + 15u) / 16u) * 16u)
            : height_;
    sectionsY_ = (height_ + 15u) / 16u;
    if (allocatedHeight > kMaxSize / xzArea) {
      throw std::invalid_argument(
          "FixedGridWorld: grid volume overflows size_t");
    }
    const std::size_t totalCells = xzArea * allocatedHeight;
    if (totalCells > cells_.max_size()) {
      throw std::invalid_argument(
          "FixedGridWorld: grid volume exceeds vector::max_size()");
    }
    cells_.assign(totalCells, airState().id());
  }

  FixedGridWorld(const FixedGridWorld &) = delete;
  FixedGridWorld &operator=(const FixedGridWorld &) = delete;
  FixedGridWorld(FixedGridWorld &&) = delete;
  FixedGridWorld &operator=(FixedGridWorld &&) = delete;

  [[nodiscard]] static constexpr std::size_t sizeX() noexcept { return SizeX; }
  [[nodiscard]] static constexpr std::size_t sizeZ() noexcept { return SizeZ; }
  [[nodiscard]] int minY() const noexcept { return minY_; }
  [[nodiscard]] int maxY() const noexcept { return maxY_; }
  [[nodiscard]] int originX() const noexcept { return originX_; }
  [[nodiscard]] int originZ() const noexcept { return originZ_; }
  [[nodiscard]] std::size_t height() const noexcept { return height_; }

  [[nodiscard]] bool inBounds(Pos p) const noexcept {
    if (p.y < minY_ || p.y >= maxY_) {
      return false;
    }
    const std::int64_t dx =
        static_cast<std::int64_t>(p.x) - static_cast<std::int64_t>(originX_);
    const std::int64_t dz =
        static_cast<std::int64_t>(p.z) - static_cast<std::int64_t>(originZ_);
    if (dx < 0 || dz < 0) {
      return false;
    }
    return static_cast<std::uint64_t>(dx) < SizeX &&
           static_cast<std::uint64_t>(dz) < SizeZ;
  }

  [[nodiscard]] bool isLoaded(Pos p) const noexcept { return inBounds(p); }

  [[nodiscard]] BlockState getBlock(Pos p) const noexcept {
    if (!inBounds(p)) {
      return airState();
    }
    return BlockState::fromId(cells_[cellIndex(p)]);
  }

  bool rawSetBlock(Pos p, BlockState state) {
    if (!inBounds(p)) {
      return false;
    }
    cells_[cellIndex(p)] = state.id();
    return true;
  }

  bool setBlock(Pos p, BlockState state, int flags = BlockUpdateFlags::kAll,
                int limit = 512) {
    MutationHooks hooks{*this};
    static_assert(BlockMutationHooks<MutationHooks>);
    return executeSetBlock(hooks, p, state, flags, limit);
  }

  [[nodiscard]] bool isHandlingTick() const noexcept { return handlingTick_; }

  [[nodiscard]] bool hasTag(const BlockState &s, BlockTag tag) const noexcept {
    switch (tag) {
    case BlockTag::Rails:
      return isRailBlock(s);
    case BlockTag::Fire:
      return s.is(Blocks::FIRE) || s.is(Blocks::SOUL_FIRE);
    case BlockTag::Fences:
      return s.block().isFence();
    case BlockTag::WoodenFences:
      return s.block().isFence() && !s.is(Blocks::NETHER_BRICK_FENCE);
    case BlockTag::Walls:
      return s.block().isWall();
    case BlockTag::WallPostOverride:
      return (s.block().isSign() &&
              !s.shortName().ends_with("hanging_sign")) ||
             s.block().isBanner() || s.block().isPressurePlate() ||
             s.is(Blocks::TORCH) || s.is(Blocks::REDSTONE_TORCH) ||
             s.is(Blocks::SOUL_TORCH) || s.is(Blocks::COPPER_TORCH) ||
             s.is(Blocks::TRIPWIRE) || s.is(Blocks::CACTUS_FLOWER);
    case BlockTag::UnstableBottomCenter:
      return s.block().isFenceGate();
    case BlockTag::AllSigns:
      return s.block().isSign();
    case BlockTag::AllHangingSigns:
      return s.block().isSign() && s.shortName().ends_with("_hanging_sign");
    case BlockTag::WallHangingSigns:
      return s.block().isSign() &&
             s.shortName().ends_with("_wall_hanging_sign");
    case BlockTag::CeilingHangingSigns:
      return s.block().isSign() && s.shortName().ends_with("_hanging_sign") &&
             !s.shortName().ends_with("_wall_hanging_sign");
    case BlockTag::WallSigns:
      return s.block().isSign() && s.shortName().ends_with("_wall_sign");
    case BlockTag::StandingSigns:
      return s.block().isSign() && s.shortName().ends_with("_sign") &&
             !s.shortName().ends_with("_wall_sign") &&
             !s.shortName().ends_with("_hanging_sign");
    case BlockTag::Signs:
      return s.block().isSign() && !s.shortName().ends_with("_hanging_sign");
    case BlockTag::Banners:
      return s.block().isBanner();
    case BlockTag::Doors:
      return s.block().isDoor();
    case BlockTag::WoodenDoors:
      return s.block().isDoor() && !s.is(Blocks::IRON_DOOR) &&
             !s.shortName().ends_with("copper_door");
    case BlockTag::Trapdoors:
      return s.block().isTrapdoor();
    case BlockTag::WoodenTrapdoors:
      return s.block().isTrapdoor() && !s.is(Blocks::IRON_TRAPDOOR) &&
             !s.shortName().ends_with("copper_trapdoor");
    case BlockTag::FenceGates:
      return s.block().isFenceGate();
    case BlockTag::Lanterns:
      return s.is(Blocks::LANTERN) || s.is(Blocks::SOUL_LANTERN) ||
             s.shortName().ends_with("copper_lantern");
    case BlockTag::CopperGolemStatues:
      return s.shortName().ends_with("copper_golem_statue");
    case BlockTag::LightningRods:
      return s.shortName().ends_with("lightning_rod");
    case BlockTag::ConcretePowder:
      return s.shortName().ends_with("_concrete_powder");
    case BlockTag::Candles:
      return s.block().isCandle();
    case BlockTag::CandleCakes:
      return s.block().isCandleCake();
    case BlockTag::Buttons:
      return s.block().isButton();
    case BlockTag::PressurePlates:
      return s.block().isPressurePlate();
    case BlockTag::Slabs:
      return s.block().isSlab();
    case BlockTag::Stairs:
      return s.block().isStairs();
    case BlockTag::WoolCarpets:
      return s.block().isCarpet() && !s.is(Blocks::MOSS_CARPET) &&
             !s.is(Blocks::PALE_MOSS_CARPET);
    case BlockTag::Beds:
      return s.block().isBed();
    case BlockTag::Bars:
      return s.block().isIronBars() &&
             (s.is(Blocks::IRON_BARS) || s.shortName().ends_with("copper_bars"));
    case BlockTag::Leaves:
      return s.block().isLeaves();
    case BlockTag::Replaceable:
      return s.block().metadata().replaceable;
    case BlockTag::CoralBlocks:
      return s.is(Blocks::TUBE_CORAL_BLOCK) ||
             s.is(Blocks::BRAIN_CORAL_BLOCK) ||
             s.is(Blocks::BUBBLE_CORAL_BLOCK) ||
             s.is(Blocks::FIRE_CORAL_BLOCK) || s.is(Blocks::HORN_CORAL_BLOCK);
    case BlockTag::CoralPlants:
      return s.is(Blocks::TUBE_CORAL) || s.is(Blocks::BRAIN_CORAL) ||
             s.is(Blocks::BUBBLE_CORAL) || s.is(Blocks::FIRE_CORAL) ||
             s.is(Blocks::HORN_CORAL);
    case BlockTag::Corals:
      return hasTag(s, BlockTag::CoralPlants) ||
             s.is(Blocks::TUBE_CORAL_FAN) || s.is(Blocks::BRAIN_CORAL_FAN) ||
             s.is(Blocks::BUBBLE_CORAL_FAN) || s.is(Blocks::FIRE_CORAL_FAN) ||
             s.is(Blocks::HORN_CORAL_FAN);
    case BlockTag::WallCorals:
      return s.is(Blocks::TUBE_CORAL_WALL_FAN) ||
             s.is(Blocks::BRAIN_CORAL_WALL_FAN) ||
             s.is(Blocks::BUBBLE_CORAL_WALL_FAN) ||
             s.is(Blocks::FIRE_CORAL_WALL_FAN) ||
             s.is(Blocks::HORN_CORAL_WALL_FAN);
    case BlockTag::InfiniburnOverworld:
      return s.is(Blocks::NETHERRACK) || s.is(Blocks::MAGMA_BLOCK);
    case BlockTag::SoulFireBaseBlocks:
      return s.is(Blocks::SOUL_SAND) || s.is(Blocks::SOUL_SOIL);
    case BlockTag::Ice:
      return s.is(Blocks::ICE) || s.is(Blocks::PACKED_ICE) ||
             s.is(Blocks::BLUE_ICE) || s.is(Blocks::FROSTED_ICE);
    case BlockTag::Sand:
      return s.is(Blocks::SAND) || s.is(Blocks::RED_SAND) ||
             s.is(Blocks::SUSPICIOUS_SAND);
    case BlockTag::CannotSupportSeagrass:
      return s.is(Blocks::MAGMA_BLOCK);
    case BlockTag::CannotSupportKelp:
      return s.is(Blocks::MAGMA_BLOCK);
    case BlockTag::EnablesBubbleColumnPushUp:
      return s.is(Blocks::SOUL_SAND);
    case BlockTag::EnablesBubbleColumnDragDown:
      return s.is(Blocks::MAGMA_BLOCK);
    case BlockTag::SupportsBigDripleaf:
      return s.is(Blocks::CLAY) || s.is(Blocks::COARSE_DIRT) ||
             s.is(Blocks::DIRT) || s.is(Blocks::FARMLAND) ||
             s.is(Blocks::GRASS_BLOCK) || s.is(Blocks::MOSS_BLOCK) ||
             s.is(Blocks::MUD) || s.is(Blocks::MUDDY_MANGROVE_ROOTS) ||
             s.is(Blocks::MYCELIUM) || s.is(Blocks::PODZOL) ||
             s.is(Blocks::ROOTED_DIRT);
    case BlockTag::SupportsSmallDripleaf:
      return s.is(Blocks::CLAY) || s.is(Blocks::MOSS_BLOCK);
    case BlockTag::SnifferEggHatchBoost:
      return s.is(Blocks::MOSS_BLOCK);
    case BlockTag::CannotSupportSnowLayer:
      return s.is(Blocks::BARRIER) || s.is(Blocks::ICE) ||
             s.is(Blocks::PACKED_ICE);
    case BlockTag::SupportOverrideSnowLayer:
      return s.is(Blocks::HONEY_BLOCK) || s.is(Blocks::MUD) ||
             s.is(Blocks::SOUL_SAND);
    case BlockTag::Portals:
      return s.is(Blocks::NETHER_PORTAL) || s.is(Blocks::END_PORTAL) ||
             s.is(Blocks::END_GATEWAY);
    case BlockTag::CopperChests:
      return s.is(Blocks::COPPER_CHEST) ||
             s.is(Blocks::EXPOSED_COPPER_CHEST) ||
             s.is(Blocks::WEATHERED_COPPER_CHEST) ||
             s.is(Blocks::OXIDIZED_COPPER_CHEST) ||
             s.is(Blocks::WAXED_COPPER_CHEST) ||
             s.is(Blocks::WAXED_EXPOSED_COPPER_CHEST) ||
             s.is(Blocks::WAXED_WEATHERED_COPPER_CHEST) ||
             s.is(Blocks::WAXED_OXIDIZED_COPPER_CHEST);
    case BlockTag::SupportsFrogspawn:
      return false;
    case BlockTag::Dirt:
      return s.is(Blocks::COARSE_DIRT) || s.is(Blocks::DIRT) ||
             s.is(Blocks::ROOTED_DIRT);
    case BlockTag::JungleLogs:
      return s.is(Blocks::JUNGLE_LOG) || s.is(Blocks::JUNGLE_WOOD) ||
             s.is(Blocks::STRIPPED_JUNGLE_LOG) ||
             s.is(Blocks::STRIPPED_JUNGLE_WOOD);
    case BlockTag::Logs:
    case BlockTag::PreventsNearbyLeafDecay:
      return isLogOrStemBlock(s);
    case BlockTag::Snow:
      return s.is(Blocks::POWDER_SNOW) || s.is(Blocks::SNOW) ||
             s.is(Blocks::SNOW_BLOCK);
    case BlockTag::SupportsVegetation:
      return isSupportsVegetationBlock(s);
    case BlockTag::SupportsDryVegetation:
      return isSupportsVegetationBlock(s) || hasTag(s, BlockTag::Sand) ||
             isTerracottaBlock(s);
    case BlockTag::SupportsAzalea:
    case BlockTag::SupportsMangrovePropagule:
      return isSupportsVegetationBlock(s) || s.is(Blocks::CLAY);
    case BlockTag::SupportsWitherRose:
      return isSupportsVegetationBlock(s) || s.is(Blocks::NETHERRACK) ||
             s.is(Blocks::SOUL_SAND) || s.is(Blocks::SOUL_SOIL);
    case BlockTag::SupportsCrimsonRoots:
    case BlockTag::SupportsWarpedRoots:
    case BlockTag::SupportsNetherSprouts:
    case BlockTag::SupportsCrimsonFungus:
    case BlockTag::SupportsWarpedFungus:
      return isSupportsVegetationBlock(s) || s.is(Blocks::CRIMSON_NYLIUM) ||
             s.is(Blocks::WARPED_NYLIUM) || s.is(Blocks::SOUL_SOIL);
    case BlockTag::SupportsCrops:
    case BlockTag::SupportsMelonStem:
    case BlockTag::SupportsPumpkinStem:
    case BlockTag::GrowsCrops:
      return s.is(Blocks::FARMLAND);
    case BlockTag::SupportsNetherWart:
      return s.is(Blocks::SOUL_SAND);
    case BlockTag::SupportsCocoa:
      return hasTag(s, BlockTag::JungleLogs);
    case BlockTag::SupportsChorusPlant:
    case BlockTag::SupportsChorusFlower:
      return s.is(Blocks::END_STONE);
    case BlockTag::SupportsBamboo:
      return isSupportsVegetationBlock(s) || hasTag(s, BlockTag::Sand) ||
             s.is(Blocks::BAMBOO) || s.is(Blocks::BAMBOO_SAPLING) ||
             s.is(Blocks::GRAVEL) || s.is(Blocks::SUSPICIOUS_GRAVEL);
    case BlockTag::SupportsCactus:
      return hasTag(s, BlockTag::Sand);
    case BlockTag::SupportsSugarCane:
      return isSupportsVegetationBlock(s) || hasTag(s, BlockTag::Sand);
    case BlockTag::SupportsSugarCaneAdjacently:
      return s.is(Blocks::FROSTED_ICE);
    case BlockTag::SupportsLilyPad:
      return s.is(Blocks::ICE) || s.is(Blocks::FROSTED_ICE);
    case BlockTag::SupportsHangingMangrovePropagule:
      return s.is(Blocks::MANGROVE_LEAVES);
    case BlockTag::SupportOverrideCactusFlower:
      return s.is(Blocks::CACTUS) || s.is(Blocks::FARMLAND);
    case BlockTag::OverridesMushroomLightRequirement:
      return s.is(Blocks::CRIMSON_NYLIUM) || s.is(Blocks::WARPED_NYLIUM) ||
             s.is(Blocks::MYCELIUM) || s.is(Blocks::PODZOL);
    case BlockTag::MaintainsFarmland:
      return s.block().isFenceGate() || s.is(Blocks::MOVING_PISTON) ||
             s.is(Blocks::BEETROOTS) || s.is(Blocks::CARROTS) ||
             s.is(Blocks::POTATOES) || s.is(Blocks::WHEAT) ||
             s.is(Blocks::TORCHFLOWER) || s.is(Blocks::TORCHFLOWER_CROP) ||
             s.is(Blocks::PITCHER_CROP) || s.is(Blocks::MELON_STEM) ||
             s.is(Blocks::PUMPKIN_STEM) ||
             s.is(Blocks::ATTACHED_MELON_STEM) ||
             s.is(Blocks::ATTACHED_PUMPKIN_STEM);
    case BlockTag::Nylium:
      return s.is(Blocks::CRIMSON_NYLIUM) || s.is(Blocks::WARPED_NYLIUM);
    case BlockTag::BaseStoneOverworld:
      return s.is(Blocks::ANDESITE) || s.is(Blocks::DEEPSLATE) ||
             s.is(Blocks::DIORITE) || s.is(Blocks::GRANITE) ||
             s.is(Blocks::STONE) || s.is(Blocks::TUFF);
    default:
      return false;
    }
  }

  [[nodiscard]] std::optional<bool> hasBlockTag(const BlockState &s,
                                                std::string_view tag) const noexcept {
    if (tag == "minecraft:rails")
      return hasTag(s, BlockTag::Rails);
    if (tag == "minecraft:fire")
      return hasTag(s, BlockTag::Fire);
    if (tag == "minecraft:fences")
      return hasTag(s, BlockTag::Fences);
    if (tag == "minecraft:wooden_fences")
      return hasTag(s, BlockTag::WoodenFences);
    if (tag == "minecraft:walls")
      return hasTag(s, BlockTag::Walls);
    if (tag == "minecraft:wall_post_override")
      return hasTag(s, BlockTag::WallPostOverride);
    if (tag == "minecraft:unstable_bottom_center")
      return hasTag(s, BlockTag::UnstableBottomCenter);
    if (tag == "minecraft:all_signs")
      return hasTag(s, BlockTag::AllSigns);
    if (tag == "minecraft:all_hanging_signs")
      return hasTag(s, BlockTag::AllHangingSigns);
    if (tag == "minecraft:wall_hanging_signs")
      return hasTag(s, BlockTag::WallHangingSigns);
    if (tag == "minecraft:ceiling_hanging_signs")
      return hasTag(s, BlockTag::CeilingHangingSigns);
    if (tag == "minecraft:wall_signs")
      return hasTag(s, BlockTag::WallSigns);
    if (tag == "minecraft:standing_signs")
      return hasTag(s, BlockTag::StandingSigns);
    if (tag == "minecraft:signs")
      return hasTag(s, BlockTag::Signs);
    if (tag == "minecraft:banners")
      return hasTag(s, BlockTag::Banners);
    if (tag == "minecraft:doors")
      return hasTag(s, BlockTag::Doors);
    if (tag == "minecraft:wooden_doors")
      return hasTag(s, BlockTag::WoodenDoors);
    if (tag == "minecraft:trapdoors")
      return hasTag(s, BlockTag::Trapdoors);
    if (tag == "minecraft:wooden_trapdoors")
      return hasTag(s, BlockTag::WoodenTrapdoors);
    if (tag == "minecraft:fence_gates")
      return hasTag(s, BlockTag::FenceGates);
    if (tag == "minecraft:lanterns")
      return hasTag(s, BlockTag::Lanterns);
    if (tag == "minecraft:copper_golem_statues")
      return hasTag(s, BlockTag::CopperGolemStatues);
    if (tag == "minecraft:lightning_rods")
      return hasTag(s, BlockTag::LightningRods);
    if (tag == "minecraft:concrete_powder")
      return hasTag(s, BlockTag::ConcretePowder);
    if (tag == "minecraft:candles")
      return hasTag(s, BlockTag::Candles);
    if (tag == "minecraft:candle_cakes")
      return hasTag(s, BlockTag::CandleCakes);
    if (tag == "minecraft:buttons")
      return hasTag(s, BlockTag::Buttons);
    if (tag == "minecraft:pressure_plates")
      return hasTag(s, BlockTag::PressurePlates);
    if (tag == "minecraft:slabs")
      return hasTag(s, BlockTag::Slabs);
    if (tag == "minecraft:stairs")
      return hasTag(s, BlockTag::Stairs);
    if (tag == "minecraft:wool_carpets")
      return hasTag(s, BlockTag::WoolCarpets);
    if (tag == "minecraft:beds")
      return hasTag(s, BlockTag::Beds);
    if (tag == "minecraft:bars")
      return hasTag(s, BlockTag::Bars);
    if (tag == "minecraft:leaves")
      return hasTag(s, BlockTag::Leaves);
    if (tag == "minecraft:replaceable")
      return hasTag(s, BlockTag::Replaceable);
    if (tag == "minecraft:coral_blocks")
      return hasTag(s, BlockTag::CoralBlocks);
    if (tag == "minecraft:coral_plants")
      return hasTag(s, BlockTag::CoralPlants);
    if (tag == "minecraft:corals")
      return hasTag(s, BlockTag::Corals);
    if (tag == "minecraft:wall_corals")
      return hasTag(s, BlockTag::WallCorals);
    if (tag == "minecraft:infiniburn_overworld")
      return hasTag(s, BlockTag::InfiniburnOverworld);
    if (tag == "minecraft:soul_fire_base_blocks")
      return hasTag(s, BlockTag::SoulFireBaseBlocks);
    if (tag == "minecraft:ice")
      return hasTag(s, BlockTag::Ice);
    if (tag == "minecraft:sand")
      return hasTag(s, BlockTag::Sand);
    if (tag == "minecraft:cannot_support_seagrass")
      return hasTag(s, BlockTag::CannotSupportSeagrass);
    if (tag == "minecraft:cannot_support_kelp")
      return hasTag(s, BlockTag::CannotSupportKelp);
    if (tag == "minecraft:enables_bubble_column_push_up")
      return hasTag(s, BlockTag::EnablesBubbleColumnPushUp);
    if (tag == "minecraft:enables_bubble_column_drag_down")
      return hasTag(s, BlockTag::EnablesBubbleColumnDragDown);
    if (tag == "minecraft:supports_big_dripleaf")
      return hasTag(s, BlockTag::SupportsBigDripleaf);
    if (tag == "minecraft:supports_small_dripleaf")
      return hasTag(s, BlockTag::SupportsSmallDripleaf);
    if (tag == "minecraft:sniffer_egg_hatch_boost")
      return hasTag(s, BlockTag::SnifferEggHatchBoost);
    if (tag == "minecraft:cannot_support_snow_layer")
      return hasTag(s, BlockTag::CannotSupportSnowLayer);
    if (tag == "minecraft:support_override_snow_layer")
      return hasTag(s, BlockTag::SupportOverrideSnowLayer);
    if (tag == "minecraft:portals")
      return hasTag(s, BlockTag::Portals);
    if (tag == "minecraft:copper_chests")
      return hasTag(s, BlockTag::CopperChests);
    if (tag == "minecraft:supports_frogspawn")
      return hasTag(s, BlockTag::SupportsFrogspawn);
    if (tag == "minecraft:dirt")
      return hasTag(s, BlockTag::Dirt);
    if (tag == "minecraft:jungle_logs")
      return hasTag(s, BlockTag::JungleLogs);
    if (tag == "minecraft:logs")
      return hasTag(s, BlockTag::Logs);
    if (tag == "minecraft:prevents_nearby_leaf_decay")
      return hasTag(s, BlockTag::PreventsNearbyLeafDecay);
    if (tag == "minecraft:snow")
      return hasTag(s, BlockTag::Snow);
    if (tag == "minecraft:supports_vegetation")
      return hasTag(s, BlockTag::SupportsVegetation);
    if (tag == "minecraft:supports_dry_vegetation")
      return hasTag(s, BlockTag::SupportsDryVegetation);
    if (tag == "minecraft:supports_azalea")
      return hasTag(s, BlockTag::SupportsAzalea);
    if (tag == "minecraft:supports_wither_rose")
      return hasTag(s, BlockTag::SupportsWitherRose);
    if (tag == "minecraft:supports_crimson_roots")
      return hasTag(s, BlockTag::SupportsCrimsonRoots);
    if (tag == "minecraft:supports_warped_roots")
      return hasTag(s, BlockTag::SupportsWarpedRoots);
    if (tag == "minecraft:supports_nether_sprouts")
      return hasTag(s, BlockTag::SupportsNetherSprouts);
    if (tag == "minecraft:supports_crimson_fungus")
      return hasTag(s, BlockTag::SupportsCrimsonFungus);
    if (tag == "minecraft:supports_warped_fungus")
      return hasTag(s, BlockTag::SupportsWarpedFungus);
    if (tag == "minecraft:supports_crops")
      return hasTag(s, BlockTag::SupportsCrops);
    if (tag == "minecraft:supports_melon_stem")
      return hasTag(s, BlockTag::SupportsMelonStem);
    if (tag == "minecraft:supports_pumpkin_stem")
      return hasTag(s, BlockTag::SupportsPumpkinStem);
    if (tag == "minecraft:grows_crops")
      return hasTag(s, BlockTag::GrowsCrops);
    if (tag == "minecraft:supports_nether_wart")
      return hasTag(s, BlockTag::SupportsNetherWart);
    if (tag == "minecraft:supports_cocoa")
      return hasTag(s, BlockTag::SupportsCocoa);
    if (tag == "minecraft:supports_chorus_plant")
      return hasTag(s, BlockTag::SupportsChorusPlant);
    if (tag == "minecraft:supports_chorus_flower")
      return hasTag(s, BlockTag::SupportsChorusFlower);
    if (tag == "minecraft:supports_bamboo")
      return hasTag(s, BlockTag::SupportsBamboo);
    if (tag == "minecraft:supports_cactus")
      return hasTag(s, BlockTag::SupportsCactus);
    if (tag == "minecraft:supports_sugar_cane")
      return hasTag(s, BlockTag::SupportsSugarCane);
    if (tag == "minecraft:supports_sugar_cane_adjacently")
      return hasTag(s, BlockTag::SupportsSugarCaneAdjacently);
    if (tag == "minecraft:supports_lily_pad")
      return hasTag(s, BlockTag::SupportsLilyPad);
    if (tag == "minecraft:supports_mangrove_propagule")
      return hasTag(s, BlockTag::SupportsMangrovePropagule);
    if (tag == "minecraft:supports_hanging_mangrove_propagule")
      return hasTag(s, BlockTag::SupportsHangingMangrovePropagule);
    if (tag == "minecraft:support_override_cactus_flower")
      return hasTag(s, BlockTag::SupportOverrideCactusFlower);
    if (tag == "minecraft:overrides_mushroom_light_requirement")
      return hasTag(s, BlockTag::OverridesMushroomLightRequirement);
    if (tag == "minecraft:maintains_farmland")
      return hasTag(s, BlockTag::MaintainsFarmland);
    if (tag == "minecraft:nylium")
      return hasTag(s, BlockTag::Nylium);
    if (tag == "minecraft:base_stone_overworld")
      return hasTag(s, BlockTag::BaseStoneOverworld);
    return std::nullopt;
  }

  [[nodiscard]] bool isSignalSource(const BlockState &s) const {
    return behaviours_.isSignalSource(*this, s, unavailablePolicy_);
  }

  void affectNeighborsAfterRemoval(Pos p, const BlockState &old,
                                   bool movedByPiston) {
    behaviours_.affectNeighborsAfterRemoval(*this, p, old, movedByPiston,
                                            unavailablePolicy_);
  }

  BlockState updateFromNeighbourShapes(Pos p, const BlockState &input) {
    BlockState state = input;
    for (const Direction d : kShapeUpdateOrder) {
      const Pos neighborPos = p.relative(d);
      state = updateShapeState(p, state, d, neighborPos, getBlock(neighborPos));
    }
    return state;
  }

  // ---- Moving Piston Block Entities ----
  [[nodiscard]] std::shared_ptr<GridPistonEntity>
  pistonEntityAt(Pos p) const {
    if (auto it = pistonEntities_.find(p); it != pistonEntities_.end()) {
      return it->second;
    }
    return nullptr;
  }

  void emplacePistonEntity(Pos p, BlockState s, Direction d, bool extending,
                           bool source) {
    auto entity = std::make_shared<GridPistonEntity>(
        GridPistonEntity{p, std::move(s), d, extending, source});
    if (auto it = pistonEntities_.find(p); it != pistonEntities_.end()) {
      if (it->second) {
        it->second->removed = true;
      }
      it->second = entity;
    } else {
      pistonEntities_.emplace(p, entity);
    }
    auto &tickers = blockEntityTickers_;
    if (auto sit = tickers.pistonTickerSlots.find(p);
        sit != tickers.pistonTickerSlots.end()) {
      sit->second->entity = std::move(entity);
      sit->second->removed = false;
      return;
    }
    auto slot = std::make_unique<GridPistonTickerSlot>();
    slot->pos = p;
    slot->entity = std::move(entity);
    GridPistonTickerSlot *raw = slot.get();
    tickers.pistonTickerSlots[p] = raw;
    (tickers.tickingPistonBlockEntities ? tickers.pendingPistonTickers
                                        : tickers.pistonTickers)
        .push_back(std::move(slot));
  }

  void removePistonEntity(Pos p) {
    if (auto it = pistonEntities_.find(p); it != pistonEntities_.end()) {
      if (it->second) {
        it->second->removed = true;
      }
      pistonEntities_.erase(it);
    }
    auto &tickers = blockEntityTickers_;
    if (auto sit = tickers.pistonTickerSlots.find(p);
        sit != tickers.pistonTickerSlots.end()) {
      sit->second->removed = true;
      tickers.pistonTickerSlots.erase(sit);
    }
  }

  void mergePendingPistonTickers() {
    auto &tickers = blockEntityTickers_;
    if (tickers.pendingPistonTickers.empty()) {
      return;
    }
    tickers.pistonTickers.reserve(tickers.pistonTickers.size() +
                                  tickers.pendingPistonTickers.size());
    for (auto &slot : tickers.pendingPistonTickers) {
      tickers.pistonTickers.push_back(std::move(slot));
    }
    tickers.pendingPistonTickers.clear();
  }

  void sweepPistonTickers() {
    auto &tickers = blockEntityTickers_;
    std::erase_if(tickers.pistonTickers,
                  [](const std::unique_ptr<GridPistonTickerSlot> &slot) {
                    return !slot || slot->removed;
                  });
  }

  [[nodiscard]] GridBlockEntityTickerManager &blockEntityTickers() noexcept {
    return blockEntityTickers_;
  }

  [[nodiscard]] std::size_t pistonEntityCount() const noexcept {
    return pistonEntities_.size();
  }

  [[nodiscard]] const PosMap<std::shared_ptr<GridPistonEntity>> &
  pistonEntities() const noexcept {
    return pistonEntities_;
  }

  // ---- Lightweight Grid Entities (E1 EntityTickList + E3 EntitySpatialIndex) ----
  GridEntity *addGridEntity(GridEntity entity) {
    auto ptr = std::make_unique<GridEntity>(std::move(entity));
    ptr->id = nextEntityId_++;
    GridEntity *raw = ptr.get();
    entities_.push_back(std::move(ptr));
    activeEntities_.add(raw->id, raw);
    const std::uint64_t secKey = entitySectionKey(raw->position);
    entitySpatial_.setChunkVisibility(sectionKeyX(secKey), sectionKeyZ(secKey),
                                      EntitySectionVisibility::Ticking);
    entitySpatial_.addEntity(*raw, secKey);
    return raw;
  }

  void synchronizeEntityAfterMove(GridEntity &entity, const Vec3 &) {
    if (entity.removed) {
      detachEntitySpatial(entity);
      return;
    }
    const std::uint64_t newKey = entitySectionKey(entity.position);
    if (entity.spatialBucket != nullptr && entity.spatialSectionKey == newKey) {
      const std::size_t idx = entity.spatialSlotIndex;
      if (idx < entity.spatialBucket->boxes.size() &&
          entity.spatialBucket->entities[idx] == &entity) {
        entity.spatialBucket->boxes[idx] = entity.boundingBox();
        entity.spatialBucket->posXZ[idx] = {entity.position.x,
                                            entity.position.z};
      }
      return;
    }
    detachEntitySpatial(entity);
    entitySpatial_.setChunkVisibility(sectionKeyX(newKey), sectionKeyZ(newKey),
                                      EntitySectionVisibility::Ticking);
    entitySpatial_.addEntity(entity, newKey);
  }

  [[nodiscard]] std::vector<GridEntity *> entitiesIn(const Aabb &box) {
    std::vector<GridEntity *> out;
    if (activeEntities_.empty()) {
      return out;
    }
    entitySpatial_.forEachAccessibleNonEmptySection(
        box, [&](const GridEntityBucket &bucket) {
          for (std::size_t i = 0; i < bucket.entities.size(); ++i) {
            GridEntity *e = bucket.entities[i];
            if (e && !e->removed && bucket.boxes[i].intersects(box)) {
              out.push_back(e);
            }
          }
        });
    return out;
  }

  bool spawnPrimedTntOnly(Pos pos, int fuse = 80) {
    if (!rules.tntExplodes) {
      return false;
    }
    const Vec3 spawnPos{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5};
    const double rot = random.nextDouble() * std::numbers::pi * 2.0;
    const Vec3 motion{-std::sin(rot) * 0.02, 0.2, -std::cos(rot) * 0.02};
    addGridEntity(GridEntity::makePrimedTnt(spawnPos, motion, fuse));
    return true;
  }

  bool primeTntBlock(Pos pos) {
    if (!spawnPrimedTntOnly(pos, 80)) {
      return false;
    }
    setBlock(pos, airState(), 3);
    return true;
  }

  void spawnFallingBlock(Pos pos, const BlockState &s) {
    const FluidState fs = fluidStateOf(s);
    BlockState fallen = s;
    if (waterloggedOf(fallen)) {
      fallen = fallen.with(PropertyKind::Waterlogged, std::uint8_t{0});
    }
    setBlock(pos,
             fs.getType().isEmpty() ? airState()
                                    : fs.getType().createLegacyBlock(fs),
             3);
    addGridEntity(GridEntity::makeFallingBlock(
        {pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5},
        std::move(fallen)));
  }

  void explodeGrid(GridEntity *source, Vec3 center, float radius) {
    explodeGridT(*this, source, center, radius);
  }

  [[nodiscard]] std::size_t gridEntityCount() const noexcept {
    return activeEntities_.size();
  }

  [[nodiscard]] const std::vector<std::unique_ptr<GridEntity>> &
  gridEntities() const noexcept {
    return entities_;
  }

  bool removeBlock(Pos p, bool movedByPiston = false) {
    const FluidState fluidState = fluidStateOf(getBlock(p));
    return setBlock(p, fluidState.getType().createLegacyBlock(fluidState),
                    BlockUpdateFlags::kAll |
                        (movedByPiston ? BlockUpdateFlags::kMovedByPiston : 0));
  }

  void updateOrDestroy(Pos p, const BlockState &oldState,
                       const BlockState &newState, int flags, int limit) {
    UpdateOrDestroyHooksAdapter hooks{*this};
    static_assert(UpdateOrDestroyHooks<UpdateOrDestroyHooksAdapter>);
    executeUpdateOrDestroy(hooks, p, oldState, newState, flags, limit);
  }

  void neighborChanged(Pos p, const BlockRef &source) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.simpleNeighborUpdate(hooks, p, source);
  }

  void neighborChanged(const BlockState &state, Pos p, const BlockRef &source,
                       bool movedByPiston = false) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.fullNeighborUpdate(hooks, state, p, source,
                                        movedByPiston);
  }

  void updateNeighborsAt(Pos p, const BlockRef &source,
                         std::optional<Direction> skip = std::nullopt) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.multiNeighborUpdate(hooks, p, source, skip);
  }

  void updateNeighborsAtExceptFromFacing(Pos p, const BlockRef &source,
                                         Direction skip) {
    updateNeighborsAt(p, source, skip);
  }

  void updateNeighbourForOutputSignal(Pos pos, const BlockRef &changedBlock) {
    for (Direction d : {Direction::North, Direction::East, Direction::South,
                        Direction::West}) {
      Pos rp = pos.relative(d);
      if (!isLoaded(rp)) {
        continue;
      }
      BlockState rs = getBlock(rp);
      if (rs.is(Blocks::COMPARATOR)) {
        neighborChanged(rs, rp, changedBlock, false);
      } else if (isRedstoneConductor(rs)) {
        rp = rp.relative(d);
        if (isLoaded(rp)) {
          rs = getBlock(rp);
          if (rs.is(Blocks::COMPARATOR)) {
            neighborChanged(rs, rp, changedBlock, false);
          }
        }
      }
    }
  }

  void shapeUpdate(Pos p, Direction d, Pos neighborPos,
                   const BlockState &neighbor, int flags, int limit) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.shapeUpdate(hooks, p, d, neighborPos, neighbor, flags,
                                 limit);
  }

  void updateNeighbourShapes(Pos p, const BlockState &state, int flags,
                             int limit) {
    NeighborHooks hooks{*this};
    static_assert(NeighborUpdateHooks<NeighborHooks>);
    neighborUpdater_.updateNeighboursShape(hooks, p, state, flags, limit);
  }

  void updateIndirectNeighbourShapes(Pos p, const BlockState &state, int flags,
                                     int limit) {
    behaviours_.updateIndirectNeighbourShapes(*this, p, state, flags, limit,
                                              unavailablePolicy_);
  }

  void neighborShapeChanged(Pos p, Direction d, Pos neighborPos,
                            const BlockState &neighbor, int flags, int limit) {
    shapeUpdate(p, d, neighborPos, neighbor, flags, limit);
  }

  void scheduleTick(Pos p, const BlockRef &block, int delay,
                    int priority = 0) {
    if (!inBounds(p) || block.empty()) {
      return;
    }
    const std::int64_t delay64 = static_cast<std::int64_t>(delay);
    std::int64_t triggerTime = time_;
    if (delay64 > 0) {
      if (time_ > std::numeric_limits<std::int64_t>::max() - delay64) {
        triggerTime = std::numeric_limits<std::int64_t>::max();
      } else {
        triggerTime = time_ + delay64;
      }
    } else if (delay64 < 0) {
      if (time_ < std::numeric_limits<std::int64_t>::min() - delay64) {
        triggerTime = std::numeric_limits<std::int64_t>::min();
      } else {
        triggerTime = time_ + delay64;
      }
    }
    const std::uint64_t key = chunkKeyForPos(p);
    if (!blockTicks_.hasContainer(key)) {
      blockTicks_.addContainer(key);
    }
    blockTicks_.schedule(
        key,
        ScheduledTick{p, block, triggerTime, priority, nextSubTickCount()},
        block.block());
  }

  [[nodiscard]] bool hasScheduledTick(Pos p, const BlockRef &block) const {
    if (!inBounds(p)) {
      return false;
    }
    return blockTicks_.has(chunkKeyForPos(p), p, block.block());
  }

  [[nodiscard]] bool willTickThisTick(Pos p, const BlockRef &block) const {
    return blockTicks_.willTickThisTick(p, block.block());
  }

  [[nodiscard]] std::size_t scheduledTickCount() const {
    return blockTicks_.count();
  }

  [[nodiscard]] std::vector<ScheduledTick> scheduledTicks() const {
    std::vector<ScheduledTick> out;
    out.reserve(blockTicks_.count());
    blockTicks_.containers.forEach(
        [&](std::uint64_t, const ChunkTicksOf<Block> *chunk) {
          if (!chunk) {
            return;
          }
          for (const auto &e : chunk->heap) {
            out.push_back(ScheduledTick{
                unpackTickPos(e.packedPos),
                e.target ? BlockRef{*e.target} : BlockRef{},
                e.trigger,
                e.priority,
                e.order,
            });
          }
        });
    return out;
  }

  bool scheduleFluidTick(Pos p, const FluidRef &fluid, int delay,
                         int priority = 0) {
    if (!inBounds(p) || fluid.empty() || !fluid.fluid()) {
      return false;
    }
    const std::int64_t delay64 = static_cast<std::int64_t>(delay);
    std::int64_t triggerTime = time_;
    if (delay64 > 0) {
      if (time_ > std::numeric_limits<std::int64_t>::max() - delay64) {
        triggerTime = std::numeric_limits<std::int64_t>::max();
      } else {
        triggerTime = time_ + delay64;
      }
    } else if (delay64 < 0) {
      if (time_ < std::numeric_limits<std::int64_t>::min() - delay64) {
        triggerTime = std::numeric_limits<std::int64_t>::min();
      } else {
        triggerTime = time_ + delay64;
      }
    }
    const std::uint64_t key = chunkKeyForPos(p);
    if (!fluidTicks_.hasContainer(key)) {
      fluidTicks_.addContainer(key);
    }
    return fluidTicks_.schedule(
        key,
        ScheduledTick{p, BlockRef{}, triggerTime, priority,
                      nextSubTickCount()},
        fluid.fluid());
  }

  [[nodiscard]] bool hasScheduledFluidTick(Pos p, const FluidRef &fluid) const {
    if (!inBounds(p) || fluid.empty()) {
      return false;
    }
    return fluidTicks_.has(chunkKeyForPos(p), p, fluid.fluid());
  }

  [[nodiscard]] std::size_t fluidTickCount() const {
    return fluidTicks_.count();
  }

  [[nodiscard]] std::vector<std::pair<ScheduledTick, FluidRef>>
  scheduledFluidTicks() const {
    std::vector<std::uint64_t> keys;
    keys.reserve(fluidTicks_.containers.size());
    fluidTicks_.containers.forEach(
        [&](std::uint64_t key, const ChunkTicksOf<Fluid> *) {
          keys.push_back(key);
        });
    std::sort(keys.begin(), keys.end());
    std::vector<std::pair<ScheduledTick, FluidRef>> out;
    out.reserve(fluidTicks_.count());
    for (const auto key : keys) {
      auto ordered = (*fluidTicks_.containers.find(key))->heap;
      std::sort(ordered.begin(), ordered.end(),
                [](const QueuedTick<Fluid> &x, const QueuedTick<Fluid> &y) {
                  return std::tie(x.trigger, x.priority, x.order) <
                         std::tie(y.trigger, y.priority, y.order);
                });
      for (const auto &e : ordered) {
        out.emplace_back(e.toFluidScheduledTick(), FluidRef(*e.target));
      }
    }
    return out;
  }

  void blockEvent(Pos p, const BlockRef &block, int type, int data) {
    if (!inBounds(p) || block.empty()) {
      return;
    }
    blockEvents_.add(BlockEvent{p, block, type, data});
  }

  [[nodiscard]] std::size_t blockEventCount() const noexcept {
    return blockEvents_.size();
  }

  [[nodiscard]] std::vector<BlockEvent> pendingBlockEvents() const {
    return blockEvents_.snapshot();
  }

  void runEvents() {
    blockEvents_.runEvents(
        [this](Pos pos) { return inBounds(pos); },
        [this](const BlockEvent &e) {
          if (traceUpdates) {
            log.push_back({"block_event", e.pos, e.block.str()});
          }
          const BlockState s = getBlock(e.pos);
          if (e.block.block() != s.blockOrNull()) {
            return false;
          }
          return behaviours_.triggerEvent(*this, e.pos, s, e.type, e.data,
                                          unavailablePolicy_);
        },
        [this](const BlockEvent &e) {
          if (blockEventAcceptedObserver) {
            blockEventAcceptedObserver(e);
          }
        });
  }

  void tick() {
    if (ticking_) {
      throw std::logic_error("nested FixedGridWorld::tick");
    }
    if (time_ == std::numeric_limits<std::int64_t>::max()) {
      throw std::overflow_error("FixedGridWorld::tick gameTime overflow");
    }
    ticking_ = true;
    handlingTick_ = true;
    struct TickGuard {
      bool &tickFlag;
      bool &handlingFlag;
      ~TickGuard() noexcept {
        tickFlag = false;
        handlingFlag = false;
      }
    } guard{ticking_, handlingTick_};
    ++time_;
    if (dayTime_.has_value()) {
      ++(*dayTime_);
    }
    auto readyPred = [this](Pos headPos) -> TickReadyStatus {
      return inBounds(headPos) ? TickReadyStatus::Ready
                               : TickReadyStatus::NotLoaded;
    };
    blockTicks_.tick(
        time_, 65536, readyPred,
        [this](Pos pos, const Block *expected) { tickBlockAt(pos, expected); });
    fluidTicks_.tick(
        time_, 65536, readyPred,
        [this](Pos pos, const Fluid *expected) { tickFluidAt(pos, expected); });
    runEvents();
    handlingTick_ = false;
    tickGridEntities();
    if (!blockEntityTickers_.pistonTickers.empty() ||
        !blockEntityTickers_.pendingPistonTickers.empty()) {
      piston_core::pistonTickBlockEntitiesT(*this);
    }
  }

  [[nodiscard]] std::int64_t gameTime() const noexcept { return time_; }
  void setGameTime(std::int64_t value) noexcept { time_ = value; }

  [[nodiscard]] int getDirectSignal(Pos p, Direction d) const {
    const BlockState s = getBlock(p);
    return behaviours_.getDirectSignal(*this, p, s, d, unavailablePolicy_);
  }

  [[nodiscard]] int getDirectSignalTo(Pos p) const {
    static constexpr std::array<Direction, 6> kDirectOrder{
        Direction::Down,  Direction::Up,   Direction::North,
        Direction::South, Direction::West, Direction::East};
    int signal = 0;
    for (const Direction d : kDirectOrder) {
      if (const auto adj = relativeNoOverflow(p, d)) {
        signal = std::max(signal, getDirectSignal(*adj, d));
        if (signal >= 15) {
          return signal;
        }
      }
    }
    return signal;
  }

  [[nodiscard]] int getSignal(Pos p, Direction d) const {
    const BlockState s = getBlock(p);
    const int signal = behaviours_.getSignal(*this, p, s, d, unavailablePolicy_);
    return isRedstoneConductor(s) ? std::max(signal, getDirectSignalTo(p))
                                  : signal;
  }

  [[nodiscard]] int getBestNeighborSignal(Pos p) const {
    int best = 0;
    for (const Direction d : kNeighborUpdateOrder) {
      const auto adj = relativeNoOverflow(p, d);
      if (!adj) {
        continue;
      }
      const int signal = getSignal(*adj, d);
      if (signal >= 15) {
        return 15;
      }
      if (signal > best) {
        best = signal;
      }
    }
    return best;
  }

  [[nodiscard]] bool hasSignal(Pos p, Direction d) const {
    return getSignal(p, d) > 0;
  }

  [[nodiscard]] int getControlInputSignal(Pos p, Direction d,
                                          bool diodesOnly) const {
    const BlockState state = getBlock(p);
    if (diodesOnly) {
      return redstone_sim::isDiodeBlock(state) ? getDirectSignal(p, d) : 0;
    }
    if (state.is(Blocks::REDSTONE_BLOCK)) {
      return 15;
    }
    if (state.is(Blocks::REDSTONE_WIRE)) {
      return static_cast<int>(propertyValue(state, PropertyKind::Power));
    }
    return isSignalSource(state) ? getDirectSignal(p, d) : 0;
  }

  [[nodiscard]] bool wireShouldSignal() const noexcept {
    return wireShouldSignal_;
  }
  void setWireShouldSignal(bool value) const noexcept {
    wireShouldSignal_ = value;
  }

  [[nodiscard]] std::deque<redstone_sim::GridTorchToggle> &
  recentTorchToggles() noexcept {
    return recentTorchToggles_;
  }

  [[nodiscard]] int comparatorOutput(Pos p) const noexcept {
    if (auto it = comparatorOutputs_.find(p); it != comparatorOutputs_.end()) {
      return it->second;
    }
    return 0;
  }

  void setComparatorOutput(Pos p, int value) { comparatorOutputs_[p] = value; }

  [[nodiscard]] bool hasAnalogOutputSignal(const BlockState &s) const noexcept {
    return behaviours_.hasAnalogOutputSignal(s.block());
  }

  [[nodiscard]] int getAnalogOutputSignal(Pos p, const BlockState &s,
                                          Direction d) {
    return behaviours_.getAnalogOutputSignal(*this, p, s, d,
                                             unavailablePolicy_);
  }

  [[nodiscard]] bool hasNeighborSignal(Pos p) const {
    for (const Direction d : kNeighborUpdateOrder) {
      const auto adj = relativeNoOverflow(p, d);
      if (adj && getSignal(*adj, d) > 0) {
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] BlockBehaviourTable<FixedGridWorld> &behaviours() noexcept {
    return behaviours_;
  }
  [[nodiscard]] const BlockBehaviourTable<FixedGridWorld> &
  behaviours() const noexcept {
    return behaviours_;
  }
  void finalizeBehaviours() noexcept { behaviours_.finalize(); }

  [[nodiscard]] UnavailableBehaviourPolicy
  unavailablePolicy() const noexcept {
    return unavailablePolicy_;
  }
  void setUnavailablePolicy(UnavailableBehaviourPolicy policy) noexcept {
    unavailablePolicy_ = policy;
  }

  [[nodiscard]] int maxNeighborUpdates() const noexcept {
    return neighborUpdater_.maxUpdates();
  }
  void setMaxNeighborUpdates(int maxUpdates) {
    neighborUpdater_.setMaxUpdates(maxUpdates);
  }

  [[nodiscard]] bool fastLava() const noexcept { return fastLava_; }
  void setFastLava(bool value) noexcept { fastLava_ = value; }

  [[nodiscard]] bool waterEvaporates() const noexcept {
    return waterEvaporates_;
  }
  void setWaterEvaporates(bool value) noexcept { waterEvaporates_ = value; }

  [[nodiscard]] bool isRaining() const noexcept { return raining_; }
  void setRaining(bool value) noexcept { raining_ = value; }

  [[nodiscard]] bool isRainingAt(Pos) const noexcept { return raining_; }

  [[nodiscard]] int skyDarken() const noexcept { return skyDarken_; }
  void setSkyDarken(int value) noexcept { skyDarken_ = value; }

  [[nodiscard]] int blockBrightness(Pos) const noexcept { return 0; }

  [[nodiscard]] int rawBrightness(Pos) const noexcept {
    return defaultRawBrightness_;
  }
  void setDefaultRawBrightness(int value) noexcept {
    defaultRawBrightness_ = value;
  }

  [[nodiscard]] std::int64_t dayTime() const noexcept {
    return dayTime_.value_or(time_);
  }
  void setDayTime(std::int64_t value) noexcept { dayTime_ = value; }
  void clearDayTimeOverride() noexcept { dayTime_.reset(); }

  struct Rules {
    bool tntExplodes = true;
    bool blockDrops = true;
    bool doFireTick = true;
    bool waterSourceConversion = true;
    bool lavaSourceConversion = false;
  } rules;
  GridRandom random;
  std::optional<Direction> pistonNoClip;
  std::function<void(const BlockEvent &)> blockEventAcceptedObserver;
  bool traceUpdates = false;
  std::vector<GridTraceEntry> log;

private:
  static bool isSupportsVegetationBlock(const BlockState &s) noexcept {
    return s.is(Blocks::COARSE_DIRT) || s.is(Blocks::DIRT) ||
           s.is(Blocks::FARMLAND) || s.is(Blocks::GRASS_BLOCK) ||
           s.is(Blocks::MOSS_BLOCK) || s.is(Blocks::MUD) ||
           s.is(Blocks::MUDDY_MANGROVE_ROOTS) || s.is(Blocks::MYCELIUM) ||
           s.is(Blocks::PALE_MOSS_BLOCK) || s.is(Blocks::PODZOL) ||
           s.is(Blocks::ROOTED_DIRT);
  }

  static bool isTerracottaBlock(const BlockState &s) noexcept {
    return s.is(Blocks::TERRACOTTA) || s.is(Blocks::WHITE_TERRACOTTA) ||
           s.is(Blocks::ORANGE_TERRACOTTA) ||
           s.is(Blocks::MAGENTA_TERRACOTTA) ||
           s.is(Blocks::LIGHT_BLUE_TERRACOTTA) ||
           s.is(Blocks::YELLOW_TERRACOTTA) || s.is(Blocks::LIME_TERRACOTTA) ||
           s.is(Blocks::PINK_TERRACOTTA) || s.is(Blocks::GRAY_TERRACOTTA) ||
           s.is(Blocks::LIGHT_GRAY_TERRACOTTA) ||
           s.is(Blocks::CYAN_TERRACOTTA) || s.is(Blocks::PURPLE_TERRACOTTA) ||
           s.is(Blocks::BLUE_TERRACOTTA) || s.is(Blocks::BROWN_TERRACOTTA) ||
           s.is(Blocks::GREEN_TERRACOTTA) || s.is(Blocks::RED_TERRACOTTA) ||
           s.is(Blocks::BLACK_TERRACOTTA);
  }

  static bool isLogOrStemBlock(const BlockState &s) noexcept {
    return s.is(Blocks::ACACIA_LOG) || s.is(Blocks::ACACIA_WOOD) ||
           s.is(Blocks::STRIPPED_ACACIA_LOG) ||
           s.is(Blocks::STRIPPED_ACACIA_WOOD) ||
           s.is(Blocks::BIRCH_LOG) || s.is(Blocks::BIRCH_WOOD) ||
           s.is(Blocks::STRIPPED_BIRCH_LOG) ||
           s.is(Blocks::STRIPPED_BIRCH_WOOD) ||
           s.is(Blocks::CHERRY_LOG) || s.is(Blocks::CHERRY_WOOD) ||
           s.is(Blocks::STRIPPED_CHERRY_LOG) ||
           s.is(Blocks::STRIPPED_CHERRY_WOOD) ||
           s.is(Blocks::CRIMSON_STEM) || s.is(Blocks::CRIMSON_HYPHAE) ||
           s.is(Blocks::STRIPPED_CRIMSON_STEM) ||
           s.is(Blocks::STRIPPED_CRIMSON_HYPHAE) ||
           s.is(Blocks::DARK_OAK_LOG) || s.is(Blocks::DARK_OAK_WOOD) ||
           s.is(Blocks::STRIPPED_DARK_OAK_LOG) ||
           s.is(Blocks::STRIPPED_DARK_OAK_WOOD) ||
           s.is(Blocks::JUNGLE_LOG) || s.is(Blocks::JUNGLE_WOOD) ||
           s.is(Blocks::STRIPPED_JUNGLE_LOG) ||
           s.is(Blocks::STRIPPED_JUNGLE_WOOD) ||
           s.is(Blocks::MANGROVE_LOG) || s.is(Blocks::MANGROVE_WOOD) ||
           s.is(Blocks::STRIPPED_MANGROVE_LOG) ||
           s.is(Blocks::STRIPPED_MANGROVE_WOOD) ||
           s.is(Blocks::OAK_LOG) || s.is(Blocks::OAK_WOOD) ||
           s.is(Blocks::STRIPPED_OAK_LOG) || s.is(Blocks::STRIPPED_OAK_WOOD) ||
           s.is(Blocks::PALE_OAK_LOG) || s.is(Blocks::PALE_OAK_WOOD) ||
           s.is(Blocks::STRIPPED_PALE_OAK_LOG) ||
           s.is(Blocks::STRIPPED_PALE_OAK_WOOD) ||
           s.is(Blocks::SPRUCE_LOG) || s.is(Blocks::SPRUCE_WOOD) ||
           s.is(Blocks::STRIPPED_SPRUCE_LOG) ||
           s.is(Blocks::STRIPPED_SPRUCE_WOOD) ||
           s.is(Blocks::WARPED_STEM) || s.is(Blocks::WARPED_HYPHAE) ||
           s.is(Blocks::STRIPPED_WARPED_STEM) ||
           s.is(Blocks::STRIPPED_WARPED_HYPHAE);
  }

  struct MutationHooks {
    FixedGridWorld &world;

    std::optional<BlockState> writeBlockState(Pos pos,
                                              const BlockState &state) const {
      if (!world.inBounds(pos)) {
        return std::nullopt;
      }
      const std::size_t idx = world.cellIndex(pos);
      const BlockState old = BlockState::fromId(world.cells_[idx]);
      if (world.unavailablePolicy_ == UnavailableBehaviourPolicy::Throw) {
        world.behaviours_.requireSupported(state.block());
        if (old != state && !old.isAir()) {
          world.behaviours_.requireSupported(old.block());
        }
      }
      if (old == state) {
        return std::nullopt;
      }
      world.cells_[idx] = state.id();
      return old;
    }

    BlockState getBlock(Pos pos) const { return world.getBlock(pos); }

    void onBlockReplaced(Pos pos, const BlockState &old,
                         const BlockState &state, int flags) const {
      if (!old.sameBlock(state) && old.is(Blocks::COMPARATOR)) {
        world.comparatorOutputs_.erase(pos);
      }
      if (!old.sameBlock(state) && old.is(Blocks::MOVING_PISTON)) {
        auto be = world.pistonEntityAt(pos);
        if (be) {
          world.removePistonEntity(pos);
          const bool runSideEffects =
              !(flags & BlockUpdateFlags::kSkipBlockEntitySideEffects);
          if (runSideEffects && be->progressO < 1.0f) {
            be->progress = be->progressO = 1.0f;
            if (world.getBlock(pos).is(Blocks::MOVING_PISTON)) {
              const BlockState s =
                  be->source
                      ? airState()
                      : world.updateFromNeighbourShapes(pos, be->movedState);
              world.setBlock(pos, s, 3);
              world.neighborChanged(pos, s.block());
            }
          }
          be->removed = true;
        }
      }
    }

    void affectNeighborsAfterRemoval(Pos pos, const BlockState &old,
                                     bool movedByPiston) const {
      world.behaviours_.affectNeighborsAfterRemoval(
          world, pos, old, movedByPiston, world.unavailablePolicy_);
    }

    void onBlockWriteCommitted(Pos, const BlockState &, const BlockState &,
                               int) const {}

    void onPlace(Pos pos, const BlockState &state, const BlockState &old,
                 bool movedByPiston) const {
      world.behaviours_.onPlace(world, pos, state, old, movedByPiston,
                                world.unavailablePolicy_);
    }

    void onPostPlace(Pos, const BlockState &, const BlockState &, int) const {}

    void notifyBlockChanged(Pos, const BlockState &, int) const {}

    void updateNeighborsAt(Pos pos, const Block &block) const {
      world.updateNeighborsAt(pos, BlockRef(block));
    }

    [[nodiscard]] bool hasAnalogOutputSignal(const BlockState &s) const noexcept {
      return world.hasAnalogOutputSignal(s);
    }

    void updateNeighbourForOutputSignal(Pos pos, const Block &block) const {
      world.updateNeighbourForOutputSignal(pos, BlockRef(block));
    }

    void updateIndirectNeighbourShapes(Pos pos, const BlockState &state,
                                       int flags, int limit) const {
      world.updateIndirectNeighbourShapes(pos, state, flags, limit);
    }

    void updateNeighbourShapes(Pos pos, const BlockState &state, int flags,
                               int limit) const {
      world.updateNeighbourShapes(pos, state, flags, limit);
    }
  };

  struct UpdateOrDestroyHooksAdapter {
    FixedGridWorld &world;

    BlockState getBlock(Pos pos) const { return world.getBlock(pos); }

    void destroyBlockFromShape(Pos pos, const BlockState &current, int,
                               int limit) const {
      const FluidState fluidState = fluidStateOf(current);
      world.setBlock(pos, fluidState.getType().createLegacyBlock(fluidState),
                     BlockUpdateFlags::kAll, limit);
    }

    void setBlock(Pos pos, const BlockState &state, int flags,
                  int limit) const {
      world.setBlock(pos, state, flags, limit);
    }
  };

  struct NeighborHooks {
    FixedGridWorld &world;

    void executeSimpleNeighbor(Pos pos, const BlockRef &source) const {
      world.executeNeighbor(pos, world.getBlock(pos), source, false);
    }

    void executeFullNeighbor(Pos pos, const BlockState &capturedState,
                             const BlockRef &source, bool movedByPiston) const {
      world.executeNeighbor(pos, capturedState, source, movedByPiston);
    }

    void executeShapeUpdate(Pos pos, Direction direction, Pos neighborPos,
                            const BlockState &neighborState, int flags,
                            int limit) const {
      const BlockState state = world.getBlock(pos);
      if (world.traceUpdates) {
        world.log.push_back({"shape", pos, directionName(direction)});
      }
      const BlockState next = world.updateShapeState(
          pos, state, direction, neighborPos, neighborState);
      world.updateOrDestroy(pos, state, next, flags, limit);
    }

    void onUpdateLimitExceeded(Pos pos) const {
      world.log.push_back({"neighbor_update_limit", pos, ""});
    }
  };

  [[nodiscard]] static std::optional<Pos>
  relativeNoOverflow(Pos p, Direction d) noexcept {
    std::int64_t nx = p.x;
    std::int64_t ny = p.y;
    std::int64_t nz = p.z;
    switch (d) {
    case Direction::Down:
      --ny;
      break;
    case Direction::Up:
      ++ny;
      break;
    case Direction::North:
      --nz;
      break;
    case Direction::South:
      ++nz;
      break;
    case Direction::West:
      --nx;
      break;
    case Direction::East:
      ++nx;
      break;
    }
    constexpr std::int64_t kMin = std::numeric_limits<int>::min();
    constexpr std::int64_t kMax = std::numeric_limits<int>::max();
    if (nx < kMin || nx > kMax || ny < kMin || ny > kMax || nz < kMin ||
        nz > kMax) {
      return std::nullopt;
    }
    return Pos{static_cast<int>(nx), static_cast<int>(ny),
               static_cast<int>(nz)};
  }

  [[nodiscard]] std::size_t cellIndex(Pos p) const noexcept {
    const std::size_t lx = static_cast<std::size_t>(
        static_cast<std::int64_t>(p.x) - static_cast<std::int64_t>(originX_));
    const std::size_t ly = static_cast<std::size_t>(
        static_cast<std::int64_t>(p.y) - static_cast<std::int64_t>(minY_));
    const std::size_t lz = static_cast<std::size_t>(
        static_cast<std::int64_t>(p.z) - static_cast<std::int64_t>(originZ_));
    if constexpr ((SizeX % 16 == 0) && (SizeZ % 16 == 0)) {
      constexpr std::size_t kChunksZ = SizeZ >> 4u;
      const std::size_t cx = lx >> 4u;
      const std::size_t cz = lz >> 4u;
      const std::size_t sy = ly >> 4u;
      const std::size_t tile = (cx * kChunksZ + cz) * sectionsY_ + sy;
      return (tile << 12u) | ((ly & 15u) << 8u) | ((lz & 15u) << 4u) |
             (lx & 15u);
    } else {
      return (ly * SizeZ + lz) * SizeX + lx;
    }
  }

  std::int64_t nextSubTickCount() noexcept {
    const std::int64_t value = nextSubTick_;
    nextSubTick_ = tuff::nextSubTick(nextSubTick_);
    return value;
  }

  void executeNeighbor(Pos p, const BlockState &state, const BlockRef &source,
                       bool movedByPiston) {
    if (traceUpdates) {
      log.push_back({"neighbor", p, source.str()});
    }
    if (state.isAir()) {
      return;
    }
    behaviours_.neighborChanged(*this, p, state, source, movedByPiston,
                                unavailablePolicy_);
  }

  BlockState updateShapeState(Pos p, const BlockState &state,
                              Direction direction, Pos neighborPos,
                              const BlockState &neighbor) {
    if (state.isAir()) {
      return state;
    }
    if (state.block().isWaterloggedHost() && waterloggedOf(state)) {
      scheduleFluidTick(p, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
    }
    return behaviours_.updateShape(*this, p, state, direction, neighborPos,
                                   neighbor, unavailablePolicy_);
  }

  void tickFluidAt(Pos pos, const Fluid *expected) {
    if (!expected) {
      return;
    }
    const BlockState state = getBlock(pos);
    const FluidState fluidState = fluidStateOf(state);
    if (expected->isEmpty() || fluidState.isEmpty()) {
      if (traceUpdates) {
        log.push_back({fluidState.is(*expected) ? "fluid_tick"
                                               : "fluid_tick_skipped",
                       pos, expected->name()});
      }
      return;
    }
    if (traceUpdates) {
      log.push_back({fluidState.is(*expected) ? "fluid_tick"
                                             : "fluid_tick_skipped",
                     pos, expected->name()});
    }
    if (!fluidState.is(*expected)) {
      return;
    }
    fluid_sim::fluidTickT(*this, pos, state, fluidState);
  }

  void tickBlockAt(Pos pos, const Block *expected) {
    if (traceUpdates) {
      log.push_back({"scheduled_tick", pos,
                     expected ? expected->name() : std::string{}});
    }
    const BlockState s = getBlock(pos);
    if (s.blockOrNull() != expected) {
      return;
    }
    if (s.isAir()) {
      return;
    }
    behaviours_.tick(*this, pos, s, unavailablePolicy_);
  }

  void detachEntitySpatial(GridEntity &entity) noexcept {
    if (entity.spatialBucket != nullptr) {
      entitySpatial_.removeFromBucket(entity, entity.spatialSectionKey,
                                      entity.spatialBucket);
    }
  }

  void tickGridEntities() {
    if (activeEntities_.empty()) {
      return;
    }
    bool anyRemoved = false;
    activeEntities_.forEach([&](GridEntity &entity) {
      if (entity.removed) {
        return;
      }
      const Vec3 prevPos = entity.position;
      entity.tick(*this);
      if (entity.removed) {
        anyRemoved = true;
        activeEntities_.remove(entity.id);
        detachEntitySpatial(entity);
      } else {
        synchronizeEntityAfterMove(entity, prevPos);
      }
    });
    if (anyRemoved) {
      std::erase_if(entities_, [](const std::unique_ptr<GridEntity> &e) {
        return !e || e->removed;
      });
    }
  }

  int minY_ = -64;
  int maxY_ = 320;
  int originX_ = 0;
  int originZ_ = 0;
  std::size_t height_ = 0;
  std::size_t sectionsY_ = 0;
  std::int64_t time_ = 0;
  std::int64_t nextSubTick_ = 0;
  bool ticking_ = false;
  bool handlingTick_ = false;
  UnavailableBehaviourPolicy unavailablePolicy_ =
      UnavailableBehaviourPolicy::Throw;
  std::vector<BlockState::Id> cells_;
  BlockBehaviourTable<FixedGridWorld> behaviours_;
  BlockTickQueue blockTicks_;
  TickQueueOf<Fluid> fluidTicks_;
  BlockEventQueue blockEvents_;
  CollectingNeighborUpdater neighborUpdater_;
  bool fastLava_ = false;
  bool waterEvaporates_ = false;
  bool raining_ = false;
  int skyDarken_ = 0;
  int defaultRawBrightness_ = 15;
  std::optional<std::int64_t> dayTime_;
  mutable bool wireShouldSignal_ = true;
  std::deque<redstone_sim::GridTorchToggle> recentTorchToggles_;
  PosMap<int> comparatorOutputs_;
  PosMap<std::shared_ptr<GridPistonEntity>> pistonEntities_;
  GridBlockEntityTickerManager blockEntityTickers_;
  int nextEntityId_ = 1;
  std::vector<std::unique_ptr<GridEntity>> entities_;
  EntityTickListOf<GridEntity> activeEntities_;
  GridEntitySpatialStorage entitySpatial_;
};

} // namespace tuff
