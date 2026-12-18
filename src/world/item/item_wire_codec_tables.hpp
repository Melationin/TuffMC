#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include "tuff/core/nbt.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include <vector>

namespace tuff::net::wire_tables {
extern const std::array<std::string_view, 35> kAttributeNames;
extern const std::array<std::string_view, 7> kVillagerTypeNames;
extern const std::array<std::string_view, 5> kConsumeEffectTypeNames;
extern const std::array<std::string_view, 15> kDataComponentPredicateTypeNames;
extern const std::array<std::string_view, 50> kDamageTypeNames;
extern const std::array<std::string_view, 21> kJukeboxSongNames;
extern const std::array<std::string_view, 51> kPaintingVariantNames;
extern const std::array<std::string_view, 9> kWolfVariantNames;
extern const std::array<std::string_view, 7> kWolfSoundVariantNames;
extern const std::array<std::string_view, 3> kPigVariantNames;
extern const std::array<std::string_view, 3> kPigSoundVariantNames;
extern const std::array<std::string_view, 3> kCowVariantNames;
extern const std::array<std::string_view, 2> kCowSoundVariantNames;
extern const std::array<std::string_view, 3> kChickenVariantNames;
extern const std::array<std::string_view, 2> kChickenSoundVariantNames;
extern const std::array<std::string_view, 2> kZombieNautilusVariantNames;
extern const std::array<std::string_view, 3> kFrogVariantNames;
extern const std::array<std::string_view, 11> kCatVariantNames;
extern const std::array<std::string_view, 2> kCatSoundVariantNames;
extern const std::array<std::string_view, 157> kEntityTypeNames;
extern const std::array<std::string_view, 49> kBlockEntityTypeNames;
extern const std::array<std::string_view, 1902> kSoundEventNames;

std::string canonicalIdStr(std::string_view id);
std::uint8_t emptyComponentTagType(int id);
std::optional<float> getFloatField(const nbt::Tag &compound, std::string_view key);
bool isExplicitEmptyComponent(int id, const nbt::Tag &tag);
std::optional<nbt::Tag> parseCustomDataString(const nbt::Tag &tag);
std::optional<float> tagAsFloat(const nbt::Tag &tag);
const nbt::Tag &unwrapNbtListEntry(const nbt::Tag &entry);


inline constexpr std::size_t kComponentWireTableSize = 110;
bool hasEmptyWirePrototype(const Item &item, int id);
bool matchesWirePrototype(const Item &item, int id, const nbt::Tag &value);
std::vector<int> wireRemovalIds(const ItemComponentData &components,
                                 const Item *item);

template <typename T>
inline const T *optionalPageAt(const std::vector<std::optional<T>> &pages,
                               std::size_t i) {
  return i < pages.size() && pages[i] ? &*pages[i] : nullptr;
}

} // namespace tuff::net::wire_tables
