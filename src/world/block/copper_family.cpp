#include "tuff/world/block/copper_family.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace tuff {
namespace {

struct CopperFamilyRow {
  std::array<const Block *, 4> unwaxed;
  std::array<const Block *, 4> waxed;
};

constexpr std::array<CopperFamilyRow, 15> kCopperFamilies = {{
    {{&Blocks::COPPER_BLOCK, &Blocks::EXPOSED_COPPER, &Blocks::WEATHERED_COPPER,
      &Blocks::OXIDIZED_COPPER},
     {&Blocks::WAXED_COPPER_BLOCK, &Blocks::WAXED_EXPOSED_COPPER,
      &Blocks::WAXED_WEATHERED_COPPER, &Blocks::WAXED_OXIDIZED_COPPER}},
    {{&Blocks::CUT_COPPER, &Blocks::EXPOSED_CUT_COPPER,
      &Blocks::WEATHERED_CUT_COPPER, &Blocks::OXIDIZED_CUT_COPPER},
     {&Blocks::WAXED_CUT_COPPER, &Blocks::WAXED_EXPOSED_CUT_COPPER,
      &Blocks::WAXED_WEATHERED_CUT_COPPER, &Blocks::WAXED_OXIDIZED_CUT_COPPER}},
    {{&Blocks::CHISELED_COPPER, &Blocks::EXPOSED_CHISELED_COPPER,
      &Blocks::WEATHERED_CHISELED_COPPER, &Blocks::OXIDIZED_CHISELED_COPPER},
     {&Blocks::WAXED_CHISELED_COPPER, &Blocks::WAXED_EXPOSED_CHISELED_COPPER,
      &Blocks::WAXED_WEATHERED_CHISELED_COPPER,
      &Blocks::WAXED_OXIDIZED_CHISELED_COPPER}},
    {{&Blocks::CUT_COPPER_SLAB, &Blocks::EXPOSED_CUT_COPPER_SLAB,
      &Blocks::WEATHERED_CUT_COPPER_SLAB, &Blocks::OXIDIZED_CUT_COPPER_SLAB},
     {&Blocks::WAXED_CUT_COPPER_SLAB, &Blocks::WAXED_EXPOSED_CUT_COPPER_SLAB,
      &Blocks::WAXED_WEATHERED_CUT_COPPER_SLAB,
      &Blocks::WAXED_OXIDIZED_CUT_COPPER_SLAB}},
    {{&Blocks::CUT_COPPER_STAIRS, &Blocks::EXPOSED_CUT_COPPER_STAIRS,
      &Blocks::WEATHERED_CUT_COPPER_STAIRS,
      &Blocks::OXIDIZED_CUT_COPPER_STAIRS},
     {&Blocks::WAXED_CUT_COPPER_STAIRS,
      &Blocks::WAXED_EXPOSED_CUT_COPPER_STAIRS,
      &Blocks::WAXED_WEATHERED_CUT_COPPER_STAIRS,
      &Blocks::WAXED_OXIDIZED_CUT_COPPER_STAIRS}},
    {{&Blocks::COPPER_DOOR, &Blocks::EXPOSED_COPPER_DOOR,
      &Blocks::WEATHERED_COPPER_DOOR, &Blocks::OXIDIZED_COPPER_DOOR},
     {&Blocks::WAXED_COPPER_DOOR, &Blocks::WAXED_EXPOSED_COPPER_DOOR,
      &Blocks::WAXED_WEATHERED_COPPER_DOOR,
      &Blocks::WAXED_OXIDIZED_COPPER_DOOR}},
    {{&Blocks::COPPER_TRAPDOOR, &Blocks::EXPOSED_COPPER_TRAPDOOR,
      &Blocks::WEATHERED_COPPER_TRAPDOOR, &Blocks::OXIDIZED_COPPER_TRAPDOOR},
     {&Blocks::WAXED_COPPER_TRAPDOOR, &Blocks::WAXED_EXPOSED_COPPER_TRAPDOOR,
      &Blocks::WAXED_WEATHERED_COPPER_TRAPDOOR,
      &Blocks::WAXED_OXIDIZED_COPPER_TRAPDOOR}},
    {{&Blocks::COPPER_BARS, &Blocks::EXPOSED_COPPER_BARS,
      &Blocks::WEATHERED_COPPER_BARS, &Blocks::OXIDIZED_COPPER_BARS},
     {&Blocks::WAXED_COPPER_BARS, &Blocks::WAXED_EXPOSED_COPPER_BARS,
      &Blocks::WAXED_WEATHERED_COPPER_BARS,
      &Blocks::WAXED_OXIDIZED_COPPER_BARS}},
    {{&Blocks::COPPER_GRATE, &Blocks::EXPOSED_COPPER_GRATE,
      &Blocks::WEATHERED_COPPER_GRATE, &Blocks::OXIDIZED_COPPER_GRATE},
     {&Blocks::WAXED_COPPER_GRATE, &Blocks::WAXED_EXPOSED_COPPER_GRATE,
      &Blocks::WAXED_WEATHERED_COPPER_GRATE,
      &Blocks::WAXED_OXIDIZED_COPPER_GRATE}},
    {{&Blocks::COPPER_BULB, &Blocks::EXPOSED_COPPER_BULB,
      &Blocks::WEATHERED_COPPER_BULB, &Blocks::OXIDIZED_COPPER_BULB},
     {&Blocks::WAXED_COPPER_BULB, &Blocks::WAXED_EXPOSED_COPPER_BULB,
      &Blocks::WAXED_WEATHERED_COPPER_BULB,
      &Blocks::WAXED_OXIDIZED_COPPER_BULB}},
    {{&Blocks::COPPER_LANTERN, &Blocks::EXPOSED_COPPER_LANTERN,
      &Blocks::WEATHERED_COPPER_LANTERN, &Blocks::OXIDIZED_COPPER_LANTERN},
     {&Blocks::WAXED_COPPER_LANTERN, &Blocks::WAXED_EXPOSED_COPPER_LANTERN,
      &Blocks::WAXED_WEATHERED_COPPER_LANTERN,
      &Blocks::WAXED_OXIDIZED_COPPER_LANTERN}},
    {{&Blocks::COPPER_CHEST, &Blocks::EXPOSED_COPPER_CHEST,
      &Blocks::WEATHERED_COPPER_CHEST, &Blocks::OXIDIZED_COPPER_CHEST},
     {&Blocks::WAXED_COPPER_CHEST, &Blocks::WAXED_EXPOSED_COPPER_CHEST,
      &Blocks::WAXED_WEATHERED_COPPER_CHEST,
      &Blocks::WAXED_OXIDIZED_COPPER_CHEST}},
    {{&Blocks::COPPER_GOLEM_STATUE, &Blocks::EXPOSED_COPPER_GOLEM_STATUE,
      &Blocks::WEATHERED_COPPER_GOLEM_STATUE,
      &Blocks::OXIDIZED_COPPER_GOLEM_STATUE},
     {&Blocks::WAXED_COPPER_GOLEM_STATUE,
      &Blocks::WAXED_EXPOSED_COPPER_GOLEM_STATUE,
      &Blocks::WAXED_WEATHERED_COPPER_GOLEM_STATUE,
      &Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE}},
    {{&Blocks::LIGHTNING_ROD, &Blocks::EXPOSED_LIGHTNING_ROD,
      &Blocks::WEATHERED_LIGHTNING_ROD, &Blocks::OXIDIZED_LIGHTNING_ROD},
     {&Blocks::WAXED_LIGHTNING_ROD, &Blocks::WAXED_EXPOSED_LIGHTNING_ROD,
      &Blocks::WAXED_WEATHERED_LIGHTNING_ROD,
      &Blocks::WAXED_OXIDIZED_LIGHTNING_ROD}},
    {{&Blocks::COPPER_CHAIN, &Blocks::EXPOSED_COPPER_CHAIN,
      &Blocks::WEATHERED_COPPER_CHAIN, &Blocks::OXIDIZED_COPPER_CHAIN},
     {&Blocks::WAXED_COPPER_CHAIN, &Blocks::WAXED_EXPOSED_COPPER_CHAIN,
      &Blocks::WAXED_WEATHERED_COPPER_CHAIN,
      &Blocks::WAXED_OXIDIZED_COPPER_CHAIN}},
}};

const std::array<CopperFamilyEntry, 60> &canonicalEntries() noexcept {
  static const std::array<CopperFamilyEntry, 60> kEntries = []() {
    std::array<CopperFamilyEntry, 60> out{};
    std::size_t cursor = 0;
    for (std::size_t fi = 0; fi < kCopperFamilies.size(); ++fi) {
      const auto &fam = kCopperFamilies[fi];
      for (std::size_t st = 0; st < 4; ++st) {
        out[cursor++] = CopperFamilyEntry{
            fam.unwaxed[st],
            fam.waxed[st],
            static_cast<CopperWeatherStage>(st),
            static_cast<std::uint8_t>(fi),
            st + 1 < 4 ? fam.unwaxed[st + 1] : nullptr,
            st > 0 ? fam.unwaxed[st - 1] : nullptr,
        };
      }
    }
    return out;
  }();
  return kEntries;
}

struct CopperBlockSlot {
  const CopperFamilyEntry *entry = nullptr;
  bool waxed = false;
};

const CopperBlockSlot *lookupCopperBlock(const Block &block) noexcept {
  static const std::vector<CopperBlockSlot> kByIndex = []() {
    std::uint32_t maxIdx = 0;
    const auto &entries = canonicalEntries();
    for (const auto &e : entries) {
      if (e.unwaxed)
        maxIdx = std::max(maxIdx, e.unwaxed->index());
      if (e.waxed)
        maxIdx = std::max(maxIdx, e.waxed->index());
    }
    std::vector<CopperBlockSlot> table(static_cast<std::size_t>(maxIdx) + 1);
    for (const auto &e : entries) {
      if (e.unwaxed)
        table[e.unwaxed->index()] = CopperBlockSlot{&e, false};
      if (e.waxed)
        table[e.waxed->index()] = CopperBlockSlot{&e, true};
    }
    return table;
  }();
  const std::uint32_t idx = block.index();
  if (idx >= kByIndex.size() || kByIndex[idx].entry == nullptr)
    return nullptr;
  return &kByIndex[idx];
}

} // namespace

std::span<const CopperFamilyEntry> copperFamilyEntries() noexcept {
  return canonicalEntries();
}

std::optional<CopperWeatherStage>
copperWeatherStage(const Block &block) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  return slot ? std::optional<CopperWeatherStage>(slot->entry->stage)
              : std::nullopt;
}

const Block *copperNextOxidized(const Block &block) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  if (!slot || slot->waxed)
    return nullptr;
  return slot->entry->nextOxidized;
}

const Block *copperPrevScraped(const Block &block) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  if (!slot || slot->waxed)
    return nullptr;
  return slot->entry->prevScraped;
}

const Block *copperWaxed(const Block &block) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  if (!slot || slot->waxed)
    return nullptr;
  return slot->entry->waxed;
}

const Block *copperUnwaxed(const Block &block) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  if (!slot || !slot->waxed)
    return nullptr;
  return slot->entry->unwaxed;
}

const Block *copperVariantForStage(const Block &block,
                                   CopperWeatherStage stage,
                                   bool waxed) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  if (!slot)
    return nullptr;
  const std::size_t st = static_cast<std::size_t>(stage);
  if (st >= 4)
    return nullptr;
  const auto &fam = kCopperFamilies[slot->entry->familyIndex];
  return waxed ? fam.waxed[st] : fam.unwaxed[st];
}

bool isWeatheringCopper(const Block &block) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  return slot != nullptr && !slot->waxed;
}

bool isWaxedCopper(const Block &block) noexcept {
  const CopperBlockSlot *slot = lookupCopperBlock(block);
  return slot != nullptr && slot->waxed;
}

} // namespace tuff
