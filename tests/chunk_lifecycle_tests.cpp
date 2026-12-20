#include "tuff/world/level/chunk_lifecycle.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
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

std::vector<std::uint8_t> makeChunkNbt(const ChunkTicketPos &position) {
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
  add(section, "Y", number(1, 0));
  add(section, "block_states", std::move(states));
  add(root.value, "sections", list(10, {std::move(section)}));
  return nbt::writeRoot(root);
}

std::string blockNameAt(const LifecycleLoadedChunk &loaded,
                        std::size_t index) {
  if (loaded.prebuiltSections && loaded.prebuiltSectionCount > 0) {
    // 生成路径零拷贝晋升：区段不再编码成 terrain::Section，直接读原型区段。
    const BlockSection &section = (*loaded.prebuiltSections)[0];
    return section.getBlockState(static_cast<int>(index & 15),
                                 static_cast<int>((index >> 8) & 15),
                                 static_cast<int>((index >> 4) & 15))
        .name();
  }
  if (loaded.sections.empty() || !loaded.sections[0].blockStates)
    return {};
  const auto &states = *loaded.sections[0].blockStates;
  const std::size_t paletteIndex = states.cell(index);
  if (paletteIndex >= states.palette.size())
    return {};
  return states.palette[paletteIndex].name;
}

struct BlockingStore final : RawChunkStore {
  StoreReadResult readChunk(const ChunkTicketPos &position) override {
    std::unique_lock lock(mutex);
    enter("read", position);
    ++active;
    maxActive = std::max(maxActive, active);
    while (blockReads) {
      readEntered = true;
      changed.notify_all();
      if (changed.wait_for(lock, std::chrono::seconds(5),
                           [this] { return !blockReads; }))
        break;
      --active;
      return {StoreReadStatus::Io, {}, "blocked read timed out"};
    }
    const StoreReadStatus status =
        statuses.contains(position) ? statuses.at(position)
                                    : StoreReadStatus::Found;
    StoreReadResult result;
    result.status = status;
    if (status == StoreReadStatus::Found) {
      if (auto it = customPayloads.find(position); it != customPayloads.end())
        result.nbt = it->second;
      else
        result.nbt = makeChunkNbt(position);
    } else
      result.detail = "injected read status";
    --active;
    return result;
  }

  StoreWriteResult writeChunk(const ChunkTicketPos &position,
                              std::span<const std::uint8_t> bytes,
                              int) override {
    std::unique_lock lock(mutex);
    enter("write", position);
    ++writeCalls;
    writePayloads.emplace_back(bytes.begin(), bytes.end());
    ++active;
    maxActive = std::max(maxActive, active);
    while (blockWrites) {
      writeEntered = true;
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
      result.detail = "injected write failure";
    } else {
      result.wrote = true;
    }
    --active;
    return result;
  }

  void waitForRead(int count = 1) {
    std::unique_lock lock(mutex);
    require(changed.wait_for(lock, std::chrono::seconds(5), [&] {
              return readCalls >= count;
            }),
            "timed out waiting for worker read");
  }

  void waitForWrite(int count = 1) {
    std::unique_lock lock(mutex);
    require(changed.wait_for(lock, std::chrono::seconds(5), [&] {
              return writeCalls >= count;
            }),
            "timed out waiting for worker write");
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

  void setReadStatus(const ChunkTicketPos &position, StoreReadStatus value) {
    std::lock_guard lock(mutex);
    statuses[position] = value;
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

  int maximumActive() const {
    std::lock_guard lock(mutex);
    return maxActive;
  }

  std::vector<std::vector<std::uint8_t>> writes() const {
    std::lock_guard lock(mutex);
    return writePayloads;
  }

  mutable std::mutex mutex;
  std::condition_variable changed;
  bool blockReads = false;
  bool blockWrites = false;
  bool readEntered = false;
  bool writeEntered = false;
  int failWrites = 0;
  int active = 0;
  int maxActive = 0;
  int readCalls = 0;
  int writeCalls = 0;
  std::map<ChunkTicketPos, StoreReadStatus> statuses;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> customPayloads;
  std::vector<std::string> operations;
  std::vector<std::vector<std::uint8_t>> writePayloads;

private:
  void enter(const char *kind, const ChunkTicketPos &position) {
    operations.push_back(std::string(kind) + " " + std::to_string(position.x) +
                         "," + std::to_string(position.z));
    if (std::string(kind) == "read")
      ++readCalls;
  }
};

struct Installs {
  int count = 0;
  int evicts = 0;
  int declineEvictions = 0;
  bool accept = true;
  std::vector<std::uint64_t> epochs;
  std::vector<std::string> initialBlocks;
  std::vector<std::uint64_t> evictedEpochs;
  std::optional<BlockPalettedContainer> lastSection0;
};

ChunkLifecycleController::ChunkSavePayload makeSingleCellSectionPayload(
    int sectionY, std::size_t localIndex, const BlockState &state,
    const BlockState &baseline = Blocks::STONE.defaultState()) {
  BlockPalettedContainer blocks(baseline.id());
  blocks.set(localIndex, state.id(), true);
  auto patches = std::make_shared<std::vector<SectionBlockPatchEntry>>();
  patches->push_back({sectionY, std::move(blocks)});
  ChunkLifecycleController::ChunkSavePayload payload;
  payload.sectionPatches = std::move(patches);
  return payload;
}

ChunkLifecycleController::ChunkSavePayload makeSingleCellSectionPayloadFrom(
    int sectionY, std::size_t localIndex, const BlockState &state,
    BlockPalettedContainer baseline) {
  baseline.set(localIndex, state.id(), true);
  auto patches = std::make_shared<std::vector<SectionBlockPatchEntry>>();
  patches->push_back({sectionY, std::move(baseline)});
  ChunkLifecycleController::ChunkSavePayload payload;
  payload.sectionPatches = std::move(patches);
  return payload;
}

ChunkResidentCallbacks callbacksFor(Installs &installs) {
  ChunkResidentCallbacks callbacks;
  callbacks.install = [&](LifecycleLoadedChunk &&loaded) {
    ++installs.count;
    installs.epochs.push_back(loaded.epoch);
    installs.initialBlocks.push_back(blockNameAt(loaded, 0));
    if (!loaded.sections.empty() && loaded.sections[0].blockStates) {
      const PackedBlockStates &bs = *loaded.sections[0].blockStates;
      BlockPalettedContainer sec0(bs.palette[0].state.id());
      if (bs.palette.size() > 1) {
        for (std::size_t i = 0; i < 4096; ++i)
          sec0.set(i, bs.palette[bs.cell(i)].state.id(), true);
      }
      installs.lastSection0 = std::move(sec0);
    }
    return installs.accept;
  };
  callbacks.evict = [&](const ChunkTicketPos &, std::uint64_t epoch) {
    ++installs.evicts;
    installs.evictedEpochs.push_back(epoch);
    if (installs.declineEvictions != 0) {
      --installs.declineEvictions;
      return false;
    }
    return true;
  };
  return callbacks;
}

template <class Predicate>
bool waitUntil(ChunkLifecycleController &controller, Predicate predicate) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    controller.drain();
    if (predicate())
      return true;
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

constexpr int LoadLevel = ticket_levels::FullChunkLevel;
constexpr int NoDemand = ticket_levels::NoTicketSource;

void testReadFailuresAndResident() {
  auto store = std::make_shared<BlockingStore>();
  const ChunkTicketPos missing{0, 0};
  const ChunkTicketPos unsupported{1, 0};
  const ChunkTicketPos corrupt{2, 0};
  const ChunkTicketPos valid{3, 0};
  store->statuses[missing] = StoreReadStatus::Missing;
  store->statuses[unsupported] = StoreReadStatus::Unsupported;
  store->statuses[corrupt] = StoreReadStatus::Corrupt;
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));

  require(controller.updateDemand(missing, LoadLevel), "accept missing demand");
  require(waitUntil(controller, [&] {
            auto status = controller.status(missing);
            return status &&
                   status->state == ChunkResidencyState::Missing;
          }),
          "missing chunk becomes Missing");
  require(controller.updateDemand(unsupported, LoadLevel),
          "accept unsupported demand");
  require(waitUntil(controller, [&] {
            auto status = controller.status(unsupported);
            return status && status->state == ChunkResidencyState::Failed &&
                   status->failure == ChunkLoadFailure::Unsupported;
          }),
          "unsupported chunk becomes explicit Failed");
  require(controller.updateDemand(corrupt, LoadLevel), "accept corrupt demand");
  require(waitUntil(controller, [&] {
            auto status = controller.status(corrupt);
            return status && status->state == ChunkResidencyState::Failed &&
                   status->failure == ChunkLoadFailure::Corrupt;
          }),
          "corrupt chunk becomes explicit Failed");
  const std::array<ChunkLevelChange, 1> validDemand{{
      {valid, NoDemand, LoadLevel},
  }};
  require(controller.applyLoadingChanges(validDemand),
          "accept loadingChanges demand");
  require(waitUntil(controller, [&] {
            auto status = controller.status(valid);
            return status &&
                   status->state == ChunkResidencyState::Resident;
          }),
          "valid chunk reaches Resident after install");
  require(installs.count == 1 && installs.initialBlocks[0] == "minecraft:stone",
          "failure paths never install an empty chunk");
  const std::array<ChunkLevelChange, 1> validRelease{{
      {valid, LoadLevel, NoDemand},
  }};
  controller.applyLoadingChanges(validRelease);
  require(controller.status(valid)->state == ChunkResidencyState::Absent &&
              installs.evicts == 1,
          "clean no-demand chunk is evicted");
  const ChunkTicketPos rejected{5, 0};
  installs.accept = false;
  require(controller.updateDemand(rejected, LoadLevel),
          "accept demand whose install will be rejected");
  require(waitUntil(controller, [&] {
            auto status = controller.status(rejected);
            return status && status->state == ChunkResidencyState::Failed &&
                   status->failure ==
                       ChunkLoadFailure::InstallRejected;
          }),
          "consumer rejection never becomes Resident");
  controller.close();
  require(store->maximumActive() == 1,
          "raw store calls remain serialized");
}

void testRetiredCoordinatesDoNotAccumulate() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));

  // A read that is blocked in the worker is cancelled, then released. The
  // control queue must retire both generations and both worker maps.
  store->setBlockReads(true);
  for (int i = 0; i < 32; ++i)
    require(controller.updateDemand({1000 + i, 40}, LoadLevel),
            "start blocked historical read");
  store->waitForRead();
  for (int i = 0; i < 32; ++i)
    controller.updateDemand({1000 + i, 40}, NoDemand);
  store->releaseReads();
  require(waitUntil(controller, [&] {
            return controller.activeEntryCountForTest() == 0;
          }),
          "cancelled blocked reads retire main entries");
  require(controller.workerLedgerCountForTest() == 0,
          "cancelled blocked reads retire worker ledgers");

  // Do not withdraw the next group until the worker has actually reported a
  // Missing/Failed status for the demanded coordinate.
  for (int i = 0; i < 64; ++i) {
    const ChunkTicketPos position{1300 + i, -40};
    store->setReadStatus(position, i % 2 == 0 ? StoreReadStatus::Missing
                                               : StoreReadStatus::Unsupported);
    require(controller.updateDemand(position, LoadLevel),
            "start failing historical read");
    require(waitUntil(controller, [&] {
              auto status = controller.status(position);
              return status && (status->state == ChunkResidencyState::Missing ||
                                status->state == ChunkResidencyState::Failed);
            }),
            "failing historical read reaches diagnostic state");
  }
  for (int i = 0; i < 64; ++i)
    controller.updateDemand({1300 + i, -40}, NoDemand);
  require(waitUntil(controller, [&] {
            return controller.activeEntryCountForTest() == 0;
          }),
          "failed reads retire after demand withdrawal");
  require(controller.workerLedgerCountForTest() == 0 &&
              controller.templateCountForTest() == 0,
          "failed reads retire worker ledgers and templates");

  // Successful resident unloads must also release every historical node.
  for (int i = 0; i < 32; ++i) {
    const ChunkTicketPos position{1600 + i, 40};
    require(controller.updateDemand(position, LoadLevel),
            "load successful historical chunk");
    require(waitUntil(controller, [&] {
              auto status = controller.status(position);
              return status &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "historical chunk reaches Resident");
    controller.updateDemand(position, NoDemand);
  }
  require(waitUntil(controller, [&] {
            return controller.activeEntryCountForTest() == 0;
          }),
          "successful unloads retire main entries");
  require(controller.workerLedgerCountForTest() == 0 &&
              controller.templateCountForTest() == 0,
          "successful unloads retire worker ledgers and templates");
  controller.close();
}

void testSamePositionGenerationsAreIsolated() {
  auto store = std::make_shared<BlockingStore>();
  store->setBlockReads(true);
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{1500, 7};
  require(controller.updateDemand(position, LoadLevel), "first blocked read");
  store->waitForRead();
  controller.updateDemand(position, NoDemand);
  store->releaseReads();
  require(controller.updateDemand(position, LoadLevel), "readd same position");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->state == ChunkResidencyState::Resident &&
                   installs.count == 1;
          }),
          "same-position readd installs only newest generation");
  require(installs.epochs.size() == 1 && installs.epochs[0] >= 3,
          "new generation receives a monotonic lifecycle token");
  // A Drop for the older generation must not remove the current template.
  require(store->writes().empty(), "readd does not write before demand drops");
  controller.updateDemand(position, NoDemand);
  require(waitUntil(controller, [&] {
            return controller.activeEntryCountForTest() == 0 &&
                   controller.workerLedgerCountForTest() == 0 &&
                   controller.templateCountForTest() == 0;
          }),
          "newest generation drops only its exact template");
  controller.close();
}

void testReadInvalidatedByReadd() {
  auto store = std::make_shared<BlockingStore>();
  store->setBlockReads(true);
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{4, -3};
  require(controller.updateDemand(position, LoadLevel), "start blocked read");
  store->waitForRead();
  require(controller.status(position)->epoch == 1 &&
              controller.status(position)->state ==
                  ChunkResidencyState::Reading,
          "first generation is reading");
  controller.updateDemand(position, NoDemand);
  require(controller.status(position)->state == ChunkResidencyState::Absent,
          "demand loss invalidates the in-flight read");
  store->releaseReads();
  require(controller.updateDemand(position, LoadLevel), "readd chunk");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->state == ChunkResidencyState::Resident &&
                   installs.count == 1;
          }),
          "readd installs only the new generation");
  require(controller.status(position)->epoch == 3 &&
              installs.epochs[0] == 3,
          "old read completion cannot install the new generation");
  controller.close();
}

void testDirtyVersionAndSavingReadd() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{7, 8};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");

  store->setBlockWrites(true);
  require(controller.requestSavePayload(
              position, 1,
              makeSingleCellSectionPayload(0, 0, Blocks::AIR.defaultState())),
          "queue save v1");
  store->waitForWrite();
  require(controller.markDirty(position, 2), "mark dirty v2 during save v1");
  store->releaseWrites();
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status &&
                   status->state == ChunkResidencyState::Resident &&
                   status->dirtyVersion == 2 &&
                   status->savedDirtyVersion == 1;
          }),
          "save v1 ack does not clear dirty v2");
  require(controller.requestSavePayload(position, 2, {}), "queue save v2");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status &&
                   status->state == ChunkResidencyState::Resident &&
                   status->savedDirtyVersion == 2;
          }),
          "save v2 catches up cleanly");

  store->setBlockWrites(true);
  require(controller.requestSavePayload(
              position, 3,
              makeSingleCellSectionPayload(0, 0, Blocks::AIR.defaultState())),
          "queue save before remove");
  store->waitForWrite(3);
  controller.updateDemand(position, NoDemand);
  require(controller.status(position)->state == ChunkResidencyState::Saving,
          "demand loss waits for in-flight save");
  require(controller.updateDemand(position, LoadLevel),
          "ticket return cancels pending eviction");
  store->releaseWrites();
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status &&
                   status->state == ChunkResidencyState::Resident &&
                   status->savedDirtyVersion == 3;
          }),
          "returned demand keeps resident after save");
  require(installs.evicts == 0, "ticket return cancels eviction");
  controller.close();
}

void testSaveFailureRetryThenEvict() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{-9, 2};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");

  store->failNextWrites(1);
  require(controller.requestSavePayload(
              position, 1,
              makeSingleCellSectionPayload(0, 0, Blocks::AIR.defaultState())),
          "queue failing save");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->state == ChunkResidencyState::Resident &&
                   status->failure == ChunkLoadFailure::Io &&
                   status->dirtyVersion == 1 &&
                   status->savedDirtyVersion == 0;
          }),
          "save failure remains Resident and dirty");
  controller.updateDemand(position, NoDemand);
  require(controller.status(position)->state ==
                  ChunkResidencyState::EvictPending &&
              installs.evicts == 0,
          "failed dirty save cannot evict");
  require(controller.requestSavePayload(position, 1, {}),
          "retry from retained root");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->state == ChunkResidencyState::Absent &&
                   status->savedDirtyVersion == 1 &&
                   installs.evicts == 1;
          }),
          "successful retry persists dirty data before eviction");
  controller.close();
}

void testOwnedRootSave() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{30, 31};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed before owned save");

  DecodedChunk decoded = decodeChunkNbt(makeChunkNbt(position));
  require(decoded.status == DecodeStatus::Ok,
          "owned save fixture decodes");
  BlockPalettedContainer sec0(Blocks::STONE.defaultState().id());
  sec0.set(0, Blocks::AIR.defaultState().id(), true);
  const SectionBlockPatchEntry secPatch{0, std::move(sec0)};
  require(patchBlockSections(decoded.root, {&secPatch, 1}).edited,
          "owned save fixture is patched before handoff");
  require(controller.requestSaveOwnedRoot(position, 1,
                                           std::move(decoded.root)),
          "owned root moves into save queue");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->savedDirtyVersion == 1 &&
                   status->state == ChunkResidencyState::Resident;
          }),
          "owned root save completes");
  auto writes = store->writes();
  require(writes.size() == 1, "owned root produced one write");
  DecodedChunk saved = decodeChunkNbt(writes[0]);
  const auto &states = *saved.sections[0].blockStates;
  require(states.palette[states.cell(0)].name == "minecraft:air",
          "owned root write contains the moved edit");
  controller.close();
}

void testExactSnapshotVersion() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{40, 1};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");
  require(controller.markDirty(position, 2), "mark dirty snapshot v2");
  store->setBlockWrites(true);
  require(controller.requestSavePayload(
              position, 1,
              makeSingleCellSectionPayload(0, 0, Blocks::AIR.defaultState())),
          "older v1 snapshot is still allowed to persist");
  store->waitForWrite();
  controller.updateDemand(position, NoDemand);
  store->releaseWrites();
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status &&
                   status->state == ChunkResidencyState::Resident &&
                   status->dirtyVersion == 2 &&
                   status->savedDirtyVersion == 1;
          }),
          "v1 ack does not clear dirty v2");
  require(installs.evicts == 0,
          "v1 ack cannot evict while v2 remains dirty");
  require(!controller.requestSavePayload(position, 1, {}),
          "successfully written snapshot v1 cannot be replayed");
  controller.close();
}

void testOwnedRootCannotRegressWrittenVersion() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{41, 2};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");

  nbt::RootTag newer = decodeChunkNbt(makeChunkNbt(position)).root;
  BlockPalettedContainer newerSec0(Blocks::STONE.defaultState().id());
  newerSec0.set(0, Blocks::AIR.defaultState().id(), true);
  const SectionBlockPatchEntry newerPatch{0, std::move(newerSec0)};
  require(patchBlockSections(newer, {&newerPatch, 1}).edited,
          "prepare v2 owned root");
  require(controller.requestSaveOwnedRoot(position, 2, std::move(newer)),
          "persist owned root v2");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->savedDirtyVersion == 2 &&
                   status->state == ChunkResidencyState::Resident;
          }),
          "owned root v2 reaches disk");

  nbt::RootTag older = decodeChunkNbt(makeChunkNbt(position)).root;
  require(!controller.requestSaveOwnedRoot(position, 1, std::move(older)),
          "owned root v1 is rejected after v2 success");
  const auto writes = store->writes();
  require(writes.size() == 1, "rejected v1 performs no disk write");
  DecodedChunk disk = decodeChunkNbt(writes[0]);
  const auto &states = *disk.sections[0].blockStates;
  require(states.palette[states.cell(0)].name == "minecraft:air",
          "disk remains at the newer v2 payload");
  controller.close();
}

void testInvalidOwnedRootKeepsTemplate() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{42, 3};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");

  auto waitRejected = [&] {
    return waitUntil(controller, [&] {
      auto status = controller.status(position);
      return status && status->state == ChunkResidencyState::Resident &&
             status->failure == ChunkLoadFailure::Io &&
             status->savedDirtyVersion == 0;
    });
  };

  nbt::RootTag wrongPosition = decodeChunkNbt(makeChunkNbt(position)).root;
  wrongPosition.value.get("xPos")->numberRef() = 999;
  require(controller.requestSaveOwnedRoot(position, 1,
                                           std::move(wrongPosition)),
          "wrong-position owned root request is accepted then worker-rejected");
  require(waitRejected(), "wrong-position owned root is rejected");

  nbt::RootTag wrongVersion = decodeChunkNbt(makeChunkNbt(position)).root;
  wrongVersion.value.get("DataVersion")->numberRef() = 9999;
  require(controller.requestSaveOwnedRoot(position, 1,
                                           std::move(wrongVersion)),
          "bad-version owned root retry is accepted at the same snapshot");
  require(waitRejected(), "bad-version owned root is rejected");

  nbt::RootTag wrongStatus = decodeChunkNbt(makeChunkNbt(position)).root;
  wrongStatus.value.get("Status")->stringRef() = "minecraft:features";
  require(controller.requestSaveOwnedRoot(position, 1,
                                           std::move(wrongStatus)),
          "non-FULL owned root retry is accepted at the same snapshot");
  require(waitRejected(), "non-FULL owned root is rejected");

  nbt::RootTag wrongSchema = decodeChunkNbt(makeChunkNbt(position)).root;
  wrongSchema.value.get("sections")->asList()[0]
      .get("block_states")->get("palette")->asList()[0]
      .get("Name")->stringRef() = "example:unknown_block";
  require(controller.requestSaveOwnedRoot(position, 1,
                                           std::move(wrongSchema)),
          "unsupported-schema owned root retry is accepted");
  require(waitRejected(), "unsupported-schema owned root is rejected");
  require(store->writes().empty(),
          "no rejected owned root reached disk");

  require(controller.requestSavePayload(
              position, 1,
              makeSingleCellSectionPayload(0, 0, Blocks::AIR.defaultState())),
          "edit retry reuses the original worker template");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->savedDirtyVersion == 1;
          }),
          "retry after invalid owned roots succeeds");
  require(store->writes().size() == 1,
          "only the valid edit retry writes disk");
  controller.close();
}

void testEvictionRetry() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{43, 4};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");
  installs.declineEvictions = 1;
  controller.updateDemand(position, NoDemand);
  require(controller.status(position)->state ==
                  ChunkResidencyState::EvictPending &&
              installs.evicts == 1,
          "declined eviction remains pending");
  require(controller.retryEviction(position),
          "explicit retry accepts released eviction");
  require(controller.status(position)->state == ChunkResidencyState::Absent &&
              installs.evicts == 2,
          "retry advances the pending eviction to Absent");
  controller.close();
}

void testEvictionRetryAfterClose() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{44, 5};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");
  installs.declineEvictions = 1;
  controller.updateDemand(position, NoDemand);
  require(controller.status(position)->state ==
                  ChunkResidencyState::EvictPending,
          "eviction is pending before close");
  controller.close();
  require(controller.retryEviction(position),
          "post-close retry completes resident cleanup without enqueue");
  require(controller.status(position)->state ==
              ChunkResidencyState::Absent,
          "post-close retry reaches Absent");
  (void)controller.drain();
}

void testSameChunkWriteOrder() {
  auto store = std::make_shared<BlockingStore>();
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{11, 12};
  require(controller.updateDemand(position, LoadLevel), "load resident chunk");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "resident chunk installed");

  store->setBlockWrites(true);
  require(controller.requestSavePayload(
              position, 1,
              makeSingleCellSectionPayload(0, 0, Blocks::AIR.defaultState())),
          "queue first same-chunk write");
  store->waitForWrite();
  require(controller.requestSavePayload(
              position, 2,
              makeSingleCellSectionPayload(0, 0, Blocks::STONE.defaultState())),
          "queue second same-chunk write");
  store->releaseWrites();
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status &&
                   status->state == ChunkResidencyState::Resident &&
                   status->savedDirtyVersion == 2;
          }),
          "both same-chunk writes complete in order");
  auto payloads = store->writes();
  require(payloads.size() == 2, "two disk writes were observed");
  DecodedChunk first = decodeChunkNbt(payloads[0]);
  DecodedChunk second = decodeChunkNbt(payloads[1]);
  require(first.status == DecodeStatus::Ok &&
              second.status == DecodeStatus::Ok,
          "both written NBT payloads decode");
  auto nameAt = [](const DecodedChunk &chunk) {
    const auto &states = *chunk.sections[0].blockStates;
    return states.palette[states.cell(0)].name;
  };
  require(nameAt(first) == "minecraft:air" &&
              nameAt(second) == "minecraft:stone",
          "the newer generation write is the last disk payload");
  require(store->maximumActive() == 1,
          "same-region writes never overlap");
  controller.close();
}

void testCloseDrainsAndRejects() {
  auto store = std::make_shared<BlockingStore>();
  store->setBlockReads(true);
  Installs installs;
  ChunkLifecycleController controller(store, callbacksFor(installs));
  const ChunkTicketPos position{20, -20};
  require(controller.updateDemand(position, LoadLevel), "start blocked load");
  store->waitForRead();
  auto closing = std::async(std::launch::async,
                            [&] { controller.close(); });
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (controller.accepting() &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  require(!controller.accepting(), "close rejects new requests");
  require(!controller.updateDemand(ChunkTicketPos{21, -20}, LoadLevel),
          "new demand is rejected while closing");
  store->releaseReads();
  closing.get();
  require(controller.drain() != 0 &&
              controller.status(position)->state ==
                  ChunkResidencyState::Resident,
          "close drains accepted read and keeps completion for main");
  controller.close();
}

void testRealDiskFixture(const std::filesystem::path &sourceRegion,
                         const std::filesystem::path &scratch) {
  const std::filesystem::path region = scratch / "real-region";
  std::filesystem::create_directories(region);
  std::filesystem::copy_file(sourceRegion / "r.-1.-1.mca",
                             region / "r.-1.-1.mca",
                             std::filesystem::copy_options::overwrite_existing);
  const ChunkTicketPos position{-1, -1};

  {
    Installs installs;
    ChunkLifecycleController controller(region, callbacksFor(installs));
    require(controller.updateDemand(position, LoadLevel), "load real fixture");
    require(waitUntil(controller, [&] {
              auto status = controller.status(position);
              return status && status->state ==
                                   ChunkResidencyState::Resident;
            }),
            "real region load reaches Resident");
    require(installs.count == 1 &&
                installs.initialBlocks[0] == "minecraft:stone" &&
                installs.lastSection0.has_value(),
            "real fixture decoded the expected stone template");
    require(controller.requestSavePayload(
                position, 1,
                makeSingleCellSectionPayloadFrom(
                    0, 0, Blocks::AIR.defaultState(), *installs.lastSection0)),
            "save real fixture edit");
    require(waitUntil(controller, [&] {
              auto status = controller.status(position);
              return status && status->savedDirtyVersion == 1 &&
                     status->state == ChunkResidencyState::Resident;
            }),
            "real fixture edit saved");
    controller.updateDemand(position, NoDemand);
    require(controller.status(position)->state == ChunkResidencyState::Absent,
            "real fixture clean chunk evicted");
    controller.close();
    controller.drain();
  }

  {
    Installs installs;
    ChunkLifecycleController controller(region, callbacksFor(installs));
    require(controller.updateDemand(position, LoadLevel),
            "reload real fixture after save");
    require(waitUntil(controller, [&] {
              auto status = controller.status(position);
              return status && status->state ==
                                   ChunkResidencyState::Resident;
            }),
            "saved real fixture reloads");
    require(installs.count == 1 &&
                installs.initialBlocks[0] == "minecraft:air",
            "disk read after save sees the edited block");
    controller.updateDemand(position, NoDemand);
    controller.close();
    controller.drain();
  }
}

void testLightPatchRoundTrip() {
  auto store = std::make_shared<BlockingStore>();
  const ChunkTicketPos position{3, -2};
  bool sawLightOn = false;
  ChunkResidentCallbacks callbacks;
  callbacks.install = [&](LifecycleLoadedChunk &&loaded) {
    sawLightOn = loaded.isLightOn;
    return true;
  };
  callbacks.evict = [](const ChunkTicketPos &, std::uint64_t) { return true; };

  ChunkLifecycleController controller(store, callbacks);
  require(controller.updateDemand(position, LoadLevel),
          "load for light patch test");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->state == ChunkResidencyState::Resident;
          }),
          "light patch test reaches Resident");
  require(sawLightOn,
          "ChunkLifecycleController exposes decoded isLightOn=true flag");

  ChunkLifecycleController::ChunkSavePayload enableLight;
  ChunkLightPatch onPatch;
  onPatch.isLightOn = true;
  SectionLightPatch sec0;
  sec0.y = 0;
  sec0.blockLight.emplace();
  sec0.blockLight->fill(0x77);
  sec0.skyLight.emplace();
  sec0.skyLight->fill(0xff);
  onPatch.sections.push_back(sec0);
  enableLight.light = onPatch;
  require(controller.requestSavePayload(position, 1, std::move(enableLight)),
          "save payload with light patch succeeds");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->savedDirtyVersion == 1;
          }),
          "light-on payload committed to store");
  auto writes = store->writes();
  require(!writes.empty(), "light-on write produced bytes");
  {
    auto decoded = decodeChunkNbt(writes.back());
    require(decoded.status == DecodeStatus::Ok && decoded.isLightOn,
            "persisted chunk retains isLightOn=true");
    require(decoded.sections.size() == 1 &&
                decoded.sections[0].blockLight &&
                (*decoded.sections[0].blockLight)[0] == 0x77 &&
                decoded.sections[0].skyLight &&
                (*decoded.sections[0].skyLight)[0] == 0xff,
            "persisted chunk carries BlockLight and SkyLight nibbles");
  }

  ChunkLifecycleController::ChunkSavePayload disableLight;
  ChunkLightPatch offPatch;
  offPatch.isLightOn = false;
  disableLight.light = offPatch;
  require(controller.requestSavePayload(position, 2, std::move(disableLight)),
          "save payload clearing light succeeds");
  require(waitUntil(controller, [&] {
            auto status = controller.status(position);
            return status && status->savedDirtyVersion == 2;
          }),
          "light-off payload committed to store");
  writes = store->writes();
  {
    auto decoded = decodeChunkNbt(writes.back());
    require(decoded.status == DecodeStatus::Ok && !decoded.isLightOn,
            "persisted light-off chunk resets isLightOn=false");
    require(decoded.sections.size() == 1 &&
                !decoded.sections[0].blockLight &&
                !decoded.sections[0].skyLight,
            "persisted light-off chunk strips stale BlockLight and SkyLight");
  }
  controller.close();
  controller.drain();
}

// 世界生成交接：磁盘缺失 -> requestGeneration -> 生成载荷 + 完整 NBT 模板 -> 普通 install ->
// 模板可直接承接后续增量存盘；撤销需求后的迟到结果必须被 epoch 拒绝。
void testGeneratedChunkHandoffAndTemplate() {
  auto store = std::make_shared<BlockingStore>();
  const ChunkTicketPos pos{4, 0};
  store->statuses[pos] = StoreReadStatus::Missing;
  Installs installs;
  ChunkResidentCallbacks callbacks = callbacksFor(installs);
  std::vector<std::uint64_t> requested;
  callbacks.requestGeneration =
      [&](const ChunkTicketPos &position, std::uint64_t epoch,
          int loadingLevel) {
        require(position == pos || position == ChunkTicketPos{5, 0},
                "generation request position");
        require(loadingLevel == LoadLevel, "generation request level");
        requested.push_back(epoch);
        return true;
      };
  ChunkLifecycleController controller(store, callbacks);
  require(controller.updateDemand(pos, LoadLevel), "generation demand");
  require(waitUntil(controller, [&] { return !requested.empty(); }),
          "missing read must request generation");
  require(controller.status(pos)->state == ChunkResidencyState::Reading,
          "generation keeps the read pending");

  const std::uint64_t epoch = requested.front();
  worldgen::ProtoChunk proto(pos, -64, 384);
  proto.setBlockState(0, -64, 0, BlockState("minecraft:stone"));
  proto.setPersistedStatus(worldgen::ChunkStatusId::Full);
  proto.setLightCorrect(false);
  nbt::RootTag root = worldgen::encodeProtoChunkToNbt(proto);
  LifecycleLoadedChunk loaded = worldgen::promoteProtoChunkToLoaded(
      std::make_shared<worldgen::ProtoChunk>(std::move(proto)), epoch);
  require(loaded.generated, "promoted chunk is marked generated");
  require(loaded.entityData &&
              loaded.entityData->status ==
                  EntityChunkDataResult::Status::Empty,
          "generated chunk has an empty entity slot");
  require(controller.completeGeneratedChunk(pos, epoch, std::move(loaded),
                                            std::move(root)),
          "generated chunk accepted");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "generated chunk installed");
  require(installs.initialBlocks.front() == "minecraft:stone",
          "generated terrain reached the install callback");
  require(controller.templateCountForTest() == 1,
          "generated NBT template is owned by the I/O worker");

  // 模板可直接承接首次存盘：版本 1 被接受并写出完整 FULL 区块。
  require(controller.requestSavePayload(pos, 1, {}),
          "generated template accepts the first save");
  require(waitUntil(controller, [&] { return store->writeCalls >= 1; }),
          "generated chunk written by the I/O worker");
  const auto writes = store->writes();
  require(!writes.empty(), "generated write payload");
  const terrain::DecodedChunk decoded =
      terrain::decodeChunkNbt(std::span<const std::uint8_t>(writes.back()));
  require(decoded.status == terrain::DecodeStatus::Ok,
          "generated write decodes as a valid chunk");
  require(decoded.statusName == "minecraft:full",
          "generated write keeps FULL status");

  // 第二次交接（已是 Resident）必须被拒绝。
  require(!controller.completeGeneratedChunk(pos, epoch, LifecycleLoadedChunk{},
                                             nbt::RootTag{}),
          "second completion for a resident chunk is rejected");

  // 撤销需求后，迟到的生成结果必须被拒绝且不安装。
  const ChunkTicketPos latePos{5, 0};
  store->statuses[latePos] = StoreReadStatus::Missing;
  requested.clear();
  require(controller.updateDemand(latePos, LoadLevel), "late demand");
  require(waitUntil(controller, [&] { return !requested.empty(); }),
          "late generation requested");
  const std::uint64_t lateEpoch = requested.front();
  require(controller.updateDemand(latePos, NoDemand), "late demand retired");
  require(!controller.completeGeneratedChunk(latePos, lateEpoch,
                                             LifecycleLoadedChunk{},
                                             nbt::RootTag{}),
          "stale generated chunk is rejected");
  controller.drain();
  require(installs.count == 1, "stale generation never installs");
  controller.close();
}

void testSerializedChunkStoreRetainedQueueAndPartialLoad() {
  struct CountingStore final : RawChunkStore {
    StoreReadResult readChunk(const ChunkTicketPos &position) override {
      std::lock_guard lock(mutex);
      ++readCalls;
      auto it = data.find(position);
      if (it == data.end())
        return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
      return {StoreReadStatus::Found, it->second, {}, std::nullopt};
    }
    StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                std::span<const std::uint8_t> bytes,
                                int) override {
      std::unique_lock lock(mutex);
      ++writeCalls;
      if (blockWrites) {
        writingWaiters.wait(lock, [this] { return !blockWrites; });
      }
      data[position].assign(bytes.begin(), bytes.end());
      ++flushedCalls;
      return {true, false, {}};
    }
    void releaseWrites() {
      std::lock_guard lock(mutex);
      blockWrites = false;
      writingWaiters.notify_all();
    }
    std::mutex mutex;
    std::condition_variable writingWaiters;
    bool blockWrites = true;
    int readCalls = 0;
    int writeCalls = 0;
    int flushedCalls = 0;
    std::map<ChunkTicketPos, std::vector<std::uint8_t>> data;
  };

  // Part 1: 128-chunk in-memory write-behind queue & read-first behavior.
  auto raw = std::make_shared<CountingStore>();
  {
    SerializedChunkStore cached(raw);
    static_assert(SerializedChunkStore::kDefaultRetainedChunks == 128);
    for (int i = 0; i < 128; ++i) {
      cached.writeChunkAsync({i, 0}, makeChunkNbt({i, 0}), 100 + i);
    }
    // Unflushed in-memory queue hits before disk write completes.
    for (int i = 0; i < 128; ++i) {
      StoreReadResult res = cached.readChunk({i, 0});
      require(res.status == StoreReadStatus::Found,
              "in-memory queue serves queued chunk before disk flush");
      require(res.nbt == makeChunkNbt({i, 0}),
              "queued chunk bytes match written payload");
    }
    {
      std::lock_guard lock(raw->mutex);
      require(raw->readCalls == 0,
              "readChunk hits memory queue without calling inner readChunk");
    }

    raw->releaseWrites();
    cached.flushPending();
    {
      std::lock_guard lock(raw->mutex);
      require(raw->flushedCalls == 128,
              "flushPending writes all 128 queued chunks to inner store");
    }

    // All 128 flushed chunks remain retained until queue exceeds 128.
    for (int i = 0; i < 128; ++i) {
      StoreReadResult res = cached.readChunk({i, 0});
      require(res.status == StoreReadStatus::Found,
              "retained flushed chunk stays readable from memory");
    }
    {
      std::lock_guard lock(raw->mutex);
      require(raw->readCalls == 0,
              "all 128 flushed chunks still hit memory without disk read");
    }

    // Writing and flushing the 129th chunk evicts the oldest ({0, 0}) only.
    cached.writeChunkAsync({128, 0}, makeChunkNbt({128, 0}), 228);
    cached.flushPending();
    for (int i = 1; i <= 128; ++i) {
      StoreReadResult res = cached.readChunk({i, 0});
      require(res.status == StoreReadStatus::Found &&
                  res.nbt == makeChunkNbt({i, 0}),
              "newest 128 chunks remain in memory queue");
    }
    {
      std::lock_guard lock(raw->mutex);
      require(raw->readCalls == 0, "newest 128 chunks still skip inner read");
    }
    StoreReadResult evictedRes = cached.readChunk({0, 0});
    require(evictedRes.status == StoreReadStatus::Found &&
                evictedRes.nbt == makeChunkNbt({0, 0}),
            "evicted oldest chunk falls back to inner store read");
    {
      std::lock_guard lock(raw->mutex);
      require(raw->readCalls == 1,
              "evicted oldest chunk triggers inner readChunk once");
    }
  }

  // Part 2: Non-FULL disk chunk triggers GenerationNeeded when generator exists,
  // and Unsupported when no generator callback is configured.
  worldgen::ProtoChunk partialProto({3, 4}, -64, 384);
  partialProto.setPersistedStatus(worldgen::ChunkStatusId::Carvers);
  partialProto.setBlockState(0, -64, 0, BlockState("minecraft:stone"));
  const std::vector<std::uint8_t> partialBytes =
      terrain::encodeChunkNbt(worldgen::encodeProtoChunkToNbt(partialProto));

  auto partialRaw = std::make_shared<CountingStore>();
  partialRaw->blockWrites = false;
  partialRaw->data[{3, 4}] = partialBytes;

  {
    Installs installs;
    ChunkLifecycleController controllerNoGen(partialRaw, callbacksFor(installs));
    require(controllerNoGen.updateDemand({3, 4}, LoadLevel),
            "demand non-full without generator");
    require(waitUntil(controllerNoGen, [&] {
              auto st = controllerNoGen.status({3, 4});
              return st && st->state == ChunkResidencyState::Failed &&
                     st->failure == ChunkLoadFailure::Unsupported;
            }),
            "without generator, non-full disk chunk stays Unsupported");
    controllerNoGen.close();
  }

  {
    Installs installs;
    std::vector<ChunkTicketPos> genRequested;
    ChunkResidentCallbacks callbacks = callbacksFor(installs);
    callbacks.requestGeneration = [&](const ChunkTicketPos &p, std::uint64_t,
                                      int) {
      genRequested.push_back(p);
      return true;
    };
    ChunkLifecycleController controllerWithGen(partialRaw,
                                               std::move(callbacks));
    require(controllerWithGen.updateDemand({3, 4}, LoadLevel),
            "demand non-full with generator");
    require(waitUntil(controllerWithGen, [&] { return !genRequested.empty(); }),
            "with generator, non-full disk chunk requests generation");
    controllerWithGen.close();
  }
}

void testSerializedChunkStoreFailureTrackingAndVersioning() {
  struct ProgrammableStore final : RawChunkStore {
    struct Behavior {
      int remainingFailures = 0;
      bool alwaysFail = false;
      bool throwOnFail = false;
      std::string failDetail = "injected write failure";
      bool blockThisWrite = false;
    };

    StoreReadResult readChunk(const ChunkTicketPos &position) override {
      std::lock_guard lock(mutex);
      auto it = data.find(position);
      if (it == data.end())
        return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
      return {StoreReadStatus::Found, it->second, {}, std::nullopt};
    }

    StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                std::span<const std::uint8_t> bytes,
                                int) override {
      std::unique_lock lock(mutex);
      ++writeCalls;
      if (auto bit = behaviors.find(position); bit != behaviors.end()) {
        auto &b = bit->second;
        if (b.blockThisWrite) {
          b.blockThisWrite = false;
          enteredBlockedPos = position;
          cv.notify_all();
          cv.wait(lock, [this] { return releaseBlocked; });
        }
        // Re-lookup after possible mutation while blocked.
        auto bitAfter = behaviors.find(position);
        if (bitAfter != behaviors.end()) {
          auto &ba = bitAfter->second;
          if (ba.alwaysFail || ba.remainingFailures > 0) {
            if (!ba.alwaysFail)
              --ba.remainingFailures;
            const std::string detail = ba.failDetail;
            const bool shouldThrow = ba.throwOnFail;
            if (shouldThrow)
              throw std::runtime_error(detail);
            return {false, false, detail};
          }
        }
      }
      data[position].assign(bytes.begin(), bytes.end());
      return {true, false, {}};
    }
    bool supportsConcurrentAccess() const noexcept override {
      return concurrent;
    }

    bool concurrent = false;
    std::mutex mutex;
    std::condition_variable cv;
    std::map<ChunkTicketPos, Behavior> behaviors;
    std::map<ChunkTicketPos, std::vector<std::uint8_t>> data;
    std::optional<ChunkTicketPos> enteredBlockedPos;
    bool releaseBlocked = false;
    int writeCalls = 0;
  };

  // 1. Transient failure (wrote=false and thrown exception) + payload retention + retryFailed() recovery.
  {
    auto raw = std::make_shared<ProgrammableStore>();
    raw->behaviors[{1, 0}] = {1, false, false, "transient io"};
    raw->behaviors[{2, 0}] = {1, false, true, "disk full exception"};

    SerializedChunkStore store(raw, /*retainedChunks=*/4, /*maxAutoRetries=*/0);
    const auto p1 = makeChunkNbt({1, 0});
    const auto p2 = makeChunkNbt({2, 0});
    store.writeChunkAsync({1, 0}, p1, 100);
    store.writeChunkAsync({2, 0}, p2, 101);
    require(!store.flushPending(),
            "flushPending returns false when async writes fail");
    require(store.hasFailedWrites(), "hasFailedWrites reports transient failures");
    auto fails = store.failedWrites();
    require(fails.size() == 2, "two failed writes recorded");
    require(fails[0].position == ChunkTicketPos(1, 0) &&
                fails[0].version == 1 &&
                fails[0].detail == "transient io" &&
                fails[0].attempts == 1,
            "first failure preserves coordinate, version, detail, attempts");
    require(fails[1].position == ChunkTicketPos(2, 0) &&
                fails[1].version == 1 &&
                fails[1].detail == "disk full exception" &&
                fails[1].attempts == 1,
            "thrown exception is captured as failure detail");
    {
      std::lock_guard lock(raw->mutex);
      require(raw->data.empty(), "failed writes did not reach backing store");
    }

    // Write > retainedChunks other chunks to verify failed entries are NOT evicted from cache.
    for (int i = 10; i < 20; ++i)
      store.writeChunkAsync({i, 0}, makeChunkNbt({i, 0}), 200 + i);
    require(!store.flushPending(),
            "flushPending remains false while earlier failures remain unretried");
    require(store.readChunk({1, 0}).status == StoreReadStatus::Found,
            "failed entry payload remains retained in cache for retry");

    require(store.retryFailed() == 2, "retryFailed re-queues both failed chunks");
    require(store.flushPending(), "flushPending succeeds after transient retry");
    require(!store.hasFailedWrites() && store.failedWrites().empty(),
            "failed writes cleared after retry recovery");
    {
      std::lock_guard lock(raw->mutex);
      require(raw->data.at({1, 0}) == p1 && raw->data.at({2, 0}) == p2,
              "backing store receives both recovered chunks");
    }
  }

  // 2. Bounded auto-retry recovers automatically within retry budget.
  {
    auto raw = std::make_shared<ProgrammableStore>();
    raw->behaviors[{3, 0}] = {2, false, false, "blip"};
    SerializedChunkStore store(raw, 16, /*maxAutoRetries=*/2);
    const auto p3 = makeChunkNbt({3, 0});
    store.writeChunkAsync({3, 0}, p3, 300);
    require(store.flushPending(), "bounded auto-retry recovers from 2 transient failures");
    require(!store.hasFailedWrites(), "no failure recorded after auto-retry recovery");
    std::lock_guard lock(raw->mutex);
    require(raw->data.at({3, 0}) == p3, "auto-retried payload persisted");
  }

  // 3. Permanent failure remains observable with coordinate, version, and detail.
  {
    auto raw = std::make_shared<ProgrammableStore>();
    raw->behaviors[{4, 0}] = {0, true, false, "read-only filesystem"};
    SerializedChunkStore store(raw, 16, /*maxAutoRetries=*/1);
    store.writeChunkAsync({4, 0}, makeChunkNbt({4, 0}), 400);
    require(!store.flushPending(), "permanent failure makes flushPending return false");
    require(store.hasFailedWrites(), "permanent failure remains observable");
    auto fails = store.failedWrites();
    require(fails.size() == 1 &&
                fails[0].position == ChunkTicketPos(4, 0) &&
                fails[0].version == 1 &&
                fails[0].detail == "read-only filesystem",
            "permanent failure detail preserved");
    require(store.retryFailed() == 1, "permanent failure can still be explicitly retried");
    require(!store.flushPending(), "permanent failure persists across retry");
    fails = store.failedWrites();
    require(fails.size() == 1 && fails[0].attempts >= 2,
            "retry attempt count incremented on repeated failure");
  }

  // 4a. Stale version ordering: older v1 succeeding must NOT clear newer v2 failure.
  {
    auto raw = std::make_shared<ProgrammableStore>();
    raw->behaviors[{5, 0}] = {0, false, false, {}, /*blockThisWrite=*/true};
    SerializedChunkStore store(raw, 16, 0);
    const auto v1Bytes = makeChunkNbt({5, 0});
    std::vector<std::uint8_t> v2Bytes = v1Bytes;
    v2Bytes.push_back(0x42);

    store.writeChunkAsync({5, 0}, v1Bytes, 500);
    {
      std::unique_lock lock(raw->mutex);
      require(raw->cv.wait_for(lock, std::chrono::seconds(5),
                               [&] { return raw->enteredBlockedPos == ChunkTicketPos(5, 0); }),
              "v1 write entered backing store");
      // While v1 is inside inner->writeChunk, configure v2 to fail and queue v2.
      raw->behaviors[{5, 0}] = {0, true, false, "v2 write failed", false};
    }
    store.writeChunkAsync({5, 0}, v2Bytes, 501);
    {
      std::lock_guard lock(raw->mutex);
      raw->releaseBlocked = true;
      raw->cv.notify_all();
    }
    require(!store.flushPending(),
            "older v1 completing must not clear newer v2 failure");
    const auto fails = store.failedWrites();
    require(fails.size() == 1 && fails[0].position == ChunkTicketPos(5, 0) &&
                fails[0].version == 2 && fails[0].detail == "v2 write failed",
            "failure ledger records v2 failure without being overwritten by stale v1");
  }

  // 4b. Stale version ordering: older v1 failing must NOT overwrite newer v2 success.
  {
    auto raw = std::make_shared<ProgrammableStore>();
    raw->behaviors[{6, 0}] = {1, false, false, "stale v1 error", /*blockThisWrite=*/true};
    SerializedChunkStore store(raw, 16, 0);
    const auto v1Bytes = makeChunkNbt({6, 0});
    auto v2Bytes = makeChunkNbt({6, 0});
    v2Bytes.push_back(0x99);

    store.writeChunkAsync({6, 0}, v1Bytes, 600);
    {
      std::unique_lock lock(raw->mutex);
      require(raw->cv.wait_for(lock, std::chrono::seconds(5),
                               [&] { return raw->enteredBlockedPos == ChunkTicketPos(6, 0); }),
              "v1 write entered backing store for failure test");
    }
    store.writeChunkAsync({6, 0}, v2Bytes, 601);
    {
      std::lock_guard lock(raw->mutex);
      raw->releaseBlocked = true;
      raw->cv.notify_all();
    }
    require(store.flushPending(),
            "newer v2 succeeds and stale v1 failure does not poison state");
    require(!store.hasFailedWrites(), "stale v1 failure ignored after v2 queued");
    std::lock_guard lock(raw->mutex);
    require(raw->data.at({6, 0}) == v2Bytes, "backing store holds v2 bytes");
  }

  // 4c. Wave 2 P1: Async v1 queued -> replaced by failing sync v2 -> retryFailed() must retry v2.
  {
    auto raw = std::make_shared<ProgrammableStore>();
    raw->concurrent = true;
    raw->behaviors[{0, 99}] = {0, false, false, {}, /*blockThisWrite=*/true};
    raw->behaviors[{7, 0}] = {1, false, false, "sync v2 transient failure", false};
    SerializedChunkStore store(raw, /*retainedChunks=*/16, /*maxAutoRetries=*/0);
    const auto v1Bytes = makeChunkNbt({7, 0});
    auto v2Bytes = v1Bytes;
    v2Bytes.push_back(0x77);

    // Block the single async writer on {0, 99} so async v1 for {7, 0} stays queued in pendingWrites.
    store.writeChunkAsync({0, 99}, makeChunkNbt({0, 99}), 650);
    {
      std::unique_lock lock(raw->mutex);
      require(raw->cv.wait_for(lock, std::chrono::seconds(5),
                               [&] { return raw->enteredBlockedPos == ChunkTicketPos(0, 99); }),
              "blocker write entered backing store");
    }
    store.writeChunkAsync({7, 0}, v1Bytes, 651);

    // Replace queued async v1 with synchronous v2 while v1 is still sitting in pendingWrites.
    const auto syncRes = store.writeChunk({7, 0}, v2Bytes, 652);
    require(!syncRes.wrote, "synchronous v2 write fails as configured");

    // Unblock {0, 99} so async worker pops and discards stale v1.
    {
      std::lock_guard lock(raw->mutex);
      raw->releaseBlocked = true;
      raw->cv.notify_all();
    }
    require(!store.flushPending(),
            "flushPending reports failed sync v2 after stale v1 drained");
    require(store.hasFailedWrites(), "failed sync v2 remains recorded");
    require(store.retryFailed() == 1,
            "retryFailed re-queues failed sync v2 instead of skipping due to stale v1 queued flag");
    require(store.flushPending(), "retried sync v2 succeeds cleanly");
    require(!store.hasFailedWrites(), "failed writes cleared after v2 retry");
    std::lock_guard lock(raw->mutex);
    require(raw->data.at({7, 0}) == v2Bytes,
            "backing store receives retried v2 bytes");
  }

  // 5. P1-4: Bounded latestVersions & flushedQueue under repeated same-coord overwrites
  //    and many distinct coordinates (including retainedChunks == 0).
  {
    auto raw = std::make_shared<ProgrammableStore>();
    SerializedChunkStore store(raw, /*retainedChunks=*/8, /*maxAutoRetries=*/0);
    // Pin {0, 0} at front of flushed list, then rewrite {1, 0} 200 times.
    store.writeChunkAsync({0, 0}, makeChunkNbt({0, 0}), 700);
    require(store.flushPending(), "pin front flushed chunk");
    for (int i = 0; i < 200; ++i) {
      store.writeChunkAsync({1, 0}, makeChunkNbt({1, 0}), 701 + i);
      require(store.flushPending(), "repeated overwrite flush");
    }
    require(store.flushedQueueSizeForTest() == 2 &&
                store.latestVersionCountForTest() == 2 &&
                store.cachedEntryCountForTest() == 2,
            "repeated overwrites do not accumulate stale flushedQueue nodes");

    // Write 300 distinct coordinates and verify all maps remain bounded by retainedChunks=8.
    for (int i = 0; i < 300; ++i)
      store.writeChunkAsync({i + 100, 0}, makeChunkNbt({i + 100, 0}), 1000 + i);
    require(store.flushPending(), "300 distinct async writes flushed");
    require(store.flushedQueueSizeForTest() == 8 &&
                store.latestVersionCountForTest() == 8 &&
                store.cachedEntryCountForTest() == 8,
            "latestVersions and flushedQueue stay bounded by retainedChunks after 300 coords");
  }
  {
    auto raw = std::make_shared<ProgrammableStore>();
    SerializedChunkStore store(raw, /*retainedChunks=*/0, /*maxAutoRetries=*/0);
    for (int i = 0; i < 40; ++i) {
      if ((i & 1) == 0) {
        const auto res = store.writeChunk({i, 5}, makeChunkNbt({i, 5}), 1500 + i);
        require(res.wrote, "sync write with retainedChunks=0");
      } else {
        store.writeChunkAsync({i, 5}, makeChunkNbt({i, 5}), 1500 + i);
      }
    }
    require(store.flushPending(), "flush with retainedChunks=0");
    require(store.latestVersionCountForTest() == 0 &&
                store.flushedQueueSizeForTest() == 0 &&
                store.cachedEntryCountForTest() == 0,
            "retainedChunks=0 prunes latestVersions, flushedQueue, and cache to 0");
  }

  // 6. P0-2: ChunkLifecycleController::close() records and reports syncAll failures.
  {
    struct FailingSyncStore final : RawChunkStore {
      StoreReadResult readChunk(const ChunkTicketPos &) override {
        return {StoreReadStatus::Missing, {}, {}, std::nullopt};
      }
      StoreWriteResult writeChunk(const ChunkTicketPos &,
                                  std::span<const std::uint8_t>, int) override {
        return {true, false, {}};
      }
      bool syncAll(std::string *errorOut) override {
        if (errorOut)
          *errorOut = "injected terrain fsync failure";
        return false;
      }
    };
    auto failStore = std::make_shared<FailingSyncStore>();
    Installs installs;
    ChunkLifecycleController controller(failStore, callbacksFor(installs));
    std::string syncErr;
    require(!controller.close(&syncErr),
            "controller.close returns false when underlying store syncAll fails");
    require(syncErr.find("injected terrain fsync failure") != std::string::npos &&
                controller.lastSyncError().find("injected terrain fsync failure") !=
                    std::string::npos,
            "controller.close and lastSyncError preserve syncAll failure detail");
  }
}
void testDirectGeneratedChunkAndLz4LosslessTemplate() {
  // 1) 直出生成区块不缓存 worker NBT 模板（templateCountForTest() == 0），
  //    通过 directTerrain 即时编码写出有效 FULL 区块后仍不残留模板。
  auto store = std::make_shared<BlockingStore>();
  const ChunkTicketPos directPos{7, -3};
  store->statuses[directPos] = StoreReadStatus::Missing;
  Installs installs;
  std::vector<std::uint64_t> requested;
  ChunkResidentCallbacks callbacks = callbacksFor(installs);
  callbacks.requestGeneration =
      [&](const ChunkTicketPos &p, std::uint64_t epoch, int) {
        if (p == directPos) {
          requested.push_back(epoch);
          return true;
        }
        return false;
      };
  ChunkLifecycleController controller(store, callbacks);
  require(controller.updateDemand(directPos, LoadLevel), "direct demand");
  require(waitUntil(controller, [&] { return !requested.empty(); }),
          "direct missing read requests generation");
  const std::uint64_t epoch = requested.front();

  LifecycleLoadedChunk loaded;
  loaded.position = directPos;
  loaded.epoch = epoch;
  loaded.chunkX = directPos.x;
  loaded.chunkZ = directPos.z;
  loaded.statusName = "minecraft:full";
  loaded.generated = true;
  loaded.directEncode = true;
  loaded.entityData = EntityChunkDataResult{EntityChunkDataResult::Status::Empty, {}};
  require(controller.completeGeneratedChunkDirect(directPos, epoch,
                                                  std::move(loaded)),
          "direct generated chunk accepted");
  require(waitUntil(controller, [&] { return installs.count == 1; }),
          "direct generated chunk installed");
  require(controller.templateCountForTest() == 0,
          "direct generated chunk keeps zero worker NBT templates");

  auto snap = std::make_shared<DirectChunkTerrainSnapshot>();
  snap->position = directPos;
  snap->minSectionY = -4;
  snap->sectionCount = 24;
  snap->lastUpdate = 1234;
  snap->inhabitedTime = 567;
  snap->blockSections.resize(24);
  snap->biomeSections.resize(24, BiomePalettedContainer(kDefaultBiomeId));
  snap->blockSections[4].set(0, BlockState("minecraft:emerald_block").id(), true);
  snap->biomeSections[4].fill(internBiomeId("minecraft:desert"));

  ChunkLifecycleController::ChunkSavePayload payload;
  payload.directTerrain = snap;
  payload.inhabitedTime = 567;
  require(controller.requestSavePayload(directPos, 1, std::move(payload)),
          "direct terrain save accepted");
  require(waitUntil(controller, [&] { return store->writeCalls >= 1; }),
          "direct terrain written by worker");
  require(controller.templateCountForTest() == 0,
          "direct terrain save still retains zero worker NBT templates");

  const auto writes = store->writes();
  require(!writes.empty(), "direct terrain bytes present");
  const terrain::DecodedChunk decoded =
      terrain::decodeChunkNbt(std::span<const std::uint8_t>(writes.back()));
  require(decoded.status == terrain::DecodeStatus::Ok &&
              decoded.statusName == "minecraft:full" &&
              decoded.chunkX == directPos.x && decoded.chunkZ == directPos.z &&
              decoded.inhabitedTime == 567,
          "direct terrain NBT decodes with matching metadata");
  bool sawEmerald = false;
  bool sawDesert = false;
  for (const terrain::Section &sec : decoded.sections) {
    if (sec.y == 0) {
      if (sec.blockStates &&
          sec.blockStates->palette[sec.blockStates->cell(0)].name ==
              "minecraft:emerald_block")
        sawEmerald = true;
      if (sec.biomes && !sec.biomes->palette.empty() &&
          sec.biomes->palette[sec.biomes->cell(0)] == "minecraft:desert")
        sawDesert = true;
    }
  }
  require(sawEmerald && sawDesert,
          "direct terrain save preserves blocks and biomes");

  // 2) 磁盘载入区块经 LZ4 压缩模板缓存保存时，必须无损保留未知/自定义顶层 NBT 字段。
  const ChunkTicketPos diskPos{8, -3};
  nbt::RootTag customRoot = nbt::parseRoot(writes.back());
  customRoot.value.put("xPos", nbt::Tag::makeInt(diskPos.x));
  customRoot.value.put("zPos", nbt::Tag::makeInt(diskPos.z));
  customRoot.value.put("TuffCustomMeta", nbt::Tag::makeString("keep-me-lz4"));
  store->customPayloads[diskPos] = terrain::encodeChunkNbt(customRoot);
  store->statuses[diskPos] = StoreReadStatus::Found;

  require(controller.updateDemand(diskPos, LoadLevel), "disk demand");
  require(waitUntil(controller, [&] { return installs.count == 2; }),
          "disk chunk loaded");
  require(controller.templateCountForTest() == 1,
          "disk chunk caches LZ4 compressed template");
  require(controller.requestSavePayload(
              diskPos, 1,
              makeSingleCellSectionPayloadFrom(
                  0, 1, BlockState("minecraft:gold_block"),
                  snap->blockSections[4].clone())),
          "disk chunk edit save accepted");
  require(waitUntil(controller, [&] { return store->writeCalls >= 2; }),
          "disk chunk edit written");
  const auto writesAfterDisk = store->writes();
  const nbt::RootTag roundTripped = nbt::parseRoot(writesAfterDisk.back());
  const nbt::Tag *meta = roundTripped.value.get("TuffCustomMeta");
  require(meta != nullptr && meta->isString() &&
              meta->asStringView() == "keep-me-lz4",
          "LZ4 compressed template preserves unknown NBT fields losslessly");
  controller.close();
}

void testConcurrentRegionFileCacheAndMultiWorkerIo(
    const std::filesystem::path &scratch) {
  // 1) RegionFileCache 多线程并发读写与小 LRU 上限驱逐安全校验。
  const std::filesystem::path cacheDir = scratch / "concurrent_region_cache";
  std::filesystem::remove_all(cacheDir);
  {
    region::RegionFileCache cache(cacheDir, /*maxOpenFiles=*/4);
    constexpr int kThreads = 8;
    constexpr int kChunksPerThread = 24;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    std::atomic<bool> failed{false};
    for (int t = 0; t < kThreads; ++t) {
      workers.emplace_back([&, t] {
        try {
          for (int i = 0; i < kChunksPerThread; ++i) {
            const int rx = (t + i) % 8 - 4;
            const int rz = (t * 3 + i) % 4 - 2;
            const int cx = rx * 32 + (t * 2 + (i & 1));
            const int cz = rz * 32 + i;
            const std::vector<std::uint8_t> payload = makeChunkNbt({cx, cz});
            const auto wr1 = cache.writeChunk(cx, cz, payload, 1000 + i);
            if (!wr1.wrote) {
              failed.store(true);
              return;
            }
            // 重写同一槽位以验证扇区位图安全分配与旧扇区释放。
            const auto wr2 = cache.writeChunk(cx, cz, payload, 2000 + i);
            if (!wr2.wrote) {
              failed.store(true);
              return;
            }
            const auto rd = cache.readChunk(cx, cz);
            if (rd.status != region::ReadStatus::Found || rd.nbt != payload) {
              failed.store(true);
              return;
            }
          }
        } catch (...) {
          failed.store(true);
        }
      });
    }
    for (auto &w : workers)
      w.join();
    require(!failed.load(), "concurrent RegionFileCache reads/writes succeeded");
    cache.syncAll();
  }

  // 2) ChunkLifecycleController 面对真实 RegionFileStore 启用多线程池并跨多 region 并发落盘/重载。
  const std::filesystem::path worldDir = scratch / "multi_worker_world";
  const std::filesystem::path regionDir = worldDir / "region";
  std::filesystem::remove_all(worldDir);
  std::filesystem::create_directories(regionDir);

  std::vector<ChunkTicketPos> coords;
  for (int rx = -1; rx <= 1; ++rx) {
    for (int rz = -1; rz <= 0; ++rz) {
      for (int lx = 0; lx < 6; ++lx) {
        const ChunkTicketPos pos{rx * 32 + lx, rz * 32 + (lx & 3)};
        coords.push_back(pos);
        const auto wr = region::writeChunkNbt(regionDir, pos.x, pos.z,
                                              makeChunkNbt(pos), 100);
        require(wr.wrote, "seed multi-region chunk on disk");
      }
    }
  }

  {
    Installs installs;
    ChunkLifecycleController controller(regionDir, callbacksFor(installs));
    require(controller.ioWorkerCountForTest() >= 2,
            "real RegionFileStore activates multi-threaded I/O worker pool");
    for (const ChunkTicketPos &pos : coords)
      require(controller.updateDemand(pos, LoadLevel), "demand multi-region chunk");
    require(waitUntil(controller,
                      [&] {
                        return static_cast<std::size_t>(installs.count) ==
                               coords.size();
                      }),
            "all multi-region chunks loaded concurrently");

    for (const ChunkTicketPos &pos : coords) {
      require(controller.requestSavePayload(
                  pos, 1,
                  makeSingleCellSectionPayload(
                      0, 0, BlockState("minecraft:diamond_block"))),
              "save multi-region chunk edit");
    }
    require(waitUntil(controller, [&] {
              for (const ChunkTicketPos &pos : coords) {
                const auto st = controller.status(pos);
                if (!st || st->savedDirtyVersion < 1)
                  return false;
              }
              return true;
            }),
            "all multi-region edits saved through batched journal");

    for (const ChunkTicketPos &pos : coords)
      require(controller.updateDemand(pos, NoDemand), "release multi-region chunk");
    require(waitUntil(controller,
                      [&] { return controller.activeEntryCountForTest() == 0; }),
            "all multi-region chunks evicted cleanly");
    require(controller.workerLedgerCountForTest() == 0 &&
                controller.templateCountForTest() == 0,
            "multi-worker ledgers and templates fully drained");
    controller.close();
  }

  // 重新从磁盘校验所有跨 region 修改均已持久化。
  for (const ChunkTicketPos &pos : coords) {
    const auto rd = region::readChunkNbt(regionDir, pos.x, pos.z);
    require(rd.status == region::ReadStatus::Found, "reloaded multi-region chunk");
    const terrain::DecodedChunk dec = terrain::decodeChunkNbt(rd.nbt);
    require(dec.status == terrain::DecodeStatus::Ok &&
                !dec.sections.empty() && dec.sections[0].blockStates &&
                dec.sections[0].blockStates
                        ->palette[dec.sections[0].blockStates->cell(0)]
                        .name == "minecraft:diamond_block",
            "multi-region concurrent edit persisted accurately");
  }
}

void testPostProcessingAndHeightmapsRoundTrip() {
  auto store = std::make_shared<BlockingStore>();
  const ChunkTicketPos pos{9, -2};
  nbt::RootTag root = nbt::parseRoot(makeChunkNbt(pos));
  std::vector<nbt::Tag> postOuter;
  for (int i = 0; i < 24; ++i) {
    if (i == 4) {
      postOuter.push_back(list(2, {nbt::Tag::makeShort(0x123)}));
    } else {
      postOuter.push_back(nbt::Tag::makeList(0));
    }
  }
  add(root.value, "PostProcessing", list(9, std::move(postOuter)));
  nbt::Tag hm = nbt::Tag::makeCompound();
  add(hm, "WORLD_SURFACE", nbt::Tag::makeLongArray(std::vector<std::int64_t>(37, 42)));
  add(root.value, "Heightmaps", std::move(hm));
  store->customPayloads[pos] = nbt::writeRoot(root);

  std::vector<std::vector<std::int16_t>> loadedPP;
  std::map<HeightmapType, std::vector<std::uint64_t>> loadedHM;
  ChunkResidentCallbacks callbacks;
  callbacks.install = [&](LifecycleLoadedChunk &&loaded) {
    loadedPP = std::move(loaded.postProcessing);
    loadedHM = std::move(loaded.heightmaps);
    return true;
  };
  callbacks.evict = [](const ChunkTicketPos &, std::uint64_t) { return true; };

  ChunkLifecycleController controller(store, std::move(callbacks));
  require(controller.updateDemand(pos, LoadLevel), "post-process demand");
  require(waitUntil(controller, [&] {
            auto st = controller.status(pos);
            return st && st->state == ChunkResidencyState::Resident;
          }),
          "chunk with PostProcessing and Heightmaps reaches Resident");
  require(loadedPP.size() == 24 && loadedPP[4].size() == 1 &&
              loadedPP[4][0] == 0x123,
          "processLoad forwards decoded PostProcessing offsets");
  require(loadedHM.contains(HeightmapType::WorldSurface) &&
              loadedHM.at(HeightmapType::WorldSurface).size() == 37 &&
              loadedHM.at(HeightmapType::WorldSurface)[0] == 42,
          "processLoad forwards decoded Heightmaps");

  // Save with cleared PostProcessing and verify disk NBT has empty lists.
  ChunkLifecycleController::ChunkSavePayload payload;
  payload.postProcessing = std::vector<std::vector<std::int16_t>>(24);
  require(controller.requestSavePayload(pos, 1, std::move(payload)),
          "save payload with cleared PostProcessing accepted");
  require(waitUntil(controller, [&] {
            auto st = controller.status(pos);
            return st && st->savedDirtyVersion == 1;
          }),
          "cleared PostProcessing save completes");
  const auto writes = store->writes();
  require(!writes.empty(), "save produced terrain bytes");
  const DecodedChunk saved = decodeChunkNbt(writes.back());
  require(saved.status == DecodeStatus::Ok && saved.postProcessing.size() == 24,
          "saved chunk preserves 24 PostProcessing section slots");
  for (const auto &sec : saved.postProcessing)
    require(sec.empty(), "cleared PostProcessing writes empty section lists");
  require(controller.close(), "post-process lifecycle controller closes cleanly");
}

void testDirectFullSaveAndTemplateSavePreserveBlendingData() {
  // S4A-P0-2: Direct Full-chunk save snapshot & template-patched save must both
  // encode and preserve `blending_data` in the persisted Anvil NBT.
  worldgen::BlendingData expectedBd(-4, 24);
  expectedBd.heights.fill(64.0);
  expectedBd.heights[0] = 72.5;
  expectedBd.heights[7] = 58.25;

  // 1) Direct-encode generated chunk path (completeGeneratedChunkDirect + directTerrain).
  {
    auto store = std::make_shared<BlockingStore>();
    const ChunkTicketPos pos{19, -5};
    store->statuses[pos] = StoreReadStatus::Missing;
    Installs installs;
    ChunkResidentCallbacks callbacks = callbacksFor(installs);
    std::vector<std::uint64_t> requested;
    callbacks.requestGeneration =
        [&](const ChunkTicketPos &, std::uint64_t epoch, int) {
          requested.push_back(epoch);
          return true;
        };
    ChunkLifecycleController controller(store, callbacks);
    require(controller.updateDemand(pos, LoadLevel), "direct blending demand");
    require(waitUntil(controller, [&] { return !requested.empty(); }),
            "direct blending requests generation");

    LifecycleLoadedChunk loaded;
    loaded.position = pos;
    loaded.epoch = requested.front();
    loaded.chunkX = pos.x;
    loaded.chunkZ = pos.z;
    loaded.statusName = "minecraft:full";
    loaded.generated = true;
    loaded.directEncode = true;
    loaded.entityData = EntityChunkDataResult{
        EntityChunkDataResult::Status::Empty, {}};
    require(controller.completeGeneratedChunkDirect(pos, requested.front(),
                                                    std::move(loaded)),
            "completeGeneratedChunkDirect accepted");
    require(waitUntil(controller, [&] { return installs.count == 1; }),
            "direct generated chunk installed");

    auto snap = std::make_shared<DirectChunkTerrainSnapshot>();
    snap->position = pos;
    snap->minSectionY = -4;
    snap->sectionCount = 24;
    snap->blockSections.resize(24);
    snap->biomeSections.resize(24);
    ChunkLifecycleController::ChunkSavePayload payload;
    payload.directTerrain = std::move(snap);
    payload.blendingData = expectedBd;
    require(controller.requestSavePayload(pos, 1, std::move(payload)),
            "direct save payload with blending_data accepted");
    require(waitUntil(controller, [&] {
              auto st = controller.status(pos);
              return st && st->savedDirtyVersion == 1;
            }),
            "direct save payload with blending_data completes");
    const auto writes = store->writes();
    require(!writes.empty(), "direct save wrote bytes");
    const DecodedChunk decoded = decodeChunkNbt(writes.back());
    require(decoded.status == DecodeStatus::Ok &&
                decoded.blendingDataTag.has_value(),
            "direct Full save writes blending_data tag");
    const auto roundTripped =
        worldgen::decodeBlendingDataTag(*decoded.blendingDataTag);
    require(roundTripped != nullptr &&
                roundTripped->minSectionY == -4 &&
                roundTripped->sectionCount == 24 &&
                roundTripped->heights[0] == 72.5 &&
                roundTripped->heights[7] == 58.25,
            "direct Full save preserves exact blending_data fields");
    require(controller.close(), "direct blending controller closes cleanly");
  }

  // 2) Template-patched save path preserves/writes blending_data as well.
  {
    auto store = std::make_shared<BlockingStore>();
    const ChunkTicketPos pos{20, -5};
    store->customPayloads[pos] = makeChunkNbt(pos);
    ChunkResidentCallbacks callbacks;
    callbacks.install = [](LifecycleLoadedChunk &&) { return true; };
    callbacks.evict = [](const ChunkTicketPos &, std::uint64_t) { return true; };
    ChunkLifecycleController controller(store, std::move(callbacks));
    require(controller.updateDemand(pos, LoadLevel), "template blending demand");
    require(waitUntil(controller, [&] {
              auto st = controller.status(pos);
              return st && st->state == ChunkResidencyState::Resident;
            }),
            "template chunk reaches Resident");
    ChunkLifecycleController::ChunkSavePayload payload;
    payload.blendingData = expectedBd;
    require(controller.requestSavePayload(pos, 1, std::move(payload)),
            "template save payload with blending_data accepted");
    require(waitUntil(controller, [&] {
              auto st = controller.status(pos);
              return st && st->savedDirtyVersion == 1;
            }),
            "template save payload with blending_data completes");
    const DecodedChunk decoded = decodeChunkNbt(store->writes().back());
    require(decoded.status == DecodeStatus::Ok &&
                decoded.blendingDataTag.has_value(),
            "template-patched save preserves blending_data tag");
    const auto roundTripped =
        worldgen::decodeBlendingDataTag(*decoded.blendingDataTag);
    require(roundTripped != nullptr &&
                roundTripped->minSectionY == -4 &&
                roundTripped->sectionCount == 24 &&
                roundTripped->heights[0] == 72.5 &&
                roundTripped->heights[7] == 58.25,
            "template-patched save preserves exact blending_data fields");
    require(controller.close(), "template blending controller closes cleanly");
  }
}

void testSectionPatchPreservesUnknownSectionAndRootTags() {
  auto store = std::make_shared<BlockingStore>();
  const ChunkTicketPos pos{21, -6};

  nbt::RootTag root;
  root.name = "Level";
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "xPos", number(3, pos.x));
  add(root.value, "zPos", number(3, pos.z));
  add(root.value, "Status", string("minecraft:full"));
  add(root.value, "isLightOn", number(1, 0));
  add(root.value, "custom_root_flag", string("root-ok"));

  nbt::Tag stone = nbt::Tag::makeCompound();
  add(stone, "Name", string("minecraft:stone"));
  nbt::Tag states = nbt::Tag::makeCompound();
  add(states, "palette", list(10, {std::move(stone)}));
  nbt::Tag biomes = nbt::Tag::makeCompound();
  add(biomes, "palette", list(8, {string("minecraft:forest")}));
  nbt::Tag section = nbt::Tag::makeCompound();
  add(section, "Y", number(1, 0));
  add(section, "block_states", std::move(states));
  add(section, "biomes", std::move(biomes));
  add(section, "custom_sec_flag", number(3, 77));
  add(root.value, "sections", list(10, {std::move(section)}));
  store->customPayloads[pos] = nbt::writeRoot(root);

  ChunkResidentCallbacks callbacks;
  callbacks.install = [](LifecycleLoadedChunk &&) { return true; };
  callbacks.evict = [](const ChunkTicketPos &, std::uint64_t) { return true; };
  ChunkLifecycleController controller(store, std::move(callbacks));
  require(controller.updateDemand(pos, LoadLevel),
          "section patch fixture loads");
  require(waitUntil(controller, [&] {
            auto st = controller.status(pos);
            return st && st->state == ChunkResidencyState::Resident;
          }),
          "section patch fixture reaches Resident");

  BlockPalettedContainer sec0(Blocks::STONE.defaultState().id());
  sec0.set(17, Blocks::GLASS.defaultState().id());
  BlockPalettedContainer sec2(Blocks::AIR.defaultState().id());
  sec2.set(5, Blocks::DIAMOND_BLOCK.defaultState().id());

  auto patchVec = std::make_shared<std::vector<SectionBlockPatchEntry>>();
  patchVec->push_back({0, std::move(sec0)});
  patchVec->push_back({2, std::move(sec2)});
  ChunkLifecycleController::ChunkSavePayload payload;
  payload.sectionPatches = std::move(patchVec);

  require(controller.requestSavePayload(pos, 1, std::move(payload)),
          "sectionPatches payload accepted");
  require(waitUntil(controller, [&] {
            auto st = controller.status(pos);
            return st && st->savedDirtyVersion == 1;
          }),
          "sectionPatches payload saved");

  const nbt::RootTag savedRaw = nbt::parseRoot(store->writes().back());
  require(savedRaw.value.get("custom_root_flag") != nullptr &&
              savedRaw.value.get("custom_root_flag")->asStringView() ==
                  "root-ok",
          "sectionPatches preserves unknown root tag");
  const DecodedChunk decoded = decodeChunkNbt(store->writes().back());
  require(decoded.status == DecodeStatus::Ok && decoded.sections.size() == 2,
          "sectionPatches writes updated existing section and synthesized section");
  require(decoded.sections[0].blockStates->palette
                  [decoded.sections[0].blockStates->cell(17)]
                      .name == "minecraft:glass" &&
              decoded.sections[1].y == 2 &&
              decoded.sections[1].blockStates->palette
                  [decoded.sections[1].blockStates->cell(5)]
                      .name == "minecraft:diamond_block",
          "sectionPatches encodes exact block states");
  const nbt::Tag &sec0Tag = savedRaw.value.get("sections")->asList()[0];
  require(sec0Tag.get("custom_sec_flag") != nullptr &&
              sec0Tag.get("custom_sec_flag")->asNumber() == 77 &&
              sec0Tag.get("biomes") != nullptr,
          "sectionPatches preserves unknown section tag and biomes");
  require(controller.close(), "sectionPatches controller closes cleanly");
}

} // namespace

int main(int argc, char **argv) {
  try {
    require(argc == 2 || argc == 3,
            "chunk_lifecycle_tests requires scratch [official region]");
    const std::filesystem::path scratch(argv[1]);
    std::filesystem::remove_all(scratch);
    std::filesystem::create_directories(scratch);
    testReadFailuresAndResident();
    testReadInvalidatedByReadd();
    testRetiredCoordinatesDoNotAccumulate();
    testSamePositionGenerationsAreIsolated();
    testDirtyVersionAndSavingReadd();
    testSaveFailureRetryThenEvict();
    testExactSnapshotVersion();
    testOwnedRootCannotRegressWrittenVersion();
    testInvalidOwnedRootKeepsTemplate();
    testEvictionRetry();
    testEvictionRetryAfterClose();
    testOwnedRootSave();
    testSameChunkWriteOrder();
    testCloseDrainsAndRejects();
    testLightPatchRoundTrip();
    testGeneratedChunkHandoffAndTemplate();
    testDirectGeneratedChunkAndLz4LosslessTemplate();
    testConcurrentRegionFileCacheAndMultiWorkerIo(scratch);
    testSerializedChunkStoreRetainedQueueAndPartialLoad();
    testSerializedChunkStoreFailureTrackingAndVersioning();
    testPostProcessingAndHeightmapsRoundTrip();
    testDirectFullSaveAndTemplateSavePreserveBlendingData();
    testSectionPatchPreservesUnknownSectionAndRootTags();
    if (argc == 3)
      testRealDiskFixture(argv[2], scratch);
    std::cout << "chunk lifecycle tests passed"
              << (argc == 3 ? " (with real disk fixture)" : "") << "\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "chunk lifecycle test failure: " << error.what() << '\n';
    return 1;
  }
}
