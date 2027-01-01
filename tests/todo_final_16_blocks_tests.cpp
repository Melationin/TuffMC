#include "tuff/commands/command_arguments.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/player_game_mode.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cassert>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const char *msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

void buildFloor(World &world, int y = 63, BlockState floorState = Blocks::STONE.defaultState()) {
  for (int cx = -1; cx <= 2; ++cx) {
    for (int cz = -1; cz <= 2; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.rawSetBlock({cx * 16 + lx, y, cz * 16 + lz}, floorState);
        }
      }
      world.primeHeightmaps(cx, cz);
    }
  }
}

std::vector<std::pair<int, int>> loadedChunks() {
  std::vector<std::pair<int, int>> chunks;
  for (int cx = -1; cx <= 2; ++cx)
    for (int cz = -1; cz <= 2; ++cz)
      chunks.emplace_back(cx, cz);
  return chunks;
}

void joinPlayer(Session &session, const ProtocolData &data,
                const std::string &name = "TodoTester") {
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

  session.receive(frame(3, {}));
  out = {};
  out.varInt(0);
  session.receive(frame(7, out.data));
  session.receive(frame(3, {}));
  require(session.phase() == Phase::Play,
          ("session failed to reach Play: " + session.error()).c_str());
  out = {};
  out.varInt(1);
  session.receive(frame(0, out.data));
  (void)session.takeOutput();
}

void sendPlayerAction(Session &session, const ProtocolData &data, int action,
                      Pos pos, int face = 1, int seq = 1) {
  Writer w;
  w.varInt(action);
  w.position(pos);
  w.u8(static_cast<std::uint8_t>(face));
  w.varInt(seq);
  session.receive(
      frame(data.packet("play", "serverbound", "player_action"), w.data));
  (void)session.takeOutput();
}

void setMainHand(Session &session, ItemStack stack) {
  require(session.playerEntity() != nullptr, "playerEntity attached");
  session.playerEntity()->setInventoryItem(0, std::move(stack));
  (void)session.takeOutput();
}

void sendUseItemOn(Session &session, const ProtocolData &data, Pos pos,
                   Direction face = Direction::Up, int seq = 1) {
  Writer w;
  w.varInt(0);
  w.position(pos);
  w.varInt(static_cast<int>(face));
  w.f32(0.5f);
  w.f32(0.5f);
  w.f32(0.5f);
  w.bool_(false);
  w.bool_(false);
  w.varInt(seq);
  session.receive(
      frame(data.packet("play", "serverbound", "use_item_on"), w.data));
  (void)session.takeOutput();
}

nbt::Tag parseSnbt(std::string_view snbt) {
  command::StringReader reader(snbt);
  auto tag = command::parseSnbtTag(reader);
  require(tag.has_value(), "valid SNBT literal in test");
  return std::move(*tag);
}

ItemStack makeStackWithExtraComponent(const Item &item, std::string key,
                                      nbt::Tag value) {
  auto comp = std::make_shared<ItemComponentData>();
  comp->setExtra(key, std::move(value));
  return ItemStack(&item, 1, std::move(comp));
}

ItemStack makeSilkTouchPickaxe() {
  auto comp = std::make_shared<ItemComponentData>();
  comp->getOrEmplace<ComponentId::Enchantments>()["minecraft:silk_touch"] = 1;
  return ItemStack(&Items::DIAMOND_PICKAXE, 1, std::move(comp));
}

int countItemEntities(const World &world, std::string_view itemId) {
  int total = 0;
  for (const auto &e : world.entities) {
    if (!e || e->isRemoved() || !e->isItemEntity())
      continue;
    const auto &ie = static_cast<const ItemEntity &>(*e);
    if (ie.item.id() == itemId)
      total += ie.item.count;
  }
  return total;
}

class ProbeLiving final : public LivingEntity {
public:
  ProbeLiving() : LivingEntity("minecraft:zombie") {}

  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override {
    lastSource = source;
    return LivingEntity::hurtServer(world, source, amount);
  }

  std::optional<DamageSource> lastSource;
};

// ---------------------------------------------------------------------------
// 1. Engine Interaction Hooks (8 blocks)
// ---------------------------------------------------------------------------
void testDragonEggAttack(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos eggPos{5, 64, 5};
  world.setBlock(eggPos, Blocks::DRAGON_EGG.defaultState());

  // Direct Block::attack teleports egg.
  BlockUseContext ctx;
  Blocks::DRAGON_EGG.attack(world, eggPos, world.getBlock(eggPos), ctx);
  require(world.getBlock(eggPos).isAir(),
          "DragonEgg::attack teleports egg from original position");

  // Re-place at eggPos and test Session Survival left-click (action=0 -> attack).
  world.setBlock(eggPos, Blocks::DRAGON_EGG.defaultState());
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 9001;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "EggHunter");
  session.setGameMode(0);
  sendPlayerAction(session, data, 0, eggPos);
  require(world.getBlock(eggPos).isAir(),
          "Survival Session action=0 triggers DragonEgg::attack teleport");

  // Creative left-click breaks DragonEgg immediately instead of teleporting.
  world.setBlock(eggPos, Blocks::DRAGON_EGG.defaultState());
  session.setGameMode(1);
  sendPlayerAction(session, data, 0, eggPos);
  require(world.getBlock(eggPos).isAir(),
          "Creative Session action=0 breaks DragonEgg");
}

void testRedstoneOreAttack(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos orePos{6, 64, 4};
  const Pos deepPos{7, 64, 4};
  world.setBlock(orePos, Blocks::REDSTONE_ORE.defaultState());
  world.setBlock(deepPos, Blocks::DEEPSLATE_REDSTONE_ORE.defaultState());

  BlockUseContext ctx;
  Blocks::REDSTONE_ORE.attack(world, orePos, world.getBlock(orePos), ctx);
  Blocks::DEEPSLATE_REDSTONE_ORE.attack(world, deepPos,
                                        world.getBlock(deepPos), ctx);
  require(world.getBlock(orePos).getView("lit") == "true",
          "RedStoneOre::attack lights redstone_ore");
  require(world.getBlock(deepPos).getView("lit") == "true",
          "RedStoneOre::attack lights deepslate_redstone_ore");

  // Via Session Survival left-click (action=0).
  const Pos sOre{6, 64, 6};
  const Pos sDeep{7, 64, 6};
  world.setBlock(sOre, Blocks::REDSTONE_ORE.defaultState());
  world.setBlock(sDeep, Blocks::DEEPSLATE_REDSTONE_ORE.defaultState());
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 9002;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "Miner");
  session.setGameMode(0);
  sendPlayerAction(session, data, 0, sOre, 1, 1);
  sendPlayerAction(session, data, 0, sDeep, 1, 2);
  require(world.getBlock(sOre).getView("lit") == "true" &&
              world.getBlock(sDeep).getView("lit") == "true",
          "Survival Session action=0 lights redstone_ore and deepslate_redstone_ore");
}

void testIceSilkTouch(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos normalPos{4, 64, 6};
  const Pos silkPos{5, 64, 6};
  world.setBlock(normalPos, Blocks::ICE.defaultState());
  world.setBlock(silkPos, Blocks::ICE.defaultState());

  // Direct playerDestroy check.
  const BlockState iceState = Blocks::ICE.defaultState();
  world.removeBlock(normalPos, false);
  Blocks::ICE.playerDestroy(world, normalPos, iceState,
                            ItemStack(&Items::DIAMOND_PICKAXE, 1));
  require(world.getBlock(normalPos).is(Blocks::WATER),
          "Ice without Silk Touch melts into water");

  world.removeBlock(silkPos, false);
  Blocks::ICE.playerDestroy(world, silkPos, iceState, makeSilkTouchPickaxe());
  require(world.getBlock(silkPos).isAir(),
          "Ice with Silk Touch stays air instead of melting");

  // Via Session Survival break.
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 9003;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "IceBreaker");
  session.setGameMode(0);

  const Pos sSilk{6, 64, 5};
  const Pos sPlain{7, 64, 5};
  world.setBlock(sSilk, Blocks::ICE.defaultState());
  world.setBlock(sPlain, Blocks::ICE.defaultState());

  setMainHand(session, makeSilkTouchPickaxe());
  sendPlayerAction(session, data, 0, sSilk, 1, 1);
  for (int i = 0; i < 40; ++i)
    session.playerEntity()->gameModeController(world).tick();
  sendPlayerAction(session, data, 2, sSilk, 1, 2);
  require(world.getBlock(sSilk).isAir() &&
              countItemEntities(world, "minecraft:ice") >= 1,
          "Session Silk Touch break drops ice without water conversion");

  setMainHand(session, ItemStack(&Items::DIAMOND_PICKAXE, 1));
  sendPlayerAction(session, data, 0, sPlain, 1, 3);
  for (int i = 0; i < 40; ++i)
    session.playerEntity()->gameModeController(world).tick();
  sendPlayerAction(session, data, 2, sPlain, 1, 4);
  require(world.getBlock(sPlain).is(Blocks::WATER),
          "Session non-Silk-Touch break converts ice into water");
}

void testTripwireShears(const ProtocolData &data) {
  World world;
  buildFloor(world);

  auto setupLine = [&](int z) {
    const Pos hookW{2, 64, z};
    const Pos wire1{3, 64, z};
    const Pos wire2{4, 64, z};
    const Pos hookE{5, 64, z};
    world.setBlock(hookW, Blocks::TRIPWIRE_HOOK.defaultState()
                              .with("facing", "east")
                              .with("attached", "true")
                              .with("powered", "false"));
    world.setBlock(hookE, Blocks::TRIPWIRE_HOOK.defaultState()
                              .with("facing", "west")
                              .with("attached", "true")
                              .with("powered", "false"));
    const BlockState wire = Blocks::TRIPWIRE.defaultState()
                                .with("attached", "true")
                                .with("west", "true")
                                .with("east", "true");
    world.setBlock(wire1, wire);
    world.setBlock(wire2, wire);
    return std::tuple<Pos, Pos, Pos>{hookW, wire1, hookE};
  };

  // Observe GameEventId::Shear.
  struct ShearCapture {
    bool sawShear = false;
  } shearCapture;
  auto handle = world.gameEventDispatcher().registerListener(
      {3, 64, 6},
      GameEventListener{
          {3, 64, 6},
          nullptr,
          16,
          GameEventDeliveryMode::ByDistance,
          [](World &, GameEventId ev, const GameEventContext &, Vec3,
             void *ud) -> bool {
            if (ev == GameEventId::Shear) {
              static_cast<ShearCapture *>(ud)->sawShear = true;
              return true;
            }
            return false;
          },
          &shearCapture});

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 9004;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "Disarmer");

  // 1) Survival break with Shears -> hook stays unpowered & Shear emitted.
  auto [hw1, w1, he1] = setupLine(6);
  session.setGameMode(0);
  setMainHand(session, ItemStack(&Items::SHEARS, 1));
  sendPlayerAction(session, data, 0, w1, 1, 1);
  require(world.getBlock(w1).isAir() &&
              world.getBlock(hw1).getView("powered") == "false" &&
              world.getBlock(he1).getView("powered") == "false" &&
              shearCapture.sawShear,
          "Survival Shears break disarms tripwire and emits GameEvent::Shear");

  // 2) Creative break with Shears -> also disarms!
  shearCapture.sawShear = false;
  auto [hw2, w2, he2] = setupLine(8);
  session.setGameMode(1);
  setMainHand(session, ItemStack(&Items::SHEARS, 1));
  sendPlayerAction(session, data, 0, w2, 1, 2);
  require(world.getBlock(w2).isAir() &&
              world.getBlock(hw2).getView("powered") == "false" &&
              world.getBlock(he2).getView("powered") == "false" &&
              shearCapture.sawShear,
          "Creative Shears break disarms tripwire before removal");

  // 3) Survival break with bare hand -> triggers tripwire_hook (powered=true)!
  auto [hw3, w3, he3] = setupLine(2);
  session.setGameMode(0);
  setMainHand(session, ItemStack{});
  sendPlayerAction(session, data, 0, w3, 1, 3);
  require(world.getBlock(hw3).getView("powered") == "true",
          "Bare-hand break fires tripwire_hook powered=true");

  world.gameEventDispatcher().unregisterListener(handle);
}

void testLightPermissionLevel(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos lightPos{4, 64, 5};
  world.setBlock(lightPos, Blocks::LIGHT.defaultState().with("level", "15"));

  // Direct BlockUseContext check.
  BlockUseContext ctx;
  ctx.creative = true;
  ctx.permissionLevel = 0;
  Blocks::LIGHT.useWithoutItem(world, lightPos, world.getBlock(lightPos), ctx);
  require(world.getBlock(lightPos).getView("level") == "15",
          "Creative op<2 cannot cycle Light level");

  ctx.permissionLevel = 2;
  Blocks::LIGHT.useWithoutItem(world, lightPos, world.getBlock(lightPos), ctx);
  require(world.getBlock(lightPos).getView("level") == "0",
          "Creative op>=2 cycles Light level 15 -> 0");

  // Session op<2 vs op>=2 via useItemOn.
  ServerOptions nonOpOpts;
  nonOpOpts.spawn = {4.5, 64.0, 4.5};
  nonOpOpts.chunks = loadedChunks();
  nonOpOpts.playerId = 9005;
  nonOpOpts.spawnPlayerEntity = true;
  nonOpOpts.commandPermissionLevel = 1;
  Session nonOp(world, data, nonOpOpts);
  joinPlayer(nonOp, data, "NonOp");
  nonOp.setGameMode(1);
  setMainHand(nonOp, ItemStack(&Items::LIGHT, 1));
  sendUseItemOn(nonOp, data, lightPos);
  require(world.getBlock(lightPos).getView("level") == "0",
          "Session Creative op=1 does not cycle Light");

  ServerOptions opOpts = nonOpOpts;
  opOpts.playerId = 9006;
  opOpts.commandPermissionLevel = 2;
  Session op(world, data, opOpts);
  joinPlayer(op, data, "OpBuilder");
  op.setGameMode(1);
  setMainHand(op, ItemStack(&Items::LIGHT, 1));
  sendUseItemOn(op, data, lightPos);
  require(world.getBlock(lightPos).getView("level") == "1",
          "Session Creative op=2 cycles Light level 0 -> 1");
}

void testMagmaHotFloor() {
  World world;
  buildFloor(world);
  const Pos magmaPos{4, 64, 4};
  world.setBlock(magmaPos, Blocks::MAGMA_BLOCK.defaultState());

  auto mob = std::make_shared<ProbeLiving>();
  mob->setPos({4.5, 65.0, 4.5});
  world.addEntity(mob);

  Blocks::MAGMA_BLOCK.stepOn(world, magmaPos, world.getBlock(magmaPos), *mob);
  require(mob->lastSource.has_value() &&
              mob->lastSource->kind == DamageKind::HotFloor &&
              mob->lastSource->isFire,
          "MagmaBlock::stepOn inflicts DamageKind::HotFloor with isFire=true");
  require(mob->health() < mob->maxHealth(),
          "ProbeLiving takes HotFloor damage from magma_block");

  // Fire Resistance blocks HotFloor damage just like vanilla 26.1.
  const float before = mob->health();
  mob->invulnerableTime = 0;
  mob->addEffect(MobEffectInstance{MobEffectId::FireResistance, 200, 0});
  Blocks::MAGMA_BLOCK.stepOn(world, magmaPos, world.getBlock(magmaPos), *mob);
  require(mob->health() == before,
          "Fire Resistance protects against DamageKind::HotFloor");
}

void testRespawnAnchorWaterExplosion() {
  // Dry Overworld anchor destroys nearby stone.
  {
    World dry;
    buildFloor(dry);
    const Pos anchorPos{4, 65, 4};
    const Pos stonePos{5, 65, 4};
    dry.setBlock(anchorPos,
                 Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "1"));
    dry.setBlock(stonePos, Blocks::STONE.defaultState());
    BlockUseContext ctx;
    require(Blocks::RESPAWN_ANCHOR.useWithoutItem(
                dry, anchorPos, dry.getBlock(anchorPos), ctx),
            "Dry respawn_anchor explodes");
    require(dry.getBlock(anchorPos).isAir() && dry.getBlock(stonePos).isAir(),
            "Dry respawn_anchor explosion destroys adjacent stone");
  }

  // Water-adjacent Overworld anchor absorbs blast at anchor pos via ExplosionDamageCalculator.
  {
    World wet;
    buildFloor(wet);
    const Pos anchorPos{4, 65, 4};
    const Pos waterPos{5, 65, 4};
    const Pos stonePos{3, 65, 4};
    wet.setBlock(anchorPos,
                 Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "1"));
    wet.setBlock(waterPos, Blocks::WATER.defaultState());
    wet.setBlock(stonePos, Blocks::STONE.defaultState());
    BlockUseContext ctx;
    require(Blocks::RESPAWN_ANCHOR.useWithoutItem(
                wet, anchorPos, wet.getBlock(anchorPos), ctx),
            "Water-adjacent respawn_anchor activates");
    require(wet.getBlock(anchorPos).isAir() &&
                wet.getBlock(stonePos).is(Blocks::STONE),
            "Water-adjacent respawn_anchor preserves surrounding stone blocks");
  }
}

// ---------------------------------------------------------------------------
// 2. Bonemeal Features & Age-7 Stem Fruit (8 blocks)
// ---------------------------------------------------------------------------
void testHugeMushroomsBonemeal() {
  // Blocked clearance fails and restores mushroom.
  {
    World world;
    buildFloor(world, 63, Blocks::MYCELIUM.defaultState());
    const Pos mushPos{4, 64, 4};
    world.setBlock(mushPos, Blocks::RED_MUSHROOM.defaultState());
    world.setBlock({4, 67, 4}, Blocks::STONE.defaultState());
    require(!Blocks::RED_MUSHROOM.performBonemeal(world, mushPos,
                                                  world.getBlock(mushPos)),
            "Blocked red_mushroom bonemeal fails cleanly");
    require(world.getBlock(mushPos).is(Blocks::RED_MUSHROOM),
            "Failed red_mushroom bonemeal restores small mushroom");
  }

  // Huge Red Mushroom.
  {
    World world;
    world.setSeed(42);
    buildFloor(world, 63, Blocks::MYCELIUM.defaultState());
    const Pos mushPos{4, 64, 4};
    world.setBlock(mushPos, Blocks::RED_MUSHROOM.defaultState());
    require(Blocks::RED_MUSHROOM.performBonemeal(world, mushPos,
                                                 world.getBlock(mushPos)),
            "red_mushroom bonemeal grows huge red mushroom");
    require(world.getBlock(mushPos).is(Blocks::MUSHROOM_STEM),
            "Huge red mushroom places stem at origin");
    int capCount = 0;
    for (int dy = 1; dy <= 14; ++dy)
      for (int dx = -3; dx <= 3; ++dx)
        for (int dz = -3; dz <= 3; ++dz)
          if (world.getBlock({4 + dx, 64 + dy, 4 + dz})
                  .is(Blocks::RED_MUSHROOM_BLOCK))
            ++capCount;
    require(capCount >= 20, "Huge red mushroom places domed 5x5 cap");
  }

  // Huge Brown Mushroom.
  {
    World world;
    world.setSeed(7);
    buildFloor(world, 63, Blocks::PODZOL.defaultState());
    const Pos mushPos{4, 64, 4};
    world.setBlock(mushPos, Blocks::BROWN_MUSHROOM.defaultState());
    require(Blocks::BROWN_MUSHROOM.performBonemeal(world, mushPos,
                                                   world.getBlock(mushPos)),
            "brown_mushroom bonemeal grows huge brown mushroom");
    require(world.getBlock(mushPos).is(Blocks::MUSHROOM_STEM),
            "Huge brown mushroom places stem at origin");
    int capCount = 0;
    for (int dy = 4; dy <= 14; ++dy)
      for (int dx = -3; dx <= 3; ++dx)
        for (int dz = -3; dz <= 3; ++dz)
          if (world.getBlock({4 + dx, 64 + dy, 4 + dz})
                  .is(Blocks::BROWN_MUSHROOM_BLOCK))
            ++capCount;
    require(capCount == 45, "Huge brown mushroom places flat 7x7 minus corners cap (45 blocks)");
  }
}

void testHugeFungiBonemeal() {
  // Wrong soil rejected.
  {
    World world;
    buildFloor(world, 63, Blocks::DIRT.defaultState());
    const Pos fPos{4, 64, 4};
    world.setBlock(fPos, Blocks::CRIMSON_FUNGUS.defaultState());
    require(!Blocks::CRIMSON_FUNGUS.isValidBonemealTarget(
                world, fPos, world.getBlock(fPos)),
            "crimson_fungus requires crimson_nylium");
    require(!Blocks::CRIMSON_FUNGUS.performBonemeal(world, fPos,
                                                    world.getBlock(fPos)),
            "crimson_fungus bonemeal rejects dirt");
  }

  // Huge Crimson Fungus.
  {
    World world;
    world.setSeed(101);
    buildFloor(world, 63, Blocks::CRIMSON_NYLIUM.defaultState());
    const Pos fPos{4, 64, 4};
    world.setBlock(fPos, Blocks::CRIMSON_FUNGUS.defaultState());
    require(Blocks::CRIMSON_FUNGUS.isValidBonemealTarget(
                world, fPos, world.getBlock(fPos)) &&
                Blocks::CRIMSON_FUNGUS.performBonemeal(
                    world, fPos, world.getBlock(fPos)),
            "crimson_fungus bonemeal succeeds on crimson_nylium");
    require(world.getBlock(fPos).is(Blocks::CRIMSON_STEM),
            "Huge crimson fungus places crimson_stem");
    int wartCount = 0;
    for (int dy = 0; dy <= 28; ++dy)
      for (int dx = -4; dx <= 4; ++dx)
        for (int dz = -4; dz <= 4; ++dz)
          if (world.getBlock({4 + dx, 64 + dy, 4 + dz})
                  .is(Blocks::NETHER_WART_BLOCK))
            ++wartCount;
    require(wartCount >= 10, "Huge crimson fungus generates nether_wart_block hat");
  }

  // Huge Warped Fungus.
  {
    World world;
    world.setSeed(202);
    buildFloor(world, 63, Blocks::WARPED_NYLIUM.defaultState());
    const Pos fPos{4, 64, 4};
    world.setBlock(fPos, Blocks::WARPED_FUNGUS.defaultState());
    require(Blocks::WARPED_FUNGUS.isValidBonemealTarget(
                world, fPos, world.getBlock(fPos)) &&
                Blocks::WARPED_FUNGUS.performBonemeal(world, fPos,
                                                      world.getBlock(fPos)),
            "warped_fungus bonemeal succeeds on warped_nylium");
    require(world.getBlock(fPos).is(Blocks::WARPED_STEM),
            "Huge warped fungus places warped_stem");
    int wartCount = 0;
    for (int dy = 0; dy <= 28; ++dy)
      for (int dx = -4; dx <= 4; ++dx)
        for (int dz = -4; dz <= 4; ++dz)
          if (world.getBlock({4 + dx, 64 + dy, 4 + dz})
                  .is(Blocks::WARPED_WART_BLOCK))
            ++wartCount;
    require(wartCount >= 10, "Huge warped fungus generates warped_wart_block hat");
  }
}

void testNyliumBonemeal() {
  // Crimson Nylium.
  {
    World world;
    world.setSeed(17);
    buildFloor(world, 63, Blocks::CRIMSON_NYLIUM.defaultState());
    const Pos cPos{4, 63, 4};
    require(Blocks::CRIMSON_NYLIUM.isValidBonemealTarget(
                world, cPos, world.getBlock(cPos)),
            "crimson_nylium with air above is valid bonemeal target");
    require(Blocks::CRIMSON_NYLIUM.performBonemeal(world, cPos,
                                                   world.getBlock(cPos)),
            "crimson_nylium performBonemeal succeeds");
    int flora = 0;
    for (int dx = -3; dx <= 3; ++dx) {
      for (int dz = -3; dz <= 3; ++dz) {
        const BlockState s = world.getBlock({4 + dx, 64, 4 + dz});
        if (s.is(Blocks::CRIMSON_ROOTS) || s.is(Blocks::CRIMSON_FUNGUS) ||
            s.is(Blocks::WARPED_FUNGUS))
          ++flora;
      }
    }
    require(flora > 0, "crimson_nylium bonemeal places crimson flora");
  }

  // Warped Nylium.
  {
    World world;
    world.setSeed(19);
    buildFloor(world, 63, Blocks::WARPED_NYLIUM.defaultState());
    const Pos wPos{4, 63, 4};
    require(Blocks::WARPED_NYLIUM.isValidBonemealTarget(
                world, wPos, world.getBlock(wPos)),
            "warped_nylium with air above is valid bonemeal target");
    bool sawTwistingVines = false;
    int flora = 0;
    for (int attempt = 0; attempt < 24; ++attempt) {
      require(Blocks::WARPED_NYLIUM.performBonemeal(world, wPos,
                                                    world.getBlock(wPos)),
              "warped_nylium performBonemeal succeeds");
      for (int dx = -3; dx <= 3; ++dx) {
        for (int dz = -3; dz <= 3; ++dz) {
          const BlockState s = world.getBlock({4 + dx, 64, 4 + dz});
          if (s.is(Blocks::WARPED_ROOTS) || s.is(Blocks::CRIMSON_ROOTS) ||
              s.is(Blocks::WARPED_FUNGUS) || s.is(Blocks::CRIMSON_FUNGUS) ||
              s.is(Blocks::NETHER_SPROUTS))
            ++flora;
          if (s.is(Blocks::TWISTING_VINES) ||
              s.is(Blocks::TWISTING_VINES_PLANT))
            sawTwistingVines = true;
        }
      }
    }
    require(flora > 0 && sawTwistingVines,
            "warped_nylium bonemeal spreads warped flora, sprouts, and twisting_vines");
  }
}

void testStemBonemealFruitPlacement() {
  auto verifyStemFruit = [](const Block &stem, const Block &attachedStem,
                            const Block &fruit, const char *label) {
    World world;
    world.setSeed(12345);
    buildFloor(world, 63, Blocks::DIRT.defaultState());
    bool placed = false;
    for (int i = 0; i < 40 && !placed; ++i) {
      const Pos p{4, 64, 4};
      world.setBlock({4, 63, 4},
                     Blocks::FARMLAND.defaultState().with("moisture", "7"));
      world.setBlock(p, stem.defaultState().with("age", "6"));
      for (Direction d : {Direction::North, Direction::East, Direction::South,
                          Direction::West}) {
        world.setBlock(p.relative(d), Blocks::AIR.defaultState());
      }
      require(stem.performBonemeal(world, p, world.getBlock(p)), label);
      const BlockState after = world.getBlock(p);
      if (after.is(attachedStem)) {
        const std::string_view facing = after.getView("facing");
        Direction dir = Direction::North;
        if (facing == "south")
          dir = Direction::South;
        else if (facing == "west")
          dir = Direction::West;
        else if (facing == "east")
          dir = Direction::East;
        require(world.getBlock(p.relative(dir)).is(fruit), label);
        placed = true;
      } else {
        require(after.is(stem) && after.getView("age") == "7", label);
      }
    }
    require(placed, label);
    // Already age 7 is not a bonemeal target.
    require(!stem.isValidBonemealTarget(
                world, {4, 64, 4}, stem.defaultState().with("age", "7")),
            "age-7 stem is not a bonemeal target");
  };

  verifyStemFruit(Blocks::PUMPKIN_STEM, Blocks::ATTACHED_PUMPKIN_STEM,
                  Blocks::PUMPKIN, "pumpkin_stem age-7 bonemeal places pumpkin");
  verifyStemFruit(Blocks::MELON_STEM, Blocks::ATTACHED_MELON_STEM, Blocks::MELON,
                  "melon_stem age-7 bonemeal places melon");
}

// ---------------------------------------------------------------------------
// 3. Adventure Mode can_break / can_place_on
// ---------------------------------------------------------------------------
void testAdventureCanBreakAndCanPlaceOn(const ProtocolData &data) {
  World world;
  buildFloor(world);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 9010;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "Adventurer");
  session.setGameMode(2); // Adventure

  // 1) Plain diamond pickaxe WITHOUT can_break cannot break STONE or attack REDSTONE_ORE.
  const Pos stonePos{4, 64, 6};
  const Pos orePos{5, 64, 6};
  world.setBlock(stonePos, Blocks::STONE.defaultState());
  world.setBlock(orePos, Blocks::REDSTONE_ORE.defaultState());
  setMainHand(session, ItemStack(&Items::DIAMOND_PICKAXE, 1));
  sendPlayerAction(session, data, 0, stonePos, 1, 1);
  for (int i = 0; i < 100; ++i)
    session.playerEntity()->gameModeController(world).tick();
  sendPlayerAction(session, data, 2, stonePos, 1, 2);
  sendPlayerAction(session, data, 0, orePos, 1, 3);
  require(world.getBlock(stonePos).is(Blocks::STONE),
          "Adventure mode blocks breaking without can_break");
  require(world.getBlock(orePos).getView("lit") == "false",
          "Adventure mode without can_break does not invoke attack()");

  // 2) Tag predicate (#minecraft:mineable/pickaxe) breaks STONE, blocks OAK_PLANKS.
  const Pos planksPos{6, 64, 6};
  world.setBlock(planksPos, Blocks::OAK_PLANKS.defaultState());
  setMainHand(session, makeStackWithExtraComponent(
                           Items::DIAMOND_PICKAXE, "minecraft:can_break",
                           parseSnbt(R"({blocks:"#minecraft:mineable/pickaxe"})")));
  sendPlayerAction(session, data, 0, stonePos, 1, 4);
  for (int i = 0; i < 100; ++i)
    session.playerEntity()->gameModeController(world).tick();
  sendPlayerAction(session, data, 2, stonePos, 1, 5);
  sendPlayerAction(session, data, 0, planksPos, 1, 6);
  for (int i = 0; i < 100; ++i)
    session.playerEntity()->gameModeController(world).tick();
  sendPlayerAction(session, data, 2, planksPos, 1, 7);
  require(world.getBlock(stonePos).isAir() &&
              world.getBlock(planksPos).is(Blocks::OAK_PLANKS),
          "Adventure can_break #tag predicate breaks stone and rejects planks");

  // 3) State property exact + ranged matcher.
  const Pos wheatHigh{3, 64, 7};
  const Pos wheatLow{4, 64, 7};
  world.setBlock({3, 63, 7}, Blocks::FARMLAND.defaultState());
  world.setBlock({4, 63, 7}, Blocks::FARMLAND.defaultState());
  world.setBlock(wheatHigh, Blocks::WHEAT.defaultState().with("age", "6"));
  world.setBlock(wheatLow, Blocks::WHEAT.defaultState().with("age", "2"));
  setMainHand(
      session,
      makeStackWithExtraComponent(
          Items::IRON_HOE, "minecraft:can_break",
          parseSnbt(R"([{blocks:"minecraft:wheat",state:{age:{min:"5",max:"7"}}}])")));
  sendPlayerAction(session, data, 0, wheatHigh, 1, 8);
  sendPlayerAction(session, data, 0, wheatLow, 1, 9);
  require(world.getBlock(wheatHigh).isAir() &&
              world.getBlock(wheatLow).is(Blocks::WHEAT),
          "Adventure can_break ranged state matcher checks min/max bounds");

  // 4) BlockEntity NBT matcher.
  const Pos matchChest{5, 64, 7};
  const Pos otherChest{6, 64, 7};
  world.setBlock(matchChest, Blocks::CHEST.defaultState());
  world.setBlock(otherChest, Blocks::CHEST.defaultState());
  world.ensureBlockEntity(matchChest, world.getBlock(matchChest));
  world.ensureBlockEntity(otherChest, world.getBlock(otherChest));
  if (auto be = blockEntityCast<ChestBlockEntity>(
          world.getBlockEntity(matchChest))) {
    be->lootTable = "minecraft:chests/simple_dungeon";
  }
  setMainHand(
      session,
      makeStackWithExtraComponent(
          Items::DIAMOND_AXE, "minecraft:can_break",
          parseSnbt(R"({blocks:"minecraft:chest",nbt:{LootTable:"minecraft:chests/simple_dungeon"}})")));
  sendPlayerAction(session, data, 0, matchChest, 1, 10);
  for (int i = 0; i < 100; ++i)
    session.playerEntity()->gameModeController(world).tick();
  sendPlayerAction(session, data, 2, matchChest, 1, 11);
  sendPlayerAction(session, data, 0, otherChest, 1, 12);
  for (int i = 0; i < 100; ++i)
    session.playerEntity()->gameModeController(world).tick();
  sendPlayerAction(session, data, 2, otherChest, 1, 13);
  require(world.getBlock(matchChest).isAir() &&
              world.getBlock(otherChest).is(Blocks::CHEST),
          "Adventure can_break nbt matcher matches BlockEntity payload");

  // 5) can_place_on: plain block item rejected, matching clicked block allowed.
  const Pos targetAboveStone{7, 64, 7};
  const Pos clickedStone{7, 63, 7};
  const Pos clickedDirt{8, 63, 7};
  const Pos targetAboveDirt{8, 64, 7};
  world.setBlock(clickedStone, Blocks::STONE.defaultState());
  world.setBlock(clickedDirt, Blocks::DIRT.defaultState());

  setMainHand(session, ItemStack(&Items::OAK_PLANKS, 1));
  sendUseItemOn(session, data, clickedStone, Direction::Up, 14);
  require(world.getBlock(targetAboveStone).isAir(),
          "Adventure mode blocks placement without can_place_on");

  setMainHand(
      session,
      makeStackWithExtraComponent(
          Items::OAK_PLANKS, "minecraft:can_place_on",
          parseSnbt(R"({blocks:"minecraft:stone"})")));
  sendUseItemOn(session, data, clickedDirt, Direction::Up, 15);
  sendUseItemOn(session, data, clickedStone, Direction::Up, 16);
  require(world.getBlock(targetAboveDirt).isAir() &&
              world.getBlock(targetAboveStone).is(Blocks::OAK_PLANKS),
          "Adventure mode enforces can_place_on against clicked block");

  // 6) Spectator ignores can_place_on / can_break.
  session.setGameMode(3);
  const Pos targetAboveStone2{7, 64, 8};
  world.setBlock({7, 63, 8}, Blocks::STONE.defaultState());
  sendUseItemOn(session, data, {7, 63, 8}, Direction::Up, 17);
  require(world.getBlock(targetAboveStone2).isAir(),
          "Spectator cannot place even with can_place_on");
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2)
    throw std::runtime_error("usage: todo_final_16_blocks_tests <protocol775_dir>");
  const ProtocolData data{std::filesystem::path(argv[1])};

  testDragonEggAttack(data);
  testRedstoneOreAttack(data);
  testIceSilkTouch(data);
  testTripwireShears(data);
  testLightPermissionLevel(data);
  testMagmaHotFloor();
  testRespawnAnchorWaterExplosion();
  testHugeMushroomsBonemeal();
  testHugeFungiBonemeal();
  testNyliumBonemeal();
  testStemBonemealFruitPlacement();
  testAdventureCanBreakAndCanPlaceOn(data);

  std::cout << "todo_final_16_blocks_tests passed" << '\n';
  return 0;
}
