#pragma once

#include <tuff/commands/command.hpp>
#include <filesystem>
#include <string>

namespace tuff::carpet {
inline bool enabled(const std::string &permission, const command::Source &src) {
  if (permission == "true")
    return true;
  if (permission == "ops")
    return src.permissionLevel >= 2;
  return permission.size() == 1 && permission[0] >= '0' && permission[0] <= '4' &&
         src.permissionLevel >= permission[0] - '0';
}

inline std::string customMOTD = "_";
inline std::string carpetCommandPermissionLevel = "ops";
inline std::string commandPlayer = "ops";
inline std::string commandTick = "ops";
int fakeCount(const command::Context &);
void releaseName(const command::Context &, const std::string &);
inline bool allowListingFakePlayers = false;
void installSettings(command::Dispatcher &);
void loadSettings(const std::filesystem::path &, const command::Context &, bool readOnly);
void installModules(command::Dispatcher &);
void monitorTick(const command::Context &, const std::function<void(std::string_view, std::string_view)> &);
} // namespace tuff::carpet
