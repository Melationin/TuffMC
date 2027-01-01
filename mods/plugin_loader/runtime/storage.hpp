#pragma once

#include <tuff_plugin/abi.h>

#include <filesystem>
#include <map>
#include <string>

namespace tuff::plugin {

// Engine thread only. Replacement candidates can read but never initialize files.
class Storage {
public:
  Storage(const std::filesystem::path &serverDir, const std::string &pluginId, bool candidate = false);
  TpStatus get(TpString key, char *buffer, uint32_t *capacity);
  TpStatus put(TpString key, TpString value);
  // Fallback declares the field type: true/false, signed decimal integer, or text.
  TpStatus config(TpString key, TpString fallback, char *buffer, uint32_t *capacity);
  void reload();
  void commit() noexcept { candidate_ = false; }

private:
  std::filesystem::path server_;
  std::string id_;
  bool candidate_, configOnDisk_ = false;
  std::map<std::string, std::string> defaults_, settings_, data_;
  std::string configText_;
};

} // namespace tuff::plugin
