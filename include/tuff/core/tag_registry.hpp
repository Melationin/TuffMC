#pragma once
// Unified tag engine for TuffMC:
// - `TagLoader`: loads directory & Stored/Deflate ZIP datapacks, parses Mojang tag JSON,
//   and resolves `#nested` references topologically with cycle detection.
// - `CompiledTagRegistry`: O(1) dense bitset storage for built-in enum slots (`0..N-1`)
//   and custom tags (`>= N`), with zero-allocation `std::string_view` lookup via
//   `phmap::flat_hash_map` + stack canonicalization.
// - `WorldTagBundle`: immutable per-world snapshot across all 5 tag registries
//   (`blocks`, `items`, `entityTypes`, `biomes`, `structures`).
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/generated/tags.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

class Block;
class BlockState;
class Item;

// Zero-allocation element index resolvers for each taggable registry.
std::optional<std::uint32_t> findBlockIndex(std::string_view name) noexcept;
std::optional<std::uint32_t> findItemIndex(std::string_view name) noexcept;
std::optional<std::uint32_t> findEntityTypeIndex(std::string_view name) noexcept;
std::optional<std::uint32_t> findBiomeIndex(std::string_view name) noexcept;
std::optional<std::uint32_t> findStructureIndex(std::string_view name) noexcept;

std::span<const std::string_view> vanillaBiomeNames() noexcept;
std::span<const std::string_view> vanillaStructureNames() noexcept;

struct BuiltinTagSourceView {
  std::string_view name;
  std::string_view entries;
};

class TagLoader {
public:
  struct Entry {
    std::string id;
    bool tag = false;
    bool required = true;
  };
  using Definitions = std::map<std::string, std::vector<Entry>, std::less<>>;
  using ResolvedMap =
      std::map<std::string, std::vector<std::string>, std::less<>>;

  struct Resource {
    std::string id;
    std::string data;
    std::string origin;
  };

  struct LoadResult {
    bool applied = false;
    std::vector<std::string> diagnostics;
    ResolvedMap resolved;
    bool hasCustom = false;
  };

  using ElementValidator = bool (*)(std::string_view) noexcept;

  TagLoader(std::string_view tagsSubdir,
            std::span<const BuiltinTagSourceView> vanillaSources,
            ElementValidator isValidElement);

  LoadResult load(const std::vector<std::filesystem::path> &packs) const;

  static bool isValidIdentifier(std::string_view id) noexcept;
  static bool canonicalizeIdentifier(std::string &id);
  static std::string_view canonicalizeTagKey(std::string_view raw,
                                             char (&buf)[256],
                                             std::string &heapFallback);
  static std::string_view canonicalizeElementKey(std::string_view raw,
                                                 char (&buf)[256],
                                                 std::string &heapFallback);
  static std::vector<Resource> readZipPack(const std::filesystem::path &path,
                                           std::string_view tagsSubdir);
  static bool parseTagJson(const std::string &source, bool &replace,
                           std::vector<Entry> &entries, std::string &error);

private:
  std::string tagsSubdir_;
  std::span<const BuiltinTagSourceView> vanillaSources_;
  ElementValidator isValidElement_ = nullptr;
};

class CompiledTagRegistry {
public:
  using EntriesMap =
      std::map<std::string, std::vector<std::string>, std::less<>>;
  using IndexResolver = std::optional<std::uint32_t> (*)(std::string_view) noexcept;

  CompiledTagRegistry() = default;
  CompiledTagRegistry(std::span<const std::string_view> builtinTagNames,
                      EntriesMap resolvedEntries, std::uint32_t maxElemIndex,
                      IndexResolver indexResolver);
  CompiledTagRegistry(const CompiledTagRegistry &other);
  CompiledTagRegistry &operator=(const CompiledTagRegistry &other);
  // Moved-from registries behave like default-constructed empty registries.
  CompiledTagRegistry(CompiledTagRegistry &&other);
  CompiledTagRegistry &operator=(CompiledTagRegistry &&other);
  ~CompiledTagRegistry() = default;

  // O(1) dense bitset check for built-in enum slots `0..N-1` (or custom slots `>= N`).
  bool contains(std::uint16_t tagSlot, std::uint32_t elemIdx) const noexcept {
    if (tagSlot < tagCount_ && elemIdx < maxElemIndex_) [[likely]] {
      return ((bitsets_[static_cast<std::size_t>(tagSlot) * wordsPerTag_ +
                        (elemIdx >> 6u)] >>
               (elemIdx & 63u)) &
              1ULL) != 0ULL;
    }
    return false;
  }

  // Zero-allocation `std::string_view` tag lookup with element index.
  std::optional<bool> contains(std::string_view tag,
                               std::uint32_t elemIdx) const noexcept;

  // Zero-allocation `std::string_view` tag & element name lookup.
  std::optional<bool> containsByName(std::string_view tag,
                                     std::string_view elemName) const noexcept;

  std::optional<std::uint16_t> findTagSlot(std::string_view tag) const noexcept;
  bool hasTag(std::string_view tag) const noexcept;

  std::vector<std::string_view> members(std::uint16_t tagSlot) const;
  std::vector<std::string_view> members(std::string_view tag) const;

  const EntriesMap &entries() const noexcept { return entries_; }
  std::uint16_t tagCount() const noexcept { return tagCount_; }
  std::uint16_t builtinTagCount() const noexcept { return builtinTagCount_; }
  std::uint32_t maxElemIndex() const noexcept { return maxElemIndex_; }
  const std::uint64_t *bitsetData() const noexcept { return bitsets_.data(); }
  std::size_t wordsPerTag() const noexcept { return wordsPerTag_; }

private:
  EntriesMap entries_;
  phmap::flat_hash_map<std::string, std::uint16_t, AnkerlStringHash,
                       std::equal_to<>>
      nameToSlot_;
  std::vector<const std::vector<std::string> *> slotMembers_;
  std::vector<std::uint64_t> bitsets_;
  std::size_t wordsPerTag_ = 0;
  std::uint16_t builtinTagCount_ = 0;
  std::uint16_t tagCount_ = 0;
  std::uint32_t maxElemIndex_ = 0;
  IndexResolver indexResolver_ = nullptr;

  void rebuildSlotMembers();
  void swap(CompiledTagRegistry &other);
};

struct WorldTagBundle {
  CompiledTagRegistry blocks;
  CompiledTagRegistry items;
  CompiledTagRegistry entityTypes;
  CompiledTagRegistry biomes;
  CompiledTagRegistry structures;
  bool hasCustomBlocks = false;
  bool hasCustomItems = false;
  bool hasCustomEntityTypes = false;
  bool hasCustomBiomes = false;
  bool hasCustomStructures = false;
  bool hasCustomAny = false;

  bool hasTag(const Block &block, BlockTag tag) const noexcept;
  bool hasTag(const BlockState &state, BlockTag tag) const noexcept;
  bool hasTag(const Item &item, ItemTag tag) const noexcept;
  bool hasTag(EntityTypeId id, EntityTypeTag tag) const noexcept {
    return entityTypes.contains(static_cast<std::uint16_t>(tag),
                                static_cast<std::uint32_t>(id));
  }
  bool hasTag(std::string_view entityType, EntityTypeTag tag) const noexcept {
    const auto idx = findEntityTypeIndex(entityType);
    return idx.has_value() &&
           entityTypes.contains(static_cast<std::uint16_t>(tag), *idx);
  }
  bool hasTag(std::string_view biomeId, BiomeTag tag) const noexcept {
    const auto idx = findBiomeIndex(biomeId);
    return idx.has_value() &&
           biomes.contains(static_cast<std::uint16_t>(tag), *idx);
  }
  bool hasTag(std::string_view structureId, StructureTag tag) const noexcept {
    const auto idx = findStructureIndex(structureId);
    return idx.has_value() &&
           structures.contains(static_cast<std::uint16_t>(tag), *idx);
  }
};

const std::shared_ptr<const WorldTagBundle> &vanillaTagBundle();

// SIOF-safe name check against compiled-in vanilla BlockTag members (safe to call
// during Block static registration before blockRegistry() is populated).
bool vanillaBlockTagContainsName(BlockTag tag, std::string_view blockName) noexcept;

struct TagReloadResult {
  bool applied = false;
  std::vector<std::string> diagnostics;
  std::shared_ptr<const WorldTagBundle> bundle;
};

TagReloadResult
reloadWorldTagBundle(const std::vector<std::filesystem::path> &packs);

} // namespace tuff
