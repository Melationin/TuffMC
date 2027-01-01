#pragma once
// Isolated test only. All game/session/menu/codec code stays real.
#include "game.hpp"
namespace tuff::plugin {
struct InventoryTestContext {
  Game &game;
  std::string plugin;
  bool writable = true;
};
template<class Fn> TpStatus access(void *ctx, bool writing, Fn &&fn) {
  auto &c = *static_cast<InventoryTestContext *>(ctx);
  if (writing && !c.writable)
    return TP_DENIED;
  return fn(c.game, c.plugin);
}
} // namespace tuff::plugin
