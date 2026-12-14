#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/engine_types.hpp"

#include "tuff/core/json.hpp"
#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace tuff {
namespace {

#include "generated/vanilla_tags_data.inc"

std::uint16_t readU16Le(const std::vector<unsigned char> &data,
                        std::size_t offset) {
  if (offset > data.size() || data.size() - offset < 2)
    throw std::runtime_error("truncated ZIP");
  return static_cast<std::uint16_t>(
      data[offset] | (static_cast<std::uint16_t>(data[offset + 1]) << 8));
}

std::uint32_t readU32Le(const std::vector<unsigned char> &data,
                        std::size_t offset) {
  return static_cast<std::uint32_t>(readU16Le(data, offset)) |
         (static_cast<std::uint32_t>(readU16Le(data, offset + 2)) << 16);
}

std::optional<std::string> resourceTagId(std::string_view path,
                                         std::string_view marker) {
  constexpr std::string_view prefix = "data/";
  constexpr std::string_view suffix = ".json";
  if (!path.starts_with(prefix) || !path.ends_with(suffix))
    return std::nullopt;
  const auto split = path.find(marker, prefix.size());
  if (split == std::string_view::npos ||
      split + marker.size() + suffix.size() >= path.size())
    return std::nullopt;
  std::string id(path.substr(prefix.size(), split - prefix.size()));
  id.push_back(':');
  id.append(path.substr(split + marker.size(),
                        path.size() - split - marker.size() - suffix.size()));
  if (!TagLoader::canonicalizeIdentifier(id) ||
      id.find("..") != std::string::npos)
    return std::nullopt;
  return id;
}

bool makeLoaderEntry(std::string id, bool required, TagLoader::Entry &entry) {
  entry.tag = !id.empty() && id.front() == '#';
  if (entry.tag)
    id.erase(0, 1);
  if (!TagLoader::canonicalizeIdentifier(id))
    return false;
  entry.id = std::move(id);
  entry.required = required;
  return true;
}

template <std::size_t N>
std::span<const BuiltinTagSourceView>
makeSourceViews(const BuiltinTagSourceDesc (&raw)[N]) {
  // Static storage per instantiation because BuiltinTagSourceView has the same
  // fields as BuiltinTagSourceDesc, keeping zero runtime heap cost.
  static const auto views = [&]() {
    std::array<BuiltinTagSourceView, N> arr{};
    for (std::size_t i = 0; i < N; ++i) {
      arr[i] = BuiltinTagSourceView{raw[i].name, raw[i].entries};
    }
    return arr;
  }();
  return views;
}

CompiledTagRegistry::EntriesMap
entriesFromBuiltin(std::span<const BuiltinTagDesc> tags,
                   std::span<const std::string_view> membersFlat) {
  CompiledTagRegistry::EntriesMap out;
  for (const auto &tag : tags) {
    auto &values = out[std::string(tag.name)];
    values.reserve(tag.count);
    for (std::size_t i = 0; i < tag.count; ++i)
      values.emplace_back(membersFlat[tag.offset + i]);
  }
  return out;
}

bool isValidBlockName(std::string_view name) noexcept {
  return findBlockIndex(name).has_value();
}
bool isValidItemName(std::string_view name) noexcept {
  return findItemIndex(name).has_value();
}
bool isValidEntityTypeName(std::string_view name) noexcept {
  return findEntityTypeIndex(name).has_value();
}
bool isValidBiomeName(std::string_view name) noexcept {
  return findBiomeIndex(name).has_value();
}
bool isValidStructureName(std::string_view name) noexcept {
  return findStructureIndex(name).has_value();
}

const TagLoader &blockTagLoader() {
  static const TagLoader loader("block", makeSourceViews(kBuiltinBlockTagSources),
                                &isValidBlockName);
  return loader;
}

const TagLoader &itemTagLoader() {
  static const TagLoader loader("item", makeSourceViews(kBuiltinItemTagSources),
                                &isValidItemName);
  return loader;
}

const TagLoader &entityTypeTagLoader() {
  static const TagLoader loader(
      "entity_type", makeSourceViews(kBuiltinEntityTypeTagSources),
      &isValidEntityTypeName);
  return loader;
}

const TagLoader &biomeTagLoader() {
  static const TagLoader loader("worldgen/biome",
                                makeSourceViews(kBuiltinBiomeTagSources),
                                &isValidBiomeName);
  return loader;
}

const TagLoader &structureTagLoader() {
  static const TagLoader loader("worldgen/structure",
                                makeSourceViews(kBuiltinStructureTagSources),
                                &isValidStructureName);
  return loader;
}

} // namespace

// ---------------------------------------------------------------------------
// Zero-allocation element index resolvers
// ---------------------------------------------------------------------------

std::optional<std::uint32_t> findBlockIndex(std::string_view name) noexcept {
  static const phmap::flat_hash_map<std::string_view, std::uint32_t,
                                    AnkerlStringHash, std::equal_to<>>
      kMap = []() {
        const auto &regs = blockRegistry();
        phmap::flat_hash_map<std::string_view, std::uint32_t, AnkerlStringHash,
                             std::equal_to<>>
            m;
        m.reserve(regs.size() * 2);
        for (const auto &reg : regs) {
          if (const Block *b = findBlockByName(reg.name))
            m.emplace(b->name(), b->index());
        }
        return m;
      }();
  char buf[256];
  std::string heapFallback;
  const std::string_view key =
      TagLoader::canonicalizeElementKey(name, buf, heapFallback);
  const auto it = kMap.find(key);
  if (it != kMap.end())
    return it->second;
  return std::nullopt;
}

std::optional<std::uint32_t> findItemIndex(std::string_view name) noexcept {
  // A legacy scoped Item can leave the registry after this snapshot.
  using ItemIndex = phmap::flat_hash_map<std::string, std::uint32_t,
                                         AnkerlStringHash, std::equal_to<>>;
  static const ItemIndex kMap = []() {
    const auto &items = allItems();
    ItemIndex m;
    m.reserve(items.size() * 2);
    for (const Item *it : items) {
      if (it != nullptr)
        m.emplace(it->name(), static_cast<std::uint32_t>(it->index()));
    }
    return m;
  }();
  char buf[256];
  std::string heapFallback;
  const std::string_view key =
      TagLoader::canonicalizeElementKey(name, buf, heapFallback);
  const auto it = kMap.find(key);
  if (it != kMap.end())
    return it->second;
  return std::nullopt;
}

std::optional<std::uint32_t>
findEntityTypeIndex(std::string_view name) noexcept {
  static const phmap::flat_hash_map<std::string_view, std::uint32_t,
                                    AnkerlStringHash, std::equal_to<>>
      kMap = []() {
        const auto &entities = entityRegistry();
        phmap::flat_hash_map<std::string_view, std::uint32_t, AnkerlStringHash,
                             std::equal_to<>>
            m;
        m.reserve(entities.size() * 2);
        for (std::size_t i = 0; i < entities.size(); ++i) {
          const std::uint32_t idx =
              entities[i].protocolId >= 0
                  ? static_cast<std::uint32_t>(entities[i].protocolId)
                  : static_cast<std::uint32_t>(i);
          m.emplace(entities[i].name, idx);
        }
        return m;
      }();
  char buf[256];
  std::string heapFallback;
  const std::string_view key =
      TagLoader::canonicalizeElementKey(name, buf, heapFallback);
  const auto it = kMap.find(key);
  if (it != kMap.end())
    return it->second;
  return std::nullopt;
}

std::optional<std::uint32_t> findBiomeIndex(std::string_view name) noexcept {
  static const phmap::flat_hash_map<std::string_view, std::uint32_t,
                                    AnkerlStringHash, std::equal_to<>>
      kMap = []() {
        phmap::flat_hash_map<std::string_view, std::uint32_t, AnkerlStringHash,
                             std::equal_to<>>
            m;
        m.reserve(std::size(tuff::kVanillaBiomeNames) * 2);
        for (std::size_t i = 0; i < std::size(tuff::kVanillaBiomeNames); ++i)
          m.emplace(tuff::kVanillaBiomeNames[i], static_cast<std::uint32_t>(i));
        return m;
      }();
  char buf[256];
  std::string heapFallback;
  const std::string_view key =
      TagLoader::canonicalizeElementKey(name, buf, heapFallback);
  const auto it = kMap.find(key);
  if (it != kMap.end())
    return it->second;
  return std::nullopt;
}

std::optional<std::uint32_t>
findStructureIndex(std::string_view name) noexcept {
  static const phmap::flat_hash_map<std::string_view, std::uint32_t,
                                    AnkerlStringHash, std::equal_to<>>
      kMap = []() {
        phmap::flat_hash_map<std::string_view, std::uint32_t, AnkerlStringHash,
                             std::equal_to<>>
            m;
        m.reserve(std::size(kVanillaStructureNames) * 2);
        for (std::size_t i = 0; i < std::size(kVanillaStructureNames); ++i)
          m.emplace(kVanillaStructureNames[i], static_cast<std::uint32_t>(i));
        return m;
      }();
  char buf[256];
  std::string heapFallback;
  const std::string_view key =
      TagLoader::canonicalizeElementKey(name, buf, heapFallback);
  const auto it = kMap.find(key);
  if (it != kMap.end())
    return it->second;
  return std::nullopt;
}

std::span<const std::string_view> vanillaBiomeNames() noexcept {
  return tuff::kVanillaBiomeNames;
}

std::span<const std::string_view> vanillaStructureNames() noexcept {
  return kVanillaStructureNames;
}

// ---------------------------------------------------------------------------
// TagLoader
// ---------------------------------------------------------------------------

TagLoader::TagLoader(std::string_view tagsSubdir,
                     std::span<const BuiltinTagSourceView> vanillaSources,
                     ElementValidator isValidElement)
    : tagsSubdir_(tagsSubdir), vanillaSources_(vanillaSources),
      isValidElement_(isValidElement) {}

bool TagLoader::isValidIdentifier(std::string_view id) noexcept {
  const auto colon = id.find(':');
  if (colon == 0 || colon == std::string_view::npos || colon + 1 == id.size() ||
      id.find(':', colon + 1) != std::string_view::npos)
    return false;
  for (std::size_t i = 0; i < id.size(); ++i) {
    const char c = id[i];
    if (i == colon)
      continue;
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
        c == '-' || c == '.' || (i > colon && c == '/'))
      continue;
    return false;
  }
  return true;
}

bool TagLoader::canonicalizeIdentifier(std::string &id) {
  if (id.find(':') == std::string::npos)
    id.insert(0, "minecraft:");
  return isValidIdentifier(id);
}

std::string_view TagLoader::canonicalizeTagKey(std::string_view raw,
                                               char (&buf)[256],
                                               std::string &heapFallback) {
  if (!raw.empty() && raw.front() == '#')
    raw.remove_prefix(1);
  return canonicalizeElementKey(raw, buf, heapFallback);
}

std::string_view TagLoader::canonicalizeElementKey(std::string_view raw,
                                                   char (&buf)[256],
                                                   std::string &heapFallback) {
  if (raw.find(':') != std::string_view::npos)
    return raw;
  constexpr std::string_view kPrefix = "minecraft:";
  if (kPrefix.size() + raw.size() <= sizeof(buf)) {
    std::memcpy(buf, kPrefix.data(), kPrefix.size());
    if (!raw.empty())
      std::memcpy(buf + kPrefix.size(), raw.data(), raw.size());
    return std::string_view(buf, kPrefix.size() + raw.size());
  }
  heapFallback.reserve(kPrefix.size() + raw.size());
  heapFallback.assign(kPrefix);
  heapFallback.append(raw);
  return heapFallback;
}

bool TagLoader::parseTagJson(const std::string &source, bool &replace,
                             std::vector<Entry> &entries, std::string &error) {
  error.clear();
  const JsonDoc doc = JsonDoc::parse(source, &error);
  if (!doc)
    return false;
  const JsonVal root = doc.root();
  if (!root.isObject()) {
    error = "expected object";
    return false;
  }
  replace = false;
  if (const JsonVal rep = root["replace"]) {
    if (!rep.isBool()) {
      error = "replace must be boolean";
      return false;
    }
    replace = rep.asBool();
  }
  const JsonVal values = root["values"];
  if (!values.isArray()) {
    error = "values must be an array";
    return false;
  }
  for (const JsonVal value : values.items()) {
    std::string id;
    bool required = true;
    if (value.isString()) {
      id = value.asString();
    } else if (value.isObject()) {
      const JsonVal idVal = value["id"];
      if (!idVal.isString()) {
        error = "entry id must be a string";
        return false;
      }
      id = idVal.asString();
      if (const JsonVal req = value["required"]) {
        if (!req.isBool()) {
          error = "entry required must be boolean";
          return false;
        }
        required = req.asBool();
      }
    } else {
      error = "entry must be a string or object";
      return false;
    }
    Entry entry;
    if (!makeLoaderEntry(id, required, entry)) {
      error = "invalid entry identifier";
      return false;
    }
    entries.push_back(std::move(entry));
  }
  return true;
}

std::vector<TagLoader::Resource>
TagLoader::readZipPack(const std::filesystem::path &path,
                       std::string_view tagsSubdir) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream)
    throw std::runtime_error("cannot open pack " + path.string());
  std::vector<unsigned char> data{std::istreambuf_iterator<char>(stream), {}};
  if (stream.bad() || data.size() < 22)
    throw std::runtime_error("invalid ZIP pack: " + path.string());
  const std::size_t min = data.size() > 65557 ? data.size() - 65557 : 0;
  std::size_t eocd = data.size() - 22;
  while (readU32Le(data, eocd) != 0x06054b50 ||
         eocd + 22 + readU16Le(data, eocd + 20) != data.size()) {
    if (eocd == min)
      throw std::runtime_error("missing ZIP end record: " + path.string());
    --eocd;
  }
  const auto count = readU16Le(data, eocd + 10);
  if (readU16Le(data, eocd + 4) != 0 || readU16Le(data, eocd + 6) != 0 ||
      readU16Le(data, eocd + 8) != count || count == 0xffff ||
      readU32Le(data, eocd + 12) == 0xffffffff ||
      readU32Le(data, eocd + 16) == 0xffffffff) {
    throw std::runtime_error("ZIP64 or multi-disk pack is unsupported: " +
                             path.string());
  }
  const auto directorySize = readU32Le(data, eocd + 12);
  std::size_t cursor = readU32Le(data, eocd + 16);
  if (cursor > eocd || directorySize > eocd - cursor)
    throw std::runtime_error("invalid ZIP directory");
  const auto directoryEnd = cursor + directorySize;
  const std::string marker = "/tags/" + std::string(tagsSubdir) + "/";

  std::vector<Resource> out;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (cursor > directoryEnd || directoryEnd - cursor < 46 ||
        readU32Le(data, cursor) != 0x02014b50)
      throw std::runtime_error("invalid ZIP directory entry");
    const auto flags = readU16Le(data, cursor + 8);
    const auto method = readU16Le(data, cursor + 10);
    const auto expectedCrc = readU32Le(data, cursor + 16);
    const auto compressed = readU32Le(data, cursor + 20);
    const auto size = readU32Le(data, cursor + 24);
    const auto nameLen = readU16Le(data, cursor + 28);
    const auto extraLen = readU16Le(data, cursor + 30);
    const auto commentLen = readU16Le(data, cursor + 32);
    const auto local = readU32Le(data, cursor + 42);
    const std::size_t length = 46u + nameLen + extraLen + commentLen;
    if (length > directoryEnd - cursor)
      throw std::runtime_error("truncated ZIP directory entry");
    const std::string name(
        reinterpret_cast<const char *>(data.data() + cursor + 46), nameLen);
    cursor += length;
    const auto id = resourceTagId(name, marker);
    if (!id)
      continue;
    if ((flags & 1) || (method != 0 && method != 8) ||
        compressed == 0xffffffff || size == 0xffffffff ||
        local == 0xffffffff) {
      throw std::runtime_error("unsupported ZIP tag resource " + name);
    }
    if (size > 16u * 1024u * 1024u)
      throw std::runtime_error("ZIP tag resource exceeds 16 MiB: " + name);
    if (local > data.size() || data.size() - local < 30 ||
        readU32Le(data, local) != 0x04034b50) {
      throw std::runtime_error("invalid ZIP local header: " + name);
    }
    const std::size_t start = static_cast<std::size_t>(local) + 30u +
                              readU16Le(data, local + 26) +
                              readU16Le(data, local + 28);
    if (start > data.size() || compressed > data.size() - start)
      throw std::runtime_error("truncated ZIP resource: " + name);
    std::string contents(size, '\0');
    if (method == 0) {
      if (compressed != size)
        throw std::runtime_error("invalid stored ZIP resource: " + name);
      std::copy_n(data.data() + start, size, contents.data());
    } else {
      z_stream z{};
      z.next_in = data.data() + start;
      z.avail_in = compressed;
      unsigned char dummy = 0;
      z.next_out =
          size ? reinterpret_cast<Bytef *>(contents.data()) : &dummy;
      z.avail_out = size ? size : 1;
      if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
        throw std::runtime_error("ZIP inflate initialization failed");
      const int status = inflate(&z, Z_FINISH);
      inflateEnd(&z);
      if (status != Z_STREAM_END || z.total_out != size ||
          z.total_in != compressed)
        throw std::runtime_error("invalid ZIP deflate stream: " + name);
    }
    const auto crc = crc32(0, reinterpret_cast<const Bytef *>(contents.data()),
                           static_cast<uInt>(contents.size()));
    if (crc != expectedCrc)
      throw std::runtime_error("ZIP CRC mismatch: " + name);
    out.push_back({*id, std::move(contents), path.string() + ":" + name});
  }
  if (cursor != directoryEnd)
    throw std::runtime_error("invalid ZIP directory length");
  return out;
}

TagLoader::LoadResult
TagLoader::load(const std::vector<std::filesystem::path> &packs) const {
  LoadResult result;
  Definitions definitions;
  for (const auto &source : vanillaSources_) {
    auto &out = definitions[std::string(source.name)];
    std::istringstream input{std::string(source.entries)};
    std::string token;
    while (std::getline(input, token, ',')) {
      if (token.empty())
        continue;
      const bool required = token.back() != '?';
      if (!required)
        token.pop_back();
      Entry entry;
      if (!makeLoaderEntry(token, required, entry))
        throw std::logic_error("invalid vanilla tag source");
      out.push_back(std::move(entry));
    }
  }

  try {
    bool touchedAny = false;
    const std::filesystem::path relSubdir(tagsSubdir_);
    for (const auto &pack : packs) {
      const auto apply = [&](const Resource &resource) {
        bool replace = false;
        std::vector<Entry> entries;
        std::string error;
        if (!parseTagJson(resource.data, replace, entries, error)) {
          result.diagnostics.push_back("invalid tag " + resource.id + " in " +
                                       resource.origin + ": " + error);
          return;
        }
        touchedAny = true;
        auto &target = definitions[resource.id];
        if (replace)
          target.clear();
        target.insert(target.end(), entries.begin(), entries.end());
      };

      if (std::filesystem::is_regular_file(pack)) {
        for (const auto &resource : readZipPack(pack, tagsSubdir_))
          apply(resource);
        continue;
      }
      if (!std::filesystem::is_directory(pack)) {
        result.diagnostics.push_back("pack is not a directory: " +
                                     pack.string());
        return result;
      }
      const auto data = pack / "data";
      if (!std::filesystem::exists(data))
        continue;
      for (const auto &ns : std::filesystem::directory_iterator(data)) {
        if (!ns.is_directory())
          continue;
        const auto base = ns.path() / "tags" / relSubdir;
        if (!std::filesystem::exists(base))
          continue;
        for (const auto &file :
             std::filesystem::recursive_directory_iterator(base)) {
          if (!file.is_regular_file() || file.path().extension() != ".json")
            continue;
          auto relative = std::filesystem::relative(file.path(), base);
          relative.replace_extension();
          std::string id =
              ns.path().filename().string() + ":" + relative.generic_string();
          if (!canonicalizeIdentifier(id)) {
            result.diagnostics.push_back("invalid tag path: " +
                                         file.path().string());
            continue;
          }
          std::ifstream stream(file.path(), std::ios::binary);
          if (!stream)
            throw std::runtime_error("cannot read " + file.path().string());
          std::string json{std::istreambuf_iterator<char>(stream), {}};
          if (stream.bad())
            throw std::runtime_error("cannot read " + file.path().string());
          apply({std::move(id), std::move(json), file.path().string()});
        }
      }
    }

    // Build dependency graph matching Java 26.1 DependencySorter.java:31-48 and
    // TagLoader.java:97-140: add required dependencies before optional ones,
    // skip any cycle-closing edge with a diagnostic warning instead of aborting
    // the entire tag reload, and let tryBuildTag resolve all valid tags.
    std::map<std::string, std::set<std::string>, std::less<>> edges;
    std::function<bool(const std::string &, const std::string &,
                       std::set<std::string> &)>
        reaches = [&](const auto &from, const auto &target, auto &seen) {
          if (from == target)
            return true;
          if (!seen.insert(from).second)
            return false;
          for (const auto &next : edges[from]) {
            if (reaches(next, target, seen))
              return true;
          }
          return false;
        };

    for (bool required : {true, false}) {
      for (const auto &[id, entries] : definitions) {
        for (const auto &entry : entries) {
          if (entry.tag && entry.required == required) {
            std::set<std::string> seen;
            if (reaches(entry.id, id, seen)) {
              result.diagnostics.push_back("cyclic tag dependency in " +
                                           tagsSubdir_ + ": " + id + " -> #" +
                                           entry.id);
            } else {
              edges[id].insert(entry.id);
            }
          }
        }
      }
    }

    ResolvedMap resolved;
    std::set<std::string> visited;
    std::function<void(const std::string &)> build = [&](const auto &id) {
      if (!visited.insert(id).second)
        return;
      for (const auto &dependency : edges[id])
        build(dependency);
      auto definition = definitions.find(id);
      if (definition == definitions.end())
        return;
      // Preserve first-occurrence declaration order (matching Java 26.1
      // TagLoader.tryBuildTag LinkedHashSet, TagLoader.java:98).
      std::vector<std::string> values;
      std::set<std::string> seenValues;
      auto appendUnique = [&](const std::string &member) {
        if (seenValues.insert(member).second)
          values.push_back(member);
      };
      bool valid = true;
      for (const auto &entry : definition->second) {
        if (entry.tag) {
          const auto found = resolved.find(entry.id);
          if (found != resolved.end()) {
            for (const auto &member : found->second)
              appendUnique(member);
          } else if (entry.required) {
            valid = false;
            result.diagnostics.push_back(id + ": missing required tag #" +
                                         entry.id);
          }
        } else {
          const bool known = isValidElement_ ? isValidElement_(entry.id) : false;
          if (known) {
            appendUnique(entry.id);
          } else if (entry.required) {
            valid = false;
            result.diagnostics.push_back(id + ": missing required entry " +
                                         entry.id);
          }
        }
      }
      if (valid)
        resolved.emplace(id, std::move(values));
    };
    for (const auto &[id, entries] : definitions) {
      (void)entries;
      build(id);
    }

    result.resolved = std::move(resolved);
    result.hasCustom = touchedAny;
    result.applied = true;
  } catch (const std::exception &e) {
    result.diagnostics.push_back(e.what());
  }
  return result;
}

// ---------------------------------------------------------------------------
// CompiledTagRegistry
// ---------------------------------------------------------------------------

CompiledTagRegistry::CompiledTagRegistry(
    std::span<const std::string_view> builtinTagNames,
    EntriesMap resolvedEntries, std::uint32_t maxElemIndex,
    IndexResolver indexResolver)
    : entries_(std::move(resolvedEntries)),
      builtinTagCount_(static_cast<std::uint16_t>(builtinTagNames.size())),
      maxElemIndex_(maxElemIndex), indexResolver_(indexResolver) {
  // Compute maxElemIndex covering all resolved members as well.
  for (const auto &[tagName, membersVec] : entries_) {
    (void)tagName;
    if (indexResolver_) {
      for (const auto &member : membersVec) {
        if (const auto idx = indexResolver_(member))
          maxElemIndex_ = std::max(maxElemIndex_, *idx + 1u);
      }
    }
  }
  if (maxElemIndex_ == 0)
    maxElemIndex_ = 64u;
  wordsPerTag_ = (static_cast<std::size_t>(maxElemIndex_) + 63u) >> 6u;

  std::vector<bool> assignedBuiltin(builtinTagNames.size(), false);
  phmap::flat_hash_map<std::string_view, std::uint16_t, AnkerlStringHash,
                       std::equal_to<>>
      builtinNameToSlot;
  builtinNameToSlot.reserve(builtinTagNames.size() * 2);
  for (std::size_t i = 0; i < builtinTagNames.size(); ++i)
    builtinNameToSlot.emplace(builtinTagNames[i], static_cast<std::uint16_t>(i));

  std::uint16_t customCount = 0;
  for (const auto &[tagName, _] : entries_) {
    (void)_;
    if (builtinNameToSlot.find(tagName) == builtinNameToSlot.end())
      ++customCount;
  }

  tagCount_ = static_cast<std::uint16_t>(builtinTagCount_ + customCount);
  nameToSlot_.reserve(entries_.size() * 2 + 8);
  slotMembers_.assign(tagCount_, nullptr);
  bitsets_.assign(static_cast<std::size_t>(tagCount_) * wordsPerTag_, 0ULL);

  auto populateSlot = [&](std::uint16_t slot, const std::string &tagName,
                          const std::vector<std::string> &membersVec) {
    nameToSlot_.emplace(tagName, slot);
    slotMembers_[slot] = &membersVec;
    if (!indexResolver_)
      return;
    std::uint64_t *row = bitsets_.data() + static_cast<std::size_t>(slot) * wordsPerTag_;
    for (const auto &member : membersVec) {
      if (const auto idx = indexResolver_(member)) {
        if (*idx < maxElemIndex_)
          row[*idx >> 6u] |= (1ULL << (*idx & 63u));
      }
    }
  };

  std::uint16_t nextCustomSlot = builtinTagCount_;
  for (const auto &[tagName, membersVec] : entries_) {
    const auto bIt = builtinNameToSlot.find(tagName);
    if (bIt != builtinNameToSlot.end()) {
      assignedBuiltin[bIt->second] = true;
      populateSlot(bIt->second, tagName, membersVec);
    } else {
      populateSlot(nextCustomSlot++, tagName, membersVec);
    }
  }
}

void CompiledTagRegistry::rebuildSlotMembers() {
  slotMembers_.assign(tagCount_, nullptr);
  for (const auto &[tagName, membersVec] : entries_) {
    if (const auto it = nameToSlot_.find(tagName); it != nameToSlot_.end()) {
      if (it->second < slotMembers_.size())
        slotMembers_[it->second] = &membersVec;
    }
  }
}

CompiledTagRegistry::CompiledTagRegistry(const CompiledTagRegistry &other)
    : entries_(other.entries_), nameToSlot_(other.nameToSlot_),
      bitsets_(other.bitsets_), wordsPerTag_(other.wordsPerTag_),
      builtinTagCount_(other.builtinTagCount_), tagCount_(other.tagCount_),
      maxElemIndex_(other.maxElemIndex_), indexResolver_(other.indexResolver_) {
  rebuildSlotMembers();
}

CompiledTagRegistry &
CompiledTagRegistry::operator=(const CompiledTagRegistry &other) {
  if (this == &other)
    return *this;
  CompiledTagRegistry copy(other);
  swap(copy);
  return *this;
}

void CompiledTagRegistry::swap(CompiledTagRegistry &other) {
  // Keys own their strings. std::map::swap preserves node addresses, so
  // slotMembers_ travels with entries_ without any allocation or rebinding.
  nameToSlot_.swap(other.nameToSlot_);
  entries_.swap(other.entries_);
  slotMembers_.swap(other.slotMembers_);
  bitsets_.swap(other.bitsets_);
  std::swap(wordsPerTag_, other.wordsPerTag_);
  std::swap(builtinTagCount_, other.builtinTagCount_);
  std::swap(tagCount_, other.tagCount_);
  std::swap(maxElemIndex_, other.maxElemIndex_);
  std::swap(indexResolver_, other.indexResolver_);
}

CompiledTagRegistry::CompiledTagRegistry(CompiledTagRegistry &&other) {
  swap(other);
}

CompiledTagRegistry &
CompiledTagRegistry::operator=(CompiledTagRegistry &&other) {
  if (this != &other) {
    CompiledTagRegistry moved(std::move(other));
    swap(moved);
  }
  return *this;
}

std::optional<std::uint16_t>
CompiledTagRegistry::findTagSlot(std::string_view tag) const noexcept {
  char buf[256];
  std::string heapFallback;
  const std::string_view key =
      TagLoader::canonicalizeTagKey(tag, buf, heapFallback);
  const auto it = nameToSlot_.find(key);
  return it != nameToSlot_.end() ? std::optional<std::uint16_t>(it->second)
                                 : std::nullopt;
}

bool CompiledTagRegistry::hasTag(std::string_view tag) const noexcept {
  return findTagSlot(tag).has_value();
}

std::optional<bool>
CompiledTagRegistry::contains(std::string_view tag,
                              std::uint32_t elemIdx) const noexcept {
  const auto slot = findTagSlot(tag);
  if (!slot)
    return std::nullopt;
  return contains(*slot, elemIdx);
}

std::optional<bool>
CompiledTagRegistry::containsByName(std::string_view tag,
                                    std::string_view elemName) const noexcept {
  const auto slot = findTagSlot(tag);
  if (!slot)
    return std::nullopt;
  if (!indexResolver_)
    return false;
  const auto elemIdx = indexResolver_(elemName);
  if (!elemIdx)
    return false;
  return contains(*slot, *elemIdx);
}

std::vector<std::string_view>
CompiledTagRegistry::members(std::uint16_t tagSlot) const {
  if (tagSlot >= tagCount_ || slotMembers_[tagSlot] == nullptr)
    return {};
  const auto &vec = *slotMembers_[tagSlot];
  std::vector<std::string_view> out;
  out.reserve(vec.size());
  for (const auto &s : vec)
    out.push_back(s);
  return out;
}

std::vector<std::string_view>
CompiledTagRegistry::members(std::string_view tag) const {
  const auto slot = findTagSlot(tag);
  if (!slot)
    return {};
  return members(*slot);
}

// ---------------------------------------------------------------------------
// WorldTagBundle
// ---------------------------------------------------------------------------

bool WorldTagBundle::hasTag(const Block &block, BlockTag tag) const noexcept {
  return blocks.contains(static_cast<std::uint16_t>(tag), block.index());
}

bool WorldTagBundle::hasTag(const BlockState &state,
                            BlockTag tag) const noexcept {
  return blocks.contains(static_cast<std::uint16_t>(tag),
                         state.block().index());
}

bool WorldTagBundle::hasTag(const Item &item, ItemTag tag) const noexcept {
  return items.contains(static_cast<std::uint16_t>(tag),
                        static_cast<std::uint32_t>(item.index()));
}

bool vanillaBlockTagContainsName(BlockTag tag,
                                 std::string_view blockName) noexcept {
  static_assert(std::size(kBuiltinBlockTags) == kBlockTagCount);
  const auto slot = static_cast<std::size_t>(tag);
  if (slot >= std::size(kBuiltinBlockTags))
    return false;
  const BuiltinTagDesc &desc = kBuiltinBlockTags[slot];
  for (std::size_t i = 0; i < desc.count; ++i) {
    if (kBuiltinBlockTagMembers[desc.offset + i] == blockName)
      return true;
  }
  return false;
}

const std::shared_ptr<const WorldTagBundle> &vanillaTagBundle() {
  static const std::shared_ptr<const WorldTagBundle> kBundle = []() {
    auto bundle = std::make_shared<WorldTagBundle>();
    bundle->blocks = CompiledTagRegistry(
        kBlockTagNames,
        entriesFromBuiltin(kBuiltinBlockTags, kBuiltinBlockTagMembers),
        std::max<std::uint32_t>(
            static_cast<std::uint32_t>(blockRegistry().size()), 2048u),
        &findBlockIndex);
    bundle->items = CompiledTagRegistry(
        kItemTagNames,
        entriesFromBuiltin(kBuiltinItemTags, kBuiltinItemTagMembers),
        std::max<std::uint32_t>(static_cast<std::uint32_t>(allItems().size()),
                                2048u),
        &findItemIndex);
    bundle->entityTypes = CompiledTagRegistry(
        kEntityTypeTagNames,
        entriesFromBuiltin(kBuiltinEntityTypeTags,
                           kBuiltinEntityTypeTagMembers),
        std::max<std::uint32_t>(
            static_cast<std::uint32_t>(entityRegistry().size()), 256u),
        &findEntityTypeIndex);
    bundle->biomes = CompiledTagRegistry(
        kBiomeTagNames,
        entriesFromBuiltin(kBuiltinBiomeTags, kBuiltinBiomeTagMembers),
        std::max<std::uint32_t>(
            static_cast<std::uint32_t>(std::size(tuff::kVanillaBiomeNames)), 128u),
        &findBiomeIndex);
    bundle->structures = CompiledTagRegistry(
        kStructureTagNames,
        entriesFromBuiltin(kBuiltinStructureTags, kBuiltinStructureTagMembers),
        std::max<std::uint32_t>(
            static_cast<std::uint32_t>(std::size(kVanillaStructureNames)), 64u),
        &findStructureIndex);
    return bundle;
  }();
  return kBundle;
}

TagReloadResult
reloadWorldTagBundle(const std::vector<std::filesystem::path> &packs) {
  TagReloadResult result;
  const auto &vanilla = vanillaTagBundle();
  if (packs.empty()) {
    result.applied = true;
    result.bundle = vanilla;
    return result;
  }

  auto blockRes = blockTagLoader().load(packs);
  auto itemRes = itemTagLoader().load(packs);
  auto entityRes = entityTypeTagLoader().load(packs);
  auto biomeRes = biomeTagLoader().load(packs);
  auto structureRes = structureTagLoader().load(packs);

  auto appendDiags = [&](std::vector<std::string> &diags) {
    result.diagnostics.insert(result.diagnostics.end(),
                              std::make_move_iterator(diags.begin()),
                              std::make_move_iterator(diags.end()));
  };
  appendDiags(blockRes.diagnostics);
  appendDiags(itemRes.diagnostics);
  appendDiags(entityRes.diagnostics);
  appendDiags(biomeRes.diagnostics);
  appendDiags(structureRes.diagnostics);

  if (!blockRes.applied || !itemRes.applied || !entityRes.applied ||
      !biomeRes.applied || !structureRes.applied) {
    result.applied = false;
    return result;
  }

  auto next = std::make_shared<WorldTagBundle>();
  next->hasCustomBlocks =
      blockRes.hasCustom && (blockRes.resolved != vanilla->blocks.entries());
  next->hasCustomItems =
      itemRes.hasCustom && (itemRes.resolved != vanilla->items.entries());
  next->hasCustomEntityTypes =
      entityRes.hasCustom &&
      (entityRes.resolved != vanilla->entityTypes.entries());
  next->hasCustomBiomes =
      biomeRes.hasCustom && (biomeRes.resolved != vanilla->biomes.entries());
  next->hasCustomStructures =
      structureRes.hasCustom &&
      (structureRes.resolved != vanilla->structures.entries());
  next->hasCustomAny = next->hasCustomBlocks || next->hasCustomItems ||
                       next->hasCustomEntityTypes || next->hasCustomBiomes ||
                       next->hasCustomStructures;

  next->blocks = next->hasCustomBlocks
                     ? CompiledTagRegistry(kBlockTagNames,
                                           std::move(blockRes.resolved),
                                           vanilla->blocks.maxElemIndex(),
                                           &findBlockIndex)
                     : vanilla->blocks;
  next->items = next->hasCustomItems
                    ? CompiledTagRegistry(kItemTagNames,
                                          std::move(itemRes.resolved),
                                          vanilla->items.maxElemIndex(),
                                          &findItemIndex)
                    : vanilla->items;
  next->entityTypes =
      next->hasCustomEntityTypes
          ? CompiledTagRegistry(kEntityTypeTagNames,
                                std::move(entityRes.resolved),
                                vanilla->entityTypes.maxElemIndex(),
                                &findEntityTypeIndex)
          : vanilla->entityTypes;
  next->biomes = next->hasCustomBiomes
                     ? CompiledTagRegistry(kBiomeTagNames,
                                           std::move(biomeRes.resolved),
                                           vanilla->biomes.maxElemIndex(),
                                           &findBiomeIndex)
                     : vanilla->biomes;
  next->structures =
      next->hasCustomStructures
          ? CompiledTagRegistry(kStructureTagNames,
                                std::move(structureRes.resolved),
                                vanilla->structures.maxElemIndex(),
                                &findStructureIndex)
          : vanilla->structures;

  result.applied = true;
  result.bundle = std::move(next);
  return result;
}

} // namespace tuff
