#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/chunk/chunk_section.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/light/service.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

nbt::Tag num(std::uint8_t type, std::int64_t value) {
  return nbt::Tag::makeIntKind(type, value);
}

nbt::Tag str(std::string value) { return nbt::Tag::makeString(std::move(value)); }

nbt::Tag nbtList(std::uint8_t elemType, std::vector<nbt::Tag> items) {
  return nbt::Tag::makeList(elemType, std::move(items));
}

class MemTerrainStore final : public RawChunkStore {
public:
  StoreReadResult readChunk(const ChunkTicketPos &position) override {
    std::lock_guard lock(mutex_);
    auto it = chunks_.find(position);
    if (it == chunks_.end())
      return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
    return {StoreReadStatus::Found, it->second, {}, std::nullopt};
  }

  StoreWriteResult writeChunk(const ChunkTicketPos &position,
                              std::span<const std::uint8_t> bytes,
                              int) override {
    std::lock_guard lock(mutex_);
    chunks_[position].assign(bytes.begin(), bytes.end());
    ++writes_;
    return {true, false, {}};
  }

  void setPayload(const ChunkTicketPos &position,
                  std::vector<std::uint8_t> bytes) {
    std::lock_guard lock(mutex_);
    chunks_[position] = std::move(bytes);
  }

  std::optional<std::vector<std::uint8_t>>
  payload(const ChunkTicketPos &position) const {
    std::lock_guard lock(mutex_);
    auto it = chunks_.find(position);
    if (it == chunks_.end())
      return std::nullopt;
    return it->second;
  }

  int writes() const {
    std::lock_guard lock(mutex_);
    return writes_;
  }

private:
  mutable std::mutex mutex_;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> chunks_;
  int writes_ = 0;
};

class MemEntityStore final : public RawEntityStore {
public:
  StoreReadResult readEntities(const ChunkTicketPos &position) override {
    std::lock_guard lock(mutex_);
    auto it = chunks_.find(position);
    if (it == chunks_.end())
      return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
    return {StoreReadStatus::Found, it->second, {}, std::nullopt};
  }

  StoreWriteResult writeEntities(const ChunkTicketPos &position,
                                 std::span<const std::uint8_t> bytes,
                                 int) override {
    std::lock_guard lock(mutex_);
    chunks_[position].assign(bytes.begin(), bytes.end());
    ++writes_;
    return {true, false, {}};
  }

  std::optional<std::vector<std::uint8_t>>
  payload(const ChunkTicketPos &position) const {
    std::lock_guard lock(mutex_);
    auto it = chunks_.find(position);
    if (it == chunks_.end())
      return std::nullopt;
    return it->second;
  }

private:
  mutable std::mutex mutex_;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> chunks_;
  int writes_ = 0;
};

template <class Pred>
bool waitUntil(WorldChunkManager &manager, World &world, Pred &&pred,
               std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    manager.pump();
    world.drainLightPublications();
    if (pred())
      return true;
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

void testAudit3LightConcurrencyAndAtomicRef() {
  // 1) SectionStoragePacked::atomicSetIndexAt + concurrent atomic_ref acquire reads.
  SectionStoragePacked<4> storage;
  storage.paletteSize = 16;
  for (std::uint16_t i = 0; i < 16; ++i)
    storage.palette[i] = i + 1;
  std::atomic<bool> stop{false};
  std::atomic<bool> badRead{false};

  std::thread reader([&] {
    while (!stop.load(std::memory_order_acquire)) {
      for (std::size_t cell = 0; cell < 64; ++cell) {
        const std::size_t word = cell >> SectionStoragePacked<4>::kLog2PerWord;
        const std::size_t shift =
            (cell & (SectionStoragePacked<4>::kPerWord - 1))
            << SectionStoragePacked<4>::kLog2Bits;
        const std::uint64_t w =
            std::atomic_ref<std::uint64_t>(storage.words[word])
                .load(std::memory_order_acquire);
        const std::uint16_t idx = static_cast<std::uint16_t>(
            (w >> shift) & SectionStoragePacked<4>::kMask);
        if (idx > 15) {
          badRead.store(true, std::memory_order_release);
          return;
        }
      }
    }
  });

  for (int iter = 0; iter < 5000; ++iter) {
    const std::uint16_t val = static_cast<std::uint16_t>(iter & 15);
    for (std::size_t cell = 0; cell < 64; ++cell)
      storage.atomicSetIndexAt(cell, val);
  }
  stop.store(true, std::memory_order_release);
  reader.join();
  require(!badRead.load(std::memory_order_acquire),
          "atomicSetIndexAt concurrent acquire reads never see out-of-range indices");
  for (std::size_t cell = 0; cell < 64; ++cell) {
    require(storage.indexAt(cell) == static_cast<std::uint16_t>(4999 & 15),
            "atomicSetIndexAt preserves exact final packed value");
  }

  // 2) Live World + LightService worker direct chunk section reading while
  // BlockSection storage grows across 4-bit -> 5-bit -> 6-bit palette resizes.
  World world(-64, 320);
  LightWorkerOptions lightOpts;
  lightOpts.batchWindowMs = 0;
  world.enableLighting(lightOpts);
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      world.loadChunk(cx, cz);

  const std::array<BlockState, 20> paletteStates{
      Blocks::STONE.defaultState(),
      Blocks::GRANITE.defaultState(),
      Blocks::DIORITE.defaultState(),
      Blocks::ANDESITE.defaultState(),
      Blocks::COBBLESTONE.defaultState(),
      Blocks::OAK_PLANKS.defaultState(),
      Blocks::SPRUCE_PLANKS.defaultState(),
      Blocks::BIRCH_PLANKS.defaultState(),
      Blocks::OAK_LOG.defaultState(),
      Blocks::GLASS.defaultState(),
      Blocks::GOLD_BLOCK.defaultState(),
      Blocks::IRON_BLOCK.defaultState(),
      Blocks::BRICKS.defaultState(),
      Blocks::OBSIDIAN.defaultState(),
      Blocks::DIAMOND_BLOCK.defaultState(),
      Blocks::EMERALD_BLOCK.defaultState(),
      Blocks::REDSTONE_BLOCK.defaultState(),
      Blocks::GLOWSTONE.defaultState(),
      Blocks::TORCH.defaultState(),
      Blocks::AIR.defaultState(),
  };

  for (int round = 0; round < 3; ++round) {
    for (std::size_t i = 0; i < paletteStates.size(); ++i) {
      const int x = static_cast<int>(i & 15);
      const int y = 64 + static_cast<int>(i / 16) + round * 2;
      world.setBlock({x, y, 4}, paletteStates[i], 3);
    }
    world.tick(true);
    world.drainLightPublications();
  }
  require(world.lightService() &&
              world.lightService()->flushAndWait(std::chrono::seconds(5)),
          "live chunk resize + LightService direct worker read finishes cleanly");
  world.drainLightPublications();
}

void testAudit5PlayerPreservationAndTickUnloadReentrancy() {
  auto makeBlankChunk = [](const ChunkTicketPos &p) {
    nbt::RootTag root{"Level", nbt::Tag::makeCompound()};
    root.value.put("DataVersion", num(3, 4786));
    root.value.put("xPos", num(3, p.x));
    root.value.put("zPos", num(3, p.z));
    root.value.put("yPos", num(3, -4));
    root.value.put("Status", str("minecraft:full"));
    root.value.put("isLightOn", num(1, 1));
    root.value.put("sections", nbtList(10, {}));
    return terrain::encodeChunkNbt(root);
  };

  // 1) removeManagedChunk (via WorldChunkManager eviction) leaves ServerPlayer
  // intact in World::entities & playerGrid_ while detaching non-player entities.
  {
    auto terrain = std::make_shared<MemTerrainStore>();
    auto entityStore = std::make_shared<MemEntityStore>();
    const ChunkTicketPos pos{0, 0};
    terrain->setPayload(pos, makeBlankChunk(pos));

    World world(-64, 320);
    WorldChunkManager manager(world, terrain, 2, 4, {}, entityStore);
    manager.setForced(pos, true);
    require(waitUntil(manager, world,
                      [&] { return world.isChunkLoaded(0, 0); }),
            "chunk {0,0} installs for player preservation check");

    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{8.5, 64.0, 8.5}, "ManagedSurvivor");
    world.addEntity(player);
    auto groundItem = std::make_shared<ItemEntity>(
        world, Vec3{4.5, 64.0, 4.5}, itemStack("minecraft:diamond", 1));
    world.addEntity(groundItem);
    world.tick(true);

    std::size_t playersSeenBefore = 0;
    world.forEachNonSpectatorPlayer([&](Entity &e) {
      if (&e == player.get())
        ++playersSeenBefore;
    });
    require(playersSeenBefore == 1 && world.entities.size() == 2,
            "player and item entity are registered before unload");

    manager.setForced(pos, false);
    require(waitUntil(manager, world,
                      [&] {
                        manager.serverTick(true, true);
                        return !world.isChunkLoaded(0, 0);
                      }),
            "chunk (0, 0) evicts via WorldChunkManager while ServerPlayer is inside");
    require(!player->isRemoved(), "ServerPlayer must NOT be marked removed");
    require(world.entities.size() == 1 && world.entities[0].get() == player.get(),
            "World::entities must retain only ServerPlayer and erase non-players");

    world.tick(true);
    std::size_t playersSeenAfter = 0;
    world.forEachNonSpectatorPlayer([&](Entity &e) {
      if (&e == player.get())
        ++playersSeenAfter;
    });
    require(playersSeenAfter == 1,
            "playerGrid_ must retain intact ServerPlayer with zero dangling entry");
    require(manager.close().complete, "player preservation manager closes");
  }

  // 2) Re-entrant chunk unload via manager.setForced(false)+pump() inside
  // tickEntities() (MinecartTNT explosionObserver) AND blockEntityTicker must
  // NOT unload while active tick iteration runs, and isHandlingTick() stays false
  // inside blockEntityTicker.
  {
    auto terrain = std::make_shared<MemTerrainStore>();
    auto entityStore = std::make_shared<MemEntityStore>();
    for (int cx = -2; cx <= 2; ++cx)
      for (int cz = -2; cz <= 2; ++cz)
        terrain->setPayload({cx, cz}, makeBlankChunk({cx, cz}));
    const ChunkTicketPos targetUnload{6, 0};
    terrain->setPayload(targetUnload, makeBlankChunk(targetUnload));

    World world(-64, 320);
    WorldChunkManager manager(world, terrain, 2, 4, {}, entityStore);
    manager.setPlayer(1, true, {0, 0});
    manager.setForced(targetUnload, true);
    require(waitUntil(manager, world,
                      [&] {
                        return world.isChunkLoaded(0, 0) &&
                               world.isChunkLoaded(targetUnload.x, targetUnload.z) &&
                               manager.tickReadiness({0, 0}).entityTicking;
                      }),
            "chunks (0,0) and (6,0) install and (0,0) becomes entity-ticking");

    bool triedDuringEntityTick = false;
    bool chunkStillLoadedInEntityTick = false;
    world.observers().explosionObserver = [&](Vec3, float, int) {
      triedDuringEntityTick = true;
      manager.setForced(targetUnload, false);
      manager.pump();
      chunkStillLoadedInEntityTick =
          world.isChunkLoaded(targetUnload.x, targetUnload.z);
    };

    bool sawBlockEntityTicker = false;
    bool handlingTickInBeTicker = true;
    bool chunkStillLoadedInBeTicker = false;
    world.observers().blockEntityTicker = [&](World &w) {
      sawBlockEntityTicker = true;
      handlingTickInBeTicker = w.isHandlingTick();
      manager.pump();
      chunkStillLoadedInBeTicker =
          w.isChunkLoaded(targetUnload.x, targetUnload.z);
    };

    auto cart = std::make_shared<MinecartTNT>(world, Vec3{8.5, 64.0, 8.5});
    cart->fuse = 0;
    world.addEntity(cart);

    world.tick(true);
    require(triedDuringEntityTick,
            "MinecartTNT tick fired explosion inside tickEntities()");
    require(chunkStillLoadedInEntityTick,
            "target chunk must NOT unload re-entrantly during tickEntities()");
    require(sawBlockEntityTicker,
            "blockEntityTicker observer ran during World::tick");
    require(!handlingTickInBeTicker,
            "World::isHandlingTick() must remain false during blockEntityTicker");
    require(chunkStillLoadedInBeTicker,
            "target chunk must NOT unload re-entrantly during blockEntityTicker");

    require(waitUntil(manager, world,
                      [&] {
                        manager.serverTick(true, true);
                        return !world.isChunkLoaded(targetUnload.x, targetUnload.z);
                      }),
            "target chunk unloads cleanly after World::tick completes");
    require(manager.close().complete, "re-entrancy test manager closes");
  }
}

void testAudit6ExplosionReentrancy() {
  World world(-64, 320);
  for (int cx = -2; cx <= 2; ++cx)
    for (int cz = -2; cz <= 2; ++cz)
      world.loadChunk(cx, cz);

  const BlockState dirt = Blocks::DIRT.defaultState();
  // Outer blast at {0.5, 64.5, 0.5} r=2.0 (max ray < 3.3, entity reach = 4.0):
  // - outerOnly {-1, 64, 0} (dist=1.0 from outer; dist=4.5 from cart1)
  // - midOuter  {-1, 64, 1} (dist=1.41 from outer; dist=4.61 from cart1)
  // - cart1 at {4.0, 64.5, 0.5} r=2.5 (max ray < 4.3, entity reach = 5.0)
  // Inner cart1 blast hits:
  // - innerOnly {4, 64, 2} (dist=2.06 from cart1; >4.3 from outer & cart2)
  // - cart2 at {8.5, 64.5, 0.5} r=2.0 (max ray < 3.3)
  // Inner cart2 blast hits:
  // - deepInnerOnly {9, 64, 0} (dist=1.0 from cart2)
  const Pos outerOnly{-1, 64, 0};
  const Pos midOuter{-1, 64, 1};
  const Pos innerOnly{4, 64, 2};
  const Pos deepInnerOnly{9, 64, 0};
  world.setBlock(outerOnly, dirt, 3);
  world.setBlock(midOuter, dirt, 3);
  world.setBlock(innerOnly, dirt, 3);
  world.setBlock(deepInnerOnly, dirt, 3);

  auto cart1 = std::make_shared<MinecartTNT>(world, Vec3{4.0, 64.5, 0.5});
  cart1->explosionPowerBase = 2.5f;
  cart1->explosionSpeedFactor = 0.0f;
  auto cart2 = std::make_shared<MinecartTNT>(world, Vec3{8.5, 64.5, 0.5});
  cart2->explosionPowerBase = 2.0f;
  cart2->explosionSpeedFactor = 0.0f;
  world.addEntity(cart1);
  world.addEntity(cart2);

  const ExplosionResult outerRes = world.explode(
      nullptr, Vec3{0.5, 64.5, 0.5}, 2.0f, false, nullptr,
      ExplosionInteraction::Tnt);
  require(outerRes.blockCount == 2,
          "outer explosion must keep its exact 2 own toBlow targets, got " +
              std::to_string(outerRes.blockCount));
  require(world.getBlock(outerOnly).isAir(),
          "outerOnly block {-1, 64, 0} must be destroyed by outer explosion");
  require(world.getBlock(midOuter).isAir(),
          "midOuter block {-1, 64, 1} must be destroyed by outer explosion");
  require(world.getBlock(innerOnly).isAir(),
          "innerOnly block {4, 64, 2} must be destroyed by inner MinecartTNT explosion");
  require(world.getBlock(deepInnerOnly).isAir(),
          "deepInnerOnly block {9, 64, 0} must be destroyed by 2nd nested MinecartTNT explosion");
}

void testAudit7MinecartsAndItemComponentsPersistence(
    const std::filesystem::path &scratch) {
  (void)scratch;
  auto terrain = std::make_shared<MemTerrainStore>();
  auto entityStore = std::make_shared<MemEntityStore>();
  const ChunkTicketPos pos{0, 0};

  // Blank empty terrain chunk with yPos=-4 so installLoaded succeeds from store.
  {
    nbt::RootTag root{"Level", nbt::Tag::makeCompound()};
    root.value.put("DataVersion", num(3, 4786));
    root.value.put("xPos", num(3, 0));
    root.value.put("zPos", num(3, 0));
    root.value.put("yPos", num(3, -4));
    root.value.put("Status", str("minecraft:full"));
    root.value.put("isLightOn", num(1, 1));
    root.value.put("sections", nbtList(10, {}));
    terrain->setPayload(pos, terrain::encodeChunkNbt(root));
  }

  ItemStack sword = itemStack("minecraft:diamond_sword", 1);
  {
    auto comp = std::make_shared<ItemComponentData>();
    comp->enchantments["minecraft:sharpness"] = 5;
    comp->customName = "Excalibur";
    comp->damage = 12;
    comp->unbreakable = true;
    comp->extraComponents["minecraft:custom_model_data"] = nbt::Tag::makeInt(7);
    sword.components = std::move(comp);
  }

  ItemStack shulker = itemStack("minecraft:shulker_box", 1);
  {
    auto comp = std::make_shared<ItemComponentData>();
    comp->customName = "LootBox";
    comp->containerItems.push_back(itemStack("minecraft:emerald", 3));
    shulker.components = std::move(comp);
  }

  ItemStack potion = itemStack("minecraft:potion", 1);
  {
    auto comp = std::make_shared<ItemComponentData>();
    comp->potionId = "minecraft:strong_healing";
    potion.components = std::move(comp);
  }

  ItemStack book = itemStack("minecraft:written_book", 1);
  {
    auto comp = std::make_shared<ItemComponentData>();
    comp->writtenBookContent = WrittenBookContent{
        "Audit Book", "Tuff", 1, {"Page one text"}, true};
    book.components = std::move(comp);
  }

  std::vector<nbt::Tag> importedEntities;

  {
    World world(-64, 320);
    WorldChunkManager manager(world, terrain, 2, 10, {}, entityStore);
    manager.setForced(pos, true);
    require(waitUntil(manager, world,
                      [&] { return world.isChunkLoaded(0, 0); }),
            "chunk {0,0} installs for entity persistence test");

    auto chestCart =
        std::make_shared<MinecartChest>(world, Vec3{2.5, 64.0, 2.5});
    chestCart->setContainerItem(0, sword);
    chestCart->setContainerItem(5, shulker);
    world.addEntity(chestCart);

    auto hopperCart =
        std::make_shared<MinecartHopper>(world, Vec3{4.5, 64.0, 2.5});
    hopperCart->enabled = false;
    hopperCart->setContainerItem(2, itemStack("minecraft:diamond", 4));
    world.addEntity(hopperCart);

    auto tntCart = std::make_shared<MinecartTNT>(world, Vec3{6.5, 64.0, 2.5});
    tntCart->fuse = 37;
    tntCart->explosionPowerBase = 5.25f;
    world.addEntity(tntCart);

    auto furnaceCart =
        std::make_shared<MinecartFurnace>(world, Vec3{8.5, 64.0, 2.5});
    furnaceCart->fuel = 950;
    furnaceCart->pushForce = {0.25, 0.0, -0.5};
    world.addEntity(furnaceCart);

    auto swordItem =
        std::make_shared<ItemEntity>(world, Vec3{10.5, 64.0, 2.5}, sword);
    auto shulkerItem =
        std::make_shared<ItemEntity>(world, Vec3{11.5, 64.0, 2.5}, shulker);
    auto potionItem =
        std::make_shared<ItemEntity>(world, Vec3{12.5, 64.0, 2.5}, potion);
    auto bookItem =
        std::make_shared<ItemEntity>(world, Vec3{13.5, 64.0, 2.5}, book);
    world.addEntity(swordItem);
    world.addEntity(shulkerItem);
    world.addEntity(potionItem);
    world.addEntity(bookItem);

    for (const auto &e : world.entities) {
      std::string err;
      nbt::Tag t = entity_codec::encodeEntityNbt(*e, err);
      require(!t.isEnd(), "encodeEntityNbt fixture succeeded: " + err);
      importedEntities.push_back(std::move(t));
    }

    const auto shutdown = manager.close();
    require(shutdown.complete && shutdown.unsavedChunks.empty(),
            "WorldChunkManager::close saves all 4 minecarts & 4 component items");
  }

  // Verify raw Entity Chunk bytes kept exact minecart IDs and item components.
  {
    const auto bytes = entityStore->payload(pos);
    require(bytes.has_value(), "entity chunk payload was written");
    const auto decoded = entity_codec::decodeEntityChunk(*bytes);
    require(decoded.status == entity_codec::DecodeStatus::Ok &&
                decoded.records.size() == 8,
            "all 8 entities survive decodeEntityChunk without Unsupported");
  }

  // Reload into a brand new World + WorldChunkManager.
  {
    World reloaded(-64, 320);
    WorldChunkManager manager(reloaded, terrain, 2, 10, {}, entityStore);
    manager.setForced(pos, true);
    require(waitUntil(manager, reloaded,
                      [&] {
                        return reloaded.isChunkLoaded(0, 0) &&
                               reloaded.entities.size() == 8;
                      }),
            "all 8 entities reload into fresh World");

    const MinecartChest *chest = nullptr;
    const MinecartHopper *hopper = nullptr;
    const MinecartTNT *tnt = nullptr;
    const MinecartFurnace *furnace = nullptr;
    const ItemEntity *gotSword = nullptr;
    const ItemEntity *gotShulker = nullptr;
    const ItemEntity *gotPotion = nullptr;
    const ItemEntity *gotBook = nullptr;

    for (const auto &e : reloaded.entities) {
      if (const auto *c = dynamic_cast<const MinecartChest *>(e.get()))
        chest = c;
      else if (const auto *h = dynamic_cast<const MinecartHopper *>(e.get()))
        hopper = h;
      else if (const auto *t = dynamic_cast<const MinecartTNT *>(e.get()))
        tnt = t;
      else if (const auto *f = dynamic_cast<const MinecartFurnace *>(e.get()))
        furnace = f;
      else if (const auto *it = dynamic_cast<const ItemEntity *>(e.get())) {
        if (it->item.is("minecraft:diamond_sword"))
          gotSword = it;
        else if (it->item.is("minecraft:shulker_box"))
          gotShulker = it;
        else if (it->item.is("minecraft:potion"))
          gotPotion = it;
        else if (it->item.is("minecraft:written_book"))
          gotBook = it;
      }
    }

    require(chest != nullptr, "MinecartChest preserved its exact subclass");
    require(chest->getContainerItem(0).is("minecraft:diamond_sword") &&
                chest->getContainerItem(0).enchantmentLevel("minecraft:sharpness") == 5 &&
                chest->getContainerItem(0).components &&
                chest->getContainerItem(0).components->customName == "Excalibur",
            "MinecartChest preserved enchanted/named sword");
    require(chest->getContainerItem(5).is("minecraft:shulker_box") &&
                chest->getContainerItem(5).components &&
                chest->getContainerItem(5).components->containerItems.size() == 1 &&
                chest->getContainerItem(5).components->containerItems[0].count == 3,
            "MinecartChest preserved nested shulker contents");

    require(hopper != nullptr, "MinecartHopper preserved its exact subclass");
    require(!hopper->enabled &&
                hopper->getContainerItem(2).is("minecraft:diamond") &&
                hopper->getContainerItem(2).count == 4,
            "MinecartHopper preserved enabled=false and inventory");

    require(tnt != nullptr, "MinecartTNT preserved its exact subclass");
    require(tnt->fuse == 37 && std::abs(tnt->explosionPowerBase - 5.25f) < 1.0e-5f,
            "MinecartTNT preserved fuse and explosionPowerBase");

    require(furnace != nullptr, "MinecartFurnace preserved its exact subclass");
    require(furnace->fuel == 950 &&
                std::abs(furnace->pushForce.x - 0.25) < 1.0e-9 &&
                std::abs(furnace->pushForce.z - (-0.5)) < 1.0e-9,
            "MinecartFurnace preserved fuel and pushForce");

    require(gotSword && gotSword->item.components &&
                gotSword->item.enchantmentLevel("minecraft:sharpness") == 5 &&
                gotSword->item.components->customName == "Excalibur" &&
                gotSword->item.components->damage == 12 &&
                gotSword->item.components->unbreakable,
            "ItemEntity preserved sword enchantments/custom_name/damage/unbreakable");
    require(gotShulker && gotShulker->item.components &&
                gotShulker->item.components->containerItems.size() == 1 &&
                gotShulker->item.components->containerItems[0].is("minecraft:emerald") &&
                gotShulker->item.components->containerItems[0].count == 3,
            "ItemEntity preserved shulker containerItems");
    require(gotPotion && gotPotion->item.components &&
                gotPotion->item.components->potionId == "minecraft:strong_healing",
            "ItemEntity preserved potionId");
    require(gotBook && gotBook->item.components &&
                gotBook->item.components->writtenBookContent &&
                gotBook->item.components->writtenBookContent->title == "Audit Book" &&
                gotBook->item.components->writtenBookContent->pages.size() == 1,
            "ItemEntity preserved written_book_content");

    require(manager.close().complete, "reloaded manager closes cleanly");
  }

  // Also test --world importWorld path in storage.cpp preserves all 4 minecart
  // subclasses and component-bearing ItemEntity stacks.
  {
    LoadedWorld loadedWorld;
    loadedWorld.chunks = {{0, 0}};
    loadedWorld.entities = importedEntities;
    World imported(-64, 320);
    importWorld(loadedWorld, imported);
    require(imported.entities.size() == 8,
            "importWorld imported all 4 functional minecarts & 4 component items");
    bool sawChest = false, sawHopper = false, sawTnt = false, sawFurnace = false,
         sawSword = false;
    for (const auto &e : imported.entities) {
      if (const auto *c = dynamic_cast<const MinecartChest *>(e.get()))
        sawChest = c->getContainerItem(0).enchantmentLevel("minecraft:sharpness") == 5;
      else if (const auto *h = dynamic_cast<const MinecartHopper *>(e.get()))
        sawHopper = !h->enabled && h->getContainerItem(2).count == 4;
      else if (const auto *t = dynamic_cast<const MinecartTNT *>(e.get()))
        sawTnt = t->fuse == 37;
      else if (const auto *f = dynamic_cast<const MinecartFurnace *>(e.get()))
        sawFurnace = f->fuel == 950;
      else if (const auto *it = dynamic_cast<const ItemEntity *>(e.get())) {
        if (it->item.is("minecraft:diamond_sword"))
          sawSword = it->item.components &&
                     it->item.components->customName == "Excalibur" &&
                     it->item.enchantmentLevel("minecraft:sharpness") == 5;
      }
    }
    require(sawChest && sawHopper && sawTnt && sawFurnace && sawSword,
            "importWorld preserved all 4 minecart subclasses and ItemStack components");
  }
}

void testAudit14UnlitChunksAndMissingSections() {
  // 1) patchBlockStates synthesizes missing valid air sections AND missing block_states
  // in SkyLight-only sections while preserving SkyLight nibbles and section Y sort order.
  {
    nbt::RootTag root{"Level", nbt::Tag::makeCompound()};
    root.value.put("DataVersion", num(3, 4786));
    root.value.put("xPos", num(3, 0));
    root.value.put("zPos", num(3, 0));
    root.value.put("yPos", num(3, -4));
    root.value.put("Status", str("minecraft:full"));
    root.value.put("isLightOn", num(1, 1));

    nbt::Tag sec0 = nbt::Tag::makeCompound();
    sec0.put("Y", num(1, 0));
    {
      nbt::Tag stone = nbt::Tag::makeCompound();
      stone.put("Name", str("minecraft:stone"));
      nbt::Tag states = nbt::Tag::makeCompound();
      states.put("palette", nbtList(10, {std::move(stone)}));
      sec0.put("block_states", std::move(states));
    }

    nbt::Tag sec12 = nbt::Tag::makeCompound();
    sec12.put("Y", num(1, 12));
    std::vector<std::int8_t> sky(2048, 0x55);
    sky[42] = 0x7A;
    sec12.put("SkyLight", nbt::Tag::makeByteArray(sky));

    root.value.put("sections", nbtList(10, {std::move(sec0), std::move(sec12)}));

    // First: no-op air edit on missing section 15 must NOT insert an empty section.
    const terrain::BlockEdit noopAir{15, 0, Blocks::AIR.defaultState()};
    const terrain::PatchResult noopRes =
        terrain::patchBlockStates(root, std::span<const terrain::BlockEdit>(&noopAir, 1));
    require(!noopRes.edited && noopRes.error.empty() && noopRes.changedCells == 0,
            "air no-op on missing section stays a clean no-op");
    require(root.value.get("sections")->asList().size() == 2,
            "air no-op does not synthesize unnecessary section");

    // Next: place stone in omitted section 10 and glass in SkyLight-only section 12.
    const std::array<terrain::BlockEdit, 2> edits{
        terrain::BlockEdit{10, 0, Blocks::STONE.defaultState()},
        terrain::BlockEdit{12, 17, Blocks::GLASS.defaultState()},
    };
    const terrain::PatchResult res = terrain::patchBlockStates(root, edits);
    require(res.edited && res.error.empty() && res.changedCells == 2 &&
                res.repackedSections == 2,
            "patchBlockStates synthesizes missing air section and SkyLight-only block_states: " +
                res.error);

    const terrain::DecodedChunk decoded =
        terrain::decodeChunkNbt(terrain::encodeChunkNbt(root));
    require(decoded.status == terrain::DecodeStatus::Ok &&
                decoded.sections.size() == 3 &&
                decoded.sections[0].y == 0 &&
                decoded.sections[1].y == 10 &&
                decoded.sections[2].y == 12,
            "synthesized sections are sorted ascending by Y");
    require(decoded.sections[1].blockStates &&
                decoded.sections[1].blockStates->palette[
                    decoded.sections[1].blockStates->cell(0)].name == "minecraft:stone" &&
                decoded.sections[1].blockStates->palette[
                    decoded.sections[1].blockStates->cell(1)].name == "minecraft:air",
            "missing section defaults to air with edited cell patched");
    require(decoded.sections[2].blockStates &&
                decoded.sections[2].blockStates->palette[
                    decoded.sections[2].blockStates->cell(17)].name == "minecraft:glass" &&
                decoded.sections[2].skyLight &&
                (*decoded.sections[2].skyLight)[42] == 0x7A,
            "SkyLight-only section gains block_states while keeping SkyLight intact");

    // Out-of-bounds below yPos (-5 < -4) must still be rejected.
    const terrain::BlockEdit belowMin{-5, 0, Blocks::STONE.defaultState()};
    const terrain::PatchResult badRes =
        terrain::patchBlockStates(root, std::span<const terrain::BlockEdit>(&belowMin, 1));
    require(!badRes.edited && badRes.error == "section Y is out of range",
            "section Y below yPos is rejected");

    // End-to-end WorldChunkManager edit in omitted section Y=10 saves & reloads.
    auto terrain = std::make_shared<MemTerrainStore>();
    const ChunkTicketPos pos{0, 0};
    {
      nbt::RootTag vanRoot{"Level", nbt::Tag::makeCompound()};
      vanRoot.value.put("DataVersion", num(3, 4786));
      vanRoot.value.put("xPos", num(3, 0));
      vanRoot.value.put("zPos", num(3, 0));
      vanRoot.value.put("yPos", num(3, -4));
      vanRoot.value.put("Status", str("minecraft:full"));
      vanRoot.value.put("isLightOn", num(1, 1));
      nbt::Tag s0 = nbt::Tag::makeCompound();
      s0.put("Y", num(1, 0));
      nbt::Tag st = nbt::Tag::makeCompound();
      st.put("Name", str("minecraft:stone"));
      nbt::Tag bs = nbt::Tag::makeCompound();
      bs.put("palette", nbtList(10, {std::move(st)}));
      s0.put("block_states", std::move(bs));
      vanRoot.value.put("sections", nbtList(10, {std::move(s0)}));
      terrain->setPayload(pos, terrain::encodeChunkNbt(vanRoot));
    }
    {
      World world(-64, 320);
      WorldChunkManager manager(world, terrain, 2, 10);
      manager.setForced(pos, true);
      require(waitUntil(manager, world,
                        [&] { return world.isChunkLoaded(0, 0); }),
              "vanilla chunk with omitted air sections installs");
      require(manager.setBlock({8, 160, 8}, Blocks::STONE.defaultState()),
              "setBlock in omitted high-Y air section succeeds without blocker");
      const auto shutdown = manager.close();
      require(shutdown.complete && shutdown.unsavedChunks.empty(),
              "close saves block placed in formerly omitted section");
    }
    {
      World world2(-64, 320);
      WorldChunkManager manager2(world2, terrain, 2, 10);
      manager2.setForced(pos, true);
      require(waitUntil(manager2, world2,
                        [&] { return world2.isChunkLoaded(0, 0); }),
              "reloads chunk after omitted-section edit");
      require(world2.getBlock({8, 160, 8}).is(Blocks::STONE),
              "block placed in omitted section survives save/reload round-trip");
      require(manager2.close().complete, "second manager closes");
    }
  }

  // 2) Online-generated unlit chunk (deferGeneratedLightDirty == true) is NEVER silently
  // discarded when evicted OR on close() before LightService finishes.
  class MinimalGen final : public worldgen::ChunkGenerator {
  public:
    int minY() const noexcept override { return -64; }
    int height() const noexcept override { return 384; }
    void fillFromNoise(worldgen::WorldGenRegion &, worldgen::ProtoChunk &chunk,
                       std::int64_t) override {
      const int bx = chunk.pos().x << 4;
      const int bz = chunk.pos().z << 4;
      const BlockState stone = Blocks::STONE.defaultState();
      for (int lz = 0; lz < 16; ++lz)
        for (int lx = 0; lx < 16; ++lx)
          chunk.setBlockState(bx + lx, 0, bz + lz, stone, 3);
    }
  };

  for (bool saveOnlyOnUnload : {true, false}) {
    // 2a) Unlit generated chunk persisted on close() before light settles.
    {
      auto store = std::make_shared<MemTerrainStore>();
      auto entityStore = std::make_shared<MemEntityStore>();
      auto gen = std::make_shared<MinimalGen>();
      World world(-64, 320);
      LightWorkerOptions opts;
      opts.batchWindowMs = 0;
      world.enableLighting(opts);
      world.lightService()->pauseForTesting();
      WorldChunkManager manager(world, store, 2, 4, {}, entityStore, gen);
      manager.setGenerationThreadsForTest(1);
      manager.setSaveOnlyOnUnload(saveOnlyOnUnload);
      manager.setForced({0, 0}, true);
      require(waitUntil(manager, world,
                        [&] { return world.isChunkLoaded(0, 0); }),
              "unlit generated chunk installs while LightService is paused");
      const auto st = manager.managedStatus({0, 0});
      require(st && (!st->light || st->light->pending || !st->light->complete),
              "generated chunk light is not yet complete when paused");
      const auto shutdown = manager.close();
      require(shutdown.complete && shutdown.unsavedChunks.empty(),
              "close() cleanly saves unlit generated chunk");
      const auto saved = store->payload({0, 0});
      require(saved.has_value(),
              "close() wrote unlit generated chunk instead of dropping it (saveOnlyOnUnload=" +
                  std::to_string(saveOnlyOnUnload) + ")");
      const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(*saved);
      require(decoded.status == terrain::DecodeStatus::Ok && !decoded.isLightOn,
              "saved unlit chunk on close() carries isLightOn=false");
    }

    // 2b) Unlit generated chunk persisted on eviction (evictLoaded / applyTicketUpdate)
    // before light settles.
    {
      auto store = std::make_shared<MemTerrainStore>();
      auto entityStore = std::make_shared<MemEntityStore>();
      auto gen = std::make_shared<MinimalGen>();
      World world(-64, 320);
      LightWorkerOptions opts;
      opts.batchWindowMs = 0;
      world.enableLighting(opts);
      world.lightService()->pauseForTesting();
      WorldChunkManager manager(world, store, 2, 4, {}, entityStore, gen);
      manager.setGenerationThreadsForTest(1);
      manager.setSaveOnlyOnUnload(saveOnlyOnUnload);
      manager.setForced({0, 0}, true);
      require(waitUntil(manager, world,
                        [&] { return world.isChunkLoaded(0, 0); }),
              "unlit generated chunk installs for eviction test");
      manager.setForced({0, 0}, false);
      require(waitUntil(manager, world,
                        [&] {
                          manager.serverTick(true, true);
                          return !world.isChunkLoaded(0, 0);
                        }),
              "unlit generated chunk evicts after dropping ticket");
      const auto saved = store->payload({0, 0});
      require(saved.has_value(),
              "eviction wrote unlit generated chunk before unloading (saveOnlyOnUnload=" +
                  std::to_string(saveOnlyOnUnload) + ")");
      const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(*saved);
      require(decoded.status == terrain::DecodeStatus::Ok && !decoded.isLightOn,
              "evicted unlit generated chunk saved with isLightOn=false");
      require(manager.close().complete, "eviction test manager closes");
    }
  }
}

} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path scratch =
        argc >= 2 ? std::filesystem::path(argv[1])
                  : (std::filesystem::temp_directory_path() /
                     "tuff-audit-fixes-world-scratch");
    std::filesystem::remove_all(scratch);
    std::filesystem::create_directories(scratch);

    auto runTimed = [](const char *label, auto &&fn) {
      const auto t0 = std::chrono::steady_clock::now();
      fn();
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
      std::cout << label << " ok (" << ms << " ms)\n";
    };
    runTimed("audit3", testAudit3LightConcurrencyAndAtomicRef);
    runTimed("audit5", testAudit5PlayerPreservationAndTickUnloadReentrancy);
    runTimed("audit6", testAudit6ExplosionReentrancy);
    runTimed("audit7", [&] {
      testAudit7MinecartsAndItemComponentsPersistence(scratch);
    });
    runTimed("audit14", testAudit14UnlitChunksAndMissingSections);

    std::cout << "audit fixes world tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "audit fixes world test failure: " << error.what() << '\n';
    return 1;
  }
}
