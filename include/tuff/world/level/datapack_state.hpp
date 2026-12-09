#pragma once
/// @file datapack_state.hpp
/// @brief 轻量级服务端数据包选集（`/datapack`、`/reload`）与 `/trigger` 目标状态存储。
///        保持与 `Scoreboard` 和网络层解耦，供 `World` 与 `command::Context` 共享。

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

struct DataPackState {
  std::vector<std::string> enabledPacks{"vanilla"};
  std::vector<std::string> disabledPacks;
  // Unselected packs discovered on disk (e.g. via /datapack list or --safeMode)
  // that have NOT been explicitly disabled, so /reload can still auto-enable them.
  std::vector<std::string> discoveredPacks;
  std::set<std::string, std::less<>> featurePacks;

  std::function<std::vector<std::string>()> discoverPacks;
  std::function<bool(const std::vector<std::string> &enabledPacks,
                     std::string *outError)>
      reloadCallback;

  bool isEnabled(std::string_view id) const noexcept;
  bool isDisabled(std::string_view id) const noexcept;
  bool isDiscovered(std::string_view id) const noexcept;
  bool isAvailableUnselected(std::string_view id) const noexcept;
  bool isFeaturePack(std::string_view id) const noexcept;
  std::vector<std::string> availableUnselectedPacks() const;
  void discoverNewPacks();
  void configureSafeMode(std::span<const std::string> discoveredOnDisk = {});
};

struct TriggerStore {
  struct PlayerTriggerState {
    int value = 0;
    bool primed = false;
  };
  struct ObjectiveData {
    std::string displayName;
    std::map<std::string, PlayerTriggerState, std::less<>> scores;
  };

  std::map<std::string, ObjectiveData, std::less<>> objectives;

  void defineObjective(std::string name, std::string displayName = {});
  bool hasObjective(std::string_view name) const noexcept;
  bool enableForPlayer(std::string_view playerKey, std::string_view objective);
  std::optional<int> getScore(std::string_view playerKey,
                              std::string_view objective) const noexcept;
  void setScore(std::string_view playerKey, std::string_view objective,
                int value, bool primed = false);
  bool isPrimed(std::string_view playerKey,
                std::string_view objective) const noexcept;
  std::vector<std::string> primedObjectives(std::string_view playerKey) const;

  std::function<bool(std::string_view objective)> isObjectiveValidHook;
  std::function<bool(std::string_view playerKey, std::string_view objective)>
      isPrimedHook;
  std::function<std::optional<int>(std::string_view playerKey,
                                   std::string_view objective, int delta,
                                   bool isSet)>
      triggerHook;
  std::function<std::vector<std::string>(std::string_view playerKey)>
      listPrimedHook;
};

} // namespace tuff
