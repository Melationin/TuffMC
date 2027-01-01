#pragma once
#include <tuff_plugin/world.h>

namespace tuff::command { struct Context; class Dispatcher; }
namespace tuff::plugin {
class Game;
void installWorld(TpWorldApi &, Game &);

// Construct on the engine thread after the server has populated its command
// context. Destroy before managers/context go away. One binding per thread.
class WorldBinding {
public:
  explicit WorldBinding(command::Context &, command::Dispatcher * = nullptr);
  ~WorldBinding();
  WorldBinding(const WorldBinding &) = delete;
  WorldBinding &operator=(const WorldBinding &) = delete;
};
// Call on Instance retirement with api_.context (generation-specific).
TpStatus dispatchNative(void *, TpHandle, TpString, int32_t *);
void releaseWorld(void *ctx) noexcept;
} // namespace tuff::plugin
