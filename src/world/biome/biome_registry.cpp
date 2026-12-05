#include "tuff/world/biome/biome_registry.hpp"

#include <algorithm>
#include <mutex>

namespace tuff {
namespace {

constexpr std::string_view kMinecraftPrefix = "minecraft:";

bool hasNamespace(std::string_view name) noexcept {
  return name.find(':') != std::string_view::npos;
}

std::string normalizeBiomeName(std::string_view raw) {
  if (raw.empty())
    return std::string(kVanillaBiomeNames[kDefaultBiomeId]);
  if (hasNamespace(raw))
    return std::string(raw);
  std::string out;
  out.reserve(kMinecraftPrefix.size() + raw.size());
  out.append(kMinecraftPrefix);
  out.append(raw);
  return out;
}

} // namespace

BiomeRegistry &BiomeRegistry::instance() {
  static BiomeRegistry registry;
  return registry;
}

BiomeId BiomeRegistry::findVanilla(std::string_view name) noexcept {
  if (name.empty())
    return kInvalidBiomeId;
  std::string_view full = name;
  char stackBuf[64];
  if (!hasNamespace(name)) {
    const std::size_t total = kMinecraftPrefix.size() + name.size();
    if (total > sizeof(stackBuf))
      return kInvalidBiomeId;
    std::copy(kMinecraftPrefix.begin(), kMinecraftPrefix.end(), stackBuf);
    std::copy(name.begin(), name.end(), stackBuf + kMinecraftPrefix.size());
    full = std::string_view(stackBuf, total);
  }
  auto it = std::lower_bound(kVanillaBiomeNames.begin(),
                             kVanillaBiomeNames.end(), full);
  if (it != kVanillaBiomeNames.end() && *it == full)
    return static_cast<BiomeId>(it - kVanillaBiomeNames.begin());
  return kInvalidBiomeId;
}

BiomeId BiomeRegistry::find(std::string_view name) const noexcept {
  if (name.empty())
    return kInvalidBiomeId;
  if (const BiomeId vanilla = findVanilla(name); vanilla != kInvalidBiomeId)
    return vanilla;
  std::shared_lock lock(customMutex_);
  if (hasNamespace(name)) {
    auto it = customByName_.find(name);
    return it == customByName_.end() ? kInvalidBiomeId : it->second;
  }
  char stackBuf[128];
  const std::size_t total = kMinecraftPrefix.size() + name.size();
  if (total <= sizeof(stackBuf)) {
    std::copy(kMinecraftPrefix.begin(), kMinecraftPrefix.end(), stackBuf);
    std::copy(name.begin(), name.end(), stackBuf + kMinecraftPrefix.size());
    auto it = customByName_.find(std::string_view(stackBuf, total));
    return it == customByName_.end() ? kInvalidBiomeId : it->second;
  }
  const std::string normalized = normalizeBiomeName(name);
  auto it = customByName_.find(std::string_view(normalized));
  return it == customByName_.end() ? kInvalidBiomeId : it->second;
}

BiomeId BiomeRegistry::intern(std::string_view name) {
  if (name.empty())
    return kDefaultBiomeId;
  if (const BiomeId vanilla = findVanilla(name); vanilla != kInvalidBiomeId)
    return vanilla;
  const std::string normalized = normalizeBiomeName(name);
  {
    std::shared_lock lock(customMutex_);
    auto it = customByName_.find(std::string_view(normalized));
    if (it != customByName_.end())
      return it->second;
  }
  std::unique_lock lock(customMutex_);
  auto it = customByName_.find(std::string_view(normalized));
  if (it != customByName_.end())
    return it->second;
  const BiomeId id =
      static_cast<BiomeId>(kVanillaBiomeCount + customNames_.size());
  auto owned = std::make_unique<std::string>(normalized);
  const std::string_view stableView(*owned);
  customNames_.push_back(std::move(owned));
  customByName_.emplace(stableView, id);
  return id;
}

std::string_view BiomeRegistry::name(BiomeId id) const noexcept {
  if (id < kVanillaBiomeCount)
    return kVanillaBiomeNames[id];
  if (id == kInvalidBiomeId)
    return kVanillaBiomeNames[kDefaultBiomeId];
  std::shared_lock lock(customMutex_);
  const std::size_t customIdx =
      static_cast<std::size_t>(id) - kVanillaBiomeCount;
  if (customIdx < customNames_.size() && customNames_[customIdx])
    return *customNames_[customIdx];
  return kVanillaBiomeNames[kDefaultBiomeId];
}

std::size_t BiomeRegistry::count() const noexcept {
  std::shared_lock lock(customMutex_);
  return kVanillaBiomeCount + customNames_.size();
}

} // namespace tuff
