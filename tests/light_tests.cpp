#include "tuff/world/level/world.hpp"
#include "tuff/world/light/light.hpp"
#include "tuff/world/light/chunk_input.hpp"
#include "tuff/world/levelgen/worldgen.hpp"
#include "tuff/world/chunk/storage.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <atomic>
#include <sstream>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace tuff;

namespace {
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

// 直读夹具：真实 `BaseChunk`，光照工作线程按句柄直接读它的区段。
std::shared_ptr<BaseChunk> makeFixtureChunk(int chunkX, int chunkZ,
                                            int minBlockSectionY,
                                            int blockSectionCount) {
  auto chunk = std::make_shared<BaseChunk>();
  chunk->initialize({chunkX, chunkZ}, minBlockSectionY * 16,
                    blockSectionCount * 16);
  return chunk;
}

// 直读模式下引擎不再保存几何镜像：报告变更之前必须先把方块写进夹具区块，
// 工作线程按变更顺序读到的才是新状态。
std::map<std::pair<int, int>, std::vector<std::shared_ptr<BaseChunk>>> &
fixtureRegistry() {
  static std::map<std::pair<int, int>,
                  std::vector<std::shared_ptr<BaseChunk>>>
      registry;
  return registry;
}

LightChunkInput inputFor(const std::shared_ptr<BaseChunk> &chunk) {
  LightChunkInput input;
  input.chunkX = chunk->pos().x;
  input.chunkZ = chunk->pos().z;
  input.minBlockSectionY = chunk->minSectionY();
  input.blockSectionCount = chunk->sectionCount();
  input.chunkHandle = chunk;
  auto &list = fixtureRegistry()[{input.chunkX, input.chunkZ}];
  if (std::find(list.begin(), list.end(), chunk) == list.end())
    list.push_back(chunk);
  return input;
}

void setCell(BaseChunk &chunk, int sectionIndex, Pos local,
             const BlockState &state) {
  BlockSection &section = chunk.sections[static_cast<std::size_t>(sectionIndex)];
  section.set(lightIndex(local.x, local.y, local.z), state.id(),
              /*compact=*/true);
}

void setUniformSection(BaseChunk &chunk, int sectionIndex,
                       const BlockState &state) {
  BlockSection &section = chunk.sections[static_cast<std::size_t>(sectionIndex)];
  section.blocks.fill(state.id());
  section.nonEmpty = state.isAir() ? 0 : kLightVolume;
  section.initSingleRandomTick(state.id());
}

// 只把状态写进夹具区块（批量上报路径用）。
void writeFixtureCell(LightCellUpdate update) {
  const auto found = fixtureRegistry().find({update.x >> 4, update.z >> 4});
  if (found == fixtureRegistry().end())
    return;
  for (const std::shared_ptr<BaseChunk> &ptr : found->second) {
    BaseChunk &chunk = *ptr;
    const int index = (update.y - chunk.minY()) >> 4;
    if (index < 0 || index >= chunk.sectionCount())
      continue;
    chunk.sections[static_cast<std::size_t>(index)].set(
        lightIndex(update.x & 15, update.y & 15, update.z & 15), update.state,
        /*compact=*/true);
  }
}

void reportCell(LightService &service, LightCellUpdate update) {
  const auto found = fixtureRegistry().find({update.x >> 4, update.z >> 4});
  bool sameClass = false;
  if (found != fixtureRegistry().end()) {
    // 同一坐标可能对应多个夹具（同一份输入喂给两个服务）：全部写一遍，
    // 只有当坐标只对应一个夹具时才做“光学类别未变就不上报”的过滤，
    // 与 `World` 的过滤语义保持一致。
    const bool filter = found->second.size() == 1;
    const auto table = defaultLightOpticalTable();
    for (const std::shared_ptr<BaseChunk> &ptr : found->second) {
      BaseChunk &chunk = *ptr;
      const int index = (update.y - chunk.minY()) >> 4;
      if (index < 0 || index >= chunk.sectionCount())
        continue;
      BlockSection &section = chunk.sections[static_cast<std::size_t>(index)];
      const std::size_t cell =
          lightIndex(update.x & 15, update.y & 15, update.z & 15);
      const BlockState::Id previous = section.get(cell);
      section.set(cell, update.state, /*compact=*/true);
      if (filter && table->classForState(previous) ==
                        table->classForState(update.state))
        sameClass = true;
    }
  }
  if (sameClass)
    return;
  service.reportBlockCell(update);
}

// 每个用例开始前清空夹具登记，避免上一个用例的同坐标区块干扰过滤判断。
template <class Fn> void runTest(Fn &&fn) {
  fixtureRegistry().clear();
  fn();
}

std::vector<std::string> splitTabs(const std::string &line) {
  std::vector<std::string> fields;
  std::size_t start = 0;
  for (;;) {
    const auto tab = line.find('\t', start);
    fields.push_back(line.substr(
        start, tab == std::string::npos ? std::string::npos : tab - start));
    if (tab == std::string::npos)
      return fields;
    start = tab + 1;
  }
}

LightChunkInput rawEmptyChunkFixture(int chunkX, int chunkZ,
                                     int minBlockSectionY,
                                     int blockSectionCount);

LightChunkInput emptyChunkFixture(int chunkX, int chunkZ,
                                  int minBlockSectionY,
                                  int blockSectionCount) {
  return rawEmptyChunkFixture(chunkX, chunkZ, minBlockSectionY,
                              blockSectionCount);
}

LightChunkInput chunkFixture(int chunkX, int chunkZ, int minBlockSectionY,
                             int blockSectionCount) {
  auto chunk = makeFixtureChunk(chunkX, chunkZ, minBlockSectionY,
                                blockSectionCount);
  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  setCell(*chunk, 0, {1, 2, 3}, lamp);
  return inputFor(chunk);
}

LightChunkInput rawEmptyChunkFixture(int chunkX, int chunkZ,
                                    int minBlockSectionY,
                                    int blockSectionCount) {
  return inputFor(
      makeFixtureChunk(chunkX, chunkZ, minBlockSectionY, blockSectionCount));
}

LightChunkInput skyRoofChunk(int chunkX, int chunkZ) {
  auto chunk = makeFixtureChunk(chunkX, chunkZ, 0, 1);
  for (int z = 0; z < 16; ++z)
    for (int x = 0; x < 16; ++x)
      setCell(*chunk, 0, {x, 8, z}, Blocks::STONE.defaultState());
  return inputFor(chunk);
}

bool reportBlock(LightService &service, int chunkX, int chunkZ, Pos position,
                 const BlockState &, const BlockState &newState) {
  reportCell(service, {chunkX * 16 + (position.x & 15), position.y,
                           chunkZ * 16 + (position.z & 15), newState.id()});
  return true;
}

void reportOwnedCell(LightService &service, int chunkX, int chunkZ,
                     Pos position, const BlockState &state,
                     bool = false, std::uint64_t = 0) {
  reportCell(service, {chunkX * 16 + (position.x & 15), position.y,
                           chunkZ * 16 + (position.z & 15), state.id()});
}

int blockLightAt(const std::shared_ptr<const LightChunkSnapshot> &snapshot,
                 int x, int y, int z) {
  if (!snapshot)
    return -1;
  const LightSectionSnapshot *section = snapshot->section(y >> 4);
  return section ? section->light(LightLayer::Block, x & 15, y & 15, z & 15)
                 : -1;
}

int skyLightAt(const std::shared_ptr<const LightChunkSnapshot> &snapshot,
               int x, int y, int z) {
  return snapshot ? snapshot->lightValue(LightLayer::Sky, x, y, z) : -1;
}

void dataLayerLayout() {
  require(kLightLayerBytes == 2048, "DataLayer is 2048 bytes");
  require(kLightVolume == 4096, "a section has 4096 cells");
  std::array<std::uint8_t, kLightVolume> values{};
  for (int y = 0; y < 16; ++y)
    for (int z = 0; z < 16; ++z)
      for (int x = 0; x < 16; ++x)
        values[lightIndex(x, y, z)] =
            static_cast<std::uint8_t>((x * 3 + y * 5 + z * 7) & 15);
  const auto mixed = LightLayerSnapshot::mixed(values);
  require(mixed.isMixed() && mixed.packedByteCount() != 0 &&
              mixed.packedByteCount() == 2048,
          "mixed layer owns packed nibbles");
  for (int y = 0; y < 16; ++y)
    for (int z = 0; z < 16; ++z)
      for (int x = 0; x < 16; ++x)
        require(mixed.get(x, y, z) == values[lightIndex(x, y, z)],
                "DataLayer uses y<<8|z<<4|x");
  const std::size_t odd = lightIndex(1, 2, 3);
  require((mixed.packedByte(odd >> 1) >> 4) == values[odd],
          "odd indices use the high nibble");
  const std::size_t even = lightIndex(0, 2, 3);
  require((mixed.packedByte(even >> 1) & 15) == values[even],
          "even indices use the low nibble");
  std::array<std::uint8_t, kLightLayerBytes> packed{};
  mixed.readPacked(packed);
  require(LightLayerSnapshot::mixedPacked(packed) == mixed,
          "2048-byte packed layer round-trips exactly");

  const auto missing = LightLayerSnapshot::missing();
  const auto zero = LightLayerSnapshot::uniform(0);
  const auto full = LightLayerSnapshot::uniform(15);
  require(missing.isMissing() && zero.isUniform() && full.isUniform() &&
              zero.stateByte() == kLightUniformFlag &&
              full.stateByte() == (kLightUniformFlag | 15),
          "missing and compact uniform state bytes remain distinct");
  require(missing.packedByteCount() == 0 && zero.packedByteCount() == 0,
          "missing and uniform layers allocate no packed array");
  require(missing != zero && zero != full && full.get(7, 8, 9) == 15,
          "uniform values round-trip through the layer API");
  bool rejected = false;
  try {
    (void)LightLayerSnapshot::uniform(16);
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  require(rejected, "light values above 15 are rejected");
}

void sectionRangesAndSnapshots() {
  auto input = chunkFixture(-2, 3, -4, 3);
  require(input.minLightSectionY() == -5 && input.lightSectionCount() == 5,
          "light range is min block section - 1 with two padding sections");
  require(input.blockSectionCount == 3 &&
              input.chunkHandle->sections[0].storagePtr() != nullptr &&
              input.chunkHandle->sections[1].storagePtr() == nullptr,
          "fixture chunk carries real per-section storage");

  LightService service(-4, 3, LightWorkerOptions{1000, 4096, false, false});
  const auto generation = service.submitChunk(std::move(input));
  require(generation != 0, "chunk snapshot is accepted");
  require(service.waitIdleForTesting(), "light worker finishes snapshot");
  service.drainPublished();
  auto snapshot = service.latestLayerChunk(LightLayer::Block, -2, 3);
  require(snapshot && snapshot->generation == generation,
          "published chunk keeps its generation");
  require(snapshot->skyLightComplete && snapshot->propagationComplete &&
              snapshot->protocolReady,
          "completed light layers become protocol ready");
  require(snapshot->section(-5) && snapshot->section(-3) &&
              snapshot->section(-1) && snapshot->section(-6) == nullptr &&
              snapshot->section(0) == nullptr &&
              snapshot->lightSectionCount() == 5,
          "published snapshot keeps all light padding sections and bounds");
  require(snapshot->section(-4)->light(LightLayer::Block, 1, 2, 3) == 15 &&
              snapshot->section(-4)->light(LightLayer::Sky, 1, 2, 3) == 0 &&
              service.latestLayerChunk(LightLayer::Sky, -2, 3) == nullptr,
          "disabled sky dimension leaves sky layer absent");
}

void opticalMetadata() {
  const auto &stone = lightPropertiesOf(Blocks::STONE.defaultState());
  const auto &glass = lightPropertiesOf(Blocks::GLASS.defaultState());
  const auto &lampOff = lightPropertiesOf(Blocks::REDSTONE_LAMP.defaultState());
  const auto lampOnState = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  const auto &lampOn = lightPropertiesOf(lampOnState);
  require(stone.supported && stone.emission == 0 && stone.dampening == 15 &&
              stone.canOcclude && !stone.useShapeForLightOcclusion,
          "stone metadata comes from the official table");
  require(glass.supported && glass.dampening == 0 && !glass.canOcclude &&
              glass.propagatesSkylightDown,
          "glass separates occlusion from dampening");
  require(lampOff.supported && lampOn.supported && lampOff.emission == 0 &&
              lampOn.emission == 15 && lampOn.dampening == 15,
          "redstone lamp emission is state-dependent");

  const auto water0 = Blocks::WATER.defaultState();
  const auto water1 = Blocks::WATER.defaultState().with(
      PropertyKind::Level, std::uint8_t{1});
  require(!hasDifferentLightProperties(water0, water1),
          "water level changes do not alter light properties");
  require(hasDifferentLightProperties(Blocks::REDSTONE_LAMP.defaultState(),
                                      lampOnState),
          "emission differences force a light recheck");
  auto oldProperties = stone;
  auto changed = stone;
  changed.canOcclude = false;
  require(!hasDifferentLightProperties(oldProperties, changed),
          "Java hasDifferentLightProperties keeps canOcclude separate");
  changed.useShapeForLightOcclusion = true;
  require(hasDifferentLightProperties(oldProperties, changed),
          "useShapeForLightOcclusion forces a recheck");
  require(hasDifferentLightProperties(unsupportedLightProperties(), stone),
          "unknown metadata conservatively requests a recheck");
  require(!hasDifferentSectionLightProperties(false, false) &&
              hasDifferentSectionLightProperties(false, true),
          "section emptiness transitions are independent from block properties");

  const BlockState extension("minecraft:future_light_probe",
                             {{"future", "value"}});
  require(!lightPropertiesOf(extension).supported,
          "an imported unknown state never gets guessed light metadata");
}

void opticalAssetCoverage(const std::filesystem::path &assets) {
  require(officialLightProperties(
              "minecraft:note_block",
              "instrument=banjo,note=0,powered=false").supported,
          "official lookup resolves a note block key");
  std::ifstream names(assets / "block_names.txt");
  require(names.good(), "open official light block-name list");
  std::string name;
  std::size_t blocks = 0;
  while (std::getline(names, name)) {
    if (!name.empty() && name.back() == '\r') name.pop_back();
    if (name.empty()) continue;
    const Block *block = findBlockByName(name);
    require(block != nullptr,
            "official light name is registered: " + name);
    ++blocks;
  }
  require(blocks >= 60, "the official optical fixture covers the registry subset");

  std::ifstream tsv(assets / "block_light.tsv");
  require(tsv.good(), "open official optical TSV");
  std::unordered_set<std::string> officialKeys;
  std::size_t rows = 0;
  while (std::getline(tsv, name)) {
    if (!name.empty() && name.back() == '\r') name.pop_back();
    if (name.empty()) continue;
    ++rows;
    const auto fields = splitTabs(name);
    require(fields.size() == 7,
            "official optical row has seven fields");
    const std::string &blockName = fields[0];
    const std::string &propertyText = fields[1];
    officialKeys.insert(blockName + "\t" + propertyText);
    const Block *block = findBlockByName(blockName);
    require(block != nullptr, "official optical block is registered");
    {
      std::map<std::string, std::string> propertyMap;
      std::size_t start = 0;
      while (start < propertyText.size()) {
        const auto comma = propertyText.find(',', start);
        const std::string item = propertyText.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        const auto equals = item.find('=');
        require(equals != std::string::npos,
                "official optical property has a value");
        propertyMap.emplace(item.substr(0, equals), item.substr(equals + 1));
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
      std::uint32_t variant = 0;
      // Some registry-subset properties are narrower than vanilla (for example
      // note-block mob-head instruments). Those absent C++ states are not
      // fabricated here; only the intersection is checked.
      if (!block->stateDefinition().variantOf(propertyMap, variant))
        continue;
      const BlockState state =
          BlockState::fromId(block->firstState() + variant);
      const auto &metadata = lightPropertiesOf(state);
      require(metadata.supported,
              "official state resolves to official optical metadata: " + blockName +
                  "[" + propertyText + "] instrument=" +
                  state.get("instrument"));
      require(metadata.emission == std::stoi(fields[2]) &&
                  metadata.dampening == std::stoi(fields[3]) &&
                  metadata.canOcclude == (fields[4] == "1") &&
                  metadata.useShapeForLightOcclusion == (fields[5] == "1") &&
                  metadata.propagatesSkylightDown == (fields[6] == "1"),
              "official optical values match the runtime metadata: " + blockName);
    }
  }
  require(rows == 29873,
          "official optical TSV row count is pinned: " + std::to_string(rows));

  for (const BlockRegistration &registration : blockRegistry()) {
    if (!registration.metadata.supported) continue;
    const Block &block = blockByName(registration.name);
    for (const BlockState &state : block.states()) {
      std::string properties;
      for (const auto &[key, value] : state.properties()) {
        if (!properties.empty()) properties.push_back(',');
        properties += key;
        properties.push_back('=');
        properties += value;
      }
      const bool official = officialKeys.contains(
          registration.name + "\t" + properties);
      require(lightPropertiesOf(state).supported == official,
              "light metadata support exactly tracks official state identity: " +
                  registration.name + "[" + properties + "]");
    }
  }
}

void workerPublicationAndInvalidation() {
  const auto mainThread = std::this_thread::get_id();
  LightService service(-4, 3, LightWorkerOptions{1000, 4096, false, false});
  std::thread::id callbackThread;
  int callbacks = 0;
  service.setPublishCallback([&](std::shared_ptr<const LightChunkSnapshot> snapshot) {
    callbackThread = std::this_thread::get_id();
    ++callbacks;
    require(snapshot && snapshot->propagationComplete &&
                snapshot->protocolReady,
            "callback receives a complete protocol-ready snapshot");
  });
  const auto firstGeneration =
      service.submitChunk(chunkFixture(3, -2, -4, 3));
  require(firstGeneration == 1, "first snapshot has generation one");
  require(service.waitIdleForTesting(), "worker reaches idle");
  service.drainPublished();
  require(callbacks == 1 && callbackThread == mainThread,
          "publication callback runs on the main thread");
  auto first = service.latestLayerChunk(LightLayer::Block, 3, -2);
  require(first && first->generation == firstGeneration,
          "first immutable snapshot is visible after drain");
  const int beforeLight =
      first->section(-4)->light(LightLayer::Block, 1, 4, 5);

  reportCell(service, 
      {3 * 16 + 1, (-4) * 16 + 4, (-2) * 16 + 5,
       Blocks::REDSTONE_LAMP.defaultState().with("lit", "true").id()});
  require(service.waitIdleForTesting(), "worker applies block change");
  service.drainPublished();
  auto second = service.latestLayerChunk(LightLayer::Block, 3, -2);
  require(second && second->generation == 2,
          std::string("new generation is published after a block change: ") +
              (second ? std::to_string(second->generation) : "missing"));
  const auto updatedOptical =
      service.opticalPropertiesForTesting(3 * 16 + 1, (-4) * 16 + 4, (-2) * 16 + 5);
  require(updatedOptical && updatedOptical->emission == 15 &&
              second->section(-4)->light(LightLayer::Block, 1, 4, 5) == 15,
          "worker updates owned optical metadata");
  require(beforeLight < 15,
          "previously captured light level remains below the new source");

  LightService staleService(-1, 1);
  const auto staleGeneration = staleService.submitChunk(chunkFixture(1, 1, -1, 1));
  require(staleGeneration == 1 && staleService.waitIdleForTesting(),
          "old snapshot is published before invalidation");
  require(staleService.unloadChunk(1, 1),
          "unload advances the chunk generation");
  const auto reloadGeneration = staleService.submitChunk(chunkFixture(1, 1, -1, 1));
  require(reloadGeneration == 3, "reload receives a new generation");
  require(staleService.waitIdleForTesting(), "stale worker run completes");
  staleService.drainPublished();
  auto reloaded = staleService.latestLayerChunk(LightLayer::Block, 1, 1);
  require(reloaded && reloaded->generation == reloadGeneration,
          "stale worker result cannot replace a reloaded chunk");
}

void publicationBatchVisibility() {
  LightService service(-1, 1, LightWorkerOptions{1000, 16, true, false});
  std::vector<std::shared_ptr<const LightChunkSnapshot>> delivered;
  service.setPublishCallback([&](std::shared_ptr<const LightChunkSnapshot> snapshot) {
    delivered.push_back(std::move(snapshot));
  });
  require(service.submitChunk(emptyChunkFixture(-1, 0, -1, 1)) != 0 &&
              service.submitChunk(emptyChunkFixture(0, 0, -1, 1)) != 0,
          "two-chunk publication batch is queued while paused");
  require(service.latestLayerChunk(LightLayer::Block, -1, 0) == nullptr &&
              service.latestLayerChunk(LightLayer::Block, 0, 0) == nullptr,
          "paused batch publishes neither chunk early");
  service.resumeForTesting();
  require(service.waitIdleForTesting(), "two-chunk publication batch completes");
  service.drainPublished();
  require(delivered.size() == 2 &&
              delivered[0]->revision == delivered[1]->revision,
          "both chunks from one worker batch become visible with one revision");
  require(service.latestLayerChunk(LightLayer::Block, 0, 0) == delivered[0] &&
              service.latestLayerChunk(LightLayer::Block, -1, 0) == delivered[1],
          "one drain publishes the complete batch in deterministic key order");
}

void coalescedProtocolDeltaIsCumulative() {
  const auto air = airState();
  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  LightService service(0, 2, LightWorkerOptions{1000, 16, false, false});
  require(service.submitChunk(emptyChunkFixture(0, 0, 0, 2)) != 0,
          "cumulative-delta fixture loads");
  require(service.waitIdleForTesting(), "cumulative-delta baseline completes");
  service.drainPublished();
  auto baseline = service.latestLayerChunk(LightLayer::Block, 0, 0);
  require(baseline != nullptr, "cumulative-delta baseline published");
  service.pauseForTesting();
  require(reportBlock(service, 0, 0, {1, 1, 1}, air, lamp) &&
              service.processChunkBatchForTesting(0, 0),
          "first undrained revision completes");
  require(reportBlock(service, 0, 0, {1, 17, 1}, air, lamp) &&
              service.processChunkBatchForTesting(0, 0),
          "second undrained revision completes");
  service.drainPublished();
  auto latest = service.latestLayerChunk(LightLayer::Block, 0, 0);
  const auto sectionZero = std::find_if(
      latest->changedSections.begin(), latest->changedSections.end(),
      [](const auto &change) {
        return change.sectionY == 0 && change.block;
      });
  const auto sectionOne = std::find_if(
      latest->changedSections.begin(), latest->changedSections.end(),
      [](const auto &change) {
        return change.sectionY == 1 && change.block;
      });
  require(sectionZero != latest->changedSections.end() &&
              sectionOne != latest->changedSections.end(),
          "coalesced publication preserves both undrained layer deltas");
  require(latest->deltaBaseRevision == baseline->revision,
          "coalesced ready delta keeps the last drained base revision");
}

void workerQueueAndClose() {
  LightService service(-1, 1, LightWorkerOptions{1, 1, true});
  const auto first = service.submitChunk(chunkFixture(0, 0, -1, 1));
  const auto second = service.submitChunk(chunkFixture(1, 0, -1, 1));
  require(first != 0 && second != 0,
          "capacity coalesces valid chunks instead of dropping them");
  require(service.stats().rejected == 0 &&
              service.stats().pendingChunks == 2,
          "paused overflow remains owned and retryable");
  require(service.submitChunk(LightChunkInput{}) == 0 &&
              service.submitChunk(emptyChunkFixture(0, 0, 0, 1)) == 0,
          "invalid chunk submissions are rejected explicitly");
  const auto invalidGeneration = service.stats().rejected;
  require(invalidGeneration == 2, "invalid requests are counted as rejected");
  service.resumeForTesting();
  require(service.waitIdleForTesting(), "paused worker drains coalesced work");
  service.drainPublished();
  require(service.latestLayerChunk(LightLayer::Block, 0, 0) &&
              service.latestLayerChunk(LightLayer::Block, 1, 0),
          "both coalesced chunks are published after capacity recovery");
  require(service.stats().queueHighWater >= 2,
          "coalesced pending high-water is observed");
  service.close();
  require(service.submitChunk(chunkFixture(2, 0, -1, 1)) == 0 &&
              service.stats().rejected == 3,
          "closed service refuses new work");

  LightService draining(-1, 1, LightWorkerOptions{1, 4, true});
  const auto generation = draining.submitChunk(chunkFixture(4, 0, -1, 1));
  require(generation != 0, "close fixture queues a snapshot");
  draining.close();
  draining.drainPublished();
  auto delivered = draining.latestLayerChunk(LightLayer::Block, 4, 0);
  require(delivered && delivered->generation == generation,
          "close drains queued work before joining the worker");

  LightService batching(-1, 1, LightWorkerOptions{1000, 16, true});
  const auto loadGeneration = batching.submitChunk(chunkFixture(5, 0, -1, 1));
  require(loadGeneration == 1, "batched fixture loads once");
  for (int x = 0; x < 2; ++x)
    reportCell(batching, 
        {5 * 16 + x, -15, 1,
         (x == 0 ? Blocks::STONE.defaultState()
                 : Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"))
             .id()});
  batching.resumeForTesting();
  require(batching.waitIdleForTesting(), "coalesced batch completes");
  const auto batchStats = batching.stats();
  require(batchStats.processedBlockChanges == 2 &&
              batchStats.processedBatches == 1,
          "block changes share one worker batch/task");
  batching.drainPublished();
  auto batched = batching.latestLayerChunk(LightLayer::Block, 5, 0);
  require(batched && batched->generation == 3,
          "coalesced changes carry the newest generation");

  LightWorkerOptions windowedOptions;
  require(windowedOptions.batchWindowMs == 30,
          "default batch collection window is 30 ms");
  windowedOptions.batchWindowMs = 60;
  LightService windowed(0, 1, windowedOptions);
  require(windowed.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0 &&
              windowed.waitIdleForTesting(),
          "windowed fixture loads");
  require(windowed.waitWorkerSleepingForTesting(),
          "windowed worker reaches sleep before window test");
  const auto batchesBefore = windowed.stats().processedBatches;
  reportOwnedCell(windowed, 0, 0, {8, 8, 8},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  reportOwnedCell(windowed, 0, 0, {8, 8, 8}, airState());
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (windowed.stats().processedBatches == batchesBefore &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  require(windowed.waitIdleForTesting(), "windowed worker finishes cleanly");
  const auto afterWindow = windowed.stats();
  // 直读模式没有几何镜像可对比批前状态：A→B→A 在窗口内折叠成一个“最新状态”
  // 上报，传播器读实时方块后发现没有变化自然收敛（只多一次空传播，不是错误）。
  require(afterWindow.processedBatches == batchesBefore + 1 &&
              afterWindow.processedBlockChanges == 1,
          "timed collection window collapses toggling writes into one cell");
}

void recoverableChangesAndBoundedPublication() {
  LightService service(-1, 1, LightWorkerOptions{1, 512, true});
  require(service.submitChunk(chunkFixture(9, 0, -1, 1)) != 0 &&
              service.submitChunk(chunkFixture(10, 0, -1, 1)) != 0,
          "small-capacity worker retains both pending chunks");

  const auto lampOn =
      Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  for (int x = 0; x < 4; ++x)
    reportCell(service, {10 * 16 + x, -15, 1, lampOn.id()});
  require(service.unloadChunk(9, 0), "unload tombstone is retained");
  require(service.stats().pendingChunks >= 2,
          "pending controls remain in the SPSC delivery queue while paused");

  service.resumeForTesting();
  require(service.waitIdleForTesting(), "recovery state drains completely");
  require(service.stats().pendingPublications >= 1,
          "completed layer results remain queued until the main drain");
  service.drainPublished();
  require(service.latestLayerChunk(LightLayer::Block, 9, 0) == nullptr,
          "delivered unload tombstone prevents old-generation resurrection");
  auto newest = service.latestLayerChunk(LightLayer::Block, 10, 0);
  const auto newestOpt =
      service.opticalPropertiesForTesting(10 * 16 + 3, -15, 1);
  require(newest && newestOpt && newestOpt->emission == 15 &&
              blockLightAt(newest, 10 * 16 + 3, -15, 1) == 15,
          "all coalesced live changes remain visible after overflow");
  require(newest->lifecycleEpoch != 0 &&
              newest->revision != 0,
          "coalesced result has a worker publication revision");

  for (int i = 0; i < 200; ++i)
    reportCell(service, 
        {10 * 16 + (i & 15), -16, 0,
         (i & 1 ? Blocks::STONE.defaultState() : lampOn).id()});
  require(service.waitIdleForTesting(), "long pending write reaches worker");
  require(service.stats().pendingPublications >= 1,
          "same-chunk generations remain queued until main drain");

  LightService sectionBatch(-1, 1, LightWorkerOptions{100, 16, true});
  require(sectionBatch.submitChunk(emptyChunkFixture(11, 0, -1, 1)) != 0,
          "empty section batch fixture loads");
  reportCell(sectionBatch, 
      {11 * 16 + 1, -15, 1, Blocks::STONE.defaultState().id()});
  reportCell(sectionBatch, {11 * 16 + 1, -15, 1, airState().id()});
  reportCell(sectionBatch, {11 * 16 + 2, -15, 1, lampOn.id()});
  sectionBatch.resumeForTesting();
  require(sectionBatch.waitIdleForTesting(), "unordered cell batch completes");
  sectionBatch.drainPublished();
  auto sectionSnapshot =
      sectionBatch.latestLayerChunk(LightLayer::Block, 11, 0);
  require(sectionSnapshot && !sectionSnapshot->section(-1)->empty,
          "final per-section state wins over historical cell emptiness");
  const auto p1 = sectionBatch.opticalPropertiesForTesting(11 * 16 + 1, -15, 1);
  const auto p2 = sectionBatch.opticalPropertiesForTesting(11 * 16 + 2, -15, 1);
  require(p1 && p2 && p1->emission == 0 && p2->emission == 15,
          "coalesced fill-clear-fill keeps final cell contents");
}

std::shared_ptr<const LightChunkSnapshot>
settledChunk(LightService &service, int chunkX, int chunkZ);

void ownedCellQueueGrowthAndWakeup() {
  LightWorkerOptions small;
  small.batchSize = 16;
  small.maxQueuedCommands = 16;
  small.startPausedForTesting = true;
  small.hasSkyLight = false;
  small.batchWindowMs = 0;
  small.cellQueueCapacity = 4;
  LightService service(-1, 1, small);
  require(service.submitChunk(emptyChunkFixture(0, 0, -1, 1)) != 0,
          "small owned-cell ring fixture loads");
  for (int x = 0; x < 6; ++x)
    reportOwnedCell(service, 0, 0, {x, -15, 1}, Blocks::STONE.defaultState());
  // This newest record crosses the initial segment boundary and targets a
  // cell queued in the first segment. It must retain global FIFO ordering.
  reportOwnedCell(service, 0, 0, {0, -15, 1},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(service.stats().rejected == 0 &&
              service.stats().droppedGeometryTasks == 0,
          "a full initial geometry segment grows without rejecting work");
  service.resumeForTesting();
  require(service.waitIdleForTesting(), "accepted geometry records drain");
  service.drainPublished();
  auto snapshot = service.latestLayerChunk(LightLayer::Block, 0, 0);
  const auto p0 = service.opticalPropertiesForTesting(0, -15, 1);
  const auto p5 = service.opticalPropertiesForTesting(5, -15, 1);
  require(snapshot && p0 && p5 && p0->emission == 15 &&
              p5->dampening == 15,
          "records appended to a new segment replay in order with the newest "
          "value winning");

  LightWorkerOptions wakeOptions;
  wakeOptions.batchWindowMs = 0;
  LightService waking(0, 1, wakeOptions);
  require(waking.submitChunk(emptyChunkFixture(1, 1, 0, 1)) != 0,
          "wake fixture loads");
  (void)settledChunk(waking, 1, 1);
  require(waking.waitWorkerSleepingForTesting(),
          "worker advertises its pre-wait state");
  reportOwnedCell(waking, 1, 1, {1, 1, 1},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(waking.waitIdleForTesting(),
          "one record after the sleep transition wakes the worker");
  waking.drainPublished();
  auto woken = waking.latestLayerChunk(LightLayer::Block, 1, 1);
  const auto wokenOpt = waking.opticalPropertiesForTesting(16 + 1, 1, 16 + 1);
  require(woken && wokenOpt && wokenOpt->emission == 15,
          "the wake race path publishes the single queued record");

  LightWorkerOptions closeOptions;
  closeOptions.startPausedForTesting = true;
  closeOptions.batchWindowMs = 0;
  closeOptions.cellQueueCapacity = 2;
  LightService closing(-1, 1, closeOptions);
  require(closing.submitChunk(emptyChunkFixture(3, 0, -1, 1)) != 0,
          "close fixture loads");
  for (int x = 0; x < 3; ++x)
    reportOwnedCell(closing, 3, 0, {x, -15, 1}, Blocks::STONE.defaultState());
  require(closing.stats().rejected == 0 &&
              closing.stats().droppedGeometryTasks == 0,
          "close drains records appended to additional segments");
  closing.close();
  closing.drainPublished();
  auto closed = closing.latestLayerChunk(LightLayer::Block, 3, 0);
  const auto c0 = closing.opticalPropertiesForTesting(3 * 16 + 0, -15, 1);
  const auto c1 = closing.opticalPropertiesForTesting(3 * 16 + 1, -15, 1);
  const auto c2 = closing.opticalPropertiesForTesting(3 * 16 + 2, -15, 1);
  require(closed && c0 && c1 && c2 && c0->dampening == 15 &&
              c1->dampening == 15 && c2->dampening == 15,
          "close drains every accepted record across SPSC segments");
  require(closing.stats().rejected == 0,
          "draining records accepted before close does not reject them");
  reportOwnedCell(closing, 3, 0, {3, -15, 1}, Blocks::STONE.defaultState());
  require(closing.stats().rejected == 1,
          "a cell submitted after close is rejected explicitly");
  require(closing.submitChunk(emptyChunkFixture(4, 0, -1, 1)) == 0 &&
              closing.stats().rejected == 2,
          "a chunk submitted after close is rejected explicitly");
}

void growableResultQueueHandsOffBurst() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  options.startPausedForTesting = true;
  options.hasSkyLight = false;
  options.resultQueueBytes = 2 * 32;
  LightService service(-1, 1, options);
  for (int chunkX = 10; chunkX < 14; ++chunkX)
    require(service.submitChunk(emptyChunkFixture(chunkX, 0, -1, 1)) != 0,
            "result-growth chunk load is accepted");
  service.resumeForTesting();
  require(service.waitIdleForTesting(),
          "worker completes while the main result consumer is not draining");
  service.drainPublished();
  for (int chunkX = 10; chunkX < 14; ++chunkX)
    require(service.latestLayerChunk(LightLayer::Block, chunkX, 0) != nullptr,
            "each result appended beyond the first segment is delivered");
  require(service.stats().pendingPublications == 0,
          "the grown result ring is fully drained");
}

void segmentedQueuesPreserveConcurrentLifecycle() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  options.hasSkyLight = false;
  options.maxQueuedCommands = 2;
  options.cellQueueCapacity = 2;
  options.resultQueueBytes = 2 * 32;
  LightService service(-1, 1, options);
  for (int chunkX = 20; chunkX < 68; ++chunkX)
    require(service.submitChunk(emptyChunkFixture(chunkX, 0, -1, 1)) != 0,
            "segmented lifecycle load remains accepted while the worker runs");
  require(service.waitIdleForTesting(),
          "concurrent segmented lifecycle controls drain completely");
  service.drainPublished();
  for (int chunkX = 20; chunkX < 68; ++chunkX)
    require(service.latestLayerChunk(LightLayer::Block, chunkX, 0) != nullptr,
            "every lifecycle control across appended segments is published");
  require(service.stats().rejected == 0 &&
              service.stats().droppedGeometryTasks == 0,
          "control growth rejects no lifecycle work");

  service.pauseForTesting();
  for (int round = 0; round < 12; ++round) {
    reportOwnedCell(service, 20, 0, {round & 15, -15, 1},
                    Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
    require(service.submitChunk(emptyChunkFixture(20, 0, -1, 1)) != 0,
            "refresh control follows geometry across segment rollover");
  }
  service.resumeForTesting();
  require(service.waitIdleForTesting(),
          "segmented geometry and refresh controls settle");
  service.drainPublished();
  auto refreshed = service.latestLayerChunk(LightLayer::Block, 20, 0);
  require(refreshed && refreshed->section(-1)->empty,
          "a later refresh consumes every preceding geometry record");
  require(service.stats().rejected == 0 &&
              service.stats().droppedGeometryTasks == 0,
          "ordered segmented input keeps invalid and dropped counts at zero");
}

void rawSubmissionAndGeometryMirror() {
  static_assert(sizeof(LightCellUpdate) == 16,
                "ordinary light input is four 32-bit words");
  static_assert(alignof(LightCellUpdate) == 16,
                "ordinary light input stays naturally aligned");

  LightWorkerOptions options;
  options.hasSkyLight = false;
  options.batchWindowMs = 0;
  options.startPausedForTesting = true;
  options.cellQueueCapacity = 8;
  LightService service(0, 1, options);
  require(service.submitChunk(rawEmptyChunkFixture(0, 0, 0, 1)) != 0,
          "raw tiny-ring fixture loads");
  service.resumeForTesting();
  require(service.waitIdleForTesting(), "raw tiny-ring fixture settles");
  service.drainPublished();
  const auto oldEpoch =
      service.latestLayerChunk(LightLayer::Block, 0, 0)->lifecycleEpoch;

  service.pauseForTesting();
  reportOwnedCell(service, 0, 0, {0, 1, 1}, Blocks::STONE.defaultState());
  reportOwnedCell(service, 0, 0, {1, 1, 1}, Blocks::STONE.defaultState());
  reportOwnedCell(service, 0, 0, {2, 1, 1},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(service.submitChunk(rawEmptyChunkFixture(0, 0, 0, 1)) != 0,
          "same-boundary authoritative refresh enters");
  require(service.unloadChunk(0, 0), "same-boundary unload enters");
  require(service.submitChunk(rawEmptyChunkFixture(0, 0, 0, 1)) != 0,
          "same-boundary reload enters");
  reportOwnedCell(service, 0, 0, {5, 1, 1},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  service.resumeForTesting();
  require(service.waitIdleForTesting(),
          "same-boundary controls and overflow records settle");
  service.drainPublished();
  const auto latest = service.latestLayerChunk(LightLayer::Block, 0, 0);
  require(latest && latest->lifecycleEpoch > oldEpoch,
          "same-boundary controls install the new lifecycle");
  const auto p0 = service.opticalPropertiesForTesting(0, 1, 1);
  const auto p1 = service.opticalPropertiesForTesting(1, 1, 1);
  const auto p2 = service.opticalPropertiesForTesting(2, 1, 1);
  const auto p5 = service.opticalPropertiesForTesting(5, 1, 1);
  require(p0 && p1 && p2 && p5 && p0->emission == 0 &&
              p1->emission == 0 && p2->emission == 0 &&
              p5->emission == 15,
          "pre-refresh ordinary/overflow input cannot replay after controls");

  LightService equivalent(0, 1);
  require(equivalent.submitChunk(rawEmptyChunkFixture(1, 0, 0, 1)) != 0,
          "raw equivalence fixture loads");
  require(equivalent.waitIdleForTesting(), "raw equivalence fixture settles");
  equivalent.drainPublished();
  reportOwnedCell(equivalent, 1, 0, {0, 1, 1},
                  Blocks::STONE.defaultState());
  require(equivalent.waitIdleForTesting(), "stone class is installed");
  equivalent.drainPublished();
  equivalent.resetMeasurementStats();
  reportOwnedCell(equivalent, 1, 0, {0, 1, 1},
                  Blocks::SMOOTH_STONE.defaultState());
  require(equivalent.waitIdleForTesting(),
          "same-class block replacement reaches the coordinator");
  require(equivalent.stats().processedBlockChanges == 0,
          "same optical class does not seed propagation");
  equivalent.drainPublished();
  reportOwnedCell(equivalent, 1, 0, {0, 1, 1},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(equivalent.waitIdleForTesting(),
          "different optical class reaches the coordinator");
  require(equivalent.stats().processedBlockChanges == 1,
          "different optical class seeds exactly one changed cell");
}

void ownedCellLifecycleRejectsReloadStaleWork() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  options.startPausedForTesting = true;
  options.cellQueueCapacity = 8;
  LightService service(-1, 1, options);
  auto first = emptyChunkFixture(2, 0, -1, 1);
  require(service.submitChunk(std::move(first)) != 0,
          "first owned lifecycle loads");
  service.resumeForTesting();
  const auto firstEpoch = settledChunk(service, 2, 0)->lifecycleEpoch;
  service.pauseForTesting();
  reportOwnedCell(service, 2, 0, {1, -15, 1},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(service.unloadChunk(2, 0), "owned lifecycle unloads");
  auto second = emptyChunkFixture(2, 0, -1, 1);
  require(service.submitChunk(std::move(second)) != 0,
          "same coordinates load a new owned lifecycle");
  service.resumeForTesting();
  require(service.waitIdleForTesting(), "reload and stale records settle");
  service.drainPublished();
  auto reloaded = service.latestLayerChunk(LightLayer::Block, 2, 0);
  const auto reloadedOpt =
      service.opticalPropertiesForTesting(2 * 16 + 1, -15, 1);
  require(reloaded && reloaded->lifecycleEpoch > firstEpoch && reloadedOpt &&
              reloadedOpt->emission == 0,
          "an old-lifetime cell cannot enter the reloaded chunk: epoch=" +
              std::to_string(reloaded ? reloaded->lifecycleEpoch : 0) +
              " emission=" +
              std::to_string(reloadedOpt ? reloadedOpt->emission : 255));
  require(service.stats().pendingChunks == 0,
          "ordered lifecycle consumes stale input without replay");
}

void authoritativeRefreshOutranksQueuedCells() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  options.cellQueueCapacity = 8;
  LightService service(-1, 1, options);
  auto initial = emptyChunkFixture(4, 0, -1, 1);
  require(service.submitChunk(std::move(initial)) != 0,
          "refresh fixture loads its first generation");
  (void)settledChunk(service, 4, 0);
  service.pauseForTesting();
  reportOwnedCell(service, 4, 0, {1, -15, 1},
                  Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  auto refreshed = emptyChunkFixture(4, 0, -1, 1);
  require(service.submitChunk(std::move(refreshed)) != 0,
          "same-generation authoritative refresh is accepted");
  service.resumeForTesting();
  require(service.waitIdleForTesting(),
          "refresh and its older queued cell settle");
  service.drainPublished();
  auto snapshot = service.latestLayerChunk(LightLayer::Block, 4, 0);
  const auto snapshotOpt =
      service.opticalPropertiesForTesting(4 * 16 + 1, -15, 1);
  require(snapshot && snapshot->section(-1)->empty && snapshotOpt &&
              snapshotOpt->emission == 0,
          "an older ring cell cannot resurrect after authoritative refresh");
}

void wideWorldInputsRemainOwned() {
  World world;
  world.loadChunk(0, 0);
  const auto noteStates = findBlockByName("minecraft:note_block")->states();
  require(noteStates.size() >= 300, "note block supplies a wide palette fixture");
  for (int n = 0; n < 300; ++n) {
    const int x = n & 15, z = (n >> 4) & 15, y = 64 + n / 256;
    world.rawSetBlock({x, y, z}, noteStates[static_cast<std::size_t>(n)]);
  }
  const int blockSection = (64 - world.minY()) / 16;
  require(world.snapshotChunk(0, 0).sections[blockSection].blocks.bits() == 16,
          "wide fixture reaches 16-bit block indices");
  const int lightSection = 64 >> 4;
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  world.enableLighting(options);
  auto *service = world.lightService();
  require(service->waitIdleForTesting(), "wide authoritative input completes");
  service->drainPublished();
  const auto before = service->latestLayerChunk(LightLayer::Block, 0, 0);
  const auto beforeOptical =
      service->opticalPropertiesForTesting(0, 64, 0);
  require(before && beforeOptical && beforeOptical->emission == 0,
          "wide source input is copied into the owned geometry mirror");

  service->pauseForTesting();
  require(world.setBlock({0, 64, 0},
                         Blocks::REDSTONE_LAMP.defaultState().with("lit", "true")),
          "wide section accepts an owned emission update");
  require(world.setBlock({0, 64, 0}, Blocks::REDSTONE_LAMP.defaultState()),
          "wide section accepts an owned clear update");
  require(world.setBlock({0, 64, 0},
                         Blocks::REDSTONE_LAMP.defaultState().with("lit", "true")),
          "wide section accepts the latest owned update");
  require(service->processChunkBatchForTesting(0, 0),
          "wide section processes one owned batch");
  service->drainPublished();
  const auto after = service->latestLayerChunk(LightLayer::Block, 0, 0);
  const auto afterOptical =
      service->opticalPropertiesForTesting(0, 64, 0);
  require(after && afterOptical && afterOptical->emission == 15,
          "same-cell updates keep the last owned optical value");
  require(beforeOptical->emission == 0,
          "the captured pre-update optical result remains immutable");

  service->pauseForTesting();
  require(world.setBlock({0, 64, 0}, Blocks::STONE.defaultState()),
          "pre-reload owned write is queued");
  world.unloadChunk(0, 0);
  world.loadChunk(0, 0);
  service->resumeForTesting();
  require(service->waitIdleForTesting(), "same-address reload settles owned input");
  service->drainPublished();
  const auto reloaded = service->latestLayerChunk(LightLayer::Block, 0, 0);
  const auto reloadedOptical =
      service->opticalPropertiesForTesting(0, 64, 0);
  require(reloaded && reloaded->lifecycleEpoch > after->lifecycleEpoch &&
              reloadedOptical && reloadedOptical->emission == 0,
          "pre-unload cell records cannot resurrect light after reload");
  world.disableLighting();
}

std::shared_ptr<const LightChunkSnapshot>
settledChunk(LightService &service, int chunkX, int chunkZ) {
  require(service.waitIdleForTesting(), "light worker reaches a complete batch");
  service.drainPublished();
  auto block = service.latestLayerChunk(LightLayer::Block, chunkX, chunkZ);
  auto sky = service.latestLayerChunk(LightLayer::Sky, chunkX, chunkZ);
  require(block != nullptr, "settled block chunk is published");
  if (!sky)
    return block;
  // Test-only inspection facade. Production stores and publishes the two
  // layer views separately; this creates no production combined view.
  auto merged = std::make_shared<LightChunkSnapshot>(*block);
  merged->skyLightComplete = sky->skyLightComplete;
  merged->propagationComplete =
      block->propagationComplete && sky->propagationComplete;
  merged->protocolReady = block->protocolReady && sky->protocolReady;
  const std::size_t skyIndex = static_cast<std::size_t>(LightLayer::Sky);
  for (std::size_t i = 0; i < merged->sections.size(); ++i) {
    const LightSectionSnapshot *source =
        i < sky->sections.size() ? sky->sections[i].get() : nullptr;
    if (!source)
      continue;
    auto section = std::make_shared<LightSectionSnapshot>(*merged->sections[i]);
    section->layers[skyIndex] = source->layers[skyIndex];
    merged->sections[i] = std::move(section);
  }
  return merged;
}

void blockLightPropagation() {
  const auto air = airState();
  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  const auto lampOff = Blocks::REDSTONE_LAMP.defaultState();
  LightService service(0, 1);
  require(service.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "block-light fixture loads");
  auto initial = settledChunk(service, 0, 0);
  require(initial->blockLightComplete && initial->skyLightComplete &&
              initial->propagationComplete && initial->protocolReady &&
              blockLightAt(initial, 8, 8, 8) == 0,
          "empty chunk completes both propagated light layers");

  require(reportBlock(service, 0, 0, {7, 8, 8}, air, lamp),
          "source placement enters worker");
  auto lit = settledChunk(service, 0, 0);
  const std::string lit_values =
      std::to_string(blockLightAt(lit, 7, 8, 8)) + "/" +
      std::to_string(blockLightAt(lit, 8, 8, 8)) + "/" +
      std::to_string(blockLightAt(lit, 9, 8, 8)) + "/" +
      std::to_string(blockLightAt(lit, 7, 9, 8));
  require(blockLightAt(lit, 7, 8, 8) == 15 &&
              blockLightAt(lit, 8, 8, 8) == 14 &&
              blockLightAt(lit, 9, 8, 8) == 13 &&
              blockLightAt(lit, 7, 9, 8) == 14,
          "single source propagates with one-level falloff: " + lit_values);
  require(service.stats().lightQueueEntries > 0,
          "benchmark-visible counter records propagated queue entries");

  require(reportBlock(service, 0, 0, {8, 8, 8}, air,
                      Blocks::WATER.defaultState()),
          "dampening-one host enters worker");
  auto water = settledChunk(service, 0, 0);
  require(blockLightAt(water, 8, 8, 8) == 14 &&
              blockLightAt(water, 9, 8, 8) == 13,
          "max(1,dampening) is applied to water");
  require(reportBlock(service, 0, 0, {8, 8, 8},
                      Blocks::WATER.defaultState(),
                      Blocks::STONE.defaultState()),
          "opaque state change enters worker");
  auto opaque = settledChunk(service, 0, 0);
  const std::string opaque_values =
      std::to_string(blockLightAt(opaque, 7, 8, 8)) + "/" +
      std::to_string(blockLightAt(opaque, 8, 8, 8)) + "/" +
      std::to_string(blockLightAt(opaque, 9, 8, 8));
  require(blockLightAt(opaque, 8, 8, 8) == 0 &&
              blockLightAt(opaque, 9, 8, 8) < 13,
          "opaque neighbor blocks the face and downstream light: " +
              opaque_values);
  require(reportBlock(service, 0, 0, {8, 8, 8},
                      Blocks::STONE.defaultState(), air),
          "opening the cell enters worker");
  auto reopened = settledChunk(service, 0, 0);
  require(blockLightAt(reopened, 8, 8, 8) == 14 &&
              blockLightAt(reopened, 9, 8, 8) == 13,
          "opening a cell restores downstream light");

  require(reportBlock(service, 0, 0, {7, 8, 8}, lamp, lampOff),
          "source state removal enters worker");
  auto removed = settledChunk(service, 0, 0);
  require(blockLightAt(removed, 7, 8, 8) == 0,
          "unlit lamp drops its emitted light");

  require(reportBlock(service, 0, 0, {2, 8, 8}, air, lamp) &&
              reportBlock(service, 0, 0, {8, 8, 8}, air, lamp),
          "overlapping sources enter one pending batch");
  auto overlap = settledChunk(service, 0, 0);
  require(blockLightAt(overlap, 5, 8, 8) == 12,
          "overlapping light takes maximum instead of summing: " +
              std::to_string(blockLightAt(overlap, 5, 8, 8)));

  require(reportBlock(service, 0, 0, {2, 8, 8}, lamp, air) &&
              reportBlock(service, 0, 0, {8, 8, 8}, lamp, air),
          "remaining sources remove cleanly");
  auto empty = settledChunk(service, 0, 0);
  require(blockLightAt(empty, 5, 8, 8) == 0,
          "decrease propagation clears the decayed region");
}

void skyLightPropagation() {
  const auto air = airState();
  const auto stone = Blocks::STONE.defaultState();
  LightService service(0, 1);
  require(service.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "sky-light fixture loads an open chunk");
  auto open = settledChunk(service, 0, 0);
  require(open->blockLightComplete && open->skyLightComplete &&
              open->propagationComplete && open->protocolReady,
          "open sky completes both propagated layers and becomes protocol ready");
  require(skyLightAt(open, 0, 0, 0) == 15 &&
              skyLightAt(open, 8, 8, 8) == 15 &&
              skyLightAt(open, 15, 15, 15) == 15 &&
              skyLightAt(open, 4, -1, 4) == 15 &&
              skyLightAt(open, 4, 16, 4) == 15,
          "an all-air chunk inherits full sky into both padding directions");

  require(service.submitChunk(emptyChunkFixture(1, 0, 0, 1)) != 0,
          "east open chunk loads for cross-boundary sky");
  (void)settledChunk(service, 0, 0);

  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      require(reportBlock(service, 0, 0, {x, 8, z}, air, stone),
              "roof change enters the worker");
  auto roofed = settledChunk(service, 0, 0);
  const std::string skyRoof =
      std::to_string(skyLightAt(roofed, 8, 8, 8)) + "/" +
      std::to_string(skyLightAt(roofed, 8, 7, 8)) + "/" +
      std::to_string(skyLightAt(roofed, 8, 9, 8)) + "/" +
      std::to_string(skyLightAt(roofed, 15, 7, 8)) + "/" +
      std::to_string(skyLightAt(roofed, 8, -1, 8)) + "/" +
      std::to_string(skyLightAt(roofed, 8, 16, 8));
  require(skyLightAt(roofed, 8, 8, 8) == 0 &&
              skyLightAt(roofed, 8, 7, 8) == 7 &&
              skyLightAt(roofed, 8, 9, 8) == 15 &&
              skyLightAt(roofed, 15, 7, 8) == 14 &&
              skyLightAt(roofed, 8, -1, 8) == 7 &&
              skyLightAt(roofed, 8, 16, 8) == 15,
          "roof blocks direct sky and side light attenuates across the chunk edge: " +
              skyRoof);

  require(reportBlock(service, 0, 0, {8, 8, 8}, stone, air),
          "opening the roof enters the worker");
  auto opened = settledChunk(service, 0, 0);
  require(skyLightAt(opened, 8, 8, 8) == 15 &&
              skyLightAt(opened, 8, 7, 8) == 15 &&
              skyLightAt(opened, 8, -1, 8) == 15,
          "removing roof restores full sky down the source column");
  require(reportBlock(service, 0, 0, {8, 8, 8}, air, stone),
          "closing the roof again enters the worker");
  auto reclosed = settledChunk(service, 0, 0);
  require(skyLightAt(reclosed, 8, 7, 8) == 7 &&
              skyLightAt(reclosed, 8, -1, 8) == 7,
          "closing roof keeps side attenuation through the inherited bottom plane");

  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  require(reportBlock(service, 0, 0, {4, 7, 4}, air, lamp),
          "block source enters a shadowed sky column");
  auto independent = settledChunk(service, 0, 0);
  require(blockLightAt(independent, 4, 7, 4) == 15 &&
              blockLightAt(independent, 5, 7, 4) == 14 &&
              skyLightAt(independent, 8, 7, 8) == 7,
          "sky and block layers propagate independently");

  LightService disabled(0, 1,
                        LightWorkerOptions{1000, 4096, false, false});
  require(disabled.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "no-sky fixture loads");
  auto withoutSky = settledChunk(disabled, 0, 0);
  require(withoutSky->skyLightComplete && withoutSky->propagationComplete &&
              skyLightAt(withoutSky, 8, 8, 8) == 0 &&
              skyLightAt(withoutSky, 8, 16, 8) == 0,
          "a dimension without sky never receives implicit full light");

  LightService negative(-1, 1);
  require(negative.submitChunk(emptyChunkFixture(0, 0, -1, 1)) != 0,
          "negative-height sky fixture loads");
  auto negativeOpen = settledChunk(negative, 0, 0);
  require(skyLightAt(negativeOpen, 3, -16, 3) == 15 &&
              skyLightAt(negativeOpen, 3, -17, 3) == 15 &&
              skyLightAt(negativeOpen, 3, 0, 3) == 15,
          "open negative-height column inherits full sky through padding");
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      require(reportBlock(negative, 0, 0, {x, -16, z}, air, stone),
              "negative-height roof writes enter worker");
  auto negativeRoof = settledChunk(negative, 0, 0);
  require(skyLightAt(negativeRoof, 3, -16, 3) == 0 &&
              skyLightAt(negativeRoof, 3, -17, 3) == 0 &&
              skyLightAt(negativeRoof, 3, -15, 3) == 15,
          "negative-y roof blocks block and bottom-padding sky");
  require(!negativeRoof->section(-2)->layers[static_cast<std::size_t>(
               LightLayer::Sky)]
               .isMissing() &&
              skyLightAt(negativeRoof, 3, -17, 3) == 0,
          "nonempty bottom section may allocate a stored lower-padding plane");

  LightService loadOrder(0, 1);
  require(loadOrder.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "shadowed east chunk loads first");
  (void)settledChunk(loadOrder, 0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      require(reportBlock(loadOrder, 0, 0, {x, 8, z}, air, stone),
              "east chunk roof enters worker");
  auto beforeWest = settledChunk(loadOrder, 0, 0);
  require(skyLightAt(beforeWest, 0, 7, 8) == 0,
          "unloaded west neighbor remains a sky-light barrier");
  require(loadOrder.submitChunk(emptyChunkFixture(-1, 0, 0, 1)) != 0,
          "west open chunk loads later");
  auto afterWest = settledChunk(loadOrder, 0, 0);
  require(skyLightAt(afterWest, 0, 7, 8) == 14,
          "later west load admits attenuated sky across the boundary");

  LightService refresh(0, 1);
  require(refresh.submitChunk(skyRoofChunk(-1, 0)) != 0 &&
              refresh.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "same-epoch sky refresh loader accepts adjacent roof/open chunks");
  auto roofedWest = settledChunk(refresh, -1, 0);
  auto initialEast = refresh.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(skyLightAt(roofedWest, -1, 7, 8) == 14,
          "open east chunk lights the roofed west boundary before refresh");
  const auto westEpoch = roofedWest->lifecycleEpoch;
  const auto eastEpoch = initialEast->lifecycleEpoch;
  require(refresh.submitChunk(skyRoofChunk(0, 0)) != 0,
          "same-epoch authoritative east snapshot adds a roof");
  auto refreshedEast = settledChunk(refresh, 0, 0);
  refresh.drainPublished();
  auto refreshedWest = refresh.latestLayerChunk(LightLayer::Sky, -1, 0);
  require(refreshedEast->lifecycleEpoch == eastEpoch && refreshedWest &&
              refreshedWest->lifecycleEpoch == westEpoch,
          "authoritative sky refresh keeps each chunk's loading epoch");
  require(skyLightAt(refreshedWest, -1, 7, 8) == 0,
          "same-epoch roof refresh removes stale cross-boundary sky light");
  require(refresh.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "same-epoch authoritative east snapshot restores open sky");
  (void)settledChunk(refresh, 0, 0);
  refresh.drainPublished();
  auto reopenedWest = refresh.latestLayerChunk(LightLayer::Sky, -1, 0);
  require(skyLightAt(reopenedWest, -1, 7, 8) == 14,
          "same-epoch open refresh relights the neighboring roofed boundary");

  LightService topWater(0, 1);
  auto waterChunk = makeFixtureChunk(0, 0, 0, 1);
  setUniformSection(*waterChunk, 0, Blocks::WATER.defaultState());
  require(topWater.submitChunk(inputFor(waterChunk)) != 0,
          "top water column loads");
  auto topWaterSnapshot = settledChunk(topWater, 0, 0);
  require(skyLightAt(topWaterSnapshot, 8, 15, 8) == 14 &&
              skyLightAt(topWaterSnapshot, 8, 14, 8) == 13 &&
              skyLightAt(topWaterSnapshot, 8, 16, 8) == 15,
          "top padding seeds attenuated sky through a dampening-one water layer");

  LightService storage(0, 1);
  require(storage.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "storage-eligibility fixture loads");
  (void)settledChunk(storage, 0, 0);
  require(reportBlock(storage, 0, 0, {8, 8, 8}, air, stone),
          "sole anchor block enters worker");
  auto anchored = settledChunk(storage, 0, 0);
  require(skyLightAt(anchored, 8, 8, 8) == 0 &&
              skyLightAt(anchored, 8, 20, 8) == 15 &&
              !anchored->section(0)->layers[static_cast<std::size_t>(
                   LightLayer::Sky)]
                   .isMissing() &&
              !anchored->section(1)->layers[static_cast<std::size_t>(
                   LightLayer::Sky)]
                   .isMissing(),
          "nonempty section allocates its sky layer and neighboring full plane");
  require(reportBlock(storage, 0, 0, {8, 8, 8}, stone, air),
          "removing the sole anchor enters worker with final empty status");
  auto released = settledChunk(storage, 0, 0);
  require(skyLightAt(released, 8, 8, 8) == 15 &&
              skyLightAt(released, 8, 20, 8) == 15 &&
              released->section(0)->layers[static_cast<std::size_t>(
                  LightLayer::Sky)]
                  .isMissing() &&
              released->section(1)->layers[static_cast<std::size_t>(
                  LightLayer::Sky)]
                  .isMissing(),
          "removing the final block drops raw layers and restores inherited full sky: " +
              std::to_string(skyLightAt(released, 8, 8, 8)) + "," +
              std::to_string(released->section(0)
                                 ->layers[static_cast<std::size_t>(
                                     LightLayer::Sky)]
                                 .isMissing()) + "," +
              std::to_string(released->section(1)
                                 ->layers[static_cast<std::size_t>(
                                     LightLayer::Sky)]
                                 .isMissing()));

  LightService edge(0, 12);
  require(edge.submitChunk(emptyChunkFixture(0, 0, 0, 12)) != 0 &&
              edge.submitChunk(emptyChunkFixture(1, 0, 0, 12)) != 0 &&
              edge.submitChunk(emptyChunkFixture(2, 0, 0, 12)) != 0,
          "cross-empty-section sky fixture loads A/B/C");
  (void)settledChunk(edge, 0, 0);
  for (int chunk = 0; chunk < 2; ++chunk)
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        if (!(chunk == 0 && x == 14 && z == 8))
          require(reportBlock(edge, chunk, 0, {chunk * 16 + x, 180, z},
                              air, stone),
                  "cross-empty-section roof enters worker");
  require(reportBlock(edge, 2, 0, {40, 130, 8}, air, stone),
          "third-chunk storage anchor enters worker");
  auto edgeOpen = settledChunk(edge, 0, 0);
  edge.drainPublished();
  auto edgeTarget = edge.latestLayerChunk(LightLayer::Sky, 1, 0);
  require(edgeOpen->section(9)->layers[static_cast<std::size_t>(
              LightLayer::Sky)]
              .isMissing() &&
              !edgeTarget->section(9)->layers[static_cast<std::size_t>(
                   LightLayer::Sky)]
                   .isMissing(),
          "source edge section is missing while target section is stored");
  const std::string edgeValues =
      std::to_string(skyLightAt(edgeOpen, 15, 160, 8)) + "/" +
      std::to_string(skyLightAt(edgeTarget, 16, 160, 8)) + "/" +
      std::to_string(skyLightAt(edgeTarget, 16, 159, 8)) + "/" +
      std::to_string(skyLightAt(edgeTarget, 16, 145, 8));
  require(skyLightAt(edgeOpen, 15, 160, 8) == 14 &&
              skyLightAt(edgeTarget, 16, 160, 8) == 13 &&
              skyLightAt(edgeTarget, 16, 159, 8) == 13 &&
              skyLightAt(edgeTarget, 16, 145, 8) == 13,
          "sky copies the horizontal edge level across a missing lower section: " +
              edgeValues);
  require(reportBlock(edge, 0, 0, {14, 180, 8}, air, stone),
          "cover the only upper opening");
  auto edgeClosed = settledChunk(edge, 0, 0);
  edge.drainPublished();
  auto edgeClosedTarget = edge.latestLayerChunk(LightLayer::Sky, 1, 0);
  require(skyLightAt(edgeClosedTarget, 16, 159, 8) == 0 &&
              skyLightAt(edgeClosedTarget, 16, 145, 8) == 0,
          "closing the opening clears the compensated lower-section column");

}

bool rawSkyMissing(
    const std::shared_ptr<const LightChunkSnapshot> &snapshot,
    int sectionY) {
  const LightSectionSnapshot *section = snapshot->section(sectionY);
  return section &&
         section->layers[static_cast<std::size_t>(LightLayer::Sky)]
             .isMissing();
}

void skyLayerIndexAndMissingInheritance() {
  const auto air = airState();
  const auto stone = Blocks::STONE.defaultState();

  LightService layered(0, 16);
  require(layered.submitChunk(emptyChunkFixture(0, 0, 0, 16)) != 0,
          "missing-layer fixture loads an open chunk");
  const auto open = settledChunk(layered, 0, 0);
  for (int sectionY = 0; sectionY < 16; ++sectionY)
    require(rawSkyMissing(open, sectionY) &&
                skyLightAt(open, 8, sectionY * 16 + 8, 8) == 15,
            "an open section stays raw-missing and inherits full sky");

  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      require(reportBlock(layered, 0, 0, {x, 248, z}, air, stone),
              "top-section roof enters the worker");
  const auto roofed = settledChunk(layered, 0, 0);
  require(!rawSkyMissing(roofed, 14) && !rawSkyMissing(roofed, 15),
          "the anchor stores its section and the section below");
  for (int sectionY = 0; sectionY < 14; ++sectionY) {
    const int missingLayers = 14 - sectionY;
    require(rawSkyMissing(roofed, sectionY),
            "section below a stored plane remains raw-missing");
    const int inherited = skyLightAt(roofed, 8, sectionY * 16 + 8, 8);
    require(inherited == 0,
            "missing layers 1..14 inherit the nearest stored bottom: " +
                std::to_string(missingLayers) + " value=" +
                std::to_string(inherited));
  }

  layered.pauseForTesting();
  require(reportBlock(layered, 0, 0, {8, 248, 8}, stone, air),
          "same-batch top-layer removal is accepted");
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      require(reportBlock(layered, 0, 0, {x, 224, z}, air, stone),
              "same-batch bottom-plane insertion is accepted");
  layered.resumeForTesting();
  const auto bottomChanged = settledChunk(layered, 0, 0);
  require(rawSkyMissing(bottomChanged, 0) &&
              skyLightAt(bottomChanged, 8, 8, 8) == 0,
          "a missing section reads the current edited bottom plane");

  layered.pauseForTesting();
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      require(reportBlock(layered, 0, 0, {x, 224, z}, stone, air),
              "same-batch bottom-plane removal is accepted");
  layered.resumeForTesting();
  const auto reopened = settledChunk(layered, 0, 0);
  const int reopenedValue = skyLightAt(reopened, 8, 8, 8);
  require(rawSkyMissing(reopened, 0) && reopenedValue == 15,
          "removing the edited bottom restores higher-section inheritance: " +
              std::to_string(reopenedValue) + " missing=" +
              std::to_string(rawSkyMissing(reopened, 0)));

  // Partial roof in section 15 produces mixed inherited columns when section 0
  // activates, exercising fillInheritedMixed packed nibble initialization.
  LightService mixed(0, 16);
  require(mixed.submitChunk(emptyChunkFixture(0, 0, 0, 16)) != 0,
          "mixed-inheritance fixture loads");
  (void)settledChunk(mixed, 0, 0);
  mixed.pauseForTesting();
  for (int x = 0; x < 8; ++x)
    for (int z = 0; z < 16; ++z)
      require(reportBlock(mixed, 0, 0, {x, 248, z}, air, stone),
              "partial-roof column enters the worker");
  mixed.resumeForTesting();
  (void)settledChunk(mixed, 0, 0);
  require(reportBlock(mixed, 0, 0, {12, 8, 8}, air, stone),
          "lower activation below partial roof enters the worker");
  const auto mixedInherited = settledChunk(mixed, 0, 0);
  require(!rawSkyMissing(mixedInherited, 0) &&
              skyLightAt(mixedInherited, 1, 8, 8) == 8 &&
              skyLightAt(mixedInherited, 14, 8, 8) == 15,
          "partial roof inheritance initializes mixed columns accurately");

  LightService single(0, 16);
  require(single.submitChunk(emptyChunkFixture(0, 0, 0, 16)) != 0,
          "single-anchor fixture loads");
  (void)settledChunk(single, 0, 0);
  require(reportBlock(single, 0, 0, {8, 248, 8}, air, stone),
          "single-anchor top plane enters the worker");
  (void)settledChunk(single, 0, 0);
  require(reportBlock(single, 0, 0, {8, 248, 8}, stone, air),
          "removing the final anchor drops the working layers");
  const auto releasedLayers = settledChunk(single, 0, 0);
  require(rawSkyMissing(releasedLayers, 14) &&
              rawSkyMissing(releasedLayers, 15) &&
              skyLightAt(releasedLayers, 8, 0, 8) == 15,
          "deleting the stored plane restores inherited full sky");

  LightService cross(0, 16);
  require(cross.submitChunk(emptyChunkFixture(0, 0, 0, 16)) != 0 &&
              cross.submitChunk(emptyChunkFixture(1, 0, 0, 16)) != 0 &&
              cross.submitChunk(emptyChunkFixture(2, 0, 0, 16)) != 0,
          "cross-chunk missing-layer fixture loads");
  (void)settledChunk(cross, 0, 0);
  for (int chunk = 0; chunk < 2; ++chunk)
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        if (!(chunk == 0 && x == 14 && z == 8))
          require(reportBlock(cross, chunk, 0,
                              {chunk * 16 + x, 180, z}, air, stone),
                  "cross-chunk roof enters the worker");
  require(reportBlock(cross, 2, 0, {40, 130, 8}, air, stone),
          "cross-chunk storage anchor enters the worker");
  const auto crossOpen = settledChunk(cross, 0, 0);
  cross.drainPublished();
  const auto crossTarget = cross.latestLayerChunk(LightLayer::Sky, 1, 0);
  require(crossOpen && crossTarget && rawSkyMissing(crossOpen, 9),
          "the open source section remains raw-missing");
  require(skyLightAt(crossTarget, 16, 160, 8) == 13 &&
              skyLightAt(crossTarget, 16, 159, 8) == 13 &&
              skyLightAt(crossTarget, 16, 145, 8) == 13,
          "cross-chunk opening fills missing lower sections");
  require(reportBlock(cross, 0, 0, {14, 180, 8}, air, stone),
          "closing the cross-chunk opening enters the worker");
  (void)settledChunk(cross, 0, 0);
  cross.drainPublished();
  const auto crossClosed = cross.latestLayerChunk(LightLayer::Sky, 1, 0);
  require(skyLightAt(crossClosed, 16, 159, 8) == 0 &&
              skyLightAt(crossClosed, 16, 145, 8) == 0,
          "closing the cross-chunk opening withdraws inherited sky");
}

std::string lightLayerSignature(
    const std::shared_ptr<const LightChunkSnapshot> &snapshot) {
  if (!snapshot)
    return "<missing>";
  std::ostringstream out;
  out << snapshot->chunkX << ',' << snapshot->chunkZ << ','
      << snapshot->minBlockSectionY << ',' << snapshot->blockSectionCount
      << ',' << snapshot->skyLightEnabled << ';';
  for (const auto &section : snapshot->sections) {
    out << section->sectionY << ':' << section->empty << ':';
    for (LightLayer layer : {LightLayer::Block, LightLayer::Sky}) {
      const auto &data = section->layers[static_cast<std::size_t>(layer)];
      out << static_cast<int>(data.storage()) << ','
          << static_cast<int>(data.uniformValue()) << ','
          << data.packedByteCount() << ',';
      for (std::size_t i = 0; i < data.packedByteCount(); ++i)
        out << static_cast<int>(data.packedByte(i)) << '.';
      out << ';';
    }
  }
  return out.str();
}

int referenceSkyColumnSource(
    const LightService &service, const LightChunkSnapshot &snapshot,
    int localX, int localZ) {
  const int minY = snapshot.minBlockSectionY * 16;
  const int maxY =
      (snapshot.minBlockSectionY + snapshot.blockSectionCount) * 16;
  BlockLightProperties top = lightPropertiesOf(airState());
  for (int y = maxY - 1; y >= minY; --y) {
    const auto optical = service.opticalPropertiesForTesting(
        snapshot.chunkX * 16 + localX, y, snapshot.chunkZ * 16 + localZ);
    if (!optical)
      return y + 1;
    const auto &bottom = *optical;
    if (bottom.supported && bottom.dampening != 0)
      return y + 1;
    if (lightFaceShapesOcclude(top, bottom, LightDirection::Down))
      return y + 1;
    top = bottom;
  }
  return minY - 1;
}

void verifyIncrementalSkySources(LightService &service, const char *stage) {
  require(service.waitIdleForTesting(),
          std::string("incremental sky source fixture settles: ") + stage);
  service.drainPublished();
  for (int chunkX = 0; chunkX < 2; ++chunkX) {
    const auto snapshot = service.latestLayerChunk(LightLayer::Sky, chunkX, 0);
    const auto sources = service.skyColumnSourcesForTesting(chunkX, 0);
    require(snapshot && sources,
            std::string("sky source cache is available: ") + stage);
    for (int z = 0; z < 16; ++z)
      for (int x = 0; x < 16; ++x) {
        const int actual =
            (*sources)[static_cast<std::size_t>(x + z * 16)];
        const int expected = referenceSkyColumnSource(service, *snapshot, x, z);
        require(actual == expected,
                std::string("incremental sky source matches full column: ") +
                    stage + " chunk=" + std::to_string(chunkX) +
                    " x=" + std::to_string(x) +
                    " z=" + std::to_string(z) +
                    " got=" + std::to_string(actual) +
                    " expected=" + std::to_string(expected));
      }
  }
}

void incrementalSkyColumnSources() {
  const auto air = airState();
  const auto stone = Blocks::STONE.defaultState();
  const auto extendedPistonUp = Blocks::PISTON.defaultState()
                                    .with("facing", "up")
                                    .with("extended", "true");
  LightWorkerOptions options;
  LightService service(0, 2, options);
  require(service.submitChunk(emptyChunkFixture(0, 0, 0, 2)) != 0 &&
              service.submitChunk(emptyChunkFixture(1, 0, 0, 2)) != 0,
          "incremental sky source fixture loads");
  verifyIncrementalSkySources(service, "initial");

  service.pauseForTesting();
  require(reportBlock(service, 0, 0, {8, 20, 8}, air, stone) &&
              reportBlock(service, 0, 0, {8, 10, 8}, air, stone) &&
              reportBlock(service, 0, 0, {8, 10, 8}, stone, air) &&
              reportBlock(service, 0, 0, {9, 18, 8}, air, stone),
          "same-column and multi-column changes enter one batch");
  service.resumeForTesting();
  verifyIncrementalSkySources(service, "same-column coalescing");
  const auto first = service.skyColumnSourcesForTesting(0, 0);
  require(first && (*first)[8 + 8 * 16] == 21 &&
              (*first)[9 + 8 * 16] == 19,
          "final batch geometry determines each column height");

  require(reportBlock(service, 0, 0, {8, 12, 8}, air, stone),
          "non-highest blocker enters");
  verifyIncrementalSkySources(service, "non-highest add");

  require(reportBlock(service, 0, 0, {8, 16, 8}, air, stone) &&
              reportBlock(service, 0, 0, {8, 15, 8}, air, stone),
          "cross-section upper and lower candidates enter");
  verifyIncrementalSkySources(service, "cross-section candidates");
  require(reportBlock(service, 0, 0, {8, 20, 8}, stone, air),
          "current highest blocker is removed");
  verifyIncrementalSkySources(service, "highest edge fallback");
  auto sources = service.skyColumnSourcesForTesting(0, 0);
  require(sources && (*sources)[8 + 8 * 16] == 17,
          "fallback reaches the next stored edge across a section boundary");

  require(reportBlock(service, 0, 0, {8, 16, 8}, stone, air),
          "upper cross-section blocker is removed");
  verifyIncrementalSkySources(service, "upper face fallback");
  sources = service.skyColumnSourcesForTesting(0, 0);
  require(sources && (*sources)[8 + 8 * 16] == 16,
          "y-1 edge remains the lowest source after upper removal");

  require(reportBlock(service, 0, 0, {8, 15, 8}, stone, air) &&
              reportBlock(service, 0, 0, {8, 12, 8}, stone, air),
          "remaining blockers are removed");
  verifyIncrementalSkySources(service, "empty column restoration");
  sources = service.skyColumnSourcesForTesting(0, 0);
  require(sources && (*sources)[8 + 8 * 16] == -1,
          "unobstructed column restores the no-blocker sentinel");

  require(service.submitChunk(emptyChunkFixture(0, 0, 0, 2)) != 0,
          "same-epoch full refresh enters");
  verifyIncrementalSkySources(service, "same-epoch refresh");

  require(service.unloadChunk(1, 0), "source fixture unloads");
  require(service.waitIdleForTesting(), "source fixture unload settles");
  require(!service.skyColumnSourcesForTesting(1, 0),
          "unload removes the column-source cache");
  require(service.submitChunk(emptyChunkFixture(1, 0, 0, 2)) != 0,
          "source fixture reloads");
  verifyIncrementalSkySources(service, "unload and reload");

  require(reportBlock(service, 0, 0, {2, 31, 8}, air, stone) &&
              reportBlock(service, 0, 0, {3, 0, 8}, air, stone),
          "top and bottom edges enter");
  verifyIncrementalSkySources(service, "top and bottom");

  require(reportBlock(service, 0, 0, {8, 20, 8}, air, stone),
          "multi-change fallback setup enters");
  service.pauseForTesting();
  require(reportBlock(service, 0, 0, {8, 19, 8}, air, stone) &&
              reportBlock(service, 0, 0, {8, 20, 8}, stone, air),
          "same-column lower insert and highest removal share one batch");
  service.resumeForTesting();
  verifyIncrementalSkySources(service, "same-batch lower insert");
  sources = service.skyColumnSourcesForTesting(0, 0);
  require(sources && (*sources)[8 + 8 * 16] == 20,
          "highest-edge fallback includes a lower cell changed in the same batch");
  require(reportBlock(service, 0, 0, {8, 19, 8}, stone, air),
          "same-batch fallback blocker is removed");
  verifyIncrementalSkySources(service, "same-batch fallback cleanup");

  require(reportBlock(service, 0, 0, {7, 16, 8}, air, extendedPistonUp) &&
              reportBlock(service, 0, 0, {7, 15, 8}, air, extendedPistonUp),
          "extended pistons facing up enter one batch");
  verifyIncrementalSkySources(service, "piston stack");
  sources = service.skyColumnSourcesForTesting(0, 0);
  require(sources && (*sources)[7 + 8 * 16] == 16,
          "piston stack starts at its upper DOWN face");
  require(reportBlock(service, 0, 0, {7, 16, 8}, extendedPistonUp, air),
          "upper facing-up piston is removed");
  verifyIncrementalSkySources(service, "piston upper removal");
  sources = service.skyColumnSourcesForTesting(0, 0);
  require(sources && (*sources)[7 + 8 * 16] == 15,
          "fallback does not count the lower cell against itself");
  require(reportBlock(service, 0, 0, {7, 15, 8}, extendedPistonUp, air),
          "remaining facing-up piston is removed");
  verifyIncrementalSkySources(service, "piston cleanup");

  LightService negative(-1, 2, options);
  require(negative.submitChunk(emptyChunkFixture(0, 0, -1, 2)) != 0,
          "negative source fixture loads");
  require(negative.waitIdleForTesting(), "negative source fixture settles");
  negative.drainPublished();
  require(reportBlock(negative, 0, 0, {3, -8, 3}, air, stone),
          "negative-y blocker enters");
  require(negative.waitIdleForTesting(), "negative-y source update settles");
  negative.drainPublished();
  const auto negativeSources = negative.skyColumnSourcesForTesting(0, 0);
  const auto negativeSnapshot =
      negative.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(negativeSources && negativeSnapshot &&
              (*negativeSources)[3 + 3 * 16] ==
                  referenceSkyColumnSource(negative, *negativeSnapshot, 3, 3) &&
              (*negativeSources)[3 + 3 * 16] == -7,
          "negative-y source matches the full column reference");
}

void splitLightWorkerParityAndIsolation() {
  const auto air = airState();
  const auto stone = Blocks::STONE.defaultState();
  const auto lamp =
      Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");

  LightWorkerOptions singleOptions;
  LightWorkerOptions doubleOptions;
  LightService single(0, 12, singleOptions);
  LightService doubled(0, 12, doubleOptions);

  auto sync = [&](const char *stage) {
    require(single.waitIdleForTesting() && doubled.waitIdleForTesting(),
            std::string("split workers did not settle: ") + stage);
    single.drainPublished();
    doubled.drainPublished();
    for (int chunkX = 0; chunkX < 3; ++chunkX) {
      const auto leftBlock =
          single.latestLayerChunk(LightLayer::Block, chunkX, 0);
      const auto leftSky =
          single.latestLayerChunk(LightLayer::Sky, chunkX, 0);
      const auto rightBlock =
          doubled.latestLayerChunk(LightLayer::Block, chunkX, 0);
      const auto rightSky =
          doubled.latestLayerChunk(LightLayer::Sky, chunkX, 0);
      require(lightLayerSignature(leftBlock) ==
                  lightLayerSignature(rightBlock) &&
                  lightLayerSignature(leftSky) ==
                      lightLayerSignature(rightSky),
              std::string("single/two worker light mismatch: ") + stage +
                  " chunk=" + std::to_string(chunkX));
      if (!rightBlock)
        continue;
      require(rightBlock->layer == LightLayer::Block &&
                  rightSky && rightSky->layer == LightLayer::Sky &&
                  rightBlock->lifecycleEpoch == rightSky->lifecycleEpoch &&
                  rightBlock->revision != 0 && rightSky->revision != 0,
              "main stores two independently revised layer views");
      for (const auto &section : rightBlock->sections)
        require(section->layers[static_cast<std::size_t>(LightLayer::Sky)]
                    .isMissing(),
                "block view never retains a combined sky cell layer");
      for (const auto &section : rightSky->sections)
        require(section->layers[static_cast<std::size_t>(LightLayer::Block)]
                    .isMissing(),
                "sky view never retains a combined block cell layer");
    }
  };
  auto submitBoth = [&](int chunkX, int minSectionY, int sectionCount) {
    auto left = rawEmptyChunkFixture(chunkX, 0, minSectionY, sectionCount);
    auto right = rawEmptyChunkFixture(chunkX, 0, minSectionY, sectionCount);
    require(single.submitChunk(std::move(left)) != 0 &&
                doubled.submitChunk(std::move(right)) != 0,
            "split workers accept the same chunk input");
  };
  auto changeBoth = [&](Pos position, const BlockState &,
                        const BlockState &newState) {
    reportCell(single, 
        {position.x, position.y, position.z, newState.id()});
    reportCell(doubled, 
        {position.x, position.y, position.z, newState.id()});
  };

  for (int chunkX = 0; chunkX < 3; ++chunkX)
    submitBoth(chunkX, 0, 12);
  sync("initial load");

  for (int chunkX = 0; chunkX < 2; ++chunkX)
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        if (!(chunkX == 0 && x == 14 && z == 8))
          changeBoth({chunkX * 16 + x, 180, z}, air, stone);
  changeBoth({40, 130, 8}, air, stone);
  sync("cross-chunk opening");
  require(skyLightAt(doubled.latestLayerChunk(LightLayer::Sky, 1, 0), 16, 160, 8) == 13,
          "two workers preserve cross-chunk missing-layer sky propagation");

  changeBoth({14, 180, 8}, air, stone);
  sync("cross-chunk close");
  require(skyLightAt(doubled.latestLayerChunk(LightLayer::Sky, 1, 0), 16, 159, 8) == 0,
          "two workers preserve cross-chunk sky withdrawal");

  changeBoth({15, 100, 8}, air, lamp);
  sync("block source add");
  require(blockLightAt(doubled.latestLayerChunk(LightLayer::Block, 1, 0), 16, 100, 8) == 14,
          "two workers preserve block-light crossing");
  changeBoth({15, 100, 8}, lamp, air);
  sync("block source remove");

  submitBoth(0, 0, 12);
  sync("same-epoch refresh");

  require(single.unloadChunk(2, 0) && doubled.unloadChunk(2, 0),
          "both workers accept unload");
  require(single.waitIdleForTesting() && doubled.waitIdleForTesting(),
          "both workers finish unload");
  single.drainPublished();
  doubled.drainPublished();
  require(single.latestLayerChunk(LightLayer::Block, 2, 0) == nullptr &&
              doubled.latestLayerChunk(LightLayer::Block, 2, 0) == nullptr &&
              single.latestLayerChunk(LightLayer::Sky, 2, 0) == nullptr &&
              doubled.latestLayerChunk(LightLayer::Sky, 2, 0) == nullptr,
          "both modes withdraw unloaded output");
  submitBoth(2, 0, 12);
  sync("reload");

  LightService negativeSingle(-1, 2, singleOptions);
  LightService negativeDouble(-1, 2, doubleOptions);
  require(negativeSingle.submitChunk(rawEmptyChunkFixture(0, 0, -1, 2)) != 0 &&
              negativeDouble.submitChunk(rawEmptyChunkFixture(0, 0, -1, 2)) != 0,
          "negative-height split fixture loads");
  require(negativeSingle.waitIdleForTesting() &&
              negativeDouble.waitIdleForTesting(),
          "negative-height split fixture settles");
  negativeSingle.drainPublished();
  negativeDouble.drainPublished();
  require(lightLayerSignature(
              negativeSingle.latestLayerChunk(LightLayer::Block, 0, 0)) ==
              lightLayerSignature(
                  negativeDouble.latestLayerChunk(LightLayer::Block, 0, 0)) &&
              lightLayerSignature(
                  negativeSingle.latestLayerChunk(LightLayer::Sky, 0, 0)) ==
                  lightLayerSignature(
                      negativeDouble.latestLayerChunk(LightLayer::Sky, 0, 0)),
          "negative padding and inherited missing layers match");

  LightWorkerOptions noSkySingle;
  LightWorkerOptions noSkyDouble;
  noSkySingle.hasSkyLight = false;
  noSkyDouble.hasSkyLight = false;
  LightService withoutSkySingle(0, 1, noSkySingle);
  LightService withoutSkyDouble(0, 1, noSkyDouble);
  require(withoutSkySingle.submitChunk(rawEmptyChunkFixture(9, 0, 0, 1)) != 0 &&
              withoutSkyDouble.submitChunk(rawEmptyChunkFixture(9, 0, 0, 1)) != 0,
          "no-sky split fixture loads");
  require(withoutSkySingle.waitIdleForTesting() &&
              withoutSkyDouble.waitIdleForTesting(),
          "no-sky split fixture settles");
  withoutSkySingle.drainPublished();
  withoutSkyDouble.drainPublished();
  const auto noSky = withoutSkyDouble.latestLayerChunk(LightLayer::Sky, 9, 0);
  const auto hasBlock =
      withoutSkyDouble.latestLayerChunk(LightLayer::Block, 9, 0);
  require(noSky == nullptr && hasBlock != nullptr &&
              withoutSkyDouble.stats().workerCount == 1,
          "a no-sky service keeps sky absent and runs one worker");

  std::atomic<bool> skyEntered{false};
  std::atomic<bool> skyRelease{false};
  LightWorkerOptions slowOptions;
  slowOptions.beforeLayerForTesting = [&](LightLayer layer) {
    if (layer != LightLayer::Sky)
      return;
    skyEntered.store(true, std::memory_order_release);
    while (!skyRelease.load(std::memory_order_acquire))
      std::this_thread::yield();
  };
  LightService slow(0, 1, slowOptions);
  require(slow.submitChunk(rawEmptyChunkFixture(20, 0, 0, 1)) != 0,
          "slow-sky fixture submits");
  while (!skyEntered.load(std::memory_order_acquire))
    std::this_thread::yield();
  // The sky hook can run before the coordinator's block worker returns. Wait
  // only for the independent block publication while sky remains blocked.
  const auto blockDeadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (slow.latestLayerChunk(LightLayer::Block, 20, 0) == nullptr &&
         std::chrono::steady_clock::now() < blockDeadline) {
    slow.drainPublished();
    std::this_thread::yield();
  }
  const bool blockPublished =
      slow.latestLayerChunk(LightLayer::Block, 20, 0) != nullptr;
  const bool skyStillBlocked =
      slow.latestLayerChunk(LightLayer::Sky, 20, 0) == nullptr;
  skyRelease.store(true, std::memory_order_release);
  require(blockPublished && skyStillBlocked,
          "finished block publishes while slow sky is still running");
  require(slow.waitIdleForTesting(), "slow-sky fixture finishes after release");
  slow.drainPublished();
  require(slow.latestLayerChunk(LightLayer::Block, 20, 0) != nullptr &&
              slow.latestLayerChunk(LightLayer::Sky, 20, 0) != nullptr,
          "slow sky publishes independently when it eventually finishes");

  LightWorkerOptions failureOptions;
  failureOptions.beforeLayerForTesting = [](LightLayer layer) {
    if (layer == LightLayer::Sky)
      throw std::runtime_error("injected sky failure");
  };
  LightService failed(0, 1, failureOptions);
  require(failed.submitChunk(rawEmptyChunkFixture(21, 0, 0, 1)) != 0,
          "failed-sky fixture submits");
  require(!failed.waitIdleForTesting(),
          "failed sky reports a failed batch");
  failed.drainPublished();
  require(failed.latestLayerChunk(LightLayer::Block, 21, 0) != nullptr &&
              failed.latestLayerChunk(LightLayer::Sky, 21, 0) == nullptr &&
              failed.workerError().find("injected sky failure") !=
                  std::string::npos,
          "failed sky leaves its independent result absent");
}

void independentMutableLayerPublication() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  LightService service(0, 1, options);
  std::vector<std::shared_ptr<const LightChunkSnapshot>> publications;
  service.setPublishCallback(
      [&](std::shared_ptr<const LightChunkSnapshot> publication) {
        publications.push_back(std::move(publication));
      });
  require(service.submitChunk(rawEmptyChunkFixture(0, 0, 0, 1)) != 0,
          "mutable-layer fixture loads");
  require(service.waitIdleForTesting(), "mutable-layer initial batch settles");
  service.drainPublished();
  publications.clear();
  auto initialBlock =
      service.latestLayerChunk(LightLayer::Block, 0, 0);
  auto initialSky = service.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(initialBlock && initialSky &&
              initialBlock->layer == LightLayer::Block &&
              initialSky->layer == LightLayer::Sky &&
              initialBlock.get() != initialSky.get(),
          "main stores separate block and sky headers");

  const auto lamp =
      Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  reportOwnedCell(service, 0, 0, {8, 8, 8}, lamp);
  require(service.waitIdleForTesting(), "first mutable page write settles");
  service.drainPublished();
  auto block1 = service.latestLayerChunk(LightLayer::Block, 0, 0);
  auto sky1 = service.latestLayerChunk(LightLayer::Sky, 0, 0);
  const auto &blockRef1 =
      block1->section(0)->layers[static_cast<std::size_t>(LightLayer::Block)];
  const auto &skyRef1 =
      sky1->section(0)->layers[static_cast<std::size_t>(LightLayer::Sky)];
  const auto blockPage1 = blockRef1.shared();
  const auto skyPage1 = skyRef1.shared();
  require(blockPage1 && blockRef1.isMixed() &&
              skyPage1 && skyRef1.isMixed(),
          "mixed block and sky layers own independent atomic pages");
  const auto blockRevision1 = block1->revision;
  const auto skyRevision1 = sky1->revision;
  const auto blockChangedCount1 = block1->changedSections.size();

  reportOwnedCell(service, 0, 0, {6, 8, 8}, lamp);
  require(service.waitIdleForTesting(), "same-page mutable write settles");
  service.drainPublished();
  auto block2 = service.latestLayerChunk(LightLayer::Block, 0, 0);
  auto sky2 = service.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(block2.get() != block1.get() &&
              block1->revision == blockRevision1 &&
              block1->changedSections.size() == blockChangedCount1,
          "published header stays immutable when next batch clones for publish");
  const auto &blockRef2 =
      block2->section(0)->layers[static_cast<std::size_t>(LightLayer::Block)];
  const auto &skyRef2 =
      sky2->section(0)->layers[static_cast<std::size_t>(LightLayer::Sky)];
  require(blockRef2.shared() == blockPage1 &&
              skyRef2.shared() == skyPage1,
          "mixed values stay in the same 2048-byte page");
  require(block2->revision > blockRevision1 &&
              sky2->revision > skyRevision1,
          "each layer revision advances independently");
  require(std::any_of(block2->changedSections.begin(),
                      block2->changedSections.end(),
                      [](const auto &change) {
                        return change.sectionY == 0 && change.block;
                      }) &&
              std::any_of(sky2->changedSections.begin(),
                          sky2->changedSections.end(),
                          [](const auto &change) {
                            return change.sectionY == 0 && change.sky;
                          }),
          "dirty section metadata survives a shared mutable page rewrite");
  require(block1->section(0)
                  ->layers[static_cast<std::size_t>(LightLayer::Block)]
                  .get(6, 8, 8) ==
              block2->section(0)
                  ->layers[static_cast<std::size_t>(LightLayer::Block)]
                  .get(6, 8, 8),
          "an old header may observe the new value through the shared page");

  const LightSectionSnapshot &blockSection =
      *block2->section(0);
  const LightSectionSnapshot &skySection =
      *sky2->section(0);
  require(blockSection.layers[static_cast<std::size_t>(LightLayer::Sky)]
              .isMissing() &&
              skySection.layers[static_cast<std::size_t>(LightLayer::Block)]
                  .isMissing(),
          "published layer views contain no combined section payload");
  require(!publications.empty(),
          "independent publication reaches the main-thread drain");
  for (const auto &publication : publications) {
    require(publication->layer.has_value(),
            "production publication is tagged with exactly one layer");
    const auto latest = service.latestLayerChunk(
        *publication->layer, 0, 0);
    require(latest &&
                latest->section(0)
                        ->layers[static_cast<std::size_t>(
                            *publication->layer)]
                        .shared() ==
                    publication->section(0)
                        ->layers[static_cast<std::size_t>(
                            *publication->layer)]
                        .shared(),
            "main header retains the worker's shared layer object");
  }

  const auto oldEpoch = block2->lifecycleEpoch;
  require(service.unloadChunk(0, 0) &&
              service.waitIdleForTesting(),
          "mutable-layer fixture unloads");
  service.drainPublished();
  require(service.latestLayerChunk(LightLayer::Block, 0, 0) == nullptr &&
              service.latestLayerChunk(LightLayer::Sky, 0, 0) == nullptr,
          "unload clears both main-thread layer latest pointers");
  require(service.submitChunk(rawEmptyChunkFixture(0, 0, 0, 1)) != 0 &&
              service.waitIdleForTesting(),
          "mutable-layer fixture reloads");
  service.drainPublished();
  reportOwnedCell(service, 0, 0, {8, 8, 8}, lamp);
  require(service.waitIdleForTesting(), "new-epoch page write settles");
  service.drainPublished();
  const auto reloadedBlock =
      service.latestLayerChunk(LightLayer::Block, 0, 0);
  const auto reloadedSky =
      service.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(reloadedBlock && reloadedSky &&
              reloadedBlock->lifecycleEpoch > oldEpoch &&
              reloadedSky->lifecycleEpoch == reloadedBlock->lifecycleEpoch &&
              reloadedBlock->section(0)
                      ->layers[static_cast<std::size_t>(LightLayer::Block)]
                      .shared() != blockPage1 &&
              reloadedSky->section(0)
                      ->layers[static_cast<std::size_t>(LightLayer::Sky)]
                      .shared() != skyPage1,
          "a reload allocates fresh layer pages instead of reviving an old epoch");
  require(blockRef1.isMixed() && skyRef1.isMixed(),
          "old-epoch readers retain their shared pages after reload");
}

void worldBrightnessComposesSeparateLayers() {
  World world;
  world.loadChunk(0, 0);
  LightWorkerOptions options;
  world.enableLighting(options);
  auto *service = world.lightService();
  require(service &&
              world.setBlock({0, 8, 0},
                             Blocks::REDSTONE_LAMP.defaultState().with(
                                 "lit", "true")),
          "brightness fixture enables lighting and a source");
  require(service->waitIdleForTesting(), "brightness layers settle");
  service->drainPublished();
  require(world.getBrightness({0, 8, 0}) == 15,
          "block emission dominates query-time brightness");
  require(world.getBrightness({1, 8, 0}, 10) == 14,
          "block light survives sky darkening");
  require(world.getBrightness({8, 20, 8}, 10) == 5,
          "sky brightness is darkened only during composition");
  const auto block =
      service->latestLayerChunk(LightLayer::Block, 0, 0);
  const auto sky =
      service->latestLayerChunk(LightLayer::Sky, 0, 0);
  require(block && sky && block->layer == LightLayer::Block &&
              sky->layer == LightLayer::Sky,
          "brightness composition reads the two saved layer views");
}

void blockLightStaleAndAuthoritativeRefresh() {
  const auto air = airState();
  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");

  LightService stale(0, 1);
  require(stale.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "stale boundary fixture loads east chunk");
  (void)settledChunk(stale, 0, 0);
  require(reportBlock(stale, 0, 0, {0, 8, 0}, air, lamp),
          "stale boundary fixture places its old source");
  (void)settledChunk(stale, 0, 0);

  stale.pauseForTesting();
  require(stale.submitChunk(emptyChunkFixture(-1, 0, 0, 1)) != 0,
          "new west chunk and old boundary increase share one pending batch");
  require(reportBlock(stale, 0, 0, {0, 8, 0}, lamp, air),
          "old boundary source is removed before the batch resumes");
  stale.resumeForTesting();
  auto staleEast = settledChunk(stale, 0, 0);
  stale.drainPublished();
  auto staleWest = stale.latestLayerChunk(LightLayer::Block, -1, 0);
  require(staleWest != nullptr, "west chunk publishes after the shared batch");
  require(blockLightAt(staleEast, 0, 8, 0) == 0 &&
              blockLightAt(staleWest, -1, 8, 0) == 0,
          "an increase dequeued after the source darkened cannot relight either chunk");

  LightService refresh(0, 1);
  require(refresh.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0 &&
              refresh.submitChunk(emptyChunkFixture(-1, 0, 0, 1)) != 0,
          "authoritative refresh fixture loads both chunks");
  (void)settledChunk(refresh, 0, 0);
  require(reportBlock(refresh, 0, 0, {0, 8, 0}, air, lamp),
          "authoritative refresh fixture lights the boundary");
  (void)settledChunk(refresh, 0, 0);
  require(blockLightAt(refresh.latestLayerChunk(LightLayer::Block, -1, 0),
                       -1, 8, 0) == 14,
          "initial source crosses the loaded boundary");

  require(refresh.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "same-epoch authoritative snapshot removes the source");
  auto refreshedEast = settledChunk(refresh, 0, 0);
  refresh.drainPublished();
  auto refreshedWest = refresh.latestLayerChunk(LightLayer::Block, -1, 0);
  require(refreshedEast->blockLightComplete && refreshedWest,
          "authoritative removal still publishes a complete block layer");
  require(blockLightAt(refreshedEast, 0, 8, 0) == 0 &&
              blockLightAt(refreshedWest, -1, 8, 0) == 0,
          "authoritative input removes local and cross-boundary old light");

  auto withSourceChunk = makeFixtureChunk(0, 0, 0, 1);
  setCell(*withSourceChunk, 0, {0, 8, 0}, lamp);
  require(refresh.submitChunk(inputFor(withSourceChunk)) != 0,
          "same-epoch authoritative snapshot adds a source");
  auto addedEast = settledChunk(refresh, 0, 0);
  refresh.drainPublished();
  auto addedWest = refresh.latestLayerChunk(LightLayer::Block, -1, 0);
  require(addedEast->blockLightComplete && addedWest,
          "authoritative source addition publishes a complete block layer");
  require(blockLightAt(addedEast, 0, 8, 0) == 15 &&
              blockLightAt(addedWest, -1, 8, 0) == 14,
          "authoritative source addition propagates across the loaded boundary");
}

void blockLightVerticalPadding() {
  auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  const auto air = airState();
  LightService service(0, 1);
  require(service.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0,
          "vertical padding fixture loads");
  (void)settledChunk(service, 0, 0);

  require(reportBlock(service, 0, 0, {8, 0, 8}, air, lamp),
          "bottom block-layer source enters worker");
  auto bottom = settledChunk(service, 0, 0);
  require(bottom->blockLightComplete && blockLightAt(bottom, 8, 0, 8) == 15 &&
              blockLightAt(bottom, 8, -1, 8) == 14 &&
              blockLightAt(bottom, 8, -2, 8) == 13,
          "block light enters and attenuates through bottom padding");
  require(reportBlock(service, 0, 0, {8, 0, 8}, lamp, air),
          "bottom source removal enters worker");
  auto bottomCleared = settledChunk(service, 0, 0);
  require(blockLightAt(bottomCleared, 8, -1, 8) == 0 &&
              blockLightAt(bottomCleared, 8, -2, 8) == 0,
          "bottom padding light decays when its source is removed");

  require(reportBlock(service, 0, 0, {8, 15, 8}, air, lamp),
          "top block-layer source enters worker");
  auto top = settledChunk(service, 0, 0);
  require(top->blockLightComplete && blockLightAt(top, 8, 15, 8) == 15 &&
              blockLightAt(top, 8, 16, 8) == 14 &&
              blockLightAt(top, 8, 17, 8) == 13,
          "block light enters and attenuates through top padding");
  require(reportBlock(service, 0, 0, {8, 15, 8}, lamp, air),
          "top source removal enters worker");
  auto topCleared = settledChunk(service, 0, 0);
  require(blockLightAt(topCleared, 8, 16, 8) == 0 &&
              blockLightAt(topCleared, 8, 17, 8) == 0,
          "top padding light decays when its source is removed");
}

void crossBatchPublicationOrdering() {
  const auto air = airState();
  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  LightService service(0, 1);
  require(service.submitChunk(emptyChunkFixture(0, 0, 0, 1)) != 0 &&
              service.submitChunk(emptyChunkFixture(-1, 0, 0, 1)) != 0,
          "cross-batch publication fixture loads adjacent chunks");
  (void)settledChunk(service, 0, 0);
  (void)settledChunk(service, -1, 0);

  service.pauseForTesting();
  require(reportBlock(service, -1, 0, {-1, 8, 0}, air, lamp),
          "older request is queued for the west chunk");
  require(reportBlock(service, 0, 0, {7, 8, 0}, air, lamp),
          "newer request is queued for the east chunk");

  require(service.processChunkBatchForTesting(0, 0),
          "newer east request is processed first in isolation");
  service.drainPublished();
  auto eastFirst = service.latestLayerChunk(LightLayer::Block, 0, 0);
  require(eastFirst && blockLightAt(eastFirst, 7, 8, 0) == 15 &&
              blockLightAt(eastFirst, 0, 8, 0) == 8,
          "east publication exists before the older west request is processed");

  require(service.processChunkBatchForTesting(-1, 0),
          "older west request is processed in the following batch");
  service.drainPublished();
  auto eastAfterWest = service.latestLayerChunk(LightLayer::Block, 0, 0);
  auto west = service.latestLayerChunk(LightLayer::Block, -1, 0);
  require(eastAfterWest && west &&
              eastAfterWest->revision > eastFirst->revision,
          "worker publication revision advances despite lower input generation");
  require(blockLightAt(eastAfterWest, 0, 8, 0) == 14 &&
              blockLightAt(west, -1, 8, 0) == 15,
          "west batch's cross-boundary result is not rejected for published east");
}

void negativeChunkFirstInBatch() {
  const Pos pos{-8, 8, -8};
  const auto air = airState();
  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  LightService direct(0, 1);
  require(direct.submitChunk(emptyChunkFixture(-1, -1, 0, 1)) != 0,
          "negative chunk fixture loads");
  (void)settledChunk(direct, -1, -1);
  const LightCellUpdate change{pos.x, pos.y, pos.z, lamp.id()};
  writeFixtureCell(change);
  direct.reportBlockCells({&change, 1});
  require(blockLightAt(settledChunk(direct, -1, -1), pos.x, pos.y, pos.z) == 15,
          "a bulk change to (-1,-1) survives as the first and only chunk");

  World world;
  world.loadChunk(-1, -1);
  world.enableLighting();
  auto &service = *world.lightService();
  const auto initial = settledChunk(service, -1, -1);
  service.pauseForTesting();
  require(world.setBlock(pos, lamp), "negative chunk reports a queued cell");
  require(service.processChunkBatchForTesting(-1, -1),
          "single-batch request sees cells still in the ring");
  const auto updated = settledChunk(service, -1, -1);
  require(updated->revision > initial->revision &&
              blockLightAt(updated, pos.x, pos.y, pos.z) == 15 &&
              blockLightAt(initial, pos.x, pos.y, pos.z) == 0,
          "the queued negative-chunk source publishes without editing the old snapshot");
}

void blockLightBoundariesAndEpochs() {
  const auto air = airState();
  const auto lamp = Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  LightService cross(-1, 1);
  require(cross.submitChunk(emptyChunkFixture(0, 0, -1, 1)) != 0,
          "east chunk loads first");
  (void)settledChunk(cross, 0, 0);
  require(reportBlock(cross, 0, 0, {0, -8, 0}, air, lamp),
          "negative-coordinate boundary source enters");
  auto eastOnly = settledChunk(cross, 0, 0);
  require(blockLightAt(eastOnly, 0, -8, 0) == 15 &&
              blockLightAt(eastOnly, 1, -8, 0) == 14,
          "unloaded west neighbor behaves as a barrier");

  require(cross.submitChunk(emptyChunkFixture(-1, 0, -1, 1)) != 0,
          "west chunk loads later");
  auto west = settledChunk(cross, -1, 0);
  require(blockLightAt(west, -1, -8, 0) == 14 &&
              blockLightAt(west, -2, -8, 0) == 13,
          "loading a neighbor admits light across the chunk boundary");

  cross.pauseForTesting();
  auto visibleBefore = settledChunk(cross, 0, 0);
  require(reportBlock(cross, 0, 0, {0, -8, 0}, lamp, air),
          "paused source removal is retained");
  require(cross.latestLayerChunk(LightLayer::Block, 0, 0) != nullptr &&
              cross.latestLayerChunk(LightLayer::Block, 0, 0)->revision ==
                  visibleBefore->revision,
          "readers keep the previous complete revision while new work is pending");
  cross.resumeForTesting();
  auto changed = settledChunk(cross, 0, 0);
  require(changed->lifecycleEpoch == visibleBefore->lifecycleEpoch &&
              changed->revision > visibleBefore->revision,
          "same lifetime advances revision after a complete batch");

  require(reportBlock(cross, -1, 0, {-1, -8, 0}, air, lamp),
          "west source enters after load");
  auto across = settledChunk(cross, 0, 0);
  require(blockLightAt(across, 0, -8, 0) == 14,
          "west source propagates into the east chunk");
  const auto oldEpoch =
      cross.latestLayerChunk(LightLayer::Block, -1, 0)->lifecycleEpoch;
  const std::uint64_t queueBeforeUnload = cross.stats().lightQueueEntries;
  require(cross.unloadChunk(-1, 0), "west chunk unloads");
  require(cross.latestLayerChunk(LightLayer::Block, -1, 0) == nullptr &&
              cross.latestLayerChunk(LightLayer::Sky, -1, 0) == nullptr,
          "unload hides the old lifecycle immediately");
  require(cross.waitIdleForTesting(), "unload settles on worker");
  cross.drainPublished();
  require(cross.stats().lightQueueEntries == queueBeforeUnload,
          "vanilla 26.1 chunk unload runs zero neighbor dark-wave propagation");
  auto retained = settledChunk(cross, 0, 0);
  require(blockLightAt(retained, 0, -8, 0) == 14,
          "unload preserves cross-boundary light on the loaded neighbor (vanilla 26.1)");

  require(cross.submitChunk(emptyChunkFixture(-1, 0, -1, 1)) != 0,
          "west chunk reloads");
  auto reloaded = settledChunk(cross, -1, 0);
  require(reloaded->lifecycleEpoch > oldEpoch,
          "reload advances lifecycle epoch");
  require(reportBlock(cross, -1, 0, {-1, -8, 0}, air, lamp),
          "new-lifetime source enters");
  auto newAcross = settledChunk(cross, 0, 0);
  require(blockLightAt(newAcross, 0, -8, 0) == 14,
          "new lifecycle propagates across the boundary");
  require(reportBlock(cross, -1, 0, {-1, -8, 0}, lamp, air),
          "new-lifetime source removal clears cross-boundary light");
  auto clearedAcross = settledChunk(cross, 0, 0);
  require(blockLightAt(clearedAcross, 0, -8, 0) == 0,
          "explicit source removal clears cross-boundary light on the east chunk");

  LightService vertical(0, 2);
  require(vertical.submitChunk(emptyChunkFixture(0, 0, 0, 2)) != 0,
          "two-section fixture loads");
  (void)settledChunk(vertical, 0, 0);
  require(reportBlock(vertical, 0, 0, {8, 15, 8}, air, lamp),
          "section-edge source enters");
  auto crossSection = settledChunk(vertical, 0, 0);
  require(blockLightAt(crossSection, 8, 16, 8) == 14 &&
              blockLightAt(crossSection, 8, 17, 8) == 13,
          "block light crosses the y-section boundary");
}

void directionalShapeOcclusion() {
  const auto &air = lightPropertiesOf(airState());
  const auto pistonNorth = Blocks::PISTON.defaultState()
                               .with("facing", "north")
                               .with("extended", "true");
  const auto &piston = lightPropertiesOf(pistonNorth);
  const std::string piston_metadata =
      "supported=" + std::to_string(piston.supported) +
      " shape=" + std::to_string(piston.occlusionShapeId) +
      " use=" + std::to_string(piston.useShapeForLightOcclusion) +
      " occlude=" + std::to_string(piston.canOcclude);
  require(piston.supported && piston.useShapeForLightOcclusion,
          "piston light shape comes from official metadata");
  require(!lightFaceShapesOcclude(air, piston, LightDirection::South),
          "piston north face is open to southbound light");
  require(lightFaceShapesOcclude(air, piston, LightDirection::North),
          "piston south face blocks northbound light: " + piston_metadata);
  const auto &retracted = lightPropertiesOf(Blocks::PISTON.defaultState());
  require(!retracted.useShapeForLightOcclusion,
          "retracted piston uses its full dampening instead of a face shape");
}

void incompleteMetadataIsExplicit() {
  const BlockState unsupported("minecraft:future_light_probe",
                                 {{"future", "value"}});
  auto fixture = makeFixtureChunk(0, 0, 0, 1);
  setCell(*fixture, 0, {4, 5, 6}, unsupported);
  LightChunkInput input = inputFor(fixture);
  LightService service(0, 1);
  require(service.submitChunk(std::move(input)) != 0,
          "incomplete metadata fixture loads");
  auto snapshot = settledChunk(service, 0, 0);
  require(!snapshot->blockLightComplete && snapshot->unsupportedCells == 1,
          "missing optical metadata remains explicitly incomplete");
  require(!snapshot->propagationComplete && !snapshot->protocolReady,
          "incomplete block light is never exposed as fully ready");
}

void destructorClosesWorker() {
  World world;
  world.loadChunk(0, 0);
  world.enableLighting(LightWorkerOptions{1000, 4096, false, false});
  // Do not drain or disable explicitly: ~World must stop and join the owned
  // single-writer thread before its chunk storage is destroyed.
}

void frozenWorldDrainsLightResults() {
  World world;
  world.loadChunk(0, 0);
  LightWorkerOptions options;
  options.startPausedForTesting = true;
  world.enableLighting(options);
  auto *service = world.lightService();
  require(service &&
              world.setBlock({0, 20, 0},
                             Blocks::REDSTONE_LAMP.defaultState().with(
                                 "lit", "true")),
          "frozen-world light fixture queues work");
  service->resumeForTesting();
  require(service->waitIdleForTesting(), "frozen-world light work completes");
  require(service->latestLayerChunk(LightLayer::Block, 0, 0) == nullptr,
          "worker completion does not require a world tick to publish");
  world.drainLightPublications();
  require(service->latestLayerChunk(LightLayer::Block, 0, 0) != nullptr,
          "main can drain light results while the world tick is frozen");
}

void worldHooks() {
  World world;
  require(!world.lightingEnabled() && world.lightService() == nullptr,
          "production worlds keep the light worker disabled by default");
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  require(world.setBlock({0, 100, 0}, Blocks::SMOOTH_STONE.defaultState()),
          "place pre-enable fixture block");
  world.enableLighting(LightWorkerOptions{1000, 4096, false, false});
  require(world.lightingEnabled() && world.lightService(),
          "lighting can be enabled opt-in on a world");
  auto *service = world.lightService();
  require(service->waitIdleForTesting(), "initial world snapshot completes");
  service->drainPublished();
  auto initial = service->latestLayerChunk(LightLayer::Block, 0, 0);
  const auto initialOptical =
      service->opticalPropertiesForTesting(0, 100, 0);
  require(initial && initial->section(6) && initialOptical &&
              initialOptical->dampening == 15,
          "World load snapshot owns official optical metadata");
  auto emptyPeer = service->latestLayerChunk(LightLayer::Block, 1, 0);
  require(emptyPeer &&
              emptyPeer->section(-3)
                  ->layers[static_cast<std::size_t>(LightLayer::Block)]
                  .isMissing() &&
              initial->section(-3)
                  ->layers[static_cast<std::size_t>(LightLayer::Block)]
                  .isMissing() &&
              initial->section(-3)->light(LightLayer::Block, 0, 0, 0) ==
                  emptyPeer->section(-3)->light(LightLayer::Block, 0, 0, 0),
          "empty block sections decode the same compact uniform value");

  const auto initialGeneration = initial->generation;
  require(world.setBlock({0, 100, 0},
                         Blocks::REDSTONE_LAMP.defaultState().with("lit", "true")),
          "world change survives normal callbacks");
  require(service->waitIdleForTesting(), "world change reaches light worker");
  service->drainPublished();
  auto changed = service->latestLayerChunk(LightLayer::Block, 0, 0);
  const auto changedOptical =
      service->opticalPropertiesForTesting(0, 100, 0);
  require(changed && changed->generation > initialGeneration,
          "World setBlock advances the light generation");
  require(changedOptical && changedOptical->emission == 15,
          "World setBlock forwards official emission metadata");
  require(blockLightAt(changed, 0, 100, 0) == 15 &&
              blockLightAt(changed, 1, 100, 0) == 14,
          "World setBlock runs real block-light propagation");

  require(world.setBlock({0, 150, 0}, Blocks::STONE.defaultState()),
          "place into an empty block section");
  require(service->waitIdleForTesting(), "section transition reaches worker");
  service->drainPublished();
  auto occupied = service->latestLayerChunk(LightLayer::Block, 0, 0);
  require(occupied && !occupied->section(9)->empty,
          "empty-to-non-empty section status is applied");
  require(world.setBlock({0, 150, 0}, airState()),
          "clear the fresh section");
  require(service->waitIdleForTesting(), "section clear reaches worker");
  service->drainPublished();
  auto cleared = service->latestLayerChunk(LightLayer::Block, 0, 0);
  require(cleared && cleared->section(9)->empty,
          "non-empty-to-empty section status is applied");

  world.unloadChunk(0, 0);
  require(service->latestLayerChunk(LightLayer::Block, 0, 0) == nullptr,
          "unload invalidates the published light generation immediately");
  world.loadChunk(0, 0);
  require(service->waitIdleForTesting(), "reload snapshot completes");
  service->drainPublished();
  auto reloaded = service->latestLayerChunk(LightLayer::Block, 0, 0);
  require(reloaded && reloaded->generation > cleared->generation,
          "reload publishes a newer owned generation");
  require(reloaded->lightSectionCount() == 26 && reloaded->minLightSectionY() == -5,
          "default world has 24 block sections plus two light padding sections");
  world.disableLighting();
  require(!world.lightingEnabled(), "light service closes without a live World");
}

void worldLifecycleQueueGrowthIsLossless() {
  World world;
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  options.maxQueuedCommands = 2;
  options.startPausedForTesting = true;
  options.hasSkyLight = false;
  world.enableLighting(options);
  auto *service = world.lightService();
  require(service != nullptr, "growth-world lighting is enabled");
  for (int chunkX = 0; chunkX < 8; ++chunkX)
    world.loadChunk(chunkX, 0);
  for (int chunkX = 0; chunkX < 4; ++chunkX)
    world.unloadChunk(chunkX, 0);
  for (int chunkX = 0; chunkX < 4; ++chunkX)
    world.loadChunk(chunkX, 0);
  world.refreshLightSnapshots();
  require(service->stats().rejected == 0,
          "World lifecycle inputs grow the control queue without rejection");
  service->resumeForTesting();
  require(service->waitIdleForTesting(),
          "paused World lifecycle burst reaches the worker");
  service->drainPublished();
  for (int chunkX = 0; chunkX < 8; ++chunkX)
    require(service->latestLayerChunk(LightLayer::Block, chunkX, 0) != nullptr,
            "every World load survives control segment growth");
  world.disableLighting();
}

void pausedWorldRecoveryAndImport() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.enableLighting(LightWorkerOptions{1, 16, true, false});
  auto *service = world.lightService();
  require(service, "paused world lighting is enabled");

  require(world.setBlock({0, 100, 0},
                         Blocks::REDSTONE_LAMP.defaultState().with("lit", "true")),
          "paused world accepts an emission change");
  require(world.setBlock({17, 100, 0}, Blocks::STONE.defaultState()),
          "paused world accepts a later change");
  world.unloadChunk(0, 0);
  require(service->stats().pendingChunks >= 2,
          "World inputs remain queued while the worker is paused");
  service->resumeForTesting();
  require(service->waitIdleForTesting(), "paused World worker drains");
  service->drainPublished();
  require(service->latestLayerChunk(LightLayer::Block, 0, 0) == nullptr,
          "World unload tombstone rejects an older load publication");
  auto live = service->latestLayerChunk(LightLayer::Block, 1, 0);
  const auto liveOptical =
      service->opticalPropertiesForTesting(17, 100, 0);
  require(live && liveOptical && liveOptical->dampening == 15,
          "surviving World chunk carries its coalesced cell change");

  world.refreshLightSnapshots();
  LoadedWorld imported;
  imported.gameTime = world.gameTime();
  imported.chunks.push_back({1, 0});
  imported.blocks[{16, 101, 0}] =
      Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  importWorld(imported, world);
  require(service->waitIdleForTesting(), "post-import authoritative snapshot drains");
  service->drainPublished();
  auto authoritative = service->latestLayerChunk(LightLayer::Block, 1, 0);
  const auto authoritativeOptical =
      service->opticalPropertiesForTesting(16, 101, 0);
  require(authoritative && authoritativeOptical &&
              authoritativeOptical->emission == 15,
          "import updates light from owned post-raw-write data");
  require(blockLightAt(authoritative, 16, 101, 0) == 15,
          "imported source participates in block-light propagation");
  world.disableLighting();
}

void persistedLightReuseNeighborPropagationAndStatus() {
  LightService service(0, 2);

  // Chunk (0,0) spans sections 0..1 (y=0..31):
  // - Roof at y=22 blocks direct sky inside y=0..21 for the hole-free columns.
  // - Under the roof at x=15, y=20, z=8 we seed persisted BlockLight=12 and
  //   SkyLight=14, while section 0 is omitted from PersistedChunkLight.sections
  //   (all zeros in NBT -> Uniform(0) instead of false inherit-15).
  auto persistedChunk = makeFixtureChunk(0, 0, 0, 2);
  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz)
      setCell(*persistedChunk, 1, {lx, 6, lz}, Blocks::STONE.defaultState());
  }
  LightChunkInput persisted = inputFor(persistedChunk);

  PersistedChunkLight saved;
  saved.isLightOn = true;
  PersistedLightSection savedSec1;
  savedSec1.sectionY = 1;
  savedSec1.blockLight.emplace();
  savedSec1.blockLight->fill(0);
  {
    const std::size_t idx = lightIndex(15, 4, 8); // y=20 is local y=4 in sec 1
    const std::uint8_t prev = (*savedSec1.blockLight)[idx >> 1];
    (*savedSec1.blockLight)[idx >> 1] =
        (idx & 1u) ? static_cast<std::uint8_t>((prev & 0x0Fu) | (12u << 4))
                   : static_cast<std::uint8_t>((prev & 0xF0u) | 12u);
  }
  savedSec1.skyLight.emplace();
  savedSec1.skyLight->fill(0);
  {
    const std::size_t idx = lightIndex(15, 4, 8);
    const std::uint8_t prev = (*savedSec1.skyLight)[idx >> 1];
    (*savedSec1.skyLight)[idx >> 1] =
        (idx & 1u) ? static_cast<std::uint8_t>((prev & 0x0Fu) | (14u << 4))
                   : static_cast<std::uint8_t>((prev & 0xF0u) | 14u);
  }
  saved.sections.push_back(std::move(savedSec1));
  persisted.persistedLight = std::move(saved);

  const std::uint64_t gen0 = service.submitChunk(std::move(persisted));
  require(gen0 != 0, "persisted chunk submission succeeds");
  require(service.flushAndWait(std::chrono::seconds(2)),
          "persisted chunk flushes cleanly");
  service.drainPublished();

  const auto st0 = service.chunkStatus(0, 0);
  require(st0.loaded && !st0.pending && st0.complete &&
              st0.submittedGeneration == gen0 &&
              st0.publishedBlockGeneration == gen0 &&
              st0.publishedSkyGeneration == gen0 &&
              st0.unloadedNeighborMask != 0,
          "chunkStatus reports complete persisted chunk and unloaded neighbors");

  auto snap0Block = service.latestLayerChunk(LightLayer::Block, 0, 0);
  auto snap0Sky = service.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(snap0Block && snap0Sky && snap0Block->protocolReady &&
              snap0Sky->protocolReady,
          "persisted chunk snapshots are immediately protocol-complete");
  require(blockLightAt(snap0Block, 15, 20, 8) == 12,
          "persisted BlockLight nibble survives persisted load");
  require(skyLightAt(snap0Sky, 15, 20, 8) == 14,
          "persisted SkyLight nibble survives persisted load");
  require(skyLightAt(snap0Sky, 8, 8, 8) == 0,
          "omitted empty SkyLight section under roof decodes as 0 not 15");

  // Unload checks and neighbor light completion:
  // Load dark neighbor chunk (1,0) covered by a roof at y=22 so any light at
  // (16,20,8) MUST arrive from chunk (0,0)'s outgoing persisted boundary.
  auto neighborChunk = makeFixtureChunk(1, 0, 0, 2);
  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz)
      setCell(*neighborChunk, 1, {lx, 6, lz}, Blocks::STONE.defaultState());
  }
  LightChunkInput neighbor = inputFor(neighborChunk);
  require(service.submitChunk(std::move(neighbor)) != 0,
          "neighbor chunk submission succeeds");
  require(service.flushAndWait(std::chrono::seconds(2)),
          "neighbor propagation flushes cleanly");
  service.drainPublished();

  auto snap1Block = service.latestLayerChunk(LightLayer::Block, 1, 0);
  auto snap1Sky = service.latestLayerChunk(LightLayer::Sky, 1, 0);
  require(snap1Block && snap1Sky, "neighbor snapshots published");
  require(blockLightAt(snap1Block, 16, 20, 8) == 11,
          "persisted chunk (0,0) BlockLight=12 seeds neighbor (1,0) to 11");
  require(skyLightAt(snap1Sky, 16, 20, 8) == 13,
          "persisted chunk (0,0) SkyLight=14 seeds neighbor (1,0) to 13");
  require(service.stats().unloadedNeighborSkips > 0,
          "unloadedNeighborSkips is observable when boundary neighbors absent");

  // Verify skyColumnSources initialized cleanly for persisted chunk: punching a
  // hole in chunk (0,0)'s roof lets sky light stream down into y=10..21.
  LightCellUpdate openHole{4, 22, 4, airState().id()};
  reportCell(service, openHole);
  require(service.flushAndWait(std::chrono::seconds(2)),
          "post-persisted edit flushes");
  service.drainPublished();
  snap0Sky = service.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(skyLightAt(snap0Sky, 4, 10, 4) == 15,
          "breaking roof after persisted load streams sky light to y=10");

  // Removing chunk (1,0) twice increments rejected/cleanly stays unloaded.
  service.unloadChunk(1, 0);
  service.unloadChunk(1, 0);
  require(service.flushAndWait(std::chrono::seconds(2)), "unloads flush");
  service.drainPublished();
  require(!service.chunkStatus(1, 0).loaded &&
              service.chunkStatus(1, 0).unloadedNeighborMask == 0,
          "unloaded chunk status reflects absent state");
}

void persistedNeighborsSkipRedundantSeedingAndEditPropagates() {
  LightService service(0, 2);

  auto setNibble = [](std::array<std::uint8_t, 2048> &layer, int lx, int ly,
                      int lz, int value) {
    const std::size_t idx = lightIndex(lx, ly, lz);
    const std::uint8_t prev = layer[idx >> 1];
    layer[idx >> 1] =
        (idx & 1u)
            ? static_cast<std::uint8_t>((prev & 0x0Fu) |
                                        ((value & 0x0Fu) << 4))
            : static_cast<std::uint8_t>((prev & 0xF0u) | (value & 0x0Fu));
  };

  auto makeRoofedPersisted = [&](int cx, int cz, int lx, int lz, int blockVal,
                                 int skyVal) {
    auto roofChunk = makeFixtureChunk(cx, cz, 0, 2);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        setCell(*roofChunk, 1, {x, 6, z}, Blocks::STONE.defaultState());
    LightChunkInput chunk = inputFor(roofChunk);

    PersistedChunkLight saved;
    saved.isLightOn = true;
    PersistedLightSection sec1;
    sec1.sectionY = 1;
    sec1.blockLight.emplace();
    sec1.blockLight->fill(0);
    setNibble(*sec1.blockLight, lx, 4, lz, blockVal);
    sec1.skyLight.emplace();
    sec1.skyLight->fill(0);
    setNibble(*sec1.skyLight, lx, 4, lz, skyVal);
    saved.sections.push_back(std::move(sec1));
    chunk.persistedLight = std::move(saved);
    return chunk;
  };

  // Same-batch adjacent persisted chunks (0,0) and (1,0) must skip border
  // seeding against each other (lightQueueEntries stays 0).
  require(service.submitChunk(makeRoofedPersisted(0, 0, 15, 8, 12, 14)) != 0,
          "submit persisted (0,0)");
  require(service.submitChunk(makeRoofedPersisted(1, 0, 0, 8, 3, 5)) != 0,
          "submit persisted (1,0)");
  require(service.flushAndWait(std::chrono::seconds(2)),
          "flush same-batch persisted neighbors");
  service.drainPublished();

  require(service.stats().lightQueueEntries == 0,
          "same-batch persisted neighbors enqueue zero propagation entries");
  auto snap1Block = service.latestLayerChunk(LightLayer::Block, 1, 0);
  auto snap1Sky = service.latestLayerChunk(LightLayer::Sky, 1, 0);
  require(blockLightAt(snap1Block, 16, 20, 8) == 3 &&
              skyLightAt(snap1Sky, 16, 20, 8) == 5,
          "persisted (1,0) retains saved boundary values next to (0,0)");

  // Cross-batch persisted neighbor (2,0) next to already-loaded persisted (1,0)
  // must also skip redundant border seeding.
  require(service.submitChunk(makeRoofedPersisted(2, 0, 15, 8, 10, 11)) != 0,
          "submit cross-batch persisted (2,0)");
  require(service.flushAndWait(std::chrono::seconds(2)),
          "flush cross-batch persisted neighbor");
  service.drainPublished();
  require(service.stats().lightQueueEntries == 0,
          "cross-batch persisted neighbor enqueues zero propagation entries");

  // Loading non-persisted dark chunk (3,0) next to persisted (2,0) must still
  // propagate (2,0)'s persisted boundary into (3,0).
  auto unpersistedChunk = makeFixtureChunk(3, 0, 0, 2);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      setCell(*unpersistedChunk, 1, {x, 6, z}, Blocks::STONE.defaultState());
  LightChunkInput unpersisted = inputFor(unpersistedChunk);
  require(service.submitChunk(std::move(unpersisted)) != 0,
          "submit non-persisted (3,0)");
  require(service.flushAndWait(std::chrono::seconds(2)),
          "flush non-persisted (3,0)");
  service.drainPublished();
  auto snap3Block = service.latestLayerChunk(LightLayer::Block, 3, 0);
  auto snap3Sky = service.latestLayerChunk(LightLayer::Sky, 3, 0);
  require(blockLightAt(snap3Block, 48, 20, 8) == 9 &&
              skyLightAt(snap3Sky, 48, 20, 8) == 10,
          "persisted (2,0) propagates to non-persisted neighbor (3,0)");

  // Subsequent block edit on (1,0) still triggers sky eligibility + propagation.
  reportCell(service, {18, 22, 8, airState().id()});
  require(service.flushAndWait(std::chrono::seconds(2)),
          "flush post-persisted edit");
  service.drainPublished();
  snap1Sky = service.latestLayerChunk(LightLayer::Sky, 1, 0);
  require(skyLightAt(snap1Sky, 18, 10, 8) == 15,
          "roof break inside persisted chunk streams sky light after skip");
}

void lowMemoryDirectLightParityAndConcurrency() {
  const auto stone = Blocks::SMOOTH_STONE.defaultState();
  const auto slab =
      Blocks::SMOOTH_STONE_SLAB.defaultState().with("type", "top");
  const auto litLamp =
      Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
  const auto darkLamp =
      Blocks::REDSTONE_LAMP.defaultState().with("lit", "false");
  const std::vector<BlockState> noteStates =
      findBlockByName("minecraft:note_block")->states();
  require(noteStates.size() >= 25, "need note_block states for palette growth");

  auto buildFixture = [&](World &w) {
    for (int cx = -1; cx <= 1; ++cx)
      w.loadChunk(cx, 0);
    for (int x = -16; x < 32; ++x)
      for (int z = 0; z < 16; ++z)
        w.rawSetBlock({x, 24, z}, stone);
    w.rawSetBlock({8, 16, 8}, slab);
    w.rawSetBlock({15, 8, 8}, litLamp);
  };

  // 现在只有直读一种模式；两个世界用同一份夹具，比较退化为“直读模式下的
  // 确定性 + 并发写入安全性”检查。
  World normal(0, 64);
  World lowMem(0, 64);
  buildFixture(normal);
  buildFixture(lowMem);

  LightWorkerOptions opts;
  opts.batchWindowMs = 0;
  normal.enableLighting(opts);
  lowMem.enableLighting(opts);

  auto settleBoth = [&] {
    require(normal.lightService()->waitIdleForTesting() &&
                lowMem.lightService()->waitIdleForTesting(),
            "normal and low-memory light settle");
    normal.drainLightPublications();
    lowMem.drainLightPublications();
  };
  settleBoth();

  for (int x = -2; x <= 20; ++x) {
    for (int y : {0, 8, 15, 16, 17, 23, 25}) {
      for (int darken : {0, 10}) {
        require(lowMem.getBrightness({x, y, 8}, darken) ==
                    normal.getBrightness({x, y, 8}, darken),
                "low-memory direct light matches buffered mode on initial load");
      }
    }
  }

  // Mutate optical sources + grow a section's packed palette concurrently while
  // the worker processes batches in direct-geometry mode.
  for (int i = 0; i < 20; ++i) {
    const Pos p{i & 15, 1 + (i >> 4), 2};
    normal.setBlock(p, noteStates[static_cast<std::size_t>(i)]);
    lowMem.setBlock(p, noteStates[static_cast<std::size_t>(i)]);
  }
  require(lowMem.sectionStorageBitsForTest(0, 0, 0) == 8,
          "low-memory section palette grew through 8 bits");
  normal.setBlock({15, 8, 8}, darkLamp);
  lowMem.setBlock({15, 8, 8}, darkLamp);
  normal.setBlock({8, 24, 8}, airState());
  lowMem.setBlock({8, 24, 8}, airState());
  settleBoth();

  for (int x = -2; x <= 20; ++x) {
    for (int y : {0, 8, 15, 16, 17, 23, 25}) {
      require(lowMem.getBrightness({x, y, 8}) ==
                  normal.getBrightness({x, y, 8}),
              "low-memory direct light matches after live edits and compaction");
    }
  }
}
} // namespace

void occlusionShapeIdTableMatchesProperties() {
  // 54x54 静态遮挡表与 BlockLightProperties 全方向一致。
  const auto air = lightPropertiesOf(airState());
  const auto stone = lightPropertiesOf(BlockState("minecraft:stone"));
  const auto topSlab =
      lightPropertiesOf(BlockState("minecraft:stone_slab").with("type", "top"));
  const auto bottomSlab =
      lightPropertiesOf(BlockState("minecraft:stone_slab").with("type", "bottom"));
  const auto northStair = lightPropertiesOf(
      BlockState("minecraft:oak_stairs").with("facing", "north").with("half", "bottom"));
  const auto extPiston = lightPropertiesOf(
      BlockState("minecraft:piston").with("facing", "north").with("extended", "true"));

  const std::array<BlockLightProperties, 6> samples = {
      air, stone, topSlab, bottomSlab, northStair, extPiston};
  constexpr std::array<LightDirection, 6> dirs = {
      LightDirection::Down,  LightDirection::Up,   LightDirection::North,
      LightDirection::South, LightDirection::West, LightDirection::East};
  for (const auto &a : samples) {
    for (const auto &b : samples) {
      for (LightDirection d : dirs) {
        require(lightFaceShapesOcclude(a, b, d) ==
                    lightFaceShapeIdsOcclude(a.occlusionShapeId,
                                             b.occlusionShapeId, d),
                "54x54 shape ID table matches BlockLightProperties occlusion");
      }
    }
  }
  require(!lightFaceShapesOcclude(bottomSlab, topSlab, LightDirection::Up),
          "bottom slab lower half to top slab upper half leaves Up face open");
  require(lightFaceShapesOcclude(topSlab, bottomSlab, LightDirection::Up),
          "top slab full top + bottom slab full bottom occlude Up");
  require(!lightFaceShapesOcclude(air, bottomSlab, LightDirection::Down),
          "air -> bottom slab Down is open (bottom slab only occludes its bottom face)");
  require(lightFaceShapesOcclude(bottomSlab, air, LightDirection::Down),
          "bottom slab -> air Down is occluded by bottom slab bottom face");
  require(lightFaceShapesOcclude(air, extPiston, LightDirection::North),
          "extended north piston occludes light entering from North");
  require(!lightFaceShapesOcclude(air, extPiston, LightDirection::South),
          "extended north piston leaves South open");
}

void unloadedChunksShrinkHistoricalVersionMapsAndAdvanceEpoch() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  LightService service(0, 2, options);

  constexpr int kChunkCount = 500;
  std::uint64_t firstCoordEpoch = 0;
  std::uint64_t firstCoordGen = 0;
  for (int i = 0; i < kChunkCount; ++i) {
    auto fixture = makeFixtureChunk(i, 0, 0, 2);
    const std::uint64_t gen = service.submitChunk(inputFor(fixture));
    require(gen != 0, "historical map test submit succeeds");
    if (i == 0)
      firstCoordGen = gen;
  }
  require(service.flushAndWait(std::chrono::seconds(5)),
          "500 distinct chunks flush cleanly");
  service.drainPublished();
  const auto firstSnap = service.latestLayerChunk(LightLayer::Block, 0, 0);
  require(firstSnap && firstSnap->lifecycleEpoch != 0,
          "chunk (0,0) gets non-zero lifecycleEpoch");
  firstCoordEpoch = firstSnap->lifecycleEpoch;
  const auto loadedMem = service.memoryBreakdownForTesting();
  require(loadedMem.directChunkCount == kChunkCount &&
              loadedMem.mapOverheadBytes > 32768,
          "loaded 500 chunks occupy expected internal maps");

  for (int i = 0; i < kChunkCount; ++i)
    require(service.unloadChunk(i, 0), "unload historical coordinate succeeds");
  require(service.flushAndWait(std::chrono::seconds(5)),
          "500 unloads flush cleanly");
  service.drainPublished();

  const auto unloadedMem = service.memoryBreakdownForTesting();
  require(unloadedMem.directChunkCount == 0 &&
              unloadedMem.latestBlockChunks == 0 &&
              unloadedMem.latestSkyChunks == 0 &&
              unloadedMem.workerBlockChunks == 0 &&
              unloadedMem.workerSkyChunks == 0,
          "all 500 chunk snapshots and direct metadata released");
  require(unloadedMem.mapOverheadBytes < 4096,
          "internal version/processed maps shrink back near zero after unload (got " +
              std::to_string(unloadedMem.mapOverheadBytes) + "B)");

  // waitForChunk on an already-unloaded coordinate must return cleanly without hanging.
  require(service.waitForChunk(0, 0, firstCoordGen,
                               std::chrono::milliseconds(500)),
          "waitForChunk on unloaded chunk returns cleanly");

  // Reloading a previously unloaded coordinate must still obtain a strictly larger epoch.
  auto reloadedFixture = makeFixtureChunk(0, 0, 0, 2);
  const std::uint64_t reloadGen =
      service.submitChunk(inputFor(reloadedFixture));
  require(reloadGen != 0, "reload previously unloaded coordinate succeeds");
  require(service.waitForChunk(0, 0, reloadGen, std::chrono::seconds(2)),
          "reloaded coordinate waits cleanly");
  service.drainPublished();
  const auto reloadedSnap = service.latestLayerChunk(LightLayer::Block, 0, 0);
  require(reloadedSnap && reloadedSnap->lifecycleEpoch > firstCoordEpoch,
          "reloaded coordinate gets strictly larger monotonic lifecycleEpoch");
}

void persistedChunkPropagatedFromNeighborPropagatesToNextPersistedNeighbor() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  LightService service(0, 2, options);

  auto makeDarkRoofedPersisted = [&](int cx, int cz) {
    auto roofChunk = makeFixtureChunk(cx, cz, 0, 2);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        setCell(*roofChunk, 1, {x, 6, z}, Blocks::STONE.defaultState());
    LightChunkInput input = inputFor(roofChunk);
    PersistedChunkLight saved;
    saved.isLightOn = true;
    input.persistedLight = std::move(saved);
    return input;
  };

  // Load persisted dark chunk (0,0) first.
  require(service.submitChunk(makeDarkRoofedPersisted(0, 0)) != 0,
          "submit persisted (0,0)");
  require(service.flushAndWait(std::chrono::seconds(2)), "flush persisted (0,0)");
  service.drainPublished();

  // Load non-persisted bright chunk (-1,0) with a lamp at (-1,20,15) so block
  // light propagates into persisted (0,0) at (0,20,15)=14 on its south border.
  auto brightWest = makeFixtureChunk(-1, 0, 0, 2);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      setCell(*brightWest, 1, {x, 6, z}, Blocks::STONE.defaultState());
  setCell(*brightWest, 1, {15, 4, 15},
          Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(service.submitChunk(inputFor(brightWest)) != 0,
          "submit non-persisted bright (-1,0)");
  require(service.flushAndWait(std::chrono::seconds(2)),
          "flush propagation from (-1,0) into persisted (0,0)");
  service.drainPublished();

  auto snap0Block = service.latestLayerChunk(LightLayer::Block, 0, 0);
  require(snap0Block && blockLightAt(snap0Block, 0, 20, 15) == 14,
          "persisted (0,0) receives BlockLight=14 from (-1,0) at (0,20,15)");

  // Now load persisted dark chunk (0,1) south of (0,0). Because (0,0) was modified
  // by propagation, it must no longer be skipped as untouched persisted light, so
  // (0,20,16) in (0,1) must receive BlockLight=13!
  require(service.submitChunk(makeDarkRoofedPersisted(0, 1)) != 0,
          "submit persisted (0,1)");
  require(service.flushAndWait(std::chrono::seconds(2)),
          "flush persisted (0,1) boundary propagation");
  service.drainPublished();

  auto snapSouthBlock = service.latestLayerChunk(LightLayer::Block, 0, 1);
  require(snapSouthBlock && blockLightAt(snapSouthBlock, 0, 20, 16) == 13,
          "propagation-dirtied persisted (0,0) seeds newly loaded persisted (0,1) to 13 (got " +
              std::to_string(snapSouthBlock ? blockLightAt(snapSouthBlock, 0, 20, 16) : -1) +
              ")");
}

void explicitReusedEpochRejectsStalePreviousLifecycleSnapshots() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  LightService service(0, 2, options);

  // Lifecycle 1: chunk (6,0) with a bright lamp gets a service-assigned monotonic epoch.
  auto brightChunk = makeFixtureChunk(6, 0, 0, 2);
  setCell(*brightChunk, 0, {8, 8, 8},
          Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(service.submitChunk(inputFor(brightChunk)) != 0,
          "submit bright lifecycle 1");
  const std::uint64_t epoch1 = service.chunkEpoch(6, 0);
  require(epoch1 != 0, "lifecycle 1 assigned non-zero epoch");
  // Wait for worker to finish and push bright snapshot into resultQueue,
  // intentionally WITHOUT calling drainPublished().
  require(service.flushAndWait(std::chrono::seconds(2)),
          "bright lifecycle 1 publishes into resultQueue");

  // Pause worker, unload (6,0), and immediately reload an EMPTY dark chunk:
  // LightService assigns a strictly larger monotonic epoch automatically.
  service.pauseForTesting();
  require(service.unloadChunk(6, 0), "unload lifecycle 1");
  auto darkChunk = makeFixtureChunk(6, 0, 0, 2);
  require(service.submitChunk(inputFor(darkChunk)) != 0,
          "submit dark lifecycle 2");
  const std::uint64_t epoch2 = service.chunkEpoch(6, 0);
  require(epoch2 > epoch1, "reloaded lifecycle gets strictly larger epoch");

  // Drain now: the undrained bright snapshot from lifecycle 1 must be rejected as stale!
  const std::uint64_t staleBefore = service.stats().stalePublications;
  service.drainPublished();
  require(service.latestLayerChunk(LightLayer::Block, 6, 0) == nullptr,
          "stale snapshot from previous lifecycle must not be admitted");
  require(service.stats().stalePublications > staleBefore,
          "stale snapshot increments stalePublications");

  // Now let lifecycle 2 run and publish, verifying it publishes dark light at epoch2.
  service.resumeForTesting();
  require(service.flushAndWait(std::chrono::seconds(2)),
          "dark lifecycle 2 flushes cleanly");
  service.drainPublished();
  const auto snap2 = service.latestLayerChunk(LightLayer::Block, 6, 0);
  require(snap2 && snap2->lifecycleEpoch == epoch2 &&
              blockLightAt(snap2, 6 * 16 + 8, 8, 8) == 0,
          "lifecycle 2 publishes clean dark snapshot");

  // Also verify simultaneous undrained snapshots (old + new both in resultQueue
  // before drainPublished) do not coalesce across reload lifecycles.
  // Place the lamp at local x=15 (16 blocks east of loaded neighbor (6,0)'s
  // x=111 boundary) so cross-chunk light retained on (6,0) after a separate
  // unload batch cannot spill back into (7,0) on reload.
  auto brightAgain = makeFixtureChunk(7, 0, 0, 2);
  setCell(*brightAgain, 0, {15, 4, 4},
          Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(service.submitChunk(inputFor(brightAgain)) != 0, "submit (7,0) bright");
  const std::uint64_t e7a = service.chunkEpoch(7, 0);
  require(service.flushAndWait(std::chrono::seconds(2)), "publish (7,0) bright");
  require(service.unloadChunk(7, 0), "unload (7,0) bright");
  auto darkAgain = makeFixtureChunk(7, 0, 0, 2);
  require(service.submitChunk(inputFor(darkAgain)) != 0, "submit (7,0) dark");
  const std::uint64_t e7b = service.chunkEpoch(7, 0);
  require(e7b > e7a, "(7,0) reload gets strictly larger epoch");
  require(service.flushAndWait(std::chrono::seconds(2)), "publish (7,0) dark");
  service.drainPublished();
  const auto snap7 = service.latestLayerChunk(LightLayer::Block, 7, 0);
  require(snap7 != nullptr, "reloaded chunk publishes a snapshot");
  require(snap7->lifecycleEpoch == e7b,
          "reloaded chunk snapshot carries new lifecycle epoch");
  require(blockLightAt(snap7, 7 * 16 + 15, 4, 4) == 0,
          "reloaded dark chunk clears old block light at lamp cell");
  require(snap7->deltaBaseRevision == 0,
          "reloaded chunk starts a fresh protocol baseline without stale delta coalescing");
}

void sameBatchPersistedNeighborReseedsWhenPersistedChunkLeavesPersistedSet() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  LightService service(0, 2, options);

  auto setNibble = [](std::array<std::uint8_t, 2048> &layer, int lx, int ly,
                      int lz, int value) {
    const std::size_t idx = lightIndex(lx, ly, lz);
    const std::uint8_t prev = layer[idx >> 1];
    layer[idx >> 1] =
        (idx & 1u)
            ? static_cast<std::uint8_t>((prev & 0x0Fu) |
                                        ((value & 0x0Fu) << 4))
            : static_cast<std::uint8_t>((prev & 0xF0u) | (value & 0x0Fu));
  };

  auto makeDarkRoofedPersisted = [&](int cx, int cz) {
    auto roofChunk = makeFixtureChunk(cx, cz, 0, 2);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        setCell(*roofChunk, 1, {x, 6, z}, Blocks::STONE.defaultState());
    LightChunkInput input = inputFor(roofChunk);
    PersistedChunkLight saved;
    saved.isLightOn = true;
    input.persistedLight = std::move(saved);
    return input;
  };

  // Load persisted B=(0,0) with an existing persisted border BlockLight=12 at
  // its east face (15,20,8).
  {
    auto bChunk = makeFixtureChunk(0, 0, 0, 2);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        setCell(*bChunk, 1, {x, 6, z}, Blocks::STONE.defaultState());
    LightChunkInput bInput = inputFor(bChunk);
    PersistedChunkLight saved;
    saved.isLightOn = true;
    PersistedLightSection sec1;
    sec1.sectionY = 1;
    sec1.blockLight.emplace().fill(0);
    setNibble(*sec1.blockLight, 15, 4, 8, 12);
    saved.sections.push_back(std::move(sec1));
    bInput.persistedLight = std::move(saved);
    require(service.submitChunk(std::move(bInput)) != 0,
            "submit persisted B=(0,0)");
    require(service.flushAndWait(std::chrono::seconds(2)),
            "flush persisted B=(0,0)");
    service.drainPublished();
  }

  // In a single batch (paused), load:
  // - non-persisted bright A=(-1,0) with lamps at (-1,20,8) and (-1,20,15):
  //   (-1,20,8) propagates into B's west face and dirties B without reaching x=15;
  //   (-1,20,15) propagates to B's south-west border (0,20,15)=14;
  // - persisted dark C=(1,0) east of B;
  // - persisted dark D=(0,1) south of B.
  service.pauseForTesting();
  auto brightA = makeFixtureChunk(-1, 0, 0, 2);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      setCell(*brightA, 1, {x, 6, z}, Blocks::STONE.defaultState());
  setCell(*brightA, 1, {15, 4, 8},
          Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  setCell(*brightA, 1, {15, 4, 15},
          Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
  require(service.submitChunk(inputFor(brightA)) != 0,
          "submit same-batch non-persisted A=(-1,0)");
  require(service.submitChunk(makeDarkRoofedPersisted(1, 0)) != 0,
          "submit same-batch persisted C=(1,0)");
  require(service.submitChunk(makeDarkRoofedPersisted(0, 1)) != 0,
          "submit same-batch persisted D=(0,1)");

  // One single resume + flushAndWait must propagate BOTH:
  // 1) B's east face (15,20,8)=12 -> C's (16,20,8)=11 via boundary re-seeding
  //    when B leaves persistedLightChunks;
  // 2) A->B->D across (0,20,15)=14 -> (0,20,16)=13.
  service.resumeForTesting();
  require(service.flushAndWait(std::chrono::seconds(2)),
          "single flushAndWait converges same-batch persisted boundary re-seed");
  service.drainPublished();

  const auto snapC = service.latestLayerChunk(LightLayer::Block, 1, 0);
  const auto snapD = service.latestLayerChunk(LightLayer::Block, 0, 1);
  require(snapC && blockLightAt(snapC, 16, 20, 8) == 11,
          "same-batch persisted C=(1,0) receives re-seeded boundary light 11 from B=(0,0) (got " +
              std::to_string(snapC ? blockLightAt(snapC, 16, 20, 8) : -1) + ")");
  require(snapD && blockLightAt(snapD, 0, 20, 16) == 13,
          "same-batch persisted D=(0,1) receives propagated light 13 via B=(0,0) (got " +
              std::to_string(snapD ? blockLightAt(snapD, 0, 20, 16) : -1) + ")");
}

void mpscEnqueueLightCallbackAndFuture() {
  LightWorkerOptions options;
  options.batchWindowMs = 0;
  LightService service(0, 2, options);

  // 1) 4 concurrent producer threads submit distinct chunks via lightChunkAsync() (std::future).
  constexpr int kThreads = 4;
  constexpr int kPerThread = 6;
  std::vector<std::thread> producers;
  std::atomic<int> passed{0};
  for (int t = 0; t < kThreads; ++t) {
    producers.emplace_back([&, t]() {
      for (int i = 0; i < kPerThread; ++i) {
        const int cx = t * 10 + i;
        auto fixture = makeFixtureChunk(cx, 0, 0, 2);
        setCell(*fixture, 0, {4, 4, 4},
                Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
        auto fut = service.lightChunkAsync(inputFor(fixture));
        const auto res = fut.get();
        if (res.ok && res.lifecycleEpoch != 0 && res.block && res.sky &&
            blockLightAt(res.block, cx * 16 + 4, 4, 4) == 15) {
          passed.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread &th : producers)
    th.join();
  require(passed.load() == kThreads * kPerThread,
          "all concurrent MPSC lightChunkAsync futures completed with exact light");

  // 2) Unloading while paused resolves pending future with ok == false immediately (never hangs).
  service.pauseForTesting();
  auto pausedChunk = makeFixtureChunk(99, 0, 0, 2);
  auto futUnload = service.lightChunkAsync(inputFor(pausedChunk));
  require(service.unloadChunk(99, 0), "unload cancels pending waiter");
  const auto statusUnload = futUnload.wait_for(std::chrono::seconds(2));
  require(statusUnload == std::future_status::ready && !futUnload.get().ok,
          "unloaded pending lightChunkAsync resolves ok=false immediately");

  // 3) Closing while paused resolves remaining futures with ok == false (never hangs).
  auto closingChunk = makeFixtureChunk(100, 0, 0, 2);
  auto futClose = service.lightChunkAsync(inputFor(closingChunk));
  service.close();
  const auto statusClose = futClose.wait_for(std::chrono::seconds(2));
  require(statusClose == std::future_status::ready,
          "close resolves pending lightChunkAsync without hanging");
  (void)futClose.get();
}

void skyLightLateNeighborExpandsRoofedStorageOrderParity() {
  // P1-6 regression: roofed chunk C (roof at y=64, empty sections 0..2) + late-arriving
  // neighbor D with a block in section 1 (y=20) and an open sky column on its border.
  // Loading C then D must match D then C identically (lateral sky light enters C at y=20).
  auto buildC = []() {
    auto c = makeFixtureChunk(0, 0, 0, 6);
    const BlockState stone = Blocks::STONE.defaultState();
    for (int z = 0; z < 16; ++z)
      for (int x = 0; x < 16; ++x)
        setCell(*c, 4, {x, 0, z}, stone);
    return c;
  };
  auto buildD = []() {
    auto d = makeFixtureChunk(1, 0, 0, 6);
    setCell(*d, 1, {4, 4, 8}, Blocks::STONE.defaultState());
    return d;
  };

  LightWorkerOptions opts;
  opts.batchWindowMs = 0;
  opts.hasSkyLight = true;

  // Order 1: D first, then C.
  auto d1 = buildD();
  auto c1 = buildC();
  LightService svc1(0, 6, opts);
  require(svc1.submitChunk(inputFor(d1)) != 0, "order1 submit D");
  require(svc1.waitIdleForTesting(), "order1 D idle");
  require(svc1.submitChunk(inputFor(c1)) != 0, "order1 submit C");
  require(svc1.waitIdleForTesting(), "order1 C idle");
  svc1.drainPublished();
  auto sky1 = svc1.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(sky1 != nullptr, "order1 C sky snapshot exists");

  // Order 2: C first (roofed, sections 0..2 initially Missing), then D arrives later.
  auto c2 = buildC();
  auto d2 = buildD();
  LightService svc2(0, 6, opts);
  require(svc2.submitChunk(inputFor(c2)) != 0, "order2 submit C");
  require(svc2.waitIdleForTesting(), "order2 C idle");
  require(svc2.submitChunk(inputFor(d2)) != 0, "order2 submit D");
  require(svc2.waitIdleForTesting(), "order2 D idle");
  svc2.drainPublished();
  auto sky2 = svc2.latestLayerChunk(LightLayer::Sky, 0, 0);
  require(sky2 != nullptr, "order2 C sky snapshot exists");

  const int borderSky1 = skyLightAt(sky1, 15, 20, 8);
  const int borderSky2 = skyLightAt(sky2, 15, 20, 8);
  require(borderSky1 == 14,
          "order1 lateral sky light enters roofed C at y=20 (expected 14, got " +
              std::to_string(borderSky1) + ")");
  require(borderSky2 == 14,
          "order2 late neighbor D expands C sky storage at y=20 (expected 14, got " +
              std::to_string(borderSky2) + ")");
  for (int y = 0; y < 96; y += 3) {
    for (int z = 0; z < 16; z += 4) {
      for (int x = 0; x < 16; x += 4) {
        require(skyLightAt(sky1, x, y, z) == skyLightAt(sky2, x, y, z),
                "order1 and order2 sky light parity at (" + std::to_string(x) +
                    "," + std::to_string(y) + "," + std::to_string(z) + ")");
      }
    }
  }
}

void mpscSpscOrderingEpochUnloadIncompleteAndReentrySafety() {
  // 1) unloadChunkIfEpoch never unloads a newer lifecycle epoch at the same coordinate (P0-1/P1-1).
  {
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    LightService svc(0, 2, opts);
    auto f1 = makeFixtureChunk(0, 0, 0, 2);
    std::uint64_t e1 = 0;
    require(svc.enqueueChunkLight(inputFor(f1), {}, &e1) != 0 && e1 != 0,
            "epoch1 enqueued");
    require(svc.waitIdleForTesting(), "epoch1 settled");
    require(svc.unloadChunkIfEpoch(0, 0, e1), "matching epoch1 unloads");
    auto f2 = makeFixtureChunk(0, 0, 0, 2);
    std::uint64_t e2 = 0;
    require(svc.enqueueChunkLight(inputFor(f2), {}, &e2) != 0 && e2 > e1,
            "epoch2 enqueued with strictly higher epoch");
    require(svc.waitIdleForTesting(), "epoch2 settled");
    require(!svc.unloadChunkIfEpoch(0, 0, e1),
            "stale epoch1 conditional unload must not touch epoch2");
    require(svc.chunkEpoch(0, 0) == e2, "epoch2 remains active after stale unload");
    require(svc.unloadChunkIfEpoch(0, 0, e2), "matching epoch2 unloads");
  }

  // 2) Incomplete chunk (future_light_probe) reports complete == false in LightCompletionResult (P1-4).
  {
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    LightService svc(0, 1, opts);
    auto f = makeFixtureChunk(0, 0, 0, 1);
    setCell(*f, 0, {4, 5, 6},
            BlockState("minecraft:future_light_probe", {{"future", "value"}}));
    auto res = svc.lightChunkAsync(inputFor(f)).get();
    require(res.ok && !res.complete && res.block && !res.block->blockLightComplete,
            "future_light_probe resolves ok=true but complete=false");
  }

  // 3) Per-chunk chunkStatus stays non-pending for settled chunk while an unrelated chunk is busy (P1-7).
  {
    std::mutex gateMtx;
    std::condition_variable gateCv;
    std::atomic<bool> blockNextBatch{false};
    bool enteredBarrier = false;
    bool releaseBarrier = false;
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    opts.beforeLayerForTesting = [&](LightLayer layer) {
      if (layer == LightLayer::Block &&
          blockNextBatch.load(std::memory_order_acquire)) {
        std::unique_lock lk(gateMtx);
        enteredBarrier = true;
        gateCv.notify_all();
        gateCv.wait(lk, [&] { return releaseBarrier; });
      }
    };
    LightService svc(0, 2, opts);
    auto c0 = makeFixtureChunk(0, 0, 0, 2);
    require(svc.submitChunk(inputFor(c0)) != 0, "submit settled (0,0)");
    require(svc.waitIdleForTesting(), "(0,0) settles");
    svc.drainPublished();
    auto st0 = svc.chunkStatus(0, 0);
    require(st0.loaded && !st0.pending && st0.complete, "(0,0) initially complete");

    blockNextBatch.store(true, std::memory_order_release);
    auto farChunk = makeFixtureChunk(50, 0, 0, 2);
    require(svc.submitChunk(inputFor(farChunk)) != 0, "submit unrelated (50,0)");
    {
      std::unique_lock lk(gateMtx);
      require(gateCv.wait_for(lk, std::chrono::seconds(5),
                              [&] { return enteredBarrier; }),
              "worker entered busy batch for unrelated (50,0)");
    }
    const auto stDuringBusy = svc.chunkStatus(0, 0);
    require(stDuringBusy.loaded && !stDuringBusy.pending && stDuringBusy.complete,
            "unrelated busy batch at (50,0) must not mark settled (0,0) pending");
    {
      std::lock_guard lk(gateMtx);
      releaseBarrier = true;
      blockNextBatch.store(false, std::memory_order_release);
    }
    gateCv.notify_all();
    require(svc.waitIdleForTesting(), "unrelated (50,0) finishes");
  }

  // 4) publishCallback re-entering drainPublished() must not self-deadlock (P1-9).
  {
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    LightService svc(0, 1, opts);
    int reentryCount = 0;
    svc.setPublishCallback([&](std::shared_ptr<const LightChunkSnapshot>) {
      ++reentryCount;
      svc.drainPublished();
    });
    auto c = makeFixtureChunk(0, 0, 0, 1);
    require(svc.submitChunk(inputFor(c)) != 0, "submit for callback reentry");
    require(svc.waitIdleForTesting(), "callback reentry fixture settles");
    svc.drainPublished();
    require(reentryCount >= 1, "publishCallback safely re-entered drainPublished()");
  }

  // 5) Calling close() from inside a completion callback on the light worker thread must not self-join/terminate (P1-9).
  {
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    std::promise<bool> done;
    std::promise<void> releaseCallback;
    auto fut = done.get_future();
    auto release = releaseCallback.get_future();
    auto svc = std::make_unique<LightService>(0, 1, opts);
    auto c = makeFixtureChunk(0, 0, 0, 1);
    auto next = inputFor(c);
    require(svc->enqueueChunkLight(
                inputFor(c),
                [&, service = svc.get()](LightService::LightCompletionResult res) {
                  const auto gen = service->submitChunk(std::move(next));
                  const bool flushed = service->flushAndWait(std::chrono::seconds(1));
                  const bool waited = service->waitForChunk(0, 0, gen, std::chrono::seconds(1));
                  service->close();
                  done.set_value(res.ok && gen != 0 && !flushed && !waited);
                  release.wait();
                }) != 0,
            "enqueue callback that calls close()");
    const bool callbackClosed =
        fut.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    std::promise<void> destroyed;
    auto destruction = destroyed.get_future();
    std::jthread owner([svc = std::move(svc), &destroyed]() mutable {
      svc.reset();
      destroyed.set_value();
    });
    const bool joinedCallback =
        destruction.wait_for(std::chrono::milliseconds(100)) ==
        std::future_status::timeout;
    releaseCallback.set_value();
    owner.join();
    require(callbackClosed && fut.get() && joinedCallback,
            "worker waits return false and owner destruction joins the callback");
  }

  // 6) Concurrent SPSC reportBlockCell + MPSC submitChunk linearization stress (P1-3).
  {
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    LightService svc(0, 2, opts);
    auto c0 = makeFixtureChunk(0, 0, 0, 2);
    require(svc.submitChunk(inputFor(c0)) != 0, "initial (0,0) loaded");
    require(svc.waitIdleForTesting(), "initial (0,0) settled");

    svc.pauseForTesting();
    auto reload = inputFor(c0);
    reload.persistedLight.emplace().isLightOn = true;
    std::promise<void> editsQueued;
    auto edited = editsQueued.get_future();
    std::uint64_t reloadGen = 0;
    std::jthread mpscProducer([&]() {
      for (int i = 0; i < 40; ++i)
        (void)svc.submitChunk(reload);
      edited.wait();
      reloadGen = svc.submitChunk(reload);
    });
    const BlockState lamp =
        Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
    const BlockState air = Blocks::AIR.defaultState();
    for (int i = 0; i < 60; ++i) {
      const BlockState state = (i % 2 == 0) ? lamp : air;
      setCell(*c0, 0, {4, 4, 4}, state);
      (void)svc.reportBlockCell({4, 4, 4, state.id()});
    }
    setCell(*c0, 0, {4, 4, 4}, lamp);
    const auto editGen = svc.reportBlockCell({4, 4, 4, lamp.id()});
    editsQueued.set_value();
    mpscProducer.join();
    require(editGen != 0 && reloadGen > editGen,
            "same-coordinate persisted reload queued after final lamp edit");
    svc.resumeForTesting();
    require(svc.flushAndWait(std::chrono::seconds(5)),
            "concurrent SPSC+MPSC flushed");
    svc.drainPublished();
    auto snap = svc.latestLayerChunk(LightLayer::Block, 0, 0);
    require(snap && blockLightAt(snap, 4, 4, 4) == 15,
            "final SPSC lamp edit preserved after concurrent MPSC submissions");
  }
}

void netherRawBrightnessUsesLiveBlockLightAndMushroomSurvival() {
  // S4D-P0-1: In dimensions without skylight (e.g. Nether), combined light reads
  // (rawBrightness / getBrightness / maxLocalRawBrightness) must return live
  // block light with skyLight=0 (matching LevelLightEngine.getRawBrightness when
  // skyEngine == null), rather than returning nullopt when no sky layer exists.
  World nether(netherDimensionType(), 100000, "minecraft:the_nether");
  nether.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      nether.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());

  LightWorkerOptions opts;
  opts.batchWindowMs = 0;
  nether.enableLighting(opts);
  require(nether.lightService() != nullptr &&
              !nether.lightService()->skyLightEnabled(),
          "S4D-P0-1: Nether lighting disables sky light");

  const Pos torchPos{8, 64, 8};
  const Pos brightPos{9, 64, 8}; // torch block light = 13 (>= 13 -> mushroom cannot survive)
  const Pos dimPos{10, 64, 8};   // torch block light = 12 (< 13 -> mushroom survives)
  nether.setBlock(torchPos, Blocks::TORCH.defaultState());
  require(nether.lightService()->waitIdleForTesting(),
          "S4D-P0-1: Nether lighting settles after torch placement");
  nether.drainLightPublications();

  require(nether.rawBrightness(torchPos) == std::optional<int>{14},
          "S4D-P0-1: Nether rawBrightness at torch returns live block light 14");
  require(nether.rawBrightness(brightPos) == std::optional<int>{13},
          "S4D-P0-1: Nether rawBrightness next to torch returns live block light 13");
  require(nether.rawBrightness(dimPos) == std::optional<int>{12},
          "S4D-P0-1: Nether rawBrightness 2 blocks from torch returns live block light 12");
  require(nether.skyBrightness(torchPos) == std::optional<int>{0},
          "S4D-P0-1: Nether skyBrightness returns 0");
  require(nether.getBrightness(brightPos) == 13,
          "S4D-P0-1: Nether getBrightness returns live block light 13");
  require(nether.maxLocalRawBrightness(brightPos, 0) == 13,
          "S4D-P0-1: Nether maxLocalRawBrightness returns live block light 13");

  // MushroomBlock.canSurvive checks getRawBrightness(pos, 0) < 13.
  const BlockState mushroom = Blocks::RED_MUSHROOM.defaultState();
  nether.rawSetBlock(brightPos, mushroom);
  nether.rawSetBlock(dimPos, mushroom);
  require(nether.lightService()->flushAndWait(),
          "S4D-P0-1: flush mushroom placement light update");
  nether.drainLightPublications();
  require(nether.updateFromNeighbourShapes(brightPos, mushroom).isAir(),
          "S4D-P0-1: mushroom at Nether block light 13 cannot survive");
  require(nether.updateFromNeighbourShapes(dimPos, mushroom)
              .is(Blocks::RED_MUSHROOM),
          "S4D-P0-1: mushroom at Nether block light 12 survives");
}

void initialSkylightSkipsAllAirSectionBelowBottomSlab() {
  // S4D-P1-1 (Java 26.1 ChunkSkyLightSources.findLowestSourceY:47-74):
  // On initial skylight computation, when a section hasOnlyAir(), Java resets
  // topState to AIR and skips the section without testing isEdgeOccluded at
  // the section boundary. Thus a dry bottom stone slab at localY=0 (y=16) of
  // section 1 above an all-air section 0 (y=0..15) carries direct skylight 15
  // into section 0 below; whereas if section 0 is non-empty (e.g. a single
  // distant block at (0,0,0)), section 0 is not skipped and the bottom slab's
  // downward occlusion face stops direct skylight at y=16.
  const BlockState bottomSlab = BlockState("minecraft:stone_slab")
                                    .with("type", "bottom")
                                    .with("waterlogged", "false");
  const BlockState stone = Blocks::STONE.defaultState();

  auto setupWorld = [&](World &world, bool makeSection0NonEmpty) {
    world.loadChunk(0, 0);
    // Solid stone floor in section -1 (y = -1) so light stops at y = 0.
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.rawSetBlock({x, -1, z}, stone);
    // Full 16x16 dry bottom stone slab roof at y = 16 (localY = 0 of section 1).
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.rawSetBlock({x, 16, z}, bottomSlab);
    // Leave section 0 (y = 0..15) all-air unless makeSection0NonEmpty is true.
    if (makeSection0NonEmpty)
      world.rawSetBlock({0, 0, 0}, stone);

    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    world.enableLighting(opts);
    require(world.lightService() != nullptr &&
                world.lightService()->waitIdleForTesting(),
            "S4D-P1-1: initial lighting settles");
    world.drainLightPublications();
  };

  {
    World world;
    setupWorld(world, /*makeSection0NonEmpty=*/false);
    require(world.skyBrightness({8, 16, 8}) == std::optional<int>{15},
            "S4D-P1-1: skylight inside dry bottom slab at y=16 is 15");
    require(world.skyBrightness({8, 15, 8}) == std::optional<int>{15},
            "S4D-P1-1: all-air section 0 below dry bottom slab gets direct skylight 15");
    require(world.skyBrightness({8, 0, 8}) == std::optional<int>{15},
            "S4D-P1-1: direct skylight 15 extends through all-air section 0 to y=0");
  }

  {
    World world;
    setupWorld(world, /*makeSection0NonEmpty=*/true);
    require(world.skyBrightness({8, 16, 8}) == std::optional<int>{15},
            "S4D-P1-1: skylight inside dry bottom slab at y=16 is still 15");
    const auto below = world.skyBrightness({8, 15, 8});
    require(below.has_value() && *below < 15,
            "S4D-P1-1: non-empty section 0 is not skipped so bottom slab stops direct skylight at y=16");
  }
}

void gameplayLightReadsBelowBuildLimitAndPadding() {
  // S4D-P2-1 (Java 26.1 LevelLightEngine.java:148-165,
  // SkyLightSectionStorage.java:24-48): gameplay light queries must read the
  // padding light section below minY ([minY - 16, minY - 1]) with skylight
  // inheritance and stored/propagated blocklight, return 0 below minY - 16
  // (y = minY - 17), and preserve skylight 15 above maxY without altering
  // block build-height isLoaded(pos).
  auto setNibble = [](std::array<std::uint8_t, 2048> &layer, int lx, int ly,
                      int lz, std::uint8_t val) {
    const std::size_t idx = lightIndex(lx, ly, lz);
    std::uint8_t &b = layer[idx >> 1];
    if (idx & 1u)
      b = static_cast<std::uint8_t>((b & 0x0Fu) | ((val & 0x0Fu) << 4));
    else
      b = static_cast<std::uint8_t>((b & 0xF0u) | (val & 0x0Fu));
  };

  // 1) Live LightService in default Overworld (minY = -64, maxY = 320).
  {
    World world;
    const int minY = world.minY();
    const int maxY = world.maxY();
    world.loadChunk(0, 0);
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    world.enableLighting(opts);
    require(world.lightService() != nullptr &&
                world.lightService()->waitIdleForTesting(),
            "S4D-P2-1: open-sky Overworld lighting settles");
    world.drainLightPublications();

    // Open sky at y = minY - 1 (-65) and y = minY - 16 (-80) inherits skylight 15.
    for (int y : {minY - 1, minY - 16}) {
      const Pos p{4, y, 4};
      require(!world.isLoaded(p),
              "S4D-P2-1: World::isLoaded(Pos) stays false below minY");
      require(world.skyBrightness(p) == std::optional<int>{15},
              "S4D-P2-1: open-sky skyBrightness is 15 in bottom light section");
      require(world.blockBrightness(p) == std::optional<int>{0},
              "S4D-P2-1: open-sky blockBrightness is 0 in bottom light section");
      require(world.rawBrightness(p) == std::optional<int>{15},
              "S4D-P2-1: open-sky rawBrightness is 15 in bottom light section");
      require(world.getBrightness(p, 0) == 15 &&
                  world.getBrightness(p, 10) == 5,
              "S4D-P2-1: World::getBrightness inherits skylight and applies skyDarken below minY");
      require(world.maxLocalRawBrightness(p, 0) == 15 &&
                  world.maxLocalRawBrightness(p, 10) == 5,
              "S4D-P2-1: maxLocalRawBrightness inherits skylight below minY");
      require(world.canSeeSky(p),
              "S4D-P2-1: canSeeSky is true under open sky in bottom light section");
    }

    // Below the bottom light section (y = minY - 17 = -81):
    // Matches 26.1 SkyLightSectionStorage.getLightValue (SkyLightSectionStorage.java:24-48):
    // open-sky skylight inherits upward to 15 while block light stays 0.
    {
      const Pos tooLow{4, minY - 17, 4};
      require(world.skyBrightness(tooLow) == std::optional<int>{15} &&
                  world.blockBrightness(tooLow) == std::optional<int>{0} &&
                  world.rawBrightness(tooLow) == std::optional<int>{15} &&
                  world.getBrightness(tooLow, 0) == 15 &&
                  world.getBrightness(tooLow, 10) == 5 &&
                  world.maxLocalRawBrightness(tooLow, 0) == 15 &&
                  world.canSeeSky(tooLow),
              "S4D-P2-1: y = minY - 17 inherits open-sky 15 while blocklight stays 0");
    }

    // Above build limit (y = maxY and y = maxY + 16): skylight remains 15.
    for (int y : {maxY, maxY + 16}) {
      const Pos above{4, y, 4};
      require(!world.isLoaded(above),
              "S4D-P2-1: World::isLoaded(Pos) stays false above maxY");
      require(world.skyBrightness(above) == std::optional<int>{15} &&
                  world.rawBrightness(above) == std::optional<int>{15} &&
                  world.getBrightness(above, 0) == 15 &&
                  world.getBrightness(above, 6) == 9 &&
                  world.maxLocalRawBrightness(above, 0) == 15 &&
                  world.canSeeSky(above),
              "S4D-P2-1: sky light remains 15 above build limit");
    }

    // Roof at y = minY with a lit lamp at (8, minY, 8) and another at (8, maxY - 1, 8):
    // skylight below roof drops to 0 while blocklight propagates into bottom/top padding.
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.rawSetBlock({x, minY, z}, Blocks::STONE.defaultState());
    const BlockState litLamp =
        Blocks::REDSTONE_LAMP.defaultState().with("lit", "true");
    world.rawSetBlock({8, minY, 8}, litLamp);
    world.rawSetBlock({8, maxY - 1, 8}, litLamp);
    require(world.lightService()->waitIdleForTesting(),
            "S4D-P2-1: roofed + lamp lighting settles");
    world.drainLightPublications();

    const Pos belowLamp{8, minY - 1, 8};
    const Pos deepBelowLamp{8, minY - 14, 8};
    const Pos bottomCorner{8, minY - 16, 8};
    const Pos belowBottom{8, minY - 17, 8};
    require(world.skyBrightness(belowLamp) == std::optional<int>{0} &&
                world.blockBrightness(belowLamp) == std::optional<int>{14} &&
                world.rawBrightness(belowLamp) == std::optional<int>{14} &&
                world.getBrightness(belowLamp, 0) == 14 &&
                world.maxLocalRawBrightness(belowLamp, 0) == 14,
            "S4D-P2-1: propagated blocklight 14 readable at y = minY - 1");
    require(world.blockBrightness(deepBelowLamp) == std::optional<int>{1} &&
                world.getBrightness(deepBelowLamp, 0) == 1,
            "S4D-P2-1: propagated blocklight 1 readable at y = minY - 14");
    require(world.skyBrightness(bottomCorner) == std::optional<int>{0} &&
                world.blockBrightness(bottomCorner) == std::optional<int>{0} &&
                world.getBrightness(bottomCorner, 0) == 0,
            "S4D-P2-1: roofed column at y = minY - 16 reads 0 when out of lamp range");
    require(world.blockBrightness(belowBottom) == std::optional<int>{0} &&
                world.skyBrightness(belowBottom) == std::optional<int>{0} &&
                world.getBrightness(belowBottom, 0) == 0,
            "S4D-P2-1: roofed column at y = minY - 17 inherits skylight 0 and blocklight 0");

    const Pos aboveLamp{8, maxY, 8};
    require(world.blockBrightness(aboveLamp) == std::optional<int>{14} &&
                world.skyBrightness(aboveLamp) == std::optional<int>{15} &&
                world.getBrightness(aboveLamp, 15) == 14,
            "S4D-P2-1: top padding at y = maxY reads both blocklight 14 and skylight 15");
    require(world.blockBrightness({8, maxY + 16, 8}) == std::optional<int>{0} &&
                world.skyBrightness({8, maxY + 16, 8}) == std::optional<int>{15} &&
                world.getBrightness({8, maxY + 16, 8}, 0) == 15,
            "S4D-P2-1: y = maxY + 16 has blocklight 0 and skylight 15");
  }

  // 2) Stored blocklight directly at y = minY - 16 and y = minY - 1 in bottom
  //    light section (minSectionY - 1), verified on BOTH persisted fallback
  //    and live LightService after persisted import.
  {
    World world;
    const int minY = world.minY();
    world.loadChunk(0, 0);

    PersistedChunkLight saved;
    saved.isLightOn = true;
    PersistedLightSection bottomPad;
    bottomPad.sectionY = (minY >> 4) - 1;
    bottomPad.blockLight.emplace().fill(0);
    setNibble(*bottomPad.blockLight, 2, 0, 2, 9);   // y = minY - 16
    setNibble(*bottomPad.blockLight, 2, 15, 2, 11); // y = minY - 1
    saved.sections.push_back(std::move(bottomPad));
    world.setChunkPersistedLight(0, 0, std::move(saved));

    const Pos atMinMinus16{2, minY - 16, 2};
    const Pos atMinMinus1{2, minY - 1, 2};
    const Pos atMinMinus17{2, minY - 17, 2};

    // Persisted fallback (before LightService is enabled):
    require(world.blockBrightness(atMinMinus16) == std::optional<int>{9} &&
                world.skyBrightness(atMinMinus16) == std::optional<int>{15} &&
                world.rawBrightness(atMinMinus16) == std::optional<int>{15} &&
                world.maxLocalRawBrightness(atMinMinus16, 15) == 9,
            "S4D-P2-1: persisted fallback reads stored blocklight 9 and inherited sky 15 at y = minY - 16");
    require(world.blockBrightness(atMinMinus1) == std::optional<int>{11} &&
                world.skyBrightness(atMinMinus1) == std::optional<int>{15} &&
                world.maxLocalRawBrightness(atMinMinus1, 15) == 11,
            "S4D-P2-1: persisted fallback reads stored blocklight 11 and inherited sky 15 at y = minY - 1");
    require(world.blockBrightness(atMinMinus17) == std::optional<int>{0} &&
                world.skyBrightness(atMinMinus17) == std::optional<int>{15} &&
                world.rawBrightness(atMinMinus17) == std::optional<int>{15},
            "S4D-P2-1: persisted fallback inherits open-sky 15 and blocklight 0 at y = minY - 17");

    // Live LightService after importing persisted light:
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    world.enableLighting(opts);
    require(world.lightService() != nullptr &&
                world.lightService()->waitIdleForTesting(),
            "S4D-P2-1: persisted light import settles");
    world.drainLightPublications();

    require(world.blockBrightness(atMinMinus16) == std::optional<int>{9} &&
                world.skyBrightness(atMinMinus16) == std::optional<int>{15} &&
                world.getBrightness(atMinMinus16, 0) == 15 &&
                world.getBrightness(atMinMinus16, 15) == 9 &&
                world.maxLocalRawBrightness(atMinMinus16, 15) == 9,
            "S4D-P2-1: live LightService reads stored blocklight 9 and inherited sky 15 at y = minY - 16");
    require(world.blockBrightness(atMinMinus1) == std::optional<int>{11} &&
                world.skyBrightness(atMinMinus1) == std::optional<int>{15} &&
                world.getBrightness(atMinMinus1, 15) == 11,
            "S4D-P2-1: live LightService reads stored blocklight 11 and inherited sky 15 at y = minY - 1");
    require(world.blockBrightness(atMinMinus17) == std::optional<int>{0} &&
                world.skyBrightness(atMinMinus17) == std::optional<int>{15} &&
                world.rawBrightness(atMinMinus17) == std::optional<int>{15} &&
                world.getBrightness(atMinMinus17, 0) == 15 &&
                world.getBrightness(atMinMinus17, 15) == 0,
            "S4D-P2-1: live LightService inherits open-sky 15 and blocklight 0 at y = minY - 17");
  }

  // 2b) Stored explicit skylight in bottom light section (minSectionY - 1) at
  //     localY = 0 is inherited downward to y < minY - 16 (y = minY - 17 and
  //     minY - 40) on both persisted fallback and live LightService.
  {
    World world;
    const int minY = world.minY();
    world.loadChunk(0, 0);

    PersistedChunkLight saved;
    saved.isLightOn = true;
    PersistedLightSection bottomPad;
    bottomPad.sectionY = (minY >> 4) - 1;
    bottomPad.skyLight.emplace().fill(0);
    setNibble(*bottomPad.skyLight, 3, 0, 3, 7);  // bottom plane y = minY - 16
    setNibble(*bottomPad.skyLight, 3, 15, 3, 12); // top plane y = minY - 1
    saved.sections.push_back(std::move(bottomPad));
    world.setChunkPersistedLight(0, 0, std::move(saved));

    const Pos below17{3, minY - 17, 3};
    const Pos below40{3, minY - 40, 3};
    require(world.skyBrightness(below17) == std::optional<int>{7} &&
                world.blockBrightness(below17) == std::optional<int>{0} &&
                world.skyBrightness(below40) == std::optional<int>{7},
            "S4D-P2-1: persisted fallback inherits bottom-plane skylight 7 below minY - 16");

    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    world.enableLighting(opts);
    require(world.lightService() != nullptr &&
                world.lightService()->waitIdleForTesting(),
            "S4D-P2-1: stored bottom-plane skylight settles");
    world.drainLightPublications();

    require(world.skyBrightness(below17) == std::optional<int>{7} &&
                world.blockBrightness(below17) == std::optional<int>{0} &&
                world.skyBrightness(below40) == std::optional<int>{7},
            "S4D-P2-1: live LightService inherits bottom-plane skylight 7 below minY - 16");
  }

  // 3) No-skylight dimension (Nether, minY = 0, maxY = 256): skylight stays 0
  //    everywhere while bottom-padding blocklight still reads cleanly.
  {
    World nether(netherDimensionType(), 100000, "minecraft:the_nether");
    nether.loadChunk(0, 0);
    nether.rawSetBlock({8, 0, 8},
                       Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    nether.enableLighting(opts);
    require(nether.lightService() != nullptr &&
                nether.lightService()->waitIdleForTesting(),
            "S4D-P2-1: Nether lighting settles");
    nether.drainLightPublications();

    require(nether.skyBrightness({8, -1, 8}) == std::optional<int>{0} &&
                nether.skyBrightness({8, 256, 8}) == std::optional<int>{0} &&
                nether.skyBrightness({8, 272, 8}) == std::optional<int>{0} &&
                nether.getBrightness({8, 256, 8}, 0) == 0 &&
                nether.getBrightness({8, 272, 8}, 0) == 0,
            "S4D-P2-1: Nether skylight stays 0 below minY and above maxY");
    require(nether.blockBrightness({8, -1, 8}) == std::optional<int>{14} &&
                nether.rawBrightness({8, -1, 8}) == std::optional<int>{14} &&
                nether.getBrightness({8, -1, 8}, 0) == 14 &&
                nether.getBrightness({8, -17, 8}, 0) == 0,
            "S4D-P2-1: Nether reads bottom-padding blocklight at y = -1 and 0 at y = -17");
  }
}

int main(int argc, char **argv) {
  try {
    require(argc == 2, "light_tests needs assets/light26_1");
    runTest(dataLayerLayout);
    runTest(sectionRangesAndSnapshots);
    runTest(opticalMetadata);
    opticalAssetCoverage(argv[1]);
    runTest(workerPublicationAndInvalidation);
    runTest(publicationBatchVisibility);
    runTest(coalescedProtocolDeltaIsCumulative);
    runTest(workerQueueAndClose);
    runTest(recoverableChangesAndBoundedPublication);
    runTest(ownedCellQueueGrowthAndWakeup);
    runTest(ownedCellLifecycleRejectsReloadStaleWork);
    runTest(growableResultQueueHandsOffBurst);
    runTest(segmentedQueuesPreserveConcurrentLifecycle);
    runTest(rawSubmissionAndGeometryMirror);
    runTest(authoritativeRefreshOutranksQueuedCells);
    runTest(wideWorldInputsRemainOwned);
    runTest(blockLightPropagation);
    runTest(skyLightPropagation);
    runTest(skyLayerIndexAndMissingInheritance);
    runTest(incrementalSkyColumnSources);
    runTest(splitLightWorkerParityAndIsolation);
    runTest(independentMutableLayerPublication);
    runTest(worldBrightnessComposesSeparateLayers);
    runTest(blockLightStaleAndAuthoritativeRefresh);
    runTest(blockLightVerticalPadding);
    runTest(crossBatchPublicationOrdering);
    runTest(negativeChunkFirstInBatch);
    runTest(blockLightBoundariesAndEpochs);
    runTest(directionalShapeOcclusion);
    runTest(incompleteMetadataIsExplicit);
    runTest(destructorClosesWorker);
    runTest(frozenWorldDrainsLightResults);
    runTest(worldHooks);
    runTest(worldLifecycleQueueGrowthIsLossless);
    runTest(pausedWorldRecoveryAndImport);
    runTest(persistedLightReuseNeighborPropagationAndStatus);
    runTest(persistedNeighborsSkipRedundantSeedingAndEditPropagates);
    runTest(lowMemoryDirectLightParityAndConcurrency);
    runTest(occlusionShapeIdTableMatchesProperties);
    runTest(unloadedChunksShrinkHistoricalVersionMapsAndAdvanceEpoch);
    runTest(persistedChunkPropagatedFromNeighborPropagatesToNextPersistedNeighbor);
    runTest(explicitReusedEpochRejectsStalePreviousLifecycleSnapshots);
    runTest(sameBatchPersistedNeighborReseedsWhenPersistedChunkLeavesPersistedSet);
    runTest(mpscEnqueueLightCallbackAndFuture);
    runTest(skyLightLateNeighborExpandsRoofedStorageOrderParity);
    runTest(mpscSpscOrderingEpochUnloadIncompleteAndReentrySafety);
    runTest(netherRawBrightnessUsesLiveBlockLightAndMushroomSurvival);
    runTest(initialSkylightSkipsAllAirSectionBelowBottomSlab);
    runTest(gameplayLightReadsBelowBuildLimitAndPadding);
    std::cout << "light tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "light test failure: " << error.what() << '\n';
    return 1;
  }
}
