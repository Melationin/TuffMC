// BeaconBlockEntity / BeaconMenu / ServerboundSetBeaconPacket 行为断言。
//
// 源码依据：
//   * net/minecraft/world/level/block/entity/BeaconBlockEntity.java
//   * net/minecraft/world/level/block/BeaconBlock.java
//   * net/minecraft/world/inventory/BeaconMenu.java
//   * net/minecraft/network/protocol/game/ServerboundSetBeaconPacket.java
#include "tuff/network/beacon_menu.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

static_assert(!std::is_polymorphic_v<BeaconBlockEntity>,
              "BeaconBlockEntity must stay non-polymorphic");

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("Beacon test failed: " + msg);
}

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> out;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    require(body.has_value() && bytes.empty(), "valid framed output packet");
    Reader r(*body);
    const int id = r.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(r.pos),
                  body->end());
    out.push_back({id, std::move(payload)});
  }
  return out;
}

std::vector<CapturedPacket> joinPlayer(Session &session,
                                       const ProtocolData &data,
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
  auto pkts = drainPackets(session);
  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  auto ack = drainPackets(session);
  pkts.insert(pkts.end(), ack.begin(), ack.end());
  return pkts;
}

void sendUseItemOn(Session &session, const ProtocolData &data, Pos pos) {
  Writer w;
  w.varInt(0);
  w.position(pos);
  w.varInt(static_cast<int>(Direction::Up));
  w.f32(0.5f);
  w.f32(0.5f);
  w.f32(0.5f);
  w.bool_(false);
  w.bool_(false);
  w.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "use_item_on"), w.data));
}

void sendContainerClick(Session &session, const ProtocolData &data, int cid,
                        int slot, int button, int mode) {
  Writer w;
  w.varInt(cid);
  w.varInt(1);
  w.i16(static_cast<std::int16_t>(slot));
  w.u8(static_cast<std::uint8_t>(button));
  w.varInt(mode);
  w.varInt(0);
  w.bool_(false);
  session.receive(
      frame(data.packet("play", "serverbound", "container_click"), w.data));
}

void setCreativeSlot(Session &session, const ProtocolData &data, int slot,
                     const ItemStack &stack) {
  Writer w;
  w.i16(static_cast<std::int16_t>(slot));
  if (stack.empty()) {
    w.varInt(0);
  } else {
    w.varInt(stack.count);
    w.varInt(data.registry.itemId(stack.item()));
    w.varInt(0);
    w.varInt(0);
  }
  session.receive(
      frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
            w.data));
}

void sendSetBeaconPacket(Session &session, const ProtocolData &data,
                         std::optional<int> primary,
                         std::optional<int> secondary) {
  Writer w;
  w.bool_(primary.has_value());
  if (primary)
    w.varInt(*primary);
  w.bool_(secondary.has_value());
  if (secondary)
    w.varInt(*secondary);
  session.receive(
      frame(data.packet("play", "serverbound", "set_beacon"), w.data));
}

std::optional<int> lastOpenScreenType(const std::vector<CapturedPacket> &pkts,
                                      const ProtocolData &data, int cid) {
  const int pktId = data.packet("play", "clientbound", "open_screen");
  std::optional<int> result;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    if (r.varInt() == cid)
      result = r.varInt();
  }
  return result;
}

struct DecodedContent {
  std::vector<ItemStack> slots;
};

std::optional<DecodedContent>
lastContainerContent(const std::vector<CapturedPacket> &pkts,
                     const ProtocolData &data, int cid) {
  const int pktId = data.packet("play", "clientbound", "container_set_content");
  std::optional<DecodedContent> result;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    if (r.varInt() != cid)
      continue;
    const int stateId = r.varInt();
    (void)stateId;
    const int count = r.varInt();
    DecodedContent dc;
    for (int i = 0; i < count; ++i)
      dc.slots.push_back(readItemStack(r, data.registry));
    (void)readItemStack(r, data.registry);
    require(r.empty(), "container_set_content fully consumed");
    result = std::move(dc);
  }
  return result;
}

std::map<int, int> collectContainerData(const std::vector<CapturedPacket> &pkts,
                                        const ProtocolData &data, int cid) {
  const int pktId = data.packet("play", "clientbound", "container_set_data");
  std::map<int, int> props;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    if (r.varInt() != cid)
      continue;
    const int prop = r.i16();
    props[prop] = r.i16();
  }
  return props;
}

void buildChunkFloor(World &world) {
  world.loadChunk(0, 0);
  for (int lx = 0; lx < 16; ++lx)
    for (int lz = 0; lz < 16; ++lz)
      world.rawSetBlock({lx, 63, lz}, Blocks::STONE.defaultState());
  world.primeHeightmaps(0, 0);
}

void setIronLayer(World &world, int y, int step) {
  for (int lx = 4 - step; lx <= 4 + step; ++lx)
    for (int lz = 4 - step; lz <= 4 + step; ++lz)
      world.rawSetBlock({lx, y, lz}, Blocks::IRON_BLOCK.defaultState());
}

std::shared_ptr<BeaconBlockEntity> makeBeacon(World &world, Pos pos) {
  world.setBlock(pos, Blocks::BEACON.defaultState(), 3);
  auto beacon = beaconEntityAt(world, pos);
  require(beacon != nullptr, "beacon block entity created on place");
  return beacon;
}

void tickBeacon(World &world, std::shared_ptr<BeaconBlockEntity> &beacon,
                Pos pos) {
  for (int i = 0; i < 3; ++i)
    blockEntityTypeDesc(BlockEntityType::Beacon)
        .tickServer(world, pos, world.getBlock(pos), *beacon);
}

// ===========================================================================
// 1. NBT：saveAdditional / loadAdditional / getUpdateTag
// ===========================================================================
void testNbtRoundTrip() {
  // 空状态：只写 id/x/y/z + Levels（26.1 saveAdditional 无条件写 Levels）。
  {
    auto beacon = std::make_shared<BeaconBlockEntity>(Pos{1, 64, 1},
                                                      Blocks::BEACON.defaultState());
    const nbt::Tag saved = saveBlockEntityWithId(*beacon);
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "Levels"}));
    assert(saved.get("id")->asStringView() == "minecraft:beacon");
    assert(saved.get("Levels")->asNumber() == 0);

    auto again = blockEntityCast<BeaconBlockEntity>(
        loadBlockEntityFromNbt(saved, Blocks::BEACON.defaultState()));
    assert(again && !again->primaryPower && !again->secondaryPower &&
           !again->customName && !again->lockKey && again->levels == 0);
    const nbt::Tag savedAgain = saveBlockEntityWithId(*again);
    // 空状态 save -> load -> save 逐字节恒等。
    assert(saved == savedAgain);
  }

  // 完整往返：primary/secondary/CustomName/lock/extraNbt。
  {
    BeaconBlockEntity beacon(Pos{2, 70, 2}, Blocks::BEACON.defaultState());
    beacon.primaryPower = MobEffectId::Speed;
    beacon.secondaryPower = MobEffectId::Regeneration;
    beacon.customName = nbt::Tag::makeString("My Beacon");
    beacon.lockKey = nbt::Tag::makeString("secret");
    beacon.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    beacon.extraNbt->put("custom_key", nbt::Tag::makeInt(7));
    const nbt::Tag saved = saveBlockEntityWithId(beacon);
    const nbt::Tag *primary = saved.get("primary_effect");
    const nbt::Tag *secondary = saved.get("secondary_effect");
    assert(primary && primary->asStringView() == "minecraft:speed");
    assert(secondary && secondary->asStringView() == "minecraft:regeneration");
    assert(saved.get("CustomName")->asStringView() == "My Beacon");
    assert(saved.get("lock")->asStringView() == "secret");
    assert(saved.get("custom_key") != nullptr);

    auto again = blockEntityCast<BeaconBlockEntity>(
        loadBlockEntityFromNbt(saved, Blocks::BEACON.defaultState()));
    assert(again && again->primaryPower == MobEffectId::Speed &&
           again->secondaryPower == MobEffectId::Regeneration);
    assert(again->hasCustomName());
    assert(again->customName->asStringView() == "My Beacon");
    assert(again->lockKey && again->lockKey->asStringView() == "secret");
    assert(again->extraNbt && again->extraNbt->get("custom_key") != nullptr);
    assert(saveBlockEntityWithId(*again) == saved);
  }

  // 非法效果字符串被 filterEffect 丢弃；等级不读回（由 updateBase 重算）。
  {
    BeaconBlockEntity beacon(Pos{3, 64, 3}, Blocks::BEACON.defaultState());
    beacon.primaryPower = MobEffectId::Speed;
    beacon.levels = 4;
    nbt::Tag saved = saveBlockEntityWithId(beacon);
    saved.put("primary_effect",
              nbt::Tag::makeString("minecraft:invisibility"));
    auto loaded = blockEntityCast<BeaconBlockEntity>(
        loadBlockEntityFromNbt(saved, Blocks::BEACON.defaultState()));
    assert(loaded && !loaded->primaryPower);
    assert(loaded->levels == 0);
    assert(BeaconBlockEntity::decodeEffect(1) == MobEffectId::Speed);
    assert(BeaconBlockEntity::decodeEffect(0) == std::nullopt);
    assert(BeaconBlockEntity::encodeEffect(MobEffectId::Regeneration) == 10);
  }

  // getUpdateTag = saveCustomOnly：不含 metadata，且带当前效果。
  {
    BeaconBlockEntity beacon(Pos{4, 64, 4}, Blocks::BEACON.defaultState());
    beacon.secondaryPower = MobEffectId::Haste;
    nbt::Tag update = nbt::Tag::makeCompound();
    const BlockEntityTypeDesc &desc =
        blockEntityTypeDesc(BlockEntityType::Beacon);
    assert(desc.clientSynced() && desc.buildUpdateTag);
    assert(desc.buildUpdateTag(beacon, update));
    assert(update.get("primary_effect") == nullptr);
    assert(update.get("secondary_effect")->asStringView() ==
           "minecraft:haste");
    assert(update.get("Levels")->asNumber() == 0);
  }
}

// ===========================================================================
// 2. 金字塔等级与天空光柱
// ===========================================================================
void testPyramidLevels() {
  for (int level = 0; level <= 4; ++level) {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    for (int step = 1; step <= level; ++step)
      setIronLayer(world, 64 - step, step);
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);
    beacon->primaryPower = MobEffectId::Speed;
    tickBeacon(world, beacon, pos);
    assert(beacon->levels == level);
    assert(beacon->hasBeam() == (level > 0));
    assert(beacon->beamSections.size() == 1);
  }

  // 每一种合法底座方块单独一层都算 level 1。
  const Block *bases[] = {&Blocks::IRON_BLOCK, &Blocks::GOLD_BLOCK,
                          &Blocks::DIAMOND_BLOCK, &Blocks::EMERALD_BLOCK,
                          &Blocks::NETHERITE_BLOCK};
  for (const Block *base : bases) {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    for (int lx = 3; lx <= 5; ++lx)
      for (int lz = 3; lz <= 5; ++lz)
        world.rawSetBlock({lx, 63, lz}, base->defaultState());
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);
    beacon->primaryPower = MobEffectId::Speed;
    tickBeacon(world, beacon, pos);
    assert(beacon->levels == 1);
  }

  // 缺一块的第 2 层把等级卡在 1。
  {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    setIronLayer(world, 63, 1);
    setIronLayer(world, 62, 2);
    world.rawSetBlock({2, 62, 2}, Blocks::AIR.defaultState());
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);
    beacon->primaryPower = MobEffectId::Speed;
    tickBeacon(world, beacon, pos);
    assert(beacon->levels == 1);
  }
}

void testBeamObstruction() {
  // 无遮挡：光柱存在。
  {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    setIronLayer(world, 63, 1);
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);
    beacon->primaryPower = MobEffectId::Speed;
    tickBeacon(world, beacon, pos);
    assert(beacon->hasBeam() && beacon->levels == 1);
  }

  // 不透明方块挡光：beamSections 清空，hasBeam 为 false。
  {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    setIronLayer(world, 63, 1);
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);
    beacon->primaryPower = MobEffectId::Speed;
    tickBeacon(world, beacon, pos);
    assert(beacon->hasBeam());

    world.setBlock({4, 65, 4}, Blocks::STONE.defaultState(), 3);
    tickBeacon(world, beacon, pos);
    assert(!beacon->hasBeam());
    assert(beacon->beamSections.empty());
  }

  // 染色玻璃让光柱通过并给该段着色。
  {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    setIronLayer(world, 63, 1);
    world.rawSetBlock({4, 65, 4}, Blocks::RED_STAINED_GLASS.defaultState());
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);
    beacon->primaryPower = MobEffectId::Speed;
    tickBeacon(world, beacon, pos);
    assert(beacon->hasBeam());
    assert(!beacon->beamSections.empty());
    bool tinted = false;
    for (const auto &section : beacon->beamSections)
      if (section.color == 11546150)
        tinted = true;
    assert(tinted);
  }
}

// ===========================================================================
// 3. 80 刻效果广播
// ===========================================================================
std::shared_ptr<ServerPlayer> addPlayer(World &world, Pos feet,
                                        std::string_view name) {
  auto player = std::make_shared<ServerPlayer>(world, Vec3{feet.x + 0.5,
                                                           double(feet.y),
                                                           feet.z + 0.5},
                                               std::string(name));
  world.addEntity(player);
  return player;
}

void testEffectBroadcast() {
  World world;
  buildChunkFloor(world);
  const Pos pos{4, 64, 4};
  for (int step = 1; step <= 4; ++step)
    setIronLayer(world, 64 - step, step);
  world.primeHeightmaps(0, 0);
  world.setGameTime(0);
  auto beacon = makeBeacon(world, pos);
  auto inside = addPlayer(world, {8, 64, 4}, "Inside");
  auto outside = addPlayer(world, {8, 0, 4}, "Outside");

  beacon->primaryPower = MobEffectId::Speed;
  beacon->secondaryPower = MobEffectId::Speed;
  tickBeacon(world, beacon, pos);
  assert(beacon->levels == 4);

  const MobEffectInstance *speed = inside->getEffect(MobEffectId::Speed);
  assert(speed && speed->amplifier == 1);
  assert(speed->duration == (9 + 4 * 2) * 20);
  assert(!outside->getEffect(MobEffectId::Speed));
  assert(!outside->getEffect(MobEffectId::Regeneration));
}

void testEffectBroadcastPrimarySecondary() {
  World world;
  buildChunkFloor(world);
  const Pos pos{4, 64, 4};
  for (int step = 1; step <= 4; ++step)
    setIronLayer(world, 64 - step, step);
  world.primeHeightmaps(0, 0);
  world.setGameTime(0);
  auto beacon = makeBeacon(world, pos);
  auto inside = addPlayer(world, {8, 64, 4}, "Inside");
  beacon->primaryPower = MobEffectId::Speed;
  beacon->secondaryPower = MobEffectId::Regeneration;
  tickBeacon(world, beacon, pos);
  const MobEffectInstance *speed = inside->getEffect(MobEffectId::Speed);
  const MobEffectInstance *regen = inside->getEffect(MobEffectId::Regeneration);
  assert(speed && speed->amplifier == 0);
  assert(regen && regen->amplifier == 0);

  // 等级 < 4 时不施加 secondary。
  World low;
  buildChunkFloor(low);
  const Pos lowPos{4, 64, 4};
  setIronLayer(low, 63, 1);
  low.primeHeightmaps(0, 0);
  low.setGameTime(0);
  auto lowBeacon = makeBeacon(low, lowPos);
  auto lowPlayer = addPlayer(low, {8, 64, 4}, "Low");
  lowBeacon->primaryPower = MobEffectId::Haste;
  lowBeacon->secondaryPower = MobEffectId::Regeneration;
  tickBeacon(low, lowBeacon, lowPos);
  assert(lowBeacon->levels == 1);
  assert(lowPlayer->getEffect(MobEffectId::Haste));
  assert(!lowPlayer->getEffect(MobEffectId::Regeneration));
}

// S3D-P2-1：信标效果查询使用 `new AABB(pos).inflate(range).expandTowards(0, height, 0)`
// 并按玩家包围盒相交判定（含 `NO_SPECTATORS`），而非仅检查脚部坐标。
void testEffectBroadcastAabbIntersection() {
  World world;
  buildChunkFloor(world);
  const Pos pos{4, 64, 4};
  setIronLayer(world, 63, 1); // levels == 1, range == 20 -> AABB [-16, 44, -16] .. [25, 469, 25]
  world.primeHeightmaps(0, 0);
  world.setGameTime(0);
  auto beacon = makeBeacon(world, pos);
  beacon->primaryPower = MobEffectId::Speed;

  auto spawnAt = [&](Vec3 p, const char *name) {
    auto player = std::make_shared<ServerPlayer>(world, p, name);
    world.addEntity(player);
    return player;
  };
  // 脚部 X=25.2 > maxX=25.0，但包围盒 [24.9, 25.5] 与信标 AABB 相交。
  auto edgeX = spawnAt(Vec3{25.2, 64.0, 4.5}, "EdgeX");
  // 脚部 Y=43.0 < minY=44.0，但包围盒 [43.0, 44.8] 与信标 AABB 相交。
  auto edgeY = spawnAt(Vec3{4.5, 43.0, 4.5}, "EdgeY");
  // 包围盒 [25.0, 25.6] 仅贴边（AABB.intersects 严格不等），不相交；
  // 玩家宽度为 float(0.6f)，精确半宽为 double(0.6f) * 0.5。
  const double exactTouchingX = 25.0 + static_cast<double>(0.6f) * 0.5;
  auto touchingX = spawnAt(Vec3{exactTouchingX, 64.0, 4.5}, "TouchingX");
  // 旁观者在范围内也不受 `getEntitiesOfClass(Player.class, bb)` 影响。
  auto spectator = spawnAt(Vec3{6.5, 64.0, 4.5}, "Spectator");
  spectator->setSpectator(true);

  tickBeacon(world, beacon, pos);
  require(beacon->levels == 1, "aabb test beacon is level 1");
  require(edgeX->hasEffect(MobEffectId::Speed),
          "player intersecting beacon AABB horizontally receives effect");
  require(edgeY->hasEffect(MobEffectId::Speed),
          "player intersecting beacon AABB vertically below minY receives effect");
  require(!touchingX->hasEffect(MobEffectId::Speed),
          "player only touching AABB boundary does not intersect");
  require(!spectator->hasEffect(MobEffectId::Speed),
          "spectator player is excluded from beacon effects");
}

// ===========================================================================
// 4. BeaconMenu 协议流
// ===========================================================================
void testBeaconMenuWire(const ProtocolData &data) {
  World world;
  buildChunkFloor(world);
  const Pos pos{4, 64, 5};
  world.setBlock(pos, Blocks::BEACON.defaultState(), 3);
  world.primeHeightmaps(0, 0);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 7301;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "BeaconTester");
  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::EMERALD, 1));
  setCreativeSlot(session, data, 37, itemStack(Items::EMERALD, 1));
  session.setGameMode(0);
  (void)drainPackets(session);

  auto beacon = beaconEntityAt(world, pos);
  require(beacon != nullptr, "beacon entity exists");
  // 直接设定等级，隔离地验证菜单/数据包路径（金字塔已在其它用例覆盖）。
  beacon->setDataValue(BeaconBlockEntity::kDataLevels, 4);

  sendUseItemOn(session, data, pos);
  const int cid = session.openContainerId();
  require(cid > 0, "beacon menu opened");
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 9,
          "beacon open_screen MenuType.BEACON == 9");
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots.size() == 1 + 36,
          "beacon has 1 payment + 36 inventory slots");

  // 把快捷栏第 1 颗翡翠放到付款槽（menu slot 28 = 1 + 27 + 0）。
  sendContainerClick(session, data, cid, 28, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  (void)drainPackets(session);

  // 26.1 BeaconMenu.updateEffects：付款槽非空时总是调用 setDataValue（由
  // BeaconBlockEntity.filterEffect 把非法效果过滤为 null）并扣减 1 个付款物。
  sendSetBeaconPacket(session, data, mobEffectRegistryId(MobEffectId::Invisibility),
                      std::nullopt);
  pkts = drainPackets(session);
  require(!beacon->primaryPower, "invalid effect filtered to empty");
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty(),
          "payment consumed even when filterEffect clears invalid effect");

  // 把第 2 颗翡翠放到付款槽（menu slot 29 = 1 + 27 + 1）。
  sendContainerClick(session, data, cid, 29, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  (void)drainPackets(session);

  // 合法：speed + regeneration（level 4）。
  sendSetBeaconPacket(session, data, mobEffectRegistryId(MobEffectId::Speed),
                      mobEffectRegistryId(MobEffectId::Regeneration));
  pkts = drainPackets(session);
  require(beacon->primaryPower == MobEffectId::Speed,
          "primary speed applied");
  require(beacon->secondaryPower == MobEffectId::Regeneration,
          "secondary regeneration applied");
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty(), "payment consumed");

  const auto props = collectContainerData(pkts, data, cid);
  require(props.at(0) == 4, "container data 0 == levels");
  require(props.at(1) == 1, "container data 1 == encoded speed");
  require(props.at(2) == 10, "container data 2 == encoded regeneration");

  // 关屏后付款槽物品不会丢失（付款槽此时为空，关闭路径仍须可重入）。
  Writer close;
  close.varInt(cid);
  session.receive(
      frame(data.packet("play", "serverbound", "container_close"), close.data));
  (void)drainPackets(session);
}

// S3D-P1-4：对齐 26.1 BeaconMenu.updateEffects（BeaconMenu.java:150-157）：
// 服务端不按金字塔等级拒绝 VALID_EFFECTS 或次级效果；等级相关的次级效果/增幅
// 判定留在 BeaconBlockEntity.applyEffects 中。
void testBeaconMenuNoServerTierRestriction(const ProtocolData &data) {
  // PaymentSlot.mayPlace 标签校验。
  require(BeaconMenu::isPaymentItem(itemStack(Items::EMERALD, 1)),
          "emerald is beacon payment");
  require(BeaconMenu::isPaymentItem(itemStack(Items::DIAMOND, 1)),
          "diamond is beacon payment");
  require(BeaconMenu::isPaymentItem(itemStack(Items::GOLD_INGOT, 1)),
          "gold ingot is beacon payment");
  require(BeaconMenu::isPaymentItem(itemStack(Items::IRON_INGOT, 1)),
          "iron ingot is beacon payment");
  require(BeaconMenu::isPaymentItem(itemStack(Items::NETHERITE_INGOT, 1)),
          "netherite ingot is beacon payment");
  require(!BeaconMenu::isPaymentItem(itemStack(Items::STONE, 1)),
          "stone is not beacon payment");
  require(!BeaconMenu::isPaymentItem(ItemStack{}),
          "empty stack is not beacon payment");

  World world;
  buildChunkFloor(world);
  const Pos pos{4, 64, 4};
  setIronLayer(world, 63, 1); // 仅 1 层金字塔（levels == 1）
  world.primeHeightmaps(0, 0);
  world.setGameTime(0);
  auto beacon = makeBeacon(world, pos);
  tickBeacon(world, beacon, pos);
  require(beacon->levels == 1 && beacon->hasBeam(),
          "1-layer pyramid computes level 1 with beam");

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 7302;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "TierTester");
  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::IRON_INGOT, 1));
  setCreativeSlot(session, data, 37, itemStack(Items::GOLD_INGOT, 1));
  session.setGameMode(0);
  (void)drainPackets(session);

  sendUseItemOn(session, data, pos);
  const int cid = session.openContainerId();
  require(cid > 0, "tier test beacon menu opened");
  (void)drainPackets(session);

  // 无付款物时忽略 set_beacon。
  sendSetBeaconPacket(session, data, mobEffectRegistryId(MobEffectId::Strength),
                      mobEffectRegistryId(MobEffectId::Regeneration));
  (void)drainPackets(session);
  require(!beacon->primaryPower && !beacon->secondaryPower,
          "empty payment slot ignores set_beacon");

  // 放入铁锭，在 level 1 信标上选择 Strength（tier 3）+ Regeneration（tier 4 次级）。
  sendContainerClick(session, data, cid, 28, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  (void)drainPackets(session);

  sendSetBeaconPacket(session, data, mobEffectRegistryId(MobEffectId::Strength),
                      mobEffectRegistryId(MobEffectId::Regeneration));
  auto pkts = drainPackets(session);
  require(beacon->primaryPower == MobEffectId::Strength,
          "level-1 beacon accepts Strength from BeaconMenu");
  require(beacon->secondaryPower == MobEffectId::Regeneration,
          "level-1 beacon accepts secondary Regeneration from BeaconMenu");
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty(),
          "payment item consumed on level-1 selection");
  const auto props = collectContainerData(pkts, data, cid);
  require(props.at(1) == BeaconMenu::encodeEffect(MobEffectId::Strength),
          "container data 1 reflects Strength");
  require(props.at(2) == BeaconMenu::encodeEffect(MobEffectId::Regeneration),
          "container data 2 reflects Regeneration");

  // 信标刻仍按等级决定施加哪些效果：level 1 施加主效果 Strength(amp 0)，
  // 不施加次级效果 Regeneration。
  auto receiver = addPlayer(world, {6, 64, 4}, "Receiver");
  world.setGameTime(80);
  tickBeacon(world, beacon, pos);
  const MobEffectInstance *strength = receiver->getEffect(MobEffectId::Strength);
  require(strength && strength->amplifier == 0,
          "level-1 beacon tick applies stored primary Strength at amp 0");
  require(!receiver->getEffect(MobEffectId::Regeneration),
          "level-1 beacon tick withholds secondary Regeneration below level 4");

  // 放入金锭并发送不在 VALID_EFFECTS 的效果：filterEffect 清空既有效果并扣减付款物。
  sendContainerClick(session, data, cid, 29, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  (void)drainPackets(session);

  sendSetBeaconPacket(session, data, mobEffectRegistryId(MobEffectId::Invisibility),
                      mobEffectRegistryId(MobEffectId::NightVision));
  pkts = drainPackets(session);
  require(!beacon->primaryPower && !beacon->secondaryPower,
          "filterEffect clears previous effects when invalid IDs are submitted");
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty(),
          "payment consumed after filterEffect clears effects");
}

void testConstructBeaconCriterion() {
  // S3D-P1-3: Beacon activation triggers CONSTRUCT_BEACON for ServerPlayers
  // inside AABB(x, y, z, x, y - 4, z).inflate(10.0, 5.0, 10.0).
  {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    setIronLayer(world, 63, 1);
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);

    auto inside = addPlayer(world, {8, 64, 4}, "InsideBuilder");
    auto outside = addPlayer(world, {20, 64, 4}, "OutsideBuilder");
    int insideLevel = -1;
    int outsideLevel = -1;
    inside->onConstructBeacon = [&](int lv) { insideLevel = lv; };
    outside->onConstructBeacon = [&](int lv) { outsideLevel = lv; };

    tickBeacon(world, beacon, pos);
    require(beacon->levels == 1, "level-1 beacon activated");
    require(insideLevel == 1, "inside player receives onConstructBeacon(1)");
    require(outsideLevel == -1, "outside player does not receive trigger");
    auto it = inside->advancements.find("minecraft:nether/create_beacon");
    require(it != inside->advancements.end() && it->second.done &&
                it->second.obtainedCriteria.count("beacon") == 1,
            "inside player granted minecraft:nether/create_beacon");
    require(inside->advancements.find("minecraft:nether/create_full_beacon") ==
                inside->advancements.end(),
            "level-1 beacon does not grant create_full_beacon");
    require(outside->advancements.find("minecraft:nether/create_beacon") ==
                outside->advancements.end(),
            "outside player not granted create_beacon");
  }

  // Level-4 activation grants both create_beacon and create_full_beacon.
  {
    World world;
    buildChunkFloor(world);
    const Pos pos{4, 64, 4};
    for (int step = 1; step <= 4; ++step)
      setIronLayer(world, 64 - step, step);
    world.primeHeightmaps(0, 0);
    world.setGameTime(0);
    auto beacon = makeBeacon(world, pos);

    auto inside = addPlayer(world, {4, 60, 4}, "FullBuilder");
    int fullLevel = -1;
    inside->onConstructBeacon = [&](int lv) { fullLevel = lv; };

    tickBeacon(world, beacon, pos);
    require(beacon->levels == 4, "level-4 beacon activated");
    require(fullLevel == 4, "inside player receives onConstructBeacon(4)");
    auto it1 = inside->advancements.find("minecraft:nether/create_beacon");
    auto it4 = inside->advancements.find("minecraft:nether/create_full_beacon");
    require(it1 != inside->advancements.end() && it1->second.done,
            "level-4 grants create_beacon");
    require(it4 != inside->advancements.end() && it4->second.done,
            "level-4 grants create_full_beacon");
  }
}

void testSkeletonRemoval() {
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::Beacon));
  assert(blockEntityTypeDesc(BlockEntityType::Beacon).clientSynced());
  assert(blockEntityTypeDesc(BlockEntityType::Beacon).hasGenericTicker());
}

// S5B-P0-3 / S5B-P0-6 / S5B-P1-3:
// - SWAP splits min(hotbar.count, slotMax=1) into empty or non-empty beacon payment slot
// - Beacon shift-click moves count==1 payment into empty slot, swaps inv<->hotbar otherwise,
//   and moves out of slot 0 in reverse (hotbar slot 8 first)
// - Closing Beacon drops unused payment item at player instead of returning to inventory
void testBeaconMenuSwapQuickMoveAndCloseDrop(const ProtocolData &data) {
  World world;
  buildChunkFloor(world);
  const Pos pos{4, 64, 4};
  setIronLayer(world, 63, 1);
  world.primeHeightmaps(0, 0);
  world.setGameTime(0);
  auto beacon = makeBeacon(world, pos);
  tickBeacon(world, beacon, pos);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 7399;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "BeaconFixTester");

  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::DIAMOND, 16)); // hotbar 0 -> menu 28
  setCreativeSlot(session, data, 37, itemStack(Items::EMERALD, 1));  // hotbar 1 -> menu 29
  setCreativeSlot(session, data, 9, itemStack(Items::IRON_INGOT, 2)); // main 0 -> menu 1
  session.setGameMode(0);
  (void)drainPackets(session);

  sendUseItemOn(session, data, pos);
  const int cid = session.openContainerId();
  require(cid > 0, "beacon menu opened for S5B regression");
  (void)drainPackets(session);

  // S5B-P0-6: shift-clicking stack of count > 1 (iron_ingot x2 at menu slot 1) must NOT enter
  // empty payment slot 0; instead it swaps between main inventory (1..27) and hotbar (28..36).
  sendContainerClick(session, data, cid, 1, 0, 1);
  auto pkts = drainPackets(session);
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty(),
          "S5B-P0-6: shift-clicking count>1 payment does not enter beacon slot 0");
  require(session.inventory()[2].is(Items::IRON_INGOT) &&
              session.inventory()[2].count == 2,
          "S5B-P0-6: count>1 payment moved from main inv to hotbar");

  // S5B-P0-6: shift-clicking single emerald (count==1 at menu slot 29) enters empty payment slot 0.
  sendContainerClick(session, data, cid, 29, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].is(Items::EMERALD) &&
              content->slots[0].count == 1,
          "S5B-P0-6: single emerald shift-clicks into empty beacon slot 0");
  require(session.inventory()[1].empty(), "source hotbar slot cleared");

  // S5B-P0-6: shift-clicking OUT of beacon payment slot 0 searches player inventory in reverse
  // (lands in hotbar slot 8 -> inventory_[8]).
  sendContainerClick(session, data, cid, 0, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty(), "beacon slot 0 emptied on quick-move out");
  require(session.inventory()[8].is(Items::EMERALD) &&
              session.inventory()[8].count == 1,
          "S5B-P0-6: beacon quick-move out lands in last hotbar slot (inventory_[8])");

  // S5B-P0-3: SWAP hotbar 0 (16 diamonds) into empty beacon payment slot 0 (max 1)
  // splits 1 diamond into slot 0 and leaves 15 diamonds in hotbar 0.
  sendContainerClick(session, data, cid, 0, 0, 2);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].is(Items::DIAMOND) &&
              content->slots[0].count == 1,
          "S5B-P0-3: SWAP splits 1 diamond into empty beacon payment slot");
  require(session.inventory()[0].is(Items::DIAMOND) &&
              session.inventory()[0].count == 15,
          "S5B-P0-3: SWAP leaves remaining 15 diamonds in hotbar 0");

  // Put gold_ingot x5 in hotbar 3, then SWAP hotbar 3 onto non-empty beacon payment slot 0
  // (holding 1 diamond): puts 1 gold into slot 0, leaves 4 gold in hotbar 3, and adds displaced
  // diamond back to inventory (merging with 15 diamonds -> 16 diamonds in hotbar 0).
  session.setGameMode(1);
  setCreativeSlot(session, data, 39, itemStack(Items::GOLD_INGOT, 5));
  session.setGameMode(0);
  (void)drainPackets(session);
  sendContainerClick(session, data, cid, 0, 3, 2);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].is(Items::GOLD_INGOT) &&
              content->slots[0].count == 1,
          "S5B-P0-3: SWAP onto non-empty slot splits 1 gold into beacon slot 0");
  require(session.inventory()[3].is(Items::GOLD_INGOT) &&
              session.inventory()[3].count == 4,
          "S5B-P0-3: SWAP leaves 4 gold in hotbar 3");
  require(session.inventory()[0].is(Items::DIAMOND) &&
              session.inventory()[0].count == 16,
          "S5B-P0-3: displaced diamond returned to player inventory");

  // S5B-P1-3: Closing Beacon menu drops the unused gold ingot at the player
  // instead of returning it to inventory.
  Writer closeW;
  closeW.varInt(cid);
  session.receive(
      frame(data.packet("play", "serverbound", "container_close"), closeW.data));
  (void)drainPackets(session);
  require(session.openContainerId() == 0, "beacon menu closed");
  require(session.inventory()[3].is(Items::GOLD_INGOT) &&
              session.inventory()[3].count == 4,
          "S5B-P1-3: unused beacon payment was NOT returned to player inventory");
  int droppedGold = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved()) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.is(Items::GOLD_INGOT))
          droppedGold += ie->item.count;
      }
    }
  }
  require(droppedGold == 1,
          "S5B-P1-3: closing Beacon menu dropped 1 unused payment gold ingot");
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  const ProtocolData data{std::filesystem::path(argv[1])};
  testNbtRoundTrip();
  testPyramidLevels();
  testBeamObstruction();
  testEffectBroadcast();
  testEffectBroadcastPrimarySecondary();
  testEffectBroadcastAabbIntersection();
  testConstructBeaconCriterion();
  testBeaconMenuWire(data);
  testBeaconMenuNoServerTierRestriction(data);
  testBeaconMenuSwapQuickMoveAndCloseDrop(data);
  testSkeletonRemoval();
  std::cout << "block_entities_beacon_tests passed!\n";
  return 0;
}
