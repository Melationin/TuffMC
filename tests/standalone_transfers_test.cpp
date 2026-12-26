#include "tuff/simulation/containers/inventory_transfers.hpp"

#include <cassert>
#include <unordered_map>
#include <vector>

using namespace tuff;
using namespace tuff::sim;

namespace {
struct Storage {
  ContainerInventory inv;
  Pos pos;
  BlockState state;
  bool removed = false;
  int transferCooldown = 0;
  std::int64_t tickedGameTime = 0;
  Direction hopperFacing = Direction::Down;
};

struct Host {
  std::unordered_map<Pos, std::shared_ptr<Storage>, PosHash> cells;
  std::vector<Pos> changes;
  std::optional<Pos> removeOnChange;
  bool isLoaded(Pos p) const { return cells.contains(p); }
  Storage *containerAt(Pos p) const {
    return isLoaded(p) ? cells.at(p).get() : nullptr;
  }
  std::shared_ptr<Storage> containerSharedAt(Pos p) const {
    return isLoaded(p) ? cells.at(p) : nullptr;
  }
  void setContainerChanged(Pos p) {
    changes.push_back(p);
    if (removeOnChange) {
      cells.erase(*removeOnChange);
      removeOnChange.reset();
    }
  }
  BlockState getBlock(Pos p) const {
    return isLoaded(p) ? cells.at(p)->state : Blocks::AIR.defaultState();
  }
  Storage &put(Pos p, BlockState s) {
    auto inv = ContainerInventory(containerKindFromBlockState(s));
    cells[p] = std::make_shared<Storage>(Storage{std::move(inv), p, s});
    return *cells.at(p);
  }
};

using Transfers = InventoryTransferTraits<Host, Storage>;
using Status = HopperTickStatus;
const Pos center{0, 1, 0};
const Pos below{0, 0, 0};
const Pos above{0, 2, 0};

void testHopperChain() {
  Host host;
  const auto state = Blocks::HOPPER.defaultState().with("facing", "down");
  auto &self = host.put(center, state);
  auto &out = host.put(below, state);
  auto &input = host.put(above, Blocks::FURNACE.defaultState());
  self.inv.setItem(0, ItemStack(Items::STONE, 2));
  input.inv.setItem(0, ItemStack(Items::IRON_ORE, 1));
  input.inv.setItem(1, ItemStack(Items::BUCKET, 1));
  input.inv.setItem(2, ItemStack(Items::IRON_INGOT, 1));
  out.tickedGameTime = 12;
  assert(tickInventoryHopper(host, state.with("enabled", "false"), self, 11) ==
         Status::NoOp);
  assert(host.changes.empty() && self.tickedGameTime == 11);
  assert(tickInventoryHopper(host, state, self, 12) == Status::Moved);
  assert(out.transferCooldown == 7 && self.transferCooldown == 8);
  assert(out.inv.getItem(0).count == 1 && self.inv.getItem(0).count == 1);
  assert(self.inv.getItem(1).is(Items::IRON_INGOT));
  assert(input.inv.getItem(2).empty() && input.inv.getItem(1).is(Items::BUCKET));
  assert(host.changes.front() == below && host.changes.back() == center);
  host.changes.clear();
  for (int now = 13; now < 20; ++now)
    assert(tickInventoryHopper(host, state, self, now) == Status::OnCooldown);
  assert(host.changes.empty());
  assert(tickInventoryHopper(host, state, self, 20) == Status::Moved);
  assert(self.inv.getItem(0).is(Items::BUCKET));
  assert(input.inv.getItem(0).count == 1 && out.inv.getItem(0).count == 2);
  out.inv.setItem(0, {});
  out.transferCooldown = 13;
  assert(tickInventoryHopper(host, state, self, 21) == Status::OnCooldown);
  self.transferCooldown = 0;
  assert(tickInventoryHopper(host, state, self, 22) == Status::Moved);
  assert(out.transferCooldown == 13 && out.inv.getItem(0).is(Items::BUCKET));
  out.inv.setItem(0, {});
  out.transferCooldown = 0;
  self.transferCooldown = 0;
  assert(tickInventoryHopper(host, state, self, 23) == Status::Moved);
  assert(out.transferCooldown == 8 && self.inv.isEmpty());
}

void testCompoundAndRollback() {
  Host host;
  auto &self = host.put(center, Blocks::HOPPER.defaultState());
  const auto right = Blocks::CHEST.defaultState().with("type", "right");
  const Pos other = chestConnectedPos(above, right);
  auto &first = host.put(above, right);
  auto &second = host.put(other, right.with("type", "left"));
  second.inv.setItem(0, ItemStack(Items::STONE, 2));
  auto pair = Transfers::resolveView(host, other);
  assert(pair.first.get() == &first && pair.second.get() == &second);
  assert((pullFromInventoryT<Host, Transfers>(host, self, pair)));
  assert(second.inv.getItem(0).count == 1 && self.inv.getItem(0).count == 1);
  // Temporary removal on the left, insertion, then both halves in view order.
  assert((host.changes == std::vector<Pos>{other, center, above, other, center}));
  host.changes.clear();
  auto &brew = host.put(below, Blocks::BREWING_STAND.defaultState());
  auto dest = Transfers::resolveView(host, below);
  // Stone is a valid ingredient for Infestation. Dirt must roll back.
  assert((pushToInventoryT<Host, Transfers>(host, center, self, dest, Direction::Up)));
  assert(self.inv.isEmpty() && brew.inv.getItem(3).is(Items::STONE));
  brew.inv.setItem(3, {});
  self.inv.setItem(0, ItemStack(Items::DIRT, 1));
  host.changes.clear();
  assert((!pushToInventoryT<Host, Transfers>(host, center, self, dest, Direction::Up)));
  assert(self.inv.getItem(0).is(Items::DIRT) && self.inv.getItem(0).count == 1);
  assert(brew.inv.isEmpty() && host.changes.empty());
  for (int slot = 0; slot < self.inv.size(); ++slot)
    self.inv.setItem(slot, ItemStack(Items::DIRT, 64));
  assert((!pullFromInventoryT<Host, Transfers>(host, self, pair)));
  assert(second.inv.getItem(0).count == 1);
  assert((host.changes == std::vector<Pos>{other, other}));
  host.changes.clear();
  second.inv.setItem(0, ItemStack(Items::STONE, 2));
  assert((!pullFromInventoryT<Host, Transfers>(host, self, pair)));
  assert(second.inv.getItem(0).count == 2);
  assert((host.changes == std::vector<Pos>{other}));
  first.removed = true;
  assert(!Transfers::resolveView(host, other).second);
}

void testSparsePullAndPartialInsertion() {
  Host host;
  auto &self = host.put(center, Blocks::HOPPER.defaultState());
  auto &barrel = host.put(above, Blocks::BARREL.defaultState());
  barrel.inv.setItem(26, ItemStack(Items::STONE, 2));
  auto src = Transfers::resolveView(host, above);
  for (int slot = 0; slot < self.inv.size(); ++slot)
    self.inv.setItem(slot, ItemStack(Items::DIRT, 32));

  // The only non-empty source slot is last. A rejected pull restores it.
  assert((!pullFromInventoryT<Host, Transfers>(host, self, src)));
  assert(barrel.inv.getItem(26).count == 2 && host.changes.empty());
  self.inv.setItem(4, {});
  assert((pullFromInventoryT<Host, Transfers>(host, self, src)));
  assert(barrel.inv.getItem(26).count == 1);
  assert(self.inv.getItem(4).is(Items::STONE) && self.inv.getItem(4).count == 1);

  // Merge twice, skipping incompatible slots, and return only the excess.
  self.inv.setItem(1, ItemStack(Items::STONE, 63));
  self.inv.setItem(4, ItemStack(Items::STONE, 62));
  auto dest = Transfers::resolveView(host, center);
  host.changes.clear();
  auto left = addItemToResolvedT<Host, Transfers>(
      host, nullptr, dest, ItemStack(Items::STONE, 5), Direction::Up);
  assert(left.is(Items::STONE) && left.count == 2);
  assert(self.inv.getItem(1).count == 64 && self.inv.getItem(4).count == 64);
  assert(self.inv.getItem(2).is(Items::DIRT) && self.inv.getItem(2).count == 32);
  assert((host.changes == std::vector<Pos>{center, center}));
}

void testReentrantRemoval() {
  Host host;
  const auto state = Blocks::HOPPER.defaultState().with("facing", "down");
  auto &self = host.put(center, state);
  auto &out = host.put(below, Blocks::BARREL.defaultState());
  auto &in = host.put(above, Blocks::BARREL.defaultState());
  self.inv.setItem(0, ItemStack(Items::STONE, 1));
  in.inv.setItem(0, ItemStack(Items::DIRT, 1));
  host.removeOnChange = center;
  assert(tickInventoryHopper(host, state, self, 1) == Status::NoOp);
  assert(!host.containerAt(center) && out.inv.getItem(0).count == 1);
  assert(in.inv.getItem(0).count == 1 && host.changes.size() == 1);

  // An insertion notification can remove the receiving hopper while pulling.
  // The committed source change still needs notification, and no later slot
  // may be consumed once the receiver has gone away.
  auto &receiver = host.put(center, state);
  in.inv.setItem(1, ItemStack(Items::STONE, 3));
  host.changes.clear();
  host.removeOnChange = center;
  assert(tickInventoryHopper(host, state, receiver, 2) == Status::NoOp);
  assert(!host.containerAt(center) && in.inv.getItem(0).empty());
  assert(in.inv.getItem(1).count == 3);
  assert((host.changes == std::vector<Pos>{center, above}));
}
} // namespace

int main() {
  testHopperChain();
  testCompoundAndRollback();
  testSparsePullAndPartialInsertion();
  testReentrantRemoval();
}
