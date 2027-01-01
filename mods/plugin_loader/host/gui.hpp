#pragma once
#include <tuff_plugin/gui.h>

namespace tuff::plugin {
class Game;
void installGui(TpGuiApi &, Game &);
void releaseGui(void *ctx) noexcept;
} // namespace tuff::plugin
