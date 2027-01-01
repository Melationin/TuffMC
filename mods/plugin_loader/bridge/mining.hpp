#pragma once

#include "tuff/core/pos.hpp"
#include <cstdint>

namespace tuff {
class BlockState;
class ServerPlayer;
class ServerPlayerGameMode;
class World;

namespace plugin {
struct MiningSink {
  virtual ~MiningSink() = default;
  virtual bool before(World &, ServerPlayer &, Pos, const BlockState &,
                      std::uint64_t action) = 0;
  virtual void after(World &, ServerPlayer &, Pos, const BlockState &,
                     std::uint64_t action) = 0;
};

// Main thread only. The host owns the sink and unbinds each world at a
// management boundary before destroying either object. No default host.
void bindMining(World &, MiningSink *);
MiningSink *miningSink(World &);

bool allowMining(MiningSink &, ServerPlayerGameMode &, ServerPlayer &, Pos,
                 const BlockState &, std::uint64_t &action);
void finishDelayedMining(ServerPlayerGameMode &, Pos);
} // namespace plugin
} // namespace tuff
