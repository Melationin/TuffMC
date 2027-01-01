#include "tuff/world/entity/entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/density_function.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace tuff;
using namespace tuff::terrain;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

std::vector<entity_codec::ItemEntityData>
itemsOf(const entity_codec::DecodedEntityChunk &decoded) {
  std::vector<entity_codec::ItemEntityData> result;
  for (const auto &record : decoded.records)
    if (const auto *item =
            std::get_if<entity_codec::ItemEntityData>(&record.payload))
      result.push_back(*item);
  return result;
}
std::vector<entity_codec::TntEntityData>
tntsOf(const entity_codec::DecodedEntityChunk &decoded) {
  std::vector<entity_codec::TntEntityData> result;
  for (const auto &record : decoded.records)
    if (const auto *tnt =
            std::get_if<entity_codec::TntEntityData>(&record.payload))
      result.push_back(*tnt);
  return result;
}

void add(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}

nbt::Tag number(std::uint8_t type, std::int64_t value) {
  return nbt::Tag::makeIntKind(type, value);
}

nbt::Tag string(std::string value) {
  return nbt::Tag::makeString(value);
}

nbt::Tag list(std::uint8_t type, std::vector<nbt::Tag> values) {
  return nbt::Tag::makeList(type, std::move(values));
}

std::vector<std::int64_t> packedCells(
    const std::vector<std::uint16_t> &cells, unsigned bits) {
  const std::size_t perLong = 64 / bits;
  std::vector<std::int64_t> result((cells.size() + perLong - 1) / perLong, 0);
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1;
  for (std::size_t i = 0; i < cells.size(); ++i) {
    auto &word = result[i / perLong];
    const std::size_t offset = (i % perLong) * bits;
    word = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(word) & ~(mask << offset)) |
        (static_cast<std::uint64_t>(cells[i]) << offset));
  }
  return result;
}

std::vector<std::uint8_t>
makeMultiPaletteChunkNbt(const ChunkTicketPos &position) {
  nbt::RootTag root;
  root.name = "Level";
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "xPos", number(3, position.x));
  add(root.value, "zPos", number(3, position.z));
  add(root.value, "Status", string("minecraft:full"));

  nbt::Tag stone = nbt::Tag::makeCompound();
  add(stone, "Name", string("minecraft:stone"));
  nbt::Tag glass = nbt::Tag::makeCompound();
  add(glass, "Name", string("minecraft:glass"));
  nbt::Tag states = nbt::Tag::makeCompound();
  add(states, "palette",
      list(10, {std::move(stone), std::move(glass)}));
  std::vector<std::uint16_t> cells(4096, 0);
  cells[0] = 1;
  cells[17] = 1;
  nbt::Tag data = nbt::Tag::makeLongArray(packedCells(cells, 4));
  add(states, "data", std::move(data));
  nbt::Tag section = nbt::Tag::makeCompound();
  add(section, "Y", number(1, 0));
  add(section, "block_states", std::move(states));
  add(root.value, "sections", list(10, {std::move(section)}));
  return nbt::writeRoot(root);
}

enum class DynamicKind { None, BlockEntity, Entity, BlockTick };

std::vector<std::uint8_t>
makeChunkNbt(const ChunkTicketPos &position,
             DynamicKind dynamic = DynamicKind::None, int sectionY = 0);

nbt::Tag savedTickTag(std::string id, Pos pos, int delay, int priority) {
  nbt::Tag tick = nbt::Tag::makeCompound();
  add(tick, "i", string(std::move(id)));
  add(tick, "x", number(3, pos.x));
  add(tick, "y", number(3, pos.y));
  add(tick, "z", number(3, pos.z));
  add(tick, "t", number(3, delay));
  add(tick, "p", number(3, priority));
  return tick;
}

std::vector<std::uint8_t> makeSavedTickChunkNbt(
    const ChunkTicketPos &position) {
  nbt::RootTag root = nbt::parseRoot(makeChunkNbt(position));
  const int x = position.x * 16;
  const int z = position.z * 16;
  add(root.value, "block_ticks",
      list(10, {
                savedTickTag("minecraft:stone", {x, 0, z}, 5, 1),
                savedTickTag("minecraft:stone", {x, 0, z}, 5, 1),
                savedTickTag("minecraft:stone", {x + 1, 0, z}, 5, 1),
            }));
  add(root.value, "fluid_ticks",
      list(10, {
                savedTickTag("minecraft:water", {x + 2, 0, z}, 7, -1),
            }));
  return nbt::writeRoot(root);
}

std::vector<std::uint8_t>
makeChunkNbt(const ChunkTicketPos &position, DynamicKind dynamic,
             int sectionY) {
  nbt::RootTag root;
  root.name = "Level";
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "xPos", number(3, position.x));
  add(root.value, "zPos", number(3, position.z));
  add(root.value, "Status", string("minecraft:full"));
  add(root.value, "isLightOn", number(1, 1));

  nbt::Tag stone = nbt::Tag::makeCompound();
  add(stone, "Name", string("minecraft:stone"));
  nbt::Tag states = nbt::Tag::makeCompound();
  add(states, "palette", list(10, {std::move(stone)}));
  nbt::Tag section = nbt::Tag::makeCompound();
  add(section, "Y", number(1, sectionY));
  add(section, "block_states", std::move(states));
  add(root.value, "sections", list(10, {std::move(section)}));

  nbt::Tag unknown = nbt::Tag::makeCompound();
  add(unknown, "preserved", number(4, 0x123456789abcdefLL));
  add(root.value, "world_cycle_extension", std::move(unknown));

  if (dynamic == DynamicKind::BlockEntity) {
    nbt::Tag entity = nbt::Tag::makeCompound();
    add(entity, "id", string("minecraft:chest"));
    add(entity, "x", number(3, position.x * 16));
    add(root.value, "block_entities", list(10, {std::move(entity)}));
  } else if (dynamic == DynamicKind::Entity) {
    nbt::Tag entity = nbt::Tag::makeCompound();
    add(entity, "id", string("minecraft:item"));
    add(entity, "x", number(3, position.x * 16));
    add(root.value, "entities", list(10, {std::move(entity)}));
  } else if (dynamic == DynamicKind::BlockTick) {
    nbt::Tag tick = nbt::Tag::makeCompound();
    add(tick, "i", string("minecraft:stone"));
    add(tick, "x", number(3, position.x * 16));
    add(tick, "y", number(3, 0));
    add(tick, "z", number(3, position.z * 16));
    add(tick, "t", number(3, 1));
    add(tick, "p", number(3, 0));
    add(root.value, "block_ticks", list(10, {std::move(tick)}));
  }
  return nbt::writeRoot(root);
}

std::vector<std::uint8_t> makeFallingChunkNbt(const ChunkTicketPos &position) {
  nbt::RootTag root;
  root.name = "Level";
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "xPos", number(3, position.x));
  add(root.value, "zPos", number(3, position.z));
  add(root.value, "Status", string("minecraft:full"));
  add(root.value, "isLightOn", number(1, 1));
  nbt::Tag air = nbt::Tag::makeCompound();
  add(air, "Name", string("minecraft:air"));
  nbt::Tag stone = nbt::Tag::makeCompound();
  add(stone, "Name", string("minecraft:stone"));
  nbt::Tag states = nbt::Tag::makeCompound();
  add(states, "palette", list(10, {std::move(air), std::move(stone)}));
  std::vector<std::uint16_t> cells(4096, 0);
  for (std::size_t i = 0; i < 256; ++i)
    cells[i] = 1;
  nbt::Tag data = nbt::Tag::makeLongArray(packedCells(cells, 4));
  add(states, "data", std::move(data));
  nbt::Tag section = nbt::Tag::makeCompound();
  add(section, "Y", number(1, 0));
  add(section, "block_states", std::move(states));
  add(root.value, "sections", list(10, {std::move(section)}));
  return nbt::writeRoot(root);
}

EntityChunkDataResult knownEmptyEntityData(const ChunkTicketPos &) {
  return {EntityChunkDataResult::Status::Empty, {}};
}

struct FakeStore final : RawChunkStore {
  StoreReadResult readChunk(const ChunkTicketPos &position) override {
    std::unique_lock lock(mutex);
    ++readCalls;
    ++active;
    maxActive = std::max(maxActive, active);
    while (blockReads) {
      changed.notify_all();
      if (changed.wait_for(lock, std::chrono::seconds(5),
                           [this] { return !blockReads; }))
        break;
      --active;
      return {StoreReadStatus::Io, {}, "blocked read timed out"};
    }
    StoreReadResult result;
    auto found = payloads.find(position);
    if (found == payloads.end()) {
      result.status = StoreReadStatus::Missing;
      result.detail = "not found";
    } else {
      result.status = StoreReadStatus::Found;
      result.nbt = found->second;
    }
    --active;
    changed.notify_all();
    return result;
  }

  StoreWriteResult writeChunk(const ChunkTicketPos &position,
                              std::span<const std::uint8_t> bytes,
                              int) override {
    std::unique_lock lock(mutex);
    ++writeCalls;
    ++active;
    maxActive = std::max(maxActive, active);
    writePayloads.emplace_back(bytes.begin(), bytes.end());
    while (blockWrites) {
      changed.notify_all();
      if (changed.wait_for(lock, std::chrono::seconds(5),
                           [this] { return !blockWrites; }))
        break;
      --active;
      return {false, false, "blocked write timed out"};
    }
    StoreWriteResult result;
    if (failWrites != 0) {
      --failWrites;
      result.wrote = false;
      result.detail = "injected save failure";
    } else {
      payloads[position].assign(bytes.begin(), bytes.end());
      ++successfulWrites;
      result.wrote = true;
    }
    --active;
    changed.notify_all();
    return result;
  }

  void setPayload(const ChunkTicketPos &position,
                  std::vector<std::uint8_t> bytes) {
    std::lock_guard lock(mutex);
    payloads[position] = std::move(bytes);
  }

  void erasePayload(const ChunkTicketPos &position) {
    std::lock_guard lock(mutex);
    payloads.erase(position);
  }

  void setBlockReads(bool value) {
    std::lock_guard lock(mutex);
    blockReads = value;
    changed.notify_all();
  }

  void setBlockWrites(bool value) {
    std::lock_guard lock(mutex);
    blockWrites = value;
    changed.notify_all();
  }

  void failNextWrites(int count) {
    std::lock_guard lock(mutex);
    failWrites = count;
  }

  void releaseReads() {
    std::lock_guard lock(mutex);
    blockReads = false;
    changed.notify_all();
  }

  void releaseWrites() {
    std::lock_guard lock(mutex);
    blockWrites = false;
    changed.notify_all();
  }

  void waitForRead(int count) {
    std::unique_lock lock(mutex);
    require(changed.wait_for(lock, std::chrono::seconds(5), [&] {
              return readCalls >= count;
            }),
            "timed out waiting for managed read");
  }

  void waitForWrite(int count) {
    std::unique_lock lock(mutex);
    // 并行 ctest（-j24）下，同步生成光照的其他测试会占满 CPU；这里等待的是正确性，
    // 不是延迟，因此给 I/O worker 留出足够的调度余量（standalone 仍 <1s）。
    require(changed.wait_for(lock, std::chrono::seconds(30), [&] {
              return writeCalls >= count;
            }),
            "timed out waiting for managed write");
  }

  std::vector<std::vector<std::uint8_t>> writes() const {
    std::lock_guard lock(mutex);
    return writePayloads;
  }

  std::optional<std::vector<std::uint8_t>>
  latestPayload(const ChunkTicketPos &position) const {
    std::lock_guard lock(mutex);
    const auto found = payloads.find(position);
    if (found == payloads.end())
      return std::nullopt;
    return found->second;
  }

  int successes() const {
    std::lock_guard lock(mutex);
    return successfulWrites;
  }

  int writeCallCount() const {
    std::lock_guard lock(mutex);
    return writeCalls;
  }

  int maximumActive() const {
    std::lock_guard lock(mutex);
    return maxActive;
  }

  mutable std::mutex mutex;
  std::condition_variable changed;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> payloads;
  std::vector<std::vector<std::uint8_t>> writePayloads;
  bool blockReads = false;
  bool blockWrites = false;
  int failWrites = 0;
  int successfulWrites = 0;
  int readCalls = 0;
  int writeCalls = 0;
  int active = 0;
  int maxActive = 0;
};

class FakeEntityStore final : public RawEntityStore {
public:
  StoreReadResult readEntities(const ChunkTicketPos &position) override {
    std::lock_guard lock(mutex_);
    const auto found = payloads_.find(position);
    if (found == payloads_.end())
      return {StoreReadStatus::Missing, {}, "missing entity slot"};
    return {StoreReadStatus::Found, found->second, {}};
  }

  StoreWriteResult writeEntities(
      const ChunkTicketPos &position, std::span<const std::uint8_t> bytes,
      int) override {
    std::unique_lock lock(mutex_);
    while (blockWrites_) {
      changed_.notify_all();
      if (changed_.wait_for(lock, std::chrono::seconds(5),
                            [this] { return !blockWrites_; }))
        break;
      return {false, false, "blocked entity write timed out"};
    }
    ++writeCalls_;
    writePositions_.push_back(position);
    auto positionFailure = positionalFailWrites_.find(position);
    if (positionFailure != positionalFailWrites_.end() &&
        positionFailure->second != 0) {
      --positionFailure->second;
      ++activePositionalFailures_[position];
      return {false, false, "injected positional entity save failure"};
    }
    if (failWrites_ != 0) {
      --failWrites_;
      return {false, false, "injected entity save failure"};
    }
    payloads_[position].assign(bytes.begin(), bytes.end());
    activePositionalFailures_.erase(position);
    ++successfulWrites_;
    writePayloads_.emplace_back(bytes.begin(), bytes.end());
    return {true, false, {}};
  }

  void setPayload(const ChunkTicketPos &position,
                  std::vector<std::uint8_t> bytes) {
    std::lock_guard lock(mutex_);
    payloads_[position] = std::move(bytes);
  }
  void failNextWrites(int count) {
    std::lock_guard lock(mutex_);
    failWrites_ = count;
  }
  void failNextWriteFor(const ChunkTicketPos &position) {
    std::lock_guard lock(mutex_);
    ++positionalFailWrites_[position];
  }
  void setBlockWrites(bool blocked) {
    std::lock_guard lock(mutex_);
    blockWrites_ = blocked;
    changed_.notify_all();
  }
  int activePositionalFailures(
      const ChunkTicketPos &position) const {
    std::lock_guard lock(mutex_);
    const auto found = activePositionalFailures_.find(position);
    return found == activePositionalFailures_.end() ? 0 : found->second;
  }
  std::vector<std::vector<std::uint8_t>> writes() const {
    std::lock_guard lock(mutex_);
    return writePayloads_;
  }
  std::vector<ChunkTicketPos> writePositions() const {
    std::lock_guard lock(mutex_);
    return writePositions_;
  }
  int writeCalls() const {
    std::lock_guard lock(mutex_);
    return writeCalls_;
  }
  int successes() const {
    std::lock_guard lock(mutex_);
    return successfulWrites_;
  }
  std::optional<std::vector<std::uint8_t>> payload(
      const ChunkTicketPos &position) const {
    std::lock_guard lock(mutex_);
    const auto found = payloads_.find(position);
    if (found == payloads_.end())
      return std::nullopt;
    return found->second;
  }

private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  bool blockWrites_ = false;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> payloads_;
  std::vector<std::vector<std::uint8_t>> writePayloads_;
  std::vector<ChunkTicketPos> writePositions_;
  std::map<ChunkTicketPos, int> positionalFailWrites_;
  std::map<ChunkTicketPos, int> activePositionalFailures_;
  int failWrites_ = 0;
  int writeCalls_ = 0;
  int successfulWrites_ = 0;
};

void seedNeighborhood(const std::shared_ptr<FakeStore> &store,
                      const ChunkTicketPos &center, int radius) {
  for (int dx = -radius; dx <= radius; ++dx) {
    for (int dz = -radius; dz <= radius; ++dz) {
      const ChunkTicketPos position{center.x + dx, center.z + dz};
      store->setPayload(position, makeChunkNbt(position));
    }
  }
}

void seedFullNeighborhood(const std::shared_ptr<FakeStore> &store,
                          const ChunkTicketPos &center) {
  seedNeighborhood(store, center, 1);
}

template <class Predicate>
bool waitManager(WorldChunkManager &manager, Predicate predicate) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  for (;;) {
    manager.pump();
    if (predicate())
      return true;
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

std::string blockNameAtPosition(World &world, Pos pos) {
  return std::string(world.getBlock(pos).name());
}

void testRestoredPersistentTicketsDriveResidency(
    const std::filesystem::path &sourceRegion,
    const std::filesystem::path &scratch) {
  const std::filesystem::path region = scratch / "restored-ticket-region";
  std::filesystem::create_directories(region);
  std::filesystem::copy_file(sourceRegion / "r.-1.-1.mca",
                             region / "r.-1.-1.mca",
                             std::filesystem::copy_options::overwrite_existing);
  const auto ticketPath = ticketDataPath(region);
  savePersistentTickets(
      ticketPath,
      std::vector<PersistentTicketRecord>{
          {-1, -1, "minecraft:forced", 31, 0}});
  const auto records = loadPersistentTickets(ticketPath);
  require(records.size() == 1 && records.front().x == -1 &&
              records.front().z == -1,
          "persistent forced record reads back before installation");
  World world(-64, 320);
  {
    WorldChunkManager manager(world, region);
    std::vector<std::pair<ChunkTicketPos, Ticket>> restore;
    for (const PersistentTicketRecord &record : records)
      restore.emplace_back(
          ChunkTicketPos{record.x, record.z},
          Ticket(record.type == ticket_types::Forced.name
                     ? ticket_types::Forced
                     : ticket_types::Portal,
                 record.level, record.ticksLeft));
    (void)manager.restorePersistentTickets(restore);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(-1, -1) &&
                     manager.ticketSources().query({-1, -1}).loadingLevel == 31;
            }),
            "restored persistent forced ticket installs FULL chunk");
    manager.setForced({-1, -1}, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(-1, -1) &&
                     manager.ticketSources().query({-1, -1}).loadingLevel == 45;
            }),
            "clearing restored forced ticket releases the chunk exactly");
    require(manager.close().complete,
            "restored-ticket manager shutdown completes");
  }
}

void testRealWorldDiskCycle(const std::filesystem::path &sourceRegion,
                            const std::filesystem::path &scratch) {
  const std::filesystem::path region = scratch / "real-world-region";
  std::filesystem::create_directories(region);
  std::filesystem::copy_file(sourceRegion / "r.-1.-1.mca",
                             region / "r.-1.-1.mca",
                             std::filesystem::copy_options::overwrite_existing);
  World world(-64, 320);
  world.enableLighting();
  int lightLoads = 0, lightUnloads = 0;
  std::vector<std::uint64_t> publishedLightEpochs;
  world.observers().lightChunkLifecycleObserver = [&](int, int, bool loaded) {
    if (loaded)
      ++lightLoads;
    else
      ++lightUnloads;
  };
  world.observers().lightPublicationObserver =
      [&](std::shared_ptr<const LightChunkSnapshot> snapshot) {
        if (snapshot->chunkX == -1 && snapshot->chunkZ == -1)
          publishedLightEpochs.push_back(snapshot->lifecycleEpoch);
      };
  const ChunkTicketPos ticket{-1, -1};
  const Pos target{-16, 0, -16};
  const std::int64_t initialTime = world.gameTime();
  {
    WorldChunkManager manager(world, region);
    manager.setForced(ticket, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(ticket);
              return status &&
                     status->state == ChunkResidencyState::Resident &&
                     world.isChunkLoaded(ticket.x, ticket.z);
            }),
            "real fixture does not reach managed Resident");
    require(blockNameAtPosition(world, target) == "minecraft:stone",
            "managed World install exposes the terrain palette");
    require(waitManager(manager, [&] {
              return !publishedLightEpochs.empty();
            }),
            "managed install publishes its first light epoch");
    const std::uint64_t firstLightEpoch = publishedLightEpochs.front();
    require(manager.setBlock(target, Blocks::GLASS.defaultState()),
            "managed World edit succeeds");
    require(world.getBlock(target).name() == "minecraft:glass",
            "managed World edit is visible before save");
    manager.setForced(ticket, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(ticket.x, ticket.z);
            }),
            "clean managed ticket release saves and actually unloads");
    require(lightLoads == 1 && lightUnloads == 1,
            "managed install/unload emits one light lifecycle edge each");
    require(world.getBlock(target).isAir(),
            "actual unload invalidates the World section read cache");
    ScheduledTick restore{{-16, 0, -16}, Blocks::STONE.defaultState().block(),
                          0};
    require(!world.restoreScheduledTick(restore),
            "managed unload removes the chunk tick container");
    DecodedChunk disk = decodeChunkAt(region, ticket.x, ticket.z);
    require(disk.status == DecodeStatus::Ok &&
                disk.root.value.get("world_cycle_extension"),
            "managed save preserves the untouched NBT template");

    manager.setForced(ticket, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(ticket.x, ticket.z) &&
                     world.getBlock(target).name() == "minecraft:glass";
            }),
            "reissued ticket reloads the saved terrain edit");
    require(waitManager(manager, [&] {
              return std::any_of(
                  publishedLightEpochs.begin(), publishedLightEpochs.end(),
                  [firstLightEpoch](std::uint64_t epoch) {
                    return epoch > firstLightEpoch;
                  });
            }),
            "managed reload uses a newer monotonic light lifecycle epoch");
    manager.setForced(ticket, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(ticket.x, ticket.z);
            }),
            "second managed release unloads");
    manager.close();
  }
  require(world.gameTime() == initialTime,
          "managed lifecycle never advances gameTime");
  world.disableLighting();
}

void testDynamicChunksAreRejected() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos blockEntity{1, 0};
  const ChunkTicketPos entity{2, 0};
  store->setPayload(blockEntity,
                    makeChunkNbt(blockEntity, DynamicKind::BlockEntity));
  store->setPayload(entity, makeChunkNbt(entity, DynamicKind::Entity));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(blockEntity, true);
    manager.setForced(entity, true);
    require(waitManager(manager, [&] {
              auto a = manager.lifecycleStatus(blockEntity);
              auto b = manager.lifecycleStatus(entity);
              return a && b &&
                     a->state == ChunkResidencyState::Failed &&
                     b->state == ChunkResidencyState::Failed;
            }),
            "block-entity chunks and malformed entity tags are explicitly "
            "rejected");
    require(!world.isChunkLoaded(blockEntity.x, blockEntity.z) &&
                !world.isChunkLoaded(entity.x, entity.z),
            "rejected dynamic chunks never create World air chunks");
    // S-3 起 `loaded.entities` 不再是「一律拒绝」：带完整 UUID/Pos 的生成期标签会在
    // 主线程物化（G-05），而这里夹具里的 entity 标签只有 id/x，缺少 UUID/Pos，
    // 因此仍然被**显式**拒绝，只是诊断信息换成了结构校验原因。
    // BE-2 起合法 block_entities 不再被拒绝，而畸形（缺少 y/z）的 block_entities
    // 在解码阶段即被拒绝为 ChunkLoadFailure::Corrupt。
    const auto a = manager.lifecycleStatus(blockEntity);
    require(a && a->state == ChunkResidencyState::Failed &&
                a->failure == ChunkLoadFailure::Corrupt &&
                a->detail.find("block entity") != std::string::npos &&
                manager.managedStatus(entity)->error.find("entity") !=
                    std::string::npos,
            "malformed block_entities and entity tags are explicitly rejected");
    manager.setForced(blockEntity, false);
    manager.setForced(entity, false);
    require(waitManager(manager, [&] {
              return !manager.managedStatus(blockEntity) &&
                     !manager.managedStatus(entity);
            }),
            "nonresident rejected coordinates release historical diagnostics");
    require(manager.lifecycleCoordinateCountForTest() == 0,
            "rejected nonresident coordinates retain no lifecycle token");
    manager.close();
  }
}

void testManagedPaletteInstall() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{7, 0};
  store->setPayload(position, makeMultiPaletteChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "multi-palette managed fixture reaches Resident");
    const Pos glassPos{16 * 7, 0, 0};
    const Pos stonePos{16 * 7, 1, 1};
    require(world.getBlock(glassPos).name() == "minecraft:glass" &&
                world.getBlock(stonePos).name() == "minecraft:stone",
            "managed install expands the palette into World section storage");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "multi-palette managed chunk cleanly unloads");
    manager.close();
  }
}

void testStaleManagedLoad() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{4, 0};
  store->setPayload(position, makeChunkNbt(position));
  store->setBlockReads(true);
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    store->waitForRead(1);
    manager.setForced(position, false);
    manager.setForced(position, true);
    store->releaseReads();
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident &&
                     world.isChunkLoaded(position.x, position.z);
            }),
            "reissued managed ticket installs only the new read generation");
    require(manager.lifecycleStatus(position)->epoch >= 3,
            "stale managed read is separated by epoch");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "stale-load test cleanup unloads");
    manager.close();
  }
}

void testSaveDuringEditAndFailure() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{5, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    AutosaveLimits immediate;
    immediate.cooldown = std::chrono::milliseconds(0);
    immediate.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(immediate);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "managed save fixture reaches Resident");
    const Pos first{16 * 5, 0, 0};
    const Pos second{16 * 5 + 1, 0, 0};
    require(manager.setBlock(first, Blocks::AIR.defaultState()),
            "first managed edit succeeds");
    store->setBlockWrites(true);
    manager.setForced(position, false);
    store->waitForWrite(1);
    manager.rawSetBlock(second, Blocks::GLASS.defaultState());
    require(world.getBlock(second).name() == "minecraft:glass",
            "rawSetBlock edit lands while save v1 is blocked");
    store->releaseWrites();
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z) &&
                     store->successes() >= 2;
            }),
            "new dirty edit is saved before managed unload");
    auto writes = store->writes();
    DecodedChunk latest = decodeChunkNbt(writes.back());
    const auto &states = *latest.sections[0].blockStates;
    require(states.palette[states.cell(0)].name == "minecraft:air" &&
                states.palette[states.cell(1)].name == "minecraft:glass",
            "both save generations are present in the final disk payload");
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.getBlock(first).isAir() &&
                     world.getBlock(second).name() == "minecraft:glass";
            }),
            "reload restores edits made during an in-flight save");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "save-during-edit cleanup unloads");
    manager.close();
  }

  store = std::make_shared<FakeStore>();
  store->setPayload(position, makeChunkNbt(position));
  store->failNextWrites(1);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "save-failure fixture reaches Resident");
    const Pos target{16 * 5, 0, 0};
    require(manager.setBlock(target, Blocks::AIR.defaultState()),
            "save-failure edit succeeds");
    require(world.scheduleTick(
                ScheduledTick{{target.x + 2, 0, target.z},
                              Blocks::STONE.defaultState().block(),
                              world.gameTime() + 9, 0, 50}),
            "save-failure tick change succeeds");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status && status->state == ChunkResidencyState::Resident &&
                     status->failure == ChunkLoadFailure::Io &&
                     world.isChunkLoaded(position.x, position.z);
            }),
            "save failure leaves the World chunk resident and dirty");
    require(manager.retrySave(position), "explicit managed retry is accepted");
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z) &&
                     store->successes() == 1;
            }),
            "retry persists dirty terrain before managed unload");
    DecodedChunk retrySaved = decodeChunkNbt(store->writes().back());
    require(retrySaved.blockTicks.size() == 1 &&
                retrySaved.blockTicks[0].delay == 9,
            "failed tick save retains and retries the pending tick list");
    manager.close();
  }
}

void testHeldDirtyAutosaveIsBudgetedAndIdleDoesNotScan() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{15, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 4;
    limits.maxSubmissions = 1;
    limits.maxInFlightSaves = 1;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::seconds(10);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "held autosave fixture reaches Resident");
    require(manager.setBlock({15 * 16, 0, 0},
                             Blocks::AIR.defaultState()),
            "held autosave edit succeeds");
    manager.pump();
    require(store->writeCallCount() == 0,
            "socket-facing pump does not spend the held autosave budget");
    store->setBlockWrites(true);
    const auto beforeTick = std::chrono::steady_clock::now();
    manager.serverTick(true, true);
    const auto elapsed = std::chrono::steady_clock::now() - beforeTick;
    require(elapsed < std::chrono::seconds(1),
            "autosave submission never waits for the blocked I/O worker");
    const AutosaveStats submitted = manager.lastAutosaveStats();
    std::cout << "autosave held checks=" << submitted.candidateChecks
              << " submissions=" << submitted.submissions
              << " inflight=" << submitted.inFlight << std::endl;
    require(submitted.submissions == 1 && submitted.inFlight == 1 &&
                world.isChunkLoaded(position.x, position.z),
            "one held dirty chunk is submitted within the per-tick budget");
    store->waitForWrite(1);
    manager.pump();
    require(world.isChunkLoaded(position.x, position.z),
            "in-flight held autosave keeps the chunk resident");
    store->releaseWrites();
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && status->state == ChunkResidencyState::Resident &&
                     status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "held dirty autosave completes naturally");
    const int writesAfterSave = store->writeCallCount();
    for (int i = 0; i < 4; ++i)
      manager.serverTick(true, true);
    std::cout << "autosave idle checks="
              << manager.lastAutosaveStats().candidateChecks
              << " writes=" << store->writeCallCount() << std::endl;
    require(manager.lastAutosaveStats().candidateChecks == 0 &&
                store->writeCallCount() == writesAfterSave,
            "idle server ticks do not scan resident chunks or resave");

    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "held autosave fixture unloads cleanly");
    require(manager.close().complete,
            "held autosave shutdown completes");
  }
}

void testAutosaveBudgetAndLocalDynamicBlockers() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos firstEntityChunk{20, 0};
  const ChunkTicketPos secondEntityChunk{21, 0};
  const ChunkTicketPos freeChunk{22, 0};
  seedNeighborhood(store, firstEntityChunk, 2);
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 8;
    limits.maxSubmissions = 1;
    limits.maxInFlightSaves = 1;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    for (const ChunkTicketPos &position :
         {firstEntityChunk, secondEntityChunk, freeChunk})
      manager.setForced(position, true);
    require(waitManager(manager, [&] {
              for (const ChunkTicketPos &position :
                   {firstEntityChunk, secondEntityChunk, freeChunk}) {
                const auto status = manager.lifecycleStatus(position);
                if (!status ||
                    status->state != ChunkResidencyState::Resident)
                  return false;
              }
              return true;
            }),
            "local blocker fixture installs all three chunks");

    auto firstBlocker = std::make_shared<PrimedTnt>(
        world, Vec3{firstEntityChunk.x * 16 + 8.5, 0.5,
                    firstEntityChunk.z * 16 + 8.5});
    auto secondBlocker = std::make_shared<PrimedTnt>(
        world, Vec3{secondEntityChunk.x * 16 + 8.5, 0.5,
                    secondEntityChunk.z * 16 + 8.5});
    world.addEntity(firstBlocker);
    world.addEntity(secondBlocker);

    require(manager.setBlock({firstEntityChunk.x * 16, 0, 0},
                             Blocks::AIR.defaultState()) &&
                manager.setBlock({secondEntityChunk.x * 16, 0, 0},
                                 Blocks::AIR.defaultState()) &&
                manager.setBlock({freeChunk.x * 16, 0, 0},
                                 Blocks::AIR.defaultState()),
            "three chunks become independently dirty");
    manager.serverTick(true, true);
    const AutosaveStats bounded = manager.lastAutosaveStats();
    std::cout << "autosave blocked-prefix checks="
              << bounded.candidateChecks << " submissions="
              << bounded.submissions << " inflight=" << bounded.inFlight
              << std::endl;
    require(bounded.candidateChecks >= 2 && bounded.submissions == 1,
            "blocked local candidates consume bounded checks without starvation");
    require(waitManager(manager, [&] {
              return store->successes() == 1;
            }),
            "one unblocked neighbor saves while two chunks remain blocked");
    auto wrote = store->writes();
    require(!wrote.empty() &&
                decodeChunkNbt(wrote.back()).chunkX == freeChunk.x,
            "the saved chunk is the unblocked neighbor");
    require(manager.lifecycleStatus(firstEntityChunk)->dirtyVersion >
                manager.lifecycleStatus(firstEntityChunk)->savedDirtyVersion &&
                manager.lifecycleStatus(secondEntityChunk)->dirtyVersion >
                    manager.lifecycleStatus(secondEntityChunk)->savedDirtyVersion,
            "piston and entity blockers remain local to their chunks");

    world.removeEntity(firstBlocker);
    world.removeEntity(secondBlocker);
    world.tick();
    limits.maxSubmissions = 4;
    limits.maxInFlightSaves = 4;
    manager.setAutosaveLimitsForTest(limits);
    for (int pass = 0; pass < 4 && store->successes() < 3; ++pass) {
      const int before = store->successes();
      manager.serverTick(true, true);
      require(waitManager(manager, [&] {
                return store->successes() > before;
              }),
              "a bounded dynamic-retry pass makes forward progress");
    }
    require(store->successes() == 3,
            "dynamic blockers save normally after they disappear");
    for (const ChunkTicketPos &position :
         {firstEntityChunk, secondEntityChunk, freeChunk})
      manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(firstEntityChunk.x, firstEntityChunk.z) &&
                     !world.isChunkLoaded(secondEntityChunk.x, secondEntityChunk.z) &&
                     !world.isChunkLoaded(freeChunk.x, freeChunk.z);
            }),
            "local blocker fixture unloads after saving");
    require(manager.close().complete,
            "local blocker shutdown completes");
  }
}

void testFailedAutosaveRetainsAndMergesNewerPatch() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{30, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 4;
    limits.maxSubmissions = 1;
    limits.maxInFlightSaves = 1;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "failed autosave fixture reaches Resident");
    const Pos first{position.x * 16, 0, 0};
    const Pos second{position.x * 16 + 1, 0, 0};
    require(manager.setBlock(first, Blocks::AIR.defaultState()),
            "autosave v1 edit succeeds");
    store->failNextWrites(1);
    store->setBlockWrites(true);
    manager.serverTick(true, true);
    store->waitForWrite(1);
    require(manager.setBlock(second, Blocks::GLASS.defaultState()),
            "autosave v2 edit lands while v1 is blocked");
    store->releaseWrites();
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && status->state == ChunkResidencyState::Resident &&
                     status->failure == ChunkLoadFailure::Io &&
                     status->dirtyVersion > status->savedDirtyVersion;
            }),
            "failed snapshot leaves the held chunk resident and dirty");
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && store->successes() == 1 &&
                     status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "retried newer snapshot reaches the disk");
    auto wrote = store->writes();
    std::cout << "autosave retry writes=" << wrote.size()
              << " successes=" << store->successes() << std::endl;
    require(wrote.size() == 2,
            "one failed and one successful write were captured");
    DecodedChunk saved = decodeChunkNbt(wrote.back());
    const auto &states = *saved.sections[0].blockStates;
    require(states.palette[states.cell(0)].name == "minecraft:air" &&
                states.palette[states.cell(1)].name == "minecraft:glass",
            "failed v1 edits are merged with v2 without depending on root mutation");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "failed autosave fixture unloads after retry");
    require(manager.close().complete,
            "failed autosave shutdown completes");
  }
}

void testRealEntityRegionRejectsInstall(
    const std::filesystem::path &sourceRegion,
    const std::filesystem::path &scratch) {
  const std::filesystem::path base = scratch / "entity-reject";
  const std::filesystem::path region = base / "region";
  const std::filesystem::path entities = base / "entities";
  std::filesystem::create_directories(region);
  std::filesystem::create_directories(entities);
  std::filesystem::copy_file(sourceRegion / "r.-1.-1.mca",
                             region / "r.-1.-1.mca",
                             std::filesystem::copy_options::overwrite_existing);
  nbt::RootTag entityRoot;
  entityRoot.name = "Entities";
  entityRoot.value = nbt::Tag::makeCompound();
  nbt::Tag entity = nbt::Tag::makeCompound();
  add(entity, "id", string("minecraft:item"));
  add(entityRoot.value, "Entities", list(10, {std::move(entity)}));
  (void)region::writeChunkNbt(entities, -1, -1,
                              nbt::writeRoot(entityRoot), 100);
  const auto malformedBefore = region::readChunkNbt(entities, -1, -1).nbt;
  const ChunkTicketPos position{-1, -1};
  World world(-64, 320);
  {
    WorldChunkManager manager(world, region);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status && status->state == ChunkResidencyState::Failed;
            }),
            "nonempty sibling entity region rejects managed installation");
    require(!world.isChunkLoaded(position.x, position.z),
            "entity-region rejection does not install empty entity data");
    auto info = manager.managedStatus(position);
    require(info &&
                ((info->error.find("entity") != std::string::npos) ||
                 (info->lifecycle.detail.find("entity") !=
                  std::string::npos)),
            "entity-region rejection reports its unsupported data");
    (void)manager.close();
    require(region::readChunkNbt(entities, -1, -1).nbt ==
                malformedBefore,
            "rejected unsupported entity data is not overwritten");
  }
}

void testRealTickDiskCycle(const std::filesystem::path &sourceRegion,
                           const std::filesystem::path &scratch) {
  const std::filesystem::path region = scratch / "real-tick-region";
  std::filesystem::create_directories(region);
  std::filesystem::copy_file(sourceRegion / "r.-1.-1.mca",
                             region / "r.-1.-1.mca",
                             std::filesystem::copy_options::overwrite_existing);
  const ChunkTicketPos position{-1, -1};
  World world(-64, 320);
  {
    WorldChunkManager manager(world, region);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "real Java tick fixture reaches World Resident");
    // Only r.-1.-1.mca is present so neighbors (0,-1)/(-1,0)/(0,0) are missing:
    // chunk is Full (not block-ticking), so saved ticks remain relative/pending
    // per 26.1 LevelChunkTicks until startTickingChunk.
    require(!manager.tickReadiness(position).blockTicking,
            "single-region real tick fixture is not block-ticking");
    require(world.snapshotChunkTicks(position.x, position.z).blockTicks.empty() &&
                world.snapshotChunkTicks(position.x, position.z).fluidTicks.empty(),
            "non-ticking chunk keeps saved ticks pending until startTickingChunk");
    const Pos edit{-13, 0, -16};
    require(manager.setBlock(edit, Blocks::GLASS.defaultState()),
            "real tick fixture terrain edit succeeds");
    ChunkShutdownResult shutdown = manager.close();
    require(shutdown.complete && shutdown.unsavedChunks.empty(),
            "held-ticket real tick chunk saves and shuts down");
    require(!world.isChunkLoaded(position.x, position.z),
            "real tick chunk actually unloads after tick save");
  }

  // Verify saved region file preserved exact relative delays without unpacking.
  {
    const DecodedChunk onDisk = decodeChunkAt(region, position.x, position.z);
    require(onDisk.status == DecodeStatus::Ok &&
                onDisk.blockTicks.size() == 3 &&
                onDisk.fluidTicks.size() == 1 &&
                onDisk.blockTicks[0].delay == 5 &&
                onDisk.fluidTicks[0].delay == 7,
            "real Java tick delays survive save/reload untouched while non-ticking");
  }

  {
    WorldChunkManager manager(world, region);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "real tick chunk reloads after save");
    require(world.getBlock({-13, 0, -16}).name() == "minecraft:glass",
            "reloaded tick chunk preserves its terrain edit");
    ChunkShutdownResult shutdown = manager.close();
    require(shutdown.complete, "reloaded tick chunk shutdown completes");
  }
}

void testCloseHeldTicketReal(const std::filesystem::path &sourceRegion,
                             const std::filesystem::path &scratch) {
  const std::filesystem::path region = scratch / "held-close-region";
  std::filesystem::create_directories(region);
  std::filesystem::copy_file(sourceRegion / "r.-1.-1.mca",
                             region / "r.-1.-1.mca",
                             std::filesystem::copy_options::overwrite_existing);
  const ChunkTicketPos position{-1, -1};
  const Pos target{-16, 0, -16};
  World world(-64, 320);
  {
    WorldChunkManager manager(world, region);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "held-ticket close fixture reaches Resident");
    require(manager.setBlock(target, Blocks::GLASS.defaultState()),
            "held-ticket edit succeeds");
    ChunkShutdownResult shutdown = manager.close();
    require(shutdown.complete && shutdown.workerStopped &&
                shutdown.unsavedChunks.empty() &&
                shutdown.savedChunks.size() == 1 &&
                shutdown.savedChunks[0] == position &&
                !world.isChunkLoaded(position.x, position.z),
            "explicit close saves held-ticket dirty data before stopping");
    require(manager.lastShutdownResult().complete,
            "explicit close exposes its shutdown result");
  }

  {
    WorldChunkManager manager(world, region);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.getBlock(target).name() == "minecraft:glass";
            }),
            "new manager reads the held-ticket shutdown edit");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "new manager unloads clean held-close fixture");
    ChunkShutdownResult shutdown = manager.close();
    require(shutdown.complete, "clean manager shutdown completes");
  }
}

void testCloseDrainsPendingSnapshot() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{8, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "close-v1 fixture reaches Resident");
    const Pos first{16 * 8, 0, 0};
    const Pos second{16 * 8 + 1, 0, 0};
    require(manager.setBlock(first, Blocks::AIR.defaultState()),
            "close-v1 first edit succeeds");
    store->setBlockWrites(true);
    manager.setForced(position, false);
    store->waitForWrite(1);
    manager.rawSetBlock(second, Blocks::GLASS.defaultState());

    auto closing = std::async(std::launch::async,
                              [&] { return manager.close(); });
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (manager.accepting() &&
           std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(!manager.accepting(), "close stops new demand immediately");
    store->releaseWrites();
    ChunkShutdownResult shutdown = closing.get();
    require(shutdown.complete && shutdown.workerStopped &&
                shutdown.unsavedChunks.empty() &&
                !world.isChunkLoaded(position.x, position.z),
            "close waits for v1 and then persists pending v2");
    require(store->successes() >= 2,
            "close issued both snapshot versions");
  }

  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    const Pos first{16 * 8, 0, 0};
    const Pos second{16 * 8 + 1, 0, 0};
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.getBlock(first).isAir() &&
                     world.getBlock(second).name() == "minecraft:glass";
            }),
            "reload after shutdown sees v1 and pending v2 edits");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "close-v1 reload cleanup unloads");
    require(manager.close().complete,
            "close-v1 cleanup shutdown completes");
  }
}

void testCloseFailureAndLateReadReports() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{9, 0};
  store->setPayload(position, makeChunkNbt(position));
  store->failNextWrites(1);
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "close-failure fixture reaches Resident");
    const Pos target{16 * 9, 0, 0};
    require(manager.setBlock(target, Blocks::AIR.defaultState()),
            "close-failure edit succeeds");
    ChunkShutdownResult shutdown = manager.close();
    require(!shutdown.complete && shutdown.workerStopped &&
                shutdown.unsavedChunks.size() == 1 &&
                shutdown.unsavedChunks[0].position == position &&
                !shutdown.unsavedChunks[0].error.empty() &&
                world.isChunkLoaded(position.x, position.z),
            "failed close reports and preserves the resident dirty chunk");
  }

  auto lateStore = std::make_shared<FakeStore>();
  const ChunkTicketPos latePosition{10, 0};
  lateStore->setPayload(latePosition, makeChunkNbt(latePosition));
  lateStore->setBlockReads(true);
  World lateWorld(-64, 320);
  {
    WorldChunkManager manager(lateWorld, lateStore, 3, 10, knownEmptyEntityData);
    manager.setForced(latePosition, true);
    lateStore->waitForRead(1);
    auto closing = std::async(std::launch::async,
                              [&] { return manager.close(); });
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (manager.accepting() &&
           std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    lateStore->releaseReads();
    ChunkShutdownResult shutdown = closing.get();
    require(shutdown.complete &&
                !lateWorld.isChunkLoaded(latePosition.x, latePosition.z),
            "late read is rejected rather than installed during close");
  }
}

void testReadinessRadiiAndMissingNeighbor() {
  const ChunkTicketPos center{-1, -1};
  auto store = std::make_shared<FakeStore>();
  seedNeighborhood(store, center, 1);
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z) &&
                     manager.tickReadiness(center).blockTicking;
            }),
            "3x3 installed ring reaches block ticking at negative coordinates");
    const ChunkTickReadiness readiness = manager.tickReadiness(center);
    require(readiness.loadingLevel <= ticket_levels::FullChunkLevel &&
                readiness.simulationLevel <= ticket_levels::BlockTickingLevel &&
                readiness.simulationLevel <= ticket_levels::EntityTickingLevel &&
                !readiness.entityTicking,
            "simulation entity level alone does not satisfy the +2 FULL ring");
    require(manager.close().complete, "3x3 readiness shutdown completes");
  }

  const ChunkTicketPos missingCenter{20, -2};
  store = std::make_shared<FakeStore>();
  seedNeighborhood(store, missingCenter, 1);
  store->erasePayload({missingCenter.x + 1, missingCenter.z + 1});
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(missingCenter, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(missingCenter.x, missingCenter.z);
            }),
            "center installs even while a FULL neighbor is missing");
    const ChunkTickReadiness readiness = manager.tickReadiness(missingCenter);
    require(!readiness.blockTicking &&
                readiness.loadingLevel <= ticket_levels::FullChunkLevel &&
                readiness.simulationLevel <= ticket_levels::BlockTickingLevel,
            "ticket levels remain sufficient but missing FULL neighbor blocks ticking");
    require(manager.close().complete, "missing-neighbor shutdown completes");
  }

  const ChunkTicketPos entityCenter{40, 2};
  store = std::make_shared<FakeStore>();
  seedNeighborhood(store, entityCenter, 2);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(entityCenter, true);
    require(waitManager(manager, [&] {
              const ChunkTickReadiness readiness =
                  manager.tickReadiness(entityCenter);
              return readiness.blockTicking && readiness.entityTicking;
            }),
            "5x5 installed FULL ring enables entity ticking readiness");
    require(manager.close().complete, "entity-radius shutdown completes");
  }
}

void testDueTicksWaitForReadinessAndResumeOrder() {
  const ChunkTicketPos center{-5, -2};
  const ChunkTicketPos missing{center.x + 1, center.z + 1};
  auto store = std::make_shared<FakeStore>();
  seedNeighborhood(store, center, 1);
  store->setPayload(center, makeSavedTickChunkNbt(center));
  store->erasePayload(missing);
  World world(-64, 320);
  world.traceUpdates = true;
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z) &&
                     !manager.tickReadiness(center).blockTicking;
            }),
            "due-tick fixture starts resident but not block-ticking");
    world.setGameTime(5);
    manager.serverTick(true, true);
    require(world.snapshotChunkTicks(center.x, center.z).blockTicks.empty() &&
                world.snapshotChunkTicks(center.x, center.z).fluidTicks.empty(),
            "saved ticks stay relative/pending while neighborhood is not ready");
    require(manager.close().complete,
            "paused due-tick shutdown saves and completes");
  }

  store->setPayload(missing, makeChunkNbt(missing));
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return manager.tickReadiness(center).blockTicking;
            }),
            "tick resumes only after the +1 FULL ring installs");
    ChunkTickSnapshot before = world.snapshotChunkTicks(center.x, center.z);
    const std::int64_t unpackTime = world.gameTime();
    require(before.blockTicks.size() == 3 &&
                before.fluidTicks.size() == 1 &&
                before.blockTicks[0].trigger == unpackTime + 5 &&
                before.fluidTicks[0].first.trigger == unpackTime + 7 &&
                before.blockTicks[0].order == -3 &&
                before.blockTicks[1].order == -2 &&
                before.blockTicks[2].order == -1,
            "paused ticks unpack relative to startTickingChunk gameTime with original sub-tick order");
    world.log.clear();
    world.setGameTime(unpackTime + 7);
    manager.serverTick(true, true);
    require(world.snapshotChunkTicks(center.x, center.z).blockTicks.empty() &&
                world.snapshotChunkTicks(center.x, center.z).fluidTicks.empty(),
            "resumed due ticks execute");
    std::vector<Pos> dispatched;
    for (const LogEntry &entry : world.log)
      if (entry.kind == "scheduled_tick")
        dispatched.push_back(entry.pos);
    require(dispatched.size() == 3 &&
                dispatched[0] == before.blockTicks[0].pos &&
                dispatched[1] == before.blockTicks[1].pos &&
                dispatched[2] == before.blockTicks[2].pos,
            "resumed block ticks drain in preserved sub-tick order");
    require(manager.close().complete,
            "resumed tick shutdown completes");
  }
}

void testServerTickOwnsTimeoutAging() {
  auto store = std::make_shared<FakeStore>();
  World world(-64, 320);
  WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
  const ChunkTicketPos position{60, 60};
  TicketSystemUpdate update = manager.ticketSources().requestSpawnSearch(position);
  manager.applyTicketUpdate(update);
  require(waitManager(manager, [&] {
            auto status = manager.lifecycleStatus(position);
            return status &&
                   (status->state == ChunkResidencyState::Missing ||
                    status->state == ChunkResidencyState::Failed);
          }),
          "timed spawn-search holder settles absent");
  const auto &tickets =
      manager.ticketSources().tickets().storage().getTickets(position);
  require(!tickets.empty(), "spawn-search timed ticket exists");
  const std::int64_t initialTicks = tickets.front().ticksLeft();
  for (int i = 0; i < 5; ++i)
    manager.pump();
  require(manager.ticketSources()
              .tickets()
              .storage()
              .getTickets(position)
              .front()
              .ticksLeft() == initialTicks,
          "repeated pump does not age timed tickets");
  const std::int64_t beforePaused = world.gameTime();
  manager.serverTick(true, false);
  require(world.gameTime() == beforePaused &&
              manager.ticketSources()
                      .tickets()
                      .storage()
                      .getTickets(position)
                      .front()
                      .ticksLeft() == initialTicks,
          "paused server tick neither advances time nor ages ticket");
  manager.serverTick(true, true);
  require(world.gameTime() == beforePaused + 1 &&
              manager.ticketSources()
                      .tickets()
                      .storage()
                      .getTickets(position)
                      .front()
                      .ticksLeft() < initialTicks,
          "real server tick ages the timed ticket once");
  (void)manager.close();
}

void testEntityRegionProbeAndPositionGate() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos rejected{70, 0};
  store->setPayload(rejected, makeChunkNbt(rejected));
  World world(-64, 320);
  {
    EntityChunkDataProbe nonEmpty = [](const ChunkTicketPos &) {
      return EntityChunkDataResult{
          EntityChunkDataResult::Status::NonEmpty,
          "test entity region contains one entity"};
    };
    WorldChunkManager manager(world, store, 3, 10, nonEmpty);
    manager.setForced(rejected, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(rejected);
              return status && status->state == ChunkResidencyState::Failed;
            }),
            "nonempty entity-region data rejects managed install");
    require(!world.isChunkLoaded(rejected.x, rejected.z),
            "entity-data rejection does not create an air chunk");
    (void)manager.close();
  }

  auto gateStore = std::make_shared<FakeStore>();
  const ChunkTicketPos center{80, 0};
  seedNeighborhood(gateStore, center, 1);
  {
    WorldChunkManager manager(world, gateStore, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return manager.tickReadiness(center).blockTicking;
            }),
            "entity position-gate fixture reaches block ticking");
    const Vec3 spawn{center.x * 16 + 0.5, 2.0, center.z * 16 + 0.5};
    world.spawnItemAt(spawn, "minecraft:stone");
    require(!world.entities.empty(), "runtime entity exists for gate test");
    const int before = world.entities.back()->tickCount;
    manager.serverTick(true, true);
    require(world.entities.back()->tickCount == before,
            "entity remains paused without the +2 entity-ticking ring");
    world.entities.back()->discard();
    world.tickEntities();
    (void)manager.close();
  }
}

void testReadMetadataReleaseBurstAndLongTravel() {
  auto store = std::make_shared<FakeStore>();
  World world(-64, 320);
  WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
  const auto before = manager.entityReadMetadataCountForTest();
  for (int x = 100; x < 300; ++x) {
    const ChunkTicketPos missing{x, 50};
    manager.setForced(missing, true);
    manager.pump();
  }
  require(waitManager(manager, [&] {
            return manager.entityReadMetadataCountForTest() == before;
          }),
          "burst missing reads release every per-read entity metadata record");
  for (int x = 400; x < 500; ++x)
    (void)manager.tickReadiness({x, 50});
  require(manager.readinessCacheSizeForTest() == 0,
          "long travel through missing chunks retains no readiness entries");
  (void)manager.close();
}

void testOfflineAndBlockEventGate() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  require(world.restoreScheduledTick(
              ScheduledTick{{0, 0, 0}, Blocks::STONE.defaultState().block(),
                            0, 0, 1}),
          "legacy offline due tick installs");
  world.blockEvent({0, 0, 0}, BlockRef(Blocks::STONE), 0, 0);
  world.tick();
  require(world.snapshotChunkTicks(0, 0).blockTicks.empty() &&
              world.blockEventCount() == 0,
          "empty readiness hooks preserve legacy offline tick/event behavior");

  world.observers().blockTickPositionReady = [](Pos) { return false; };
  world.blockEvent({0, 0, 0}, BlockRef(Blocks::STONE), 0, 0);
  world.tick();
  require(world.blockEventCount() == 1,
          "unready block event is retained for later rescheduling");
  world.observers().blockTickPositionReady = [](Pos) { return true; };
  world.tick();
  require(world.blockEventCount() == 0,
          "rescheduled block event runs when readiness returns");
  world.observers().blockTickPositionReady = {};
}

void testRandomTicksRequireEntityTickingReadiness() {
  // S3A-R-P0-1: random ticks and precipitation require entity-ticking readiness
  // when chunk-manager observers are attached, while standalone Worlds without
  // observers keep loaded-chunk ticking.
  {
    World standalone(-64, 320);
    standalone.loadChunk(0, 0);
    standalone.rawSetBlock({2, 64, 2}, Blocks::ICE.defaultState());
    standalone.rules.randomTickSpeed = 10;
    standalone.diagnostics().randomTickStats.reset();
    standalone.tick();
    require(standalone.diagnostics().randomTickStats.chunksVisited == 1,
            "S3A-R-P0-1: standalone world without observers runs random ticks");
  }
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    world.loadChunk(1, 0);
    for (int x = 0; x < 32; ++x)
      for (int z = 0; z < 16; ++z)
        world.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
    world.rawSetBlock({2, 64, 2}, Blocks::ICE.defaultState());
    world.rawSetBlock({18, 64, 2}, Blocks::ICE.defaultState());
    world.primeHeightmaps();
    // Chunk (0,0): BlockTicking only (level 32); Chunk (1,0): EntityTicking (level 31).
    world.observers().blockTickPositionReady = [](Pos p) {
      const int cx = p.x >> 4;
      return (cx == 0 || cx == 1) && (p.z >> 4) == 0;
    };
    world.observers().entityTickPositionReady = [](Pos p) {
      return (p.x >> 4) == 1 && (p.z >> 4) == 0;
    };
    world.rules.randomTickSpeed = 20;
    world.diagnostics().randomTickStats.reset();
    world.tick();
    require(world.diagnostics().randomTickStats.chunksVisited == 1,
            "S3A-R-P0-1: only entity-ticking chunk visits random ticks");

    world.observers().entityTickPositionReady = [](Pos) { return false; };
    world.diagnostics().randomTickStats.reset();
    world.tick();
    require(world.diagnostics().randomTickStats.chunksVisited == 0,
            "S3A-R-P0-1: block-ticking-only ring skips random ticks");
  }
}

void testLowViewDistanceHighSimulationDistanceRandomTicksAndPrecipitation() {
  // S4D-P0-2: With viewDistance=2 and simulationDistance=4, chunk (3,0) has
  // loadingLevel=32 (fullRing(1) satisfied via loaded neighbors at x=2..4) and
  // simulationLevel=30 (<= EntityTickingLevel=31), while (5,0) has loadingLevel=34
  // so fullRing(2) is permanently false. Java 26.1 ChunkMap.forEachBlockTickingChunk
  // + DistanceManager.forEachEntityTickingChunk still runs random ticks and
  // precipitation on (3,0).
  auto store = std::make_shared<FakeStore>();
  for (int cx = -4; cx <= 4; ++cx) {
    for (int cz = -4; cz <= 4; ++cz)
      store->setPayload({cx, cz}, makeChunkNbt({cx, cz}, DynamicKind::None, 3));
  }
  World world(-64, 320);
  world.setSeed(20261);
  {
    WorldChunkManager manager(world, store, /*viewDistance=*/2,
                              /*simulationDistance=*/4, knownEmptyEntityData);
    manager.addPlayer(1, {0, 0});
    const ChunkTicketPos outerTick{3, 0};
    const ChunkTicketPos borderFull{4, 0};
    require(waitManager(manager, [&] {
              if (!world.isChunkLoaded(borderFull.x, borderFull.z))
                return false;
              for (int dx = -1; dx <= 1; ++dx)
                for (int dz = -1; dz <= 1; ++dz)
                  if (!world.isChunkLoaded(outerTick.x + dx, outerTick.z + dz))
                    return false;
              return true;
            }),
            "S4D-P0-2: outer chunk (3,0) and its 1-chunk FULL ring install");

    const ChunkTickReadiness r3 = manager.tickReadiness(outerTick);
    require(r3.loadingLevel == ticket_levels::BlockTickingLevel &&
                r3.simulationLevel <= ticket_levels::EntityTickingLevel,
            "S4D-P0-2: chunk (3,0) has loadingLevel=32 and simulationLevel<=31");
    require(!r3.entityTicking,
            "S4D-P0-2: chunk (3,0) does not satisfy fullRing(2) when viewDistance=2");
    require(r3.randomTicking,
            "S4D-P0-2: chunk (3,0) is randomTicking ready via fullRing(1) + simulationLevel<=31");

    const ChunkTickReadiness r4 = manager.tickReadiness(borderFull);
    require(r4.loadingLevel == ticket_levels::FullChunkLevel &&
                !r4.randomTicking,
            "S4D-P0-2: FULL-only border chunk (4,0) is not randomTicking ready");

    // Verify random block ticks execute on (3,0) and NOT on (4,0).
    const Pos outerLeaf{outerTick.x * 16 + 4, 65, 4};
    const Pos borderLeaf{borderFull.x * 16 + 4, 65, 4};
    const BlockState decayingLeaf = Blocks::OAK_LEAVES.defaultState()
                                        .with("distance", "7")
                                        .with("persistent", "false");
    world.rawSetBlock(outerLeaf, decayingLeaf);
    world.rawSetBlock(borderLeaf, decayingLeaf);

    // Also set up cold snow precipitation on (3,0) and (4,0).
    const BiomeId snowyPlains = internBiomeId("minecraft:snowy_plains");
    for (ChunkTicketPos cp : {outerTick, borderFull}) {
      for (int sy = world.minY() >> 4; sy <= (world.maxY() - 1) >> 4; ++sy) {
        BiomePalettedContainer biomes;
        biomes.fill(snowyPlains);
        world.setSectionBiomes(cp.x, sy, cp.z, std::move(biomes));
      }
      for (int lx = 0; lx < 16; ++lx)
        for (int lz = 0; lz < 16; ++lz)
          world.rawSetBlock({cp.x * 16 + lx, 63, cp.z * 16 + lz},
                            Blocks::STONE.defaultState());
    }
    world.primeHeightmaps();
    world.setWeatherParameters(0, 6000, true, false);
    world.setRainLevel(1.0f);
    world.rules.randomTickSpeed = 2048;

    bool leafDecayed = false;
    bool snowFormed = false;
    for (int tick = 0; tick < 24; ++tick) {
      manager.serverTick(true, true);
      if (!world.getBlock(outerLeaf).is(Blocks::OAK_LEAVES))
        leafDecayed = true;
      for (int lx = 0; lx < 16 && !snowFormed; ++lx) {
        for (int lz = 0; lz < 16 && !snowFormed; ++lz) {
          if (world.getBlock({outerTick.x * 16 + lx, 64, lz}).is(Blocks::SNOW))
            snowFormed = true;
        }
      }
      if (leafDecayed && snowFormed)
        break;
    }
    require(leafDecayed,
            "S4D-P0-2: outer chunk (3,0) executes random block ticks");
    require(snowFormed,
            "S4D-P0-2: outer chunk (3,0) executes snow precipitation");
    require(world.getBlock(borderLeaf).is(Blocks::OAK_LEAVES),
            "S4D-P0-2: FULL-only chunk (4,0) does not run random block ticks");
    require(manager.close().complete, "S4D-P0-2: manager closes cleanly");
  }
}

void testDiskLoadedChunkPreservesBlendingData() {
  // S4A-P0-2: Disk-loaded chunks with `blending_data` must preserve their decoded
  // BlendingData through ChunkLifecycleController -> WorldChunkManager::installLoaded.
  const ChunkTicketPos pos{140, 0};
  nbt::RootTag root = nbt::parseRoot(makeChunkNbt(pos));
  nbt::Tag bdTag = nbt::Tag::makeCompound();
  add(bdTag, "min_section", number(3, -4));
  add(bdTag, "max_section", number(3, 20));
  std::vector<nbt::Tag> heightTags;
  heightTags.reserve(worldgen::BlendingData::kCellColumnCount);
  for (int i = 0; i < worldgen::BlendingData::kCellColumnCount; ++i)
    heightTags.push_back(nbt::Tag::makeDouble(64.0 + static_cast<double>(i)));
  add(bdTag, "heights", list(6, std::move(heightTags)));
  add(root.value, "blending_data", std::move(bdTag));

  auto store = std::make_shared<FakeStore>();
  store->setPayload(pos, nbt::writeRoot(root));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 4, knownEmptyEntityData);
    manager.setForced(pos, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(pos.x, pos.z);
            }),
            "S4A-P0-2: chunk with blending_data installs");
    const WorldChunk *wc = world.chunkMap().findWorldChunk(pos.x, pos.z);
    require(wc != nullptr && wc->hasBlendingData(),
            "S4A-P0-2: installed WorldChunk retains decoded blending data");
    const auto bd = std::static_pointer_cast<const worldgen::BlendingData>(
        wc->blendingDataRaw());
    require(bd != nullptr && bd->minSectionY == -4 && bd->sectionCount == 24,
            "S4A-P0-2: decoded BlendingData preserves section range");
    require(std::abs(bd->heights[0] - 64.0) < 1e-6 &&
                std::abs(bd->heights[15] - 79.0) < 1e-6,
            "S4A-P0-2: decoded BlendingData preserves column heights");
    require(manager.close().complete, "S4A-P0-2: manager closes cleanly");
  }
}

void testBlockEventsRunWithoutEntityDataOrNeighbors() {
  // S3A-R-P0-2: World::runEvents uses blockEventPositionReady (simulationLevel <= 32),
  // so piston block events in a loaded block-ticking chunk are not deferred waiting
  // for entity data or surrounding FULL neighbors.
  const ChunkTicketPos center{112, 0};
  const ChunkTicketPos fullOnly{117, 0};
  auto store = std::make_shared<FakeStore>();
  store->setPayload(center, makeChunkNbt(center));
  store->setPayload(fullOnly, makeChunkNbt(fullOnly));
  auto unavailableEntities = [](const ChunkTicketPos &) {
    return EntityChunkDataResult{EntityChunkDataResult::Status::Unavailable,
                                 "simulated unavailable entity data"};
  };
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 5, 2, unavailableEntities);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z);
            }),
            "S3A-R-P0-2: center chunk installs without neighbors or entity data");
    const ChunkTickReadiness readiness = manager.tickReadiness(center);
    require(!readiness.entityDataReady && !readiness.blockTicking &&
                readiness.simulationLevel <= ticket_levels::BlockTickingLevel,
            "S3A-R-P0-2: chunk has simulationLevel<=32 while blockTicking is false");

    const Pos pistonPos{center.x * 16 + 4, 64, center.z * 16 + 4};
    world.rawSetBlock(pistonPos.relative(Direction::West),
                      Blocks::REDSTONE_BLOCK.defaultState());
    world.rawSetBlock(pistonPos,
                      Blocks::PISTON.defaultState().with("facing", "east"));
    world.rawSetBlock(pistonPos.relative(Direction::East), airState());
    world.blockEvent(pistonPos, BlockRef(Blocks::PISTON), 0,
                     static_cast<int>(Direction::East));
    world.tick();
    require(world.blockEventCount() == 0 &&
                world.getBlock(pistonPos).getView("extended") == "true",
            "S3A-R-P0-2: piston block event executes immediately in block-ticking chunk");

    // A chunk with simulationLevel > 32 (FULL-only) must still defer block events.
    manager.addPlayer(1, {113, 0});
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(fullOnly.x, fullOnly.z);
            }),
            "S3A-R-P0-2: FULL-only chunk at distance 4 installs");
    const ChunkTickReadiness fullReadiness = manager.tickReadiness(fullOnly);
    require(fullReadiness.simulationLevel > ticket_levels::BlockTickingLevel,
            "S3A-R-P0-2: chunk at distance 4 with simDist=2 has simulationLevel > 32");
    const Pos deferredPos{fullOnly.x * 16 + 4, 64, fullOnly.z * 16 + 4};
    world.rawSetBlock(deferredPos.relative(Direction::West),
                      Blocks::REDSTONE_BLOCK.defaultState());
    world.rawSetBlock(deferredPos,
                      Blocks::PISTON.defaultState().with("facing", "east"));
    world.rawSetBlock(deferredPos.relative(Direction::East), airState());
    world.blockEvent(deferredPos, BlockRef(Blocks::PISTON), 0,
                     static_cast<int>(Direction::East));
    world.tick();
    require(world.blockEventCount() == 1 &&
                world.getBlock(deferredPos).getView("extended") == "false",
            "S3A-R-P0-2: block event in FULL-only chunk (simulationLevel>32) is deferred");

    // Raising simulationDistance drops fullOnly to simulationLevel <= 32,
    // allowing the deferred piston block event to execute immediately.
    manager.setSimulationDistance(4);
    world.tick();
    require(world.blockEventCount() == 0 &&
                world.getBlock(deferredPos).getView("extended") == "true",
            "S3A-R-P0-2: deferred block event runs once simulationLevel <= 32");
    require(manager.close().complete, "S3A-R-P0-2: shutdown completes");
  }
}

void testDecayingWaterloggedLeavesKeepWater() {
  // S3B-P1-20: decaying waterlogged leaves must remove via World::removeBlock
  // so their water source stays behind instead of turning into air.
  World world(-64, 320);
  world.loadChunk(0, 0);
  const Pos leafPos{4, 64, 4};
  world.rawSetBlock(leafPos, Blocks::OAK_LEAVES.defaultState()
                                 .with("distance", "7")
                                 .with("persistent", "false")
                                 .with("waterlogged", "true"));
  world.rules.randomTickSpeed = 4096;
  bool decayed = false;
  for (int i = 0; i < 10; ++i) {
    world.tick();
    if (!world.getBlock(leafPos).is(Blocks::OAK_LEAVES)) {
      decayed = true;
      break;
    }
  }
  require(decayed, "S3B-P1-20: waterlogged decaying leaves decayed");
  const BlockState after = world.getBlock(leafPos);
  require(after.is(Blocks::WATER) && after.getView("level") == "0",
          "S3B-P1-20: decayed waterlogged leaves leave a water source block");
}

void testTimeoutAgesDirtyDuringInFlightSave() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{90, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
  TicketSystemUpdate timed =
      manager.ticketSources().requestSpawnSearch(position);
  manager.applyTicketUpdate(timed);
  require(waitManager(manager, [&] {
            auto status = manager.lifecycleStatus(position);
            return status && status->state == ChunkResidencyState::Resident;
          }),
          "timed holder fixture reaches Resident");
  const Pos edit{16 * 90, 0, 0};
  require(manager.setBlock(edit, Blocks::AIR.defaultState()),
          "timed holder dirty edit succeeds");
  store->setBlockWrites(true);
  require(manager.retrySave(position), "explicit save starts for timed holder");
  store->waitForWrite(1);
  const std::int64_t initialTicks =
      manager.ticketSources()
          .tickets()
          .storage()
          .getTickets(position)
          .front()
          .ticksLeft();
  manager.serverTick(true, true);
  const auto &afterTick =
      manager.ticketSources().tickets().storage().getTickets(position);
  require(!afterTick.empty() &&
              afterTick.front().ticksLeft() < initialTicks,
          "dirty resident holder is installed/ready while its save is in flight");
  store->releaseWrites();
  require(waitManager(manager, [&] {
            auto status = manager.lifecycleStatus(position);
            return status && status->state == ChunkResidencyState::Resident &&
                   status->dirtyVersion <= status->savedDirtyVersion;
          }),
          "timed holder save settles cleanly");
  manager.serverTick(true, true);
  require(manager.ticketSources()
              .tickets()
              .storage()
              .getTickets(position)
              .empty(),
          "ready holder consumes its final tick and expires after the save");
  (void)manager.close();
}

void testPerChunkTickSnapshotTake() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  require(world.scheduleTick(
              ScheduledTick{{0, 0, 0}, Blocks::STONE.defaultState().block(),
                            10, 0, 1}),
          "first per-chunk block tick schedules");
  require(world.scheduleFluidTick(
              ScheduledTick{{16, 0, 0}, BlockRef{}, 10, 0, 2},
              FluidRef(Fluids::water())),
          "second per-chunk fluid tick schedules");
  ChunkTickSnapshot first = world.snapshotChunkTicks(0, 0);
  ChunkTickSnapshot second = world.snapshotChunkTicks(1, 0);
  require(first.blockTicks.size() == 1 && first.fluidTicks.empty() &&
              second.blockTicks.empty() && second.fluidTicks.size() == 1,
          "per-chunk snapshots do not enumerate the dimension");
  ChunkTickSnapshot taken = world.takeChunkTicks(0, 0);
  require(taken.blockTicks.size() == 1 &&
              world.chunkTickCount(0, 0) == 0 &&
              world.chunkTickCount(1, 0) == 1,
          "taking one chunk tick list leaves other chunks untouched");
}

void testSavedTicksPauseDirtyAndOrder() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{11, 0};
  seedFullNeighborhood(store, position);
  store->setPayload(position, makeSavedTickChunkNbt(position));
  World world(-64, 320);
  world.setGameTime(100);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident &&
                     manager.tickReadiness(position).blockTicking;
            }),
            "saved-tick managed fixture reaches block-ticking Resident");
    ChunkTickSnapshot first = world.snapshotChunkTicks(position.x, position.z);
    require(first.blockTicks.size() == 3 && first.fluidTicks.size() == 1,
            "saved duplicate block/fluid ticks load into World containers");
    std::string orderMessage = "tick triggers/orders:";
    for (const auto &tick : first.blockTicks)
      orderMessage += " b" + std::to_string(tick.trigger) + ":" +
                      std::to_string(tick.order);
    for (const auto &entry : first.fluidTicks)
      orderMessage += " f" + std::to_string(entry.first.trigger) + ":" +
                      std::to_string(entry.first.order);
    require(first.blockTicks[0].trigger == 105 &&
                first.blockTicks[1].trigger == 105 &&
                first.blockTicks[2].trigger == 105 &&
                first.blockTicks[0].order == -3 &&
                first.blockTicks[1].order == -2 &&
                first.blockTicks[2].order == -1 &&
                first.fluidTicks[0].first.order == -1,
            "block and fluid use independent -N..-1 saved-list order; " +
                orderMessage);
    require(manager.lifecycleStatus(position)->dirtyVersion == 0,
            "initial saved-list unpack is not a dirty edit");

    world.setGameTime(102);
    manager.pump();
    require(manager.lifecycleStatus(position)->dirtyVersion > 0,
            "resident time passage marks nonempty tick lists dirty");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "tick-time dirty chunk saves and unloads");
    auto writes = store->writes();
    DecodedChunk saved = decodeChunkNbt(writes.back());
    require(saved.blockTicks.size() == 3 && saved.fluidTicks.size() == 1 &&
                saved.blockTicks[0].delay == 3 &&
                saved.blockTicks[1].delay == 3 &&
                saved.fluidTicks[0].delay == 5,
            "save stores remaining delay at the current game time");
    require(!saved.root.value.get("block_ticks")->asList()[0].get("SubTick"),
            "chunk tick save does not invent SubTick");

    world.setGameTime(122);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     manager.tickReadiness(position).blockTicking;
            }),
            "tick fixture reloads after unloaded time");
    ChunkTickSnapshot resumed =
        world.snapshotChunkTicks(position.x, position.z);
    require(resumed.blockTicks.size() == 3 &&
                resumed.blockTicks[0].trigger == 125 &&
                resumed.blockTicks[0].order == -3 &&
                resumed.fluidTicks[0].first.trigger == 127,
            "unloaded time is frozen and same-trigger order resumes");

    const Pos later{position.x * 16 + 3, 0, 0};
    require(world.scheduleTick(
                ScheduledTick{later, Blocks::STONE.defaultState().block(),
                              world.gameTime() + 50, 0, 777}),
            "schedule a tick without a block edit");
    require(manager.lifecycleStatus(position)->dirtyVersion >
                manager.lifecycleStatus(position)->savedDirtyVersion,
            "tick-only scheduling advances dirty version");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "tick-only dirty list saves before unload");
    saved = decodeChunkNbt(store->writes().back());
    require(saved.blockTicks.size() == 4,
            "current complete tick list reaches disk after tick-only dirty");

    world.setGameTime(172);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     manager.tickReadiness(position).blockTicking;
            }),
            "tick fixture reloads for execution test");
    const auto beforeExecution = manager.lifecycleStatus(position)->savedDirtyVersion;
    world.setGameTime(177);
    world.tick();
    manager.pump();
    require(manager.lifecycleStatus(position)->dirtyVersion > beforeExecution,
            "tick execution removal is captured as dirty");
    require(world.snapshotChunkTicks(position.x, position.z).blockTicks.size() == 1,
            "only the later non-due block tick remains after execution");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "executed tick state saves before unload");
    saved = decodeChunkNbt(store->writes().back());
    require(saved.blockTicks.size() == 1 &&
                saved.blockTicks[0].delay == 44 &&
                saved.fluidTicks.empty(),
            "execution removal persists the remaining delay and an empty fluid list; blocks=" +
                std::to_string(saved.blockTicks.size()) +
                " delay=" +
                (saved.blockTicks.empty()
                     ? std::string("none")
                     : std::to_string(saved.blockTicks[0].delay)) +
                " fluids=" + std::to_string(saved.fluidTicks.size()));
    require(manager.close().complete, "tick lifecycle shutdown completes");
  }
}

void testTickDelayJavaIntConversion() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{14, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "tick-delay fixture reaches Resident");
    const Pos pos{16 * 14, 0, 0};
    require(world.scheduleTick(
                ScheduledTick{pos, Blocks::STONE.defaultState().block(),
                              std::numeric_limits<std::int64_t>::max(), 0, 1}),
            "extreme tick trigger schedules");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "extreme tick trigger saves and unloads");
    DecodedChunk saved = decodeChunkNbt(store->writes().back());
    require(saved.blockTicks.size() == 1 && saved.blockTicks[0].delay == -1,
            "tick-to-saved delay uses Java int truncation, not saturation");
    require(manager.close().complete,
            "tick-delay conversion shutdown completes");
  }
}

void testTickEditDuringSave() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{12, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    AutosaveLimits immediate;
    immediate.cooldown = std::chrono::milliseconds(0);
    immediate.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(immediate);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "tick-during-save fixture reaches Resident");
    const int x = position.x * 16;
    require(world.scheduleTick(
                ScheduledTick{{x, 0, 0}, Blocks::STONE.defaultState().block(),
                              world.gameTime() + 10, 0, 1}),
            "first tick edit schedules");
    store->setBlockWrites(true);
    manager.setForced(position, false);
    store->waitForWrite(1);
    require(world.scheduleTick(
                ScheduledTick{{x + 1, 0, 0},
                              Blocks::STONE.defaultState().block(),
                              world.gameTime() + 20, 0, 2}),
            "later tick edit schedules while save v1 is blocked");
    store->releaseWrites();
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z) &&
                     store->successes() >= 2;
            }),
            "later tick edit saves before unload");
    DecodedChunk saved = decodeChunkNbt(store->writes().back());
    require(saved.blockTicks.size() == 2,
            "old ack does not clear a later tick-only dirty version");
    require(manager.close().complete, "tick-during-save shutdown completes");
  }
}

void testRepeatedPumpDoesNotRescanTimeSensitiveChunks() {
  auto store = std::make_shared<FakeStore>();
  const std::vector<ChunkTicketPos> positions{{40, 0}, {50, 0}, {60, 0}};
  for (const ChunkTicketPos &position : positions)
    store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    for (const ChunkTicketPos &position : positions)
      manager.setForced(position, true);
    require(waitManager(manager, [&] {
              for (const ChunkTicketPos &position : positions)
                if (!world.isChunkLoaded(position.x, position.z))
                  return false;
              return true;
            }),
            "repeated-pump fixture installs all tick-sensitive chunks");
    for (const ChunkTicketPos &position : positions)
      require(world.scheduleTick(
                  ScheduledTick{{position.x * 16, 0, position.z * 16},
                                Blocks::STONE.defaultState().block(),
                                world.gameTime() + 100, 0, 1}),
              "tick-sensitive chunk schedules one future tick");
    manager.pump();
    world.setGameTime(world.gameTime() + 1);
    const auto before = manager.tickTimeEntriesVisitedForTest();
    manager.pump();
    const auto afterAdvance = manager.tickTimeEntriesVisitedForTest();
    require(afterAdvance - before == positions.size(),
            "one game-time advance visits each tick-sensitive chunk once");

    (void)manager.setPlayer(77, true, ChunkTicketPos{70, 0});
    const auto afterPlayerAdd = manager.tickTimeEntriesVisitedForTest();
    for (int i = 0; i < 20; ++i) {
      (void)manager.setPlayer(77, true, ChunkTicketPos{70, 0});
      manager.pump();
    }
    std::cout << "autosave repeated-pump checks="
              << manager.tickTimeEntriesVisitedForTest() - afterPlayerAdd
              << " writes=" << store->writeCallCount() << std::endl;
    require(manager.tickTimeEntriesVisitedForTest() == afterPlayerAdd &&
                store->writeCallCount() == 0,
            "unchanged setPlayer and pump do not rescan or autosave held dirt");

    manager.removePlayer(77);
    for (const ChunkTicketPos &position : positions)
      manager.setForced(position, false);
    require(waitManager(manager, [&] {
              for (const ChunkTicketPos &position : positions)
                if (world.isChunkLoaded(position.x, position.z))
                  return false;
              return true;
            }),
            "repeated-pump fixture unloads");
    require(manager.close().complete,
            "repeated-pump shutdown completes");
  }
}

void testReacquiredDemandCannotBypassAutosaveTick() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos active{80, 0};
  const ChunkTicketPos reacquired{90, 0};
  store->setPayload(active, makeChunkNbt(active));
  store->setPayload(reacquired, makeChunkNbt(reacquired));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 4;
    limits.maxSubmissions = 1;
    limits.maxInFlightSaves = 1;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(active, true);
    manager.setForced(reacquired, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(active.x, active.z) &&
                     world.isChunkLoaded(reacquired.x, reacquired.z);
            }),
            "reacquired-demand fixture installs both chunks");
    require(manager.setBlock({active.x * 16, 0, 0},
                             Blocks::AIR.defaultState()) &&
                manager.setBlock({reacquired.x * 16, 0, 0},
                                 Blocks::AIR.defaultState()),
            "reacquired-demand fixture makes both chunks dirty");

    store->setBlockWrites(true);
    manager.serverTick(true, true);
    store->waitForWrite(1);
    manager.setForced(reacquired, false);
    manager.setForced(reacquired, true);
    store->releaseWrites();
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(active);
              return status && status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "the first in-flight chunk completes");
    const auto reacquiredStatus = manager.lifecycleStatus(reacquired);
    std::cout << "autosave reacquired writes=" << store->writeCallCount()
              << " dirty=" << reacquiredStatus->dirtyVersion
              << " saved=" << reacquiredStatus->savedDirtyVersion << std::endl;
    require(store->writeCallCount() == 1 && reacquiredStatus->demand &&
                reacquiredStatus->dirtyVersion >
                    reacquiredStatus->savedDirtyVersion,
            "reacquired demand waits for a real server tick");

    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(reacquired);
              return status && store->successes() == 2 &&
                     status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "the held-path server tick saves the reacquired chunk");
    manager.setForced(active, false);
    manager.setForced(reacquired, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(active.x, active.z) &&
                     !world.isChunkLoaded(reacquired.x, reacquired.z);
            }),
            "reacquired-demand fixture unloads");
    require(manager.close().complete,
            "reacquired-demand shutdown completes");
  }
}

void testCooldownPromotionConsumesCandidateBudget() {
  auto store = std::make_shared<FakeStore>();
  const std::vector<ChunkTicketPos> positions{{110, 0}, {120, 0}, {130, 0}};
  for (const ChunkTicketPos &position : positions)
    store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 8;
    limits.maxSubmissions = 3;
    limits.maxInFlightSaves = 3;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(50);
    manager.setAutosaveLimitsForTest(limits);
    for (const ChunkTicketPos &position : positions)
      manager.setForced(position, true);
    require(waitManager(manager, [&] {
              for (const ChunkTicketPos &position : positions)
                if (!world.isChunkLoaded(position.x, position.z))
                  return false;
              return true;
            }),
            "cooldown fixture installs all chunks");
    for (const ChunkTicketPos &position : positions)
      require(manager.setBlock({position.x * 16, 0, 0},
                               Blocks::AIR.defaultState()),
              "cooldown v1 edit succeeds");

    store->setBlockWrites(true);
    manager.serverTick(true, true);
    store->waitForWrite(1);
    for (const ChunkTicketPos &position : positions)
      require(manager.setBlock({position.x * 16, 0, 0},
                               Blocks::GLASS.defaultState()),
              "cooldown v2 edit lands while v1 writes are blocked");
    store->releaseWrites();
    require(waitManager(manager, [&] {
              if (store->successes() != 3)
                return false;
              for (const ChunkTicketPos &position : positions) {
                const auto status = manager.lifecycleStatus(position);
                if (!status || status->state != ChunkResidencyState::Resident ||
                    status->dirtyVersion <= status->savedDirtyVersion)
                  return false;
              }
              return true;
            }),
            "three newer versions enter success cooldown");
    std::this_thread::sleep_for(std::chrono::milliseconds(70));
    limits.maxCandidateChecks = 1;
    limits.maxSubmissions = 1;
    manager.setAutosaveLimitsForTest(limits);
    manager.serverTick(true, true);
    const AutosaveStats promotion = manager.lastAutosaveStats();
    std::cout << "autosave cooldown checks=" << promotion.candidateChecks
              << " submissions=" << promotion.submissions
              << " queued=" << promotion.queued << std::endl;
    require(promotion.candidateChecks == 1 &&
                promotion.submissions == 1 && promotion.queued == 2,
            "expired cooldown promotions consume exactly the remaining budget");
    require(manager.close().complete,
            "cooldown fixture closes with held dirty chunks");
  }
}

void testRepeatedFailurePatchIsDeduplicatedByCell() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{140, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 4;
    limits.maxSubmissions = 1;
    limits.maxInFlightSaves = 1;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "repeated-failure fixture reaches Resident");
    const Pos target{position.x * 16, 0, 0};
    store->failNextWrites(3);
    for (int attempt = 0; attempt < 3; ++attempt) {
      require(manager.setBlock(
                  target, attempt == 1 ? Blocks::AIR.defaultState()
                                       : Blocks::GLASS.defaultState()),
              "repeated-failure edit succeeds");
      require(manager.dirtySectionCountForTest(position) == 1,
              "repeated same-section edits stay one dirty section bit");
      manager.serverTick(true, true);
      store->waitForWrite(attempt + 1);
      require(waitManager(manager, [&] {
                const auto status = manager.lifecycleStatus(position);
                return status &&
                       status->failure == ChunkLoadFailure::Io &&
                       status->dirtyVersion > status->savedDirtyVersion;
              }),
              "repeated failure leaves the chunk resident and dirty");
      require(manager.retainedSectionCountForTest(position) == 1,
              "one repeatedly edited section keeps one retained section bit");
    }
    std::cout << "autosave deduplicated retained_sections="
              << manager.retainedSectionCountForTest(position) << std::endl;

    require(manager.setBlock(target, Blocks::AIR.defaultState()),
            "final deduplicated edit succeeds");
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && store->successes() == 1 &&
                     status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "deduplicated patch reaches disk");
    auto wrote = store->writes();
    require(wrote.size() == 4,
            "three failed and one successful write were captured");
    DecodedChunk saved = decodeChunkNbt(wrote.back());
    const auto &states = *saved.sections[0].blockStates;
    require(states.palette[states.cell(0)].name == "minecraft:air",
            "latest value in the deduplicated cell wins");
    require(manager.close().complete,
            "deduplicated-patch shutdown completes");
  }
}

void testCompactEditTransferAndTiming() {
  auto negativeStore = std::make_shared<FakeStore>();
  const ChunkTicketPos negativePosition{140, -3};
  negativeStore->setPayload(
      negativePosition,
      makeChunkNbt(negativePosition, DynamicKind::None, -4));
  World negativeWorld(-64, 320);
  {
    WorldChunkManager manager(negativeWorld, negativeStore, 2, 10,
                              knownEmptyEntityData);
    AutosaveLimits immediate;
    immediate.cooldown = std::chrono::milliseconds(0);
    immediate.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(immediate);
    manager.setForced(negativePosition, true);
    require(waitManager(manager, [&] {
              return negativeWorld.isChunkLoaded(negativePosition.x,
                                                  negativePosition.z);
            }),
            "negative-section compact fixture installs");
    const Pos target{negativePosition.x * 16, -64,
                     negativePosition.z * 16};
    manager.rawSetBlock(target, Blocks::GLASS.defaultState());
    manager.rawSetBlock(target, Blocks::AIR.defaultState());
    require(manager.dirtySectionCountForTest(negativePosition) == 1,
            "same-cell negative-section edit keeps one dirty section bit");
    manager.setForced(negativePosition, false);
    require(waitManager(manager, [&] {
              return !negativeWorld.isChunkLoaded(negativePosition.x,
                                                   negativePosition.z);
            }),
            "negative-section compact fixture saves and unloads");
    DecodedChunk saved = decodeChunkNbt(negativeStore->writes().back());
    const auto section = std::find_if(
        saved.sections.begin(), saved.sections.end(),
        [](const Section &value) { return value.y == -4; });
    require(saved.status == DecodeStatus::Ok && section != saved.sections.end() &&
                section->blockStates->palette[section->blockStates->cell(0)]
                        .name == "minecraft:air",
            "negative section/local key reaches the correct saved cell");
    require(manager.close().complete,
            "negative-section compact fixture closes");
  }

  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{150, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "compact timing fixture installs");
    const auto edit = [&](int x, int y, int z, const BlockState &state) {
      manager.rawSetBlock(
          {position.x * 16 + x, y, position.z * 16 + z}, state);
    };

    const auto sparseStart = std::chrono::steady_clock::now();
    for (int i = 0; i < 64; ++i)
      edit(i & 15, (i >> 4) & 3, i & 15,
           (i & 1) ? Blocks::GLASS.defaultState()
                   : Blocks::AIR.defaultState());
    const auto sparseEnd = std::chrono::steady_clock::now();

    const auto denseStart = std::chrono::steady_clock::now();
    for (int y = 0; y < 16; ++y)
      for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x)
          edit(x, y, z,
               ((x + y + z) & 1) ? Blocks::GLASS.defaultState()
                                  : Blocks::AIR.defaultState());
    const auto denseEnd = std::chrono::steady_clock::now();

    const auto sparseMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(sparseEnd -
                                                               sparseStart)
            .count();
    const auto denseMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(denseEnd -
                                                              denseStart)
            .count();
    std::cout << "dirty_section_mask"
              << " sparse_calls=64 sparse_us=" << sparseMicros
              << " dense_calls=4096 dense_us=" << denseMicros
              << " dirty_sections="
              << manager.dirtySectionCountForTest(position)
              << std::endl;
    require(manager.dirtySectionCountForTest(position) == 1,
            "dense section remains one dirty section bit");

    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "dense compact transfer saves and unloads");
    const auto beforeIdle = store->writeCallCount();
    const auto idleCandidates = manager.lastPumpSaveStatsForTest();
    manager.pump();
    require(store->writeCallCount() == beforeIdle,
            "idle compact-edit manager performs no save work");
    const auto afterIdle = manager.lastPumpSaveStatsForTest();
    require(beforeIdle == store->writeCallCount() &&
                afterIdle.candidateChecks == idleCandidates.candidateChecks,
            "idle compact-edit manager visits no additional save candidates");
    require(manager.close().complete, "compact timing fixture closes");
  }
}

void testRetainedCompactMerge() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{180, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "compact merge fixture installs");
    const Pos first{position.x * 16, 0, 0};
    const Pos second{position.x * 16 + 1, 0, 0};
    manager.rawSetBlock(first, Blocks::AIR.defaultState());
    manager.rawSetBlock(second, Blocks::GLASS.defaultState());
    store->failNextWrites(1);
    manager.serverTick(true, true);
    store->waitForWrite(1);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && status->failure == ChunkLoadFailure::Io;
            }),
            "compact merge fixture reaches failed retained version");
    require(manager.retainedSectionCountForTest(position) == 1,
            "failed section save retains its dirty section bit");
    manager.rawSetBlock(first, Blocks::STONE.defaultState());
    manager.rawSetBlock(second, Blocks::AIR.defaultState());
    manager.rawSetBlock({position.x * 16 + 2, 0, 0},
                        Blocks::GLASS.defaultState());
    require(manager.dirtySectionCountForTest(position) == 1,
            "newer pending edits coalesce to one dirty section bit");
    require(manager.retrySave(position), "compact retained merge retries");
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && store->successes() == 1 &&
                     status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "compact retained merge reaches disk");
    DecodedChunk saved = decodeChunkNbt(store->writes().back());
    const auto &states = *saved.sections[0].blockStates;
    require(states.palette[states.cell(0)].name == "minecraft:stone" &&
                states.palette[states.cell(1)].name == "minecraft:air" &&
                states.palette[states.cell(2)].name == "minecraft:glass",
            "latest edits win while old retained-only delta is preserved");
    require(manager.close().complete, "compact merge fixture closes");
  }

}

void testRetainedCompactUnknownStateBlocksSave() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{190, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  ChunkResidentCallbacks installTemplate{
      [](LifecycleLoadedChunk &&) { return true; },
      [](const ChunkTicketPos &, std::uint64_t) { return true; },
      {}};
  ChunkLifecycleController controller(store, installTemplate);
  require(controller.updateDemand(position, ticket_levels::FullChunkLevel),
          "unknown compact state loads its template");
  bool resident = false;
  const auto loadDeadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < loadDeadline && !resident) {
    (void)controller.drain();
    const auto status = controller.status(position);
    resident = status && status->state == ChunkResidencyState::Resident;
    if (!resident)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  require(resident, "unknown section state template reaches Resident");
  auto unknown = std::make_shared<std::vector<terrain::SectionBlockPatchEntry>>();
  unknown->push_back(
      {0, BlockPalettedContainer(std::numeric_limits<BlockState::Id>::max())});
  ChunkLifecycleController::ChunkSavePayload payload;
  payload.sectionPatches = std::move(unknown);
  const std::uint64_t version = controller.status(position)->epoch;
  require(controller.requestSavePayload(position, version,
                                       std::move(payload)),
          "unknown section state is accepted as an immutable payload");
  bool failed = false;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline && !failed) {
    (void)controller.drain();
    const auto status = controller.status(position);
    failed = status && status->failure == ChunkLoadFailure::Io &&
             status->dirtyVersion == version && status->savedDirtyVersion == 0;
    if (!failed)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  require(failed,
          "unknown compact state rejects write and remains dirty, not air");
  require(store->writeCallCount() == 0,
          "unknown compact state never reaches region write");
  controller.close();
}

void testFrozenPumpExpiresNoDemandCooldownAndFailure() {
  const ChunkTicketPos successPosition{160, 0};
  const ChunkTicketPos failurePosition{170, 0};
  auto store = std::make_shared<FakeStore>();
  store->setPayload(successPosition, makeChunkNbt(successPosition));
  store->setPayload(failurePosition, makeChunkNbt(failurePosition));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 4;
    limits.maxSubmissions = 1;
    limits.maxInFlightSaves = 1;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(30);
    limits.noDemandCooldown = std::chrono::milliseconds(30);
    limits.failureBackoff = std::chrono::milliseconds(30);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(successPosition, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(successPosition.x,
                                         successPosition.z);
            }),
            "frozen cooldown fixture reaches Resident");
    const Pos target{successPosition.x * 16, 0, 0};
    require(manager.setBlock(target, Blocks::AIR.defaultState()),
            "frozen cooldown v1 edit succeeds");
    store->setBlockWrites(true);
    manager.serverTick(true, true);
    store->waitForWrite(1);
    manager.setForced(successPosition, false);
    require(manager.setBlock(target, Blocks::GLASS.defaultState()),
            "frozen cooldown v2 edit lands while v1 is blocked");
    store->releaseWrites();
    require(waitManager(manager, [&] {
              return store->successes() == 1;
            }),
            "frozen cooldown v1 completes");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    std::size_t frozenChecks = 0;
    for (int i = 0; i < 100 &&
                    world.isChunkLoaded(successPosition.x,
                                        successPosition.z);
         ++i) {
      manager.pump();
      frozenChecks = std::max(
          frozenChecks, manager.lastPumpSaveStatsForTest().candidateChecks);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(!world.isChunkLoaded(successPosition.x, successPosition.z) &&
                store->successes() == 2,
            "frozen pump saves and evicts a no-demand cooldown");
    require(store->writeCallCount() == 2,
            "frozen cooldown path performs exactly two accepted snapshots");
    require(manager.lastPumpSaveStatsForTest().candidateChecks <= 4,
            "frozen cooldown work remains bounded per pump");

    manager.setForced(failurePosition, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(failurePosition.x,
                                         failurePosition.z);
            }),
            "frozen failure fixture reaches Resident");
    const Pos failureTarget{failurePosition.x * 16, 0, 0};
    require(manager.setBlock(failureTarget, Blocks::AIR.defaultState()),
            "frozen failure v1 edit succeeds");
    store->failNextWrites(1);
    store->setBlockWrites(true);
    manager.serverTick(true, true);
    store->waitForWrite(2);
    manager.setForced(failurePosition, false);
    require(manager.setBlock(failureTarget, Blocks::GLASS.defaultState()),
            "frozen failure v2 edit lands while v1 is blocked");
    store->releaseWrites();
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(failurePosition);
              return status && status->failure == ChunkLoadFailure::Io &&
                     store->writeCallCount() == 3;
            }),
            "frozen failure leaves a no-demand dirty chunk");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    for (int i = 0;
         i < 100 &&
         world.isChunkLoaded(failurePosition.x, failurePosition.z);
         ++i) {
      manager.pump();
      frozenChecks = std::max(
          frozenChecks, manager.lastPumpSaveStatsForTest().candidateChecks);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(!world.isChunkLoaded(failurePosition.x, failurePosition.z) &&
                store->successes() == 3,
            "frozen pump retries failed no-demand work after backoff");
    std::cout << "autosave frozen-pump max-checks=" << frozenChecks
              << " successes=" << store->successes() << std::endl;
    require(frozenChecks <= 4,
            "frozen cooldown and failure advancement never exceed pump budget");
    require(manager.close().complete,
            "frozen no-demand cooldown/failure fixture closes");
  }
}

void testDynamicBlockerBacklogRefillsWithinBudget() {
  auto store = std::make_shared<FakeStore>();
  std::vector<ChunkTicketPos> positions;
  for (int x = 180; x < 185; ++x) {
    const ChunkTicketPos position{x, 0};
    positions.push_back(position);
    store->setPayload(position, makeChunkNbt(position));
  }
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 4;
    limits.maxSubmissions = 1;
    limits.maxInFlightSaves = 1;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    std::vector<std::shared_ptr<PrimedTnt>> blockers;
    for (const ChunkTicketPos &position : positions) {
      manager.setForced(position, true);
      blockers.push_back(nullptr);
    }
    require(waitManager(manager, [&] {
              for (const ChunkTicketPos &position : positions)
                if (!world.isChunkLoaded(position.x, position.z))
                  return false;
              return true;
            }),
            "dynamic-backlog fixture installs all chunks");
    for (std::size_t i = 0; i < positions.size(); ++i) {
      const ChunkTicketPos &position = positions[i];
      require(manager.setBlock({position.x * 16, 0, 0},
                               Blocks::AIR.defaultState()),
              "dynamic-backlog dirty edit succeeds");
      blockers[i] = std::make_shared<PrimedTnt>(
          world, Vec3{position.x * 16 + 8.5, 0.5, 8.5});
      world.addEntity(blockers[i]);
    }
    for (const ChunkTicketPos &position : positions)
      manager.setForced(position, false);
    for (int i = 0; i < 20; ++i)
      manager.pump();
    require(store->writeCallCount() == 0,
            "a dynamic-blocker backlog performs no writes");
    for (const auto &blocker : blockers)
      world.removeEntity(blocker);
    world.tick();

    std::size_t maximumChecks = 0;
    for (int i = 0; i < 200; ++i) {
      manager.pump();
      maximumChecks = std::max(
          maximumChecks,
          manager.lastPumpSaveStatsForTest().candidateChecks);
      bool loaded = false;
      for (const ChunkTicketPos &position : positions)
        loaded = loaded || world.isChunkLoaded(position.x, position.z);
      if (!loaded)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    bool anyLoaded = false;
    for (const ChunkTicketPos &position : positions)
      anyLoaded = anyLoaded || world.isChunkLoaded(position.x, position.z);
    std::cout << "autosave dynamic-backlog max-checks=" << maximumChecks
              << " successes=" << store->successes() << std::endl;
    require(!anyLoaded &&
                store->successes() == static_cast<int>(positions.size()) &&
                maximumChecks <= 4,
            "dynamic retry backlog drains within the bounded pump budget");
    require(manager.close().complete,
            "dynamic-backlog fixture closes");
  }
}

void testInjectedStorePistonProgressMarksDirty() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{35, 0};
  const Pos pistonPos{position.x * 16, 0, position.z * 16};
  nbt::RootTag root = decodeChunkNbt(makeChunkNbt(position)).root;
  const BlockState moving =
      Blocks::MOVING_PISTON.defaultState().with("facing", "east");
  BlockPalettedContainer sec0(Blocks::STONE.defaultState().id());
  sec0.set(0, moving.id(), true);
  const SectionBlockPatchEntry movingPatch{0, std::move(sec0)};
  require(patchBlockSections(root, {&movingPatch, 1}).edited,
          "injected piston fixture terrain patches");
  const MovingPistonEntity piston{
      pistonPos.x, pistonPos.y, pistonPos.z, Blocks::STONE.defaultState(), 5,
      0.0f, true, false};
  std::string patchError;
  require(patchMovingPistonEntities(root, {&piston, 1}, patchError),
          patchError);
  store->setPayload(position, encodeChunkNbt(root));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.pistonEntityAt(pistonPos) != nullptr;
            }),
            "injected-store moving piston installs");
    const auto before = manager.lifecycleStatus(position);
    auto entity = world.pistonEntityAt(pistonPos);
    entity->progress = 0.25f;
    entity->progressO = 0.25f;
    world.setPistonEntity(pistonPos, entity);
    const auto after = manager.lifecycleStatus(position);
    require(before && after && after->dirtyVersion > before->dirtyVersion &&
                world.getBlock(pistonPos).name() == "minecraft:moving_piston" &&
                world.chunkTickCount(position.x, position.z) == 0,
            "BE-only change dirties the injected-store managed chunk");
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && store->successes() == 1 &&
                     status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "BE-only dirty version saves through RawChunkStore manager");
    const auto wrote = store->writes();
    DecodedChunk saved = decodeChunkNbt(wrote.back());
    require(wrote.size() == 1 && saved.movingPistons.size() == 1 &&
                saved.movingPistons[0].progressO == 0.25f,
            "BE-only save carries the updated progressO");
    std::cout << "moving_piston injected-store progressO="
              << saved.movingPistons[0].progressO << std::endl;
    require(manager.close().complete,
            "injected-store piston manager closes");
  }
  require(!world.observers().pistonEntityMutationObserver,
          "manager close detaches piston mutation observer");
}

void testFullBlockEntityUnloadReloadAndDirtyTracking() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos center{12, -5};
  const int baseX = center.x * 16;
  const int baseZ = center.z * 16;
  // Populate neighbor chunks so center reaches BlockTicking readiness with setPlayer.
  for (int dx = -4; dx <= 4; ++dx) {
    for (int dz = -4; dz <= 4; ++dz) {
      store->setPayload({center.x + dx, center.z + dz},
                        makeChunkNbt({center.x + dx, center.z + dz}));
    }
  }

  const Pos chestPos{baseX + 2, 1, baseZ + 2};
  const Pos hopperPos{baseX + 2, 2, baseZ + 2};
  const Pos compPos{baseX + 4, 1, baseZ + 5};
  const Pos signPos{baseX + 6, 1, baseZ + 2};

  // Seed initial chunk NBT with chest, hopper, comparator, and unknown sign.
  nbt::RootTag root = decodeChunkNbt(makeChunkNbt(center)).root;
  const auto cellIdx = [](Pos p) {
    return static_cast<std::uint16_t>(((p.y & 15) << 8) | ((p.z & 15) << 4) |
                                      (p.x & 15));
  };
  BlockPalettedContainer sec0(Blocks::STONE.defaultState().id());
  sec0.set(cellIdx(chestPos), Blocks::CHEST.defaultState().id(), true);
  sec0.set(cellIdx(hopperPos),
           Blocks::HOPPER.defaultState()
               .with("facing", "down")
               .with("enabled", "true")
               .id(),
           true);
  sec0.set(cellIdx(compPos), Blocks::COMPARATOR.defaultState().id(), true);
  sec0.set(cellIdx(signPos), Blocks::OAK_SIGN.defaultState().id(), true);
  const SectionBlockPatchEntry terrainPatch{0, std::move(sec0)};
  require(patchBlockSections(root, {&terrainPatch, 1}).edited,
          "full BE fixture terrain edits apply");

  auto initChest = std::make_shared<ChestBlockEntity>(chestPos, false);
  initChest->setItem(0, itemStack("minecraft:stone", 4));
  initChest->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  add(*initChest->extraNbt, "CustomName", string("\"Storage Vault\""));

  auto initHopper = std::make_shared<HopperBlockEntity>(hopperPos);
  initHopper->setItem(0, itemStack("minecraft:redstone", 2));
  initHopper->cooldownTime = 2;

  auto initComp = std::make_shared<ComparatorBlockEntity>(
      compPos, Blocks::COMPARATOR.defaultState(), 5);

  nbt::Tag signRaw = nbt::Tag::makeCompound();
  add(signRaw, "id", string("minecraft:sign"));
  add(signRaw, "x", number(3, signPos.x));
  add(signRaw, "y", number(3, signPos.y));
  add(signRaw, "z", number(3, signPos.z));
  add(signRaw, "is_waxed", number(1, 1));
  nbt::Tag frontText = nbt::Tag::makeCompound();
  add(frontText, "messages", list(8, {string("Keep Me"), string("Intact")}));
  add(signRaw, "front_text", std::move(frontText));
  // Batch 5：`sign` 已是强类型 `SignBlockEntity`。这里仍然用
  // `loadBlockEntityFromNbt` 构造，保证写盘的 NBT 与读回路径一致。
  // 注意夹具的 `front_text` 只有 2 行 messages（26.1 要求恰好 4 行），
  // 因此它会被整棵存进 `rawFallback` 并原样回写——断言的是**不丢数据**。
  auto initSign = blockEntityCast<SignBlockEntity>(
      loadBlockEntityFromNbt(signRaw, Blocks::OAK_SIGN.defaultState()));
  require(initSign != nullptr && initSign->isWaxed,
          "sign BE constructed from NBT");
  require(initSign->frontText.rawFallback &&
              initSign->frontText.rawFallback->get("messages")->asList().size() == 2,
          "sign malformed front_text kept verbatim");

  std::string beErr;
  require(patchBlockEntities(
              root,
              std::array<nbt::Tag, 4>{
                  saveBlockEntityWithId(*initChest),
                  saveBlockEntityWithId(*initHopper),
                  saveBlockEntityWithId(*initComp),
                  saveBlockEntityWithId(*initSign),
              },
              beErr),
          beErr);
  store->setPayload(center, encodeChunkNbt(root));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 2, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);

    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z);
            }),
            "chunk with chest/hopper/comparator/unknown sign loads");

    auto loadedChest = world.getBlockEntity<ChestBlockEntity>(chestPos);
    auto loadedHopper = world.getBlockEntity<HopperBlockEntity>(hopperPos);
    auto loadedComp = world.getBlockEntity<ComparatorBlockEntity>(compPos);
    auto loadedSign = world.getBlockEntity<SignBlockEntity>(signPos);
    require(loadedChest && loadedChest->getItem(0).count == 4 &&
                loadedChest->extraNbt &&
                loadedChest->extraNbt->get("CustomName") &&
                loadedChest->extraNbt->get("CustomName")->asStringView() ==
                    "\"Storage Vault\"",
            "initial chest items + CustomName restored");
    require(loadedHopper && loadedHopper->getItem(0).id() == "minecraft:redstone" &&
                loadedHopper->cooldownTime == 2,
            "initial hopper items + TransferCooldown restored");
    require(loadedComp && loadedComp->outputSignal == 5,
            "initial comparator OutputSignal restored");
    require(loadedSign && loadedSign->type == BlockEntityType::Sign &&
                loadedSign->isWaxed &&
                loadedSign->frontText.rawFallback &&
                loadedSign->frontText.rawFallback->get("messages")->asList().size() ==
                    2,
            "initial sign NBT restored");

    // Verify dirty tracking on ContainerBlockEntity::setChanged and setComparatorOutput.
    const auto dirty0 = manager.lifecycleStatus(center)->dirtyVersion;
    loadedChest->setItem(1, itemStack("minecraft:diamond", 9));
    loadedChest->setChanged(world);
    const auto dirty1 = manager.lifecycleStatus(center)->dirtyVersion;
    require(dirty1 > dirty0,
            "ContainerBlockEntity::setChanged marks owning chunk dirty");

    world.setComparatorOutput(compPos, 11);
    const auto dirty2 = manager.lifecycleStatus(center)->dirtyVersion;
    require(dirty2 > dirty1,
            "World::setComparatorOutput marks owning chunk dirty");

    // Save & unload cleanly without losing any BEs.
    manager.setForced(center, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(center.x, center.z);
            }),
            "modified chunk with containers/comparator/unknown BE saves and unloads");
    require(world.getBlockEntity(chestPos) == nullptr,
            "unloaded chunk clears world BE lookup");

    // Reload with player ticket so BlockTicking is active and verify lossless restoration + hopper ticking!
    manager.setPlayer(1, true, center);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z) &&
                     manager.tickReadiness(center).blockTicking;
            }),
            "chunk reloads with BlockTicking readiness");

    auto reloadedChest = world.getBlockEntity<ChestBlockEntity>(chestPos);
    auto reloadedHopper = world.getBlockEntity<HopperBlockEntity>(hopperPos);
    auto reloadedComp = world.getBlockEntity<ComparatorBlockEntity>(compPos);
    auto reloadedSign = world.getBlockEntity<SignBlockEntity>(signPos);
    require(reloadedChest && reloadedChest->getItem(0).count == 4 &&
                reloadedChest->getItem(1).id() == "minecraft:diamond" &&
                reloadedChest->getItem(1).count == 9 &&
                reloadedChest->extraNbt &&
                reloadedChest->extraNbt->get("CustomName") &&
                reloadedChest->extraNbt->get("CustomName")->asStringView() ==
                    "\"Storage Vault\"",
            "reloaded chest preserves modified items and CustomName");
    require(reloadedHopper && reloadedHopper->getItem(0).id() == "minecraft:redstone" &&
                reloadedHopper->getItem(0).count == 2 &&
                reloadedHopper->cooldownTime == 2,
            "reloaded hopper preserves items and cooldown");
    require(reloadedComp && reloadedComp->outputSignal == 11,
            "reloaded comparator preserves modified OutputSignal");
    require(reloadedSign && reloadedSign->type == BlockEntityType::Sign &&
                reloadedSign->isWaxed &&
                reloadedSign->frontText.rawFallback &&
                reloadedSign->frontText.rawFallback->get("messages")
                        ->asList()[0]
                        .asStringView() == "Keep Me",
            "reloaded sign preserves nested NBT");

    // Advance server ticks: restored hopper ticker must transfer items into chest!
    for (int t = 0; t < 10; ++t)
      manager.serverTick(true, true);
    require(reloadedChest->getItem(2).id() == "minecraft:redstone" &&
                reloadedChest->getItem(2).count == 2 &&
                reloadedHopper->isEmpty(),
            "restored hopper actively ticks after reload and transfers items to chest");

    // Unload again and verify the hopper-transferred items were saved!
    manager.removePlayer(1);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(center.x, center.z);
            }),
            "chunk saves hopper transfer results and unloads");
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z);
            }),
            "chunk reloads after hopper transfer");
    auto finalChest = world.getBlockEntity<ChestBlockEntity>(chestPos);
    auto finalHopper = world.getBlockEntity<HopperBlockEntity>(hopperPos);
    require(finalChest && finalChest->getItem(2).id() == "minecraft:redstone" &&
                finalChest->getItem(2).count == 2 &&
                finalHopper && finalHopper->isEmpty(),
            "hopper transfer persists across unload and reload");

    require(manager.close().complete,
            "full BE lifecycle manager closes cleanly");
  }
  require(!world.observers().blockEntityMutationObserver,
          "manager close detaches blockEntityMutationObserver");
}

void testRealMovingPistonLifecycle(
    const std::filesystem::path &sourceRegion,
    const std::filesystem::path &scratch) {
  const std::filesystem::path region = scratch / "moving-piston-region";
  std::filesystem::create_directories(region);
  for (const auto &entry : std::filesystem::directory_iterator(sourceRegion))
    if (entry.is_regular_file() && entry.path().extension() == ".mca")
      std::filesystem::copy_file(
          entry.path(), region / entry.path().filename(),
          std::filesystem::copy_options::overwrite_existing);

  const ChunkTicketPos chunk{-1, -1};
  const Pos head{-13, -58, -14};
  const Pos moved{-12, -58, -14};
  World world(-64, 320);
  {
    WorldChunkManager manager(world, region, 2, 10, knownEmptyEntityData);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 8;
    limits.maxSubmissions = 2;
    limits.maxInFlightSaves = 2;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);

    const Ticket loadingOnly(ticket_types::PlayerLoading,
                             TicketSourceManager::PlayerLoadingLevel);
    const std::array<TicketOperation, 1> addLoading{
        TicketOperation::add(chunk, loadingOnly)};
    TicketSystemUpdate loadOnly =
        manager.ticketSources().tickets().applyBatch(addLoading);
    manager.applyTicketUpdate(loadOnly);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(chunk.x, chunk.z) &&
                     world.pistonEntityCount() == 2;
            }),
            "official moving-piston chunk installs compact block entities");
    require(world.pistonEntityAt(head) != nullptr &&
                world.pistonEntityAt(moved) != nullptr &&
                world.getBlock(head).name() == "minecraft:moving_piston" &&
                world.getBlock(moved).name() == "minecraft:moving_piston",
            "official moving-piston terrain and BE positions pair exactly");
    const ChunkTickReadiness noSimulation = manager.tickReadiness(chunk);
    require(!noSimulation.blockTicking,
            "loading-only chunk lacks simulation-neighborhood readiness; "
            "loading=" + std::to_string(noSimulation.loadingLevel) +
                " simulation=" + std::to_string(noSimulation.simulationLevel));
    manager.serverTick(true, true);
    require(world.pistonEntityAt(head)->progress == 0.0f &&
                world.pistonEntityAt(moved)->progress == 0.0f,
            "moving-piston ticker does not advance without simulation readiness");

    const std::array<TicketOperation, 1> removeLoadingOperation{
        TicketOperation::remove(chunk, loadingOnly)};
    TicketSystemUpdate removeLoading =
        manager.ticketSources().tickets().applyBatch(removeLoadingOperation);
    manager.applyTicketUpdate(removeLoading);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(chunk.x, chunk.z);
            }),
            "unmodified official piston fixture evicts cleanly");
    manager.setPlayer(1, true, chunk);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(chunk.x, chunk.z) &&
                     manager.tickReadiness(chunk).blockTicking;
            }),
            "simulation ticket installs the ready neighborhood");
    manager.serverTick(true, true);
    require(world.pistonEntityAt(head) != nullptr &&
                world.pistonEntityAt(moved) != nullptr &&
                world.pistonEntityAt(head)->progress == 0.5f &&
                world.pistonEntityAt(moved)->progress == 0.5f,
            "ready piston ticker advances both active entities in order");
    const bool midSaved = waitManager(manager, [&] {
      const auto status = manager.lifecycleStatus(chunk);
      return status && status->dirtyVersion <= status->savedDirtyVersion;
    });
    const auto midStatus = manager.lifecycleStatus(chunk);
    require(midSaved,
            "mid-motion piston snapshot saves: state=" +
                std::to_string(midStatus ? static_cast<int>(midStatus->state)
                                         : -1) +
                " dirty=" +
                std::to_string(midStatus ? midStatus->dirtyVersion : 0) +
                " saved=" +
                std::to_string(midStatus ? midStatus->savedDirtyVersion : 0) +
                " detail=" +
                (midStatus ? midStatus->detail : std::string{"missing"}));
    manager.removePlayer(1);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(chunk.x, chunk.z);
            }),
            "mid-motion piston chunk unloads after saving");

    DecodedChunk mid = decodeChunkAt(region, chunk.x, chunk.z);
    require(mid.status == DecodeStatus::Ok &&
                !mid.hasUnsupportedBlockEntities &&
                mid.movingPistons.size() == 2 &&
                mid.movingPistons[0].progressO == 0.0f &&
                mid.movingPistons[1].progressO == 0.0f,
            "disk contains both moving piston records at saved progressO");
    const auto midCopy = scratch / "moving-piston-mid";
    std::filesystem::create_directories(midCopy);
    std::filesystem::copy_file(
        region / "r.-1.-1.mca", midCopy / "r.-1.-1.mca",
        std::filesystem::copy_options::overwrite_existing);

    manager.setForced(chunk, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(chunk.x, chunk.z) &&
                     world.pistonEntityCount() == 2 &&
                     world.pistonEntityAt(head)->progress == 0.0f;
            }),
            "restart-equivalent load restores progress from progressO");
    manager.setPlayer(1, true, chunk);
    require(waitManager(manager, [&] {
              return manager.tickReadiness(chunk).blockTicking;
            }),
            "reloaded piston regains simulation readiness");
    manager.serverTick(true, true);
    require(world.pistonEntityAt(head)->progress == 0.5f,
            "restored piston advances its first half-step");
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(chunk);
              return status && status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "restored mid-step saves");
    manager.serverTick(true, true);
    require(world.pistonEntityAt(head) != nullptr &&
                world.pistonEntityAt(head)->progress == 1.0f &&
                world.pistonEntityAt(moved)->progress == 1.0f,
            "restored piston reaches progress 1 before completion tick");
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(chunk);
              return status && status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "progress-1 piston snapshot saves");
    manager.serverTick(true, true);
    require(world.pistonEntityAt(head) == nullptr &&
                world.pistonEntityAt(moved) == nullptr &&
                world.getBlock(head).name() == "minecraft:piston_head" &&
                world.getBlock(moved).name() == "minecraft:stone",
            "next restored piston tick completes into final blocks; "
            "remaining=" + std::to_string(world.pistonEntityCount()) +
                " head=" + world.getBlock(head).name() +
                " moved=" + world.getBlock(moved).name());
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(chunk);
              return status && status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "completed piston removal saves in the same terrain version");
    manager.removePlayer(1);
    manager.setForced(chunk, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(chunk.x, chunk.z);
            }),
            "completed piston chunk unloads");
    DecodedChunk completed = decodeChunkAt(region, chunk.x, chunk.z);
    require(completed.status == DecodeStatus::Ok &&
                completed.movingPistons.empty() &&
                !completed.hasUnsupportedBlockEntities,
            "completed disk chunk has no stale moving-piston block entities");
    std::cout << "moving_piston mid_records=" << mid.movingPistons.size()
              << " completed_records=" << completed.movingPistons.size()
              << std::endl;
    require(manager.close().complete,
            "moving-piston lifecycle shutdown completes");
  }
}

entity_codec::ItemEntityData itemAt(const ChunkTicketPos &chunk,
                                        std::array<std::int32_t, 4> uuid,
                                        double x, double z) {
  entity_codec::ItemEntityData item;
  item.uuid = uuid;
  item.pos = {x, 1.5, z};
  item.motion = {0.0, 0.0, 0.0};
  item.rotation = {0.0f, 0.0f};
  item.age = 17;
  item.pickupDelay = 200;
  item.health = 5;
  item.itemId = "minecraft:stone";
  item.itemCount = 3;
  (void)chunk;
  return item;
}

void testLifecycleHistoryReclaimed() {
  auto terrain = std::make_shared<FakeStore>();
  const ChunkTicketPos center{1600, -1600};
  terrain->setPayload(center, makeChunkNbt(center));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData);
    for (int i = 0; i < 96; ++i) {
      const ChunkTicketPos position{1800 + i, -1800};
      manager.setForced(position, false);
    }
    require(manager.lifecycleCoordinateCountForTest() == 0,
            "historical no-demand changes create no lifecycle coordinates");
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z);
            }),
            "history fixture reaches Resident");
    require(manager.lifecycleCoordinateCountForTest() == 1,
            "resident history has one coordinate token");
    const std::uint64_t firstEpoch =
        manager.lifecycleStatus(center)->epoch;
    manager.setForced(center, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(center.x, center.z);
            }),
            "history fixture actually unloads");
    require(manager.lifecycleCoordinateCountForTest() == 0,
            "real unload releases its lifecycle coordinate token");
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z);
            }),
            "same coordinate demand reloads");
    require(manager.lifecycleCoordinateCountForTest() == 1 &&
                manager.lifecycleStatus(center) &&
                manager.lifecycleStatus(center)->epoch > firstEpoch,
            "reload starts a newer lifecycle generation");
    manager.setForced(center, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(center.x, center.z) &&
                     manager.lifecycleCoordinateCountForTest() == 0;
            }),
            "second unload releases the new lifecycle generation");
    require(manager.close().complete, "lifecycle history manager closes");
    std::cout << "lifecycle_history unload_clear=1 no_demand_no_entry=1"
              << std::endl;
  }
}

void testTntAndItemShareEntityStoreLifecycle() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos position{-103, 71};
  terrain->setPayload(position, makeChunkNbt(position));
  const auto item = itemAt(position, {51, 52, 53, 54},
                           position.x * 16 + 2.0,
                           position.z * 16 + 2.0);
  entity_codec::TntEntityData tnt;
  tnt.uuid = {61, 62, 63, 64};
  tnt.pos = {position.x * 16 + 3.0, 2.0, position.z * 16 + 3.0};
  tnt.motion = {0.0, 0.0, 0.0};
  tnt.rotation = {0.0f, 0.0f};
  tnt.fuse = 47;
  tnt.explosionPower = 6.5f;
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(position.x, position.z);
  const std::array mixedRecords{entity_codec::EntityRecord{tnt},
                                 entity_codec::EntityRecord{item}};
  require(entity_codec::patchEntitySequence(root, mixedRecords, error), error);
  entities->setPayload(position, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(position, true);
    const auto rngBefore = [&] {
      auto probe = world.random;
      return probe.nextLong();
    }();
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.entities.size() == 2;
            }),
            "item and tnt install from one compact record");
    const auto rngAfter = [&] {
      auto probe = world.random;
      return probe.nextLong();
    }();
    require(rngBefore == rngAfter,
            "managed tnt load does not consume World random");
    require(world.chunkEntityOrderForTest(position.x, position.z) ==
                std::vector<std::array<std::int32_t, 4>>{
                    tnt.uuid, item.uuid},
            "mixed install keeps TNT before the following item");
    require(manager.entityPositionLedgerSizeForTest() == 2,
            "mixed install indexes both entity UUIDs");
    PrimedTnt *loadedTnt = nullptr;
    for (const auto &entity : world.entities) {
      if (auto *candidate = dynamic_cast<PrimedTnt *>(entity.get()))
        loadedTnt = candidate;
    }
    require(loadedTnt && loadedTnt->uuid == tnt.uuid &&
                loadedTnt->fuse == 47 &&
                loadedTnt->explosionPower == 6.5f,
            "managed tnt retains fuse and UUID");
    loadedTnt->fuse = 18;
    loadedTnt->setDeltaMovement(0.25, -0.5, 0.125);
    // This follows the same public managed movement hook used by a real tick;
    // the TNT record itself does not have an item-specific age counter.
    const Vec3 tntPosition = loadedTnt->position;
    world.observers().managedEntityMutationObserver(*loadedTnt, tntPosition,
                                                    false);
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "mixed item/tnt snapshot saves");
    const auto writes = entities->writes();
    require(!writes.empty(), "mixed entity payload was written");
    const auto saved = entity_codec::decodeEntityChunk(writes.back());
    require(saved.status == entity_codec::DecodeStatus::Ok &&
                saved.records.size() == 2 &&
                std::holds_alternative<entity_codec::TntEntityData>(
                    saved.records[0].payload) &&
                entity_codec::recordUuid(saved.records[0]) == tnt.uuid &&
                std::holds_alternative<entity_codec::ItemEntityData>(
                    saved.records[1].payload) &&
                entity_codec::recordUuid(saved.records[1]) == item.uuid &&
                tntsOf(saved)[0].fuse == 18 &&
                tntsOf(saved)[0].motion ==
                    std::array<double, 3>{.25, -.5, .125},
            "mixed payload preserves order, item and live tnt state");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "mixed entity chunk unloads");
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.entities.size() == 2;
            }),
            "mixed entity chunk reloads");
    PrimedTnt *reloadedTnt = nullptr;
    for (const auto &entity : world.entities) {
      if (auto *candidate = dynamic_cast<PrimedTnt *>(entity.get()))
        reloadedTnt = candidate;
    }
    require(reloadedTnt && reloadedTnt->uuid == tnt.uuid &&
                reloadedTnt->fuse == 18 &&
                reloadedTnt->deltaMovement.x == .25 &&
                reloadedTnt->deltaMovement.y == -.5 &&
                reloadedTnt->deltaMovement.z == .125,
            "reloaded tnt retains UUID, fuse and motion");
    auto tntShared = std::find_if(
        world.entities.begin(), world.entities.end(), [](const auto &entity) {
          return dynamic_cast<PrimedTnt *>(entity.get()) != nullptr;
        });
    require(tntShared != world.entities.end(),
            "reloaded tnt remains live");
    (*tntShared)->discard();
    world.tickEntities();
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto data = entities->payload(position);
              if (!data)
                return false;
              const auto decoded = entity_codec::decodeEntityChunk(*data);
              return decoded.status == entity_codec::DecodeStatus::Ok &&
                     tntsOf(decoded).empty();
            }),
            "tnt disappearance persists no tnt record");
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "tnt disappearance/unload completes");
    require(manager.entityPositionLedgerSizeForTest() == 0,
            "mixed TNT/item unload clears both UUID ledger entries");
    require(manager.close().complete, "mixed item/tnt manager closes");
    std::cout << "tnt_entity mixed_install=1 rng_unchanged=1 saved_fuse=18 "
               "reload=1 disappearance=1 order=1 ledger_clear=1"
              << std::endl;
  }
}

void testFallingBlockEntityStoreLifecycle() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos target{-113, 77};
  const ChunkTicketPos neighbor{-110, 77};
  terrain->setPayload(target, makeFallingChunkNbt(target));
  terrain->setPayload(neighbor, makeChunkNbt(neighbor));

  entity_codec::ItemEntityData item = itemAt(
      target, {71, 72, 73, 74}, target.x * 16 + 2.0, target.z * 16 + 2.0);
  entity_codec::FallingBlockEntityData falling;
  falling.uuid = {81, 82, 83, 84};
  falling.pos = {target.x * 16 + 4.5, 20.0, target.z * 16 + 4.5};
  falling.motion = {0.125, -0.04, 0.0625};
  falling.rotation = {0.0f, 0.0f};
  falling.time = 3;
  falling.dropItem = false;
  falling.cancelDrop = false;
  entity_codec::TntEntityData tnt;
  tnt.uuid = {91, 92, 93, 94};
  tnt.pos = {target.x * 16 + 6.5, 2.0, target.z * 16 + 6.5};
  tnt.motion = {0.0, 0.0, 0.0};
  tnt.rotation = {0.0f, 0.0f};
  tnt.fuse = 1000;
  nbt::RootTag root = entity_codec::emptyEntityRoot(target.x, target.z);
  const std::array records{entity_codec::EntityRecord{item},
                           entity_codec::EntityRecord{falling},
                           entity_codec::EntityRecord{tnt}};
  std::string error;
  require(entity_codec::patchEntitySequence(root, records, error), error);
  entities->setPayload(target, entity_codec::encodeEntityChunk(root));

  entity_codec::ItemEntityData resident =
      itemAt(neighbor, {101, 102, 103, 104}, neighbor.x * 16 + 1.0,
             neighbor.z * 16 + 1.0);
  nbt::RootTag residentRoot =
      entity_codec::emptyEntityRoot(neighbor.x, neighbor.z);
  const std::array residentRecord{entity_codec::EntityRecord{resident}};
  require(entity_codec::patchEntitySequence(residentRoot, residentRecord,
                                             error),
          error);
  entities->setPayload(neighbor,
                       entity_codec::encodeEntityChunk(residentRoot));
  seedNeighborhood(terrain, target, 3);
  terrain->setPayload(target, makeFallingChunkNbt(target));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 32;
    limits.maxSubmissions = 4;
    limits.maxInFlightSaves = 4;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(target, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(target.x, target.z) &&
                     world.entities.size() >= 3;
            }),
            "interleaved item/falling/tnt records install in one chunk");
    const FallingBlockEntity *initialFalling = nullptr;
    for (const auto &entity : world.entities)
      if (const auto *candidate =
              dynamic_cast<const FallingBlockEntity *>(entity.get());
          candidate && candidate->uuid == falling.uuid)
        initialFalling = candidate;
    require(initialFalling &&
                initialFalling->deltaMovement.x == falling.motion[0] &&
                initialFalling->deltaMovement.y == falling.motion[1] &&
                initialFalling->deltaMovement.z == falling.motion[2] &&
                initialFalling->deltaMovement.x != 0.0 &&
                initialFalling->deltaMovement.y != 0.0 &&
                initialFalling->deltaMovement.z != 0.0,
            "initial falling block install restores all motion axes");
    manager.setForced(neighbor, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(neighbor.x, neighbor.z) &&
                     world.entities.size() >= 4;
            }),
            "neighboring resident entity chunk loads independently");
    for (int dx = -2; dx <= 2; ++dx)
      for (int dz = -2; dz <= 2; ++dz)
        if (dx != 0 || dz != 0)
          manager.setForced({target.x + dx, target.z + dz}, true);
    require(world.chunkEntityOrderForTest(target.x, target.z) ==
                std::vector<std::array<std::int32_t, 4>>{
                    item.uuid, falling.uuid, tnt.uuid},
            "manager preserves item/falling/tnt order");
    require(manager.entityPositionLedgerSizeForTest() >= 3,
            "resident entity chunks have UUID ledger entries");

    manager.setPlayer(1, true, target);
    const bool becameEntityTicking = waitManager(manager, [&] {
      return manager.tickReadiness(target).entityTicking;
    });
    const auto readiness = manager.tickReadiness(target);
    require(becameEntityTicking,
            "falling block chunk becomes entity-ticking: loading=" +
                std::to_string(readiness.loadingLevel) + " simulation=" +
                std::to_string(readiness.simulationLevel) + " ready=" +
                std::to_string(readiness.entityDataReady));
    for (int i = 0; i < 8; ++i) {
      manager.serverTick(true, true);
      manager.pump();
    }
    manager.removePlayer(1);
    bool savedInFlight = false;
    for (int i = 0; i < 100 && !savedInFlight; ++i) {
      manager.serverTick(false, true);
      manager.pump();
      manager.retrySave(target);
      const auto status = manager.lifecycleStatus(target);
      savedInFlight =
          status && status->dirtyVersion <= status->savedDirtyVersion;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto inFlightStatus = manager.lifecycleStatus(target);
    require(savedInFlight,
            "falling block in-flight state saves: dirty=" +
                std::to_string(inFlightStatus ? inFlightStatus->dirtyVersion : 0) +
                " saved=" +
                std::to_string(inFlightStatus
                                   ? inFlightStatus->savedDirtyVersion
                                   : 0) +
                " blocker=" + (manager.managedStatus(target)
                                   ? manager.managedStatus(target)->blocker
                                   : std::string{"missing"}) +
                " error=" + (manager.managedStatus(target)
                                 ? manager.managedStatus(target)->error
                                 : std::string{"missing"}) +
                " state=" +
                std::to_string(inFlightStatus
                                   ? static_cast<int>(inFlightStatus->state)
                                   : -1));

    manager.removePlayer(1);
    for (int dx = -2; dx <= 2; ++dx)
      for (int dz = -2; dz <= 2; ++dz)
        if (dx != 0 || dz != 0)
          manager.setForced({target.x + dx, target.z + dz}, false);
    manager.setForced(neighbor, true);
    manager.setForced(target, false);
    const bool targetUnloadedResidentNeighbor = waitManager(manager, [&] {
      return !world.isChunkLoaded(target.x, target.z) &&
             world.isChunkLoaded(neighbor.x, neighbor.z) &&
             manager.entityPositionLedgerSizeForTest() == 1;
    });
    require(targetUnloadedResidentNeighbor,
            "falling block unload leaves the neighboring chunk resident: "
            "target_loaded=" +
                std::to_string(world.isChunkLoaded(target.x, target.z)) +
                " neighbor_loaded=" +
                std::to_string(world.isChunkLoaded(neighbor.x, neighbor.z)) +
                " ledger=" +
                std::to_string(manager.entityPositionLedgerSizeForTest()) +
                " blocker=" +
                (manager.managedStatus(target)
                     ? manager.managedStatus(target)->blocker
                     : std::string{"missing"}) +
                " error=" +
                (manager.managedStatus(target)
                     ? manager.managedStatus(target)->error
                     : std::string{"missing"}));
    const auto midData = entities->payload(target);
    require(midData.has_value(), "falling block chunk remains on disk");
    const auto mid = entity_codec::decodeEntityChunk(*midData);
    const auto midFalling = [&] {
      for (const auto &record : mid.records)
        if (const auto *value =
                std::get_if<entity_codec::FallingBlockEntityData>(
                    &record.payload))
          return *value;
      return entity_codec::FallingBlockEntityData{};
    }();
    require(mid.status == entity_codec::DecodeStatus::Ok &&
                midFalling.uuid == falling.uuid && midFalling.time >= 4 &&
                midFalling.motion[0] != 0.0 &&
                midFalling.motion[1] != 0.0 &&
                midFalling.motion[2] != 0.0,
            "saved falling block keeps UUID, Time and all motion axes");

    manager.setForced(target, true);
    manager.setPlayer(1, true, target);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(target.x, target.z) &&
                     manager.tickReadiness(target).entityTicking &&
                     world.entities.size() == 4;
            }),
            "falling block reloads into the same resident world");
    FallingBlockEntity *reloadedFalling = nullptr;
    for (const auto &entity : world.entities)
      if (auto *candidate =
              dynamic_cast<FallingBlockEntity *>(entity.get()))
        reloadedFalling = candidate;
    require(reloadedFalling && reloadedFalling->uuid == falling.uuid &&
                reloadedFalling->deltaMovement.x == midFalling.motion[0] &&
                reloadedFalling->deltaMovement.y == midFalling.motion[1] &&
                reloadedFalling->deltaMovement.z == midFalling.motion[2] &&
                reloadedFalling->deltaMovement.x != 0.0 &&
                reloadedFalling->deltaMovement.y != 0.0 &&
                reloadedFalling->deltaMovement.z != 0.0,
            "reloaded falling block restores saved motion before its next tick");
    bool landed = false;
    for (int i = 0; i < 80 && !landed; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      for (int x = 0; x < 16 && !landed; ++x)
        for (int z = 0; z < 16 && !landed; ++z)
          landed =
              world.getBlock({target.x * 16 + x, 1, target.z * 16 + z})
                  .name() == "minecraft:sand";
    }
    require(landed, "falling sand continues after reload and lands");
    for (const auto &entity : world.entities)
      require(dynamic_cast<FallingBlockEntity *>(entity.get()) == nullptr,
              "landed falling block entity is gone");
    manager.removePlayer(1);
    bool landingSaved = false;
    for (int i = 0; i < 100 && !landingSaved; ++i) {
      manager.serverTick(false, true);
      manager.pump();
      manager.retrySave(target);
      const auto status = manager.lifecycleStatus(target);
      landingSaved =
          status && status->dirtyVersion <= status->savedDirtyVersion;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(landingSaved, "landing persists the removed falling block");
    manager.setForced(target, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(target.x, target.z) &&
                     manager.entityPositionLedgerSizeForTest() == 1;
            }),
            "landed falling block unload clears only its chunk ledger");
    const auto finalData = entities->payload(target);
    require(finalData.has_value(), "landed chunk entity data exists");
    const auto finalDecoded = entity_codec::decodeEntityChunk(*finalData);
    for (const auto &record : finalDecoded.records)
      require(!std::holds_alternative<entity_codec::FallingBlockEntityData>(
                  record.payload),
              "landed entity is not resurrected on disk");
    manager.setForced(target, false);
    manager.setForced(neighbor, false);
    for (int dx = -2; dx <= 2; ++dx)
      for (int dz = -2; dz <= 2; ++dz)
        if (dx != 0 || dz != 0)
          manager.setForced({target.x + dx, target.z + dz}, false);
    require(manager.close().complete, "falling block manager closes");
    std::cout << "falling_block mixed_order=1 unload_scoped=1 resume_land=1 "
                 "reload_no_revive=1 ledger_clear=1"
              << std::endl;
  }
}

void testUnsupportedFallingBlockDoesNotOverwrite() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos position{117, -93};
  terrain->setPayload(position, makeChunkNbt(position));
  entity_codec::FallingBlockEntityData falling;
  falling.uuid = {111, 112, 113, 114};
  falling.pos = {position.x * 16 + 2.0, 20.0,
                 position.z * 16 + 2.0};
  nbt::RootTag root = entity_codec::emptyEntityRoot(position.x, position.z);
  const std::array record{entity_codec::EntityRecord{falling}};
  std::string error;
  require(entity_codec::patchEntitySequence(root, record, error), error);
  nbt::Tag tileData = nbt::Tag::makeCompound();
  add(root.value.get("Entities")->asList()[0], "TileEntityData",
      std::move(tileData));
  const auto original = entity_codec::encodeEntityChunk(root);
  entities->setPayload(position, original);
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(position);
              return status && status->state == ChunkResidencyState::Failed;
            }),
            "unsupported TileEntityData fails the whole chunk install");
    manager.serverTick(true, true);
    manager.pump();
    require(entities->payload(position) == original,
            "unsupported falling block payload is not overwritten");
    require(!world.isChunkLoaded(position.x, position.z),
            "unsupported falling block does not create an empty chunk");
    manager.setForced(position, false);
    require(manager.close().complete,
            "unsupported falling block manager closes");
    std::cout << "falling_block tile_data=refused payload_unchanged=1"
              << std::endl;
  }
}

void testMinecartEntityStoreLifecycle() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos position{-131, 45};
  seedNeighborhood(terrain, position, 3);
  terrain->setPayload(position, makeChunkNbt(position));
  entity_codec::MinecartEntityData minecart;
  minecart.uuid = {121, 122, 123, 124};
  minecart.pos = {position.x * 16 + 4.5, 0.0625,
                  position.z * 16 + 4.5};
  minecart.motion = {0.125, 0.0, 0.0625};
  minecart.rotation = {90.0f, 0.0f};
  minecart.flipped = true;
  minecart.firstTick = false;
  nbt::RootTag root = entity_codec::emptyEntityRoot(position.x, position.z);
  const std::array record{entity_codec::EntityRecord{minecart}};
  std::string error;
  require(entity_codec::patchEntitySequence(root, record, error), error);
  entities->setPayload(position, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.entities.size() == 1;
            }),
            "empty minecart installs from its compact entity record");
    Minecart *loaded = nullptr;
    for (const auto &entity : world.entities)
      if (auto *candidate = dynamic_cast<Minecart *>(entity.get()))
        loaded = candidate;
    require(loaded && loaded->uuid == minecart.uuid &&
                loaded->deltaMovement.x == 0.125 && loaded->deltaMovement.y == 0.0 && loaded->deltaMovement.z == 0.0625 &&
                loaded->flipped && !loaded->isFirstTick(),
            "minecart install restores Motion and persisted flags");
    const Pos rail{position.x * 16 + 4, 0, position.z * 16 + 4};
    require(manager.setBlock(
                rail, defaultState("rail").with("shape", "east_west"), 3),
            "minecart fixture installs an east-west rail");
    bool railSnapshotSaved = false;
    for (int i = 0; i < 120 && !railSnapshotSaved; ++i) {
      manager.serverTick(false, true);
      manager.pump();
      manager.retrySave(position);
      const auto status = manager.lifecycleStatus(position);
      railSnapshotSaved =
          status && status->dirtyVersion <= status->savedDirtyVersion;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(railSnapshotSaved,
            "minecart and rail snapshot save: " +
                (manager.lifecycleStatus(position)
                     ? "dirty=" + std::to_string(manager.lifecycleStatus(position)->dirtyVersion) +
                           " saved=" + std::to_string(manager.lifecycleStatus(position)->savedDirtyVersion)
                     : std::string{"missing"}) +
                (manager.managedStatus(position)
                     ? " blocker=" + manager.managedStatus(position)->blocker +
                           " error=" + manager.managedStatus(position)->error
                     : std::string{"missing"}));
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z) &&
                     manager.entityPositionLedgerSizeForTest() == 0;
            }),
            "minecart unload clears its chunk ledger");
    const auto saved = entities->payload(position);
    require(saved.has_value(), "minecart entity slot remains on disk");
    const auto decoded = entity_codec::decodeEntityChunk(*saved);
    const auto carts = [&] {
      std::vector<entity_codec::MinecartEntityData> result;
      for (const auto &record : decoded.records)
        if (const auto *value =
                std::get_if<entity_codec::MinecartEntityData>(
                    &record.payload))
          result.push_back(*value);
      return result;
    }();
    require(decoded.status == entity_codec::DecodeStatus::Ok &&
                carts.size() == 1 && carts[0].uuid == minecart.uuid &&
                carts[0].firstTick == minecart.firstTick &&
                carts[0].flipped && carts[0].motion[0] != 0.0 &&
                carts[0].motion[2] != 0.0,
            "minecart save keeps UUID, flags and motion");

    for (int dx = -2; dx <= 2; ++dx)
      for (int dz = -2; dz <= 2; ++dz)
        if (dx != 0 || dz != 0)
          manager.setForced({position.x + dx, position.z + dz}, true);
    manager.setForced(position, true);
    manager.setPlayer(1, true, position);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     manager.tickReadiness(position).entityTicking;
            }),
            "reloaded minecart neighborhood is entity-ready");
    Minecart *reloaded = nullptr;
    for (const auto &entity : world.entities)
      if (auto *candidate = dynamic_cast<Minecart *>(entity.get()))
        reloaded = candidate;
    require(reloaded && reloaded->deltaMovement.x != 0.0 &&
                reloaded->deltaMovement.y == 0.0 &&
                reloaded->deltaMovement.z != 0.0,
            "reloaded minecart restores motion before its next tick");
    const Vec3 before = reloaded->position;
    for (int i = 0; i < 20; ++i) {
      manager.serverTick(true, true);
      manager.pump();
    }
    require(reloaded->position.x != before.x ||
                reloaded->position.z != before.z,
            "reloaded empty minecart continues running on its rail");
    bool runSaved = false;
    for (int i = 0; i < 120 && !runSaved; ++i) {
      manager.serverTick(false, true);
      manager.pump();
      manager.retrySave(position);
      const auto status = manager.lifecycleStatus(position);
      runSaved = status && status->dirtyVersion <= status->savedDirtyVersion;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(runSaved, "minecart rail run persists before unload");
    manager.removePlayer(1);
    for (int dx = -2; dx <= 2; ++dx)
      for (int dz = -2; dz <= 2; ++dz)
        if (dx != 0 || dz != 0)
          manager.setForced({position.x + dx, position.z + dz}, false);
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z) &&
                     manager.entityPositionLedgerSizeForTest() == 0;
            }),
            "minecart final unload clears its ledger");
    require(manager.close().complete, "minecart manager closes");
    std::cout << "minecart empty_install=1 motion=1 rail_run=1 reload=1 "
                 "ledger_clear=1"
              << std::endl;
  }
}

void testInjectedItemSaveFailureKeepsResident() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos position{45, 0};
  terrain->setPayload(position, makeChunkNbt(position));
  const std::array<std::int32_t, 4> uuid{
      1, 2, 3, 9001};
  const auto item = itemAt(position, uuid, position.x * 16 + 1.25,
                           position.z * 16 + 1.75);
  nbt::RootTag entityRoot =
      entity_codec::emptyEntityRoot(position.x, position.z);
  std::string error;
  require(entity_codec::patchEntityItems(entityRoot, {&item, 1}, {}, error),
          error);
  entities->setPayload(position, entity_codec::encodeEntityChunk(entityRoot));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::seconds(10);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.entities.size() == 1;
            }),
            "injected item entity installs");
    auto loaded = std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(loaded && loaded->uuid == uuid,
            "injected item preserves persisted UUID");
    loaded->age = 25;
    require(manager.setBlock({position.x * 16, 0, 0},
                             Blocks::AIR.defaultState()),
            "item save fixture has a dirty terrain version");
    entities->failNextWrites(1);
    manager.setForced(position, false);
    const bool failedResident = waitManager(manager, [&] {
      const auto status = manager.lifecycleStatus(position);
      return status && status->state == ChunkResidencyState::Resident &&
             status->failure == ChunkLoadFailure::Io &&
             status->dirtyVersion > status->savedDirtyVersion &&
             world.isChunkLoaded(position.x, position.z) &&
             world.entities.size() == 1;
    });
    const auto failedStatus = manager.lifecycleStatus(position);
    require(failedResident,
            "entity write failure keeps the dirty item chunk resident; "
            "state=" + std::to_string(failedStatus
                                          ? static_cast<int>(failedStatus->state)
                                          : -1) +
                " failure=" +
                std::to_string(failedStatus
                                   ? static_cast<int>(failedStatus->failure)
                                   : -1) +
                " dirty=" +
                std::to_string(failedStatus ? failedStatus->dirtyVersion : 0) +
                " saved=" +
                std::to_string(failedStatus ? failedStatus->savedDirtyVersion
                                           : 0) +
                " detail=" +
                (failedStatus ? failedStatus->detail : std::string{"missing"}) +
                " entity_writes=" + std::to_string(entities->writeCalls()) +
                " entity_successes=" + std::to_string(entities->successes()));
    require(entities->successes() == 0,
            "failed entity write did not claim success");
    const auto beforeRetry = manager.managedStatus(position);
    const bool retryStarted = manager.retrySave(position);
    require(retryStarted,
            "item entity save can be retried; state=" +
                std::to_string(beforeRetry
                                   ? static_cast<int>(
                                         beforeRetry->lifecycle.state)
                                   : -1) +
                " blocker=" +
                (beforeRetry ? beforeRetry->blocker : std::string{"missing"}) +
                " error=" +
                (beforeRetry ? beforeRetry->error : std::string{"missing"}));
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z) &&
                     entities->successes() == 1;
            }),
            "entity retry saves both regions before eviction");
    auto writes = entities->writes();
    require(writes.size() == 1,
            "one successful entity-region write was captured");
    const auto saved = entity_codec::decodeEntityChunk(writes.back());
    require(saved.status == entity_codec::DecodeStatus::Ok &&
                itemsOf(saved).size() == 1 && itemsOf(saved)[0].uuid == uuid &&
                itemsOf(saved)[0].age == 25,
            "retried entity payload preserves UUID and advanced age");
    std::cout << "item_entity failure_retry=1 age="
              << itemsOf(saved)[0].age << std::endl;
    require(manager.close().complete,
            "injected item failure fixture closes");
  }
}

void testCrossChunkItemMigrationPersistsOnce() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-54, -37};
  const ChunkTicketPos destination{-53, -37};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> movingUuid{41, 42, 43, 44};
  const std::array<std::int32_t, 4> existingUuid{51, 52, 53, 54};
  const auto moving =
      itemAt(source, movingUuid, source.x * 16 + 15.9,
             source.z * 16 + 2.5);
  const auto existing =
      itemAt(destination, existingUuid, destination.x * 16 + 2.25,
             destination.z * 16 + 2.75);
  std::string error;
  nbt::RootTag sourceRoot =
      entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(sourceRoot, {&moving, 1}, {}, error),
          error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(sourceRoot));
  nbt::RootTag destinationRoot =
      entity_codec::emptyEntityRoot(destination.x, destination.z);
  require(entity_codec::patchEntityItems(destinationRoot, {&existing, 1},
                                         {}, error),
          error);
  entities->setPayload(destination,
                       entity_codec::encodeEntityChunk(destinationRoot));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(source, true);
    manager.setForced(destination, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     world.isChunkLoaded(destination.x, destination.z) &&
                     world.entities.size() == 2;
            }),
            "negative-coordinate migration fixture installs both items");
    ItemEntity *movingEntity = nullptr;
    for (const auto &entity : world.entities) {
      auto *item = dynamic_cast<ItemEntity *>(entity.get());
      if (item && item->uuid == movingUuid) {
        movingEntity = item;
        break;
      }
    }
    require(movingEntity != nullptr, "moving item is live in fixture");
    entities->failNextWriteFor(source);
    world.moveEntityForManagedTest(
        *movingEntity,
        {destination.x * 16 + 3.1, 1.5, destination.z * 16 + 2.5});
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto target = entities->payload(destination);
              if (!target)
                return false;
              const auto decoded = entity_codec::decodeEntityChunk(*target);
              return decoded.status == entity_codec::DecodeStatus::Ok &&
                     itemsOf(decoded).size() == 2;
            }),
            "target entity save confirms migration and preserves old item");
    for (int i = 0;
         i < 100 && entities->activePositionalFailures(source) == 0; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto sourceAfterFailure = entities->payload(source);
    require(sourceAfterFailure &&
                itemsOf(entity_codec::decodeEntityChunk(
                            *sourceAfterFailure))
                        .size() == 1 &&
                entities->activePositionalFailures(source) == 1,
            "source entity failure leaves its item on disk");
    manager.setForced(source, false);
    manager.setForced(destination, false);
    const auto shutdown = manager.close();
    require(shutdown.complete,
            "target-unloaded source cleanup closes cleanly");
    require(!world.isChunkLoaded(destination.x, destination.z),
            "confirmed target is unloaded after ticket removal");
    const auto sourceCleared = entities->payload(source);
    require(sourceCleared &&
                itemsOf(entity_codec::decodeEntityChunk(*sourceCleared)).empty(),
            "source cleanup completes after target unload and write failure");
    require(manager.entityPositionLedgerSizeForTest() == 0,
            "unload clears the entity position ledger");
    std::cout << "item_entity migration negative=1 merged=1 source_cleared=1 "
                 "target_unloaded=1" << std::endl;
  }
}

void testMutualCrossChunkEntityCyclesCloseCleanly() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos chunkA{83, -27};
  const ChunkTicketPos chunkB{84, -27};
  const ChunkTicketPos chunkC{84, -26};
  seedNeighborhood(terrain, chunkA, 3);
  seedNeighborhood(terrain, chunkC, 3);
  const std::array<std::int32_t, 4> uuidAB{201, 202, 203, 204};
  const std::array<std::int32_t, 4> uuidBA{211, 212, 213, 214};
  const std::array<std::int32_t, 4> uuidBC{221, 222, 223, 224};
  const std::array<std::int32_t, 4> uuidCA{231, 232, 233, 234};

  const auto itemAB = itemAt(chunkA, uuidAB, chunkA.x * 16 + 15.5,
                             chunkA.z * 16 + 4.5);
  const auto itemBA = itemAt(chunkB, uuidBA, chunkB.x * 16 + 0.5,
                             chunkB.z * 16 + 4.5);
  const auto itemBC = itemAt(chunkB, uuidBC, chunkB.x * 16 + 8.5,
                             chunkB.z * 16 + 15.5);
  const auto itemCA = itemAt(chunkC, uuidCA, chunkC.x * 16 + 0.5,
                             chunkC.z * 16 + 0.5);
  std::string error;
  {
    nbt::RootTag rootA = entity_codec::emptyEntityRoot(chunkA.x, chunkA.z);
    require(entity_codec::patchEntityItems(rootA, {&itemAB, 1}, {}, error),
            error);
    entities->setPayload(chunkA, entity_codec::encodeEntityChunk(rootA));

    std::vector<entity_codec::ItemEntityData> itemsB{itemBA, itemBC};
    nbt::RootTag rootB = entity_codec::emptyEntityRoot(chunkB.x, chunkB.z);
    require(entity_codec::patchEntityItems(rootB, itemsB, {}, error), error);
    entities->setPayload(chunkB, entity_codec::encodeEntityChunk(rootB));

    nbt::RootTag rootC = entity_codec::emptyEntityRoot(chunkC.x, chunkC.z);
    require(entity_codec::patchEntityItems(rootC, {&itemCA, 1}, {}, error),
            error);
    entities->setPayload(chunkC, entity_codec::encodeEntityChunk(rootC));
  }

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setSaveOnlyOnUnload(true);
    manager.setForced(chunkA, true);
    manager.setForced(chunkB, true);
    manager.setForced(chunkC, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(chunkA.x, chunkA.z) &&
                     world.isChunkLoaded(chunkB.x, chunkB.z) &&
                     world.isChunkLoaded(chunkC.x, chunkC.z) &&
                     world.entities.size() == 4;
            }),
            "cycle fixture installs all 4 entities across chunks A, B, C");

    auto findByUuid = [&](const std::array<std::int32_t, 4> &id) {
      for (const auto &entity : world.entities) {
        if (auto *item = dynamic_cast<ItemEntity *>(entity.get());
            item && item->uuid == id)
          return item;
      }
      return static_cast<ItemEntity *>(nullptr);
    };
    ItemEntity *eAB = findByUuid(uuidAB);
    ItemEntity *eBA = findByUuid(uuidBA);
    ItemEntity *eBC = findByUuid(uuidBC);
    ItemEntity *eCA = findByUuid(uuidCA);
    require(eAB && eBA && eBC && eCA, "all 4 cycle entities are live");

    // Simultaneously create A <-> B and A -> B -> C -> A directed cycles.
    world.moveEntityForManagedTest(
        *eAB, {chunkB.x * 16 + 2.5, 1.5, chunkB.z * 16 + 4.5});
    world.moveEntityForManagedTest(
        *eBA, {chunkA.x * 16 + 2.5, 1.5, chunkA.z * 16 + 4.5});
    world.moveEntityForManagedTest(
        *eBC, {chunkC.x * 16 + 8.5, 1.5, chunkC.z * 16 + 2.5});
    world.moveEntityForManagedTest(
        *eCA, {chunkA.x * 16 + 8.5, 1.5, chunkA.z * 16 + 8.5});

    const auto shutdown = manager.close();
    require(shutdown.complete && shutdown.unsavedChunks.empty(),
            "mutual cross-chunk entity cycles close cleanly without deadlock");
  }

  // Reopen and verify exact entity conservation in destination chunks.
  World reopened(-64, 320);
  {
    WorldChunkManager manager(reopened, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(chunkA, true);
    manager.setForced(chunkB, true);
    manager.setForced(chunkC, true);
    require(waitManager(manager, [&] {
              return reopened.isChunkLoaded(chunkA.x, chunkA.z) &&
                     reopened.isChunkLoaded(chunkB.x, chunkB.z) &&
                     reopened.isChunkLoaded(chunkC.x, chunkC.z) &&
                     reopened.entities.size() == 4;
            }),
            "reopened cycle chunks preserve all 4 entities without loss or duplication");
    std::set<std::array<std::int32_t, 4>> reloadedIds;
    for (const auto &entity : reopened.entities)
      reloadedIds.insert(entity->uuid);
    require(reloadedIds.size() == 4 && reloadedIds.contains(uuidAB) &&
                reloadedIds.contains(uuidBA) && reloadedIds.contains(uuidBC) &&
                reloadedIds.contains(uuidCA),
            "all 4 entity UUIDs survive cyclic cross-chunk save and reload");
    require(manager.close().complete, "reopened cycle fixture closes cleanly");
    std::cout << "entity_persistence mutual_cycles=1 unsaved=0 conserved=4"
              << std::endl;
  }
}

void testCrossChunkItemMigrationReloadsOnce() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-59, -41};
  const ChunkTicketPos destination{-58, -41};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> uuid{71, 72, 73, 74};
  const auto item = itemAt(source, uuid, source.x * 16 + 15.9,
                           source.z * 16 + 1.5);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(source, true);
    manager.setForced(destination, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     world.isChunkLoaded(destination.x, destination.z) &&
                     world.entities.size() == 1;
            }),
            "reload migration fixture installs the item");
    ItemEntity *movingEntity = nullptr;
    for (const auto &entity : world.entities) {
      auto *candidate = dynamic_cast<ItemEntity *>(entity.get());
      if (candidate && candidate->uuid == uuid) {
        movingEntity = candidate;
        break;
      }
    }
    require(movingEntity != nullptr, "reload migration item is live");
    world.moveEntityForManagedTest(
        *movingEntity,
        {destination.x * 16 + 0.5, 1.5, destination.z * 16 + 1.5});
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto destinationData = entities->payload(destination);
              return destinationData &&
                     itemsOf(entity_codec::decodeEntityChunk(
                                 *destinationData))
                             .size() == 1;
            }),
            "target receives the moved item before reload");
    bool sourceEmptied = false;
    for (int i = 0; i < 100 && !sourceEmptied; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      const auto sourceData = entities->payload(source);
      sourceEmptied =
          sourceData &&
          itemsOf(entity_codec::decodeEntityChunk(*sourceData)).empty();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(sourceEmptied, "source empties before reload");
    manager.setForced(source, false);
    manager.setForced(destination, false);
    const auto shutdown = manager.close();
    require(shutdown.complete, "reload migration fixture closes cleanly");
  }
  {
    World reopened(-64, 320);
    WorldChunkManager manager(reopened, terrain, 2, 10,
                              knownEmptyEntityData, entities);
    manager.setForced(source, true);
    manager.setForced(destination, true);
    require(waitManager(manager, [&] {
              return reopened.isChunkLoaded(source.x, source.z) &&
                     reopened.isChunkLoaded(destination.x, destination.z) &&
                     reopened.entities.size() == 1;
            }),
            "reopened chunks contain exactly one migrated item");
    const auto *loaded = dynamic_cast<ItemEntity *>(reopened.entities[0].get());
    require(loaded && loaded->uuid == uuid,
            "reopened migrated item keeps its UUID");
    manager.setForced(source, false);
    manager.setForced(destination, false);
    require(waitManager(manager, [&] {
              return !reopened.isChunkLoaded(source.x, source.z) &&
                     !reopened.isChunkLoaded(destination.x, destination.z);
            }),
            "reopened migrated chunks evict");
    require(manager.close().complete, "reopened migration fixture closes");
    std::cout << "item_entity migration reload=1 uuid_preserved=1"
              << std::endl;
  }
}

void testManagedEntityTickDetectsExternalSectionMove() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-79, 37};
  const ChunkTicketPos destination{-78, 37};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> uuid{111, 112, 113, 114};
  const auto item =
      itemAt(source, uuid, source.x * 16 + 2.0, source.z * 16 + 2.0);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setPlayer(1, true, source);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     manager.tickReadiness(source).entityTicking &&
                     world.entities.size() == 1;
            }),
            "real-tick migration fixture becomes entity tick ready");
    auto moving =
        std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(moving && moving->uuid == uuid,
            "real-tick migration item is live");
    moving->setPos(destination.x * 16 + 0.5, 64.0,
                   destination.z * 16 + 0.5);
    moving->deltaMovement = {};
    world.tickEntities();
    const ChunkTicketPos movedTo{
        static_cast<int>(std::floor(moving->position.x)) >> 4,
        static_cast<int>(std::floor(moving->position.z)) >> 4};
    require(movedTo == destination,
            "real entity tick leaves item in destination chunk");
    bool persisted = false;
    for (int i = 0; i < 100; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      const auto destinationData = entities->payload(destination);
      const auto sourceData = entities->payload(source);
      persisted =
          destinationData &&
          itemsOf(entity_codec::decodeEntityChunk(*destinationData)).size() == 1 &&
          sourceData &&
          itemsOf(entity_codec::decodeEntityChunk(*sourceData)).empty();
      if (persisted)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(persisted,
            "real tick external move reaches target-first migration");
    require(manager.close().complete,
            "real-tick migration shutdown completes");
    std::cout << "item_entity migration real_tick=1 target_first=1"
              << std::endl;
  }
}

void testCrossChunkItemMigrationIgnoresStaleTargetAck() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos first{-91, 45};
  const ChunkTicketPos second{-90, 45};
  const ChunkTicketPos third{-89, 45};
  seedNeighborhood(terrain, first, 4);
  const std::array<std::int32_t, 4> uuid{121, 122, 123, 124};
  const auto item = itemAt(first, uuid, first.x * 16 + 15.9,
                           first.z * 16 + 1.5);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(first.x, first.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(first, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(first, true);
    manager.setForced(second, true);
    manager.setForced(third, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(first.x, first.z) &&
                     world.isChunkLoaded(second.x, second.z) &&
                     world.isChunkLoaded(third.x, third.z) &&
                     world.entities.size() == 1;
            }),
            "multi-hop migration fixture installs");
    auto moving =
        std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(moving && moving->uuid == uuid,
            "multi-hop migration item is live");
    entities->setBlockWrites(true);
    world.moveEntityForManagedTest(
        *moving, {second.x * 16 + 0.5, 1.5, second.z * 16 + 1.5});
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(second);
              return status &&
                     status->state == ChunkResidencyState::Saving;
            }),
            "first destination write is in flight");
    world.moveEntityForManagedTest(
        *moving, {third.x * 16 + 0.5, 1.5, third.z * 16 + 1.5});
    entities->setBlockWrites(false);
    for (int i = 0; i < 100; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      const auto thirdData = entities->payload(third);
      const auto firstData = entities->payload(first);
      if (thirdData && itemsOf(entity_codec::decodeEntityChunk(*thirdData)).size() == 1 &&
          firstData && itemsOf(entity_codec::decodeEntityChunk(*firstData)).empty())
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto shutdown = manager.close();
    require(shutdown.complete,
            "stale acknowledgement multi-hop shuts down cleanly");
    const auto firstData = entities->payload(first);
    const auto secondData = entities->payload(second);
    const auto thirdData = entities->payload(third);
    require(firstData && itemsOf(entity_codec::decodeEntityChunk(*firstData)).empty(),
            "multi-hop clears the original source");
    require(!secondData || itemsOf(entity_codec::decodeEntityChunk(*secondData)).empty(),
            "stale intermediate target write is cleaned before release");
    require(thirdData && itemsOf(entity_codec::decodeEntityChunk(*thirdData)).size() == 1,
            "multi-hop persists the UUID only at the final target");
    std::cout << "item_entity migration stale_ack=0 multi_hop=1"
              << std::endl;
  }
}

void testManagedEntityVelocityCrossesChunkBoundary() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-84, 53};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> uuid{131, 132, 133, 134};
  const auto item =
      itemAt(source, uuid, source.x * 16 + 15.7, source.z * 16 + 7.5);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setPlayer(1, true, source);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     manager.tickReadiness(source).entityTicking &&
                     world.entities.size() == 1;
            }),
            "moving entity fixture becomes tick ready");
    auto moving =
        std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(moving && moving->uuid == uuid,
            "moving entity fixture has a UUID");
    moving->setPos(source.x * 16 + 15.7, 64.0,
                   source.z * 16 + 7.5);
    moving->deltaMovement = {1.0, 0.0, 0.0};
    moving->onGround = false;
    world.tickEntities();
    const ChunkTicketPos destination{
        static_cast<int>(std::floor(moving->position.x)) >> 4,
        static_cast<int>(std::floor(moving->position.z)) >> 4};
    require(destination.x == source.x + 1 && destination.z == source.z,
            "entity movement enters the next chunk");
    bool migrated = false;
    for (int i = 0; i < 100; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      const auto targetData = entities->payload(destination);
      const auto sourceData = entities->payload(source);
      migrated =
          targetData &&
          itemsOf(entity_codec::decodeEntityChunk(*targetData)).size() == 1 &&
          sourceData &&
          itemsOf(entity_codec::decodeEntityChunk(*sourceData)).empty();
      if (migrated)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(migrated, "entity velocity movement saves target before clearing source");
    require(manager.close().complete,
            "velocity migration shutdown completes");
    std::cout << "item_entity migration velocity_crossing=1" << std::endl;
  }
}

void testPistonMovesEntityAfterEntityTick() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-99, 61};
  const ChunkTicketPos destination{-98, 61};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> uuid{141, 142, 143, 144};
  const auto item = itemAt(source, uuid, source.x * 16 + 15.5,
                           source.z * 16 + 8.0);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setPlayer(1, true, source);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     world.isChunkLoaded(destination.x, destination.z) &&
                     manager.tickReadiness(source).entityTicking &&
                     manager.tickReadiness(source).blockTicking &&
                     world.entities.size() == 1;
            }),
            "piston movement fixture becomes tick ready");
    auto moving =
        std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(moving && moving->uuid == uuid,
            "piston movement item has the expected UUID");
    moving->setPos(source.x * 16 + 15.75, 64.0,
                   source.z * 16 + 8.0);
    // Model the real World::tick order: the entity has already ticked, then a
    // piston's Entity::move path executes before the manager can pump.
    world.tickEntities();
    moveEntityByPiston(world, Direction::East, *moving, 0.3, Direction::East);
    const ChunkTicketPos movedTo{
        static_cast<int>(std::floor(moving->position.x)) >> 4,
        static_cast<int>(std::floor(moving->position.z)) >> 4};
    require(movedTo == destination,
            "piston moves the entity after its own entity tick");
    manager.removePlayer(1);
    manager.setForced(destination, false);
    manager.setForced(source, false);
    bool migrated = false;
    for (int i = 0; i < 100; ++i) {
      manager.pump();
      const auto targetData = entities->payload(destination);
      const auto sourceData = entities->payload(source);
      migrated =
          targetData &&
          itemsOf(entity_codec::decodeEntityChunk(*targetData)).size() == 1 &&
          sourceData &&
          itemsOf(entity_codec::decodeEntityChunk(*sourceData)).empty();
      if (migrated)
        break;
      manager.serverTick(true, true);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(migrated,
            "piston movement is persisted before source eviction");
    require(manager.close().complete,
            "piston migration shutdown completes");
    std::cout << "item_entity migration piston_after_tick=1" << std::endl;
  }
}

void testCrossChunkItemMigrationReturnsToSource() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-67, 21};
  const ChunkTicketPos destination{-66, 21};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> uuid{91, 92, 93, 94};
  const auto item =
      itemAt(source, uuid, source.x * 16 + 15.9, source.z * 16 + 1.5);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(source, true);
    manager.setForced(destination, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     world.isChunkLoaded(destination.x, destination.z) &&
                     world.entities.size() == 1;
            }),
            "return-trip migration fixture installs");
    auto moving =
        std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(moving && moving->uuid == uuid,
            "return-trip item has the expected UUID");
    const Vec3 original = moving->position;
    world.moveEntityForManagedTest(
        *moving, {destination.x * 16 + 0.5, 1.5,
                  destination.z * 16 + 1.5});
    world.moveEntityForManagedTest(*moving, original);
    for (int i = 0; i < 30; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(manager.close().complete,
            "return-to-source migration is not permanently blocked");
    const auto sourceData = entities->payload(source);
    const auto destinationData = entities->payload(destination);
    require(sourceData &&
                itemsOf(entity_codec::decodeEntityChunk(*sourceData)).size() == 1 &&
                (!destinationData ||
                 itemsOf(entity_codec::decodeEntityChunk(*destinationData)).empty()),
            "return-to-source leaves exactly one persisted item");
    std::cout << "item_entity migration return_to_source=1" << std::endl;
  }
}

void testCrossChunkItemMigrationRemovedBeforeCommit() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-75, 33};
  const ChunkTicketPos destination{-74, 33};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> uuid{101, 102, 103, 104};
  const auto item =
      itemAt(source, uuid, source.x * 16 + 15.9, source.z * 16 + 1.5);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(source, true);
    manager.setForced(destination, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     world.isChunkLoaded(destination.x, destination.z) &&
                     world.entities.size() == 1;
            }),
            "pre-commit removal fixture installs item");
    auto moving =
        std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(moving && moving->uuid == uuid,
            "pre-commit removal item is live");
    world.moveEntityForManagedTest(
        *moving, {destination.x * 16 + 0.5, 1.5,
                  destination.z * 16 + 1.5});
    world.removeEntity(moving);
    world.tickEntities();
    for (int i = 0; i < 30; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto shutdown = manager.close();
    if (!shutdown.complete) {
      std::cerr << "removal-close unsaved=" << shutdown.unsavedChunks.size()
                << " fatal=" << shutdown.fatalError << std::endl;
      for (const auto &issue : shutdown.unsavedChunks)
        std::cerr << "removal-close issue " << issue.position.x << ','
                  << issue.position.z << " state=" << static_cast<int>(issue.state)
                  << " dirty=" << issue.dirtyVersion << " saved="
                  << issue.savedDirtyVersion << " " << issue.error << std::endl;
    }
    require(shutdown.complete,
            "pre-commit removal retries cleanly");
    const auto sourceData = entities->payload(source);
    const auto destinationData = entities->payload(destination);
    require(sourceData &&
                itemsOf(entity_codec::decodeEntityChunk(*sourceData)).empty() &&
                (!destinationData ||
                 itemsOf(entity_codec::decodeEntityChunk(*destinationData)).empty()),
            "pre-commit removal does not resurrect the item");
    std::cout << "item_entity migration removed_before_commit=1"
              << std::endl;
  }
}

void testCrossChunkItemMigrationFailureKeepsSource() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos source{-63, 4};
  const ChunkTicketPos destination{-62, 4};
  seedNeighborhood(terrain, source, 3);
  const std::array<std::int32_t, 4> uuid{61, 62, 63, 64};
  const auto item =
      itemAt(source, uuid, source.x * 16 + 15.9, source.z * 16 + 1.5);
  std::string error;
  nbt::RootTag root = entity_codec::emptyEntityRoot(source.x, source.z);
  require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
  entities->setPayload(source, entity_codec::encodeEntityChunk(root));
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(source, true);
    manager.setForced(destination, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(source.x, source.z) &&
                     world.isChunkLoaded(destination.x, destination.z) &&
                     world.entities.size() == 1;
            }),
            "failing migration source/target install");
    ItemEntity *movingEntity = nullptr;
    for (const auto &entity : world.entities) {
      auto *item = dynamic_cast<ItemEntity *>(entity.get());
      if (item && item->uuid == uuid) {
        movingEntity = item;
        break;
      }
    }
    require(movingEntity != nullptr, "failing migration item is live");
    entities->failNextWrites(1);
    world.moveEntityForManagedTest(
        *movingEntity,
        {destination.x * 16 + 0.1, 1.5, destination.z * 16 + 1.5});
    manager.serverTick(true, true);
    for (int i = 0; i < 30; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(entities->payload(source).has_value(),
            "target entity failure leaves source data on disk");
    require(manager.close().complete,
            "failed migration close retries and succeeds");
    require(entities->payload(source).has_value() ||
                entities->successes() >= 2,
            "close retains or retries source data");
    std::cout << "item_entity migration_failure=1 source_retained=1"
              << std::endl;
  }
}

void testDuplicateItemUuidRejectsSecondChunk() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos first{60, 0};
  const ChunkTicketPos second{61, 0};
  const std::array<std::int32_t, 4> uuid{9, 10, 11, 12};
  terrain->setPayload(first, makeChunkNbt(first));
  terrain->setPayload(second, makeChunkNbt(second));
  std::string error;
  for (const ChunkTicketPos &position : {first, second}) {
    nbt::RootTag root =
        entity_codec::emptyEntityRoot(position.x, position.z);
    const auto item = itemAt(
        position, uuid, position.x * 16 + 2.0, position.z * 16 + 2.0);
    require(entity_codec::patchEntityItems(root, {&item, 1}, {}, error), error);
    entities->setPayload(position,
                         entity_codec::encodeEntityChunk(root));
  }
  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(first, true);
    manager.setForced(second, true);
    require(waitManager(manager, [&] {
              if (world.entities.size() != 1)
                return false;
              const auto a = manager.lifecycleStatus(first);
              const auto b = manager.lifecycleStatus(second);
              return a && b &&
                     ((a->state == ChunkResidencyState::Resident &&
                       b->state == ChunkResidencyState::Failed) ||
                      (b->state == ChunkResidencyState::Resident &&
                       a->state == ChunkResidencyState::Failed));
            }),
            "duplicate item UUID permits only one chunk install");
    const auto firstStatus = manager.lifecycleStatus(first);
    const ChunkTicketPos failed =
        firstStatus && firstStatus->state == ChunkResidencyState::Failed
            ? first
            : second;
    require(manager.managedStatus(failed) &&
                manager.managedStatus(failed)->error.find("UUID") !=
                    std::string::npos,
            "duplicate item UUID reports an explicit install error");
    manager.setForced(first, false);
    manager.setForced(second, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(first.x, first.z) &&
                     !world.isChunkLoaded(second.x, second.z);
            }),
            "duplicate-UUID fixture unloads its one installed chunk");
    require(manager.close().complete,
            "duplicate-UUID fixture closes");
    std::cout << "item_entity duplicate_uuid_rejected=1" << std::endl;
  }
}

void testRealItemEntityLifecycle(
    const std::filesystem::path &sourceWorld,
    const std::filesystem::path &scratch) {
  const auto sourceDimension =
      sourceWorld / "dimensions" / "minecraft" / "overworld";
  const auto base = scratch / "item-world";
  const auto region = base / "region";
  const auto entities = base / "entities";
  std::filesystem::create_directories(region);
  std::filesystem::create_directories(entities);
  for (const auto &entry :
       std::filesystem::directory_iterator(sourceDimension / "region"))
    if (entry.is_regular_file() && entry.path().extension() == ".mca")
      std::filesystem::copy_file(
          entry.path(), region / entry.path().filename(),
          std::filesystem::copy_options::overwrite_existing);
  for (const auto &entry :
       std::filesystem::directory_iterator(sourceDimension / "entities"))
    if (entry.is_regular_file() && entry.path().extension() == ".mca")
      std::filesystem::copy_file(
          entry.path(), entities / entry.path().filename(),
          std::filesystem::copy_options::overwrite_existing);

  const ChunkTicketPos chunk{-1, -1};
  const std::array<std::int32_t, 4> uuid{
      1000665188, 1491226247, -1939110731, 1144620115};
  World world(-64, 320);
  {
    WorldChunkManager manager(world, region, 2, 10);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 8;
    limits.maxSubmissions = 2;
    limits.maxInFlightSaves = 2;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    const Ticket loadingOnly(ticket_types::PlayerLoading,
                             TicketSourceManager::PlayerLoadingLevel);
    const std::array<TicketOperation, 1> loadItem{
        TicketOperation::add(chunk, loadingOnly)};
    manager.applyTicketUpdate(
        manager.ticketSources().tickets().applyBatch(loadItem));
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(chunk.x, chunk.z) &&
                     world.entities.size() == 1;
            }),
            "official item entity installs with its chunk");
    auto item = std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(item && item->uuid == uuid && item->age == 17 &&
                item->pickupDelay == 200 && item->health == 5 &&
                item->item.id() == "minecraft:stone" && item->item.count == 3,
            "official item fields and UUID survive load");
    require(!manager.tickReadiness(chunk).entityTicking,
            "forced loading level does not enable entity ticking");
    manager.serverTick(true, true);
    require(item->age == 17 && item->pickupDelay == 200,
            "paused item does not advance Age or PickupDelay");

    manager.setPlayer(1, true, chunk);
    require(waitManager(manager, [&] {
              return manager.tickReadiness(chunk).entityTicking;
            }),
            "simulation view enables item ticking");
    manager.serverTick(true, true);
    require(item->age == 18 && item->pickupDelay == 199 && item->uuid == uuid,
            "ready item tick advances Age/PickupDelay and preserves UUID");
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(chunk);
              return status && status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "item tick saves terrain and entity data in one version");
    manager.removePlayer(1);
    const std::array<TicketOperation, 1> unloadItem{
        TicketOperation::remove(chunk, loadingOnly)};
    manager.applyTicketUpdate(
        manager.ticketSources().tickets().applyBatch(unloadItem));
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(chunk.x, chunk.z);
            }),
            "item chunk unloads after both region writes");

    const auto raw = region::readChunkNbt(entities, chunk.x, chunk.z);
    require(raw.status == region::ReadStatus::Found, raw.detail);
    entity_codec::DecodedEntityChunk mid = entity_codec::decodeEntityChunk(raw.nbt);
    require(mid.status == entity_codec::DecodeStatus::Ok &&
                itemsOf(mid).size() == 1 && itemsOf(mid)[0].uuid == uuid &&
                itemsOf(mid)[0].age == 18 && itemsOf(mid)[0].pickupDelay == 199,
            "entity region preserves UUID and advanced item state");
    const auto midEntities = scratch / "item-mid-entities";
    std::filesystem::create_directories(midEntities);
    std::filesystem::copy_file(
        entities / "r.-1.-1.mca", midEntities / "r.-1.-1.mca",
        std::filesystem::copy_options::overwrite_existing);

    manager.applyTicketUpdate(
        manager.ticketSources().tickets().applyBatch(loadItem));
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(chunk.x, chunk.z) &&
                     world.entities.size() == 1;
            }),
            "item reloads from its entity region");
    item = std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(item && item->uuid == uuid && item->age == 18,
            "reloaded item keeps persistent UUID and state");
    world.removeEntity(item);
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto status = manager.lifecycleStatus(chunk);
              return world.entities.empty() && status &&
                     status->dirtyVersion <= status->savedDirtyVersion;
            }),
            "last item removal persists an empty entity list");
    manager.applyTicketUpdate(
        manager.ticketSources().tickets().applyBatch(unloadItem));
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(chunk.x, chunk.z);
            }),
            "empty item chunk unloads");
    const auto emptyRaw = region::readChunkNbt(entities, chunk.x, chunk.z);
    require(emptyRaw.status == region::ReadStatus::Found, emptyRaw.detail);
    const auto empty = entity_codec::decodeEntityChunk(emptyRaw.nbt);
    require(empty.status == entity_codec::DecodeStatus::Ok &&
                itemsOf(empty).empty(),
            "empty entity region root clears the old item");

    manager.applyTicketUpdate(
        manager.ticketSources().tickets().applyBatch(loadItem));
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(chunk.x, chunk.z);
            }),
            "empty item chunk reloads");
    std::cout << "item_entity saved_age=18 uuid_preserved=1 removed=1"
              << std::endl;
    require(world.entities.empty(),
            "removed item does not resurrect after reload");
    manager.applyTicketUpdate(
        manager.ticketSources().tickets().applyBatch(unloadItem));
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(chunk.x, chunk.z);
            }),
            "final item cleanup unloads");
    require(manager.close().complete,
            "item entity lifecycle shutdown completes");
  }
}

void testRealItemEntityCrossRegionMigration(
    const std::filesystem::path &sourceWorld,
    const std::filesystem::path &scratch) {
  const auto sourceDimension =
      sourceWorld / "dimensions" / "minecraft" / "overworld";
  const auto base = scratch / "item-migration-world";
  const auto region = base / "region";
  const auto entitiesDir = base / "entities";
  std::filesystem::create_directories(region);
  std::filesystem::create_directories(entitiesDir);
  for (const auto &entry :
       std::filesystem::directory_iterator(sourceDimension / "region"))
    if (entry.is_regular_file() && entry.path().extension() == ".mca")
      std::filesystem::copy_file(
          entry.path(), region / entry.path().filename(),
          std::filesystem::copy_options::overwrite_existing);
  for (const auto &entry :
       std::filesystem::directory_iterator(sourceDimension / "entities"))
    if (entry.is_regular_file() && entry.path().extension() == ".mca")
      std::filesystem::copy_file(
          entry.path(), entitiesDir / entry.path().filename(),
          std::filesystem::copy_options::overwrite_existing);

  const std::array<std::int32_t, 4> uuid{
      1000665188, 1491226247, -1939110731, 1144620115};
  const auto emptyTerrainRoot = [](const ChunkTicketPos &position) {
    nbt::RootTag root;
    root.name = "Level";
    root.value = nbt::Tag::makeCompound();
    add(root.value, "DataVersion", number(3, 4786));
    add(root.value, "xPos", number(3, position.x));
    add(root.value, "zPos", number(3, position.z));
    add(root.value, "Status", string("minecraft:full"));
    add(root.value, "sections", list(10, {}));
    return nbt::writeRoot(root);
  };
  const ChunkTicketPos source{-1, -1};
  const ChunkTicketPos destination{0, -1};
  for (int dx = -2; dx <= 2; ++dx)
    for (int dz = -2; dz <= 2; ++dz) {
      const ChunkTicketPos position{source.x + dx, source.z + dz};
      if (position == source)
        continue;
      (void)region::writeChunkNbt(region, position.x, position.z,
                                  emptyTerrainRoot(position),
                                  static_cast<int>(std::time(nullptr)));
    }
  nbt::RootTag destinationEntities =
      entity_codec::emptyEntityRoot(destination.x, destination.z);
  (void)region::writeChunkNbt(entitiesDir, destination.x, destination.z,
                              entity_codec::encodeEntityChunk(destinationEntities),
                              static_cast<int>(std::time(nullptr)));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, region, 2, 10);
    AutosaveLimits limits;
    limits.maxCandidateChecks = 8;
    limits.maxSubmissions = 2;
    limits.maxInFlightSaves = 2;
    limits.candidateTimeBudget = std::chrono::milliseconds(50);
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(source, true);
    manager.setForced(destination, true);
    const bool installed = waitManager(manager, [&] {
      return world.isChunkLoaded(destination.x, destination.z) &&
             world.entities.size() == 1;
    });

    require(installed,
            "official item cross-region fixture installs target chunk");
    auto item =
        std::dynamic_pointer_cast<ItemEntity>(world.entities.front());
    require(item && item->uuid == uuid, "official migration item UUID");
    world.moveEntityForManagedTest(
        *item, {destination.x * 16 + 1.5, item->position.y,
                destination.z * 16 + 1.5});
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto raw =
                  region::readChunkNbt(entitiesDir, destination.x,
                                       destination.z);
              return raw.status == region::ReadStatus::Found &&
                     itemsOf(entity_codec::decodeEntityChunk(raw.nbt)).size() == 1;
            }),
            "official target entity slot gets the migrated UUID");
    bool realSourceCleared = false;
    for (int i = 0; i < 100 && !realSourceCleared; ++i) {
      manager.serverTick(true, true);
      manager.pump();
      const auto raw =
          region::readChunkNbt(entitiesDir, source.x, source.z);
      realSourceCleared =
          raw.status == region::ReadStatus::Found &&
          itemsOf(entity_codec::decodeEntityChunk(raw.nbt)).empty();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(realSourceCleared,
            "official source entity slot is cleared after target ack");
    manager.setForced(source, false);
    manager.setForced(destination, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(destination.x, destination.z);
            }),
            "official migrated target chunk evicts");
    require(manager.close().complete, "official migration fixture closes");
  }
  std::cout << "item_entity migration real_region=1 target_then_source=1"
            << std::endl;
}

void testFinalChestEventAtShutdown() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos pos{0, 0};
  store->setPayload(pos, makeChunkNbt(pos));
  World world(-64, 320);
  const Pos chest{4, 64, 6};
  {
    WorldChunkManager manager(world, store);
    manager.setForced(pos, true);
    require(waitManager(manager, [&] { return world.isChunkLoaded(0, 0); }),
            "load final chest event fixture");
    require(manager.setBlock(chest, Blocks::CHEST.defaultState()), "place chest");
    world.blockEvent(chest, BlockRef(Blocks::CHEST), 1, 0);
    require(world.blockEventCount() > 0, "lid event pending at shutdown");
    const auto time = world.gameTime();
    const auto result = manager.close();
    require(result.complete && result.unsavedChunks.empty() &&
                !world.isChunkLoaded(0, 0) && world.blockEventCount() == 0 &&
                world.gameTime() == time, "close without advancing a synthetic tick");
  }
  World reloaded(-64, 320);
  WorldChunkManager reader(reloaded, store);
  reader.setForced(pos, true);
  require(waitManager(reader, [&] { return reloaded.isChunkLoaded(0, 0); }) &&
              reloaded.getBlock(chest).is(Blocks::CHEST),
          "saved chest survives final transient event");
  require(reader.close().complete, "close reopened chest fixture");
}

void testTransientBlockEventDoesNotBecomeStickyBlocker() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{13, 0};
  seedFullNeighborhood(store, position);
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              auto status = manager.lifecycleStatus(position);
              return status &&
                     status->state == ChunkResidencyState::Resident &&
                     manager.tickReadiness(position).blockTicking;
            }),
            "block-event fixture reaches block-ticking Resident");
    const Pos target{16 * 13, 0, 0};
    require(manager.setBlock(target, Blocks::AIR.defaultState()),
            "block-event dirty edit succeeds");
    world.blockEvent(target, BlockRef(Blocks::STONE), 0, 0);
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return store->successes() >= 1 &&
                     world.isChunkLoaded(position.x, position.z);
            }),
            "block event blocks unload but not terrain/tick save");
    require(manager.managedStatus(position)->blocker.empty(),
            "transient block event is not a sticky persistence blocker");
    world.tick();
    const bool evictedAfterEvent = waitManager(manager, [&] {
      return !world.isChunkLoaded(position.x, position.z);
    });
    auto afterEventStatus = manager.managedStatus(position);
    require(evictedAfterEvent,
            "processed block event allows pending eviction to proceed; state=" +
                std::to_string(afterEventStatus
                                   ? static_cast<int>(
                                         afterEventStatus->lifecycle.state)
                                   : -1) +
                " blocker=" +
                (afterEventStatus ? afterEventStatus->blocker : std::string{}) +
                " error=" +
                (afterEventStatus ? afterEventStatus->error : std::string{}) +
                " events=" + std::to_string(world.blockEventCount()));
    require(manager.close().complete,
            "transient block-event shutdown completes");
  }
}

int extractNibbleAt(const std::optional<std::array<std::uint8_t, 2048>> &bytes,
                    int localX, int localY, int localZ) {
  if (!bytes)
    return 0;
  const std::size_t idx =
      (static_cast<std::size_t>(localY) << 8) |
      (static_cast<std::size_t>(localZ) << 4) |
      static_cast<std::size_t>(localX);
  const std::uint8_t packed = (*bytes)[idx >> 1];
  return (idx & 1u) ? ((packed >> 4) & 0x0Fu) : (packed & 0x0Fu);
}

std::vector<std::uint8_t> makeTwoSectionAirChunkNbt(const ChunkTicketPos &p) {
  nbt::RootTag root;
  root.name = "Level";
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "xPos", number(3, p.x));
  add(root.value, "zPos", number(3, p.z));
  add(root.value, "Status", string("minecraft:full"));

  auto makeUniformSec = [](int sectionY, std::string blockName) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    add(entry, "Name", string(std::move(blockName)));
    nbt::Tag states = nbt::Tag::makeCompound();
    add(states, "palette", list(10, {std::move(entry)}));
    nbt::Tag section = nbt::Tag::makeCompound();
    add(section, "Y", number(1, sectionY));
    add(section, "block_states", std::move(states));
    return section;
  };
  add(root.value, "sections",
      list(10, {makeUniformSec(0, "minecraft:stone"),
                makeUniformSec(1, "minecraft:air")}));
  return nbt::writeRoot(root);
}

void testManagedLightPlaceBreakAnvilRoundTripAndCleanReload() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos pos{0, 0};
  store->setPayload(pos, makeTwoSectionAirChunkNbt(pos));

  {
    World world(0, 64);
    world.enableLighting();
    WorldChunkManager manager(world, store);
    manager.setForced(pos, true);
    require(waitManager(manager, [&] {
              auto st = manager.managedStatus(pos);
              return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                     st->light && st->light->complete;
            }),
            "initial light completes");

    // Place a redstone lamp and a stone roof above another column.
    const Pos oldLamp{4, 20, 4};
    const Pos finalLamp{15, 20, 8};
    const Pos roofPos{8, 25, 8};
    require(manager.setBlock(oldLamp, Blocks::REDSTONE_LAMP.defaultState()
                                          .with("lit", "true")),
            "place initial lamp");
    require(manager.setBlock(oldLamp, Blocks::AIR.defaultState()),
            "break initial lamp");
    require(manager.setBlock(finalLamp, Blocks::REDSTONE_LAMP.defaultState()
                                            .with("lit", "true")),
            "place final lamp");
    require(manager.setBlock(roofPos, Blocks::STONE.defaultState()),
            "place roof block");

    const ChunkShutdownResult shutdown = manager.close();
    require(shutdown.complete && shutdown.unsavedChunks.empty(),
            "clean light shutdown completes without unsaved chunks");
    world.disableLighting();
  }

  auto savedBytes = store->latestPayload(pos);
  require(savedBytes.has_value(), "saved NBT exists in store");
  const DecodedChunk decoded = decodeChunkNbt(*savedBytes);
  require(decoded.status == DecodeStatus::Ok && decoded.isLightOn,
          "clean shutdown persists isLightOn=1");
  const auto sec1 = std::find_if(
      decoded.sections.begin(), decoded.sections.end(),
      [](const terrain::Section &s) { return s.y == 1; });
  require(sec1 != decoded.sections.end() && sec1->blockLight && sec1->skyLight,
          "section 1 carries both BlockLight and SkyLight");
  require(extractNibbleAt(sec1->blockLight, 4, 4, 4) == 0,
          "broken lamp leaves BlockLight=0");
  require(extractNibbleAt(sec1->blockLight, 15, 4, 8) == 15,
          "final lamp persists BlockLight=15 in nibble array");
  require(extractNibbleAt(sec1->skyLight, 8, 9, 8) == 0,
          "opaque stone roof persists SkyLight=0 in cell");
  require(extractNibbleAt(sec1->skyLight, 14, 4, 8) == 15,
          "open sky column adjacent to lamp persists SkyLight=15 in nibble array (got " +
              std::to_string(extractNibbleAt(sec1->skyLight, 14, 4, 8)) + ")");

  // Reload into a fresh World + WorldChunkManager: brightness must be valid
  // immediately without recomputing from scratch, and untouched reload must not
  // spuriously dirty/save the chunk.
  const int writesBeforeReload = store->writeCallCount();
  {
    World world(0, 64);
    world.enableLighting();
    WorldChunkManager manager(world, store);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds{0};
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(pos, true);
    require(waitManager(manager, [&] {
              auto st = manager.managedStatus(pos);
              return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                     st->light && st->light->complete;
            }),
            "reloaded persisted-light chunk completes");
    auto blockSnap =
        world.lightService()->latestLayerChunk(LightLayer::Block, 0, 0);
    auto skySnap =
        world.lightService()->latestLayerChunk(LightLayer::Sky, 0, 0);
    const auto findSec1 = [](const std::shared_ptr<const LightChunkSnapshot> &snap)
        -> const LightSectionSnapshot * {
      if (!snap)
        return nullptr;
      for (const auto &sec : snap->sections)
        if (sec.sectionY == 1)
          return &sec;
      return nullptr;
    };
    const auto bSec1 = findSec1(blockSnap);
    const auto sSec1 = findSec1(skySnap);
    require(bSec1 && sSec1,
            "reloaded persisted-light chunk exposes section 1 snapshots");
    require(bSec1->light(LightLayer::Block, 15, 4, 8) == 15 &&
                bSec1->light(LightLayer::Block, 4, 4, 4) == 0 &&
                sSec1->light(LightLayer::Sky, 8, 9, 8) == 0 &&
                sSec1->light(LightLayer::Sky, 14, 4, 8) == 15,
            "reloaded chunk preserves persisted block and sky nibbles (got b15=" +
                std::to_string(bSec1->light(LightLayer::Block, 15, 4, 8)) +
                " b4=" +
                std::to_string(bSec1->light(LightLayer::Block, 4, 4, 4)) +
                " sRoof=" +
                std::to_string(sSec1->light(LightLayer::Sky, 8, 9, 8)) +
                " s14=" +
                std::to_string(sSec1->light(LightLayer::Sky, 14, 4, 8)) + ")");
    for (int i = 0; i < 5; ++i) {
      manager.serverTick(true, true);
      manager.pump();
    }
    auto statusAfterIdle = manager.managedStatus(pos);
    require(statusAfterIdle &&
                statusAfterIdle->lifecycle.dirtyVersion == 0 &&
                store->writeCallCount() == writesBeforeReload,
            "untouched isLightOn=1 reload stays clean without spurious saves");
    require(manager.close().complete, "clean reload closes cleanly");
    require(store->writeCallCount() == writesBeforeReload,
            "clean reload writes nothing on close");
    world.disableLighting();
  }
}

void testManagedLightDelayedNeighborCompletion() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos eastNeighbor{1, 0};
  const ChunkTicketPos origin{0, 0};

  auto makeStoneCeilingChunk = [](const ChunkTicketPos &p) {
    nbt::RootTag root;
    root.name = "Level";
    root.value = nbt::Tag::makeCompound();
    add(root.value, "DataVersion", number(3, 4786));
    add(root.value, "xPos", number(3, p.x));
    add(root.value, "zPos", number(3, p.z));
    add(root.value, "Status", string("minecraft:full"));
    nbt::Tag air = nbt::Tag::makeCompound();
    add(air, "Name", string("minecraft:air"));
    nbt::Tag stone = nbt::Tag::makeCompound();
    add(stone, "Name", string("minecraft:stone"));
    nbt::Tag sec1States = nbt::Tag::makeCompound();
    add(sec1States, "palette", list(10, {air, stone}));
    std::vector<std::uint16_t> cells(4096, 0);
    // Solid ceiling at local y=9 (world y=25) blocking sky light below.
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        cells[(9u << 8) | (static_cast<unsigned>(z) << 4) |
              static_cast<unsigned>(x)] = 1;
    nbt::Tag data = nbt::Tag::makeLongArray(packedCells(cells, 4));
    add(sec1States, "data", std::move(data));
    nbt::Tag sec1 = nbt::Tag::makeCompound();
    add(sec1, "Y", number(1, 1));
    add(sec1, "block_states", std::move(sec1States));
    add(root.value, "sections", list(10, {std::move(sec1)}));
    return nbt::writeRoot(root);
  };

  store->setPayload(origin, makeStoneCeilingChunk(origin));
  store->setPayload(eastNeighbor, makeStoneCeilingChunk(eastNeighbor));

  World world(0, 64);
  world.enableLighting();
  WorldChunkManager manager(world, store);
  manager.setSaveOnlyOnUnload(false);
  manager.setForced(origin, true);
  require(waitManager(manager, [&] {
            auto st = manager.managedStatus(origin);
            return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                   st->light && st->light->complete;
          }),
          "origin chunk reaches complete alone");
  require(manager.setBlock({15, 20, 8}, Blocks::REDSTONE_LAMP.defaultState()
                                            .with("lit", "true")),
          "place boundary lamp in origin");
  require(waitManager(manager, [&] {
            auto st = manager.managedStatus(origin);
            return st && st->light && st->light->complete &&
                   !st->light->pending;
          }),
          "origin chunk finishes light with east neighbor unloaded");
  require(world.lightService()->stats().unloadedNeighborSkips > 0 &&
              manager.managedStatus(origin)->light->unloadedNeighborMask != 0,
          "unloaded neighbor boundary skips are observable");

  // Load dark east neighbor later: origin's boundary light must propagate across
  // to (16, 20, 8) and get persisted on shutdown.
  manager.setForced(eastNeighbor, true);
  require(waitManager(manager, [&] {
            auto st0 = manager.managedStatus(origin);
            auto st1 = manager.managedStatus(eastNeighbor);
            return st1 &&
                   st1->lifecycle.state == ChunkResidencyState::Resident &&
                   st1->light && st1->light->complete && !st1->light->pending &&
                   st0 && st0->light && st0->light->complete &&
                   world.getBrightness({16, 20, 8}) == 14;
          }),
          "late-loaded dark neighbor receives cross-border block light 14");
  // Force the light worker to finish any boundary relight between evictions.
  // With light sources on both sides either eviction order can publish a
  // changed revision for the survivor. Only the intact world's light belongs
  // in the save, even if the worker runs faster than the shutdown loop.
  require(manager.setBlock({16, 20, 1}, Blocks::REDSTONE_LAMP.defaultState()
                                            .with("lit", "true")),
          "place second boundary lamp before shutdown");
  int unloads = 0;
  world.observers().lightChunkLifecycleObserver = [&](int cx, int, bool loaded) {
    if (!loaded) {
      if (++unloads == 1) {
        // Inject a late light-only revision without changing a world block.
        // The real worker may otherwise finish after both chunks are gone.
        const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
        require(world.lightService()->reportBlockCell(
                    {(1 - cx) * 16 + 8, 20, 8, lamp.id()}) != 0,
                "late light-only update queued for still-loaded neighbor");
      }
      require(world.lightService()->flushAndWait(std::chrono::seconds(2)),
              "shutdown boundary relight completes");
    }
  };
  const auto closed = manager.close();
  world.observers().lightChunkLifecycleObserver = {};
  require(closed.complete && closed.unsavedChunks.empty() && unloads == 2,
          "neighbor completion test closes cleanly");
  const auto west = store->latestPayload(origin);
  require(west.has_value(), "west neighbor persisted on shutdown");
  const auto decodedWest = decodeChunkNbt(*west);
  const auto westSec = std::find_if(
      decodedWest.sections.begin(), decodedWest.sections.end(),
      [](const terrain::Section &s) { return s.y == 1; });
  require(decodedWest.isLightOn && westSec != decodedWest.sections.end() &&
              extractNibbleAt(westSec->blockLight, 15, 4, 1) == 14,
          "west disk snapshot includes east lamp before teardown");
  auto savedEast = store->latestPayload(eastNeighbor);
  require(savedEast.has_value(), "east neighbor persisted on shutdown");
  const DecodedChunk decodedEast = decodeChunkNbt(*savedEast);
  require(decodedEast.isLightOn, "east neighbor saved isLightOn=1");
  const auto eastSec1 = std::find_if(
      decodedEast.sections.begin(), decodedEast.sections.end(),
      [](const terrain::Section &s) { return s.y == 1; });
  require(eastSec1 != decodedEast.sections.end() &&
              extractNibbleAt(eastSec1->blockLight, 0, 4, 8) == 14,
          "east neighbor disk nibble records cross-border BlockLight=14");
  world.disableLighting();
}

void testManagedLightBacklogAutosaveNonBlocking() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos pos{0, 0};
  store->setPayload(pos, makeTwoSectionAirChunkNbt(pos));

  World world(0, 64);
  world.enableLighting();
  WorldChunkManager manager(world, store);
  manager.setSaveOnlyOnUnload(false);
  AutosaveLimits limits;
  limits.cooldown = std::chrono::milliseconds{0};
  limits.failureBackoff = std::chrono::milliseconds{0};
  manager.setAutosaveLimitsForTest(limits);
  manager.setForced(pos, true);
  require(waitManager(manager, [&] {
            auto st = manager.managedStatus(pos);
            return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                   st->light && st->light->complete;
          }),
          "initial light settles");

  // Cleanly save initial isLightOn=1 first so store carries stale nibbles.
  for (int i = 0; i < 4 && store->successes() == 0; ++i) {
    manager.serverTick(true, true);
    manager.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(waitManager(manager, [&] {
            return store->successes() >= 1;
          }),
          "initial light-on save completes");

  // Now pause LightService, edit block, and force an online autosave. It must
  // NOT block on LightService; it must write isLightOn=0 with cleared nibbles.
  world.lightService()->pauseForTesting();
  require(manager.setBlock({8, 20, 8}, Blocks::REDSTONE_LAMP.defaultState()
                                           .with("lit", "true")),
          "mutate block while light worker is paused");
  auto pausedStatus = manager.managedStatus(pos);
  require(pausedStatus && pausedStatus->light && pausedStatus->light->pending,
          "managedStatus exposes pending light backlog");

  const int writesBeforePausedSave = store->successes();
  for (int i = 0; i < 8 && store->successes() == writesBeforePausedSave;
       ++i) {
    manager.serverTick(true, true);
    manager.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(waitManager(manager, [&] {
            return store->successes() > writesBeforePausedSave;
          }),
          "nonblocking autosave writes while LightService is paused");
  {
    auto interimBytes = store->latestPayload(pos);
    require(interimBytes.has_value(), "interim paused save payload present");
    const DecodedChunk decoded = decodeChunkNbt(*interimBytes);
    require(decoded.status == DecodeStatus::Ok && !decoded.isLightOn,
            "pending-light autosave writes isLightOn=0 instead of blocking");
    for (const auto &sec : decoded.sections)
      require(!sec.blockLight && !sec.skyLight,
              "isLightOn=0 save clears potentially stale light nibbles");
  }

  // Resume LightService: once converged, pump()/serverTick() must automatically
  // mark the chunk for light persistence and write isLightOn=1.
  const int writesBeforeResume = store->successes();
  world.lightService()->resumeForTesting();
  require(world.lightService()->flushAndWait(std::chrono::seconds(2)),
          "resumed light flushes cleanly");
  for (int i = 0; i < 10 && store->successes() == writesBeforeResume; ++i) {
    manager.serverTick(true, true);
    manager.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(waitManager(manager, [&] {
            return store->successes() > writesBeforeResume;
          }),
          "settled light schedules follow-up isLightOn=1 save");
  {
    auto settledBytes = store->latestPayload(pos);
    const DecodedChunk decoded = decodeChunkNbt(*settledBytes);
    require(decoded.status == DecodeStatus::Ok && decoded.isLightOn,
            "converged follow-up save restores isLightOn=1");
    const auto sec1 = std::find_if(
        decoded.sections.begin(), decoded.sections.end(),
        [](const terrain::Section &s) { return s.y == 1; });
    require(sec1 != decoded.sections.end() &&
                extractNibbleAt(sec1->blockLight, 8, 4, 8) == 15,
            "converged follow-up save carries BlockLight=15 nibble");
  }
  require(manager.close().complete, "backlog test closes cleanly");
  world.disableLighting();
}

void testManagedLightUnloadReloadStaleEpochIsolation() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos pos{0, 0};
  store->setPayload(pos, makeTwoSectionAirChunkNbt(pos));

  World world(0, 64);
  world.enableLighting();
  WorldChunkManager manager(world, store);
  manager.setSaveOnlyOnUnload(false);
  manager.setForced(pos, true);
  require(waitManager(manager, [&] {
            auto st = manager.managedStatus(pos);
            return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                   st->light && st->light->complete;
          }),
          "epoch1 reaches complete");
  const std::uint64_t epoch1 =
      manager.managedStatus(pos)->light->lifecycleEpoch;

  // Queue work in epoch1 while paused, unload cleanly, reload into epoch2, then
  // resume and ensure epoch2 settles cleanly without old-epoch pollution.
  world.lightService()->pauseForTesting();
  require(manager.setBlock({8, 20, 8}, Blocks::REDSTONE_LAMP.defaultState()
                                           .with("lit", "true")),
          "queue epoch1 block edit while paused");
  manager.setForced(pos, false);
  require(waitManager(manager, [&] {
            return !world.isChunkLoaded(pos.x, pos.z) &&
                   !manager.isManaged(pos);
          }),
          "dirty chunk saves (isLightOn=0) and unloads cleanly even while paused");
  manager.setForced(pos, true);
  require(waitManager(manager, [&] {
            return world.isChunkLoaded(pos.x, pos.z) &&
                   manager.isManaged(pos);
          }),
          "reloaded chunk enters epoch2");
  require(manager.setBlock({8, 20, 8}, Blocks::AIR.defaultState()),
          "break lamp in epoch2 before worker resumes");
  world.lightService()->resumeForTesting();
  require(waitManager(manager, [&] {
            auto st = manager.managedStatus(pos);
            return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                   st->light && st->light->complete && !st->light->pending &&
                   st->light->lifecycleEpoch > epoch1;
          }),
          "epoch2 completes at strictly higher epoch");
  require(world.getBrightness({8, 20, 8}) == 15,
          "epoch2 sees sky light 15 and no phantom block light from epoch1");
  require(manager.close().complete, "stale-epoch reload test closes cleanly");
  world.disableLighting();
}

void testRealWorldLightPersistenceCycle(
    const std::filesystem::path &sourceRegion,
    const std::filesystem::path &scratch) {
  const std::filesystem::path region = scratch / "real-world-light-region";
  std::filesystem::create_directories(region);
  std::filesystem::copy_file(sourceRegion / "r.-1.-1.mca",
                             region / "r.-1.-1.mca",
                             std::filesystem::copy_options::overwrite_existing);
  const ChunkTicketPos ticket{-1, -1};
  const Pos glowstonePos{-16, 1, -16};

  {
    World world(-64, 320);
    world.enableLighting();
    WorldChunkManager manager(world, region);
    manager.setForced(ticket, true);
    require(waitManager(manager, [&] {
              auto st = manager.managedStatus(ticket);
              return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                     st->light && st->light->complete;
            }),
            "real 26.1 chunk completes initial lighting");
    require(manager.setBlock(glowstonePos, Blocks::REDSTONE_LAMP.defaultState()
                                               .with("lit", "true")),
            "place lit lamp in real 26.1 chunk");
    require(manager.close().complete,
            "real 26.1 chunk cleanly persists light on shutdown");
    world.disableLighting();
  }

  const DecodedChunk disk = decodeChunkAt(region, ticket.x, ticket.z);
  require(disk.status == DecodeStatus::Ok && disk.isLightOn,
          "real 26.1 region chunk on disk carries isLightOn=1 after shutdown");
  const auto sec0 = std::find_if(
      disk.sections.begin(), disk.sections.end(),
      [](const terrain::Section &s) { return s.y == 0; });
  require(sec0 != disk.sections.end() && sec0->blockLight &&
              extractNibbleAt(sec0->blockLight, 0, 1, 0) == 15,
          "real 26.1 region section 0 carries BlockLight=15 at placed glowstone");

  // Reload the persisted real 26.1 region via a second World + WorldChunkManager
  // and verify persisted BlockLight/SkyLight reuse + clean idle reload.
  {
    World reloaded(-64, 320);
    reloaded.enableLighting();
    WorldChunkManager manager(reloaded, region);
    manager.setForced(ticket, true);
    require(waitManager(manager, [&] {
              auto st = manager.managedStatus(ticket);
              return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                     st->light && st->light->complete;
            }),
            "reloaded real 26.1 chunk completes persisted light");
    require(reloaded.getBrightness(glowstonePos) == 15,
            "reloaded real 26.1 chunk preserves BlockLight=15 at glowstone");
    require(manager.close().complete,
            "reloaded real 26.1 chunk closes cleanly");
    reloaded.disableLighting();
  }

  // If the real fixture parent directory includes level.dat, also test full
  // offline loadAnvilWorld -> importWorld -> enableLighting against the saved
  // region directory.
  if (std::filesystem::exists(sourceRegion.parent_path() / "level.dat")) {
    World reloaded(-64, 320);
    LoadedWorld loaded = loadAnvilWorld(sourceRegion.parent_path(), region);
    importWorld(loaded, reloaded);
    reloaded.enableLighting();
    require(reloaded.lightService()->flushAndWait(std::chrono::seconds(2)),
            "imported real 26.1 persisted light settles cleanly");
    reloaded.drainLightPublications();
    require(reloaded.getBrightness(glowstonePos) == 15 &&
                reloaded.lightService()->chunkStatus(ticket.x, ticket.z).complete,
            "importWorld preserves persisted isLightOn=1 light on enableLighting");
    reloaded.disableLighting();
  }
}

void testGenerationPinPreventsTransientEviction() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{310, 0};
  store->setPayload(position, makeChunkNbt(position));
  World world(-64, 320);
  WorldChunkManager manager(world, store);
  manager.setForced(position, true);
  require(waitManager(manager, [&] {
            return world.isChunkLoaded(position.x, position.z);
          }),
          "pinned eviction test chunk installs");
  auto holder = world.chunkMap().findHolder(position);
  auto chunk = holder ? holder->chunkShared() : nullptr;
  require(holder && chunk, "managed chunk holder and chunk present");
  chunk->addGenerationUser();
  require(chunk->generationUserCount() == 1, "generationUserCount increments");

  // Drop demand: transient pin must block eviction without marking a permanent blocker.
  manager.setForced(position, false);
  for (int i = 0; i < 10; ++i) {
    manager.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  require(world.isChunkLoaded(position.x, position.z),
          "pinned chunk stays resident while generationUserCount > 0");
  auto st = manager.managedStatus(position);
  require(st && st->blocker.empty(),
          "generation pin must not become a sticky blocker");

  chunk->releaseGenerationUser();
  require(chunk->generationUserCount() == 0, "generationUserCount decrements");
  require(waitManager(manager, [&] {
            return !world.isChunkLoaded(position.x, position.z);
          }),
          "chunk unloads after generationUserCount drops to 0");
  require(manager.close().complete, "pinned eviction test closes cleanly");
}

void testPlayerMoveDoesNotBlockChunkSaves() {
  auto store = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos c0{320, 0};
  const ChunkTicketPos c1{321, 0};
  store->setPayload(c0, makeChunkNbt(c0));
  store->setPayload(c1, makeChunkNbt(c1));
  World world(-64, 320);
  WorldChunkManager manager(world, store, 2, 4, {}, entities);
  manager.setForced(c0, true);
  manager.setForced(c1, true);
  require(waitManager(manager, [&] {
            return world.isChunkLoaded(c0.x, c0.z) &&
                   world.isChunkLoaded(c1.x, c1.z);
          }),
          "player move chunks install");
  auto player = std::make_shared<ServerPlayer>(
      world, Vec3{(c0.x << 4) + 8.0, 64.0, 8.0}, "Walker");
  world.addEntity(player);
  player->applyClientMovement(world, Vec3{(c1.x << 4) + 8.0, 64.0, 8.0},
                              0.0f, 0.0f, true);
  manager.rawSetBlock({c0.x << 4, 0, 0}, Blocks::STONE.defaultState());
  const auto shutdown = manager.close();
  require(shutdown.complete && shutdown.unsavedChunks.empty(),
          "player crossing chunk boundary must not block chunk saves");
}

void testAsyncGeneratedChunkWriteFailureSurfacedOnClose() {
  class MinimalGen final : public worldgen::ChunkGenerator {
  public:
    int minY() const noexcept override { return -64; }
    int height() const noexcept override { return 384; }
    void fillFromNoise(worldgen::WorldGenRegion &, worldgen::ProtoChunk &chunk,
                       std::int64_t) override {
      const int bx = chunk.pos().x << 4;
      const int bz = chunk.pos().z << 4;
      const BlockState stone("minecraft:stone");
      for (int lz = 0; lz < 16; ++lz)
        for (int lx = 0; lx < 16; ++lx)
          chunk.setBlockState(bx + lx, 0, bz + lz, stone, 3);
    }
  };

  class SelectiveFailStore final : public RawChunkStore {
  public:
    StoreReadResult readChunk(const ChunkTicketPos &position) override {
      std::lock_guard lock(mutex);
      auto it = payloads.find(position);
      if (it == payloads.end())
        return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
      return {StoreReadStatus::Found, it->second, {}, std::nullopt};
    }
    StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                std::span<const std::uint8_t> bytes,
                                int) override {
      std::lock_guard lock(mutex);
      const int dist0 = std::max(std::abs(position.x), std::abs(position.z));
      // Fail writes for intermediate buffer chunks generated around {0, 0}
      // (Chebyshev distance 3..12), while letting resident chunks persist.
      if (dist0 >= 3 && dist0 <= 12)
        return {false, false, "injected save failure"};
      payloads[position].assign(bytes.begin(), bytes.end());
      return {true, false, {}};
    }

  private:
    std::mutex mutex;
    std::map<ChunkTicketPos, std::vector<std::uint8_t>> payloads;
  };

  auto store = std::make_shared<SelectiveFailStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  auto gen = std::make_shared<MinimalGen>();
  World world(-64, 320);
  WorldChunkManager manager(world, store, 2, 4, {}, entities, gen);
  manager.setGenerationThreadsForTest(2);

  // Trigger generation around {0, 0} (resident + buffer ring), then move far
  // away so {0, 0} unloads cleanly and buffer chunks evict to writeChunkAsync.
  manager.addPlayer(1, {0, 0});
  require(waitManager(manager, [&] {
            return world.isChunkLoaded(0, 0);
          }),
          "initial generated chunk installs");
  manager.movePlayer(1, {40, 40});
  require(waitManager(manager, [&] {
            return world.isChunkLoaded(40, 40) && !world.isChunkLoaded(0, 0);
          }),
          "player moves far away and initial chunks unload");
  for (int i = 0; i < 60 && !manager.hasFailedGenerationWrites(); ++i) {
    manager.requestGenerationCacheTrimForTest();
    manager.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  require(manager.hasFailedGenerationWrites(),
          "async generated-chunk write failures are visible before shutdown");
  const auto preCloseFailures = manager.failedGenerationWrites();
  require(!preCloseFailures.empty() &&
              preCloseFailures[0].detail == "injected save failure",
          "pre-close failure reports coordinate and detail");

  const ChunkShutdownResult shutdown = manager.close();
  require(!shutdown.complete && shutdown.workerStopped &&
              !shutdown.unsavedChunks.empty(),
          "WorldChunkManager::close surfaces async generated-chunk write failures");
  bool sawPreCloseCoord = false;
  for (const ChunkShutdownIssue &issue : shutdown.unsavedChunks) {
    if (issue.position == preCloseFailures[0].position &&
        issue.error == "injected save failure") {
      sawPreCloseCoord = true;
      break;
    }
  }
  require(sawPreCloseCoord,
          "shutdown unsavedChunks includes failed async generated-chunk coordinate");
}

void testPostProcessingDeferredUntilBlockTickingAndClearedOnSave() {
  // Part A (S4C-P1-2 + S4A-P1-8): Disk-loaded chunk carries PostProcessing
  // offsets (water source + border oak_fence). While missing a neighbor
  // (!blockTicking), PostProcessing must NOT run and must persist intact on save.
  // Once the 3x3 ring becomes Full & blockTicking, postProcessGeneration runs
  // immediately (fluidTick spreads water, updateFromNeighbourShapes connects
  // border fence east=true) and clears PostProcessing before saving.
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos center{0, 0};
  const ChunkTicketPos east{1, 0};
  const ChunkTicketPos missing{-1, -1};
  seedNeighborhood(store, center, 1);

  // Build center chunk (0, 0) with stone floor at y=0, water source at (8, 1, 8),
  // and border oak_fence at (15, 1, 5) with PostProcessing marks for both.
  {
    nbt::RootTag root;
    root.name = "Level";
    root.value = nbt::Tag::makeCompound();
    add(root.value, "DataVersion", number(3, 4786));
    add(root.value, "xPos", number(3, center.x));
    add(root.value, "zPos", number(3, center.z));
    add(root.value, "Status", string("minecraft:full"));
    add(root.value, "isLightOn", number(1, 1));

    nbt::Tag airP = nbt::Tag::makeCompound();
    add(airP, "Name", string("minecraft:air"));
    nbt::Tag stoneP = nbt::Tag::makeCompound();
    add(stoneP, "Name", string("minecraft:stone"));
    nbt::Tag waterP = nbt::Tag::makeCompound();
    add(waterP, "Name", string("minecraft:water"));
    nbt::Tag fenceP = nbt::Tag::makeCompound();
    add(fenceP, "Name", string("minecraft:oak_fence"));

    std::vector<std::uint16_t> cells(4096, 0);
    for (int z = 0; z < 16; ++z)
      for (int x = 0; x < 16; ++x)
        cells[(0 << 8) | (z << 4) | x] = 1; // stone floor at y=0
    cells[(1 << 8) | (8 << 4) | 8] = 2;     // water source at (8, 1, 8)
    cells[(1 << 8) | (5 << 4) | 15] = 3;    // oak_fence at (15, 1, 5)

    nbt::Tag states = nbt::Tag::makeCompound();
    add(states, "palette",
        list(10, {std::move(airP), std::move(stoneP), std::move(waterP),
                  std::move(fenceP)}));
    add(states, "data", nbt::Tag::makeLongArray(packedCells(cells, 4)));
    nbt::Tag section = nbt::Tag::makeCompound();
    add(section, "Y", number(1, 0));
    add(section, "block_states", std::move(states));
    add(root.value, "sections", list(10, {std::move(section)}));

    // Section index 4 corresponds to sectionY=0 in (-64..320).
    std::vector<nbt::Tag> postOuter;
    for (int s = 0; s < 24; ++s) {
      if (s == 4) {
        postOuter.push_back(list(
            2, {nbt::Tag::makeShort(
                    worldgen::ProtoChunk::packOffsetCoordinates(8, 1, 8)),
                nbt::Tag::makeShort(
                    worldgen::ProtoChunk::packOffsetCoordinates(15, 1, 5))}));
      } else {
        postOuter.push_back(nbt::Tag::makeList(0));
      }
    }
    add(root.value, "PostProcessing", list(9, std::move(postOuter)));
    store->setPayload(center, nbt::writeRoot(root));
  }
  // East chunk (1, 0) has solid stone at (16, 1, 5) to connect the fence.
  store->setPayload(east, makeChunkNbt(east));
  store->erasePayload(missing);

  // Phase 1: Without full 3x3 ring, PostProcessing does NOT run and survives save.
  {
    World world(-64, 320);
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z) &&
                     world.isChunkLoaded(east.x, east.z);
            }),
            "post-process phase 1 loads center and east");
    require(!manager.tickReadiness(center).blockTicking,
            "center is not block-ticking while (-1,-1) is missing");
    require(world.getBlock({15, 1, 5}).getView("east") == "false",
            "border fence does not post-process before block-ticking");
    require(world.getBlock({9, 1, 8}).isAir(),
            "water does not spread via postProcessGeneration before block-ticking");
    // Touch an unrelated block so close() writes center back to store.
    require(manager.setBlock({0, 1, 0}, Blocks::GLASS.defaultState()),
            "phase 1 edit succeeds");
    require(manager.close().complete, "phase 1 close succeeds");

    const auto persisted = store->latestPayload(center);
    require(persisted.has_value(), "phase 1 saved center chunk");
    const DecodedChunk decoded = decodeChunkNbt(*persisted);
    require(decoded.status == DecodeStatus::Ok &&
                decoded.postProcessing.size() == 24 &&
                decoded.postProcessing[4].size() == 2,
            "unprocessed PostProcessing offsets are preserved when saved before block-ticking");
  }

  // Phase 2: Add missing neighbor (-1,-1) so 3x3 ring completes and center
  // transitions to block-ticking -> postProcessGeneration runs & clears!
  store->setPayload(missing, makeChunkNbt(missing));
  {
    World world(-64, 320);
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return manager.tickReadiness(center).blockTicking;
            }),
            "phase 2 center reaches block-ticking once 3x3 ring is Full");
    require(world.getBlock({15, 1, 5}).getView("east") == "true",
            "postProcessGeneration connects border oak_fence to east stone");
    require(world.getBlock({9, 1, 8}).is(Blocks::WATER) &&
                world.getBlock({7, 1, 8}).is(Blocks::WATER),
            "postProcessGeneration immediately runs fluidTick spreading water");
    require(manager.close().complete, "phase 2 close succeeds");

    const auto persisted = store->latestPayload(center);
    require(persisted.has_value(), "phase 2 saved center chunk");
    const DecodedChunk decoded = decodeChunkNbt(*persisted);
    require(decoded.status == DecodeStatus::Ok &&
                decoded.postProcessing.size() == 24,
            "phase 2 saved chunk has PostProcessing slots");
    for (const auto &sec : decoded.postProcessing)
      require(sec.empty(),
              "postProcessGeneration clears PostProcessing before save");
  }
}

void testDiskLoadedChunkPreservesValidHeightmapsAndRebuildsOnlyMissing() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos pos{21, -3};

  // Build chunk with stone at y=0..15 in section Y=0 (so block-scanned height is 15),
  // but saved WORLD_SURFACE encodes height 42 at (3, 5) and OCEAN_FLOOR encodes 30.
  // MOTION_BLOCKING has invalid word count (3 != 37), MOTION_BLOCKING_NO_LEAVES is omitted.
  nbt::RootTag root = nbt::parseRoot(makeChunkNbt(pos));
  Heightmap savedSurface(HeightmapType::WorldSurface, -64, 384);
  Heightmap savedOcean(HeightmapType::OceanFloor, -64, 384);
  (void)savedSurface.raiseHeight(3, 5, 43); // highestTaken = 42
  (void)savedOcean.raiseHeight(3, 5, 31);   // highestTaken = 30
  auto toLongs = [](std::span<const std::uint64_t> raw) {
    std::vector<std::int64_t> out;
    out.reserve(raw.size());
    for (std::uint64_t w : raw)
      out.push_back(static_cast<std::int64_t>(w));
    return out;
  };
  nbt::Tag hmTag = nbt::Tag::makeCompound();
  add(hmTag, "WORLD_SURFACE",
      nbt::Tag::makeLongArray(toLongs(savedSurface.rawData())));
  add(hmTag, "OCEAN_FLOOR",
      nbt::Tag::makeLongArray(toLongs(savedOcean.rawData())));
  add(hmTag, "MOTION_BLOCKING", nbt::Tag::makeLongArray({1, 2, 3})); // invalid length
  add(root.value, "Heightmaps", std::move(hmTag));
  store->setPayload(pos, nbt::writeRoot(root));

  World world(-64, 320);
  WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
  manager.setForced(pos, true);
  require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
          "heightmap preservation fixture loads");

  const int wx = pos.x * 16 + 3;
  const int wz = pos.z * 16 + 5;
  require(world.height(HeightmapType::WorldSurface, wx, wz) == 42,
          "valid saved WORLD_SURFACE heightmap is preserved without block rebuild");
  require(world.height(HeightmapType::OceanFloor, wx, wz) == 30,
          "valid saved OCEAN_FLOOR heightmap is preserved without block rebuild");
  require(world.height(HeightmapType::MotionBlocking, wx, wz) == 15,
          "invalid-length MOTION_BLOCKING heightmap is rebuilt from blocks");
  require(world.height(HeightmapType::MotionBlockingNoLeaves, wx, wz) == 15,
          "missing MOTION_BLOCKING_NO_LEAVES heightmap is rebuilt from blocks");
  require(manager.close().complete, "heightmap fixture closes cleanly");
}

void testIncrementalTerrainSaveSerializesResidentHeightmaps() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos pos{22, -4};
  store->setPayload(pos, makeChunkNbt(pos));

  World world(-64, 320);
  WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
  manager.setForced(pos, true);
  require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
          "incremental heightmap chunk loads");

  const int wx = pos.x * 16 + 4;
  const int wz = pos.z * 16 + 7;
  // Place stone at y = 25 and leaves at y = 30 to exercise all 4 heightmaps.
  require(world.setBlock(Pos{wx, 25, wz}, Blocks::STONE.defaultState(), 3),
          "place stone for incremental heightmap update");
  require(world.setBlock(Pos{wx, 30, wz}, Blocks::OAK_LEAVES.defaultState(), 3),
          "place oak_leaves for incremental heightmap update");
  require(world.height(HeightmapType::WorldSurface, wx, wz) == 30 &&
              world.height(HeightmapType::OceanFloor, wx, wz) == 30 &&
              world.height(HeightmapType::MotionBlocking, wx, wz) == 30 &&
              world.height(HeightmapType::MotionBlockingNoLeaves, wx, wz) == 25,
          "live heightmaps reflect stone@25 + leaves@30 before save");

  require(manager.close().complete, "incremental heightmap chunk saves cleanly");

  const StoreReadResult saved = store->readChunk(pos);
  require(saved.status == StoreReadStatus::Found, "saved incremental chunk present");
  const nbt::RootTag savedRoot = nbt::parseRoot(saved.nbt);
  const nbt::Tag *hmCompound = savedRoot.value.get("Heightmaps");
  require(hmCompound && hmCompound->isCompound(),
          "incremental terrain save preserves non-empty Heightmaps compound");
  for (const char *key : {"WORLD_SURFACE", "OCEAN_FLOOR", "MOTION_BLOCKING",
                          "MOTION_BLOCKING_NO_LEAVES"}) {
    const nbt::Tag *arr = hmCompound->get(key);
    require(arr && arr->isLongArray() && arr->asLongs().size() == 37,
            "incremental terrain save serializes 37-long heightmap array");
  }

  // Reload into a fresh World and verify decoded heightmaps match live post-edit values.
  const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(saved.nbt);
  require(decoded.status == terrain::DecodeStatus::Ok &&
              decoded.heightmaps.size() == 4,
          "decoded incremental save contains all 4 persisted heightmaps");
  Heightmap reloadedNoLeaves(HeightmapType::MotionBlockingNoLeaves, -64, 384);
  const auto itNoLeaves =
      decoded.heightmaps.find(HeightmapType::MotionBlockingNoLeaves);
  require(itNoLeaves != decoded.heightmaps.end(),
          "MOTION_BLOCKING_NO_LEAVES present on disk");
  (void)reloadedNoLeaves.setRawData(
      itNoLeaves->second, 320, [](int, int, int) { return Blocks::AIR.defaultState(); });
  require(reloadedNoLeaves.firstAvailable(4, 7) == 26,
          "persisted MOTION_BLOCKING_NO_LEAVES matches post-edit stone height");

  Heightmap reloadedSurface(HeightmapType::WorldSurface, -64, 384);
  const auto itSurface = decoded.heightmaps.find(HeightmapType::WorldSurface);
  require(itSurface != decoded.heightmaps.end(), "WORLD_SURFACE present on disk");
  (void)reloadedSurface.setRawData(
      itSurface->second, 320, [](int, int, int) { return Blocks::AIR.defaultState(); });
  require(reloadedSurface.firstAvailable(4, 7) == 31,
          "persisted WORLD_SURFACE matches post-edit leaves height");
}

void testSavedTickDelaysStayRelativeUntilFirstBlockTicking() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos center{25, 4};
  const ChunkTicketPos missing{center.x + 1, center.z + 1};
  seedNeighborhood(store, center, 1);
  store->setPayload(center, makeSavedTickChunkNbt(center));
  store->erasePayload(missing);

  // Load at gameTime=100 while missing neighbor keeps chunk non-block-ticking.
  // Advance gameTime to 200 and save: relative delays (5 and 7) must NOT have elapsed!
  {
    World world(-64, 320);
    world.setGameTime(100);
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z) &&
                     !manager.tickReadiness(center).blockTicking;
            }),
            "relative-tick chunk loads at Full without block-ticking");
    world.setGameTime(200);
    manager.serverTick(true, true);
    require(manager.setBlock({center.x * 16, 1, center.z * 16},
                             Blocks::GLASS.defaultState()),
            "dirty edit forces save of pending relative ticks");
    require(manager.close().complete, "relative-tick phase 1 closes cleanly");

    const DecodedChunk saved = decodeChunkNbt(*store->latestPayload(center));
    require(saved.blockTicks.size() == 3 && saved.fluidTicks.size() == 1 &&
                saved.blockTicks[0].delay == 5 &&
                saved.fluidTicks[0].delay == 7,
            "unpacked-deferred ticks persist original relative delays across elapsed gameTime");
  }

  // Reload at gameTime=250 with full 3x3 ring -> unpacks at gameTime=250!
  store->setPayload(missing, makeChunkNbt(missing));
  {
    World world(-64, 320);
    world.setGameTime(250);
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return manager.tickReadiness(center).blockTicking;
            }),
            "relative-tick phase 2 reaches block-ticking");
    const ChunkTickSnapshot snap = world.snapshotChunkTicks(center.x, center.z);
    require(snap.blockTicks.size() == 3 && snap.fluidTicks.size() == 1 &&
                snap.blockTicks[0].trigger == 255 &&
                snap.fluidTicks[0].first.trigger == 257,
            "ticks unpack relative to gameTime when chunk first reaches block-ticking");
    require(manager.close().complete, "relative-tick phase 2 closes cleanly");
  }
}

void testAutoSaveOffPausesNormalSavesAndUnloadsWhileAllowingForcedSave() {
  // 1) Verify S4D-P1-5 default: saveOnlyOnUnload() defaults to false and
  //    newly generated resident chunks autosave on normal serverTick!
  {
    class FastGen final : public worldgen::ChunkGenerator {
    public:
      int minY() const noexcept override { return -64; }
      int height() const noexcept override { return 384; }
      void fillFromNoise(worldgen::WorldGenRegion &,
                         worldgen::ProtoChunk &chunk,
                         std::int64_t) override {
        const int bx = chunk.pos().x << 4;
        const int bz = chunk.pos().z << 4;
        chunk.setBlockState(bx, 0, bz, Blocks::STONE.defaultState(), 3);
      }
    };
    auto store = std::make_shared<FakeStore>();
    auto gen = std::make_shared<FastGen>();
    World world(-64, 320);
    WorldChunkManager manager(world, store, 2, 4, knownEmptyEntityData, {},
                              gen);
    require(!manager.saveOnlyOnUnload(),
            "S4D-P1-5: saveOnlyOnUnload defaults to false");
    require(manager.autoSaveEnabled(),
            "S4D-P1-4: autoSaveEnabled defaults to true");
    AutosaveLimits immediate;
    immediate.cooldown = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(immediate);

    manager.setForced({0, 0}, true);
    require(waitManager(manager, [&] { return world.isChunkLoaded(0, 0); }),
            "generated chunk installs");
    for (int i = 0; i < 40 && !store->latestPayload({0, 0}).has_value(); ++i) {
      manager.serverTick(true, true);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(store->latestPayload({0, 0}).has_value(),
            "S4D-P1-5: newly generated dirty resident chunk autosaves by default");
    require(manager.close().complete, "S4D-P1-5 generator manager closes");
  }

  // 2) Verify S4D-P1-4: setAutoSaveEnabled(false) suspends BOTH held autosaves
  //    AND unload saves/unloads, while saveAllDirtyChunks(true) still forces
  //    persistence and setAutoSaveEnabled(true) resumes deferred unloads!
  {
    auto store = std::make_shared<FakeStore>();
    const ChunkTicketPos pos{31, 0};
    store->setPayload(pos, makeChunkNbt(pos));
    World world(-64, 320);
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    AutosaveLimits immediate;
    immediate.cooldown = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(immediate);

    manager.setForced(pos, true);
    require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
            "save-off fixture loads");

    manager.setAutoSaveEnabled(false);
    require(!manager.autoSaveEnabled(), "autoSaveEnabled reflects false");
    require(manager.setBlock({pos.x * 16, 0, pos.z * 16},
                             Blocks::DIAMOND_BLOCK.defaultState()),
            "save-off edit succeeds");
    for (int i = 0; i < 10; ++i)
      manager.serverTick(true, true);
    require(store->writeCallCount() == 0,
            "save-off suspends normal held dirty autosaves");

    // Drop demand while save-off is active: must neither write nor unload!
    manager.setForced(pos, false);
    for (int i = 0; i < 10; ++i) {
      manager.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(store->writeCallCount() == 0,
            "save-off suspends unload terrain writes");
    require(world.isChunkLoaded(pos.x, pos.z),
            "save-off defers chunk unloads");

    // Explicit forced save (/save-all flush) still writes while save-off is active!
    require(manager.saveAllDirtyChunks(/*flush=*/true) >= 1,
            "explicit saveAllDirtyChunks persists dirty chunk during save-off");
    require(store->writeCallCount() == 1,
            "forced save wrote dirty chunk during save-off");
    require(world.isChunkLoaded(pos.x, pos.z),
            "forced save during save-off still does not unload deferred chunk");
    const DecodedChunk forcedSaved = decodeChunkNbt(store->writes().back());
    require(forcedSaved.status == DecodeStatus::Ok &&
                forcedSaved.sections[0].blockStates->palette
                    [forcedSaved.sections[0].blockStates->cell(0)]
                        .name == "minecraft:diamond_block",
            "forced save wrote latest diamond_block edit");

    // Re-enable autosave (/save-on): deferred unload now completes cleanly!
    manager.setAutoSaveEnabled(true);
    require(waitManager(manager, [&] { return !world.isChunkLoaded(pos.x, pos.z); }),
            "save-on resumes deferred chunk eviction");
    require(manager.close().complete, "save-off/save-on fixture closes cleanly");
  }
}

void testDirectFullGeneratedChunkBlendingDataSurvivesSaveAndReload() {
  // S4A-P0-2: Direct-encode generated chunk carrying BlendingData must persist
  // `blending_data` through WorldChunkManager::scheduleSave and reload intact.
  class BlendingGen final : public worldgen::ChunkGenerator {
  public:
    int minY() const noexcept override { return -64; }
    int height() const noexcept override { return 384; }
    void fillFromNoise(worldgen::WorldGenRegion &,
                       worldgen::ProtoChunk &chunk,
                       std::int64_t) override {
      const int bx = chunk.pos().x << 4;
      const int bz = chunk.pos().z << 4;
      chunk.setBlockState(bx, 0, bz, Blocks::STONE.defaultState(), 3);
      auto bd = std::make_shared<worldgen::BlendingData>(-4, 24);
      bd->heights.fill(63.0);
      bd->heights[0] = 71.5;
      chunk.setBlendingDataRaw(std::move(bd));
    }
  };
  auto store = std::make_shared<FakeStore>();
  auto gen = std::make_shared<BlendingGen>();
  const ChunkTicketPos pos{7, -2};
  {
    World world(-64, 320);
    WorldChunkManager manager(world, store, 2, 4, knownEmptyEntityData, {}, gen);
    manager.setForced(pos, true);
    require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
            "S4A-P0-2: direct generated blending chunk installs");
    const WorldChunk *wc = nullptr;
    (void)world.isLoaded(Pos{pos.x * 16, 0, pos.z * 16}, wc);
    require(wc != nullptr && wc->hasBlendingData(),
            "S4A-P0-2: live installed WorldChunk carries BlendingData");
    require(manager.close().complete, "S4A-P0-2: direct generator manager closes");
  }
  const auto persisted = store->latestPayload(pos);
  require(persisted.has_value(), "S4A-P0-2: direct generated chunk saved to store");
  const DecodedChunk decoded = decodeChunkNbt(*persisted);
  require(decoded.status == DecodeStatus::Ok &&
              decoded.blendingDataTag.has_value(),
          "S4A-P0-2: saved Full NBT contains blending_data");
  {
    World world2(-64, 320);
    WorldChunkManager manager2(world2, store, 2, 4, knownEmptyEntityData);
    manager2.setForced(pos, true);
    require(waitManager(manager2, [&] { return world2.isChunkLoaded(pos.x, pos.z); }),
            "S4A-P0-2: saved blending chunk reloads");
    const WorldChunk *wc2 = nullptr;
    (void)world2.isLoaded(Pos{pos.x * 16, 0, pos.z * 16}, wc2);
    require(wc2 != nullptr && wc2->hasBlendingData(),
            "S4A-P0-2: reloaded WorldChunk preserves BlendingData");
    const auto *bd2 = static_cast<const worldgen::BlendingData *>(
        wc2->blendingDataRaw().get());
    require(bd2 != nullptr && bd2->minSectionY == -4 &&
                bd2->sectionCount == 24 && bd2->heights[0] == 71.5,
            "S4A-P0-2: reloaded BlendingData matches original heights");
    require(manager2.close().complete, "S4A-P0-2: reload manager closes");
  }
}

void testPrepareTickingChunkTriggersOnLoadingLevelWithoutSimulationOrEntityData() {
  // S4A-P1-8 + S4C-P1-2 + S4D-P1-3: prepareTickingChunk (postProcessGeneration
  // + startTickingChunk) triggers on loading-ticket promotion to BLOCK_TICKING
  // (loadingLevel <= 32 + 3x3 Full ring), completely independent of simulation
  // level and entityDataReady; tick execution remains separately gated!
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos center{40, 0};
  const ChunkTicketPos east{41, 0};
  seedNeighborhood(store, center, 1);

  {
    nbt::RootTag root;
    root.name = "Level";
    root.value = nbt::Tag::makeCompound();
    add(root.value, "DataVersion", number(3, 4786));
    add(root.value, "xPos", number(3, center.x));
    add(root.value, "zPos", number(3, center.z));
    add(root.value, "Status", string("minecraft:full"));
    add(root.value, "isLightOn", number(1, 1));

    nbt::Tag airP = nbt::Tag::makeCompound();
    add(airP, "Name", string("minecraft:air"));
    nbt::Tag stoneP = nbt::Tag::makeCompound();
    add(stoneP, "Name", string("minecraft:stone"));
    nbt::Tag waterP = nbt::Tag::makeCompound();
    add(waterP, "Name", string("minecraft:water"));
    nbt::Tag fenceP = nbt::Tag::makeCompound();
    add(fenceP, "Name", string("minecraft:oak_fence"));

    std::vector<std::uint16_t> cells(4096, 0);
    for (int z = 0; z < 16; ++z)
      for (int x = 0; x < 16; ++x)
        cells[(0 << 8) | (z << 4) | x] = 1;
    cells[(1 << 8) | (8 << 4) | 8] = 2;  // water source at (cx*16+8, 1, 8)
    cells[(1 << 8) | (5 << 4) | 15] = 3; // border oak_fence at (cx*16+15, 1, 5)

    nbt::Tag states = nbt::Tag::makeCompound();
    add(states, "palette",
        list(10, {std::move(airP), std::move(stoneP), std::move(waterP),
                  std::move(fenceP)}));
    add(states, "data", nbt::Tag::makeLongArray(packedCells(cells, 4)));
    nbt::Tag section = nbt::Tag::makeCompound();
    add(section, "Y", number(1, 0));
    add(section, "block_states", std::move(states));
    add(root.value, "sections", list(10, {std::move(section)}));

    std::vector<nbt::Tag> postOuter;
    for (int s = 0; s < 24; ++s) {
      if (s == 4) {
        postOuter.push_back(list(
            2, {nbt::Tag::makeShort(
                    worldgen::ProtoChunk::packOffsetCoordinates(8, 1, 8)),
                nbt::Tag::makeShort(
                    worldgen::ProtoChunk::packOffsetCoordinates(15, 1, 5))}));
      } else {
        postOuter.push_back(nbt::Tag::makeList(0));
      }
    }
    add(root.value, "PostProcessing", list(9, std::move(postOuter)));
    add(root.value, "block_ticks",
        list(10, {savedTickTag("minecraft:stone",
                               {center.x * 16 + 2, 0, center.z * 16 + 2}, 5, 0)}));
    add(root.value, "fluid_ticks",
        list(10, {savedTickTag("minecraft:water",
                               {center.x * 16 + 3, 0, center.z * 16 + 3}, 7, 0)}));
    store->setPayload(center, nbt::writeRoot(root));
  }
  store->setPayload(east, makeChunkNbt(east));

  auto unavailableEntities = [](const ChunkTicketPos &) {
    return EntityChunkDataResult{EntityChunkDataResult::Status::Unavailable,
                                 "unavailable entity probe"};
  };

  World world(-64, 320);
  world.setGameTime(300);
  WorldChunkManager manager(world, store, 3, 2, unavailableEntities);
  // Add a loading-only ticket at level 32 (BlockTickingLevel) on center:
  // propagates level 33 (Full) to the 3x3 ring without adding any simulation
  // ticket, while entityDataReady is false!
  const Ticket loadingOnly(ticket_types::PlayerLoading,
                           ticket_levels::BlockTickingLevel);
  const std::array<TicketOperation, 1> addLoading{
      TicketOperation::add(center, loadingOnly)};
  manager.applyTicketUpdate(
      manager.ticketSources().tickets().applyBatch(addLoading));

  require(waitManager(manager, [&] {
            return manager.tickReadiness(center).blockTickPrepared;
          }),
          "loading-only level 32 + 3x3 Full ring promotes blockTickPrepared");
  const ChunkTickReadiness readiness = manager.tickReadiness(center);
  require(readiness.blockTickPrepared && !readiness.blockTicking &&
              !readiness.entityDataReady &&
              readiness.simulationLevel > ticket_levels::BlockTickingLevel,
          "blockTickPrepared is independent of simulationLevel and entityDataReady");
  require(world.getBlock({center.x * 16 + 15, 1, 5}).getView("east") == "true",
          "postProcessGeneration connects border fence on loading-ticket promotion");
  require(world.getBlock({center.x * 16 + 9, 1, 8}).is(Blocks::WATER),
          "postProcessGeneration spreads water on loading-ticket promotion");
  const ChunkTickSnapshot unpacked = world.snapshotChunkTicks(center.x, center.z);
  require(unpacked.blockTicks.size() == 1 &&
              unpacked.blockTicks[0].trigger == 305,
          "startTickingChunk unpacks saved block tick relative to gameTime=300");
  bool foundSavedFluid = false;
  for (const auto &[ft, fref] : unpacked.fluidTicks) {
    if (ft.pos == (Pos{center.x * 16 + 3, 0, center.z * 16 + 3}) &&
        ft.trigger == 307) {
      foundSavedFluid = true;
    }
  }
  require(foundSavedFluid,
          "startTickingChunk unpacks saved fluid tick relative to gameTime=300");

  // Execution remains gated while !blockTicking: advancing past trigger=305
  // must NOT execute the unpacked block tick!
  for (int i = 0; i < 10; ++i)
    manager.serverTick(true, true);
  require(world.hasScheduledTick({center.x * 16 + 2, 0, center.z * 16 + 2},
                                 BlockRef(Blocks::STONE)),
          "tick execution remains gated while blockTicking is false");
  require(manager.close().complete, "loading-driven prepareTickingChunk closes");
}

void testPendingSavedTicksReserveDeduplicationKeysBeforeUnpack() {
  // Track 4-D P1 (LevelChunkTicks.java:27-32, 54-71, 108-118):
  // Pending saved ticks reserve (pos, type) keys in ticksPerPosition on chunk
  // install so hasScheduledTick/hasFluidTick return true and duplicate live
  // scheduling is suppressed before startTickingChunk unpacks them.
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos center{46, 0};
  const ChunkTicketPos missing{47, 1};
  seedNeighborhood(store, center, 1);
  store->setPayload(center, makeSavedTickChunkNbt(center));
  store->erasePayload(missing);

  const Pos savedBlockPos{center.x * 16, 0, center.z * 16};
  const Pos savedFluidPos{center.x * 16 + 2, 0, center.z * 16};
  const Pos distinctBlockPos{center.x * 16 + 5, 0, center.z * 16};
  const BlockRef stoneRef(Blocks::STONE);
  const FluidRef waterRef = Fluids::water();

  {
    World world(-64, 320);
    world.setGameTime(100);
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(center.x, center.z) &&
                     !manager.tickReadiness(center).blockTickPrepared;
            }),
            "pending-reservation chunk installs at Full before prepareTickingChunk");
    require(world.chunkTickCount(center.x, center.z) == 0,
            "pending saved ticks are not unpacked into live heap yet");
    require(world.hasScheduledTick(savedBlockPos, stoneRef),
            "hasScheduledTick returns true for pending saved block tick");
    require(world.hasFluidTick(savedFluidPos, waterRef),
            "hasFluidTick returns true for pending saved fluid tick");

    // Duplicate live scheduling for reserved keys must be suppressed!
    require(!world.scheduleTick(
                ScheduledTick{savedBlockPos, stoneRef, 102, 0, 99}),
            "duplicate live block tick is suppressed by pending saved reservation");
    require(!world.scheduleFluidTick(
                ScheduledTick{savedFluidPos, BlockRef{}, 102, 0, 100}, waterRef),
            "duplicate live fluid tick is suppressed by pending saved reservation");
    require(world.chunkTickCount(center.x, center.z) == 0,
            "suppressed duplicates did not enter live tick heaps");

    // Non-colliding live tick in the same chunk still schedules normally.
    require(world.scheduleTick(
                ScheduledTick{distinctBlockPos, stoneRef, 109, 0, 101}),
            "distinct live block tick schedules alongside pending reservations");
    require(world.chunkTickCount(center.x, center.z) == 1,
            "only the distinct live tick entered the live heap");

    // Unload before unpack: reservations must clean up cleanly with the container.
    manager.setForced(center, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(center.x, center.z);
            }),
            "chunk with pending tick reservations evicts cleanly");
    require(!world.hasScheduledTick(savedBlockPos, stoneRef) &&
                !world.hasFluidTick(savedFluidPos, waterRef),
            "eviction clears pending saved tick reservations");
    require(manager.close().complete, "pending-reservation phase 1 closes");
  }

  // Phase 2: Complete 3x3 ring -> startTickingChunk unpacks ALL original saved
  // ticks (including duplicates in the saved list) via unchecked insertion!
  store->setPayload(missing, makeChunkNbt(missing));
  {
    World world(-64, 320);
    world.setGameTime(200);
    WorldChunkManager manager(world, store, 3, 10, knownEmptyEntityData);
    manager.setForced(center, true);
    require(waitManager(manager, [&] {
              return manager.tickReadiness(center).blockTickPrepared;
            }),
            "pending-reservation phase 2 triggers prepareTickingChunk");
    const ChunkTickSnapshot snap = world.snapshotChunkTicks(center.x, center.z);
    // 3 original saved block ticks (including duplicate pair at savedBlockPos)
    // + 1 distinct live block tick saved in phase 1 = 4 block ticks, 1 fluid tick!
    require(snap.blockTicks.size() == 4 && snap.fluidTicks.size() == 1,
            "startTickingChunk unpacks all original saved ticks past their own reservations");
    require(manager.close().complete, "pending-reservation phase 2 closes");
  }
}

} // namespace


// E-04：含 Mob 的区块经受管撤票卸载 -> 实体区存盘 -> 重载恢复。
// 复用 FakeStore / FakeEntityStore 夹具，但走完整 NBT 字节（patchEntitySequence ->
// encodeEntityChunk -> FakeEntityStore -> decodeEntityChunk -> installLoaded）。
void testMobEntityStoreLifecycle() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos position{-121, 83};
  terrain->setPayload(position, makeChunkNbt(position));
  const double baseX = position.x * 16.0;
  const double baseZ = position.z * 16.0;

  World source(-64, 320);
  source.loadChunk(position.x, position.z);
  auto cow = createMob(source, "minecraft:cow");
  require(cow != nullptr, "create cow");
  cow->setPos({baseX + 3.5, 2.0, baseZ + 3.5});
  cow->setHealth(9.0f);
  cow->setPersistenceRequired();
  cow->setNoAi(true);
  cow->setLeftHanded(true);
  cow->setCustomName(std::string(R"({"text":"Bessie"})"));
  cow->noActionTime = 123;
  source.addEntity(cow);
  const auto chicken = createMob(source, "minecraft:chicken");
  require(chicken != nullptr, "create chicken");
  chicken->setPos({baseX + 3.5, 2.0, baseZ + 3.5});
  chicken->setPersistenceRequired();
  source.addEntity(chicken);
  require(chicken->startRiding(*cow, true, false), "chicken rides cow");
  auto zombie = createMob(source, "minecraft:zombie");
  require(zombie != nullptr, "create zombie");
  zombie->setPos({baseX + 6.5, 2.0, baseZ + 6.5});
  zombie->yaw = 90.0f;
  zombie->setYHeadRot(90.0f);
  zombie->setHealth(12.0f);
  source.addEntity(zombie);

  const auto snapshot =
      source.snapshotChunkItemEntities(position.x, position.z);
  require(!snapshot.hasUnsupported, snapshot.detail);
  require(snapshot.records.size() == 2,
          "passenger must be nested, got " +
              std::to_string(snapshot.records.size()));
  require(std::holds_alternative<entity_codec::GeneralEntityData>(
              snapshot.records[0].payload) &&
              std::holds_alternative<entity_codec::GeneralEntityData>(
                  snapshot.records[1].payload),
          "mob records must be general entity records");
  std::string error;
  nbt::RootTag entityRoot =
      entity_codec::emptyEntityRoot(position.x, position.z);
  require(entity_codec::patchEntitySequence(entityRoot, snapshot.records,
                                            error),
          error);
  entities->setPayload(position, entity_codec::encodeEntityChunk(entityRoot));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(position, true);
    const auto rngBefore = [&] {
      auto probe = world.random;
      return probe.nextLong();
    }();
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.entities.size() == 3;
            }),
            "mob chunk installs with its passenger");
    const auto rngAfter = [&] {
      auto probe = world.random;
      return probe.nextLong();
    }();
    require(rngBefore == rngAfter,
            "managed mob load must not consume World random");

    Mob *loadedCow = nullptr;
    Mob *loadedZombie = nullptr;
    for (const auto &entity : world.entities) {
      if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
        if (mob->typeName() == "minecraft:cow")
          loadedCow = mob;
        if (mob->typeName() == "minecraft:zombie")
          loadedZombie = mob;
      }
    }
    require(loadedCow && loadedZombie, "both mobs materialized");
    require(loadedCow->isPersistenceRequired() && loadedCow->isNoAi() &&
                loadedCow->isLeftHanded(),
            "cow persistent flags survive the store");
    require(loadedCow->noActionTime == 0,
            "cow noActionTime must not be persisted or restored");
    require(std::abs(loadedCow->health() - 9.0f) < 1e-6, "cow health survives");
    require(loadedCow->customName() ==
                std::optional<std::string>(R"({"text":"Bessie"})"),
            "cow custom name survives");
    require(loadedCow->getPassengers().size() == 1,
            "riding tree survives the store");
    require(loadedZombie->yaw == 90.0f &&
                loadedZombie->getYHeadRot() == 90.0f,
            "zombie rotation survives");
    require(std::abs(loadedZombie->health() - 12.0f) < 1e-6,
            "zombie health survives");

    // 撤票卸载：若 managedChunkPersistenceState 仍拒绝 Mob，这里会失败。
    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "mob chunk unloads (persistence gate accepts mobs)");
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              const auto payload = entities->payload(position);
              if (!payload)
                return false;
              const auto decoded = entity_codec::decodeEntityChunk(*payload);
              return decoded.status == entity_codec::DecodeStatus::Ok &&
                     decoded.records.size() == 2;
            }),
            "mob entity payload is written back");
    const auto saved =
        entity_codec::decodeEntityChunk(*entities->payload(position));
    require(saved.status == entity_codec::DecodeStatus::Ok &&
                std::holds_alternative<entity_codec::GeneralEntityData>(
                    saved.records[0].payload) &&
                std::holds_alternative<entity_codec::GeneralEntityData>(
                    saved.records[1].payload),
            "saved entity payload keeps mob records");

    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z) &&
                     world.entities.size() == 3;
            }),
            "mob chunk reloads after save");
    Mob *reloadedCow = nullptr;
    Mob *reloadedZombie = nullptr;
    for (const auto &entity : world.entities) {
      if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
        if (mob->typeName() == "minecraft:cow")
          reloadedCow = mob;
        if (mob->typeName() == "minecraft:zombie")
          reloadedZombie = mob;
      }
    }
    require(reloadedCow && reloadedZombie, "mobs reload");
    require(reloadedCow->isPersistenceRequired() && reloadedCow->isNoAi() &&
                reloadedCow->isLeftHanded() &&
                reloadedCow->noActionTime == 0,
            "reloaded cow keeps flags and resets noActionTime");
    require(reloadedCow->getPassengers().size() == 1,
            "reloaded cow keeps its passenger");
    require(std::abs(reloadedZombie->health() - 12.0f) < 1e-6,
            "reloaded zombie keeps health");
    require(world.chunkEntityOrderForTest(position.x, position.z).size() == 2,
            "reloaded chunk keeps two top-level mob records");
    require(manager.close().complete, "mob manager closes");
  }
  std::cout << "mob_entity install=1 rng_unchanged=1 unload=1 save=1 "
               "reload=1 passenger=1"
            << std::endl;
}

void testNonMobEntityStoreLifecycle() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos pos{-121, 83};
  terrain->setPayload(pos, makeChunkNbt(pos));
  World world(-64, 320);
  WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                            entities);
  manager.setForced(pos, true);
  require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
          "non-mob fixture loads");

  const Vec3 origin{pos.x * 16.0 + 4.5, 2.0, pos.z * 16.0 + 4.5};
  auto arrow = std::make_shared<Arrow>();
  arrow->setPos(origin);
  arrow->deltaMovement = {0.125, -0.25, 0.5};
  arrow->setCritArrow(true);
  arrow->setPierceLevel(2);
  auto boat = std::make_shared<Boat>(world, origin, "minecraft:spruce_boat",
                                    "minecraft:spruce_boat");
  auto stand = std::make_shared<ArmorStand>(world, origin);
  stand->setSmall(true);
  auto bolt = std::make_shared<LightningBolt>();
  bolt->setPos(origin);
  auto hook = std::make_shared<FishingHook>();
  hook->setPos(origin);
  world.addEntity(arrow);
  world.addEntity(boat);
  world.addEntity(stand);
  world.addEntity(bolt);
  world.addEntity(hook);
  require(world.entities.size() == 5, "all five entities must be resident");
  const auto arrowId = arrow->uuid;
  const auto boatId = boat->uuid;
  const auto standId = stand->uuid;

  manager.setForced(pos, false);
  require(waitManager(manager, [&] {
            return !world.isChunkLoaded(pos.x, pos.z) && !manager.isManaged(pos);
          }),
          "projectile, boat, armor stand and noSave entities must allow unload");
  require(world.entities.empty(), "unload must also remove transient entities");
  const auto payload = entities->payload(pos);
  require(payload.has_value(), "missing entity store write");
  const auto saved = entity_codec::decodeEntityChunk(*payload);
  require(saved.status == entity_codec::DecodeStatus::Ok &&
              saved.records.size() == 3,
          "only three persistent roots should be stored: " + saved.detail);

  manager.setForced(pos, true);
  require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
          "saved non-mob chunk reloads");
  require(world.entities.size() == 3, "noSave entities must not reload");
  bool sawArrow = false, sawBoat = false, sawStand = false;
  for (const auto &entity : world.entities) {
    if (auto *a = dynamic_cast<Arrow *>(entity.get()))
      sawArrow = a->uuid == arrowId && a->isCritArrow() &&
                 a->pierceLevel() == 2 && (a->position - origin).lengthSqr() == 0 &&
                 (a->deltaMovement - Vec3{0.125, -0.25, 0.5}).lengthSqr() == 0;
    if (auto *b = dynamic_cast<Boat *>(entity.get()))
      sawBoat = b->uuid == boatId && b->typeName() == "minecraft:spruce_boat";
    if (auto *s = dynamic_cast<ArmorStand *>(entity.get()))
      sawStand = s->uuid == standId && s->isSmall();
  }
  require(sawArrow, "arrow identity, position, motion or flags lost");
  require(sawBoat, "boat identity or wood type lost");
  require(sawStand, "standalone armor stand identity or flags lost");
  require(manager.close().complete, "non-mob manager closes");
}

void testNoDemandUnloadSkipsHeldCooldownAndTickTimeLoop() {
  // 1) Default noDemandCooldown == 0 evicts a mid-save dirtied chunk immediately
  //    without stalling on the 10s held-chunk cooldown.
  {
    const ChunkTicketPos position{182, 0};
    auto store = std::make_shared<FakeStore>();
    store->setPayload(position, makeChunkNbt(position));
    World world(-64, 320);
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "no-demand instant eviction fixture reaches Resident");
    const Pos target{position.x * 16, 0, 0};
    require(manager.setBlock(target, Blocks::AIR.defaultState()),
            "no-demand instant eviction v1 edit succeeds");
    store->setBlockWrites(true);
    manager.serverTick(true, true);
    store->waitForWrite(1);
    manager.setForced(position, false);
    require(manager.setBlock(target, Blocks::GLASS.defaultState()),
            "no-demand instant eviction v2 edit lands during v1 save");
    const auto t0 = std::chrono::steady_clock::now();
    store->releaseWrites();
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z) &&
                     store->successes() == 2;
            }),
            "no-demand chunk evicts immediately without waiting 10s held cooldown");
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - t0)
                               .count();
    require(elapsedMs < 2000,
            "no-demand eviction completes well below held 10s cooldown");
    require(manager.close().complete, "no-demand instant eviction manager closes");
  }

  // 2) Advancing gameTime while a no-demand chunk with pending scheduled ticks
  //    is saving must NOT re-dirty it into an infinite save loop.
  {
    const ChunkTicketPos position{183, 0};
    auto store = std::make_shared<FakeStore>();
    store->setPayload(position, makeSavedTickChunkNbt(position));
    World world(-64, 320);
    world.setGameTime(100);
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "no-demand tick-time fixture reaches Resident");
    // S4D-P1-3 keeps disk-loaded ticks relative until blockTicking; schedule a
    // live tick in the Full chunk so observeTickTime sees live pending ticks
    // during unload save.
    require(world.scheduleTick(
                ScheduledTick{{position.x * 16 + 2, 0, 0},
                              Blocks::STONE.defaultState().block(),
                              world.gameTime() + 9, 0, 50}),
            "no-demand tick-time fixture schedules live pending tick");
    require(world.chunkTickCount(position.x, position.z) > 0,
            "no-demand tick-time fixture has live pending ticks");
    world.setGameTime(102);
    manager.pump();
    store->setBlockWrites(true);
    manager.setForced(position, false);
    store->waitForWrite(1);
    // Advance gameTime repeatedly while the unload write is in flight.
    for (int i = 0; i < 20; ++i)
      manager.serverTick(true, true);
    store->releaseWrites();
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "no-demand chunk with pending ticks evicts cleanly after single save");
    require(store->writeCallCount() == 1 && store->successes() == 1,
            "observeTickTime does not re-dirty no-demand saving chunk");
    require(manager.close().complete, "no-demand tick-time manager closes");
  }
}

void testPersistedLightOpticalEditWhilePausedClearsIsLightOn() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos pos{0, 0};

  // Build a persisted isLightOn=1 template on disk first.
  {
    nbt::RootTag root = decodeChunkNbt(makeTwoSectionAirChunkNbt(pos)).root;
    terrain::ChunkLightPatch patch;
    patch.isLightOn = true;
    terrain::SectionLightPatch sec1;
    sec1.y = 1;
    sec1.blockLight.emplace().fill(0);
    sec1.blockLight->at(0) = 0x55;
    sec1.skyLight.emplace().fill(0xFF);
    patch.sections.push_back(std::move(sec1));
    std::string lightErr;
    require(terrain::patchChunkLight(root, patch, lightErr),
            "seed persisted isLightOn=1 fixture: " + lightErr);
    store->setPayload(pos, terrain::encodeChunkNbt(root));
  }

  World world(0, 64);
  world.enableLighting();
  WorldChunkManager manager(world, store);
  manager.setSaveOnlyOnUnload(false);
  AutosaveLimits limits;
  limits.cooldown = std::chrono::milliseconds{0};
  limits.failureBackoff = std::chrono::milliseconds{0};
  manager.setAutosaveLimitsForTest(limits);
  manager.setForced(pos, true);
  require(waitManager(manager, [&] {
            auto st = manager.managedStatus(pos);
            return st && st->lifecycle.state == ChunkResidencyState::Resident &&
                   st->light && st->light->complete;
          }),
          "isLightOn=1 template loads and settles");

  // Pause LightService, mutate an optical block, and save: disk must NOT retain
  // stale isLightOn=1 with old light nibbles.
  world.lightService()->pauseForTesting();
  require(manager.setBlock({8, 20, 8}, Blocks::REDSTONE_LAMP.defaultState()
                                           .with("lit", "true")),
          "mutate optical block on isLightOn=1 disk chunk while paused");

  const int writesBefore = store->successes();
  for (int i = 0; i < 8 && store->successes() == writesBefore; ++i) {
    manager.serverTick(true, true);
    manager.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(waitManager(manager, [&] {
            return store->successes() > writesBefore;
          }),
          "paused save completes for optically-edited isLightOn=1 chunk");
  {
    auto saved = store->latestPayload(pos);
    require(saved.has_value(), "saved payload present after paused optical edit");
    const DecodedChunk decoded = decodeChunkNbt(*saved);
    require(decoded.status == DecodeStatus::Ok && !decoded.isLightOn,
            "optically-edited isLightOn=1 disk chunk saves isLightOn=0 while light backlogged");
    for (const auto &sec : decoded.sections) {
      require(!sec.blockLight && !sec.skyLight,
              "isLightOn=0 save strips stale light nibbles from isLightOn=1 template");
    }
  }

  // Resume LightService and confirm follow-up save restores isLightOn=1 with fresh light.
  const int writesBeforeResume = store->successes();
  world.lightService()->resumeForTesting();
  require(world.lightService()->flushAndWait(std::chrono::seconds(2)),
          "resumed light flushes after isLightOn=0 invalidation");
  for (int i = 0; i < 10 && store->successes() == writesBeforeResume; ++i) {
    manager.serverTick(true, true);
    manager.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(waitManager(manager, [&] {
            return store->successes() > writesBeforeResume;
          }),
          "follow-up save runs once light converges");
  {
    auto saved = store->latestPayload(pos);
    require(saved.has_value(), "follow-up payload present");
    const DecodedChunk decoded = decodeChunkNbt(*saved);
    require(decoded.status == DecodeStatus::Ok && decoded.isLightOn,
            "follow-up save restores isLightOn=1");
    const auto sec1 = std::find_if(
        decoded.sections.begin(), decoded.sections.end(),
        [](const terrain::Section &s) { return s.y == 1; });
    require(sec1 != decoded.sections.end() &&
                extractNibbleAt(sec1->blockLight, 8, 4, 8) == 15,
            "follow-up save writes fresh BlockLight=15 for edited lamp");
  }
  require(manager.close().complete,
          "persisted-light optical edit test closes cleanly");
  world.disableLighting();
}

void testPassengerUuidLedgerClearedOnUnload() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos position{-125, 87};
  terrain->setPayload(position, makeChunkNbt(position));
  const double baseX = position.x * 16.0;
  const double baseZ = position.z * 16.0;

  World source(-64, 320);
  source.loadChunk(position.x, position.z);
  auto cow = createMob(source, "minecraft:cow");
  require(cow != nullptr, "create vehicle cow");
  cow->setPos({baseX + 4.5, 2.0, baseZ + 4.5});
  cow->setPersistenceRequired();
  cow->setNoAi(true);
  source.addEntity(cow);
  auto chicken = createMob(source, "minecraft:chicken");
  require(chicken != nullptr, "create passenger chicken");
  chicken->setPos({baseX + 4.5, 2.0, baseZ + 4.5});
  chicken->setPersistenceRequired();
  chicken->setNoAi(true);
  source.addEntity(chicken);
  require(chicken->startRiding(*cow, true, false), "chicken mounts cow");

  const auto snapshot =
      source.snapshotChunkItemEntities(position.x, position.z);
  require(!snapshot.hasUnsupported && snapshot.records.size() == 1,
          "vehicle+passenger snapshot has 1 root record");
  std::string err;
  nbt::RootTag entityRoot =
      entity_codec::emptyEntityRoot(position.x, position.z);
  require(entity_codec::patchEntitySequence(entityRoot, snapshot.records, err),
          err);
  entities->setPayload(position, entity_codec::encodeEntityChunk(entityRoot));

  World world(-64, 320);
  WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                            entities);
  manager.setForced(position, true);
  require(waitManager(manager, [&] {
            return world.isChunkLoaded(position.x, position.z) &&
                   world.entities.size() == 2;
          }),
          "vehicle and nested passenger load into World");
  require(manager.entityPositionLedgerSizeForTest() == 2,
          "both vehicle and nested passenger UUIDs are indexed in ledger (got " +
              std::to_string(manager.entityPositionLedgerSizeForTest()) + ")");

  manager.setForced(position, false);
  require(waitManager(manager, [&] {
            return !world.isChunkLoaded(position.x, position.z) &&
                   !manager.isManaged(position);
          }),
          "chunk with vehicle+passenger unloads cleanly");
  require(manager.entityPositionLedgerSizeForTest() == 0,
          "evictLoaded clears both vehicle and nested passenger UUIDs from ledger (got " +
              std::to_string(manager.entityPositionLedgerSizeForTest()) + ")");
  require(manager.close().complete, "passenger ledger test closes cleanly");

  // Cross-chunk riding tree: root vehicle in (-125,87), passenger positioned
  // across the east boundary in (-124,87). Unloading (-125,87) while (-124,87)
  // remains loaded (via forced anchor at (-122,87)) must detach both entities
  // and clear both UUIDs from entityLastPositions_.
  {
    const ChunkTicketPos rootChunk{-125, 87};
    const ChunkTicketPos adjChunk{-124, 87};
    const ChunkTicketPos anchorChunk{-122, 87};
    auto crossTerrain = std::make_shared<FakeStore>();
    auto crossEntities = std::make_shared<FakeEntityStore>();
    for (int cx = -125; cx <= -120; ++cx) {
      for (int cz = 85; cz <= 89; ++cz)
        crossTerrain->setPayload({cx, cz}, makeChunkNbt({cx, cz}));
    }
    crossEntities->setPayload(rootChunk,
                              entity_codec::encodeEntityChunk(entityRoot));

    World crossWorld(-64, 320);
    WorldChunkManager crossMgr(crossWorld, crossTerrain, 2, 10,
                               knownEmptyEntityData, crossEntities);
    crossMgr.setForced(anchorChunk, true);
    crossMgr.setForced(rootChunk, true);
    require(waitManager(crossMgr, [&] {
              return crossWorld.isChunkLoaded(rootChunk.x, rootChunk.z) &&
                     crossWorld.isChunkLoaded(adjChunk.x, adjChunk.z) &&
                     crossWorld.entities.size() == 2;
            }),
            "cross-chunk riding tree chunks and entities load");
    // Move the passenger's coordinates into adjacent loaded chunk (-124,87)
    // while keeping its root vehicle in (-125,87).
    for (const auto &ent : crossWorld.entities) {
      if (ent && ent->isPassenger()) {
        const Vec3 oldPos = ent->position;
        ent->setPos({adjChunk.x * 16.0 + 0.5, oldPos.y,
                     adjChunk.z * 16.0 + 4.5});
      }
    }
    require(crossMgr.entityPositionLedgerSizeForTest() == 2,
            "cross-chunk riding tree tracks both root and passenger UUIDs");
    crossMgr.setForced(rootChunk, false);
    require(waitManager(crossMgr, [&] {
              return !crossWorld.isChunkLoaded(rootChunk.x, rootChunk.z) &&
                     crossWorld.isChunkLoaded(adjChunk.x, adjChunk.z);
            }),
            "root vehicle chunk unloads while adjacent chunk stays loaded");
    require(crossWorld.entities.empty() &&
                crossMgr.entityPositionLedgerSizeForTest() == 0,
            "cross-chunk passenger detached with root vehicle and cleared from ledger (entities=" +
                std::to_string(crossWorld.entities.size()) + " ledger=" +
                std::to_string(crossMgr.entityPositionLedgerSizeForTest()) + ")");
    require(crossMgr.close().complete,
            "cross-chunk riding tree test closes cleanly");
  }
}

void testCloseSyncFailurePropagatesToShutdownResult() {
  class SyncFailStore final : public RawChunkStore {
  public:
    explicit SyncFailStore(int failOnSyncCall, bool failFirstBufferWrite = false)
        : failOnSyncCall_(failOnSyncCall),
          failFirstBufferWrite_(failFirstBufferWrite) {}

    StoreReadResult readChunk(const ChunkTicketPos &position) override {
      std::lock_guard lock(mutex_);
      const auto it = payloads_.find(position);
      if (it == payloads_.end())
        return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
      return {StoreReadStatus::Found, it->second, {}, std::nullopt};
    }
    StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                std::span<const std::uint8_t> bytes,
                                int) override {
      std::lock_guard lock(mutex_);
      if (failFirstBufferWrite_) {
        const int dist0 = std::max(std::abs(position.x), std::abs(position.z));
        if (dist0 >= 3 && dist0 <= 12) {
          if (failedOnceCoords_.insert(position).second)
            return {false, false, "transient generated write failure"};
          retriedWrites_.fetch_add(1, std::memory_order_relaxed);
        }
      }
      payloads_[position].assign(bytes.begin(), bytes.end());
      return {true, false, {}};
    }
    bool syncAll(std::string *errorOut = nullptr) override {
      const int callNum =
          syncCalls_.fetch_add(1, std::memory_order_relaxed) + 1;
      if (callNum == failOnSyncCall_) {
        if (errorOut) {
          *errorOut =
              callNum == 1 ? "injected initial controller syncAll failure"
                           : "injected final post-retry syncAll failure";
        }
        return false;
      }
      return true;
    }
    void setPayload(const ChunkTicketPos &position,
                    std::vector<std::uint8_t> bytes) {
      std::lock_guard lock(mutex_);
      payloads_[position] = std::move(bytes);
    }
    int syncCalls() const {
      return syncCalls_.load(std::memory_order_relaxed);
    }
    int retriedWrites() const {
      return retriedWrites_.load(std::memory_order_relaxed);
    }

  private:
    std::mutex mutex_;
    std::map<ChunkTicketPos, std::vector<std::uint8_t>> payloads_;
    std::set<ChunkTicketPos> failedOnceCoords_;
    int failOnSyncCall_ = 1;
    bool failFirstBufferWrite_ = false;
    std::atomic<int> syncCalls_{0};
    std::atomic<int> retriedWrites_{0};
  };

  // Subcase 1: controller_->close() syncAll failure propagates to fatalError.
  {
    auto store = std::make_shared<SyncFailStore>(1, false);
    const ChunkTicketPos position{191, 0};
    store->setPayload(position, makeChunkNbt(position));
    World world(-64, 320);
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "sync-failure subcase 1 chunk loads");
    require(
        manager.setBlock({position.x * 16, 0, 0}, Blocks::AIR.defaultState()),
        "sync-failure subcase 1 block edit succeeds");
    const ChunkShutdownResult shutdown = manager.close();
    require(store->syncCalls() >= 1,
            "WorldChunkManager::close invokes syncAll on underlying store");
    require(!shutdown.complete && shutdown.workerStopped &&
                shutdown.fatalError.find(
                    "injected initial controller syncAll failure") !=
                    std::string::npos,
            "WorldChunkManager::close propagates controller syncAll failure");
  }

  // Subcase 2: controller_->close() initial syncAll SUCCEEDS (call #1),
  // retryFailed() re-writes a transiently failed generated buffer chunk, and
  // ONLY the final post-retry generationStore_->syncAll() barrier fails (call #2).
  // Deleting the final barrier would leave syncCalls()==1 and complete==true.
  {
    class MinimalGen final : public worldgen::ChunkGenerator {
    public:
      int minY() const noexcept override { return -64; }
      int height() const noexcept override { return 384; }
      void fillFromNoise(worldgen::WorldGenRegion &,
                         worldgen::ProtoChunk &chunk,
                         std::int64_t) override {
        const int bx = chunk.pos().x << 4;
        const int bz = chunk.pos().z << 4;
        const BlockState stone("minecraft:stone");
        for (int lz = 0; lz < 16; ++lz)
          for (int lx = 0; lx < 16; ++lx)
            chunk.setBlockState(bx + lx, 0, bz + lz, stone, 3);
      }
    };

    auto store = std::make_shared<SyncFailStore>(2, true);
    auto entities = std::make_shared<FakeEntityStore>();
    auto gen = std::make_shared<MinimalGen>();
    World world(-64, 320);
    WorldChunkManager manager(world, store, 2, 4, {}, entities, gen);
    manager.setGenerationThreadsForTest(2);

    manager.addPlayer(1, {0, 0});
    require(waitManager(manager, [&] { return world.isChunkLoaded(0, 0); }),
            "final-barrier test initial generated chunk installs");
    manager.movePlayer(1, {40, 40});
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(40, 40) && !world.isChunkLoaded(0, 0);
            }),
            "final-barrier test player moves away");
    for (int i = 0; i < 60 && !manager.hasFailedGenerationWrites(); ++i) {
      manager.requestGenerationCacheTrimForTest();
      manager.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(manager.hasFailedGenerationWrites(),
            "transient buffer write failure queued before close retry");

    const ChunkShutdownResult shutdown = manager.close();
    require(store->retriedWrites() >= 1,
            "close() retried failed generated chunk writes after controller close");
    require(store->syncCalls() >= 2,
            "close() executed final generationStore_->syncAll() barrier after retry");
    require(shutdown.unsavedChunks.empty(),
            "retried generated chunk writes succeeded cleanly");
    require(!shutdown.complete && shutdown.workerStopped &&
                shutdown.fatalError.find(
                    "injected final post-retry syncAll failure") !=
                    std::string::npos,
            "final post-retry generationStore_->syncAll() failure propagates to fatalError/complete");
  }
}

void testEdgeTriggeredDirtyCoalescingAndSync() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos posA{310, 0};
  const ChunkTicketPos posB{311, 0};
  terrain->setPayload(posA, makeChunkNbt(posA, DynamicKind::None, 0));
  terrain->setPayload(posB, makeChunkNbt(posB, DynamicKind::None, 0));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds(10000);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(posA, true);
    manager.setForced(posB, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(posA.x, posA.z) &&
                     world.isChunkLoaded(posB.x, posB.z);
            }),
            "coalescing test chunks install");

    WorldChunk *wcA = world.chunkMap().findWorldChunk(posA.x, posA.z);
    require(wcA != nullptr && wcA->holder != nullptr &&
                wcA->holder->persistence() != nullptr &&
                world.chunkMap().findHolderMainThread(posA.x, posA.z) ==
                    wcA->holder,
            "resident WorldChunk maintains holder back-pointer and persistence");

    const Pos baseA{posA.x * 16, 0, posA.z * 16};
    // Multiple block mutations in section 0 & 1 before any pump/save.
    require(manager.setBlock(baseA, Blocks::GLASS.defaultState()),
            "coalescing edit 1 succeeds");
    require(manager.setBlock({baseA.x + 1, 0, baseA.z},
                             Blocks::GOLD_BLOCK.defaultState()),
            "coalescing edit 2 succeeds");
    require(manager.setBlock({baseA.x + 2, 16, baseA.z},
                             Blocks::STONE.defaultState()),
            "coalescing edit 3 in section 1 succeeds");

    const int sec0Bit = 0 - wcA->minSectionY();
    const int sec1Bit = 1 - wcA->minSectionY();
    require((wcA->dirtySectionMask & (std::uint64_t{1} << sec0Bit)) != 0 &&
                (wcA->dirtySectionMask & (std::uint64_t{1} << sec1Bit)) != 0,
            "dirtySectionMask marks edited sections");

    // Repeated tick, block-entity/piston, and entity mutations on posA.
    world.scheduleTick({baseA.x + 3, 0, baseA.z}, Blocks::STONE, 5);
    world.scheduleTick({baseA.x + 4, 0, baseA.z}, Blocks::STONE, 7);
    auto itemA = std::make_shared<ItemEntity>(
        world, Vec3{baseA.x + 5.5, 1.0, baseA.z + 5.5},
        itemStack("minecraft:diamond", 1), Vec3{0.0, 0.0, 0.0});
    itemA->uuid = {11, 22, 33, 44};
    world.addEntity(itemA);
    world.observers().managedEntityMutationObserver(
        *itemA, itemA->position, false);
    world.observers().pistonEntityMutationObserver(baseA);
    world.observers().blockEntityMutationObserver({baseA.x + 1, 0, baseA.z});

    const auto statusA1 = manager.lifecycleStatus(posA);
    require(statusA1 && statusA1->dirtyVersion == 9,
            "lifecycleStatus flushes kControllerDirtyPending and sees exact dirtyVersion=9");

    // Save once; chunk enters 10s held cooldown.
    require(manager.saveAllDirtyChunks(true) >= 1,
            "saveAllDirtyChunks saves posA");
    const auto savedA1 = manager.lifecycleStatus(posA);
    require(savedA1 && savedA1->dirtyVersion == 9 &&
                savedA1->savedDirtyVersion == 9,
            "posA reaches clean savedDirtyVersion=9");

    // Mutate repeatedly while in 10s cooldown (kCooldownScheduled path).
    require(manager.setBlock(baseA, Blocks::DIAMOND_BLOCK.defaultState()),
            "cooldown coalescing edit 1 succeeds");
    require(manager.setBlock({baseA.x + 5, 0, baseA.z},
                             Blocks::GLASS.defaultState()),
            "cooldown coalescing edit 2 succeeds");
    world.observers().blockEntityMutationObserver(baseA);
    const auto statusA2 = manager.lifecycleStatus(posA);
    require(statusA2 && statusA2->dirtyVersion == 12 &&
                statusA2->savedDirtyVersion == 9,
            "cooldown mutations coalesce and flush exact dirtyVersion=12");

    // Explicitly flush all dirty chunks and verify latest block edits reached disk.
    require(manager.saveAllDirtyChunks(true) >= 1,
            "saveAllDirtyChunks flushes cooldown-coalesced edits");
    const auto diskA = terrain->latestPayload(posA);
    require(diskA.has_value(), "posA payload written");
    const DecodedChunk decodedA = decodeChunkNbt(*diskA);
    require(decodedA.status == DecodeStatus::Ok && !decodedA.sections.empty() &&
                decodedA.sections[0].blockStates.has_value(),
            "posA saved terrain decodes cleanly");
    const auto &sec0A = *decodedA.sections[0].blockStates;
    require(sec0A.palette[sec0A.cell(0)].name == "minecraft:diamond_block" &&
                sec0A.palette[sec0A.cell(1)].name == "minecraft:gold_block" &&
                sec0A.palette[sec0A.cell(5)].name == "minecraft:glass",
            "all coalesced block edits on posA persisted to disk");

    // Mutate posB repeatedly and invoke close() directly without pump/saveAllDirtyChunks.
    const Pos baseB{posB.x * 16, 0, posB.z * 16};
    require(manager.setBlock(baseB, Blocks::GLASS.defaultState()),
            "posB edit 1 succeeds");
    require(manager.setBlock({baseB.x + 2, 0, baseB.z},
                             Blocks::DIAMOND_BLOCK.defaultState()),
            "posB edit 2 succeeds");
    world.scheduleTick({baseB.x + 3, 0, baseB.z}, Blocks::STONE, 4);
    world.observers().pistonEntityMutationObserver(baseB);
    auto itemB = std::make_shared<ItemEntity>(
        world, Vec3{baseB.x + 4.5, 1.0, baseB.z + 4.5},
        itemStack("minecraft:emerald", 2), Vec3{0.0, 0.0, 0.0});
    itemB->uuid = {55, 66, 77, 88};
    world.addEntity(itemB);

    const ChunkShutdownResult shutdown = manager.close();
    require(shutdown.complete && shutdown.unsavedChunks.empty(),
            "close() drains and persists coalesced mutations cleanly");

    const auto diskB = terrain->latestPayload(posB);
    require(diskB.has_value(), "posB payload written on close");
    const DecodedChunk decodedB = decodeChunkNbt(*diskB);
    require(decodedB.status == DecodeStatus::Ok && !decodedB.sections.empty() &&
                decodedB.sections[0].blockStates.has_value(),
            "posB saved terrain decodes cleanly");
    const auto &sec0B = *decodedB.sections[0].blockStates;
    require(sec0B.palette[sec0B.cell(0)].name == "minecraft:glass" &&
                sec0B.palette[sec0B.cell(2)].name == "minecraft:diamond_block" &&
                !decodedB.blockTicks.empty(),
            "close() persisted all coalesced block and tick mutations on posB");
    const auto entB = entities->payload(posB);
    require(entB.has_value(), "posB entity payload written on close");
    const auto decodedEntB = entity_codec::decodeEntityChunk(*entB);
    require(decodedEntB.status == entity_codec::DecodeStatus::Ok &&
                decodedEntB.records.size() == 1 &&
                entity_codec::recordUuid(decodedEntB.records[0]) == itemB->uuid,
            "close() persisted coalesced entity mutation on posB");
  }
}

void testNonResidentProtoHoldersHaveNullPersistence() {
  class MinimalGen final : public worldgen::ChunkGenerator {
  public:
    int minY() const noexcept override { return -64; }
    int height() const noexcept override { return 384; }
    void fillFromNoise(worldgen::WorldGenRegion &, worldgen::ProtoChunk &chunk,
                       std::int64_t) override {
      const int bx = chunk.pos().x << 4;
      const int bz = chunk.pos().z << 4;
      const BlockState stone("minecraft:stone");
      for (int lz = 0; lz < 16; ++lz)
        for (int lx = 0; lx < 16; ++lx)
          chunk.setBlockState(bx + lx, 0, bz + lz, stone, 3);
    }
  };

  auto store = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  auto gen = std::make_shared<MinimalGen>();
  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 4, {}, entities, gen);
    manager.setGenerationThreadsForTest(2);
    manager.addPlayer(1, {0, 0});
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(0, 0) &&
                     manager.generationStats().bufferCompleted > 0;
            }),
            "resident center and non-resident buffer ProtoChunks generated");

    std::size_t protoCount = 0;
    std::size_t residentCount = 0;
    world.chunkMap().holders().for_each(
        [&](const ChunkMap::HolderMap::value_type &entry) {
          const auto &holder = entry.second;
          if (!holder)
            return;
          const HeldChunkKind kind = holder->heldKind();
          if (kind == HeldChunkKind::World) {
            ++residentCount;
          } else {
            if (kind == HeldChunkKind::Proto)
              ++protoCount;
            require(holder->persistence() == nullptr,
                    "non-resident/buffer ChunkHolder must keep persistence_ == nullptr");
          }
        });
    require(protoCount > 0 && residentCount > 0,
            "verified both non-resident ProtoChunk holders and resident WorldChunk holders");
    const ChunkHolder *centerHolder = world.chunkMap().findHolderMainThread(0, 0);
    require(centerHolder != nullptr && centerHolder->persistence() != nullptr,
            "resident managed ChunkHolder has allocated persistence_");
    require(manager.close().complete,
            "non-resident proto holder check closes cleanly");
  }
}

void testDiskChunkMultiSectionDirtyPatchAndUnknownTagsRetry() {
  auto store = std::make_shared<FakeStore>();
  const ChunkTicketPos position{321, -17};

  nbt::RootTag initialRoot;
  initialRoot.name = "Level";
  initialRoot.value = nbt::Tag::makeCompound();
  add(initialRoot.value, "DataVersion", number(3, 4786));
  add(initialRoot.value, "xPos", number(3, position.x));
  add(initialRoot.value, "zPos", number(3, position.z));
  add(initialRoot.value, "Status", string("minecraft:full"));
  add(initialRoot.value, "isLightOn", number(1, 0));
  add(initialRoot.value, "custom_top_scalar", number(4, 0x0102030405060708LL));
  {
    nbt::Tag ext = nbt::Tag::makeCompound();
    add(ext, "marker", string("preserve-top"));
    add(initialRoot.value, "custom_top_compound", std::move(ext));
  }

  auto makeSecWithUnknown = [](int secY, std::string blockName,
                               std::string biomeName, std::string secMarker) {
    nbt::Tag blockEntry = nbt::Tag::makeCompound();
    add(blockEntry, "Name", string(std::move(blockName)));
    add(blockEntry, "entry_marker", string("original"));
    nbt::Tag states = nbt::Tag::makeCompound();
    add(states, "container_marker", string("keep"));
    add(states, "palette", list(10, {std::move(blockEntry)}));

    nbt::Tag biomes = nbt::Tag::makeCompound();
    add(biomes, "palette", list(8, {string(std::move(biomeName))}));

    nbt::Tag section = nbt::Tag::makeCompound();
    add(section, "Y", number(1, secY));
    add(section, "block_states", std::move(states));
    add(section, "biomes", std::move(biomes));
    add(section, "custom_section_marker", string(std::move(secMarker)));
    return section;
  };
  add(initialRoot.value, "sections",
      list(10, {makeSecWithUnknown(0, "minecraft:stone", "minecraft:plains",
                                   "sec-0-tag"),
                makeSecWithUnknown(1, "minecraft:glass", "minecraft:desert",
                                   "sec-1-tag")}));
  store->setPayload(position, nbt::writeRoot(initialRoot));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, store, 2, 10, knownEmptyEntityData);
    manager.setPreserveBlockStateNbt(true);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(position, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(position.x, position.z);
            }),
            "unknown-tag multi-section fixture installs");

    const Pos p0{position.x * 16 + 1, 2, position.z * 16 + 3};
    const Pos p1{position.x * 16 + 4, 18, position.z * 16 + 5};
    const Pos p2{position.x * 16 + 7, 35, position.z * 16 + 9};
    require(manager.setBlock(p0, Blocks::DIAMOND_BLOCK.defaultState()),
            "edit in section 0 succeeds");
    require(manager.setBlock(p1, Blocks::GOLD_BLOCK.defaultState()),
            "edit in section 1 succeeds");
    require(manager.dirtySectionCountForTest(position) == 2,
            "two edited sections set two dirty section bits");

    store->failNextWrites(1);
    manager.serverTick(true, true);
    store->waitForWrite(1);
    require(waitManager(manager, [&] {
              const auto st = manager.lifecycleStatus(position);
              return st && st->failure == ChunkLoadFailure::Io &&
                     st->dirtyVersion > st->savedDirtyVersion;
            }),
            "first save failure keeps chunk resident and dirty");
    require(manager.retainedSectionCountForTest(position) == 2,
            "failed save retains both section bits");

    // Edit an additional previously absent section (Y=2) before retry.
    require(manager.setBlock(p2, Blocks::STONE.defaultState()),
            "edit in section 2 before retry succeeds");
    require(manager.retainedSectionCountForTest(position) == 2 &&
                manager.dirtySectionCountForTest(position) == 1,
            "retained and newly dirty section masks stay distinct until merge");

    require(manager.retrySave(position), "retrySave submits merged sections");
    require(waitManager(manager, [&] {
              const auto st = manager.lifecycleStatus(position);
              return st && store->successes() == 1 &&
                     st->dirtyVersion <= st->savedDirtyVersion;
            }),
            "retry save flushes all three edited sections");
    require(manager.retainedSectionCountForTest(position) == 0 &&
                manager.dirtySectionCountForTest(position) == 0 &&
                manager.inFlightSectionCountForTest(position) == 0,
            "successful save clears all section dirty masks");

    manager.setForced(position, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(position.x, position.z);
            }),
            "multi-section fixture unloads");

    const auto persistedBytes = store->latestPayload(position);
    require(persistedBytes.has_value(), "persisted bytes captured");
    const nbt::RootTag rawSaved = nbt::parseRoot(*persistedBytes);
    require(rawSaved.value.get("custom_top_scalar") != nullptr &&
                rawSaved.value.get("custom_top_scalar")->asNumber() ==
                    0x0102030405060708LL &&
                rawSaved.value.get("custom_top_compound") != nullptr &&
                rawSaved.value.get("custom_top_compound")->get("marker") !=
                    nullptr &&
                rawSaved.value.get("custom_top_compound")
                        ->get("marker")
                        ->asStringView() == "preserve-top",
            "unknown top-level NBT tags survive 100% losslessly");

    const nbt::Tag *sectionsTag = rawSaved.value.get("sections");
    require(sectionsTag != nullptr && sectionsTag->isList(),
            "sections list preserved");
    bool sawSec0Tag = false;
    bool sawSec1Tag = false;
    for (const nbt::Tag &sec : sectionsTag->asList()) {
      const nbt::Tag *yTag = sec.get("Y");
      if (!yTag || !yTag->isByte())
        continue;
      const int sy = static_cast<int>(yTag->asNumber());
      if (sy == 0 || sy == 1) {
        const auto *states = sec.get("block_states");
        require(states && states->get("container_marker") &&
                    states->get("container_marker")->asStringView() == "keep",
                "retry preserves block_states extensions");
        const auto &palette = states->get("palette")->asList();
        require(palette.size() == 2 && palette[0].get("entry_marker") &&
                    !palette[1].get("entry_marker"),
                "only the original state keeps its palette extension");
      }
      if (sy == 0) {
        const nbt::Tag *marker = sec.get("custom_section_marker");
        const nbt::Tag *biomes = sec.get("biomes");
        sawSec0Tag = marker && marker->asStringView() == "sec-0-tag" &&
                     biomes && biomes->get("palette") != nullptr &&
                     biomes->get("palette")->asList()[0].asStringView() ==
                         "minecraft:plains";
      } else if (sy == 1) {
        const nbt::Tag *marker = sec.get("custom_section_marker");
        const nbt::Tag *biomes = sec.get("biomes");
        sawSec1Tag = marker && marker->asStringView() == "sec-1-tag" &&
                     biomes && biomes->get("palette") != nullptr &&
                     biomes->get("palette")->asList()[0].asStringView() ==
                         "minecraft:desert";
      }
    }
    require(sawSec0Tag && sawSec1Tag,
            "unknown section tags and biomes survive 100% losslessly");

    // Reload into a fresh WorldChunkManager and verify all edited blocks persisted.
    World reloadWorld(-64, 320);
    WorldChunkManager reloadMgr(reloadWorld, store, 2, 10,
                                knownEmptyEntityData);
    reloadMgr.setForced(position, true);
    require(waitManager(reloadMgr, [&] {
              return reloadWorld.isChunkLoaded(position.x, position.z);
            }),
            "reloaded chunk installs cleanly");
    require(reloadWorld.getBlock(p0).name() == "minecraft:diamond_block" &&
                reloadWorld.getBlock(p1).name() == "minecraft:gold_block" &&
                reloadWorld.getBlock(p2).name() == "minecraft:stone",
            "all multi-section block edits survive reload");
    reloadMgr.setForced(position, false);
    require(reloadMgr.close().complete, "reload manager closes cleanly");
    require(manager.close().complete, "original manager closes cleanly");
  }
}

void testPerEntityChunkTrackingSameCrossMoveRemovalAndUnload() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos src{330, 12};
  const ChunkTicketPos dst{331, 12};
  terrain->setPayload(src, makeChunkNbt(src));
  terrain->setPayload(dst, makeChunkNbt(dst));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(src, true);
    manager.setForced(dst, true);
    require(waitManager(manager, [&] {
              return world.isChunkLoaded(src.x, src.z) &&
                     world.isChunkLoaded(dst.x, dst.z);
            }),
            "source and destination chunks load");

    auto item = std::make_shared<ItemEntity>(
        world, Vec3{src.x * 16.0 + 4.5, 1.0, src.z * 16.0 + 4.5},
        itemStack("minecraft:diamond", 1), Vec3{0.0, 0.0, 0.0});
    item->uuid = {17, 18, 19, 20};
    require(world.addEntity(item) != nullptr, "item added to world");
    require(manager.entityPositionLedgerSizeForTest() == 1 &&
                item->persistenceChunkTracked &&
                item->persistenceChunkX == src.x &&
                item->persistenceChunkZ == src.z,
            "added entity tracked in O(1) per-entity fields");

    const std::uint64_t srcDirtyBeforeSame =
        manager.lifecycleStatus(src)->dirtyVersion;
    world.moveEntityForManagedTest(
        *item, Vec3{src.x * 16.0 + 9.5, 1.0, src.z * 16.0 + 9.5});
    require(manager.entityPositionLedgerSizeForTest() == 1 &&
                item->persistenceChunkX == src.x &&
                item->persistenceChunkZ == src.z &&
                manager.lifecycleStatus(src)->dirtyVersion > srcDirtyBeforeSame,
            "same-chunk movement dirties source chunk and keeps count=1");

    const std::uint64_t srcDirtyBeforeCross =
        manager.lifecycleStatus(src)->dirtyVersion;
    const std::uint64_t dstDirtyBeforeCross =
        manager.lifecycleStatus(dst)->dirtyVersion;
    world.moveEntityForManagedTest(
        *item, Vec3{dst.x * 16.0 + 2.5, 1.0, dst.z * 16.0 + 2.5});
    require(manager.entityPositionLedgerSizeForTest() == 1 &&
                item->persistenceChunkX == dst.x &&
                item->persistenceChunkZ == dst.z &&
                manager.lifecycleStatus(src)->dirtyVersion >
                    srcDirtyBeforeCross &&
                manager.lifecycleStatus(dst)->dirtyVersion >
                    dstDirtyBeforeCross,
            "cross-chunk movement updates per-entity chunk and dirties both chunks");

    // Test removal clears tracking and decrements count.
    const std::uint64_t dstDirtyBeforeRemove =
        manager.lifecycleStatus(dst)->dirtyVersion;
    item->discard();
    world.tickEntities();
    require(manager.entityPositionLedgerSizeForTest() == 0 &&
                !item->persistenceChunkTracked &&
                manager.lifecycleStatus(dst)->dirtyVersion >
                    dstDirtyBeforeRemove,
            "entity removal clears per-entity tracking and dirties destination chunk");

    // Add another entity, save, and verify chunk unload clears tracking cleanly.
    auto second = std::make_shared<ItemEntity>(
        world, Vec3{src.x * 16.0 + 3.5, 1.0, src.z * 16.0 + 3.5},
        itemStack("minecraft:emerald", 1), Vec3{0.0, 0.0, 0.0});
    second->uuid = {21, 22, 23, 24};
    require(world.addEntity(second) != nullptr, "second item added");
    require(manager.entityPositionLedgerSizeForTest() == 1,
            "second item tracked");
    require(manager.saveAllDirtyChunks(true) >= 1,
            "dirty chunks flushed before unload");
    manager.setForced(src, false);
    manager.setForced(dst, false);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(src.x, src.z) &&
                     !world.isChunkLoaded(dst.x, dst.z);
            }),
            "source and destination chunks unload");
    require(manager.entityPositionLedgerSizeForTest() == 0 &&
                !second->persistenceChunkTracked,
            "chunk eviction clears per-entity tracking and reaches ledger=0");
    require(manager.close().complete,
            "per-entity chunk tracking test closes cleanly");
  }
}

void testNoDemandMutationCancelsEvictPendingPersistsAndEvicts() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos pos{340, 0};
  terrain->setPayload(pos, makeChunkNbt(pos, DynamicKind::None, 0));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    manager.setForced(pos, true);
    require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
            "no-demand mutation test chunk loads");

    ChunkHolder *holder = world.chunkMap().findHolderMainThread(pos.x, pos.z);
    require(holder != nullptr && holder->persistence() != nullptr &&
                holder->persistence()->hasDemand() &&
                !holder->persistence()->isDirty(),
            "loaded chunk starts with hasDemand=true and isDirty=false");

    // Pause autosave/eviction so dropping demand parks the clean chunk in EvictPending.
    manager.setAutoSaveEnabled(false);
    manager.setForced(pos, false);
    require(!holder->persistence()->hasDemand(),
            "demand drop clears ChunkPersistenceState::kHasDemand immediately");
    const auto evictPendingStatus = manager.lifecycleStatus(pos);
    require(evictPendingStatus &&
                evictPendingStatus->state == ChunkResidencyState::EvictPending &&
                world.isChunkLoaded(pos.x, pos.z),
            "clean no-demand chunk parks in EvictPending while autoSave=false");

    // Mutate the no-demand chunk while it is in EvictPending.
    const Pos editPos{pos.x * 16 + 3, 0, pos.z * 16 + 3};
    require(manager.setBlock(editPos, Blocks::DIAMOND_BLOCK.defaultState()),
            "mutation on no-demand EvictPending chunk succeeds");
    require(holder->persistence()->isDirty() &&
                holder->persistence()->dirtyVersion == 1 &&
                holder->persistence()->savedDirtyVersion == 0,
            "ChunkPersistenceState tracks dirtyVersion=1 savedDirtyVersion=0");
    const auto cancelledStatus = manager.lifecycleStatus(pos);
    require(cancelledStatus &&
                cancelledStatus->state == ChunkResidencyState::Resident &&
                cancelledStatus->dirtyVersion == 1,
            "no-demand mutation immediately cancels EvictPending -> Resident");

    // Re-enable autoSave; pump() alone must save the no-demand edit and evict.
    manager.setAutoSaveEnabled(true);
    require(waitManager(manager, [&] {
              return !world.isChunkLoaded(pos.x, pos.z) &&
                     !manager.isManaged(pos);
            }),
            "no-demand chunk saves mutation and evicts via pump()");
    require(terrain->successes() == 1,
            "no-demand mutation persisted exactly once before eviction");
    const auto saved = terrain->latestPayload(pos);
    require(saved.has_value(), "saved payload present after eviction");
    const DecodedChunk decoded = decodeChunkNbt(*saved);
    require(decoded.status == DecodeStatus::Ok && !decoded.sections.empty() &&
                decoded.sections[0].blockStates.has_value(),
            "saved payload decodes cleanly");
    const auto &sec0 = *decoded.sections[0].blockStates;
    const std::size_t cellIdx = (3u << 4) | 3u;
    require(sec0.palette[sec0.cell(cellIdx)].name == "minecraft:diamond_block",
            "no-demand mutation survived save and eviction");
    require(manager.close().complete,
            "no-demand mutation test closes cleanly");
  }
}

void testSavedDirtyVersionAndFailureRetryWithoutLifecycleStatus() {
  auto terrain = std::make_shared<FakeStore>();
  auto entities = std::make_shared<FakeEntityStore>();
  const ChunkTicketPos pos{341, 0};
  terrain->setPayload(pos, makeChunkNbt(pos, DynamicKind::None, 0));

  World world(-64, 320);
  {
    WorldChunkManager manager(world, terrain, 2, 10, knownEmptyEntityData,
                              entities);
    AutosaveLimits limits;
    limits.cooldown = std::chrono::milliseconds(0);
    limits.failureBackoff = std::chrono::milliseconds(0);
    manager.setAutosaveLimitsForTest(limits);
    manager.setForced(pos, true);
    require(waitManager(manager, [&] { return world.isChunkLoaded(pos.x, pos.z); }),
            "savedDirtyVersion test chunk loads");

    ChunkPersistenceState *ps =
        world.chunkMap().findHolderMainThread(pos.x, pos.z)->persistence();
    require(ps != nullptr && ps->hasDemand() && ps->dirtyVersion == 0 &&
                ps->savedDirtyVersion == 0 && !ps->isDirty(),
            "initial persistence state is clean with demand");

    const Pos p0{pos.x * 16, 0, pos.z * 16};
    // 1. First edit and save without ever calling lifecycleStatus().
    require(manager.setBlock(p0, Blocks::GLASS.defaultState()),
            "edit v1 succeeds");
    require(ps->dirtyVersion == 1 && ps->savedDirtyVersion == 0 && ps->isDirty(),
            "edit v1 marks persistence state dirty");
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              return !ps->isDirty() && ps->savedDirtyVersion == 1;
            }),
            "v1 save advances ChunkPersistenceState::savedDirtyVersion to 1");
    require(terrain->successes() == 1, "v1 produced 1 successful write");

    // 2. Inject failure on v2, verify savedDirtyVersion stays 1, then retry.
    terrain->failNextWrites(1);
    require(manager.setBlock(p0, Blocks::GOLD_BLOCK.defaultState()),
            "edit v2 succeeds");
    require(ps->dirtyVersion == 2 && ps->savedDirtyVersion == 1 && ps->isDirty(),
            "edit v2 increments dirtyVersion while savedDirtyVersion=1");
    manager.serverTick(true, true);
    terrain->waitForWrite(2);
    require(waitManager(manager, [&] {
              return ps->inFlightVersion == 0 && ps->savedDirtyVersion == 1 &&
                     ps->isDirty();
            }),
            "failed v2 write leaves savedDirtyVersion=1 and isDirty=true");
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              return !ps->isDirty() && ps->savedDirtyVersion == 2;
            }),
            "retry succeeds and advances savedDirtyVersion to 2");
    require(terrain->successes() == 2, "retry produced 2nd successful write");

    // 3. Edit v4 while v3 is in-flight, verify savedDirtyVersion steps 3 -> 4.
    terrain->setBlockWrites(true);
    require(manager.setBlock(p0, Blocks::DIAMOND_BLOCK.defaultState()),
            "edit v3 succeeds");
    manager.serverTick(true, true);
    terrain->waitForWrite(4);
    require(ps->inFlightVersion == 3 && ps->dirtyVersion == 3 &&
                ps->savedDirtyVersion == 2,
            "v3 is in flight while savedDirtyVersion stays 2");
    require(manager.setBlock(p0, Blocks::EMERALD_BLOCK.defaultState()),
            "edit v4 during in-flight v3 succeeds");
    require(ps->dirtyVersion == 4 && ps->savedDirtyVersion == 2 && ps->isDirty(),
            "v4 stays dirty during in-flight v3");
    terrain->releaseWrites();
    require(waitManager(manager, [&] {
              return ps->inFlightVersion == 0 && ps->savedDirtyVersion >= 3;
            }),
            "in-flight v3 completion advances savedDirtyVersion to 3");
    require(ps->isDirty() && ps->dirtyVersion == 4,
            "v4 remains dirty after v3 completes");
    manager.serverTick(true, true);
    require(waitManager(manager, [&] {
              return !ps->isDirty() && ps->savedDirtyVersion == 4;
            }),
            "v4 saves and advances savedDirtyVersion to 4");

    // Only now inspect lifecycleStatus() and confirm controller matches 4/4.
    const auto finalStatus = manager.lifecycleStatus(pos);
    require(finalStatus && finalStatus->dirtyVersion == 4 &&
                finalStatus->savedDirtyVersion == 4,
            "controller dirtyVersion and savedDirtyVersion match 4/4");
    // A forced save must report an actual worker error, including the
    // non-fsync variant. A later command can retry the unchanged revision.
    for (bool flush : {false, true}) {
      require(manager.setBlock(p0, Blocks::GOLD_BLOCK.defaultState()),
              "prepare failed command save");
      terrain->failNextWrites(1);
      std::string error;
      manager.saveAllDirtyChunks(flush, &error, true);
      require(error.find("chunk (") != std::string::npos && ps->isDirty(),
              "forced save hid failure: " + error);
      manager.saveAllDirtyChunks(flush, &error, true);
      require(error.empty() && !ps->isDirty(), "forced save retry: " + error);
      require(manager.setBlock(p0, Blocks::EMERALD_BLOCK.defaultState()),
              "restore final block");
    }
    require(manager.close().complete,
            "savedDirtyVersion test closes cleanly");

    const auto saved = terrain->latestPayload(pos);
    require(saved.has_value(), "final payload saved");
    const DecodedChunk decoded = decodeChunkNbt(*saved);
    require(decoded.status == DecodeStatus::Ok && !decoded.sections.empty() &&
                decoded.sections[0].blockStates.has_value(),
            "final payload decodes cleanly");
    const auto &sec0 = *decoded.sections[0].blockStates;
    require(sec0.palette[sec0.cell(0)].name == "minecraft:emerald_block",
            "final coalesced v4 block persisted");
  }
}

int main(int argc, char **argv) {
  try {
    if (argc == 3 && std::string(argv[1]) == "compact") {
      const std::filesystem::path scratch(argv[2]);
      std::filesystem::remove_all(scratch);
      std::filesystem::create_directories(scratch);
      testRepeatedFailurePatchIsDeduplicatedByCell();
      testCompactEditTransferAndTiming();
      testRetainedCompactUnknownStateBlocksSave();
      std::cout << "compact edit transfer tests passed" << std::endl;
      return 0;
    }
    require(argc >= 2 && argc <= 6,
            "world_chunk_manager_tests requires scratch [terrain] [tick] [piston] [item world]");
    const std::filesystem::path scratch(argv[1]);
    std::filesystem::remove_all(scratch);
    std::filesystem::create_directories(scratch);
    testDynamicChunksAreRejected();
    testManagedPaletteInstall();
    testStaleManagedLoad();
    testSaveDuringEditAndFailure();
    testReadMetadataReleaseBurstAndLongTravel();
    testOfflineAndBlockEventGate();
    testRandomTicksRequireEntityTickingReadiness();
    testLowViewDistanceHighSimulationDistanceRandomTicksAndPrecipitation();
    testDiskLoadedChunkPreservesBlendingData();
    testBlockEventsRunWithoutEntityDataOrNeighbors();
    testDecayingWaterloggedLeavesKeepWater();
    testTimeoutAgesDirtyDuringInFlightSave();
    testPerChunkTickSnapshotTake();
    testReadinessRadiiAndMissingNeighbor();
    testDueTicksWaitForReadinessAndResumeOrder();
    testServerTickOwnsTimeoutAging();
    testEntityRegionProbeAndPositionGate();
    testSavedTicksPauseDirtyAndOrder();
    testTickDelayJavaIntConversion();
    testTickEditDuringSave();
    testHeldDirtyAutosaveIsBudgetedAndIdleDoesNotScan();
    testAutosaveBudgetAndLocalDynamicBlockers();
    testFailedAutosaveRetainsAndMergesNewerPatch();
    testRepeatedPumpDoesNotRescanTimeSensitiveChunks();
    testReacquiredDemandCannotBypassAutosaveTick();
    testCooldownPromotionConsumesCandidateBudget();
    testRepeatedFailurePatchIsDeduplicatedByCell();
    testRetainedCompactMerge();
    testFrozenPumpExpiresNoDemandCooldownAndFailure();
    testNoDemandUnloadSkipsHeldCooldownAndTickTimeLoop();
    testDynamicBlockerBacklogRefillsWithinBudget();
    testTransientBlockEventDoesNotBecomeStickyBlocker();
    testFinalChestEventAtShutdown();
    testCloseDrainsPendingSnapshot();
    testCloseFailureAndLateReadReports();
    testManagedLightPlaceBreakAnvilRoundTripAndCleanReload();
    testManagedLightDelayedNeighborCompletion();
    testManagedLightBacklogAutosaveNonBlocking();
    testManagedLightUnloadReloadStaleEpochIsolation();
    testPersistedLightOpticalEditWhilePausedClearsIsLightOn();
    testPassengerUuidLedgerClearedOnUnload();
    testCloseSyncFailurePropagatesToShutdownResult();
    testEdgeTriggeredDirtyCoalescingAndSync();
    testNonResidentProtoHoldersHaveNullPersistence();
    testDiskChunkMultiSectionDirtyPatchAndUnknownTagsRetry();
    testPerEntityChunkTrackingSameCrossMoveRemovalAndUnload();
    testNoDemandMutationCancelsEvictPendingPersistsAndEvicts();
    testSavedDirtyVersionAndFailureRetryWithoutLifecycleStatus();
    if (argc >= 3) {
      testRealWorldDiskCycle(argv[2], scratch);
      testRealWorldLightPersistenceCycle(argv[2], scratch);
      testRestoredPersistentTicketsDriveResidency(argv[2], scratch);
      testCloseHeldTicketReal(argv[2], scratch);
      testRealEntityRegionRejectsInstall(argv[2], scratch);
    }
    if (argc >= 4)
      testRealTickDiskCycle(argv[3], scratch);
    testInjectedStorePistonProgressMarksDirty();
    testFullBlockEntityUnloadReloadAndDirtyTracking();
    testLifecycleHistoryReclaimed();
    testTntAndItemShareEntityStoreLifecycle();
    testMobEntityStoreLifecycle();
    testNonMobEntityStoreLifecycle();
    testFallingBlockEntityStoreLifecycle();
    testUnsupportedFallingBlockDoesNotOverwrite();
    testMinecartEntityStoreLifecycle();
    testInjectedItemSaveFailureKeepsResident();
    testCrossChunkItemMigrationPersistsOnce();
    testManagedEntityTickDetectsExternalSectionMove();
    testManagedEntityVelocityCrossesChunkBoundary();
    testPistonMovesEntityAfterEntityTick();
    testCrossChunkItemMigrationIgnoresStaleTargetAck();
    testCrossChunkItemMigrationReturnsToSource();
    testCrossChunkItemMigrationRemovedBeforeCommit();
    testCrossChunkItemMigrationFailureKeepsSource();
    testMutualCrossChunkEntityCyclesCloseCleanly();
    testCrossChunkItemMigrationReloadsOnce();
    testDuplicateItemUuidRejectsSecondChunk();
    testGenerationPinPreventsTransientEviction();
    testPlayerMoveDoesNotBlockChunkSaves();
    testAsyncGeneratedChunkWriteFailureSurfacedOnClose();
    testPostProcessingDeferredUntilBlockTickingAndClearedOnSave();
    testDiskLoadedChunkPreservesValidHeightmapsAndRebuildsOnlyMissing();
    testIncrementalTerrainSaveSerializesResidentHeightmaps();
    testSavedTickDelaysStayRelativeUntilFirstBlockTicking();
    testAutoSaveOffPausesNormalSavesAndUnloadsWhileAllowingForcedSave();
    testDirectFullGeneratedChunkBlendingDataSurvivesSaveAndReload();
    testPrepareTickingChunkTriggersOnLoadingLevelWithoutSimulationOrEntityData();
    testPendingSavedTicksReserveDeduplicationKeysBeforeUnpack();
    if (argc >= 5)
      testRealMovingPistonLifecycle(argv[4], scratch);
    if (argc == 6) {
      testRealItemEntityLifecycle(argv[5], scratch);
      testRealItemEntityCrossRegionMigration(argv[5], scratch);
    }
    std::cout << "world chunk manager tests passed"
              << (argc >= 3 ? " (with real World disk fixture)" : "")
              << std::endl;
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "world chunk manager test failure: " << error.what() << '\n';
    return 1;
  }
}
