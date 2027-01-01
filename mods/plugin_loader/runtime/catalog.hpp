#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::plugin {

struct CandidateFile {
  std::filesystem::path path;
  std::uintmax_t size{};
  std::filesystem::file_time_type modified{}, directoryModified{};
  bool operator==(const CandidateFile &) const = default;
};

struct Package {
  std::string id, version;
  std::uint32_t abiMajor{}, minMinor{};
  std::vector<std::string> required, optional, dependencies;
  std::vector<unsigned char> image;
  std::map<std::string, std::string> constraints, optionalConstraints;
  std::vector<std::string> warnings;
  CandidateFile manifest, library;
};

bool validId(std::string_view id);
// Includes transitive hard dependencies. Stop in reverse publication order.
std::vector<Package> prepare(const std::filesystem::path &pluginsRoot,
                             const std::vector<std::string> &ids,
                             const std::map<std::string, std::string> &active);
// Metadata check for immutable packages. Load only image, never reopen the path.
// Host must separately recheck current dependency versions and capabilities.
void revalidate(const Package &package);

} // namespace tuff::plugin
