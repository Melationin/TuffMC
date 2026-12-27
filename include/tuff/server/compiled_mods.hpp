#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace tuff::server {

struct CompiledMod {
  std::string_view id, version, target;
  unsigned mixinApi;
  std::size_t injections, sites;
};

struct CompiledMods {
  std::span<const CompiledMod> entries;
  std::string_view digest, json;
};

// Views refer to immutable storage linked directly into tuff_server.
CompiledMods compiledMods() noexcept;

} // namespace tuff::server
