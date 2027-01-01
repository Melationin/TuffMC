#pragma once
#include <tuff_plugin/server.h>

namespace tuff::plugin {
class Game;
void installServer(TpServerApi &, Game &);
void releaseServer(Game &, uint64_t generation) noexcept;
} // namespace tuff::plugin
