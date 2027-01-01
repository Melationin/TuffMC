#pragma once
#include "physics.hpp"
#include "tuff/core/pos.hpp"
#include <optional>
#include <vector>

namespace tuff {
class ServerPlayerGameMode;
struct ItemStack;
struct ItemUseParams;
class BlockState;

namespace plugin {
// Low bit is the hand. Bits 8..10 carry the clicked face for block hits.
// text is the item id (placed block id for TP_PLACE), value is stack count.
// data is the previous block id at pos, empty for untargeted air use.
enum InteractionFlag : unsigned {
  OffHand = 1, BlockUse = 2, ItemOn = 4, AirUse = 8, SecondCell = 16,
  BucketFill = 32, Cauldron = 64, MultiCell = 128
};

// Tie prediction repair to one synchronous packet, never a persistent player.
struct Prediction {
  explicit Prediction(ServerPlayerGameMode &);
  ~Prediction();
  Prediction(const Prediction &) = delete;
  Prediction &operator=(const Prediction &) = delete;
  static void deny(ServerPlayerGameMode &);
  ServerPlayerGameMode &mode;
  Prediction *previous;
  bool denied = false;
};

bool allowUse(Action &, ServerPlayerGameMode &, Pos, int slot,
              const ItemStack &, unsigned flags);

void repairUseOn(ServerPlayerGameMode &, Pos clicked, Pos target, Direction facing,
                 const BlockState &old, const ItemStack &held);
void repairAirBucket(World &, const ItemUseParams &, const ItemStack &,
                     std::vector<Pos> &updates);

struct Placement {
  explicit Placement(ServerPlayerGameMode &);
  bool allow(ServerPlayerGameMode &, Pos, const BlockState &, int slot,
             const ItemStack &, unsigned flags);
  void finish(bool success);
  Action first;
  std::optional<Action> second;
};

// Only the item implementation knows the final raycast/fallback cell. Bind
// by exact params address so callbacks can't accidentally capture another use.
// Finish back at the caller after it has committed the actual inventory slot.
struct BucketUse {
  BucketUse(ServerPlayerGameMode &, int, const ItemStack &, const void *params);
  ~BucketUse();
  BucketUse(const BucketUse &) = delete;
  BucketUse &operator=(const BucketUse &) = delete;
  static bool allow(const void *params, Pos);
  void finish(bool success);
private:
  ServerPlayerGameMode &mode;
  int slot;
  const ItemStack &held;
  const void *params;
  BucketUse *previous;
  std::optional<Action> action;
  std::optional<PhysicsCommit> commit;
};
} // namespace plugin
} // namespace tuff
