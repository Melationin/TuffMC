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

// Single server thread. Each session tracks its own last delivered revisions.
inline std::uint64_t rulesRevision = 1, commandsRevision = 1;
inline bool superSecretSetting = false;
std::string_view version();
nbt::Tag rulePacket(std::uint64_t since);
inline std::string customMOTD = "_";
inline std::string carpetCommandPermissionLevel = "ops";
inline std::string commandPlayer = "ops";
inline std::string commandDraw = "ops";
inline std::string commandTrackAI = "ops";
void installDraw(command::Dispatcher &);
void installTrack(command::Dispatcher &);
inline std::string commandTick = "ops";
inline int pingPlayerListLimit = 12;
using ListedProfile = std::pair<std::string, std::string>;
std::vector<ListedProfile> fakeProfiles(const command::Context &);
int fakeCount(const command::Context &);
void releaseName(const command::Context &, const std::string &);
inline bool creativePlayersLoadChunks = true;
inline bool allowListingFakePlayers = false;
void installSettings(command::Dispatcher &);
void loadSettings(const std::filesystem::path &, const command::Context &, bool readOnly);
void installModules(command::Dispatcher &);
namespace monitor {
void flushEvents(const std::function<void(std::string_view, const nbt::Tag &)> &);
}
void monitorTick(const command::Context &, const std::function<void(std::string_view, std::string_view)> &);
} // namespace tuff::carpet
