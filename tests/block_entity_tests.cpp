#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#ifdef TUFF_HAVE_PROTOCOL
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#endif

#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

using namespace tuff;

// Compile-time zero-vtable verification across all BlockEntity types.
static_assert(!std::is_polymorphic_v<BlockEntity>);
static_assert(!std::is_polymorphic_v<PistonMovingBlockEntity>);
static_assert(!std::is_polymorphic_v<BrewingStandBlockEntity>);
static_assert(!std::is_polymorphic_v<ContainerBlockEntity>);
static_assert(!std::is_polymorphic_v<ChestBlockEntity>);
static_assert(!std::is_polymorphic_v<BarrelBlockEntity>);
static_assert(!std::is_polymorphic_v<DispenserBlockEntity>);
static_assert(!std::is_polymorphic_v<HopperBlockEntity>);
static_assert(!std::is_polymorphic_v<ComparatorBlockEntity>);
static_assert(!std::is_polymorphic_v<UnknownBlockEntity>);

namespace {

void testDeferredContainerRegistration() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 4};
  auto &t = world.blockEntityTickers();
  world.observers().blockEntityTicker = [&](World &w) {
    assert(t.tickingUnifiedBlockEntities && t.tickingContainerBlockEntities);
    assert(w.setBlock(pos, Blocks::HOPPER.defaultState(), 3));
    assert(t.pendingContainerTickers.size() == 1);
    assert(w.removeBlock(pos, false));
    assert(w.setBlock(pos, Blocks::HOPPER.defaultState(), 3));
    assert(t.pendingContainerTickers.size() == 2);
  };
  world.tick();
  world.observers().blockEntityTicker = {};
  assert(!t.tickingUnifiedBlockEntities && !t.tickingContainerBlockEntities);
  assert(t.containerTickers.empty() && t.unifiedBlockEntityTickers.empty());
  assert(t.pendingUnifiedBlockEntityTickers.size() == 1);
  assert(t.pendingContainerTickers.size() == 1);
  assert(t.pendingContainerTickers.front().get() == t.containerTickerSlots.at(pos));
  world.tick();
  assert(t.pendingContainerTickers.empty() && t.containerTickers.size() == 1);
  assert(t.unifiedBlockEntityTickers.size() == 1);
  assert(t.unifiedBlockEntityTickers.front().container == t.containerTickerSlots.at(pos));
}

int gGenericTickerCalls = 0;

void testGenericTickerFn(World &, Pos, const BlockState &, BlockEntity &) {
  ++gGenericTickerCalls;
}

std::size_t countItemEntities(const World &world) {
  std::size_t count = 0;
  for (const auto &entity : world.entities) {
    if (entity && !entity->isRemoved() &&
        entity->typeName() == "minecraft:item") {
      ++count;
    }
  }
  return count;
}

void testDescriptorsAndCast() {
  const auto &pistonDesc = blockEntityTypeDesc(BlockEntityType::Piston);
  assert(pistonDesc.type == BlockEntityType::Piston);
  assert(pistonDesc.id == "minecraft:piston");
  assert(pistonDesc.hasCustomTicker());
  assert(pistonDesc.clientSynced());
  assert(!pistonDesc.isContainer());
  assert(pistonDesc.buildUpdateTag != nullptr);
  assert(pistonDesc.create != nullptr);

  const auto &chestDesc = blockEntityTypeDesc(BlockEntityType::Chest);
  assert(chestDesc.id == "minecraft:chest");
  assert(chestDesc.isContainer());
  assert(!chestDesc.hasCustomTicker());
  assert(!chestDesc.clientSynced());

  const auto &hopperDesc = blockEntityTypeDesc(BlockEntityType::Hopper);
  assert(hopperDesc.id == "minecraft:hopper");
  assert(hopperDesc.isContainer());
  assert(hopperDesc.hasCustomTicker());

  const auto &compDesc = blockEntityTypeDesc(BlockEntityType::Comparator);
  assert(compDesc.id == "minecraft:comparator");
  assert(compDesc.analogOutput != nullptr);

  const auto &shulkerDesc = blockEntityTypeDesc(BlockEntityType::ShulkerBox);
  assert(shulkerDesc.type == BlockEntityType::ShulkerBox);
  assert(shulkerDesc.id == "minecraft:shulker_box");
  assert(shulkerDesc.isContainer());
  assert(shulkerDesc.singleMenuTypeId == 20);
  assert(shulkerDesc.hasCustomTicker());
  assert(!shulkerDesc.clientSynced());

  const auto &oobDesc = blockEntityTypeDesc(BlockEntityType::Count);
  assert(oobDesc.type == BlockEntityType::Unknown);

  assert(blockEntityTypeById("minecraft:piston") == BlockEntityType::Piston);
  assert(blockEntityTypeById("piston") == BlockEntityType::Piston);
  assert(blockEntityTypeById("minecraft:chest") == BlockEntityType::Chest);
  assert(blockEntityTypeById("trapped_chest") == BlockEntityType::TrappedChest);
  assert(blockEntityTypeById("minecraft:barrel") == BlockEntityType::Barrel);
  assert(blockEntityTypeById("dispenser") == BlockEntityType::Dispenser);
  assert(blockEntityTypeById("minecraft:dropper") == BlockEntityType::Dropper);
  assert(blockEntityTypeById("hopper") == BlockEntityType::Hopper);
  assert(blockEntityTypeById("comparator") == BlockEntityType::Comparator);
  assert(blockEntityTypeById("minecraft:shulker_box") ==
         BlockEntityType::ShulkerBox);
  assert(blockEntityTypeById("shulker_box") == BlockEntityType::ShulkerBox);
  assert(blockEntityTypeById("minecraft:nonexistent") ==
         BlockEntityType::Unknown);
  assert(blockEntityTypeById("") == BlockEntityType::Unknown);

  assert(blockEntityTypeForBlock(defaultState("moving_piston")) ==
         BlockEntityType::Piston);
  assert(blockEntityTypeForBlock(defaultState("chest")) ==
         BlockEntityType::Chest);
  assert(blockEntityTypeForBlock(defaultState("trapped_chest")) ==
         BlockEntityType::TrappedChest);
  assert(blockEntityTypeForBlock(defaultState("barrel")) ==
         BlockEntityType::Barrel);
  assert(blockEntityTypeForBlock(defaultState("dispenser")) ==
         BlockEntityType::Dispenser);
  assert(blockEntityTypeForBlock(defaultState("dropper")) ==
         BlockEntityType::Dropper);
  assert(blockEntityTypeForBlock(defaultState("hopper")) ==
         BlockEntityType::Hopper);
  assert(blockEntityTypeForBlock(defaultState("comparator")) ==
         BlockEntityType::Comparator);
  assert(blockEntityTypeForBlock(defaultState("shulker_box")) ==
         BlockEntityType::ShulkerBox);
  assert(blockEntityTypeForBlock(defaultState("red_shulker_box")) ==
         BlockEntityType::ShulkerBox);
  assert(blockEntityTypeForBlock(defaultState("air")) ==
         BlockEntityType::Unknown);
  assert(blockEntityTypeForBlock(defaultState("smooth_stone")) ==
         BlockEntityType::Unknown);

  auto chest = std::make_shared<ChestBlockEntity>(Pos{1, 64, 2}, false);
  std::shared_ptr<BlockEntity> baseChest = chest;
  const BlockEntity *constBaseChest = baseChest.get();

  assert(blockEntityCast<BlockEntity>(baseChest.get()) == baseChest.get());
  assert(blockEntityCast<const BlockEntity>(constBaseChest) == constBaseChest);
  assert(blockEntityCast<ChestBlockEntity>(baseChest.get()) == chest.get());
  assert(blockEntityCast<const ChestBlockEntity>(constBaseChest) ==
         chest.get());
  assert(blockEntityCast<ContainerBlockEntity>(baseChest.get()) ==
         chest.get());
  assert(blockEntityCast<ContainerBlockEntity>(baseChest) == chest);
  assert(blockEntityCast<const ContainerBlockEntity>(
             std::shared_ptr<const BlockEntity>(baseChest)) == chest);
  assert(blockEntityCast<ComparatorBlockEntity>(baseChest.get()) == nullptr);
  assert(blockEntityCast<PistonMovingBlockEntity>(baseChest) == nullptr);
  assert(blockEntityCast<ChestBlockEntity>(static_cast<BlockEntity *>(nullptr)) ==
         nullptr);
}

void testWorldLifecycleAndFlags256() {
  World world;
  world.loadChunk(0, 0);

  // Create and get via setBlock / ensureBlockEntity.
  const Pos dropPos{4, 64, 4};
  assert(world.setBlock(dropPos, defaultState("chest"), 3));
  auto chest = world.getBlockEntity<ChestBlockEntity>(dropPos);
  assert(chest != nullptr);
  assert(chest->pos == dropPos);
  assert(!chest->removed);
  chest->setItem(0, itemStack("diamond", 3));
  assert(countItemEntities(world) == 0);

  // Replace block with normal flags (3): drops contents and marks BE removed.
  assert(world.setBlock(dropPos, defaultState("smooth_stone"), 3));
  assert(chest->removed);
  assert(world.getBlockEntity(dropPos) == nullptr);
  assert(countItemEntities(world) == 1);

  // Replace block with flags & 256: suppresses item drops while still removing BE.
  const Pos suppressPos{6, 64, 4};
  assert(world.setBlock(suppressPos, defaultState("chest"), 3));
  auto suppressedChest = world.getBlockEntity<ChestBlockEntity>(suppressPos);
  assert(suppressedChest != nullptr);
  suppressedChest->setItem(0, itemStack("emerald", 5));
  assert(world.setBlock(suppressPos, defaultState("smooth_stone"), 3 | 256));
  assert(suppressedChest->removed);
  assert(world.getBlockEntity(suppressPos) == nullptr);
  assert(countItemEntities(world) == 1);

  // ComparatorBlockEntity signal + removal.
  const Pos compPos{8, 64, 4};
  assert(world.setBlock(compPos, defaultState("comparator"), 3));
  world.setComparatorOutput(compPos, 11);
  assert(world.comparatorOutput(compPos) == 11);
  auto comp = world.getBlockEntity<ComparatorBlockEntity>(compPos);
  assert(comp != nullptr);
  assert(comp->outputSignal == 11);
  assert(blockEntityTypeDesc(BlockEntityType::Comparator)
             .analogOutput(world, compPos, world.getBlock(compPos), *comp) ==
         11);
  assert(world.setBlock(compPos, defaultState("air"), 3));
  assert(comp->removed);
  assert(world.getBlockEntity(compPos) == nullptr);
  assert(world.comparatorOutput(compPos) == 0);

  // UnknownBlockEntity lossless preservation.
  // 注意：Batch 4 之后 `minecraft:banner` 已经是注册类型（BlockEntityType::Banner），
  // 不再走 UnknownBlockEntity 路径。这里用一个**确实未注册**的 id 来覆盖未知类型的
  // 无损保留语义；Banner 自身的往返由 tests/block_entity_registry_tests.cpp 覆盖。
  nbt::Tag rawTag = nbt::Tag::makeCompound();
  {
    rawTag.put("id", nbt::Tag::makeString("minecraft:not_a_real_block_entity"));
    rawTag.put("x", nbt::Tag::makeInt(2));
    rawTag.put("y", nbt::Tag::makeInt(65));
    rawTag.put("z", nbt::Tag::makeInt(3));
    rawTag.put("CustomName", nbt::Tag::makeString("{\"text\":\"Clan\"}"));

    nbt::Tag patterns = nbt::Tag::makeList(10);
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("pattern", nbt::Tag::makeString("minecraft:stripe_top"));
    patterns.asList().push_back(std::move(entry));
    rawTag.put("patterns", std::move(patterns));
  }
  auto unknown = loadBlockEntityFromNbt(rawTag, defaultState("smooth_stone"));
  assert(unknown != nullptr);
  assert(unknown->type == BlockEntityType::Unknown);
  world.setBlockEntity(unknown);
  auto fetchedUnknown = world.getBlockEntity<UnknownBlockEntity>({2, 65, 3});
  assert(fetchedUnknown != nullptr);
  assert(fetchedUnknown->rawId == "minecraft:not_a_real_block_entity");
  const nbt::Tag saved = saveBlockEntityWithId(*fetchedUnknown);
  assert(saved.get("id") &&
         saved.get("id")->asStringView() == "minecraft:not_a_real_block_entity");
  assert(saved.get("CustomName") &&
         saved.get("CustomName")->asStringView() == "{\"text\":\"Clan\"}");
  assert(saved.get("patterns") && saved.get("patterns")->asList().size() == 1);
  assert(saved.get("patterns")->asList()[0].get("pattern")->asStringView() ==
         "minecraft:stripe_top");
  const auto chunkBeTags = world.snapshotChunkBlockEntities(0, 0);
  assert(chunkBeTags.size() == 1);
  assert(chunkBeTags[0].get("CustomName")->asStringView() ==
         "{\"text\":\"Clan\"}");

  // genericBlockEntityTickers invocation and deactivation when removed = true.
  gGenericTickerCalls = 0;
  world.blockEntityTickers().enqueueUnifiedTicker(UnifiedBlockEntityTicker{
      BlockEntityTickerKind::Generic, nullptr, nullptr,
      GenericBlockEntityTicker{fetchedUnknown, fetchedUnknown->pos,
                               &testGenericTickerFn}});
  world.tick();
  world.tick();
  assert(gGenericTickerCalls == 2);
  fetchedUnknown->removed = true;
  world.tick();
  assert(gGenericTickerCalls == 2);
  assert(world.blockEntityTickers().unifiedBlockEntityTickers.empty());
}

#ifdef TUFF_HAVE_PROTOCOL
using namespace tuff::net;

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> packets;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    assert(body && bytes.empty());
    Reader in(*body);
    const int id = in.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(in.pos),
                  body->end());
    packets.push_back({id, std::move(payload)});
  }
  return packets;
}

void joinPlayer(Session &session, const ProtocolData &data,
                const std::string &name) {
  Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(frame(0, out.data));

  out = {};
  out.string(name);
  out.raw(Uuid{});
  session.receive(frame(0, out.data));
  (void)drainPackets(session);

  session.receive(frame(3, {}));
  (void)drainPackets(session);

  out = {};
  out.varInt(0);
  session.receive(frame(7, out.data));
  (void)drainPackets(session);

  session.receive(frame(3, {}));
  assert(session.phase() == Phase::Play);
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
}

void testProtocolBlockEntitySync(const std::filesystem::path &assetsDir) {
  const ProtocolData data(assetsDir);
  const Registry &registry = data.registry;
  const int blockEntityDataId =
      data.packet("play", "clientbound", "block_entity_data");
  assert(blockEntityDataId == 6);
  assert(registry.blockEntityTypeId("minecraft:piston") == 11);
  assert(registry.blockEntityTypeId("minecraft:chest") == 1);
  assert(registry.blockEntityTypeId("minecraft:comparator") == 19);
  assert(registry.blockEntityTypeId("minecraft:nonexistent") == -1);
  assert(registry.blockEntityTypeId("") == -1);

  // Verify encodeNetworkNbt matches 26.1 FriendlyByteBuf::writeNbt /
  // encodeMovingPistonNbt byte-for-byte.
  auto piston = std::make_shared<PistonMovingBlockEntity>(
      Pos{3, 66, 5}, defaultState("redstone_block"), Direction::East, true,
      false);
  piston->progress = 1.0f;
  piston->progressO = 0.5f;

  nbt::Tag updateTag = nbt::Tag::makeCompound();
  assert(blockEntityTypeDesc(BlockEntityType::Piston)
             .buildUpdateTag(*piston, updateTag));
  const Bytes netNbt = encodeNetworkNbt(updateTag);
  const Bytes pistonNbt = encodeMovingPistonNbt(
      PistonSnapshot{piston->pos, piston->movedState, piston->direction,
                     piston->progressO, piston->extending, piston->source});
  assert(netNbt == pistonNbt);
  assert(!netNbt.empty() && netNbt.front() == 0x0A && netNbt.back() == 0x00);

  // TAG_End and empty compound edge cases.
  assert(encodeNetworkNbt(nbt::Tag{}) == (Bytes{0x00}));
  nbt::Tag emptyCompound = nbt::Tag::makeCompound();
  assert(encodeNetworkNbt(emptyCompound) == (Bytes{0x0A, 0x00}));

  // ProtocolChunkSnapshot + encodeChunk generic BE encoding.
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock(piston->pos,
                    defaultState("moving_piston").with("facing", "east"));
  world.setBlockEntity(piston);
  // Chest is listed in a full chunk, without inventory data or a separate
  // incremental update packet.
  world.setBlock(Pos{4, 66, 5}, defaultState("chest"), 3);

  ChunkSnapshot chunkSnap = world.snapshotChunk(0, 0);
  assert(chunkSnap.blockEntities.size() == 2);
  assert(chunkSnap.blockEntities[1].typeId == "minecraft:chest");
  assert(chunkSnap.blockEntities[1].updateTag.asCompound().empty());
  assert(chunkSnap.blockEntities[0].pos == piston->pos);
  assert(chunkSnap.blockEntities[0].typeId == "minecraft:piston");

  // Also test generic per-BE typeId + skipping unknown BE type in
  // prepareChunkSnapshot/encodeChunk.
  ChunkSnapshot multiSnap = chunkSnap;
  nbt::Tag extraComp = nbt::Tag::makeCompound();
  extraComp.put("k", nbt::Tag::makeString("v"));
  multiSnap.blockEntities.push_back(
      ChunkBlockEntitySnapshot{Pos{7, 67, 8}, "minecraft:chest", extraComp});
  multiSnap.blockEntities.push_back(ChunkBlockEntitySnapshot{
      Pos{9, 67, 9}, "minecraft:not_in_registry", extraComp});

  const ProtocolChunkSnapshot proto =
      prepareChunkSnapshot(std::move(multiSnap), registry);
  assert(proto.blockEntities.size() == 3);
  assert((proto.blockEntities[1].pos == Pos{4, 66, 5}));
  assert(proto.blockEntities[1].typeId == 1);
  assert(proto.blockEntities[1].nbt == Bytes{0});
  assert(proto.blockEntities[0].pos == piston->pos);
  assert(proto.blockEntities[0].typeId == 11);
  assert(proto.blockEntities[0].nbt == pistonNbt);
  assert((proto.blockEntities[2].pos == Pos{7, 67, 8}));
  assert(proto.blockEntities[2].typeId == 1);
  assert(proto.blockEntities[2].nbt == encodeNetworkNbt(extraComp));

  const Bytes encodedChunk = encodeChunk(proto, 0, 0, registry);
  Reader cr(encodedChunk);
  assert(cr.i32() == 0 && cr.i32() == 0);
  const int heightmapCount = cr.varInt();
  for (int i = 0; i < heightmapCount; ++i) {
    (void)cr.varInt();
    const int longs = cr.varInt();
    cr.raw(static_cast<std::size_t>(longs) * 8);
  }
  const int sectionBytes = cr.varInt();
  cr.raw(static_cast<std::size_t>(sectionBytes));
  assert(cr.varInt() == 3);
  assert(cr.u8() == (((3 & 15) << 4) | (5 & 15)));
  assert(cr.i16() == 66);
  assert(cr.varInt() == 11);
  assert(Bytes(encodedChunk.begin() + static_cast<std::ptrdiff_t>(cr.pos),
               encodedChunk.begin() + static_cast<std::ptrdiff_t>(cr.pos) +
                   static_cast<std::ptrdiff_t>(pistonNbt.size())) == pistonNbt);
  cr.raw(pistonNbt.size());
  assert(cr.u8() == 0x45 && cr.i16() == 66);
  assert(cr.varInt() == 1 && cr.u8() == 0);
  assert(cr.u8() == (((7 & 15) << 4) | (8 & 15)));
  assert(cr.i16() == 67);
  assert(cr.varInt() == 1);
  const Bytes extraNbt = encodeNetworkNbt(extraComp);
  assert(Bytes(encodedChunk.begin() + static_cast<std::ptrdiff_t>(cr.pos),
               encodedChunk.begin() + static_cast<std::ptrdiff_t>(cr.pos) +
                   static_cast<std::ptrdiff_t>(extraNbt.size())) == extraNbt);

  // encodeBlockEntityData & encodeBlockEntityUpdatePacket wire format.
  const Bytes emptyTagPacket = encodeBlockEntityData(piston->pos, 11, {});
  {
    Reader r(emptyTagPacket);
    assert(r.position() == piston->pos);
    assert(r.varInt() == 11);
    assert(r.u8() == 0x00);
    assert(r.empty());
  }
  const std::optional<Bytes> pistonPacket =
      encodeBlockEntityUpdatePacket(*piston, registry);
  assert(pistonPacket.has_value());
  {
    Reader r(*pistonPacket);
    assert(r.position() == piston->pos);
    assert(r.varInt() == 11);
    const auto tail = r.raw(r.remaining());
    assert(Bytes(tail.begin(), tail.end()) == pistonNbt);
  }
  auto chestBe = world.getBlockEntity(Pos{4, 66, 5});
  assert(chestBe != nullptr);
  assert(!encodeBlockEntityUpdatePacket(*chestBe, registry).has_value());

  // Reloading a 3x3 End portal must create all nine client renderers.
  {
    World portals;
    portals.loadChunk(0, 0);
    for (int x = 4; x <= 6; ++x)
      for (int z = 4; z <= 6; ++z)
        portals.setBlock({x, 64, z}, Blocks::END_PORTAL.defaultState(), 2);
    const auto snapshot = prepareChunkSnapshot(portals.snapshotChunk(0, 0), registry);
    assert(snapshot.blockEntities.size() == 9);
    const Bytes packet = encodeChunk(snapshot, 0, 0, registry);
    Reader reader(packet);
    reader.raw(8);
    for (int n = reader.varInt(); n > 0; --n) {
      (void)reader.varInt();
      reader.raw(static_cast<std::size_t>(reader.varInt()) * 8);
    }
    reader.raw(static_cast<std::size_t>(reader.varInt()));
    assert(reader.varInt() == 9);
    bool seen[3][3]{};
    for (int i = 0; i < 9; ++i) {
      const int xz = reader.u8();
      const int x = xz >> 4, z = xz & 15;
      assert(x >= 4 && x <= 6 && z >= 4 && z <= 6);
      assert(!seen[x - 4][z - 4]);
      seen[x - 4][z - 4] = true;
      assert(reader.i16() == 64);
      assert(reader.varInt() == registry.blockEntityTypeId("minecraft:end_portal"));
      assert(reader.u8() == 0);
      const auto be = portals.getBlockEntity({x, 64, z});
      assert(be && !encodeBlockEntityUpdatePacket(*be, registry));
    }
  }

  // Session + World::blockEntitySyncObserver + notifyBlockEntityUpdate.
  world.loadChunk(8, 8);
  ServerOptions nearOpts;
  nearOpts.spawn = {8.5, 66.0, 8.5};
  nearOpts.viewDistance = 2;
  nearOpts.chunks = {{0, 0}};
  nearOpts.playerId = 101;
  ServerOptions farOpts;
  farOpts.spawn = {136.5, 66.0, 136.5};
  farOpts.viewDistance = 2;
  farOpts.chunks = {{8, 8}};
  farOpts.playerId = 102;

  Session watching(world, data, nearOpts);
  Session far(world, data, farOpts);
  std::vector<Session *> sessions{&watching, &far};
  world.observers().blockEntitySyncObserver = [&](const BlockEntity &be) {
    for (Session *s : sessions)
      if (!s->closed())
        s->blockEntityUpdated(be);
  };

  joinPlayer(watching, data, "Watcher");
  joinPlayer(far, data, "FarPlayer");
  (void)drainPackets(watching);
  (void)drainPackets(far);

  world.notifyBlockEntityUpdate(piston->pos);

  const auto watchedPackets = drainPackets(watching);
  const auto farPackets = drainPackets(far);
  assert(farPackets.empty());
  assert(watchedPackets.size() == 1);
  assert(watchedPackets[0].id == blockEntityDataId);
  assert(watchedPackets[0].payload == *pistonPacket);

  // Direct Session::sendBlockEntityData with empty NBT writes TAG_End (0x00).
  watching.sendBlockEntityData(piston->pos, 11, {});
  const auto directPackets = drainPackets(watching);
  assert(directPackets.size() == 1);
  assert(directPackets[0].id == blockEntityDataId);
  assert(directPackets[0].payload == emptyTagPacket);
}
#endif

void testBlockEntityTypeDescHooksAndMetadata() {
  // 1. O(1) Block::blockEntityType() parity with blockEntityTypeForBlock().
  struct BlockTypeCase {
    const Block *block;
    BlockEntityType expected;
  };
  const BlockTypeCase cases[] = {
      {&Blocks::MOVING_PISTON, BlockEntityType::Piston},
      {&Blocks::CHEST, BlockEntityType::Chest},
      {&Blocks::COPPER_CHEST, BlockEntityType::Chest},
      {&Blocks::WAXED_OXIDIZED_COPPER_CHEST, BlockEntityType::Chest},
      {&Blocks::TRAPPED_CHEST, BlockEntityType::TrappedChest},
      {&Blocks::BARREL, BlockEntityType::Barrel},
      {&Blocks::DISPENSER, BlockEntityType::Dispenser},
      {&Blocks::DROPPER, BlockEntityType::Dropper},
      {&Blocks::HOPPER, BlockEntityType::Hopper},
      {&Blocks::COMPARATOR, BlockEntityType::Comparator},
      {&Blocks::AIR, BlockEntityType::Unknown},
      {&Blocks::CAVE_AIR, BlockEntityType::Unknown},
      {&Blocks::SMOOTH_STONE, BlockEntityType::Unknown},
      {&Blocks::REDSTONE_WIRE, BlockEntityType::Unknown},
  };
  for (const auto &c : cases) {
    assert(c.block->blockEntityType() == c.expected);
    assert(blockEntityTypeForBlock(c.block->defaultState()) == c.expected);
  }

  // 2. isContainerBlockEntityType parity with BlockEntityTypeDesc::isContainer.
  for (std::uint8_t raw = 0; raw < static_cast<std::uint8_t>(BlockEntityType::Count);
       ++raw) {
    const auto t = static_cast<BlockEntityType>(raw);
    assert(isContainerBlockEntityType(t) == blockEntityTypeDesc(t).isContainer());
  }

  // 3. Dedicated save/load hooks: Hopper writes/reads TransferCooldown while
  // generic Chest save/load does not.
  const auto &chestDesc = blockEntityTypeDesc(BlockEntityType::Chest);
  const auto &trappedDesc = blockEntityTypeDesc(BlockEntityType::TrappedChest);
  const auto &barrelDesc = blockEntityTypeDesc(BlockEntityType::Barrel);
  const auto &dispenserDesc = blockEntityTypeDesc(BlockEntityType::Dispenser);
  const auto &dropperDesc = blockEntityTypeDesc(BlockEntityType::Dropper);
  const auto &hopperDesc = blockEntityTypeDesc(BlockEntityType::Hopper);
  const auto &pistonDesc = blockEntityTypeDesc(BlockEntityType::Piston);
  const auto &compDesc = blockEntityTypeDesc(BlockEntityType::Comparator);

  assert(hopperDesc.saveAdditional != chestDesc.saveAdditional);
  assert(hopperDesc.loadAdditional != chestDesc.loadAdditional);
  assert(trappedDesc.preRemoveSideEffects != chestDesc.preRemoveSideEffects);
  assert(trappedDesc.onOpenCountChanged != nullptr);
  assert(barrelDesc.onOpenCountChanged != nullptr);
  assert(chestDesc.onOpenCountChanged != nullptr);
  assert(chestDesc.triggerEvent != nullptr);
  assert(trappedDesc.triggerEvent != nullptr);
  assert(hopperDesc.registerTicker != nullptr);
  assert(hopperDesc.unregisterTicker != nullptr);
  assert(hopperDesc.onBlockStateUpdated != nullptr);
  assert(pistonDesc.registerTicker != nullptr);
  assert(pistonDesc.unregisterTicker != nullptr);
  assert(pistonDesc.onLoaded != nullptr);
  assert(!pistonDesc.autoEnsureOnPlace());
  assert(chestDesc.autoEnsureOnPlace());
  assert(compDesc.autoEnsureOnPlace());

  auto chest = std::make_shared<ChestBlockEntity>(Pos{1, 64, 1}, false);
  chest->setItem(0, itemStack("minecraft:stone", 2));
  const nbt::Tag chestSaved = saveBlockEntityWithId(*chest);
  assert(chestSaved.get("Items") != nullptr);
  assert(chestSaved.get("TransferCooldown") == nullptr);

  auto hopper = std::make_shared<HopperBlockEntity>(Pos{2, 64, 1});
  hopper->cooldownTime = 7;
  hopper->setItem(0, itemStack("minecraft:diamond", 1));
  const nbt::Tag hopperSaved = saveBlockEntityWithId(*hopper);
  assert(hopperSaved.get("TransferCooldown") != nullptr);
  assert(hopperSaved.get("TransferCooldown")->asNumber() == 7);
  auto hopperLoaded = blockEntityCast<HopperBlockEntity>(loadBlockEntityFromNbt(
      hopperSaved, Blocks::HOPPER.defaultState().with("facing", "east")));
  assert(hopperLoaded != nullptr);
  assert(hopperLoaded->cooldownTime == 7);
  assert(hopperLoaded->facing == Direction::East);

  // 4. Container menu descriptors on BlockEntityTypeDesc.
  assert(chestDesc.menuTypeId(27) == 2 && chestDesc.menuTypeId(54) == 5);
  assert(chestDesc.menuTitle(27) == "Chest" &&
         chestDesc.menuTitle(54) == "Large Chest");
  assert(trappedDesc.menuTypeId(27) == 2 && trappedDesc.menuTypeId(54) == 5);
  assert(trappedDesc.menuTitle(27) == "Trapped Chest" &&
         trappedDesc.menuTitle(54) == "Large Chest");
  assert(barrelDesc.menuTypeId(27) == 2 && barrelDesc.menuTitle(27) == "Barrel");
  assert(dispenserDesc.menuTypeId(9) == 6 &&
         dispenserDesc.menuTitle(9) == "Dispenser");
  assert(dropperDesc.menuTypeId(9) == 6 &&
         dropperDesc.menuTitle(9) == "Dropper");
  assert(hopperDesc.menuTypeId(5) == 16 &&
         hopperDesc.menuTitle(5) == "Item Hopper");
  assert(pistonDesc.menuTypeId(27) == -1 && pistonDesc.menuTitle(27).empty());
  assert(compDesc.menuTypeId(27) == -1 && compDesc.menuTitle(27).empty());

  // 5. TrappedChest pre-remove neighbor update vs regular Chest NOT firing
  // trapped-chest neighbor updates on removeContainerEntity.
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 1);

  // Regular chest above a QC-primed dispenser: removeContainerEntity(notify=true)
  // must NOT trigger a trapped-chest neighbor update on the dispenser below.
  const Pos regChestPos{4, 65, 4};
  const Pos regBudPos{4, 64, 4};
  world.setBlock(regChestPos, Blocks::CHEST.defaultState(), 3);
  world.rawSetBlock(regBudPos,
                    Blocks::DISPENSER.defaultState().with("triggered", "false"));
  world.rawSetBlock({5, 65, 4}, Blocks::REDSTONE_BLOCK.defaultState());
  world.removeContainerEntity(regChestPos, false, true);
  assert(world.getBlock(regBudPos).getView("triggered") == "false");

  // Trapped chest in the exact same geometry: removeContainerEntity(notify=true)
  // dispatches trappedChestPreRemove and updates neighbors at pos and pos.below().
  const Pos trapChestPos{10, 65, 4};
  const Pos trapBudPos{10, 64, 4};
  world.setBlock(trapChestPos, Blocks::TRAPPED_CHEST.defaultState(), 3);
  world.rawSetBlock(trapBudPos,
                    Blocks::DISPENSER.defaultState().with("triggered", "false"));
  world.rawSetBlock({11, 65, 4}, Blocks::REDSTONE_BLOCK.defaultState());
  world.removeContainerEntity(trapChestPos, false, true);
  assert(world.getBlock(trapBudPos).getView("triggered") == "true");

  // 6. Barrel open state toggle via BlockEntityTypeDesc::onOpenCountChanged.
  const Pos barrelPos{6, 65, 10};
  world.setBlock(barrelPos, Blocks::BARREL.defaultState(), 3);
  assert(!openOf(world.getBlock(barrelPos)));
  containerUpdateOpenCount(world, barrelPos, world.getBlock(barrelPos), +1);
  assert(openOf(world.getBlock(barrelPos)));
  containerUpdateOpenCount(world, barrelPos, world.getBlock(barrelPos), -1);
  assert(!openOf(world.getBlock(barrelPos)));

  // 7. Analog output signal dispatch via Block -> BlockEntityTypeDesc::analogOutput.
  const Pos analogChestPos{2, 65, 10};
  world.setBlock(analogChestPos, Blocks::CHEST.defaultState(), 3);
  auto analogChest = world.getBlockEntity<ChestBlockEntity>(analogChestPos);
  assert(analogChest != nullptr);
  assert(hasAnalogOutputSignal(world.getBlock(analogChestPos)));
  assert(comparatorAnalogOutput(world, analogChestPos,
                                world.getBlock(analogChestPos),
                                Direction::North) == 0);
  analogChest->setItem(0, itemStack("minecraft:stone", 64));
  assert(comparatorAnalogOutput(world, analogChestPos,
                                world.getBlock(analogChestPos),
                                Direction::North) == 1);
  // Missing BE safely returns 0.
  world.removeBlockEntity(analogChestPos);
  assert(comparatorAnalogOutput(world, analogChestPos,
                                world.getBlock(analogChestPos),
                                Direction::North) == 0);

  // BrewingStandBlockEntity descriptor, ticker registration, and BrewTime/Fuel NBT round-trip.
  const Pos standPos{5, 64, 5};
  world.setBlock(standPos, Blocks::BREWING_STAND.defaultState(), 3);
  auto stand = brewingStandEntityAt(world, standPos);
  assert(stand != nullptr);
  assert(blockEntityTypeById("minecraft:brewing_stand") == BlockEntityType::BrewingStand);
  assert(blockEntityTypeDesc(BlockEntityType::BrewingStand).singleMenuTypeId == 11);
  stand->brewTime = 240;
  stand->fuel = 17;
  stand->setItem(3, itemStack("minecraft:nether_wart", 2));
  const nbt::Tag saved = saveBlockEntityWithId(*stand);
  auto loadedBe = loadBlockEntityFromNbt(saved, world.getBlock(standPos));
  auto *loadedStand = blockEntityCast<BrewingStandBlockEntity>(loadedBe.get());
  assert(loadedStand != nullptr && loadedStand->brewTime == 240 &&
         loadedStand->fuel == 17 &&
         loadedStand->brewingIngredient == "minecraft:nether_wart");

  // Furnace / BlastFurnace / Smoker descriptors, supported(), analogOutput, and NBT round-trip.
  assert(Blocks::FURNACE.supported() && Blocks::BLAST_FURNACE.supported() &&
         Blocks::SMOKER.supported());
  assert(blockEntityTypeById("minecraft:furnace") == BlockEntityType::Furnace);
  assert(blockEntityTypeById("minecraft:blast_furnace") ==
         BlockEntityType::BlastFurnace);
  assert(blockEntityTypeById("minecraft:smoker") == BlockEntityType::Smoker);
  assert(blockEntityTypeDesc(BlockEntityType::Furnace).singleMenuTypeId == 14);
  assert(blockEntityTypeDesc(BlockEntityType::BlastFurnace).singleMenuTypeId ==
         10);
  assert(blockEntityTypeDesc(BlockEntityType::Smoker).singleMenuTypeId == 22);

  const Pos furnacePos{7, 64, 5};
  world.setBlock(furnacePos, Blocks::FURNACE.defaultState(), 3);
  assert(hasAnalogOutputSignal(world.getBlock(furnacePos)));
  auto furnace = furnaceEntityAt(world, furnacePos);
  assert(furnace != nullptr);
  furnace->litTimeRemaining = 1200;
  furnace->litTotalTime = 1600;
  furnace->cookingTimer = 75;
  furnace->cookingTotalTime = 200;
  furnace->recipesUsed["minecraft:iron_ingot_from_smelting_raw_iron"] = 3;
  furnace->setItem(0, itemStack("minecraft:raw_iron", 4));
  furnace->setItem(1, itemStack("minecraft:coal", 2));
  furnace->setItem(2, itemStack("minecraft:iron_ingot", 3));
  furnace->cookingTimer = 75; // preserve after setItem(0)

  const nbt::Tag savedFurnace = saveBlockEntityWithId(*furnace);
  auto loadedFurnaceBe =
      loadBlockEntityFromNbt(savedFurnace, world.getBlock(furnacePos));
  auto *loadedFurnace =
      blockEntityCast<AbstractFurnaceBlockEntity>(loadedFurnaceBe.get());
  assert(loadedFurnace != nullptr);
  assert(loadedFurnace->type == BlockEntityType::Furnace);
  assert(loadedFurnace->litTimeRemaining == 1200);
  assert(loadedFurnace->litTotalTime == 1600);
  assert(loadedFurnace->cookingTimer == 75);
  assert(loadedFurnace->cookingTotalTime == 200);
  assert(loadedFurnace->recipesUsed.at(
             "minecraft:iron_ingot_from_smelting_raw_iron") == 3);
  assert(loadedFurnace->getItem(0).id() == "minecraft:raw_iron");
  assert(loadedFurnace->getItem(1).id() == "minecraft:coal");
  assert(loadedFurnace->getItem(2).id() == "minecraft:iron_ingot");
}

} // namespace

int main(int argc, char **argv) {
  testDeferredContainerRegistration();
  testDescriptorsAndCast();
  testWorldLifecycleAndFlags256();
  testBlockEntityTypeDescHooksAndMetadata();
#ifdef TUFF_HAVE_PROTOCOL
  if (argc < 2) {
    std::cerr << "missing protocol775 assets directory argument\n";
    return 1;
  }
  testProtocolBlockEntitySync(argv[1]);
#else
  (void)argc;
  (void)argv;
#endif
  std::cout << "block_entity_tests passed\n";
  return 0;
}
