#include "tuff/commands/command.hpp"
#include "tuff/core/tick_rate.hpp"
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
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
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
#include <fstream>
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
    ++writesByChunk_[position];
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

  int writesFor(const ChunkTicketPos &position) const {
    std::lock_guard lock(mutex_);
    const auto it = writesByChunk_.find(position);
    return it == writesByChunk_.end() ? 0 : it->second;
  }

private:
  mutable std::mutex mutex_;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> chunks_;
  std::map<ChunkTicketPos, int> writesByChunk_;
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

  // Local test-only entity that explodes synchronously when hurt by an
  // explosion, exercising 3-level nested World::explode() re-entrancy (Vanilla
  // 26.1 MinecartTNT primes a fuse on explosion damage rather than exploding
  // synchronously).
  struct ReentrantExplodingEntity final : Minecart {
    float radius = 2.0f;
    ReentrantExplodingEntity(World &w, Vec3 pos, float r)
        : Minecart(w, pos, "minecraft:minecart"), radius(r) {}
    bool hurtServer(World &w, const DamageSource &, float) override {
      if (isRemoved())
        return false;
      discard();
      w.explode(this, position, radius, false, nullptr,
                ExplosionInteraction::Tnt);
      return true;
    }
    bool hurt(World &w, DamageKind kind, float amount) override {
      return hurtServer(w, DamageSource::fromKind(kind), amount);
    }
  };

  auto trigger1 = std::make_shared<ReentrantExplodingEntity>(
      world, Vec3{4.0, 64.5, 0.5}, 2.5f);
  auto trigger2 = std::make_shared<ReentrantExplodingEntity>(
      world, Vec3{8.5, 64.5, 0.5}, 2.0f);
  world.addEntity(trigger1);
  world.addEntity(trigger2);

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
          "innerOnly block {4, 64, 2} must be destroyed by inner nested explosion");
  require(world.getBlock(deepInnerOnly).isAir(),
          "deepInnerOnly block {9, 64, 0} must be destroyed by 2nd nested explosion");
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
    comp->getOrEmplace<ComponentId::Enchantments>()["minecraft:sharpness"] = 5;
comp->setCustomName("Excalibur");
comp->set<ComponentId::Damage>(12);
comp->setUnbreakable(true);
comp->setExtra("minecraft:custom_model_data", nbt::Tag::makeInt(7));
    sword.components = std::move(comp);
  }

  ItemStack shulker = itemStack("minecraft:shulker_box", 1);
  {
    auto comp = std::make_shared<ItemComponentData>();
    comp->setCustomName("LootBox");
comp->getOrEmplace<ComponentId::Container>().push_back(itemStack("minecraft:emerald", 3));
    shulker.components = std::move(comp);
  }

  ItemStack potion = itemStack("minecraft:potion", 1);
  {
    auto comp = std::make_shared<ItemComponentData>();
    comp->getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:strong_healing";
    potion.components = std::move(comp);
  }

  ItemStack book = itemStack("minecraft:written_book", 1);
  {
    auto comp = std::make_shared<ItemComponentData>();
    comp->set<ComponentId::WrittenBookContent>(WrittenBookContent{
"Audit Book", "Tuff", 1, {"Page one text"}, true});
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
                chest->getContainerItem(0).components->customNamePlain() == "Excalibur",
            "MinecartChest preserved enchanted/named sword");
    require(chest->getContainerItem(5).is("minecraft:shulker_box") &&
                chest->getContainerItem(5).components &&
                chest->getContainerItem(5).components->get<ComponentId::Container>() &&
chest->getContainerItem(5).components->get<ComponentId::Container>()->size() == 1 &&
(*chest->getContainerItem(5).components->get<ComponentId::Container>())[0].count == 3,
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
                gotSword->item.components->customNamePlain() == "Excalibur" &&
gotSword->item.components->damageOrZero() == 12 &&
gotSword->item.components->isUnbreakable(),
            "ItemEntity preserved sword enchantments/custom_name/damage/unbreakable");
    require(gotShulker && gotShulker->item.components &&
                gotShulker->item.components->get<ComponentId::Container>() &&
gotShulker->item.components->get<ComponentId::Container>()->size() == 1 &&
(*gotShulker->item.components->get<ComponentId::Container>())[0].is("minecraft:emerald") &&
(*gotShulker->item.components->get<ComponentId::Container>())[0].count == 3,
            "ItemEntity preserved shulker containerItems");
    require(gotPotion && gotPotion->item.components &&
                gotPotion->item.components->get<ComponentId::PotionContents>() && gotPotion->item.components->get<ComponentId::PotionContents>()->potionId == "minecraft:strong_healing",
            "ItemEntity preserved potionId");
    require(gotBook && gotBook->item.components &&
                gotBook->item.components->get<ComponentId::WrittenBookContent>() &&
gotBook->item.components->get<ComponentId::WrittenBookContent>()->title == "Audit Book" &&
gotBook->item.components->get<ComponentId::WrittenBookContent>()->pages.size() == 1,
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
                     it->item.components->customNamePlain() == "Excalibur" &&
                     it->item.enchantmentLevel("minecraft:sharpness") == 5;
      }
    }
    require(sawChest && sawHopper && sawTnt && sawFurnace && sawSword,
            "importWorld preserved all 4 minecart subclasses and ItemStack components");
  }
}

void testAudit14UnlitChunksAndMissingSections() {
  // 1) patchBlockSections synthesizes missing valid air sections AND missing block_states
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

    // First: uniform-air patch on missing section 15 or SkyLight-only section 12
    // must NOT synthesize an unnecessary section or block_states.
    const std::array<terrain::SectionBlockPatchEntry, 2> noopPatches{
        terrain::SectionBlockPatchEntry{
            15, BlockPalettedContainer(Blocks::AIR.defaultState().id())},
        terrain::SectionBlockPatchEntry{
            12, BlockPalettedContainer(Blocks::AIR.defaultState().id())},
    };
    const terrain::PatchResult noopRes =
        terrain::patchBlockSections(root, noopPatches);
    require(!noopRes.edited && noopRes.error.empty() &&
                noopRes.repackedSections == 0,
            "air no-op on missing or SkyLight-only section stays a clean no-op");
    require(root.value.get("sections")->asList().size() == 2 &&
                root.value.get("sections")->asList()[1].get("block_states") ==
                    nullptr,
            "air no-op does not synthesize unnecessary section or block_states");

    // Next: place stone in omitted section 10 and glass in SkyLight-only section 12.
    BlockPalettedContainer sec10Blocks(Blocks::AIR.defaultState().id());
    sec10Blocks.set(0, Blocks::STONE.defaultState().id(), true);
    BlockPalettedContainer sec12Blocks(Blocks::AIR.defaultState().id());
    sec12Blocks.set(17, Blocks::GLASS.defaultState().id(), true);
    const std::array<terrain::SectionBlockPatchEntry, 2> patches{
        terrain::SectionBlockPatchEntry{10, std::move(sec10Blocks)},
        terrain::SectionBlockPatchEntry{12, std::move(sec12Blocks)},
    };
    const terrain::PatchResult res = terrain::patchBlockSections(root, patches);
    require(res.edited && res.error.empty() && res.repackedSections == 2,
            "patchBlockSections synthesizes missing air section and SkyLight-only block_states: " +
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

    // Out-of-bounds below yPos (-5 < -4) must still be rejected atomically.
    const std::array<terrain::SectionBlockPatchEntry, 2> badPatches{
        terrain::SectionBlockPatchEntry{
            10, BlockPalettedContainer(Blocks::DIAMOND_BLOCK.defaultState().id())},
        terrain::SectionBlockPatchEntry{
            -5, BlockPalettedContainer(Blocks::STONE.defaultState().id())},
    };
    const terrain::PatchResult badRes =
        terrain::patchBlockSections(root, badPatches);
    require(!badRes.edited && badRes.error == "section Y is out of range",
            "section Y below yPos is rejected");
    const terrain::DecodedChunk afterReject =
        terrain::decodeChunkNbt(terrain::encodeChunkNbt(root));
    require(afterReject.sections[1].blockStates->palette[
                afterReject.sections[1].blockStates->cell(0)].name == "minecraft:stone",
            "atomic rejection leaves earlier valid section untouched");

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
    // 2a) Online-generated chunk with paused LightService after optical edit
    // is persisted cleanly on close() with isLightOn=false (never dropped or mis-marked).
    {
      auto store = std::make_shared<MemTerrainStore>();
      auto entityStore = std::make_shared<MemEntityStore>();
      auto gen = std::make_shared<MinimalGen>();
      World world(-64, 320);
      LightWorkerOptions opts;
      opts.batchWindowMs = 0;
      world.enableLighting(opts);
      WorldChunkManager manager(world, store, 2, 4, {}, entityStore, gen);
      manager.setGenerationThreadsForTest(1);
      manager.setSaveOnlyOnUnload(saveOnlyOnUnload);
      manager.setForced({0, 0}, true);
      require(waitUntil(manager, world,
                        [&] { return world.isChunkLoaded(0, 0); }),
              "generated chunk installs via WaitingLight");
      world.lightService()->pauseForTesting();
      require(manager.setBlock({8, 1, 8}, Blocks::GLOWSTONE.defaultState()),
              "optical edit queued while LightService is paused");
      const auto st = manager.managedStatus({0, 0});
      require(st && (!st->light || st->light->pending || !st->light->complete),
              "edited chunk light is pending while LightService is paused");
      const auto shutdown = manager.close();
      require(shutdown.complete && shutdown.unsavedChunks.empty(),
              "close() cleanly saves chunk with pending light");
      const auto saved = store->payload({0, 0});
      require(saved.has_value(),
              "close() wrote chunk instead of dropping it (saveOnlyOnUnload=" +
                  std::to_string(saveOnlyOnUnload) + ")");
      const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(*saved);
      require(decoded.status == terrain::DecodeStatus::Ok && !decoded.isLightOn,
              "saved unlit/dirty-light chunk on close() carries isLightOn=false");
    }

    // 2b) Same invariant on eviction (evictLoaded / applyTicketUpdate) before light settles.
    {
      auto store = std::make_shared<MemTerrainStore>();
      auto entityStore = std::make_shared<MemEntityStore>();
      auto gen = std::make_shared<MinimalGen>();
      World world(-64, 320);
      LightWorkerOptions opts;
      opts.batchWindowMs = 0;
      world.enableLighting(opts);
      WorldChunkManager manager(world, store, 2, 4, {}, entityStore, gen);
      manager.setGenerationThreadsForTest(1);
      manager.setSaveOnlyOnUnload(saveOnlyOnUnload);
      manager.setForced({0, 0}, true);
      require(waitUntil(manager, world,
                        [&] { return world.isChunkLoaded(0, 0); }),
              "generated chunk installs for eviction test");
      world.lightService()->pauseForTesting();
      require(manager.setBlock({8, 1, 8}, Blocks::GLOWSTONE.defaultState()),
              "optical edit queued before eviction");
      manager.setForced({0, 0}, false);
      require(waitUntil(manager, world,
                        [&] {
                          manager.serverTick(true, true);
                          return !world.isChunkLoaded(0, 0);
                        }),
              "chunk with pending light evicts after dropping ticket");
      const auto saved = store->payload({0, 0});
      require(saved.has_value(),
              "eviction wrote chunk before unloading (saveOnlyOnUnload=" +
                  std::to_string(saveOnlyOnUnload) + ")");
      const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(*saved);
      require(decoded.status == terrain::DecodeStatus::Ok && !decoded.isLightOn,
              "evicted chunk with pending light saved with isLightOn=false");
      require(manager.close().complete, "eviction test manager closes");
    }
  }

  // 2c) Shutdown while chunk is parked in generation WaitingLight must not hang or write Status=light/isLightOn=true.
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
    manager.setForced({0, 0}, true);

    bool enteredWaiting = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      manager.serverTick(true, true);
      if (auto holder = world.chunkMap().findHolder(ChunkTicketPos{0, 0})) {
        if (auto *gs = holder->genState()) {
          std::lock_guard gl(gs->mtx);
          if (gs->execState == ChunkHolder::ExecState::WaitingLight) {
            enteredWaiting = true;
            break;
          }
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(enteredWaiting, "chunk reached WaitingLight while LightService paused");
    const auto shutdown = manager.close();
    require(shutdown.complete, "close() during WaitingLight completes cleanly");
    if (const auto saved = store->payload({0, 0})) {
      const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(*saved);
      require(decoded.status == terrain::DecodeStatus::Ok && !decoded.isLightOn,
              "shutdown during WaitingLight must never persist isLightOn=true");
    }
    world.lightService()->resumeForTesting();
  }

  // 2d) P1-7: Neighbor D changes border light of already-saved C; saving C while D is pending
  // must write isLightOn=false (never stale isLightOn=true), and once resumed C re-saves with isLightOn=true.
  {
    auto store = std::make_shared<MemTerrainStore>();
    auto entityStore = std::make_shared<MemEntityStore>();
    auto gen = std::make_shared<MinimalGen>();
    World world(-64, 320);
    LightWorkerOptions opts;
    opts.batchWindowMs = 0;
    world.enableLighting(opts);
    WorldChunkManager manager(world, store, 2, 4, {}, entityStore, gen);
    manager.setGenerationThreadsForTest(1);
    manager.setSaveOnlyOnUnload(false);
    AutosaveLimits fastSaveLimits;
    fastSaveLimits.cooldown = std::chrono::milliseconds{0};
    manager.setAutosaveLimitsForTest(fastSaveLimits);
    manager.setForced({0, 0}, true);
    manager.setForced({1, 0}, true);
    require(waitUntil(manager, world,
                      [&] {
                        return world.isChunkLoaded(0, 0) &&
                               world.isChunkLoaded(1, 0);
                      }),
            "C and D generated and installed");
    require(world.lightService()->flushAndWait(std::chrono::seconds(5)),
            "initial light settled");
    require(waitUntil(manager, world,
                      [&] {
                        world.drainLightPublications();
                        manager.serverTick(true, true);
                        const auto p = store->payload({0, 0});
                        if (!p) return false;
                        const auto d = terrain::decodeChunkNbt(*p);
                        return d.status == terrain::DecodeStatus::Ok && d.isLightOn;
                      }),
            "initial autosave persists C with isLightOn=true");

    // Pause LightService and place glowstone on D's west face (16, 1, 8).
    // C has NO local light-affecting edit (stone -> cobblestone has identical opacity, so
    // requiredLightGeneration stays unchanged): saving C while neighbor D border light is
    // pending must write isLightOn=false, NEVER stale isLightOn=true.
    world.lightService()->pauseForTesting();
    require(manager.setBlock({16, 1, 8}, Blocks::GLOWSTONE.defaultState()),
            "place border glowstone in D");
    const int writesBefore = store->writesFor({0, 0});
    require(manager.setBlock({8, 0, 8}, Blocks::COBBLESTONE.defaultState()),
            "optically-neutral terrain edit in C triggers save without advancing C light gen");
    require(waitUntil(manager, world,
                      [&] {
                        manager.serverTick(true, true);
                        return store->writesFor({0, 0}) > writesBefore;
                      }),
            "C saves while neighbor D light is pending");
    const auto midSaved = store->payload({0, 0});
    require(midSaved.has_value(), "C saved during pending neighbor light");
    const terrain::DecodedChunk midDecoded = terrain::decodeChunkNbt(*midSaved);
    require(midDecoded.status == terrain::DecodeStatus::Ok && !midDecoded.isLightOn,
            "saving C while neighbor D border light is pending must write isLightOn=false");

    // Resume LightService: C must converge and automatically re-save with isLightOn=true.
    world.lightService()->resumeForTesting();
    require(world.lightService()->flushAndWait(std::chrono::seconds(5)),
            "neighbor border light finishes");
    require(waitUntil(manager, world,
                      [&] {
                        world.drainLightPublications();
                        manager.serverTick(true, true);
                        const auto p = store->payload({0, 0});
                        if (!p) return false;
                        const auto d = terrain::decodeChunkNbt(*p);
                        return d.status == terrain::DecodeStatus::Ok && d.isLightOn;
                      }),
            "C automatically re-saves with isLightOn=true after neighbor border light converges");
    require(manager.close().complete, "border re-save manager closes");
  }
}

void testAuditP03RaidStopSurvivingRaiders() {
  World world(-64, 320);
  for (int cx = -2; cx <= 2; ++cx)
    for (int cz = -2; cz <= 2; ++cz)
      world.loadChunk(cx, cz);
  world.setDifficulty(Difficulty::Normal);
  world.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5},
                                               "RaidStarter");
  player->creative = false;
  player->spectator = false;
  player->addEffect(MobEffectInstance{MobEffectId::RaidOmen, 100, 0});
  world.addEntity(player);

  Raid *raid = world.raids().createOrExtendRaid(world, *player, Pos{0, 64, 0});
  require(raid != nullptr, "active raid created at village POI");

  auto vindicator = std::dynamic_pointer_cast<Vindicator>(
      createMob(world, "minecraft:vindicator"));
  auto pillager = std::dynamic_pointer_cast<Pillager>(
      createMob(world, "minecraft:pillager"));
  require(vindicator != nullptr && pillager != nullptr,
          "raider entities constructed");
  vindicator->setPos(2.5, 64.0, 2.5);
  pillager->setPos(-2.5, 64.0, 2.5);
  world.addEntity(vindicator);
  world.addEntity(pillager);

  // One raider joins normally (tracked in Raid::groupRaiderMap_); second raider
  // binds directly via setCurrentRaid(raid) to verify weak_ptr expiration even
  // if not tracked in groupRaiderMap_.
  raid->joinRaid(world, 1, vindicator, std::nullopt, true);
  pillager->setCurrentRaid(raid);
  require(vindicator->currentRaid() == raid && vindicator->hasActiveRaid(),
          "vindicator bound to active raid");
  require(pillager->currentRaid() == raid && pillager->hasActiveRaid(),
          "pillager bound via weak_ptr to active raid");

  // Disable raids rule and tick Raids so the Raid stops and is erased from map.
  world.rules.raids = false;
  world.raids().tick(world);
  require(world.raids().activeRaidCount() == 0,
          "stopped raid erased from Raids map");
  require(vindicator->currentRaid() == nullptr && !vindicator->hasActiveRaid(),
          "vindicator unbound cleanly after Raid::stop()");
  require(pillager->currentRaid() == nullptr && !pillager->hasActiveRaid(),
          "pillager weak_ptr expired cleanly after Raid erasure");

  // Tick, hurt, and kill both surviving raiders with zero UAF/crash.
  for (int i = 0; i < 5; ++i)
    world.tick(true);
  const DamageSource hit =
      DamageSource::fromKind(DamageKind::PlayerAttack, player.get(), player.get());
  require(vindicator->hurtServer(world, hit, 2.0f),
          "surviving vindicator hurtServer succeeds without dangling Raid*");
  require(pillager->hurtServer(world, hit, 2.0f),
          "surviving pillager hurtServer succeeds without dangling Raid*");
  vindicator->invulnerableTime = 0;
  pillager->invulnerableTime = 0;
  require(vindicator->hurtServer(world, hit, 1000.0f) &&
              vindicator->isDeadOrDying(),
          "surviving vindicator die() succeeds without dangling Raid*");
  require(pillager->hurtServer(world, hit, 1000.0f) &&
              pillager->isDeadOrDying(),
          "surviving pillager die() succeeds without dangling Raid*");
  world.tick(true);
}

void testAuditP04AllayChunkUnloadGameEventListener() {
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

  // 1) Belt: Allay registers listeners in chunk (0,0), crosses into chunk (1,0)
  // before next tick, chunk (1,0) is evicted while chunk (0,0) stays loaded,
  // and a game event fires in chunk (0,0) with zero UAF.
  {
    auto terrain = std::make_shared<MemTerrainStore>();
    auto entityStore = std::make_shared<MemEntityStore>();
    for (int cx = -4; cx <= 3; ++cx)
      for (int cz = -2; cz <= 2; ++cz)
        terrain->setPayload({cx, cz}, makeBlankChunk({cx, cz}));

    World world(-64, 320);
    WorldChunkManager manager(world, terrain, 2, 4, {}, entityStore);
    // Forced ticket at {-2, 0} (level 31) propagates level 33 (Full) to {0, 0}
    // and level 34 (unloaded) to {1, 0}, so dropping {1, 0}'s ticket evicts
    // {1, 0} while keeping {0, 0} loaded!
    manager.setForced({-2, 0}, true);
    manager.setForced({1, 0}, true);
    require(waitUntil(manager, world,
                      [&] {
                        return world.isChunkLoaded(0, 0) &&
                               world.isChunkLoaded(1, 0);
                      }),
            "chunks (0,0) and (1,0) installed for Allay unload test");

    std::weak_ptr<Allay> allayWeak;
    {
      auto allay =
          std::dynamic_pointer_cast<Allay>(createMob(world, "minecraft:allay"));
      require(allay != nullptr, "Allay created");
      allay->setPos(15.5, 64.0, 8.5); // chunk (0,0)
      world.addEntity(allay);
      allayWeak = allay;
      require(world.gameEventDispatcher().listenerCount() >= 2,
              "Allay registered vibration & jukebox listeners in chunk (0,0)");

      // Move across chunk column boundary into chunk (1,0) WITHOUT ticking so
      // listeners remain registered in chunk (0,0) while entity sits in (1,0).
      world.moveEntityForManagedTest(*allay, Vec3{17.5, 64.0, 8.5});
    }

    // Evict chunk (1,0) while keeping chunk (0,0) loaded (via {-2, 0} ticket).
    manager.setForced({1, 0}, false);
    require(waitUntil(manager, world,
                      [&] {
                        manager.serverTick(true, true);
                        return !world.isChunkLoaded(1, 0);
                      }),
            "chunk (1,0) evicted while chunk (0,0) stays loaded");
    require(world.isChunkLoaded(0, 0), "chunk (0,0) remains loaded");
    require(allayWeak.expired(),
            "Allay was destroyed when chunk (1,0) was evicted");
    require(world.gameEventDispatcher().listenerCount() == 0,
            "Allay listeners in chunk (0,0) were unregistered on chunk (1,0) eviction");

    // Fire game events in chunk (0,0) — must not UAF.
    world.gameEvent(GameEventId::NoteBlockPlay, Pos{14, 64, 8});
    world.gameEvent(GameEventId::JukeboxPlay, Pos{14, 64, 8});
    require(manager.close().complete, "Allay unload manager closes cleanly");
  }

  // 2) Suspenders: Even if an Allay is destroyed out-of-order without
  // onRemovedFromWorld(), its weak_ptr callback safely no-ops and self-prunes.
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    std::weak_ptr<Allay> allayWeak;
    {
      auto allay =
          std::dynamic_pointer_cast<Allay>(createMob(world, "minecraft:allay"));
      require(allay != nullptr, "second Allay created");
      allay->setPos(8.5, 64.0, 8.5);
      world.addEntity(allay);
      allayWeak = allay;
      require(world.gameEventDispatcher().listenerCount() == 2,
              "second Allay registered 2 listeners");
      // Erase from World::entities directly without calling onRemovedFromWorld.
      world.entities.clear();
    }
    require(allayWeak.expired(), "second Allay destroyed out-of-order");
    world.gameEvent(GameEventId::NoteBlockPlay, Pos{8, 64, 8});
    world.gameEvent(GameEventId::JukeboxPlay, Pos{8, 64, 8});
    require(world.gameEventDispatcher().listenerCount() == 0,
            "expired Allay weak_ptr listeners self-pruned on dispatch");
  }
}

void testAuditP2CrossDimensionAiTarget() {
  World overworld(overworldDimensionType());
  World theEnd(endDimensionType());
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      overworld.loadChunk(cx, cz);
  for (int cx = 5; cx <= 7; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      theEnd.loadChunk(cx, cz);
  overworld.setBlock(Pos{0, 64, 0}, Blocks::END_PORTAL.defaultState(), 3);

  auto findWorld = [&](std::string_view dim) -> World * {
    if (dim == "minecraft:overworld")
      return &overworld;
    if (dim == "minecraft:the_end")
      return &theEnd;
    return nullptr;
  };

  // 1) Mob migrating across dimensions clears target, revenge target, and Brain memories.
  auto piglin = std::dynamic_pointer_cast<Piglin>(
      createMob(overworld, "minecraft:piglin"));
  auto targetPlayer = std::make_shared<ServerPlayer>(
      overworld, Vec3{2.5, 64.0, 0.5}, "OverworldTarget");
  targetPlayer->creative = false;
  targetPlayer->spectator = false;
  piglin->setPos(0.5, 64.0, 0.5);
  overworld.addEntity(piglin);
  overworld.addEntity(targetPlayer);

  piglin->setTarget(targetPlayer);
  piglin->setLastHurtByMob(targetPlayer);
  piglin->brain().setMemory(MemoryModuleType::AttackTarget,
                            std::weak_ptr<LivingEntity>(targetPlayer));
  piglin->brain().setMemory(MemoryModuleType::HurtByEntity,
                            std::weak_ptr<LivingEntity>(targetPlayer));
  require(piglin->getTarget().get() == targetPlayer.get(),
          "piglin targets overworld player before portal");
  require(piglin->hasLineOfSight(overworld, *targetPlayer),
          "piglin has line of sight in same world");

  require(teleportEntityThroughPortal(overworld, piglin, Pos{0, 64, 0},
                                      findWorld, {}, {}, {},
                                      PortalKind::EndPortal),
          "piglin teleports to the_end via end portal");
  require(piglin->lastWorldPtr() == &theEnd,
          "piglin lastWorldPtr updated to target world");
  require(piglin->getTarget() == nullptr,
          "piglin AI target cleared on cross-dimension portal transfer");
  require(piglin->lastHurtByMob() == nullptr,
          "piglin lastHurtByMob cleared on cross-dimension portal transfer");
  require(!piglin->brain().hasMemoryValue(MemoryModuleType::AttackTarget) &&
              !piglin->brain().hasMemoryValue(MemoryModuleType::HurtByEntity),
          "piglin Brain target memories cleared on cross-dimension portal transfer");
  require(!piglin->hasLineOfSight(theEnd, *targetPlayer),
          "cross-dimension hasLineOfSight returns false");
  require(!piglin->canAttack(theEnd, *targetPlayer),
          "cross-dimension canAttack returns false");
  require(!piglin->doHurtTarget(theEnd, *targetPlayer),
          "cross-dimension doHurtTarget refuses to hurt target in old world");

  // 2) Target migrating across dimensions invalidates staying mob's target.
  auto zombie = std::dynamic_pointer_cast<Mob>(
      createMob(overworld, "minecraft:zombie"));
  zombie->setPos(1.5, 64.0, 0.5);
  overworld.addEntity(zombie);
  zombie->setTarget(targetPlayer);
  require(zombie->getTarget().get() == targetPlayer.get(),
          "zombie targets player while both in overworld");

  targetPlayer->setPos(0.5, 64.0, 0.5);
  require(teleportEntityThroughPortal(overworld, targetPlayer, Pos{0, 64, 0},
                                      findWorld, {}, {}, {},
                                      PortalKind::EndPortal),
          "target player teleports to the_end");
  require(zombie->getTarget() == nullptr,
          "zombie getTarget() returns nullptr after target migrated worlds");
  require(!zombie->hasLineOfSight(overworld, *targetPlayer),
          "zombie hasLineOfSight returns false for target in other world");
  require(!zombie->doHurtTarget(overworld, *targetPlayer),
          "zombie doHurtTarget refuses target in other world");
}

void testAuditP2MaceSmashDamageKind() {
  class DamageProbeEntity final : public LivingEntity {
  public:
    DamageProbeEntity() : LivingEntity("minecraft:cow") {}
    bool hurtServer(World &world, const DamageSource &source,
                    float amount) override {
      lastKind = source.kind;
      lastAmount = amount;
      return LivingEntity::hurtServer(world, source, amount);
    }
    DamageKind lastKind = DamageKind::Generic;
    float lastAmount = 0.0f;
  };

  World world(-64, 320);
  world.loadChunk(0, 0);
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5}, "MaceTester");
  player->creative = false;
  player->spectator = false;
  player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::MACE, 1));
  world.addEntity(player);

  auto probe = std::make_shared<DamageProbeEntity>();
  probe->setPos(5.5, 64.0, 4.5);
  world.addEntity(probe);

  // 1) Normal mace attack (fallDistance <= 1.5) uses DamageKind::PlayerAttack.
  player->fallDistance = 0.0;
  player->attackStrengthTicker = 100;
  require(player->attack(world, *probe), "normal mace attack lands");
  require(probe->lastKind == DamageKind::PlayerAttack,
          "normal mace attack uses DamageKind::PlayerAttack");

  // 2) Falling mace smash (fallDistance > 1.5 && !isFallFlying()) uses DamageKind::MaceSmash.
  probe->invulnerableTime = 0;
  probe->setHealth(probe->maxHealth());
  probe->lastKind = DamageKind::Generic;
  player->fallDistance = 4.0;
  player->setSharedFlag(Entity::kFlagFallFlying, false);
  player->attackStrengthTicker = 100;
  require(player->attack(world, *probe), "mace smash attack lands");
  require(probe->lastKind == DamageKind::MaceSmash,
          "mace smash attack uses DamageKind::MaceSmash");

  // 3) Elytra fall-flying disables smash -> falls back to DamageKind::PlayerAttack.
  probe->invulnerableTime = 0;
  probe->setHealth(probe->maxHealth());
  probe->lastKind = DamageKind::Generic;
  player->fallDistance = 4.0;
  player->setSharedFlag(Entity::kFlagFallFlying, true);
  player->attackStrengthTicker = 100;
  require(player->attack(world, *probe), "elytra mace attack lands");
  require(probe->lastKind == DamageKind::PlayerAttack,
          "mace attack while fall-flying uses DamageKind::PlayerAttack");

  // 4) Explicit minecraft:damage_type component overrides MaceSmash (26.1 ItemStack.java:1119).
  {
    ItemComponentData comp;
    comp.setExtra("minecraft:damage_type",
nbt::Tag::makeString("minecraft:magic"));
    ItemStack magicMace =
        withItemComponents(itemStack(Items::MACE, 1), std::move(comp));
    player->setItemSlot(EquipmentSlot::MainHand, std::move(magicMace));
    probe->invulnerableTime = 0;
    probe->setHealth(probe->maxHealth());
    probe->lastKind = DamageKind::Generic;
    player->fallDistance = 4.0;
    player->setSharedFlag(Entity::kFlagFallFlying, false);
    player->attackStrengthTicker = 100;
    require(player->attack(world, *probe), "damage_type-overridden mace lands");
    require(probe->lastKind == DamageKind::Magic,
            "minecraft:damage_type component overrides MaceSmash");
  }
}

void testAuditWave2CrossChunkRidingAndSectionRelocation() {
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

  // 1) Cross-chunk riding tree:
  //    (a) Evicting passenger's chunk does NOT detach passenger whose root is in loaded chunk.
  //    (b) Evicting root's chunk recursively detaches cross-chunk passenger and reloads both.
  {
    auto terrain = std::make_shared<MemTerrainStore>();
    auto entityStore = std::make_shared<MemEntityStore>();
    for (int cx = -4; cx <= 3; ++cx)
      for (int cz = -2; cz <= 2; ++cz)
        terrain->setPayload({cx, cz}, makeBlankChunk({cx, cz}));

    World world(-64, 320);
    WorldChunkManager manager(world, terrain, 2, 4, {}, entityStore);
    manager.setForced({-2, 0}, true); // keeps (0,0) loaded at level 33
    manager.setForced({1, 0}, true);  // keeps (1,0) loaded at level 31
    require(waitUntil(manager, world,
                      [&] {
                        return world.isChunkLoaded(0, 0) &&
                               world.isChunkLoaded(1, 0);
                      }),
            "chunks (0,0) and (1,0) loaded for cross-chunk riding test");

    // (a) Root vehicle in (0,0), passenger placed across border in (1,0).
    auto rootIn0 = createMob(world, "minecraft:pig");
    auto passIn1 = createMob(world, "minecraft:zombie");
    rootIn0->setPos(15.5, 64.0, 8.5);
    passIn1->setPos(17.5, 64.0, 8.5);
    world.addEntity(rootIn0);
    world.addEntity(passIn1);
    require(passIn1->startRiding(*rootIn0, true, false),
            "passenger mounts rootIn0");
    world.moveEntityForManagedTest(*passIn1, Vec3{17.5, 64.0, 8.5});
    const auto passIn1Uuid = passIn1->uuid;

    manager.setForced({1, 0}, false);
    require(waitUntil(manager, world,
                      [&] {
                        manager.serverTick(true, true);
                        return !world.isChunkLoaded(1, 0);
                      }),
            "chunk (1,0) evicted while rootIn0 chunk (0,0) stays loaded");
    require(world.hasEntityUuid(passIn1Uuid) && !passIn1->isRemoved(),
            "passenger whose root vehicle is in loaded (0,0) is NOT detached on (1,0) eviction");

    // Remove (a) pair cleanly, then test (b): root in (1,0), passenger in (0,0).
    passIn1->discard();
    rootIn0->discard();
    world.tick(true);
    passIn1.reset();
    rootIn0.reset();

    manager.setForced({1, 0}, true);
    require(waitUntil(manager, world, [&] { return world.isChunkLoaded(1, 0); }),
            "chunk (1,0) reloaded for root-in-(1,0) riding tree test");

    std::weak_ptr<Entity> rootWeak;
    std::weak_ptr<Entity> passWeak;
    std::array<std::int32_t, 4> rootUuid{};
    std::array<std::int32_t, 4> passUuid{};
    {
      auto rootIn1 = createMob(world, "minecraft:pig");
      auto passIn0 = createMob(world, "minecraft:zombie");
      rootIn1->setPos(17.5, 64.0, 8.5);
      passIn0->setPos(15.5, 64.0, 8.5);
      world.addEntity(rootIn1);
      world.addEntity(passIn0);
      require(passIn0->startRiding(*rootIn1, true, false),
              "passenger mounts rootIn1");
      world.moveEntityForManagedTest(*passIn0, Vec3{15.5, 64.0, 8.5});
      rootWeak = rootIn1;
      passWeak = passIn0;
      rootUuid = rootIn1->uuid;
      passUuid = passIn0->uuid;
    }

    manager.setForced({1, 0}, false);
    require(waitUntil(manager, world,
                      [&] {
                        manager.serverTick(true, true);
                        return !world.isChunkLoaded(1, 0);
                      }),
            "chunk (1,0) evicted while passenger coords are in loaded (0,0)");
    require(world.isChunkLoaded(0, 0), "chunk (0,0) stayed loaded");
    require(rootWeak.expired() && passWeak.expired(),
            "both root vehicle and cross-chunk passenger unloaded & freed");
    require(!world.hasEntityUuid(rootUuid) && !world.hasEntityUuid(passUuid),
            "both root and cross-chunk passenger UUIDs detached from World");

    // Reload (1,0) and verify both root vehicle and passenger restore with riding link.
    manager.setForced({1, 0}, true);
    require(waitUntil(manager, world,
                      [&] {
                        return world.isChunkLoaded(1, 0) &&
                               world.hasEntityUuid(rootUuid) &&
                               world.hasEntityUuid(passUuid);
                      }),
            "both root vehicle and passenger reload cleanly when (1,0) reloads");
    bool linked = false;
    for (const auto &e : world.entities) {
      if (e && e->uuid == passUuid && e->getVehicle() &&
          e->getVehicle()->uuid == rootUuid) {
        linked = true;
      }
    }
    require(linked, "reloaded passenger remains mounted on reloaded root vehicle");
    require(manager.close().complete, "cross-chunk riding manager closes");
  }

  // 2) Allay immediate dynamic listener relocation on section change (before tick).
  {
    World world(-64, 320);
    for (int cx = 0; cx <= 2; ++cx)
      world.loadChunk(cx, 0);
    auto allay =
        std::dynamic_pointer_cast<Allay>(createMob(world, "minecraft:allay"));
    require(allay != nullptr, "Allay created for immediate section move test");
    allay->setPos(8.5, 64.0, 8.5);
    world.addEntity(allay);
    require(!allay->isDancing(), "Allay not dancing initially");

    const Vec3 prev = allay->position;
    allay->setPos(36.5, 64.0, 8.5); // chunk (2,0), far outside chunk (0,0) radius
    world.synchronizeEntityAfterMove(*allay, prev);
    // Fire JukeboxPlay in chunk (2,0) immediately BEFORE ticking the Allay.
    world.gameEvent(GameEventId::JukeboxPlay, Pos{36, 64, 8});
    require(allay->isDancing(),
            "Allay receives JukeboxPlay immediately after section move before tick");
  }
}

void testAuditWave2WardenCrossDimRaidAndItemAttributes() {
  // 1) Warden cross-dim target/sonic boom guard & hurtServer preserves lastWorld_.
  {
    World overworld(overworldDimensionType());
    World theEnd(endDimensionType());
    overworld.loadChunk(0, 0);
    theEnd.loadChunk(0, 0);

    auto warden =
        std::dynamic_pointer_cast<Warden>(createMob(overworld, "minecraft:warden"));
    auto player = std::make_shared<ServerPlayer>(
        theEnd, Vec3{4.5, 64.0, 4.5}, "EndVictim");
    player->creative = false;
    player->spectator = false;
    warden->setPos(2.5, 64.0, 4.5);
    overworld.addEntity(warden);
    theEnd.addEntity(player);

    require(!warden->canTargetEntity(player.get()),
            "Warden::canTargetEntity rejects cross-dimension player");
    const float hpBefore = player->health();
    require(!player->hurtServer(overworld,
                                DamageSource::fromKind(DamageKind::Magic,
                                                       warden.get(), warden.get()),
                                10.0f),
            "LivingEntity::hurtServer rejects damage from wrong World");
    require(player->health() == hpBefore && player->lastWorldPtr() == &theEnd,
            "cross-dim hurtServer never overwrites target lastWorld_ or health");

    // Even if AttackTarget memory is forcibly set to cross-dim player, sonic boom
    // must not fire and target is cleared cleanly.
    warden->brain().setMemory(MemoryModuleType::AttackTarget,
                              std::weak_ptr<LivingEntity>(player));
    warden->brain().setActiveActivityIfPossible(Activity::Fight);
    for (int i = 0; i < 40; ++i)
      overworld.tick(true);
    require(player->health() == hpBefore && player->lastWorldPtr() == &theEnd,
            "Warden sonic boom never damages cross-dimension target");
  }

  // 2) Raider dimension transfer unbinds from source Raid (members, leader, health).
  {
    World overworld(overworldDimensionType());
    World theEnd(endDimensionType());
    for (int cx = -1; cx <= 1; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        overworld.loadChunk(cx, cz);
    for (int cx = 5; cx <= 7; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        theEnd.loadChunk(cx, cz);
    overworld.setDifficulty(Difficulty::Normal);
    overworld.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
    overworld.setBlock(Pos{0, 64, 0}, Blocks::END_PORTAL.defaultState(), 3);

    auto player = std::make_shared<ServerPlayer>(
        overworld, Vec3{0.5, 64.0, 0.5}, "RaidOwner");
    player->creative = false;
    player->spectator = false;
    player->addEffect(MobEffectInstance{MobEffectId::RaidOmen, 100, 0});
    overworld.addEntity(player);
    Raid *raid = overworld.raids().createOrExtendRaid(overworld, *player, Pos{0, 64, 0});
    require(raid != nullptr, "raid created for cross-dim transfer test");

    auto vind = std::dynamic_pointer_cast<Vindicator>(
        createMob(overworld, "minecraft:vindicator"));
    vind->setPos(0.5, 64.0, 0.5);
    overworld.addEntity(vind);
    vind->setPatrolLeader(true);
    raid->setLeader(1, vind);
    raid->joinRaid(overworld, 1, vind, std::nullopt, true);
    require(raid->getTotalRaidersAlive() == 1 && raid->getLeader(1) != nullptr,
            "vindicator joined raid as wave 1 leader");

    auto findWorld = [&](std::string_view dim) -> World * {
      if (dim == "minecraft:overworld")
        return &overworld;
      if (dim == "minecraft:the_end")
        return &theEnd;
      return nullptr;
    };
    require(teleportEntityThroughPortal(overworld, vind, Pos{0, 64, 0},
                                        findWorld, {}, {}, {},
                                        PortalKind::EndPortal),
            "raider teleports to the_end");
    require(vind->currentRaid() == nullptr,
            "raider unbound from source raid on dimension transfer");
    require(raid->getTotalRaidersAlive() == 0 && raid->getLeader(1) == nullptr,
            "source raid removed migrated raider and cleared wave leader");
  }

  // 3) !minecraft:attribute_modifiers removes prototype weapon/armor stats in combat/equip.
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{4.5, 64.0, 4.5}, "AttrTester");
    player->creative = false;
    player->spectator = false;
    world.addEntity(player);

    // Weapon: normal diamond_sword vs !minecraft:attribute_modifiers diamond_sword.
    ItemStack normalSword = itemStack(Items::DIAMOND_SWORD, 1);
    ItemStack strippedSword =
        withRemovedItemComponent(normalSword, "minecraft:attribute_modifiers");
    player->setItemSlot(EquipmentSlot::MainHand, normalSword);
    require(player->attributeValue(AttributeId::AttackSpeed) < 3.9,
            "normal diamond_sword applies negative attack_speed modifier");
    auto victim1 = createMob(world, "minecraft:cow");
    victim1->setPos(5.5, 64.0, 4.5);
    world.addEntity(victim1);
    player->attackStrengthTicker = 100;
    require(player->attack(world, *victim1), "normal sword hits victim1");
    const float dmgNormal = victim1->maxHealth() - victim1->health();

    player->setItemSlot(EquipmentSlot::MainHand, strippedSword);
    require(std::abs(player->attributeValue(AttributeId::AttackSpeed) - 4.0) <
                1.0e-5,
            "!attribute_modifiers removes sword attack_speed modifier");
    auto victim2 = createMob(world, "minecraft:cow");
    victim2->setPos(5.5, 64.0, 4.5);
    world.addEntity(victim2);
    player->attackStrengthTicker = 100;
    require(player->attack(world, *victim2), "stripped sword hits victim2");
    const float dmgStripped = victim2->maxHealth() - victim2->health();
    require(dmgNormal > 6.5f && std::abs(dmgStripped - 1.0f) < 1.0e-4f,
            "!attribute_modifiers removes sword attack_damage bonus");

    // Armor: normal diamond_chestplate vs !minecraft:attribute_modifiers diamond_chestplate.
    ItemStack normalChest = itemStack(Items::DIAMOND_CHESTPLATE, 1);
    ItemStack strippedChest =
        withRemovedItemComponent(normalChest, "minecraft:attribute_modifiers");
    player->setItemSlot(EquipmentSlot::Chest, normalChest);
    require(player->armorValue() == 8 &&
                std::abs(player->attributeValue(AttributeId::ArmorToughness) -
                         2.0) < 1.0e-5,
            "normal diamond_chestplate grants armor=8 and toughness=2");
    player->setItemSlot(EquipmentSlot::Chest, strippedChest);
    require(player->armorValue() == 0 &&
                std::abs(player->attributeValue(AttributeId::ArmorToughness)) <
                    1.0e-5,
            "!attribute_modifiers removes diamond_chestplate armor & toughness");
  }
}

void testBatch2BSubsystem4ParityFixes(const std::filesystem::path &scratch) {
  // 1) S4C-P1-5: WorldBorder uses collision for movement (no pull-back clamp)
  //    and damages only players outside safe zone (mobs take no border damage).
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    world.loadChunk(1, 0);
    for (int x = 0; x < 32; ++x)
      for (int z = 0; z < 16; ++z)
        world.setBlock(Pos{x, 63, z}, Blocks::STONE.defaultState(), 0);
    world.worldBorder().setCenter(0.0, 0.0);
    world.worldBorder().setSize(20.0); // [-10, 10]
    world.worldBorder().setSafeZone(2.0);
    world.worldBorder().setDamagePerBlock(1.0);

    auto outsideMob = createMob(world, "minecraft:cow");
    require(outsideMob != nullptr, "cow created");
    outsideMob->setPos(15.5, 64.0, 0.5);
    outsideMob->setNoAi(true);
    world.addEntity(outsideMob);

    auto movingMob = createMob(world, "minecraft:zombie");
    require(movingMob != nullptr, "zombie created");
    movingMob->setPos(9.5, 64.0, 0.5);
    movingMob->setNoAi(true);
    world.addEntity(movingMob);

    auto surv = std::make_shared<ServerPlayer>(world, Vec3{15.5, 64.0, 0.5},
                                               "BorderSurv");
    surv->creative = false;
    surv->spectator = false;
    world.addEntity(surv);

    auto crea = std::make_shared<ServerPlayer>(world, Vec3{15.5, 64.0, 0.5},
                                               "BorderCrea");
    crea->creative = true;
    world.addEntity(crea);

    movingMob->deltaMovement = {3.0, 0.0, 0.0};
    world.tick();

    require(outsideMob->position.x >= 15.0,
            "outside mob is not pulled back inside border");
    require(std::abs(outsideMob->health() - outsideMob->maxHealth()) < 1.0e-4f,
            "mobs outside border take no OutOfBorder damage");
    require(surv->position.x >= 15.0,
            "outside survival player is not pulled back inside border");
    require(std::abs(surv->health() - 17.0f) < 1.0e-4f,
            "survival player outside safeZone takes OutOfBorder damage");
    require(std::abs(crea->health() - 20.0f) < 1.0e-4f,
            "creative player outside safeZone takes no OutOfBorder damage");
    require(movingMob->position.x <= 10.0,
            "mob moving into border is blocked by collision shape");
  }

  // 2) S4C-P1-6 & S4C-P1-7: Shared weather flags/timers across dimensions with
  //    local rain/thunder ramp, and night skip resets weather only when isRaining().
  {
    const auto dir = scratch / "s4c_weather_shared";
    std::filesystem::remove_all(dir);
    require(ensureWorldDirectory(dir, 26106), "ensureWorldDirectory weather");
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet worlds = ServerWorldSet::open(dir, opts);

    auto extra = std::make_unique<DimensionLevel>();
    extra->stem = {"custom:sky", "custom:sky", overworldDimensionType()};
    extra->stem.type.id = "custom:sky";
    extra->world =
        std::make_unique<World>(extra->stem.type, 1000000, "custom:sky");
    World *skyWorld = extra->world.get();
    worlds.levels().push_back(std::move(extra));
    worlds.bindNightSkippedObservers();

    DimensionLevel *ow = worlds.overworld();
    require(ow && ow->world, "overworld present");
    worlds.setWeatherParameters(0, 10, true, false);
    ow->world->setRainLevel(0.5f);
    skyWorld->setRainLevel(0.0f);

    worlds.tick(true, true);
    // Matches 26.1 MinecraftServer.tickChildren + ServerLevel.advanceWeatherCycle
    // (ServerLevel.java:699-759, 1779-1781): each weather-capable dimension
    // advances the shared weather countdown during its own tick in tick order
    // (2 skylight dimensions -> -2 per server tick; Nether/End do not advance).
    require(worlds.sharedWeather().rainTime == 8,
            "shared weather timer advances from each weather-capable dimension in tick order");
    require(ow->world->weather().rainTime == 8 &&
                skyWorld->weather().rainTime == 8,
            "both dimensions observe shared weather countdown");
    require(std::abs(ow->world->getRainLevel(1.0f) - 0.51f) < 1.0e-4f &&
                std::abs(skyWorld->getRainLevel(1.0f) - 0.01f) < 1.0e-4f,
            "rain strength ramps locally per dimension");

    // Tick-order visibility: when rainTime == 1, Overworld flips raining -> false
    // during its tick, so custom:sky sees !raining in the same server tick and ramps down.
    worlds.setWeatherParameters(0, 1, true, false);
    ow->world->setRainLevel(0.5f);
    skyWorld->setRainLevel(0.5f);
    worlds.tick(true, true);
    require(!worlds.sharedWeather().raining,
            "overworld flips shared raining flag at rainTime == 1");
    require(std::abs(ow->world->getRainLevel(1.0f) - 0.49f) < 1.0e-4f &&
                std::abs(skyWorld->getRainLevel(1.0f) - 0.49f) < 1.0e-4f,
            "second weather-capable dimension sees flipped shared state in same tick");

    // S4C-P1-7: Sleeping night skip does NOT reset weather when rainLevel <= 0.2f.
    WorldClockState night;
    night.totalTicks = 14000;
    worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, night);
    worlds.setWeatherParameters(0, 6000, true, true);
    ow->world->setRainLevel(0.05f);
    require(!ow->world->isRaining(),
            "rainLevel 0.05f is below isRaining() threshold 0.2");
    ow->world->observers().nightSkippedObserver();
    require(worlds.sharedWeather().raining && worlds.sharedWeather().thundering &&
                worlds.sharedWeather().rainTime == 6000,
            "night skip keeps weather flags when rainLevel <= 0.2f");

    // Once rainLevel exceeds 0.2f, night skip clears shared weather cycle.
    worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, night);
    ow->world->setRainLevel(0.25f);
    require(ow->world->isRaining(), "rainLevel 0.25f crosses isRaining() > 0.2");
    ow->world->observers().nightSkippedObserver();
    require(!worlds.sharedWeather().raining && !worlds.sharedWeather().thundering &&
                worlds.sharedWeather().rainTime == 0 &&
                worlds.sharedWeather().thunderTime == 0,
            "night skip resets shared weather once isRaining() is true");
    require(!skyWorld->weather().raining,
            "shared weather reset propagates to sibling dimensions");
  }

  // 3) S4D-P1-4 & S4D-P1-5: ServerWorldOptions::saveOnlyOnUnload defaults to
  //    false and ServerWorldSet::setAutoSaveEnabled toggles all chunk managers.
  {
    ServerWorldOptions defaultOpts;
    require(!defaultOpts.saveOnlyOnUnload,
            "ServerWorldOptions::saveOnlyOnUnload defaults to false");
    const auto dir = scratch / "s4d_autosave_toggle";
    std::filesystem::remove_all(dir);
    require(ensureWorldDirectory(dir, 26107), "ensureWorldDirectory autosave");
    ServerWorldSet worlds = ServerWorldSet::open(dir, defaultOpts);
    DimensionLevel *ow = worlds.overworld();
    require(ow && ow->chunkManager, "overworld chunkManager opened");
    require(!ow->chunkManager->saveOnlyOnUnload(),
            "chunkManager inherits saveOnlyOnUnload=false");
    require(worlds.autoSaveEnabled(), "autosave starts enabled");
    require(worlds.setAutoSaveEnabled(false), "setAutoSaveEnabled(false) changes state");
    require(!worlds.autoSaveEnabled() && !ow->chunkManager->autoSaveEnabled(),
            "autosave disabled across dimensions");
    require(!worlds.setAutoSaveEnabled(false),
            "second setAutoSaveEnabled(false) returns false (already off)");
    require(worlds.setAutoSaveEnabled(true), "setAutoSaveEnabled(true) re-enables");
    require(worlds.autoSaveEnabled() && ow->chunkManager->autoSaveEnabled(),
            "autosave re-enabled across dimensions");

    // S4D-P1-2: Spectator passed to setPlayer does not add tickets when
    // spectatorsGenerateChunks is false, and restores tickets when leaving spectator.
    ow->world->rules.spectatorsGenerateChunks = false;
    (void)ow->chunkManager->setPlayer(901, true, ChunkTicketPos{4, 4}, true);
    require(ow->chunkManager->ticketSources().players().find(901) ==
                ow->chunkManager->ticketSources().players().end(),
            "spectator with spectatorsGenerateChunks=false holds no loading tickets");
    (void)ow->chunkManager->setPlayer(901, true, ChunkTicketPos{4, 4}, false);
    require(ow->chunkManager->ticketSources().players().find(901) !=
                ow->chunkManager->ticketSources().players().end(),
            "non-spectator player holds loading tickets");
    (void)ow->chunkManager->removePlayer(901);

    worlds.flushAndSaveOnShutdown();
  }

  // 4) S4D-P1-6: Lightning only rolls in chunks whose center is within 128
  //    horizontal blocks (distSq < 16384.0) of a non-spectator player.
  {
    std::int64_t winningSeed = -1;
    for (std::int64_t s = 1; s < 2000000; ++s) {
      Random probe(s);
      if (probe.nextInt(100000) == 0) {
        winningSeed = s;
        break;
      }
    }
    require(winningSeed > 0, "found deterministic lightning RNG seed");

    World world(-64, 320);
    world.rules.randomTickSpeed = 0;
    world.rules.advanceWeather = false;
    world.rules.spawnMobs = false;
    world.customSpawnersEnabled = false;
    world.loadChunk(0, 0); // center (8, 8)
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.setBlock(Pos{x, 63, z}, Blocks::STONE.defaultState(), 0);
    world.setWeatherParameters(0, 6000, true, true);
    world.prepareWeather();
    require(world.isRaining() && world.isThundering(), "thunderstorm active");

    auto countBolts = [&]() {
      int n = 0;
      for (const auto &e : world.entities)
        if (dynamic_cast<LightningBolt *>(e.get()))
          ++n;
      return n;
    };

    // No players: must not roll lightning.
    world.random.setSeed(winningSeed);
    world.tick();
    require(countBolts() == 0, "no lightning without nearby players");

    // Non-spectator player at exact distance 128.0 (x=136.0, z=8.0 -> distSq == 16384.0):
    // strict '< 16384.0' excludes it.
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{136.0, 64.0, 8.0}, "LightningTester");
    player->creative = false;
    player->spectator = false;
    world.addEntity(player);
    world.random.setSeed(winningSeed);
    world.tick();
    require(countBolts() == 0, "no lightning at exact horizontal distance 128.0");

    // Spectator right at chunk center (8, 8): must not trigger lightning.
    player->setPos(8.0, 64.0, 8.0);
    player->spectator = true;
    world.random.setSeed(winningSeed);
    world.tick();
    require(countBolts() == 0, "spectator player does not trigger lightning");

    // Non-spectator inside 128.0 blocks (x=135.5, z=8.0 -> distSq < 16384.0): strikes!
    player->spectator = false;
    player->setPos(135.5, 64.0, 8.0);
    world.random.setSeed(winningSeed);
    world.tick();
    require(countBolts() == 1,
            "non-spectator within 128 horizontal blocks triggers lightning");
  }

  // 5) S4D-P1-9: End villages can start raids via dimension_.canStartRaid,
  //    while Nether and custom canStartRaid=false dimensions reject raids.
  {
    World endWorld(endDimensionType(), 1000000, "minecraft:the_end");
    endWorld.loadChunk(0, 0);
    endWorld.setDifficulty(Difficulty::Normal);
    endWorld.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
    auto endPlayer = std::make_shared<ServerPlayer>(
        endWorld, Vec3{0.5, 64.0, 0.5}, "EndRaider");
    endPlayer->spectator = false;
    endPlayer->creative = false;
    endWorld.addEntity(endPlayer);
    require(endWorld.canStartRaidAt(Pos{0, 64, 0}),
            "End dimension permits raids (canStartRaid=true)");
    Raid *endRaid = endWorld.raids().createOrExtendRaid(endWorld, *endPlayer,
                                                        Pos{0, 64, 0});
    require(endRaid != nullptr, "End village can start a raid");

    World netherWorld(netherDimensionType(), 1000000, "minecraft:the_nether");
    netherWorld.loadChunk(0, 0);
    netherWorld.setDifficulty(Difficulty::Normal);
    netherWorld.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
    auto netherPlayer = std::make_shared<ServerPlayer>(
        netherWorld, Vec3{0.5, 64.0, 0.5}, "NetherRaider");
    netherPlayer->spectator = false;
    netherWorld.addEntity(netherPlayer);
    require(!netherWorld.canStartRaidAt(Pos{0, 64, 0}),
            "Nether dimension rejects raids (canStartRaid=false)");
    require(netherWorld.raids().createOrExtendRaid(netherWorld, *netherPlayer,
                                                   Pos{0, 64, 0}) == nullptr,
            "Nether createOrExtendRaid returns nullptr");
  }

  // 6) S4D-P1-12: /tick sprint from frozen game runs 1 normal-rate game tick
  //    before starting the sprint countdown (ServerTickRateManager.java:70-103).
  {
    TickRateManager ticks;
    ticks.setFrozen(true);
    ticks.tick();
    require(ticks.isFrozen() && !ticks.runsNormally(),
            "frozen game tick sets runGameElements=false");

    require(!ticks.requestGameToSprint(5),
            "fresh sprint from frozen does not report interruption");
    require(ticks.isSprinting() && !ticks.isFrozen() && !ticks.runsNormally(),
            "requestGameToSprint unfreezes without prematurely setting runGameElements");
    require(ticks.remainingSprintTicks() == 5, "initial sprint budget is 5");

    // Iteration 1: checkShouldSprintThisTick returns false because runGameElements
    // is still false -> 1 normal-rate game tick executes and flips runGameElements=true.
    require(!ticks.checkShouldSprintThisTick(),
            "first iteration after sprint-from-frozen runs at normal rate");
    require(ticks.remainingSprintTicks() == 5,
            "normal-rate tick does not consume sprint budget");
    ticks.tick();
    require(ticks.runsNormally(),
            "normal-rate tick runs game elements and enables sprint next tick");

    // Iterations 2..6: sprint countdown consumes all 5 sprint ticks.
    int sprinted = 0;
    while (ticks.isSprinting() && ticks.checkShouldSprintThisTick()) {
      ticks.tick();
      require(ticks.runsNormally(), "sprint tick runs game elements");
      ticks.endTickWork();
      ++sprinted;
    }
    require(sprinted == 5, "exact 5 sprint ticks run after the 1 normal-rate tick");
    require(!ticks.isSprinting() && ticks.isFrozen(),
            "sprint completion restores prior frozen state");
    require(ticks.takeSprintReport().has_value(),
            "sprint completion produces report");
  }
}

void testBatchR1ServerWorldsParityFixes(const std::filesystem::path &scratch) {
  // 1) S4C-P1-4: ServerWorldSet::open heals corrupt level.dat from level.dat_old
  //    when !options.readOnly, while options.readOnly=true keeps disk untouched.
  {
    const auto dir = scratch / "batch_r1_level_dat_heal";
    std::filesystem::remove_all(dir);
    require(ensureWorldDirectory(dir, 91234), "create heal world");
    std::filesystem::copy_file(dir / "level.dat", dir / "level.dat_old",
                               std::filesystem::copy_options::overwrite_existing);
    {
      std::ofstream corrupt(dir / "level.dat",
                            std::ios::binary | std::ios::trunc);
      corrupt << "corrupted-level-dat-bytes";
    }

    ServerWorldOptions roOpts;
    roOpts.withChunkManagers = false;
    roOpts.readOnly = true;
    {
      ServerWorldSet roWorlds = ServerWorldSet::open(dir, roOpts);
      require(roWorlds.metadata().usedLevelDatOld &&
                  !roWorlds.metadata().restoredLevelDatFromOld,
              "readOnly ServerWorldSet::open falls back to level.dat_old without mutating disk");
    }

    ServerWorldOptions rwOpts;
    rwOpts.withChunkManagers = false;
    rwOpts.readOnly = false;
    {
      ServerWorldSet rwWorlds = ServerWorldSet::open(dir, rwOpts);
      require(rwWorlds.metadata().usedLevelDatOld &&
                  rwWorlds.metadata().restoredLevelDatFromOld,
              "writable ServerWorldSet::open heals corrupt level.dat from level.dat_old");
    }
    const WorldMetadata healed = loadWorldMetadata(dir, false);
    require(!healed.usedLevelDatOld && healed.seed == 91234,
            "subsequent read-only load reads healed level.dat directly");
  }

  // 2) S4D-P1-13: ServerWorldSet::findRespawnDimension, createCommandSourceStack,
  //    and createGameLoopCommandSource match Java 26.1 respawn dim/pos + GAMEMASTER.
  {
    const auto dir = scratch / "batch_r1_schedule_source";
    std::filesystem::remove_all(dir);
    require(ensureWorldDirectory(dir, 91235), "create schedule source world");
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet worlds = ServerWorldSet::open(dir, opts);
    DimensionLevel *ow = worlds.overworld();
    DimensionLevel *nether = worlds.find("minecraft:the_nether");
    require(ow && ow->world && nether && nether->world,
            "overworld and nether present");

    const command::Source defaultLoop = worlds.createGameLoopCommandSource();
    require(defaultLoop.world == ow->world.get() &&
                defaultLoop.permissionLevel == 2 && defaultLoop.silent &&
                defaultLoop.name == "Server",
            "default game-loop source uses Overworld, level 2, silent");

    worlds.setWorldSpawn(Pos{12, 70, -8}, "minecraft:the_nether");
    require(worlds.findRespawnDimension() == nether,
            "findRespawnDimension resolves Nether spawn dimension");
    const command::Source netherLoop = worlds.createGameLoopCommandSource(2);
    require(netherLoop.world == nether->world.get() &&
                netherLoop.position.x == 12.0 &&
                netherLoop.position.y == 70.0 &&
                netherLoop.position.z == -8.0 &&
                netherLoop.permissionLevel == 2 && netherLoop.silent,
            "game-loop source uses Nether respawn dim and spawn position");
    const command::Source ownerSrc = worlds.createCommandSourceStack();
    require(ownerSrc.world == nether->world.get() &&
                ownerSrc.permissionLevel == 4 && !ownerSrc.silent,
            "createCommandSourceStack uses OWNER level 4 and non-silent output");

    worlds.metadata().spawnDimension = "minecraft:nonexistent_dim";
    require(worlds.findRespawnDimension() == ow,
            "findRespawnDimension falls back to Overworld for unknown dimension");
  }

  // 3) S4D-P1-4 + S4D-P1-5 + /save-off: ServerWorldSet::saveAllChunks handles
  //    /save-all [flush] even under /save-off, periodic autosave skips terrain
  //    under /save-off while keeping metadata & POIs flushing, and periodic
  //    autosave with autoSaveEnabled scans dirty resident chunks even under freeze.
  {
    const auto dir = scratch / "batch_r1_save_all_and_off";
    std::filesystem::remove_all(dir);
    require(ensureWorldDirectory(dir, 91236), "create save-all world");
    // Seed a valid chunk (0, 0) in Overworld's 26.1 region directory.
    const auto owRegion = defaultRegionDirectory(dir);
    const auto owPoi = owRegion.parent_path() / "poi";
    std::filesystem::create_directories(owRegion);
    {
      nbt::RootTag root;
      root.name = "Level";
      root.value = nbt::Tag::makeCompound();
      root.value.put("DataVersion", num(3, 4786));
      root.value.put("xPos", num(3, 0));
      root.value.put("zPos", num(3, 0));
      root.value.put("Status", nbt::Tag::makeString("minecraft:full"));
      root.value.put("isLightOn", num(1, 1));
      nbt::Tag stone = nbt::Tag::makeCompound();
      stone.put("Name", nbt::Tag::makeString("minecraft:stone"));
      nbt::Tag states = nbt::Tag::makeCompound();
      nbt::Tag pal = nbt::Tag::makeList(10);
      pal.asList().push_back(std::move(stone));
      states.put("palette", std::move(pal));
      nbt::Tag sec = nbt::Tag::makeCompound();
      sec.put("Y", num(1, 0));
      sec.put("block_states", std::move(states));
      nbt::Tag secs = nbt::Tag::makeList(10);
      secs.asList().push_back(std::move(sec));
      root.value.put("sections", std::move(secs));
      require(region::writeChunkNbt(owRegion, 0, 0, nbt::writeRoot(root)).wrote,
              "seed region chunk (0,0)");
    }

    ServerWorldOptions opts;
    opts.withChunkManagers = true;
    {
      ServerWorldSet worlds = ServerWorldSet::open(dir, opts);
      DimensionLevel *ow = worlds.overworld();
      require(ow && ow->world && ow->chunkManager, "ow manager ready");
      (void)ow->chunkManager->setForced(ChunkTicketPos{0, 0}, true);
      for (int i = 0; i < 400 && !ow->world->isChunkLoaded(0, 0); ++i) {
        ow->chunkManager->pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      require(ow->world->isChunkLoaded(0, 0), "chunk (0,0) loaded");

      // Under /save-off: edit block + place/occupy POI.
      require(worlds.setAutoSaveEnabled(false), "disable autosave (/save-off)");
      require(ow->chunkManager->setBlock(Pos{2, 4, 2},
                                         Blocks::COMPOSTER.defaultState(), 2),
              "place composter under /save-off");
      require(ow->world->pois().acquireTicket(PoiPos{2, 4, 2}),
              "claim composter POI under /save-off");

      // Periodic autosave (flush=false, force=false) under /save-off:
      // must NOT write terrain chunk, MUST flush POI and metadata!
      require(worlds.saveAllChunks(/*flush=*/false, /*force=*/false) == 0,
              "periodic autosave under /save-off submits 0 terrain saves");
      const auto stDuringOff = ow->chunkManager->lifecycleStatus({0, 0});
      require(stDuringOff &&
                  stDuringOff->dirtyVersion > stDuringOff->savedDirtyVersion,
              "terrain chunk stays dirty under /save-off periodic autosave");
      require(!ow->world->pois().hasDirtyChunks(),
              "dirty POI flushed during periodic autosave even under /save-off");

      // Explicit /save-all flush (flush=true, force=true) under /save-off:
      // MUST write and flush the dirty force-loaded chunk!
      require(worlds.saveAllChunks(/*flush=*/true, /*force=*/true) >= 1,
              "/save-all flush forces save under /save-off");
      const auto stAfterFlush = ow->chunkManager->lifecycleStatus({0, 0});
      require(stAfterFlush &&
                  stAfterFlush->savedDirtyVersion >= stAfterFlush->dirtyVersion,
              "force-loaded chunk is clean after /save-all flush under /save-off");

      // Re-enable autosave (/save-on), edit a block, and run periodic autosave
      // WITHOUT ticking (simulating /tick freeze): dirty resident chunk saves!
      require(worlds.setAutoSaveEnabled(true), "re-enable autosave (/save-on)");
      require(ow->chunkManager->setBlock(Pos{3, 4, 3},
                                         Blocks::DIAMOND_BLOCK.defaultState(), 2),
              "edit under /tick freeze");
      require(worlds.saveAllChunks(/*flush=*/false, /*force=*/false) >= 1,
              "periodic autosave scans dirty resident chunks even during /tick freeze");
      for (int i = 0; i < 400; ++i) {
        ow->chunkManager->pump();
        auto st = ow->chunkManager->lifecycleStatus({0, 0});
        if (st && st->savedDirtyVersion >= st->dirtyVersion)
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      const auto stAfterPeriodic = ow->chunkManager->lifecycleStatus({0, 0});
      require(stAfterPeriodic &&
                  stAfterPeriodic->savedDirtyVersion >=
                      stAfterPeriodic->dirtyVersion,
              "periodic autosave completes write of resident edit");
      worlds.flushAndSaveOnShutdown();
    }

    // Verify both edits & POI ticket persisted on disk!
    const region::ReadResult raw =
        region::RegionFileCache(owRegion).readChunk(0, 0);
    require(raw.status == region::ReadStatus::Found, "chunk persisted on disk");
    const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(raw.nbt);
    require(decoded.status == terrain::DecodeStatus::Ok, "saved chunk decodes");
    const DecodedPoiChunk poiOnDisk =
        loadPoiChunkFromRegion(owPoi, 0, 0, -4, 19);
    require(poiOnDisk.status == DecodedPoiChunk::Status::Ok &&
                poiOnDisk.sections.size() == 1 &&
                poiOnDisk.sections[0].entries.size() == 1 &&
                poiOnDisk.sections[0].entries[0].freeTickets() == 0,
            "claimed POI persisted cleanly across /save-off and /save-all");
  }

  // Track 4-C P1: ServerWorldSet::open propagates spawnDimension/spawnYaw/spawnPitch
  // from WorldMetadata into every loaded DimensionLevel::world.
  {
    const auto dir = scratch / "track4c_world_spawn_rotation";
    std::filesystem::remove_all(dir);
    require(ensureWorldDirectory(dir, 26109), "ensureWorldDirectory spawn rot");
    WorldMetadata meta = loadWorldMetadata(dir);
    setWorldMetadataSpawn(meta, Pos{18, 71, -9}, "minecraft:the_nether", 67.5f,
                          -12.5f);
    saveWorldMetadata(dir, meta);

    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet worlds = ServerWorldSet::open(dir, opts);
    DimensionLevel *ow = worlds.overworld();
    require(ow && ow->world, "overworld loaded for spawn rotation check");
    require(ow->world->worldSpawn == Pos{18, 71, -9} &&
                ow->world->worldSpawnDimension() == "minecraft:the_nether" &&
                std::abs(ow->world->worldSpawnYaw - 67.5f) < 1.0e-4f &&
                std::abs(ow->world->worldSpawnPitch - (-12.5f)) < 1.0e-4f,
            "ServerWorldSet::open propagates worldSpawn pos/dimension/yaw/pitch");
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
    runTimed("p0_3_raid", testAuditP03RaidStopSurvivingRaiders);
    runTimed("p0_4_allay", testAuditP04AllayChunkUnloadGameEventListener);
    runTimed("p2_cross_dim_ai", testAuditP2CrossDimensionAiTarget);
    runTimed("p2_mace_smash", testAuditP2MaceSmashDamageKind);
    runTimed("wave2_riding_allay",
             testAuditWave2CrossChunkRidingAndSectionRelocation);
    runTimed("wave2_warden_raid_attr",
             testAuditWave2WardenCrossDimRaidAndItemAttributes);
    runTimed("batch2b_subsystem4_parity", [&] {
      testBatch2BSubsystem4ParityFixes(scratch);
    });
    runTimed("batch_r1_server_worlds_parity", [&] {
      testBatchR1ServerWorldsParityFixes(scratch);
    });

    std::cout << "audit fixes world tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "audit fixes world test failure: " << error.what() << '\n';
    return 1;
  }
}
