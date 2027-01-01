#include "interaction.hpp"
#include "tuff/world/entity/player_game_mode.hpp"
#include "tuff/world/block/entity/block_entity.hpp"

namespace tuff::plugin {
namespace {
thread_local Prediction *packet = nullptr;
thread_local BucketUse *bucket = nullptr;

void describe(Action &a, Pos p, int slot, const ItemStack &held, unsigned flags,
              std::string_view id) {
  a.pos = p;
  a.text = id;
  a.value = held.count;
  a.flags = flags | (slot == 40 ? OffHand : 0u);
}
} // namespace

Prediction::Prediction(ServerPlayerGameMode &m) : mode(m), previous(packet) {
  packet = this;
}
Prediction::~Prediction() { packet = previous; }
void Prediction::deny(ServerPlayerGameMode &mode) {
  if (packet && &packet->mode == &mode)
    packet->denied = true;
}

bool allowUse(Action &a, ServerPlayerGameMode &mode, Pos p, int slot,
              const ItemStack &held, unsigned flags) {
  if (!a)
    return true;
  describe(a, p, slot, held, flags, held.id());
  const auto old = (flags & AirUse) ? std::optional<BlockState>{}
                                    : std::optional{mode.world().getBlock(p)};
  if (old)
    a.data = old->name();
  if (!a.allow()) {
    Prediction::deny(mode);
    return false;
  }
  if (mode.slot(slot) != held || (old && mode.world().getBlock(p) != *old)) {
    Prediction::deny(mode);
    a.finish(false);
    return false;
  }
  return true;
}

void repairUseOn(ServerPlayerGameMode &mode, Pos clicked, Pos target, Direction facing,
                 const BlockState &old, const ItemStack &held) {
  if (!mode.refresh)
    return;
  // An early interaction veto precedes placement validation. Repair the
  // predicted companion without running getStateForPlacement or callbacks.
  if (old.block().isDoor())
    mode.refresh(clicked.relative(old.getView("half") == "upper" ? Direction::Down
                                                                  : Direction::Up));
  const auto *block = held.item() ? held.item()->primaryBlock() : nullptr;
  if (!block)
    return;
  if (block->isBed())
    mode.refresh(target.relative(facing));
  else if (block->isDoor() || block->defaultState().getView("half") == "lower")
    mode.refresh(target.relative(Direction::Up));
}

Placement::Placement(ServerPlayerGameMode &mode)
    : first(mode.world(), mode.playerEntity(), TP_PLACE) {}

bool Placement::allow(ServerPlayerGameMode &mode, Pos p, const BlockState &state,
                      int slot, const ItemStack &held, unsigned flags) {
  if (!first)
    return true;
  auto &world = mode.world();
  // Match the state passed to setPlacedBy, including item component facing.
  const auto final = applyBlockStateComponent(state, held);
  std::optional<Pos> other;
  if (final.block().isBed())
    other = p.relative(directionFromString(final.getView("facing", "north")));
  else if (final.block().isDoor() || state.block().defaultState().getView("half") == "lower")
    other = p.relative(Direction::Up);
  const auto old = world.getBlock(p);
  const auto oldOther = other ? world.getBlock(*other) : old;
  auto reject = [&] {
    Prediction::deny(mode);
    if (other && mode.refresh)
      mode.refresh(*other);
    return false;
  };
  describe(first, p, slot, held, flags | (other ? MultiCell : 0u), state.name());
  first.data = old.name();
  if (!first.allow())
    return reject();
  if (other) {
    second.emplace(world, mode.playerEntity(), TP_PLACE);
    describe(*second, *other, slot, held, flags | MultiCell | SecondCell, state.name());
    second->data = oldOther.name();
    if (!second->allow()) {
      first.finish(false);
      return reject();
    }
  }
  if (mode.slot(slot) != held || world.getBlock(p) != old ||
      (other && world.getBlock(*other) != oldOther)) {
    finish(false);
    return reject();
  }
  return true;
}

void Placement::finish(bool success) {
  if (second)
    second->finish(success);
  first.finish(success);
}

BucketUse::BucketUse(ServerPlayerGameMode &m, int s, const ItemStack &h, const void *key)
    : mode(m), slot(s), held(h), params(key), previous(bucket) {
  bucket = this;
}
BucketUse::~BucketUse() { bucket = previous; }

bool BucketUse::allow(const void *key, Pos p) {
  if (!bucket || bucket->params != key)
    return true;
  auto &use = *bucket;
  auto &mode = use.mode;
  auto &a = use.action.emplace(mode.world(), mode.playerEntity(), TP_BUCKET);
  if (!a || allowUse(a, mode, p, use.slot, use.held,
                     use.held.is(Items::BUCKET) ? BucketFill : 0u)) {
    use.commit.emplace(mode.world());
    return true;
  }
  use.action.reset();
  if (mode.refresh)
    mode.refresh(p);
  return false;
}

void BucketUse::finish(bool success) {
  commit.reset();
  if (action)
    action->finish(success);
}
} // namespace tuff::plugin
