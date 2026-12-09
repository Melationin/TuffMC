#include "tuff/world/level/datapack_state.hpp"

#include <algorithm>

namespace tuff {

bool DataPackState::isEnabled(std::string_view id) const noexcept {
  return std::find(enabledPacks.begin(), enabledPacks.end(), id) !=
         enabledPacks.end();
}

bool DataPackState::isDisabled(std::string_view id) const noexcept {
  return std::find(disabledPacks.begin(), disabledPacks.end(), id) !=
         disabledPacks.end();
}

bool DataPackState::isDiscovered(std::string_view id) const noexcept {
  return std::find(discoveredPacks.begin(), discoveredPacks.end(), id) !=
         discoveredPacks.end();
}

bool DataPackState::isAvailableUnselected(std::string_view id) const noexcept {
  return !isEnabled(id) && (isDisabled(id) || isDiscovered(id));
}

bool DataPackState::isFeaturePack(std::string_view id) const noexcept {
  return featurePacks.find(id) != featurePacks.end();
}

std::vector<std::string> DataPackState::availableUnselectedPacks() const {
  std::vector<std::string> out;
  out.reserve(disabledPacks.size() + discoveredPacks.size());
  for (const std::string &pack : disabledPacks) {
    if (!isEnabled(pack) &&
        std::find(out.begin(), out.end(), pack) == out.end()) {
      out.push_back(pack);
    }
  }
  for (const std::string &pack : discoveredPacks) {
    if (!isEnabled(pack) &&
        std::find(out.begin(), out.end(), pack) == out.end()) {
      out.push_back(pack);
    }
  }
  return out;
}

void DataPackState::discoverNewPacks() {
  if (!discoverPacks)
    return;
  // Aligns with 26.1 PackRepository.reload() + DataPackCommand.list*Packs +
  // ReloadCommand.discoverNewPacks: refresh discovered unselected packs WITHOUT
  // mutating enabledPacks or explicitly disabledPacks.
  const auto available = discoverPacks();
  std::vector<std::string> nextDiscovered;
  nextDiscovered.reserve(available.size());
  for (const std::string &pack : available) {
    if (!isEnabled(pack) && !isDisabled(pack) &&
        std::find(nextDiscovered.begin(), nextDiscovered.end(), pack) ==
            nextDiscovered.end()) {
      nextDiscovered.push_back(pack);
    }
  }
  discoveredPacks = std::move(nextDiscovered);
}

void DataPackState::configureSafeMode(
    std::span<const std::string> discoveredOnDisk) {
  // Matches 26.1 MinecraftServer.configurePackRepository(safeMode=true) ->
  // configureRepositoryWithSelection(..., List.of("vanilla"), ..., disableInactive=false):
  // enabled = {"vanilla"}, disabled = {} (so saving level.dat in safeMode does not
  // mark previously enabled packs as disabled on the next normal boot).
  enabledPacks = {"vanilla"};
  disabledPacks.clear();
  discoveredPacks.clear();
  discoveredPacks.reserve(discoveredOnDisk.size());
  for (const std::string &pack : discoveredOnDisk) {
    if (pack != "vanilla" &&
        std::find(discoveredPacks.begin(), discoveredPacks.end(), pack) ==
            discoveredPacks.end()) {
      discoveredPacks.push_back(pack);
    }
  }
}

void TriggerStore::defineObjective(std::string name, std::string displayName) {
  if (name.empty())
    return;
  auto [it, inserted] = objectives.try_emplace(std::move(name));
  if (!displayName.empty())
    it->second.displayName = std::move(displayName);
  else if (inserted && it->second.displayName.empty())
    it->second.displayName = it->first;
}

bool TriggerStore::hasObjective(std::string_view name) const noexcept {
  if (isObjectiveValidHook)
    return isObjectiveValidHook(name);
  return objectives.find(name) != objectives.end();
}

bool TriggerStore::enableForPlayer(std::string_view playerKey,
                                   std::string_view objective) {
  auto it = objectives.find(objective);
  if (it == objectives.end())
    return false;
  auto &entry = it->second.scores[std::string(playerKey)];
  entry.primed = true;
  return true;
}

std::optional<int> TriggerStore::getScore(std::string_view playerKey,
                                          std::string_view objective) const
    noexcept {
  const auto it = objectives.find(objective);
  if (it == objectives.end())
    return std::nullopt;
  const auto pit = it->second.scores.find(playerKey);
  if (pit == it->second.scores.end())
    return std::nullopt;
  return pit->second.value;
}

void TriggerStore::setScore(std::string_view playerKey,
                            std::string_view objective, int value,
                            bool primed) {
  auto it = objectives.find(objective);
  if (it == objectives.end()) {
    defineObjective(std::string(objective));
    it = objectives.find(objective);
  }
  auto &entry = it->second.scores[std::string(playerKey)];
  entry.value = value;
  entry.primed = primed;
}

bool TriggerStore::isPrimed(std::string_view playerKey,
                            std::string_view objective) const noexcept {
  if (isPrimedHook)
    return isPrimedHook(playerKey, objective);
  const auto it = objectives.find(objective);
  if (it == objectives.end())
    return false;
  const auto pit = it->second.scores.find(playerKey);
  return pit != it->second.scores.end() && pit->second.primed;
}

std::vector<std::string>
TriggerStore::primedObjectives(std::string_view playerKey) const {
  if (listPrimedHook)
    return listPrimedHook(playerKey);
  std::vector<std::string> out;
  for (const auto &[name, obj] : objectives) {
    const auto pit = obj.scores.find(playerKey);
    if (pit != obj.scores.end() && pit->second.primed)
      out.push_back(name);
  }
  return out;
}

} // namespace tuff
