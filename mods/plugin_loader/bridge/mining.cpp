#include "mining.hpp"
#include "tuff/world/entity/player_game_mode.hpp"

namespace tuff::plugin {
namespace {
thread_local FlatHashMap<World *, MiningSink *> bindings;
thread_local std::uint64_t nextAction = 0;

// Only the deferred completion lacks Session::playerAction's update and ACK.
// Keep this marker on the stack, including across other Mods' early returns.
struct Delayed;
thread_local Delayed *delayed = nullptr;
struct Delayed {
  ServerPlayerGameMode &mode;
  Pos pos;
  Delayed *previous = delayed;
  ~Delayed() { delayed = previous; }
};
} // namespace

void bindMining(World &world, MiningSink *sink) {
  if (sink)
    bindings[&world] = sink;
  else
    bindings.erase(&world);
}

MiningSink *miningSink(World &world) {
  const auto it = bindings.find(&world);
  return it == bindings.end() ? nullptr : it->second;
}

bool allowMining(MiningSink &sink, ServerPlayerGameMode &mode,
                 ServerPlayer &player, Pos pos, const BlockState &old,
                 std::uint64_t &action) {
  action = ++nextAction;
  if (sink.before(mode.world(), player, pos, old, action))
    return true;
  if (delayed && &delayed->mode == &mode && delayed->pos == pos)
    mode.blockUpdate(pos, old); // Attached session only. No synthetic sequence.
  return false;
}

void finishDelayedMining(ServerPlayerGameMode &mode, Pos pos) {
  Delayed frame{mode, pos};
  delayed = &frame;
  mode.tryDestroyBlock(pos);
}
} // namespace tuff::plugin
