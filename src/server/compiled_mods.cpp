#include "tuff/server/compiled_mods.hpp"

namespace tuff::server {

CompiledMods compiledMods() noexcept {
  return {{}, {}, R"({"schema_version":1,"digest":null,"mods":[]})"};
}

} // namespace tuff::server
