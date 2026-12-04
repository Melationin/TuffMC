#pragma once
// Single-source-of-truth 26.1 weathering copper family table (15 families x 4
// stages = 60 entries, 120 blocks including waxed variants) with O(1) lookups
// indexed by `Block::index()`.
#include "tuff/world/block/block.hpp"

#include <cstdint>
#include <optional>
#include <span>

namespace tuff {

enum class CopperWeatherStage : std::uint8_t {
  Unaffected = 0,
  Exposed = 1,
  Weathered = 2,
  Oxidized = 3,
};

struct CopperFamilyEntry {
  const Block *unwaxed = nullptr;
  const Block *waxed = nullptr;
  CopperWeatherStage stage = CopperWeatherStage::Unaffected;
  std::uint8_t familyIndex = 0;
  const Block *nextOxidized = nullptr;
  const Block *prevScraped = nullptr;
};

std::span<const CopperFamilyEntry> copperFamilyEntries() noexcept;

std::optional<CopperWeatherStage>
copperWeatherStage(const Block &block) noexcept;

const Block *copperNextOxidized(const Block &block) noexcept;
const Block *copperPrevScraped(const Block &block) noexcept;
const Block *copperWaxed(const Block &block) noexcept;
const Block *copperUnwaxed(const Block &block) noexcept;
const Block *copperVariantForStage(const Block &block,
                                   CopperWeatherStage stage,
                                   bool waxed = false) noexcept;

bool isWeatheringCopper(const Block &block) noexcept;
bool isWaxedCopper(const Block &block) noexcept;

} // namespace tuff
