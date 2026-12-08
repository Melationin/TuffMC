#include "tuff/world/level/gameevent/vibration_system.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <cmath>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace tuff;

namespace {

class DummyEntity final : public Entity {
public:
  DummyEntity() : Entity("minecraft:pig") { uuid = generateEntityUuid(); }
  void tick(World &) override {}
};

class SpectatorDummy final : public Entity {
public:
  SpectatorDummy() : Entity("minecraft:player") { uuid = generateEntityUuid(); }
  void tick(World &) override {}
  bool isSpectator() const override { return true; }
};

void load3x3Chunks(World &world, int cx, int cz) {
  for (int x = cx - 1; x <= cx + 1; ++x) {
    for (int z = cz - 1; z <= cz + 1; ++z) {
      world.loadChunk(x, z);
    }
  }
}

void testRegistryFrequenciesRadiiAndTags() {
  assert(kGameEventCount == 60);
  assert(static_cast<std::size_t>(GameEventId::BlockActivate) == 0);
  assert(static_cast<std::size_t>(GameEventId::Resonate15) == 59);

  std::set<std::string_view> seenNames;
  for (std::size_t i = 0; i < kGameEventCount; ++i) {
    const auto id = static_cast<GameEventId>(i);
    const GameEventSpec &spec = gameEventSpec(id);
    assert(spec.id == id);
    assert(spec.name.starts_with("minecraft:"));
    assert(seenNames.insert(spec.name).second);
    assert(gameEventByName(spec.name) == id);
    assert(gameEventByName(spec.name.substr(10)) == id);

    if (id == GameEventId::JukeboxPlay || id == GameEventId::JukeboxStopPlay) {
      assert(spec.notificationRadius == 10);
    } else if (id == GameEventId::Shriek) {
      assert(spec.notificationRadius == 32);
    } else {
      assert(spec.notificationRadius == 16);
    }
  }
  assert(!gameEventByName("minecraft:does_not_exist").has_value());

  // Spot check frequencies across 0..15 + all 15 Resonate events.
  assert(gameEventFrequency(GameEventId::ItemInteractStart) == 0);
  assert(gameEventFrequency(GameEventId::JukeboxPlay) == 0);
  assert(gameEventFrequency(GameEventId::JukeboxStopPlay) == 0);
  assert(gameEventFrequency(GameEventId::SculkSensorTendrilsClicking) == 0);
  assert(gameEventFrequency(GameEventId::Shriek) == 0);
  assert(gameEventFrequency(GameEventId::Step) == 1);
  assert(gameEventFrequency(GameEventId::Swim) == 1);
  assert(gameEventFrequency(GameEventId::Flap) == 1);
  assert(gameEventFrequency(GameEventId::ProjectileLand) == 2);
  assert(gameEventFrequency(GameEventId::HitGround) == 2);
  assert(gameEventFrequency(GameEventId::Splash) == 2);
  assert(gameEventFrequency(GameEventId::ItemInteractFinish) == 3);
  assert(gameEventFrequency(GameEventId::ProjectileShoot) == 3);
  assert(gameEventFrequency(GameEventId::InstrumentPlay) == 3);
  assert(gameEventFrequency(GameEventId::EntityAction) == 4);
  assert(gameEventFrequency(GameEventId::ElytraGlide) == 4);
  assert(gameEventFrequency(GameEventId::Unequip) == 4);
  assert(gameEventFrequency(GameEventId::EntityDismount) == 5);
  assert(gameEventFrequency(GameEventId::Equip) == 5);
  assert(gameEventFrequency(GameEventId::EntityInteract) == 6);
  assert(gameEventFrequency(GameEventId::Shear) == 6);
  assert(gameEventFrequency(GameEventId::EntityMount) == 6);
  assert(gameEventFrequency(GameEventId::EntityDamage) == 7);
  assert(gameEventFrequency(GameEventId::Drink) == 8);
  assert(gameEventFrequency(GameEventId::Eat) == 8);
  assert(gameEventFrequency(GameEventId::ContainerClose) == 9);
  assert(gameEventFrequency(GameEventId::BlockClose) == 9);
  assert(gameEventFrequency(GameEventId::BlockDeactivate) == 9);
  assert(gameEventFrequency(GameEventId::BlockDetach) == 9);
  assert(gameEventFrequency(GameEventId::ContainerOpen) == 10);
  assert(gameEventFrequency(GameEventId::BlockOpen) == 10);
  assert(gameEventFrequency(GameEventId::BlockActivate) == 10);
  assert(gameEventFrequency(GameEventId::BlockAttach) == 10);
  assert(gameEventFrequency(GameEventId::PrimeFuse) == 10);
  assert(gameEventFrequency(GameEventId::NoteBlockPlay) == 10);
  assert(gameEventFrequency(GameEventId::BlockChange) == 11);
  assert(gameEventFrequency(GameEventId::BlockDestroy) == 12);
  assert(gameEventFrequency(GameEventId::FluidPickup) == 12);
  assert(gameEventFrequency(GameEventId::BlockPlace) == 13);
  assert(gameEventFrequency(GameEventId::FluidPlace) == 13);
  assert(gameEventFrequency(GameEventId::EntityPlace) == 14);
  assert(gameEventFrequency(GameEventId::LightningStrike) == 14);
  assert(gameEventFrequency(GameEventId::Teleport) == 14);
  assert(gameEventFrequency(GameEventId::EntityDie) == 15);
  assert(gameEventFrequency(GameEventId::Explode) == 15);

  assert(!resonanceEventForFrequency(0).has_value());
  assert(!resonanceEventForFrequency(16).has_value());
  for (int f = 1; f <= 15; ++f) {
    auto res = resonanceEventForFrequency(f);
    assert(res.has_value());
    assert(gameEventFrequency(*res) == f);
  }

  // Verify exact counts across the 5 vanilla tags.
  int vibCount = 0;
  int wardenCount = 0;
  int shriekerCount = 0;
  int sneakIgnoreCount = 0;
  int allayCount = 0;
  for (std::size_t i = 0; i < kGameEventCount; ++i) {
    const auto id = static_cast<GameEventId>(i);
    if (gameEventHasTag(id, GameEventTag::Vibrations))
      ++vibCount;
    if (gameEventHasTag(id, GameEventTag::WardenCanListen))
      ++wardenCount;
    if (gameEventHasTag(id, GameEventTag::ShriekerCanListen))
      ++shriekerCount;
    if (gameEventHasTag(id, GameEventTag::IgnoreVibrationsSneaking))
      ++sneakIgnoreCount;
    if (gameEventHasTag(id, GameEventTag::AllayCanListen))
      ++allayCount;
  }
  assert(vibCount == 55);
  assert(wardenCount == 56);
  assert(shriekerCount == 1);
  assert(sneakIgnoreCount == 6);
  assert(allayCount == 1);

  assert(gameEventHasTag(GameEventId::Flap, GameEventTag::Vibrations));
  assert(!gameEventHasTag(GameEventId::Flap, GameEventTag::WardenCanListen));
  assert(!gameEventHasTag(GameEventId::Shriek, GameEventTag::Vibrations));
  assert(gameEventHasTag(GameEventId::Shriek, GameEventTag::WardenCanListen));
  assert(gameEventHasTag(GameEventId::SculkSensorTendrilsClicking,
                         GameEventTag::ShriekerCanListen));
  assert(gameEventHasTag(GameEventId::SculkSensorTendrilsClicking,
                         GameEventTag::WardenCanListen));
  assert(!gameEventHasTag(GameEventId::SculkSensorTendrilsClicking,
                          GameEventTag::Vibrations));
  assert(!gameEventHasTag(GameEventId::ItemInteractStart,
                          GameEventTag::Vibrations));
  assert(gameEventHasTag(GameEventId::ItemInteractStart,
                         GameEventTag::IgnoreVibrationsSneaking));
  assert(gameEventHasTag(GameEventId::NoteBlockPlay,
                         GameEventTag::AllayCanListen));
}

void testDispatcherRangeOrderReentrancyAndUnload() {
  World world;
  auto &disp = world.gameEventDispatcher();

  // Range test: listener at (0, 64, 0) radius 8 -> hits <= 8, misses 9.
  int hitCount = 0;
  GameEventListener nearListener;
  nearListener.blockPos = {0, 64, 0};
  nearListener.radius = 8;
  nearListener.handleEvent = [](World &, GameEventId, const GameEventContext &,
                                Vec3, void *ud) {
    ++(*static_cast<int *>(ud));
    return true;
  };
  nearListener.userData = &hitCount;
  auto hNear = disp.registerListener({0, 64, 0}, nearListener);
  assert(hNear);

  world.gameEvent(GameEventId::Step, Pos{8, 64, 0});
  assert(hitCount == 1);
  world.gameEvent(GameEventId::Step, Pos{9, 64, 0});
  assert(hitCount == 1);

  // Notification radius scan bounds: Shriek (32) hits section x=2 (x=32), Step (16) does not.
  int farHits = 0;
  GameEventListener farListener = nearListener;
  farListener.blockPos = {32, 64, 0};
  farListener.radius = 32;
  farListener.userData = &farHits;
  auto hFar = disp.registerListener({32, 64, 0}, farListener);

  world.gameEvent(GameEventId::Step, Pos{0, 64, 0});
  assert(farHits == 0);
  world.gameEvent(GameEventId::Shriek, Pos{0, 64, 0});
  assert(farHits == 1);

  disp.unregisterListener(hNear);
  disp.unregisterListener(hFar);
  assert(disp.listenerCount() == 0);

  // ByDistance ordering + stable tie-break after Unspecified listeners.
  std::vector<std::string> order;
  struct LogCtx {
    std::string label;
    std::vector<std::string> *log;
  };
  LogCtx c5a{"dist5_a", &order};
  LogCtx c2{"dist2", &order};
  LogCtx c5b{"dist5_b", &order};
  LogCtx cUn{"unspec", &order};

  auto pushLabel = [](World &, GameEventId, const GameEventContext &, Vec3,
                      void *ud) {
    auto *ctx = static_cast<LogCtx *>(ud);
    ctx->log->push_back(ctx->label);
    return true;
  };
  auto reg = [&](Pos p, GameEventDeliveryMode mode, LogCtx *ctx) {
    GameEventListener l;
    l.blockPos = p;
    l.radius = 16;
    l.deliveryMode = mode;
    l.handleEvent = pushLabel;
    l.userData = ctx;
    return disp.registerListener(p, l);
  };

  auto h5a = reg({5, 64, 0}, GameEventDeliveryMode::ByDistance, &c5a);
  auto h2 = reg({2, 64, 0}, GameEventDeliveryMode::ByDistance, &c2);
  auto h5b = reg({0, 64, 5}, GameEventDeliveryMode::ByDistance, &c5b);
  auto hUn = reg({7, 64, 0}, GameEventDeliveryMode::Unspecified, &cUn);

  world.gameEvent(GameEventId::BlockPlace, Pos{0, 64, 0});
  assert((order == std::vector<std::string>{"unspec", "dist2", "dist5_a",
                                            "dist5_b"}));
  disp.unregisterListener(h5a);
  disp.unregisterListener(h2);
  disp.unregisterListener(h5b);
  disp.unregisterListener(hUn);

  // Re-entrant add + remove during Unspecified dispatch in the same section.
  struct ReentrantState {
    GameEventDispatcher *disp = nullptr;
    GameEventListenerHandle toRemove{};
    GameEventListenerHandle added{};
    int aCount = 0;
    int bCount = 0;
    int cCount = 0;
  } re;
  re.disp = &disp;

  GameEventListener listenerA;
  listenerA.blockPos = {1, 64, 1};
  listenerA.radius = 16;
  listenerA.userData = &re;
  listenerA.handleEvent = [](World &, GameEventId, const GameEventContext &,
                             Vec3, void *ud) {
    auto *s = static_cast<ReentrantState *>(ud);
    ++s->aCount;
    if (s->aCount == 1) {
      s->disp->unregisterListener(s->toRemove);
      GameEventListener lC;
      lC.blockPos = {3, 64, 3};
      lC.radius = 16;
      lC.userData = s;
      lC.handleEvent = [](World &, GameEventId, const GameEventContext &, Vec3,
                          void *ud2) {
        ++static_cast<ReentrantState *>(ud2)->cCount;
        return true;
      };
      s->added = s->disp->registerListener({3, 64, 3}, lC);
    }
    return true;
  };

  GameEventListener listenerB;
  listenerB.blockPos = {2, 64, 2};
  listenerB.radius = 16;
  listenerB.userData = &re;
  listenerB.handleEvent = [](World &, GameEventId, const GameEventContext &,
                             Vec3, void *ud) {
    ++static_cast<ReentrantState *>(ud)->bCount;
    return true;
  };

  auto hA = disp.registerListener({1, 64, 1}, listenerA);
  re.toRemove = disp.registerListener({2, 64, 2}, listenerB);

  world.gameEvent(GameEventId::BlockPlace, Pos{1, 64, 1});
  assert(re.aCount == 1);
  assert(re.bCount == 0);
  assert(re.cCount == 0);

  world.gameEvent(GameEventId::BlockPlace, Pos{1, 64, 1});
  assert(re.aCount == 2);
  assert(re.bCount == 0);
  assert(re.cCount == 1);
  disp.unregisterListener(hA);
  disp.unregisterListener(re.added);

  // Chunk unload cleanup + gameEventObserver.
  load3x3Chunks(world, 0, 0);
  auto hChunk0 = disp.registerListener({1, 64, 1}, nearListener);
  auto hChunk1 = disp.registerListener({17, 64, 1}, nearListener);
  assert(disp.listenerCount() == 2);
  world.unloadChunk(1, 0);
  assert(disp.listenerCount() == 1);
  disp.unregisterListener(hChunk0);
  (void)hChunk1;

  int observed = 0;
  world.observers().gameEventObserver = [&](GameEventId ev, Vec3 p,
                                            const GameEventContext &ctx) {
    assert(ev == GameEventId::Explode);
    assert(p.x == 4.5 && p.y == 65.5 && p.z == 4.5);
    assert(ctx.affectedState.has_value());
    ++observed;
  };
  world.gameEvent(GameEventId::Explode, Pos{4, 65, 4},
                  GameEventContext::of(Blocks::STONE.defaultState()));
  assert(observed == 1);
  world.observers().gameEventObserver = nullptr;
}

void testVibrationSelectorAndValidityAndOcclusion() {
  VibrationSelector selector;
  selector.addCandidate(
      VibrationInfo(GameEventId::BlockPlace, 8.0f, Vec3{0, 64, 0}), 10);
  // Not eligible on same tick.
  assert(!selector.chosenCandidate(10).has_value());
  // Closer replaces farther on same tick.
  selector.addCandidate(
      VibrationInfo(GameEventId::Step, 5.0f, Vec3{0, 64, 0}), 10);
  assert(selector.chosenCandidate(11).has_value());
  assert(selector.chosenCandidate(11)->gameEvent == GameEventId::Step);
  // Tie distance: higher frequency replaces lower.
  selector.addCandidate(
      VibrationInfo(GameEventId::BlockPlace, 5.0f, Vec3{0, 64, 0}), 10);
  assert(selector.chosenCandidate(11)->gameEvent == GameEventId::BlockPlace);
  // Tie distance: lower frequency does NOT replace higher.
  selector.addCandidate(
      VibrationInfo(GameEventId::Step, 5.0f, Vec3{0, 64, 0}), 10);
  assert(selector.chosenCandidate(11)->gameEvent == GameEventId::BlockPlace);
  // Different tick does NOT overwrite unchosen candidate.
  selector.addCandidate(
      VibrationInfo(GameEventId::Explode, 1.0f, Vec3{0, 64, 0}), 11);
  assert(selector.chosenCandidate(11)->gameEvent == GameEventId::BlockPlace);

  World world;
  load3x3Chunks(world, 0, 0);

  // Solid wool wall blocks all 6 rays.
  world.setBlock({2, 64, 0}, Blocks::WHITE_WOOL.defaultState(), 3);
  assert(isVibrationOccluded(world, {0.5, 64.5, 0.5}, {4.5, 64.5, 0.5}));

  // Wool carpet does NOT occlude ray, but dampens via isVibrationValid.
  world.setBlock({2, 64, 0}, Blocks::WHITE_CARPET.defaultState(), 3);
  assert(!isVibrationOccluded(world, {0.5, 64.5, 0.5}, {4.5, 64.5, 0.5}));
  assert(!isVibrationValid(
      world, GameEventId::BlockPlace,
      GameEventContext::of(Blocks::WHITE_CARPET.defaultState()),
      GameEventTag::Vibrations));

  // Diagonal corner: single wool at (1, 64, 0) lets nudged ray pass through (0, 64, 1);
  // putting wool at BOTH (1, 64, 0) and (0, 64, 1) occludes all 6 rays.
  world.setBlock({2, 64, 0}, Blocks::AIR.defaultState(), 3);
  world.setBlock({1, 64, 0}, Blocks::WHITE_WOOL.defaultState(), 3);
  assert(!isVibrationOccluded(world, {0.5, 64.5, 0.5}, {1.5, 64.5, 1.5}));
  world.setBlock({0, 64, 1}, Blocks::WHITE_WOOL.defaultState(), 3);
  assert(isVibrationOccluded(world, {0.5, 64.5, 0.5}, {1.5, 64.5, 1.5}));

  // Entity stealth / spectator / dampens_vibrations checks.
  SpectatorDummy spectator;
  assert(!isVibrationValid(world, GameEventId::BlockPlace,
                           GameEventContext::of(&spectator),
                           GameEventTag::Vibrations));

  ServerPlayer player(world);
  player.setShiftKeyDown(true);
  assert(!isVibrationValid(world, GameEventId::Step,
                           GameEventContext::of(&player),
                           GameEventTag::Vibrations));
  assert(!isVibrationValid(world, GameEventId::HitGround,
                           GameEventContext::of(&player),
                           GameEventTag::Vibrations));
  assert(isVibrationValid(world, GameEventId::BlockActivate,
                          GameEventContext::of(&player),
                          GameEventTag::Vibrations));
  assert(isVibrationValid(world, GameEventId::Explode,
                          GameEventContext::of(&player),
                          GameEventTag::Vibrations));

  ItemEntity woolItem(world, {0.5, 64.5, 0.5},
                      itemStack("minecraft:white_wool", 1));
  assert(woolItem.dampensVibrations());
  assert(!isVibrationValid(world, GameEventId::HitGround,
                           GameEventContext::of(&woolItem),
                           GameEventTag::Vibrations));

  ItemEntity stoneItem(world, {0.5, 64.5, 0.5},
                       itemStack("minecraft:stone", 1));
  assert(!stoneItem.dampensVibrations());
  assert(isVibrationValid(world, GameEventId::HitGround,
                          GameEventContext::of(&stoneItem),
                          GameEventTag::Vibrations));
}

void testTickerAdjacentChunksRedstoneStrengthAndCodecs() {
  assert(vibrationRedstoneStrengthForDistance(0.0f, 8) == 15);
  assert(vibrationRedstoneStrengthForDistance(4.0f, 8) == 8);
  assert(vibrationRedstoneStrengthForDistance(7.9f, 8) == 1);
  assert(vibrationRedstoneStrengthForDistance(8.0f, 8) == 1);
  assert(vibrationRedstoneStrengthForDistance(1.0f, 16) == 15);
  assert(vibrationRedstoneStrengthForDistance(2.0f, 16) == 14);
  assert(vibrationRedstoneStrengthForDistance(16.0f, 16) == 1);

  World world;
  load3x3Chunks(world, 0, 0);
  world.setGameTime(100);

  auto owner = std::make_shared<DummyEntity>();
  owner->id = world.nextEntityId++;
  world.addEntity(owner);

  auto arrow = std::make_shared<Arrow>();
  arrow->id = world.nextEntityId++;
  arrow->uuid = generateEntityUuid();
  arrow->setOwner(owner.get());
  world.addEntity(arrow);

  struct ReceiverState {
    int received = 0;
    int dataChanged = 0;
    GameEventId lastEvent = GameEventId::BlockActivate;
    Pos lastSourcePos{};
    Entity *lastEntity = nullptr;
    Entity *lastOwner = nullptr;
    float lastReceivingDistance = 0.0f;
  } state;

  VibrationData data;
  VibrationUserCallbacks user;
  user.radius = 8;
  user.pos = {0, 64, 0};
  user.requiresAdjacentChunksToBeTicking = true;
  user.userData = &state;
  user.onDataChanged = [](void *ud) {
    ++static_cast<ReceiverState *>(ud)->dataChanged;
  };
  user.onReceiveVibration = [](World &, Pos sourcePos, GameEventId ev,
                               Entity *src, Entity *projOwner, float dist,
                               void *ud) {
    auto *s = static_cast<ReceiverState *>(ud);
    ++s->received;
    s->lastEvent = ev;
    s->lastSourcePos = sourcePos;
    s->lastEntity = src;
    s->lastOwner = projOwner;
    s->lastReceivingDistance = dist;
  };

  // Emit at x=5 -> distance ~5.0 -> floor(5.0) = 5 travel ticks once selected at t=101.
  assert(handleVibrationGameEvent(world, data, user, GameEventId::ProjectileLand,
                                  {5.5, 64.5, 0.5},
                                  GameEventContext::of(arrow.get())));
  // Same-tick tick does not pick candidate yet.
  tickVibrationSystem(world, data, user);
  assert(!data.currentVibration.has_value());

  // Tick 101 picks candidate (travel=5), decrements to 4.
  world.setGameTime(101);
  tickVibrationSystem(world, data, user);
  assert(data.currentVibration.has_value());
  assert(data.travelTimeInTicks == 4);
  assert(state.received == 0);

  // Ticks 102..104 decrement to 1.
  for (int t = 102; t <= 104; ++t) {
    world.setGameTime(t);
    tickVibrationSystem(world, data, user);
    assert(state.received == 0);
  }
  assert(data.travelTimeInTicks == 1);

  // Unload one adjacent chunk (1, 0) -> arrival at tick 105 must hold until ticking.
  world.unloadChunk(1, 0);
  world.setGameTime(105);
  tickVibrationSystem(world, data, user);
  assert(data.travelTimeInTicks == 0);
  assert(data.currentVibration.has_value());
  assert(state.received == 0);

  // Also test blockTickPositionReady=false gating when chunk is loaded.
  world.loadChunk(1, 0);
  bool allowChunk10 = false;
  world.observers().blockTickPositionReady = [&](Pos p) {
    return allowChunk10 || (p.x >> 4) != 1 || (p.z >> 4) != 0;
  };
  world.setGameTime(106);
  tickVibrationSystem(world, data, user);
  assert(state.received == 0);
  assert(data.currentVibration.has_value());

  // Re-enable chunk ticking -> delivered on tick 107.
  allowChunk10 = true;
  world.setGameTime(107);
  tickVibrationSystem(world, data, user);
  assert(state.received == 1);
  assert(!data.currentVibration.has_value());
  assert(state.lastEvent == GameEventId::ProjectileLand);
  assert((state.lastSourcePos == Pos{5, 64, 0}));
  assert(state.lastEntity == arrow.get());
  assert(state.lastOwner == owner.get());
  assert(std::abs(state.lastReceivingDistance - 5.0f) < 1e-4f);
  world.observers().blockTickPositionReady = nullptr;

  // NbtCodec<VibrationData> round-trip (with currentVibration + candidate + delay).
  VibrationData original;
  original.currentVibration = VibrationInfo::fromEntity(
      GameEventId::ProjectileLand, 5.25f, Vec3{5.5, 64.5, 0.5}, arrow.get());
  original.selectionStrategy.addCandidate(
      VibrationInfo(GameEventId::Explode, 2.5f, Vec3{2.5, 64.5, 0.5}), 200);
  original.travelTimeInTicks = 7;

  const nbt::Tag encoded = codec::encodeNbt(original);
  assert(nbt_util::getField(encoded, "event") != nullptr);
  assert(nbt_util::getField(encoded, "selector") != nullptr);
  assert(nbt_util::getInt(encoded, "event_delay") == 7);

  auto decoded = codec::decodeNbt<VibrationData>(encoded);
  assert(decoded.hasValue());
  assert(decoded.value() == original);
  assert(decoded.value().reloadVibrationParticle);
  assert(decoded.value().currentVibration->getEntity(world).get() ==
         arrow.get());
  assert(decoded.value().currentVibration->getProjectileOwner(world).get() ==
         owner.get());
  assert(nbt_util::tagsEqual(codec::encodeNbt(decoded.value()), encoded));

  // Empty VibrationData NBT round-trip.
  VibrationData empty;
  const nbt::Tag emptyEncoded = codec::encodeNbt(empty);
  auto emptyDecoded = codec::decodeNbt<VibrationData>(emptyEncoded);
  assert(emptyDecoded.hasValue());
  assert(emptyDecoded.value() == empty);
  assert(nbt_util::tagsEqual(codec::encodeNbt(emptyDecoded.value()),
                             emptyEncoded));
}

void testSculkVeinWaterloggedAndVibrationDirtyTracking() {
  // S3A-P0-2: sculk vein spread must not replace a waterlogged non-replaceable
  // block (e.g. stone slab), while plain water source remains replaceable.
  {
    World world;
    load3x3Chunks(world, 0, 0);
    // Solid floor at y=63 so sculk vein can attach to the top face of (2,63,2)
    // and (0,63,2).
    for (int x = -2; x <= 4; ++x)
      for (int z = -2; z <= 4; ++z)
        world.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());

    const Pos center{1, 64, 2};
    const Pos slabPos{2, 64, 2};
    const Pos waterPos{0, 64, 2};
    world.rawSetBlock(
        slabPos,
        Blocks::STONE_SLAB.defaultState().with("waterlogged", "true"));
    world.rawSetBlock(waterPos, Blocks::WATER.defaultState());

    SculkSpreader spreader = SculkSpreader::createLevelSpreader();
    spreader.addCursors(center, 20);
    for (int i = 0; i < 6; ++i)
      spreader.updateCursors(world, center, world.random, true);

    assert(world.getBlock(slabPos).is(Blocks::STONE_SLAB));
    assert(world.getBlock(slabPos).getView("waterlogged") == "true");
  }

  // S3A-P0-3: SculkSensor, CalibratedSculkSensor, and SculkShrieker wire
  // onDataChanged so vibration selection, countdown, and delivery mark the
  // owning block entity dirty via blockEntityMutationObserver.
  {
    World world;
    load3x3Chunks(world, 0, 0);
    world.setGameTime(200);

    const Pos sensorPos{0, 64, 0};
    const Pos calPos{0, 64, 4};
    const Pos shriekerPos{0, 64, 8};
    world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
    world.setBlock(calPos, Blocks::CALIBRATED_SCULK_SENSOR.defaultState(), 3);
    world.setBlock(shriekerPos, Blocks::SCULK_SHRIEKER.defaultState(), 3);

    auto sensor = world.getBlockEntity<SculkSensorBlockEntity>(sensorPos);
    auto cal = world.getBlockEntity<CalibratedSculkSensorBlockEntity>(calPos);
    auto shrieker = world.getBlockEntity<SculkShriekerBlockEntity>(shriekerPos);
    assert(sensor && cal && shrieker);
    assert(sensor->makeVibrationUser().onDataChanged != nullptr);
    assert(cal->makeVibrationUser().onDataChanged != nullptr);
    assert(shrieker->makeVibrationUser().onDataChanged != nullptr);

    int sensorDirty = 0;
    int calDirty = 0;
    int shriekerDirty = 0;
    world.observers().blockEntityMutationObserver = [&](Pos p) {
      if (p == sensorPos)
        ++sensorDirty;
      else if (p == calPos)
        ++calDirty;
      else if (p == shriekerPos)
        ++shriekerDirty;
    };

    auto player = std::make_shared<ServerPlayer>(world, Vec3{3.5, 64.5, 4.5});
    player->uuid = generateEntityUuid();
    world.addEntity(player);

    // Emit a step vibration reachable by the sensors, and a sensor-click
    // vibration (#minecraft:shrieker_can_listen) reachable by the shrieker.
    world.gameEvent(GameEventId::Step, Vec3{3.5, 64.5, 4.5},
                    GameEventContext::of(player.get()));
    world.gameEvent(GameEventId::SculkSensorTendrilsClicking,
                    Vec3{0.5, 64.5, 4.5},
                    GameEventContext::of(player.get()));

    // First tick selects candidate and decrements travel time (calls onDataChanged).
    world.tick();
    assert(sensorDirty > 0);
    assert(calDirty > 0);
    assert(shriekerDirty > 0);

    const int sensorBeforeDeliver = sensorDirty;
    const int calBeforeDeliver = calDirty;
    const int shriekerBeforeDeliver = shriekerDirty;
    for (int t = 0; t < 10; ++t)
      world.tick();
    assert(sensorDirty > sensorBeforeDeliver);
    assert(calDirty > calBeforeDeliver);
    assert(shriekerDirty > shriekerBeforeDeliver);
  }
}

void testDiscardedProjectilePreservesOwnerThroughVibration() {
  // S3A-R-P1-9: even if a projectile is discarded and swept from world.entities
  // before the vibration arrives (and even if owner UUID was populated after
  // setOwner), scheduleVibration + tickVibrationSystem deliver the owner to
  // onReceiveVibration.
  World world;
  load3x3Chunks(world, 0, 0);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(player);

  auto snowball = std::make_shared<Snowball>();
  snowball->setPos(Vec3{0.5, 64.5, 0.5});
  snowball->setOwner(player.get());
  world.addEntity(snowball);

  VibrationData data;
  Entity *receivedSource = nullptr;
  Entity *receivedOwner = nullptr;
  int receiveCount = 0;
  struct Capture {
    Entity **src;
    Entity **owner;
    int *count;
  } capture{&receivedSource, &receivedOwner, &receiveCount};

  VibrationUserCallbacks user;
  user.radius = 8;
  user.pos = Pos{4, 64, 0};
  user.listenableTag = GameEventTag::Vibrations;
  user.userData = &capture;
  user.onReceiveVibration = [](World &, Pos, GameEventId, Entity *src,
                               Entity *owner, float, void *ud) {
    auto *c = static_cast<Capture *>(ud);
    *c->src = src;
    *c->owner = owner;
    ++(*c->count);
  };

  assert(handleVibrationGameEvent(world, data, user,
                                  GameEventId::ProjectileLand,
                                  Vec3{0.5, 64.5, 0.5},
                                  GameEventContext::of(snowball.get())));
  snowball->discard();
  snowball.reset();
  // Advance world so entity sweep drops the discarded snowball completely.
  world.tick();
  for (int i = 0; i < 8; ++i) {
    world.tick();
    tickVibrationSystem(world, data, user);
  }
  assert(receiveCount == 1);
  assert(receivedSource == nullptr);
  assert(receivedOwner == player.get());
}

} // namespace

int main() {
  testRegistryFrequenciesRadiiAndTags();
  testDispatcherRangeOrderReentrancyAndUnload();
  testVibrationSelectorAndValidityAndOcclusion();
  testTickerAdjacentChunksRedstoneStrengthAndCodecs();
  testSculkVeinWaterloggedAndVibrationDirtyTracking();
  testDiscardedProjectilePreservesOwnerThroughVibration();
  return 0;
}
