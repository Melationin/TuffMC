#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace tuff;

class LivingProbeEntity final : public Entity {
public:
  LivingProbeEntity() : Entity("minecraft:armor_stand") {}
  bool isLiving() const override { return true; }
  bool hurt(World &, DamageKind kind, float amount) override {
    hurtCalls += 1;
    lastKind = kind;
    lastDamage = amount;
    return true;
  }
  void tick(World &) override {}

  int hurtCalls = 0;
  DamageKind lastKind = DamageKind::Generic;
  float lastDamage = 0.0f;
};

void buildFloor(World &world, int y = 63, int minX = -8, int maxX = 16,
                int minZ = -8, int maxZ = 16) {
  const auto stone = defaultState("stone");
  for (int x = minX; x <= maxX; ++x)
    for (int z = minZ; z <= maxZ; ++z)
      world.setBlock({x, y, z}, stone, 3);
}

void testFallingBlockConcreteAnvilAndBlockData() {
  World world;
  world.loadChunk(0, 0);
  buildFloor(world, 63);

  // Concrete powder falling into water solidifies into concrete.
  world.setBlock({2, 64, 2}, defaultState("water"), 3);
  auto *fallingConcrete = FallingBlockEntity::fall(
      world, {2, 68, 2}, defaultState("red_concrete_powder"));
  assert(fallingConcrete != nullptr);
  for (int i = 0; i < 40 && !fallingConcrete->isRemoved(); ++i)
    world.tick();
  assert(world.getBlock({2, 64, 2}).name() == "minecraft:red_concrete");

  // Anvil falling from height damages LivingProbeEntity, can chip/damage anvil.
  auto probe = std::make_shared<LivingProbeEntity>();
  probe->setPos(4.5, 64.0, 4.5);
  world.addEntity(probe);

  world.setSeed(77);
  auto *anvil =
      FallingBlockEntity::fall(world, {4, 72, 4}, defaultState("anvil"));
  assert(anvil != nullptr);
  for (int i = 0; i < 50 && !anvil->isRemoved(); ++i)
    world.tick();
  assert(probe->hurtCalls >= 1);
  assert(probe->lastKind == DamageKind::Anvil);
  assert(probe->lastDamage > 0.0f);
  const std::string landedName = world.getBlock({4, 64, 4}).name();
  assert(landedName == "minecraft:anvil" ||
         landedName == "minecraft:chipped_anvil" ||
         landedName == "minecraft:damaged_anvil" ||
         landedName == "minecraft:air");

  // FallingBlock blockData restores container contents on landing.
  nbt::Tag blockData = nbt::Tag::makeCompound();
  nbt::Tag items = nbt::Tag::makeList(10);
  nbt::Tag entry = nbt::Tag::makeCompound();
  entry.put("Slot", nbt::Tag::makeByte(0));
  entry.put("id", nbt::Tag::makeString("minecraft:redstone"));
  entry.put("count", nbt::Tag::makeInt(12));
  items.asList().push_back(std::move(entry));
  blockData.put("Items", std::move(items));

  auto barrelEntity = std::make_shared<FallingBlockEntity>(
      world, Vec3{6.5, 65.0, 6.5}, defaultState("barrel"));
  barrelEntity->blockData = blockData;
  world.addEntity(barrelEntity);
  for (int i = 0; i < 20 && !barrelEntity->isRemoved(); ++i)
    world.tick();
  assert(world.getBlock({6, 64, 6}).is(Blocks::BARREL));
  auto container = world.containerEntity({6, 64, 6});
  assert(container != nullptr);
  assert(container->getItem(0).id() == "minecraft:redstone");
  assert(container->getItem(0).count == 12);
}

void testMinecartVariantsAndHopperInteraction() {
  World world;
  world.loadChunk(0, 0);
  buildFloor(world, 63);

  // Rail line at y=64, x=0..6, z=2. Detector rail at x=2, powered comparator reading it.
  for (int x = 0; x <= 6; ++x)
    world.setBlock({x, 64, 2}, defaultState("rail"), 3);
  world.setBlock({2, 64, 2}, defaultState("detector_rail"), 3);

  auto cart = std::make_shared<MinecartChest>(world, Vec3{2.5, 64.1, 2.5});
  cart->setContainerItem(0, itemStack("minecraft:redstone", 64));
  cart->setContainerItem(1, itemStack("minecraft:redstone", 64));
  world.addEntity(cart);
  world.tick();

  const BlockState detState = world.getBlock({2, 64, 2});
  assert(propertyValue(detState, PropertyKind::Powered) == 1);
  assert(hasAnalogOutputSignal(detState));
  assert(comparatorAnalogOutput(world, {2, 64, 2}, detState, Direction::North) >=
         1);

  // Hopper ejecting into MinecartChest on rail at (4, 64, 2).
  world.setBlock({4, 65, 2}, defaultState("hopper").with("facing", "down"), 3);
  auto topHopper = blockEntityCast<HopperBlockEntity>(
      world.containerEntity({4, 65, 2}));
  assert(topHopper != nullptr);
  auto cartAt4 = std::make_shared<MinecartChest>(world, Vec3{4.5, 64.1, 2.5});
  world.addEntity(cartAt4);
  topHopper->setItem(0, itemStack("minecraft:iron_ingot", 2));
  topHopper->setChanged(world);
  for (int i = 0; i < 10; ++i)
    world.tick();
  assert(cartAt4->getContainerItem(0).id() == "minecraft:iron_ingot");

  // MinecartHopper sucks items above and activator rail toggles enabled.
  auto hopperCart =
      std::make_shared<MinecartHopper>(world, Vec3{6.5, 64.1, 2.5});
  world.addEntity(hopperCart);
  world.spawnItemAt({6.5, 64.5, 2.5}, "minecraft:gold_ingot", 3, false);
  for (int i = 0; i < 20 && hopperCart->getContainerItem(0).empty(); ++i)
    world.tick();
  assert(hopperCart->getContainerItem(0).id() == "minecraft:gold_ingot");
  assert(hopperCart->getContainerItem(0).count == 3);

  world.setBlock({6, 63, 2}, defaultState("redstone_block"), 3);
  world.setBlock({6, 64, 2}, defaultState("activator_rail"), 3);
  world.tick();
  assert(!hopperCart->enabled);

  // MinecartTNT primes on powered activator rail and explodes when falling onto ground.
  auto tntCart = std::make_shared<MinecartTNT>(world, Vec3{6.5, 64.1, 2.5});
  world.addEntity(tntCart);
  world.tick();
  assert(tntCart->isPrimed());
  assert(!tntCart->isRemoved());

  auto fallingTntCart =
      std::make_shared<MinecartTNT>(world, Vec3{12.5, 72.0, 12.5});
  world.addEntity(fallingTntCart);
  for (int i = 0; i < 40 && !fallingTntCart->isRemoved(); ++i)
    world.tick();
  assert(fallingTntCart->isRemoved());

  // MinecartFurnace pushes on fuel and consumes fuel each tick.
  auto furnaceCart =
      std::make_shared<MinecartFurnace>(world, Vec3{1.5, 64.1, 2.5});
  world.addEntity(furnaceCart);
  assert(furnaceCart->addFuel({0.5, 64.0, 2.5}, "minecraft:coal"));
  assert(furnaceCart->fuel == 3600);
  world.tick();
  assert(furnaceCart->fuel == 3599);
  assert(furnaceCart->deltaMovement.x > 0.0);

  // NewMinecartBehavior option runs without throwing and advances minecart along rail.
  world.minecartImprovements = true;
  auto newCart = std::make_shared<Minecart>(world, Vec3{1.5, 64.1, 2.5});
  newCart->deltaMovement = {0.3, 0.0, 0.0};
  world.addEntity(newCart);
  const double oldX = newCart->position.x;
  world.tick();
  assert(newCart->position.x > oldX);
}

void testProjectilesTargetWoodenButtonEnderPearlAndWindCharge() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(2, 0);
  buildFloor(world, 63, -8, 48, -8, 16);

  // Arrow hitting Target block sets power > 0 and keeps wooden button pressed.
  world.setBlock({4, 65, 4}, defaultState("target"), 3);
  auto arrow = std::make_shared<Arrow>();
  arrow->setPos(2.5, 65.5, 4.5);
  arrow->deltaMovement = {1.0, 0.0, 0.0};
  world.addEntity(arrow);
  for (int i = 0; i < 5; ++i)
    world.tick();
  assert(propertyValue(world.getBlock({4, 65, 4}), PropertyKind::Power) > 0);
  assert(arrow->isInGround());

  // Wooden button stays pressed past 30 ticks while an arrow overlaps its
  // outline shape (pressed floor button maxY is 64 + 1/16 = 64.0625).
  world.setBlock({6, 64, 6},
                 defaultState("oak_button").with("face", "floor"), 3);
  assert(buttonUse(world, {6, 64, 6}, world.getBlock({6, 64, 6})));
  auto pinArrow = std::make_shared<Arrow>();
  pinArrow->setPos(6.5, 64.02, 6.5);
  pinArrow->setInGround(true);
  world.addEntity(pinArrow);
  for (int i = 0; i < 40; ++i)
    world.tick();
  assert(poweredOf(world.getBlock({6, 64, 6})));
  pinArrow->discard();
  for (int i = 0; i < 35; ++i)
    world.tick();
  assert(!poweredOf(world.getBlock({6, 64, 6})));

  // ThrownEnderpearl invokes enderPearlTicketObserver (for ServerPlayer owner),
  // teleports owner to pre-tick oldPosition, and deals 5.0 EnderPearl damage.
  int ticketCalls = 0;
  int lastTicketCx = -999;
  world.observers().enderPearlTicketObserver = [&](int cx, int cz) -> std::int64_t {
    (void)cz;
    ++ticketCalls;
    lastTicketCx = cx;
    return 40;
  };
  auto owner =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 8.5}, "PearlThrower");
  owner->creative = false;
  world.addEntity(owner);

  world.setBlock({10, 65, 8}, defaultState("stone"), 3);
  auto pearl = std::make_shared<ThrownEnderpearl>();
  pearl->setOwner(owner.get());
  pearl->setPos(5.5, 65.5, 8.5);
  pearl->deltaMovement = {2.0, 0.0, 0.0};
  world.addEntity(pearl);
  for (int i = 0; i < 10 && !pearl->isRemoved(); ++i)
    world.tick();
  assert(ticketCalls >= 1);
  assert(lastTicketCx == 0);
  assert(pearl->isRemoved());
  assert(owner->position.x > 8.5 && owner->position.x < 10.0);
  assert(std::abs(owner->health() - 15.0f) < 1e-4f);

  // Ownerless pearl does NOT register chunk tickets.
  ticketCalls = 0;
  auto orphanPearl = std::make_shared<ThrownEnderpearl>();
  orphanPearl->setPos(2.5, 70.0, 8.5);
  orphanPearl->deltaMovement = {0.1, 0.0, 0.0};
  world.addEntity(orphanPearl);
  world.tick();
  assert(ticketCalls == 0);
  orphanPearl->discard();

  // WindCharge toggles non-iron door/lever on impact.
  world.setBlock({12, 65, 2}, defaultState("stone"), 3);
  world.setBlock({11, 65, 2},
                 defaultState("lever").with("face", "wall").with("facing", "west"),
                 3);
  assert(!poweredOf(world.getBlock({11, 65, 2})));
  auto wind = std::make_shared<WindCharge>();
  wind->setPos(10.2, 65.5, 2.5);
  wind->deltaMovement = {1.0, 0.0, 0.0};
  world.addEntity(wind);
  for (int i = 0; i < 6 && !wind->isRemoved(); ++i)
    world.tick();
  assert(wind->isRemoved());
  assert(poweredOf(world.getBlock({11, 65, 2})));

  // Dispenser firing arrow spawns Arrow entity and consumes item.
  world.setBlock({0, 65, 0},
                 defaultState("dispenser").with("facing", "east"), 3);
  ensureContainerBlockEntity(world, {0, 65, 0}, world.getBlock({0, 65, 0}));
  auto disp = blockEntityCast<DispenserBlockEntity>(
      world.containerEntity({0, 65, 0}));
  assert(disp != nullptr);
  disp->setItem(0, itemStack("minecraft:arrow", 2));
  const std::size_t beforeCount = world.entities.size();
  world.scheduleTick({0, 65, 0}, world.getBlock({0, 65, 0}).block(), 1);
  world.tick();
  assert(world.entities.size() > beforeCount);
  assert(disp->getItem(0).count == 1);
}

void testBoatsItemFramesEndCrystalAndXpOrbs() {
  World world;
  world.loadChunk(0, 0);
  buildFloor(world, 63);

  // Boat floats in water pool.
  for (int x = 0; x <= 4; ++x)
    for (int z = 0; z <= 4; ++z)
      world.setBlock({x, 64, z}, defaultState("water"), 3);
  auto boat = std::make_shared<Boat>(world, Vec3{2.5, 64.2, 2.5});
  world.addEntity(boat);
  world.tick();
  assert(boat->status() == AbstractBoat::Status::InWater);

  // ItemFrame comparator signal behind a solid stone block.
  world.setBlock({8, 64, 4}, defaultState("stone"), 3);
  world.setBlock({7, 64, 4},
                 defaultState("comparator").with("facing", "east"), 3);
  auto frame =
      std::make_shared<ItemFrame>(Pos{9, 64, 4}, Direction::East);
  frame->setFramedItem(world, itemStack("minecraft:diamond", 1));
  world.addEntity(frame);
  assert(frame->getAnalogOutput() == 1);
  frame->rotate(world);
  assert(frame->getAnalogOutput() == 2);
  world.scheduleTick({7, 64, 4}, Blocks::COMPARATOR, 1);
  world.tick();
  world.tick();
  assert(world.comparatorOutput({7, 64, 4}) == 2);

  // EndCrystal explodes when hurt.
  auto crystal = std::make_shared<EndCrystal>(world, Vec3{12.5, 65.0, 12.5});
  world.addEntity(crystal);
  const std::uint64_t explosionsBefore =
      world.diagnostics().explosionStats.explosions;
  assert(crystal->hurt(world, DamageKind::Attack, 1.0f));
  assert(crystal->isRemoved());
  assert(world.diagnostics().explosionStats.explosions == explosionsBefore + 1);

  // ExperienceOrb merges nearby compatible orbs cleanly (modulo-40 bucket).
  auto orb1 = std::make_shared<ExperienceOrb>(world, Vec3{10.5, 64.0, 10.5}, 5);
  auto orb2 = std::make_shared<ExperienceOrb>(world, Vec3{10.6, 64.0, 10.5}, 5);
  orb1->deltaMovement = {};
  orb2->deltaMovement = {};
  world.addEntityWithId(orb1, 100);
  world.addEntityWithId(orb2, 140);
  for (int i = 0; i < 45; ++i)
    world.tick();
  assert(orb1->isRemoved() || orb2->isRemoved());
  if (!orb1->isRemoved())
    assert(orb1->count == 2);
  else
    assert(orb2->count == 2);
}

void testEnderPearlChunkTicketIntegration() {
  struct MinimalStore final : RawChunkStore {
    StoreReadResult readChunk(const ChunkTicketPos &position) override {
      nbt::RootTag root;
      root.name = "";
      root.value = nbt::Tag::makeCompound();
      auto addTag = [](nbt::Tag &parent, std::string name, nbt::Tag val) {
        parent.put(std::move(name), std::move(val));
      };
      auto numTag = [](std::uint8_t type, std::int64_t value) {
        return nbt::Tag::makeIntKind(type, value);
      };
      auto strTag = [](std::string s) {
        return nbt::Tag::makeString(s);
      };
      auto listTag = [](std::uint8_t elemType, std::vector<nbt::Tag> elems) {
        return nbt::Tag::makeList(elemType, std::move(elems));
      };
      addTag(root.value, "DataVersion", numTag(3, 4786));
      addTag(root.value, "xPos", numTag(3, position.x));
      addTag(root.value, "zPos", numTag(3, position.z));
      addTag(root.value, "Status", strTag("minecraft:full"));
      addTag(root.value, "isLightOn", numTag(1, 1));
      nbt::Tag air = nbt::Tag::makeCompound();
      addTag(air, "Name", strTag("minecraft:air"));
      nbt::Tag states = nbt::Tag::makeCompound();
      addTag(states, "palette", listTag(10, {std::move(air)}));
      nbt::Tag section = nbt::Tag::makeCompound();
      addTag(section, "Y", numTag(1, 4));
      addTag(section, "block_states", std::move(states));
      addTag(root.value, "sections", listTag(10, {std::move(section)}));

      StoreReadResult res;
      res.status = StoreReadStatus::Found;
      res.nbt = nbt::writeRoot(root);
      return res;
    }
    StoreWriteResult writeChunk(const ChunkTicketPos &,
                                std::span<const std::uint8_t>, int) override {
      StoreWriteResult res;
      res.wrote = true;
      return res;
    }
  };

  World world;
  auto store = std::make_shared<MinimalStore>();
  WorldChunkManager wcm(
      world, store, 3, 10,
      [](const ChunkTicketPos &) {
        return EntityChunkDataResult{EntityChunkDataResult::Status::Empty, {}};
      });
  wcm.addPlayer(1, ChunkTicketPos{0, 0});
  for (int i = 0; i < 40 && !world.observers().entityTickPositionReady(Pos{2, 70, 2}); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    wcm.pump();
  }
  assert(world.observers().entityTickPositionReady(Pos{2, 70, 2}));

  auto owner =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "TicketOwner");
  owner->creative = false;
  world.addEntity(owner);

  auto pearl = std::make_shared<ThrownEnderpearl>();
  pearl->setOwner(owner.get());
  pearl->setPos(2.5, 70.0, 2.5);
  pearl->deltaMovement = {0.1, 0.0, 0.0};
  world.addEntity(pearl);
  world.tick();

  // Removing the player leaves chunk (0, 0) entity-ticking via EnderPearl ticket.
  wcm.removePlayer(1);
  const auto snapshot = wcm.ticketSources().query(ChunkTicketPos{0, 0});
  assert(snapshot.entityTickingDemand);
  assert(snapshot.loadingLevel <= ticket_levels::EntityTickingLevel);
}

void testPhase3VirtualHooksAndMinecartTntRailProtection() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  buildFloor(world, 63, 0, 31, 0, 15);

  // 1. Entity::playerTouch dispatches cleanly to ItemEntity and ExperienceOrb.
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5}, "Picker");
  int pickedItems = 0;
  player->onItemPickup = [&](const ItemStack &s) {
    pickedItems += s.count;
    return s.count;
  };
  world.addEntity(player);

  auto dropped = std::make_shared<ItemEntity>(
      world, Vec3{4.5, 64.0, 4.5}, itemStack("minecraft:redstone", 4), Vec3{},
      RestoreFromStorageTag{});
  dropped->pickupDelay = 0;
  world.addEntity(dropped);

  auto orb = std::make_shared<ExperienceOrb>(world, Vec3{4.5, 64.0, 4.5}, 13);
  world.addEntity(orb);

  int takenCallbacks = 0;
  world.observers().entityTakenObserver = [&](int, int, int) { ++takenCallbacks; };
  player->touchNearbyEntities(world);
  assert(pickedItems == 4);
  assert(dropped->isRemoved());
  assert(player->totalExperience == 13);
  assert(player->takeXpDelay == 2);
  assert(orb->isRemoved());
  assert(takenCallbacks >= 2);

  // 2. Entity::setYHeadRot / getYHeadRot virtual hooks (26.1 Entity.java:2905-2910).
  auto cart = std::make_shared<Minecart>(world, Vec3{8.5, 64.0, 4.5});
  Entity &cartBase = *cart;
  cartBase.yaw = 135.0f;
  cartBase.setYHeadRot(90.0f);
  assert(cartBase.getYHeadRot() == 0.0f);

  auto zombie = createMob(world, "minecraft:zombie");
  assert(zombie != nullptr);
  Entity &zombieBase = *zombie;
  zombieBase.setYHeadRot(123.5f);
  assert(std::abs(zombieBase.getYHeadRot() - 123.5f) < 1e-6f);

  // 3. Entity::interact virtual hook (Minecart / AbstractBoat mount player; TNT ignores).
  world.addEntity(cart);
  assert(cartBase.interact(world, *player));
  assert(player->isPassenger() && player->getVehicle().get() == cart.get());
  player->stopRiding();
  player->boardingCooldown = 0;

  auto raft = std::make_shared<Raft>(world, Vec3{10.5, 64.0, 4.5});
  world.addEntity(raft);
  Entity &raftBase = *raft;
  assert(raftBase.interact(world, *player));
  assert(player->isPassenger() && player->getVehicle().get() == raft.get());
  // Raft overrides rideHeight() to height * 0.8888889f (~0.5) vs height / 3.0f (0.1875) for Boat.
  auto oakBoat = std::make_shared<Boat>(world, Vec3{12.5, 64.0, 4.5},
                                        "minecraft:oak_boat",
                                        "minecraft:oak_boat");
  assert(std::abs(raft->getPassengerAttachmentPoint(*player, raft->dimensions(),
                                                    1.0f)
                      .y -
                  static_cast<double>(raft->dimensions().height * 0.8888889f)) <
         1e-6);
  assert(std::abs(oakBoat
                      ->getPassengerAttachmentPoint(*player, oakBoat->dimensions(),
                                                    1.0f)
                      .y -
                  static_cast<double>(oakBoat->dimensions().height / 3.0f)) <
         1e-6);
  player->stopRiding();
  player->boardingCooldown = 0;

  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{14.5, 64.0, 4.5}, Vec3{});
  assert(!static_cast<Entity &>(*tnt).interact(world, *player));
  assert(!player->isPassenger());

  // 4. Entity::addEntityPacketData virtual hook.
  auto fb = std::make_shared<FallingBlockEntity>(world, Vec3{14.5, 66.0, 4.5},
                                                 defaultState("sand"));
  const Entity &fbBase = *fb;
  assert(fbBase.addEntityPacketData([](const BlockState &s) {
           return static_cast<int>(s.id());
         }) == static_cast<int>(defaultState("sand").id()));
  assert(cartBase.addEntityPacketData([](const BlockState &s) {
           return static_cast<int>(s.id());
         }) == 0);

  // 5. MinecartTNT rail protection (26.1 MinecartTNT.java:175-189).
  // Primed MinecartTNT protects rails & the blocks directly beneath rails
  // (resistance=0.0f, shouldBlockExplode=false), while destroying non-rail stone.
  World primedWorld;
  primedWorld.loadChunk(0, 0);
  buildFloor(primedWorld, 63, 0, 15, 0, 15);
  primedWorld.setBlock({8, 64, 8}, defaultState("rail"), 3);
  primedWorld.setBlock({9, 64, 8}, defaultState("rail"), 3);
  primedWorld.setBlock({8, 64, 9}, defaultState("dirt"), 3);

  auto primedCart =
      std::make_shared<MinecartTNT>(primedWorld, Vec3{8.5, 64.0625, 8.5});
  primedCart->fuse = 1;
  assert(primedCart->isPrimed());
  assert(primedCart->getBlockExplosionResistance(
             primedWorld, {8, 64, 8}, defaultState("rail"), FluidState{},
             0.7f) == 0.0f);
  assert(primedCart->getBlockExplosionResistance(
             primedWorld, {8, 63, 8}, defaultState("stone"), FluidState{},
             6.0f) == 0.0f);
  assert(primedCart->getBlockExplosionResistance(
             primedWorld, {8, 64, 9}, defaultState("dirt"), FluidState{},
             0.5f) == 0.5f);
  assert(!primedCart->shouldBlockExplode(primedWorld, {8, 64, 8},
                                         defaultState("rail"), 3.0f));
  assert(!primedCart->shouldBlockExplode(primedWorld, {8, 63, 8},
                                         defaultState("stone"), 3.0f));
  assert(primedCart->shouldBlockExplode(primedWorld, {8, 64, 9},
                                        defaultState("dirt"), 3.0f));
  primedWorld.addEntity(primedCart);
  primedWorld.tick(); // fuse 1 -> 0
  primedWorld.tick(); // fuse == 0 -> explodes
  assert(primedCart->isRemoved());
  assert(isRailBlock(primedWorld.getBlock({8, 64, 8})));
  assert(isRailBlock(primedWorld.getBlock({9, 64, 8})));
  assert(primedWorld.getBlock({8, 63, 8}) == defaultState("stone"));
  assert(primedWorld.getBlock({9, 63, 8}) == defaultState("stone"));
  assert(primedWorld.getBlock({8, 64, 9}).isAir());

  // Unprimed MinecartTNT (fuse == -1) exploding on fall onto stone DOES destroy
  // an adjacent rail (unlike a primed MinecartTNT, which protects rails).
  World unprimedWorld;
  unprimedWorld.loadChunk(0, 0);
  buildFloor(unprimedWorld, 63, 0, 15, 0, 15);
  unprimedWorld.setBlock({9, 64, 8}, defaultState("rail"), 3);
  auto unprimedCart =
      std::make_shared<MinecartTNT>(unprimedWorld, Vec3{8.5, 72.0, 8.5});
  assert(!unprimedCart->isPrimed());
  assert(unprimedCart->getBlockExplosionResistance(
             unprimedWorld, {9, 64, 8}, defaultState("rail"), FluidState{},
             0.7f) == 0.7f);
  assert(unprimedCart->shouldBlockExplode(unprimedWorld, {9, 64, 8},
                                          defaultState("rail"), 3.0f));
  unprimedWorld.addEntity(unprimedCart);
  for (int i = 0; i < 40 && !unprimedCart->isRemoved(); ++i)
    unprimedWorld.tick();
  assert(unprimedCart->isRemoved());
  assert(unprimedWorld.getBlock({9, 64, 8}).isAir());
}

void testEntityOopHierarchyAndVirtualDispatch() {
  World world;
  world.loadChunk(0, 0);
  buildFloor(world, 63);

  // 1. createMob instantiates exact concrete OOP subclasses.
  auto slime = createMob(world, "minecraft:slime");
  auto magma = createMob(world, "minecraft:magma_cube");
  auto zombie = createMob(world, "minecraft:zombie");
  auto drowned = createMob(world, "minecraft:drowned");
  auto spider = createMob(world, "minecraft:spider");
  auto piglin = createMob(world, "minecraft:piglin");
  auto trader = createMob(world, "minecraft:wandering_trader");
  auto cat = createMob(world, "minecraft:cat");
  auto cow = createMob(world, "minecraft:cow");
  auto cod = createMob(world, "minecraft:cod");
  auto squid = createMob(world, "minecraft:squid");
  auto hoglin = createMob(world, "minecraft:hoglin");
  auto skeleton = createMob(world, "minecraft:skeleton");
  auto ghast = createMob(world, "minecraft:ghast");

  assert(dynamic_cast<Slime *>(slime.get()) != nullptr &&
         dynamic_cast<MagmaCube *>(slime.get()) == nullptr);
  assert(dynamic_cast<MagmaCube *>(magma.get()) != nullptr);
  assert(dynamic_cast<Zombie *>(zombie.get()) != nullptr);
  assert(dynamic_cast<Zombie *>(drowned.get()) != nullptr &&
         drowned->canBreatheUnderwater() && zombie->canBreatheUnderwater());
  assert(dynamic_cast<Spider *>(spider.get()) != nullptr);
  assert(dynamic_cast<Piglin *>(piglin.get()) != nullptr);
  assert(dynamic_cast<WanderingTrader *>(trader.get()) != nullptr &&
         dynamic_cast<AgeableMob *>(trader.get()) != nullptr);
  assert(dynamic_cast<Cat *>(cat.get()) != nullptr &&
         dynamic_cast<TamableAnimal *>(cat.get()) != nullptr &&
         dynamic_cast<Animal *>(cat.get()) != nullptr);
  assert(dynamic_cast<Animal *>(cow.get()) != nullptr &&
         dynamic_cast<Cat *>(cow.get()) == nullptr);
  assert(dynamic_cast<WaterAnimal *>(cod.get()) != nullptr &&
         cod->canBreatheUnderwater());
  assert(dynamic_cast<AgeableWaterCreature *>(squid.get()) != nullptr &&
         squid->canBreatheUnderwater());
  assert(dynamic_cast<Hoglin *>(hoglin.get()) != nullptr &&
         dynamic_cast<Animal *>(hoglin.get()) != nullptr &&
         dynamic_cast<AgeableMob *>(hoglin.get()) != nullptr &&
         hoglin->removeWhenFarAway(100000.0));
  assert(dynamic_cast<Monster *>(skeleton.get()) != nullptr);
  assert(dynamic_cast<PathfinderMob *>(ghast.get()) == nullptr);

  // 2. Virtual dispatch through Mob & / Entity & base references.
  Mob &magmaBase = *magma;
  magmaBase.setSize(4, true);
  assert(magmaBase.getSize() == 4);
  assert(std::abs(magmaBase.attributeValue(AttributeId::Armor) - 12.0) < 1e-6);

  Mob &traderBase = *trader;
  traderBase.setDespawnDelay(2);
  traderBase.setPos({4.5, 64.0, 4.5});
  world.addEntity(trader);
  static_cast<Entity &>(traderBase).tick(world);
  assert(!traderBase.isRemoved() && traderBase.getDespawnDelay() == 1);
  static_cast<Entity &>(traderBase).tick(world);
  assert(traderBase.isRemoved());

  Mob &catBase = *cat;
  catBase.tickCount = 2400;
  assert(!catBase.removeWhenFarAway(100000.0));
  catBase.tickCount = 2401;
  assert(catBase.removeWhenFarAway(100000.0));

  Mob &piglinBase = *piglin;
  piglinBase.setBaby(true);
  assert(piglinBase.entityData().get<bool>(Mob::kDataPiglinBabyId));
  assert(!piglinBase.entityData().has(Mob::kDataBabyId) ||
         !piglinBase.entityData().get<bool>(Mob::kDataBabyId));

  // 3. NBT parity: Zombie IsBaby vs AgeableMob Age vs 0-based Slime Size.
  std::string err;
  zombie->uuid = {1, 2, 3, 4};
  zombie->setBaby(true);
  nbt::Tag zombieNbt = entity_codec::encodeEntityNbt(*zombie, err);
  assert(zombieNbt.isCompound() && zombieNbt.get("IsBaby") != nullptr &&
         zombieNbt.get("IsBaby")->asNumber() == 1 &&
         zombieNbt.get("Age") == nullptr);

  cow->uuid = {1, 2, 3, 5};
  cow->setAge(-500);
  nbt::Tag cowNbt = entity_codec::encodeEntityNbt(*cow, err);
  assert(cowNbt.isCompound() && cowNbt.get("Age") != nullptr &&
         cowNbt.get("Age")->asNumber() == -500 &&
         cowNbt.get("IsBaby") == nullptr);

  slime->uuid = {1, 2, 3, 6};
  slime->setSize(4, true);
  nbt::Tag slimeNbt = entity_codec::encodeEntityNbt(*slime, err);
  assert(slimeNbt.isCompound() && slimeNbt.get("Size") != nullptr &&
         slimeNbt.get("Size")->asNumber() == 3);
  auto decodedSlime = entity_codec::decodeEntityNbt(world, slimeNbt);
  assert(decodedSlime.status == entity_codec::DecodeStatus::Ok &&
         dynamic_cast<Slime *>(decodedSlime.entity.get()) != nullptr &&
         static_cast<Mob *>(decodedSlime.entity.get())->getSize() == 4);

  // 4. Raft / ChestRaft & GlowItemFrame OOP inheritance and virtual dispatch.
  auto raftEnt = createEntityById(world, "minecraft:bamboo_raft",
                                  {6.5, 64.0, 6.5});
  auto chestRaftEnt = createEntityById(world, "minecraft:bamboo_chest_raft",
                                       {8.5, 64.0, 6.5});
  auto *raftPtr = dynamic_cast<Raft *>(raftEnt.get());
  auto *chestRaftPtr = dynamic_cast<ChestRaft *>(chestRaftEnt.get());
  assert(raftPtr != nullptr && dynamic_cast<Boat *>(raftPtr) != nullptr);
  assert(chestRaftPtr != nullptr &&
         dynamic_cast<ChestBoat *>(chestRaftPtr) != nullptr);
  ServerPlayer rider(world, {6.5, 64.0, 6.5}, "Rider");
  assert(std::abs(raftPtr
                      ->getPassengerAttachmentPoint(rider, raftPtr->dimensions(),
                                                    1.0f)
                      .y -
                  static_cast<double>(raftPtr->dimensions().height * 0.8888889f)) <
         1e-6);
  assert(std::abs(chestRaftPtr
                      ->getPassengerAttachmentPoint(
                          rider, chestRaftPtr->dimensions(), 1.0f)
                      .y -
                  static_cast<double>(chestRaftPtr->dimensions().height *
                                      0.8888889f)) < 1e-6);
  assert(std::abs(chestRaftPtr
                      ->getPassengerAttachmentPoint(
                          rider, chestRaftPtr->dimensions(), 1.0f)
                      .z -
                  0.15) < 1e-6);

  auto glowEnt = createEntityById(world, "minecraft:glow_item_frame",
                                  {2.5, 65.0, 2.5});
  auto *glowPtr = dynamic_cast<GlowItemFrame *>(glowEnt.get());
  assert(glowPtr != nullptr && dynamic_cast<ItemFrame *>(glowPtr) != nullptr);
  assert(glowPtr->isGlow());
  assert(glowPtr->frameItemId() == "minecraft:glow_item_frame");
}

void testBatch1PhysicsAndContainerP0Regressions() {
  // P0-3 & P0-4: Hopper minecart failed insertion must NOT delete items from
  // the source container, and merging must preserve distinct item components.
  {
    World world;
    world.loadChunk(0, 0);
    world.setBlock({2, 64, 2}, defaultState("rail").with("shape", "east_west"), 3);
    world.setBlock({2, 66, 2}, defaultState("chest"), 3);
    auto chest = world.containerEntity({2, 66, 2});
    assert(chest != nullptr);
    chest->setItem(0, itemStack(Items::DIRT, 5));

    auto cart = std::make_shared<MinecartHopper>(world, Vec3{2.5, 64.0625, 2.5});
    // Fill all 5 slots partially with cobblestone so cart is NOT full, yet
    // cannot accept dirt from the chest above.
    for (int i = 0; i < 5; ++i)
      cart->setContainerItem(i, itemStack(Items::COBBLESTONE, 1));
    world.addEntity(cart);

    for (int t = 0; t < 5; ++t)
      world.tick();
    assert(chest->getItem(0).is(Items::DIRT) && chest->getItem(0).count == 5);

    // P0-4: ContainerEntity::addItemToContainer must not merge items with
    // different components (e.g. different custom names).
    auto cart2 = std::make_shared<MinecartHopper>(world, Vec3{6.5, 64.0625, 2.5});
    ItemComponentData nameA;
    nameA.setCustomName("Alpha");
    ItemComponentData nameB;
    nameB.setCustomName("Beta");
    ItemStack stackA = withItemComponents(itemStack(Items::DIRT, 1), std::move(nameA));
    ItemStack stackB = withItemComponents(itemStack(Items::DIRT, 1), std::move(nameB));
    cart2->setContainerItem(0, stackA);
    ItemStack rem = cart2->addItemToContainer(world, stackB);
    assert(rem.empty());
    assert(cart2->getContainerItem(0).count == 1 &&
           cart2->getContainerItem(0).components &&
           cart2->getContainerItem(0).components->customNamePlain() == "Alpha");
    assert(cart2->getContainerItem(1).count == 1 &&
           cart2->getContainerItem(1).components &&
           cart2->getContainerItem(1).components->customNamePlain() == "Beta");
  }

  // P0-5: Bow-fired arrow pickup must return an arrow, NEVER a copy of the bow.
  {
    World world;
    world.loadChunk(0, 0);
    for (int x = -2; x <= 6; ++x)
      for (int z = -2; z <= 2; ++z)
        world.rawSetBlock({x, 63, z}, defaultState("stone"));

    auto shooter =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Archer");
    ItemStack received;
    shooter->onItemPickup = [&](const ItemStack &s) {
      received = s;
      return s.count;
    };
    world.addEntity(shooter);

    ItemComponentData bowComp;
    bowComp.setCustomName("SuperBow");
    ItemStack bow = withItemComponents(itemStack(Items::BOW, 1), std::move(bowComp));
    ItemUseParams params;
    params.player = shooter.get();
    params.eyePos = {0.5, 65.62, 0.5};
    params.pitch = 90.0f; // shoot straight down into floor
    params.yaw = 0.0f;
    params.findOrConsumeProjectile = [&](bool) -> std::optional<ItemStack> {
      return itemStack(Items::ARROW, 1);
    };
    const ItemUseResult res =
        releaseUsingItem(world, bow, params, 20);
    assert(res.outcome == InteractionOutcome::Success);

    std::shared_ptr<AbstractArrow> firedArrow;
    for (const auto &e : world.entities) {
      if (auto a = std::dynamic_pointer_cast<AbstractArrow>(e)) {
        firedArrow = a;
        break;
      }
    }
    assert(firedArrow != nullptr);
    firedArrow->setInGround(true);
    firedArrow->shakeTime = 0;
    firedArrow->playerTouch(world, *shooter);
    assert(firedArrow->isRemoved());
    assert(received.is(Items::ARROW));
    assert(!received.is(Items::BOW));
  }

  // P0-6: FallingBlockEntity landing a container preserves TileEntityData item components.
  {
    World world;
    world.loadChunk(0, 0);
    world.rawSetBlock({4, 63, 4}, defaultState("stone"));
    auto fb = std::make_shared<FallingBlockEntity>(world, Vec3{4.5, 64.5, 4.5},
                                                   defaultState("chest"));
    ItemComponentData relicComp;
    relicComp.setCustomName("Relic");
relicComp.getOrEmplace<ComponentId::Enchantments>()["minecraft:sharpness"] = 5;
    ItemStack relic =
        withItemComponents(itemStack(Items::DIAMOND_SWORD, 1), std::move(relicComp));
    nbt::Tag entry = encodeItemStackNbt(relic);
    entry.put("Slot", nbt::Tag::makeByte(3));
    nbt::Tag itemsList = nbt::Tag::makeList(10);
    itemsList.asList().push_back(std::move(entry));
    nbt::Tag tile = nbt::Tag::makeCompound();
    tile.put("Items", std::move(itemsList));
    fb->blockData = std::move(tile);
    world.addEntity(fb);
    for (int t = 0; t < 15 && !fb->isRemoved(); ++t)
      world.tick();
    assert(world.getBlock({4, 64, 4}).is(Blocks::CHEST));
    auto landedChest = world.containerEntity({4, 64, 4});
    assert(landedChest != nullptr);
    const ItemStack &slot3 = landedChest->getItem(3);
    assert(slot3.is(Items::DIAMOND_SWORD) && slot3.count == 1 &&
           slot3.components && slot3.components->customNamePlain() == "Relic" &&
           slot3.enchantmentLevel("minecraft:sharpness") == 5);
  }

  // P0-7: Critical arrow at INT32_MAX base damage saturates without signed overflow UB.
  {
    struct CritDamageProbe final : LivingEntity {
      CritDamageProbe() : LivingEntity("minecraft:villager") {}
      bool hurtServer(World &, const DamageSource &, float amount) override {
        ++hurtCalls;
        lastDamage = amount;
        return true;
      }
      int hurtCalls = 0;
      float lastDamage = 0.0f;
    };
    World world;
    world.loadChunk(0, 0);
    auto target = std::make_shared<CritDamageProbe>();
    target->setPos({2.0, 64.0, 0.5});
    world.addEntity(target);
    auto arrow = std::make_shared<Arrow>();
    arrow->setPos({0.5, 64.5, 0.5});
    arrow->deltaMovement = {2.0, 0.0, 0.0};
    arrow->setBaseDamage(2.147483647e9);
    arrow->setCritArrow(true);
    world.addEntity(arrow);
    world.tick();
    assert(target->hurtCalls == 1);
    assert(target->lastDamage > 0.0f &&
           target->lastDamage <=
               static_cast<float>(std::numeric_limits<std::int32_t>::max()));
  }
}

void testProjectiles26_1ParityP1() {
  // 1. B-P1-1: Snowball pre-sweep gravity + inertia exact 26.1 golden match at t=1.
  {
    World world;
    world.loadChunk(0, 0);
    auto sb = std::make_shared<Snowball>();
    sb->setPos(0.5, 100.0, 0.5);
    sb->setDeltaMovement(0.6, 0.3, -0.2);
    world.addEntity(sb);
    world.tick();
    assert(std::abs(sb->position.x - 1.094) < 1e-5);
    assert(std::abs(sb->position.y - 100.2673) < 1e-5);
    assert(std::abs(sb->position.z - 0.302) < 1e-5);
    assert(std::abs(sb->deltaMovement.x - 0.594) < 1e-5);
    assert(std::abs(sb->deltaMovement.y - 0.2673) < 1e-5);
    assert(std::abs(sb->deltaMovement.z - (-0.198)) < 1e-5);

    auto noGravSb = std::make_shared<Snowball>();
    noGravSb->setNoGravity(true);
    noGravSb->setPos(0.5, 100.0, 0.5);
    noGravSb->setDeltaMovement(0.0, 0.3, 0.0);
    world.addEntity(noGravSb);
    world.tick();
    assert(std::abs(noGravSb->deltaMovement.y - 0.297) < 1e-5);
  }

  // 2. B-P1-13: SpectralArrow applies Glowing with configured duration.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto victim = createMob(world, "minecraft:zombie");
    assert(victim != nullptr);
    victim->setNoAi(true);
    victim->setPos({3.0, 64.0, 0.5});
    world.addEntity(victim);

    auto spec = std::make_shared<SpectralArrow>();
    spec->duration = 160;
    spec->setPos({1.5, 65.0, 0.5});
    spec->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(spec);
    world.tick();
    assert(victim->hasEffect(MobEffectId::Glowing));
    assert(victim->getEffect(MobEffectId::Glowing)->duration == 160);
    assert(victim->isGlowing());
  }

  // 3. B-P1-15: Snowball deals 3.0 damage to Blaze and 0.0 to non-Blaze;
  // ThrownEgg hatches baby chickens.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto blaze = createMob(world, "minecraft:blaze");
    assert(blaze != nullptr);
    blaze->setNoAi(true);
    blaze->setPos({3.0, 64.0, 0.5});
    world.addEntity(blaze);
    const float blazeHp0 = blaze->health();

    auto sbBlaze = std::make_shared<Snowball>();
    sbBlaze->setPos({1.5, 65.0, 0.5});
    sbBlaze->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(sbBlaze);
    world.tick();
    assert(sbBlaze->isRemoved());
    assert(std::abs((blazeHp0 - blaze->health()) - 3.0f) < 1e-4f);

    auto zombie = createMob(world, "minecraft:zombie");
    assert(zombie != nullptr);
    zombie->setNoAi(true);
    zombie->setPos({3.0, 64.0, 4.5});
    world.addEntity(zombie);
    const float zombieHp0 = zombie->health();

    auto sbZombie = std::make_shared<Snowball>();
    sbZombie->setPos({1.5, 65.0, 4.5});
    sbZombie->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(sbZombie);
    world.tick();
    assert(sbZombie->isRemoved());
    assert(std::abs(zombie->health() - zombieHp0) < 1e-4f);

    // ThrownEgg hatches at least one baby chicken across 64 throws.
    world.setSeed(12345);
    int babyChickens = 0;
    for (int i = 0; i < 64; ++i) {
      auto egg = std::make_shared<ThrownEgg>();
      egg->setPos({6.5, 64.3, 6.5});
      egg->setDeltaMovement(0.0, -1.0, 0.0);
      world.addEntity(egg);
      world.tick();
      assert(egg->isRemoved());
    }
    for (const auto &e : world.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:chicken") {
        auto *mob = dynamic_cast<Mob *>(e.get());
        assert(mob != nullptr && mob->isBaby() &&
               mob->getAge() <= Mob::kBabyStartAge + 64);
        ++babyChickens;
      }
    }
    assert(babyChickens >= 1);
  }

  // 4. B-P1-16: ThrownExperienceBottle uses 0.07 gravity & splits XP orbs into
  // vanilla denominations.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto xpAir = std::make_shared<ThrownExperienceBottle>();
    xpAir->setPos(0.5, 100.0, 0.5);
    xpAir->setDeltaMovement(0.0, 0.0, 0.0);
    world.addEntity(xpAir);
    world.tick();
    assert(std::abs(xpAir->deltaMovement.y - (-0.07 * 0.99)) < 1e-5);
    assert(std::abs(xpAir->position.y - (100.0 - 0.07 * 0.99)) < 1e-5);

    world.setSeed(99);
    int splitMultiOrbBottles = 0;
    for (int i = 0; i < 16; ++i) {
      World sw;
      sw.loadChunk(0, 0);
      buildFloor(sw, 63);
      sw.setSeed(100 + i);
      auto bottle = std::make_shared<ThrownExperienceBottle>();
      bottle->setPos(4.5, 64.3, 4.5);
      bottle->setDeltaMovement(0.0, -1.0, 0.0);
      sw.addEntity(bottle);
      sw.tick();
      assert(bottle->isRemoved());
      int orbCount = 0;
      int totalXp = 0;
      for (const auto &e : sw.entities) {
        if (auto *orb = dynamic_cast<ExperienceOrb *>(e.get())) {
          assert(orb->xpValue == 1 || orb->xpValue == 3 || orb->xpValue == 7);
          orbCount += orb->count;
          totalXp += orb->xpValue * orb->count;
        }
      }
      assert(totalXp >= 3 && totalXp <= 11);
      if (orbCount >= 2)
        ++splitMultiOrbBottles;
    }
    assert(splitMultiOrbBottles >= 1);
  }

  // 5. B-P1-10/11/12: Water arrow damage reflects 0.6x submerged speed;
  // Piercing I arrow damages 2 targets and survives to embed in wall behind;
  // rejected hit bounces instead of discarding; inBlockState NBT & state-only
  // change keeps arrow embedded.
  {
    struct DamageRecordProbe final : LivingEntity {
      DamageRecordProbe() : LivingEntity("minecraft:villager") {}
      bool hurtServer(World &, const DamageSource &, float amount) override {
        if (reject)
          return false;
        ++hurtCalls;
        lastDamage = amount;
        return true;
      }
      bool reject = false;
      int hurtCalls = 0;
      float lastDamage = 0.0f;
    };

    // Water inertia before hit: speed 2.0 * 0.6 * baseDamage 2.0 = 2.4 -> ceil = 3.
    {
      World world;
      world.loadChunk(0, 0);
      buildFloor(world, 63);
      for (int x = 0; x <= 6; ++x)
        world.setBlock({x, 65, 2}, defaultState("water"), 3);
      auto probe = std::make_shared<DamageRecordProbe>();
      probe->setPos({3.0, 64.5, 2.5});
      world.addEntity(probe);

      auto arrow = std::make_shared<Arrow>();
      arrow->setPos({1.5, 65.5, 2.5});
      arrow->setDeltaMovement(2.0, 0.0, 0.0);
      arrow->setBaseDamage(2.0);
      world.addEntity(arrow);
      world.tick();
      assert(probe->hurtCalls == 1);
      assert(std::abs(probe->lastDamage - 3.0f) < 1e-4f);
    }

    // Piercing I damages two targets and stays alive to embed in wall behind.
    {
      World world;
      world.loadChunk(0, 0);
      buildFloor(world, 63);
      world.setBlock({6, 65, 2}, defaultState("stone"), 3);
      auto t1 = std::make_shared<DamageRecordProbe>();
      auto t2 = std::make_shared<DamageRecordProbe>();
      t1->setPos({2.5, 64.5, 2.5});
      t2->setPos({4.5, 64.5, 2.5});
      world.addEntity(t1);
      world.addEntity(t2);

      auto arrow = std::make_shared<Arrow>();
      arrow->setPierceLevel(1);
      arrow->setNoGravity(true);
      arrow->setPos({1.0, 65.5, 2.5});
      arrow->setDeltaMovement(6.0, 0.0, 0.0);
      world.addEntity(arrow);
      world.tick();
      assert(t1->hurtCalls == 1);
      assert(t2->hurtCalls == 1);
      assert(!arrow->isRemoved());
      assert(arrow->isInGround());

      // State-only change (redstone_lamp lit) keeps arrow embedded; breaking
      // block releases it.
      world.setBlock({6, 65, 2}, defaultState("redstone_lamp"), 3);
      auto lampArrow = std::make_shared<Arrow>();
      lampArrow->setPos({5.2, 65.5, 2.5});
      lampArrow->setDeltaMovement(1.5, 0.0, 0.0);
      world.addEntity(lampArrow);
      world.tick();
      assert(lampArrow->isInGround());
      world.setBlock({6, 65, 2},
                     defaultState("redstone_lamp").with("lit", "true"), 3);
      world.tick();
      assert(lampArrow->isInGround());

      // inBlockState NBT round-trip.
      nbt::Tag tag = nbt::Tag::makeCompound();
      lampArrow->addAdditionalSaveData(tag);
      assert(tag.get("inBlockState") != nullptr);
      Arrow restored;
      restored.setPos(lampArrow->position);
      restored.readAdditionalSaveData(tag);
      assert(restored.isInGround());

      // Breaking support block causes arrow to fall out.
      world.setBlock({6, 65, 2}, defaultState("air"), 3);
      world.tick();
      assert(!lampArrow->isInGround());
    }

    // Rejected hit bounces arrow back (~-0.1x) instead of discarding.
    {
      World world;
      world.loadChunk(0, 0);
      buildFloor(world, 63);
      auto blocker = std::make_shared<DamageRecordProbe>();
      blocker->reject = true;
      blocker->setPos({3.0, 64.5, 2.5});
      world.addEntity(blocker);

      auto arrow = std::make_shared<Arrow>();
      arrow->setPos({1.5, 65.5, 2.5});
      arrow->setDeltaMovement(2.0, 0.0, 0.0);
      world.addEntity(arrow);
      world.tick();
      assert(!arrow->isRemoved());
      assert(arrow->deltaMovement.x < 0.0);
    }
  }

  // 6. B-P1-14: ThrownTrident Loyalty waits until inGroundTime > 4 and
  // Channeling does not strike on rejected entity hit.
  {
    struct RejectProbe final : LivingEntity {
      RejectProbe() : LivingEntity("minecraft:villager") {}
      bool hurtServer(World &, const DamageSource &, float) override {
        return false;
      }
    };
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.setWeatherParameters(0, 6000, true, true);
    world.prepareWeather();

    auto owner =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Triton");
    owner->creative = false;
    world.addEntity(owner);

    // Loyalty delay check: embedded trident stays physical for first 4 ground ticks.
    world.setBlock({4, 65, 0}, defaultState("stone"), 3);
    auto loyTrident = std::make_shared<ThrownTrident>();
    loyTrident->setOwner(owner.get());
    loyTrident->loyalty = 3;
    loyTrident->setPos({2.8, 65.5, 0.5});
    loyTrident->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(loyTrident);
    world.tick(); // embeds -> inGround=true, inGroundTime=0
    assert(loyTrident->isInGround() && !loyTrident->noPhysics);
    for (int t = 0; t < 4; ++t) {
      world.tick(); // inGroundTime becomes 1, 2, 3, 4 -> still not returning
      assert(!loyTrident->noPhysics);
    }
    world.tick(); // inGroundTime becomes 5 (checked at start of next tick)
    world.tick(); // inGroundTime > 4 -> dealtDamage=true -> noPhysics=true
    assert(loyTrident->noPhysics || loyTrident->isRemoved());

    // Channeling rejected hit spawns no LightningBolt.
    auto rejectTarget = std::make_shared<RejectProbe>();
    rejectTarget->setPos({8.5, 64.0, 8.5});
    world.addEntity(rejectTarget);
    auto chTrident = std::make_shared<ThrownTrident>();
    chTrident->setOwner(owner.get());
    chTrident->setFiredFromWeapon(withItemEnchantment(
        itemStack(Items::TRIDENT, 1), "minecraft:channeling", 1));
    chTrident->setPos({7.0, 65.0, 8.5});
    chTrident->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(chTrident);
    world.tick();
    bool foundBolt = false;
    for (const auto &e : world.entities) {
      if (dynamic_cast<LightningBolt *>(e.get()))
        foundBolt = true;
    }
    assert(!foundBolt);
  }

  // 7. B-P1-18/19: Water splash rehydrates Axolotl (+1800 clamped to max),
  // deals Magic damage to water-sensitive mob, and emits GameEvent::BlockChange
  // when dousing campfire; splash potion enforces 20-tick cutoff.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    int blockChangeEvents = 0;
    world.observers().gameEventObserver =
        [&](GameEventId id, Vec3, const GameEventContext &) {
          if (id == GameEventId::BlockChange)
            ++blockChangeEvents;
        };

    world.setBlock({4, 64, 4}, defaultState("campfire").with("lit", "true"), 3);
    auto axolotl = createMob(world, "minecraft:axolotl");
    assert(axolotl != nullptr);
    axolotl->setPos({5.5, 64.0, 4.5});
    axolotl->setAirSupply(1000);
    world.addEntity(axolotl);

    auto waterSplash = std::make_shared<ThrownPotion>(
        makePotionStack("minecraft:splash_potion", "water", 1));
    waterSplash->setPos({4.5, 65.1, 4.5});
    waterSplash->setDeltaMovement(0.0, -1.0, 0.0);
    world.addEntity(waterSplash);
    world.tick();
    assert(waterSplash->isRemoved());
    assert(world.getBlock({4, 64, 4}).getView("lit") == "false");
    assert(blockChangeEvents >= 1);
    assert(axolotl->airSupply() >= 2799 && axolotl->airSupply() <= 2800);
  }

  // 8. B-P1-20: Passive Breeze deflection preserves owner, halves fireball
  // acceleration, and deflects ShulkerBullet.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto breeze = createMob(world, "minecraft:breeze");
    assert(breeze != nullptr);
    breeze->setNoAi(true);
    breeze->setPos({6.5, 64.0, 4.5});
    world.addEntity(breeze);

    auto ghast = createMob(world, "minecraft:ghast");
    assert(ghast != nullptr);
    ghast->setNoAi(true);
    ghast->setPos({0.5, 70.0, 4.5});
    world.addEntity(ghast);

    auto fb = std::make_shared<LargeFireball>(1);
    fb->setOwner(ghast.get());
    fb->setPos({4.5, 65.0, 4.5});
    fb->assignDirectionalMovement({1.0, 0.0, 0.0}, 0.2);
    fb->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(fb);
    world.tick();
    assert(!fb->isRemoved());
    assert(fb->deltaMovement.x < 0.0);
    assert(fb->getOwner(world) == ghast.get());
    assert(std::abs(fb->accelerationPower() - 0.1) < 1e-6);

    auto bullet = std::make_shared<ShulkerBullet>();
    bullet->setOwner(ghast.get());
    bullet->setPos({4.5, 65.0, 4.5});
    bullet->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(bullet);
    const float breezeHpBefore = breeze->health();
    world.tick();
    assert(!bullet->isRemoved());
    assert(bullet->deltaMovement.x < 0.0);
    assert(bullet->getOwner(world) == ghast.get());
    assert(breeze->health() == breezeHpBefore);
    assert(!breeze->hasEffect(MobEffectId::Levitation));
  }

  // 9. B-P1-21: WindCharge moves to entity contact point BEFORE exploding.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    // Lever near tick start (x=2) vs lever at target entity (x=7).
    world.setBlock({2, 64, 4},
                   defaultState("lever").with("face", "floor").with("facing", "north"),
                   3);
    world.setBlock({7, 64, 4},
                   defaultState("lever").with("face", "floor").with("facing", "north"),
                   3);
    auto target = createMob(world, "minecraft:zombie");
    assert(target != nullptr);
    target->setNoAi(true);
    target->setPos({7.5, 64.0, 4.5});
    world.addEntity(target);

    auto wc = std::make_shared<WindCharge>();
    wc->setPos({2.5, 64.5, 4.5});
    wc->setDeltaMovement(6.0, 0.0, 0.0);
    world.addEntity(wc);
    world.tick();
    assert(wc->isRemoved());
    assert(poweredOf(world.getBlock({7, 64, 4})));
    assert(!poweredOf(world.getBlock({2, 64, 4})));
  }
}

void testTrackBP1P2PhysicsProjectileVehicleParity() {
  auto fillSectionLight = [](World &world, Pos pos, std::uint8_t blockPair,
                             std::uint8_t skyPair) {
    world.loadChunk(pos.x >> 4, pos.z >> 4);
    WorldChunk *chunk = nullptr;
    assert(world.isLoaded(pos, chunk) && chunk != nullptr);
    PersistedChunkLight pcl;
    pcl.isLightOn = true;
    PersistedLightSection sec;
    sec.sectionY = pos.y >> 4;
    sec.blockLight.emplace().fill(blockPair);
    sec.skyLight.emplace().fill(skyPair);
    pcl.sections.push_back(std::move(sec));
    chunk->persistedLight = std::move(pcl);
    chunk->refreshPersistedLightIndex(world.minY() >> 4, world.sectionCount());
  };

  // 1. A-P1-6: Surfaced boat clips passenger fluid interaction box above hull top;
  // submerged boat returns std::nullopt (no clipping).
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 4.5},
                                       "minecraft:oak_boat",
                                       "minecraft:oak_boat");
    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.1875, 4.5},
                                                 "Sailor");
    world.addEntity(boat);
    world.addEntity(player);
    assert(player->startRiding(*boat, true));
    boat->tick(world);
    assert(boat->status() == AbstractBoat::Status::OnLand);
    const auto clipped = boat->getFluidInteractionBoxForPassenger(*player);
    assert(clipped.has_value());
    assert(std::abs(clipped->minY - boat->boundingBox().maxY) < 1e-6);
    assert(clipped->maxY > clipped->minY);

    // Tiny passenger whose maxY <= boatBox.maxY yields empty box (min==max==0).
    auto tiny = createMob(world, "minecraft:endermite");
    assert(tiny != nullptr);
    tiny->setPos({4.5, 64.0, 4.5});
    assert(tiny->boundingBox().maxY <= boat->boundingBox().maxY);
    const auto emptyBox = boat->getFluidInteractionBoxForPassenger(*tiny);
    assert(emptyBox.has_value());
    assert(emptyBox->minX == 0.0 && emptyBox->maxX == 0.0 &&
           emptyBox->minY == 0.0 && emptyBox->maxY == 0.0);

    // Submerge the boat in water -> status UnderWater -> returns std::nullopt.
    for (int x = 3; x <= 5; ++x)
      for (int z = 3; z <= 5; ++z)
        for (int y = 64; y <= 66; ++y)
          world.setBlock({x, y, z}, defaultState("water"), 3);
    boat->tick(world);
    assert(boat->status() == AbstractBoat::Status::UnderWater ||
           boat->status() == AbstractBoat::Status::UnderFlowingWater);
    assert(!boat->getFluidInteractionBoxForPassenger(*player).has_value());
  }

  // 2. A-P2-4: Projectile::dimensionChangingDelay() returns 2.
  {
    auto arrow = std::make_shared<Arrow>();
    auto snowball = std::make_shared<Snowball>();
    auto pearl = std::make_shared<ThrownEnderpearl>();
    auto wind = std::make_shared<WindCharge>();
    assert(static_cast<const Entity &>(*arrow).dimensionChangingDelay() == 2);
    assert(static_cast<const Entity &>(*snowball).dimensionChangingDelay() == 2);
    assert(static_cast<const Entity &>(*pearl).dimensionChangingDelay() == 2);
    assert(static_cast<const Entity &>(*wind).dimensionChangingDelay() == 2);
  }

  // 3. B-P1-27: MinecartSpawner respects explicit Pos & custom/standard spawn rules.
  {
    // 3a. Explicit Pos spawns at exact coordinates without randomizing.
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.setBlock({10, 63, 10}, Blocks::GRASS_BLOCK.defaultState(), 3);
    fillSectionLight(world, {10, 64, 10}, 0x00, 0xFF);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5},
                                                 "SpawnerP");
    world.addEntity(player);
    auto ms = std::make_shared<MinecartSpawnerEntity>(world, Vec3{4.5, 64.0, 4.5});
    nbt::Tag sd = nbt::Tag::makeCompound();
    nbt::Tag ent = nbt::Tag::makeCompound();
    ent.put("id", nbt::Tag::makeString("minecraft:pig"));
    nbt::Tag posList = nbt::Tag::makeList(6);
    posList.asList().push_back(nbt::Tag::makeDouble(10.25));
    posList.asList().push_back(nbt::Tag::makeDouble(64.0));
    posList.asList().push_back(nbt::Tag::makeDouble(10.75));
    ent.put("Pos", std::move(posList));
    sd.put("entity", std::move(ent));
    ms->spawnData = std::move(sd);
    ms->spawnDelay = 0;
    ms->spawnCount = 1;
    ms->spawnRange = 4;
    world.addEntity(ms);
    ms->tick(world);
    Entity *spawnedPig = nullptr;
    for (const auto &e : world.entities) {
      if (e && e->typeName() == "minecraft:pig") {
        spawnedPig = e.get();
        break;
      }
    }
    assert(spawnedPig != nullptr);
    assert(std::abs(spawnedPig->position.x - 10.25) < 1e-6);
    assert(std::abs(spawnedPig->position.y - 64.0) < 1e-6);
    assert(std::abs(spawnedPig->position.z - 10.75) < 1e-6);

    // 3b. custom_spawn_rules block_light_limit [0, 3] rejects blockLight=15,
    // and allows spawning when blockLight=0.
    World w2;
    w2.loadChunk(0, 0);
    buildFloor(w2, 63);
    fillSectionLight(w2, {6, 64, 6}, 0xFF, 0x00);
    auto p2 = std::make_shared<ServerPlayer>(w2, Vec3{4.5, 64.0, 4.5}, "P2");
    w2.addEntity(p2);
    auto ms2 = std::make_shared<MinecartSpawnerEntity>(w2, Vec3{6.5, 64.0, 6.5});
    nbt::Tag sd2 = nbt::Tag::makeCompound();
    nbt::Tag ent2 = nbt::Tag::makeCompound();
    ent2.put("id", nbt::Tag::makeString("minecraft:zombie"));
    nbt::Tag pos2 = nbt::Tag::makeList(6);
    pos2.asList().push_back(nbt::Tag::makeDouble(8.5));
    pos2.asList().push_back(nbt::Tag::makeDouble(64.0));
    pos2.asList().push_back(nbt::Tag::makeDouble(6.5));
    ent2.put("Pos", std::move(pos2));
    nbt::Tag csr = nbt::Tag::makeCompound();
    nbt::Tag bll = nbt::Tag::makeCompound();
    bll.put("min_inclusive", nbt::Tag::makeInt(0));
    bll.put("max_inclusive", nbt::Tag::makeInt(3));
    csr.put("block_light_limit", std::move(bll));
    sd2.put("entity", std::move(ent2));
    sd2.put("custom_spawn_rules", std::move(csr));
    ms2->spawnData = std::move(sd2);
    ms2->spawnDelay = 0;
    ms2->spawnCount = 1;
    w2.addEntity(ms2);
    ms2->tick(w2);
    auto hasZombie = [](const World &w) {
      for (const auto &e : w.entities)
        if (e && e->typeName() == "minecraft:zombie")
          return true;
      return false;
    };
    assert(!hasZombie(w2));

    fillSectionLight(w2, {6, 64, 6}, 0x00, 0x00);
    ms2->spawnDelay = 0;
    ms2->tick(w2);
    assert(hasZombie(w2));
  }

  {
    World world;
    world.loadChunk(0, 0);
    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 4.5},
                                       "minecraft:oak_boat", "minecraft:oak_boat");
    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.2, 4.5}, "Rider");
    world.addEntity(boat);
    world.addEntity(player);
    assert(player->startRiding(*boat, true));
    auto spawn = [&](double x, double y) {
      auto item = std::make_shared<ItemEntity>(
          world, Vec3{x, y, 4.5}, itemStack(Items::APPLE, 1), Vec3{});
      world.addEntity(item);
      return item;
    };
    const double edge = boat->boundingBox().maxX;
    auto inside = spawn(edge + 0.8, 64.1);
    auto outside = spawn(edge + 1.2, 64.1);
    auto below = spawn(edge, 63.6);
    player->touchNearbyEntities(world);
    assert(inside->isRemoved() && !outside->isRemoved() && !below->isRemoved());
  }
  {
    World world;
    world.loadChunk(0, 0);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64, 4.5}, "Angler");
    world.addEntity(player);
    player->setInventoryItem(0, itemStack(Items::FISHING_ROD, 1));
    auto rng = world.random.rawState();
    auto item = std::make_shared<ItemEntity>(
        world, Vec3{5.5, 65, 4.5}, itemStack(Items::APPLE, 1));
    assert(world.random.rawState() == rng);
    assert(item->deltaMovement.y == 0.2 && std::abs(item->deltaMovement.x) <= 0.1 &&
           std::abs(item->deltaMovement.z) <= 0.1);
    world.addEntity(item);
    auto shoot = [&](auto &projectile) {
      projectile->setOwner(player.get());
      projectile->setPos(4.5, 65.1, 4.5);
      projectile->setDeltaMovement(2.0, 0.0, 0.0);
      world.addEntity(projectile);
      projectile->tick(world);
    };
    auto arrow = std::make_shared<Arrow>();
    shoot(arrow);
    assert(!item->isRemoved() && item->health == 5 && arrow->position.x > 6.0);
    arrow->discard();
    auto hook = std::make_shared<FishingHook>();
    shoot(hook);
    assert(hook->hookedInEntityId == item->id);
  }

  // Inventory.add returns false after a survival partial insertion.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5},
                                                 "Partial");
    player->onItemPickup = [](const ItemStack &) { return 3; };
    world.addEntity(player);
    auto dropped = std::make_shared<ItemEntity>(
        world, Vec3{4.5, 64.0, 4.5}, itemStack(Items::REDSTONE, 10), Vec3{},
        RestoreFromStorageTag{});
    dropped->pickupDelay = 0;
    world.addEntity(dropped);

    int observedAmount = -1;
    world.observers().entityTakenObserver = [&](int, int, int amount) {
      observedAmount = amount;
    };
    dropped->playerTouch(world, *player);
    assert(observedAmount == -1);
    assert(!dropped->isRemoved());
    assert(dropped->item.count == 7);
  }

  // 5. B-P2-2: FallingBlockEntity anvil break callback emits levelEvent(1029).
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    std::vector<LevelEventBroadcast> events;
    world.observers().levelEventObserver =
        [&](const LevelEventBroadcast &ev) { events.push_back(ev); };

    // 5a. cancelDrop == true emits 1029 when not silent.
    auto anvil = std::make_shared<FallingBlockEntity>(
        world, Vec3{4.5, 64.5, 4.5}, defaultState("damaged_anvil"));
    anvil->cancelDrop = true;
    world.addEntity(anvil);
    for (int t = 0; t < 15 && !anvil->isRemoved(); ++t)
      world.tick();
    assert(anvil->isRemoved());
    bool got1029 = false;
    for (const auto &ev : events)
      if (ev.type == LevelEvents::SOUND_ANVIL_BROKEN)
        got1029 = true;
    assert(got1029);

    // 5b. Silent anvil does NOT emit 1029.
    events.clear();
    auto silentAnvil = std::make_shared<FallingBlockEntity>(
        world, Vec3{6.5, 64.5, 4.5}, defaultState("damaged_anvil"));
    silentAnvil->cancelDrop = true;
    silentAnvil->setSilent(true);
    world.addEntity(silentAnvil);
    for (int t = 0; t < 15 && !silentAnvil->isRemoved(); ++t)
      world.tick();
    assert(silentAnvil->isRemoved());
    for (const auto &ev : events)
      assert(ev.type != LevelEvents::SOUND_ANVIL_BROKEN);

    // 5c. Non-replaceable obstacle (torch) drops anvil and emits 1029.
    events.clear();
    world.setBlock({8, 64, 4}, defaultState("torch"), 3);
    auto blockedAnvil = std::make_shared<FallingBlockEntity>(
        world, Vec3{8.5, 64.5, 4.5}, defaultState("anvil"));
    blockedAnvil->dropItem = true;
    world.addEntity(blockedAnvil);
    for (int t = 0; t < 15 && !blockedAnvil->isRemoved(); ++t)
      world.tick();
    assert(blockedAnvil->isRemoved());
    bool gotBlocked1029 = false;
    for (const auto &ev : events)
      if (ev.type == LevelEvents::SOUND_ANVIL_BROKEN)
        gotBlocked1029 = true;
    assert(gotBlocked1029);
  }

  // 6. B-P2-3: AbstractArrow Punch vertical push gated on nonzero resistance-adjusted vector.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    const ItemStack punchBow =
        withItemEnchantment(itemStack(Items::BOW, 1), "minecraft:punch", 2);

    // Target with KnockbackResistance = 1.0 gets zero horizontal AND zero vertical (0.1) push.
    auto immune = createMob(world, "minecraft:zombie");
    assert(immune != nullptr);
    immune->setNoAi(true);
    immune->setPos({6.5, 64.0, 4.5});
    immune->attributes().setBaseValue(AttributeId::KnockbackResistance, 1.0);
    immune->setDeltaMovement(0.0, 0.0, 0.0);
    world.addEntity(immune);

    auto arrow1 = std::make_shared<Arrow>();
    arrow1->setFiredFromWeapon(punchBow);
    arrow1->setPos({5.0, 65.0, 4.5});
    arrow1->setDeltaMovement(2.5, 0.0, 0.0);
    world.addEntity(arrow1);
    world.tick();
    assert(arrow1->isRemoved());
    assert(std::abs(immune->deltaMovement.x) < 1e-6);
    assert(immune->deltaMovement.y <= 0.0);

    // Target with KnockbackResistance = 0.0 gets both horizontal and vertical push.
    auto normal = createMob(world, "minecraft:zombie");
    assert(normal != nullptr);
    normal->setNoAi(true);
    normal->setPos({6.5, 64.0, 8.5});
    normal->attributes().setBaseValue(AttributeId::KnockbackResistance, 0.0);
    normal->setDeltaMovement(0.0, 0.0, 0.0);
    world.addEntity(normal);

    auto arrow2 = std::make_shared<Arrow>();
    arrow2->setFiredFromWeapon(punchBow);
    arrow2->setPos({5.0, 65.0, 8.5});
    arrow2->setDeltaMovement(2.5, 0.0, 0.0);
    world.addEntity(arrow2);
    world.tick();
    assert(arrow2->isRemoved());
    assert(normal->deltaMovement.x > 0.5);
    assert(normal->deltaMovement.y > 0.05);
  }

  // 7. B-P2-5 & A-P1-7: Minecart & Boat attachment points and safe dismount.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.setBlock({4, 64, 4}, defaultState("rail"), 3);

    auto cart = std::make_shared<Minecart>(world, Vec3{4.5, 64.0625, 4.5});
    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5},
                                                 "Rider");
    auto villager = createMob(world, "minecraft:villager");
    auto trader = createMob(world, "minecraft:wandering_trader");
    assert(villager != nullptr && trader != nullptr);

    // Minecart attachment Y = 0.1875 for ordinary passengers, 0.0 for Villager/WanderingTrader.
    assert(std::abs(cart->getPassengerAttachmentPoint(*player, cart->dimensions(),
                                                      1.0f)
                        .y -
                    0.1875) < 1e-6);
    assert(std::abs(cart->getPassengerAttachmentPoint(*villager,
                                                      cart->dimensions(), 1.0f)
                        .y) < 1e-6);
    assert(std::abs(cart->getPassengerAttachmentPoint(*trader,
                                                      cart->dimensions(), 1.0f)
                        .y) < 1e-6);

    // Minecart safe dismount finds adjacent floor beside the cart.
    const Vec3 cartDismount = cart->getDismountLocationForPassenger(world, *player);
    assert(std::abs(cartDismount.y - 64.0) < 1e-6);
    assert(std::abs(cartDismount.x - cart->position.x) > 0.5 ||
           std::abs(cartDismount.z - cart->position.z) > 0.5);

    // Boat & ChestBoat attachment points.
    auto oakBoat = std::make_shared<Boat>(world, Vec3{10.5, 64.0, 10.5});
    auto chestBoat = std::make_shared<ChestBoat>(world, Vec3{12.5, 64.0, 10.5});
    const Vec3 boatAttach =
        oakBoat->getPassengerAttachmentPoint(*player, oakBoat->dimensions(), 1.0f);
    const Vec3 chestAttach = chestBoat->getPassengerAttachmentPoint(
        *player, chestBoat->dimensions(), 1.0f);
    assert(std::abs(boatAttach.y - 0.1875) < 1e-6);
    assert(std::abs(boatAttach.z) < 1e-6);
    assert(std::abs(chestAttach.y - 0.1875) < 1e-6);
    assert(std::abs(chestAttach.z - 0.15) < 1e-6);

    // Boat safe dismount onto adjacent shore when facing dry land (+Z, yaw=0).
    for (int x = 9; x <= 11; ++x)
      for (int z = 9; z <= 11; ++z)
        world.setBlock({x, 63, z}, defaultState("water"), 3);
    world.setBlock({10, 63, 12}, defaultState("stone"), 3);
    world.setBlock({10, 64, 12}, airState(), 3);
    world.setBlock({10, 65, 12}, airState(), 3);
    oakBoat->setPos({10.5, 63.8, 10.9});
    player->yaw = 0.0f; // faces +Z toward shore block (10, 63, 12)
    const Vec3 boatDismount =
        oakBoat->getDismountLocationForPassenger(world, *player);
    assert(boatDismount.z > 12.0);
    assert(std::abs(boatDismount.y - 64.0) < 1e-6);
  }
}

void testBatch1Worker4TrackBReauditParity() {
  // 1. N-P0-1: Saturating splash & cloud duration scaling avoids int overflow UB.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto target = createMob(world, "minecraft:zombie");
    assert(target != nullptr);
    target->setNoAi(true);
    target->setPos({4.5, 64.0, 4.5});
    world.addEntity(target);

    ItemComponentData splashComp;
    splashComp.getOrEmplace<ComponentId::PotionContents>().customEffects.push_back(
MobEffectInstance{MobEffectId::Speed, 1200, 0});
splashComp.setExtra("minecraft:potion_duration_scale",
nbt::Tag::makeFloat(2000000.0f));
    ItemStack splashStack = withItemComponents(
        itemStack(Items::SPLASH_POTION, 1), std::move(splashComp));
    auto splash = std::make_shared<ThrownPotion>(std::move(splashStack));
    splash->setPos({4.5, 64.3, 4.5});
    splash->setDeltaMovement(0.0, -1.0, 0.0);
    world.addEntity(splash);
    world.tick();
    assert(splash->isRemoved());
    const MobEffectInstance *spd = target->getEffect(MobEffectId::Speed);
    assert(spd != nullptr);
    assert(spd->duration >= std::numeric_limits<int>::max() - 1);

    auto cloudTarget = createMob(world, "minecraft:zombie");
    assert(cloudTarget != nullptr);
    cloudTarget->setNoAi(true);
    cloudTarget->setPos({10.5, 64.0, 4.5});
    world.addEntity(cloudTarget);
    auto cloud = std::make_shared<AreaEffectCloud>(Vec3{10.5, 64.0, 4.5});
    cloud->setWaitTime(0);
    cloud->setDuration(100);
    cloud->setPotionDurationScale(2000000.0f);
    cloud->addEffect(MobEffectInstance{MobEffectId::Speed, 1200, 0});
    world.addEntity(cloud);
    for (int t = 0; t < 6; ++t)
      world.tick();
    const MobEffectInstance *cloudSpd =
        cloudTarget->getEffect(MobEffectId::Speed);
    assert(cloudSpd != nullptr);
    assert(cloudSpd->duration >= std::numeric_limits<int>::max() - 5);
  }

  // 2. N-P0-2: FallingBlock TileEntityData.id must NOT replace placed BlockEntity type.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    auto fb = std::make_shared<FallingBlockEntity>(world, Vec3{4.5, 64.5, 4.5},
                                                   defaultState("chest"));
    ItemStack sword = itemStack(Items::IRON_SWORD, 1);
    nbt::Tag entry = encodeItemStackNbt(sword);
    entry.put("Slot", nbt::Tag::makeByte(2));
    nbt::Tag itemsList = nbt::Tag::makeList(10);
    itemsList.asList().push_back(std::move(entry));
    nbt::Tag tile = nbt::Tag::makeCompound();
    tile.put("id", nbt::Tag::makeString("minecraft:barrel"));
    tile.put("x", nbt::Tag::makeInt(999));
    tile.put("y", nbt::Tag::makeInt(999));
    tile.put("z", nbt::Tag::makeInt(999));
    tile.put("Items", std::move(itemsList));
    fb->blockData = std::move(tile);
    world.addEntity(fb);
    for (int t = 0; t < 15 && !fb->isRemoved(); ++t)
      world.tick();
    assert(fb->isRemoved());
    assert(world.getBlock({4, 64, 4}).is(Blocks::CHEST));
    auto be = world.getBlockEntity({4, 64, 4});
    assert(be != nullptr && be->type == BlockEntityType::Chest);
    assert(be->pos == (Pos{4, 64, 4}));
    auto container = world.containerEntity({4, 64, 4});
    assert(container != nullptr &&
           container->getItem(2).is(Items::IRON_SWORD));
  }

  // 3. B-P1-8: ExperienceOrb follow cache, half-eye aim, mod-40 pre-move merge,
  // saved-Y bounce, and lethal OnFire damage.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    // 3a. Modulo-40 pre-move merge on tickCount % 20 == 1.
    auto orbA = std::make_shared<ExperienceOrb>(world, Vec3{2.5, 64.0, 2.5}, 7);
    auto orbNonMatch =
        std::make_shared<ExperienceOrb>(world, Vec3{2.5, 64.0, 2.5}, 7);
    auto orbMatch =
        std::make_shared<ExperienceOrb>(world, Vec3{2.5, 64.0, 2.5}, 7);
    orbA->deltaMovement = {};
    orbNonMatch->deltaMovement = {};
    orbMatch->deltaMovement = {};
    world.addEntityWithId(orbA, 300);
    world.addEntityWithId(orbNonMatch, 301);
    world.addEntityWithId(orbMatch, 340);
    world.tick(); // tickCount becomes 1 -> 1 % 20 == 1
    assert(!orbNonMatch->isRemoved());
    assert(orbA->isRemoved() || orbMatch->isRemoved());
    assert((orbA->isRemoved() ? orbMatch->count : orbA->count) == 2);
    assert(orbNonMatch->hurt(world, DamageKind::OnFire, 5.0f));
    assert(orbNonMatch->isRemoved());
    orbA->discard();
    orbNonMatch->discard();
    orbMatch->discard();

    // 3b. Half-eye aim & cached follow player (does not switch to closer player
    // while cached player remains within 8 blocks).
    auto playerA =
        std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 4.5}, "PlayerA");
    world.addEntity(playerA);
    const double halfEyeY = playerA->position.y + playerA->eyeHeight() / 2.0;
    auto aimOrb = std::make_shared<ExperienceOrb>(
        world, Vec3{4.5, halfEyeY, 4.5}, 5);
    aimOrb->setNoGravity(true);
    aimOrb->deltaMovement = {};
    world.addEntity(aimOrb);
    aimOrb->tick(world);
    assert(aimOrb->deltaMovement.x > 0.0);
    assert(std::abs(aimOrb->deltaMovement.y) < 1e-6);

    // Add closer PlayerB in the -X direction; orb keeps following cached PlayerA.
    auto playerB =
        std::make_shared<ServerPlayer>(world, Vec3{3.0, 64.0, 4.5}, "PlayerB");
    world.addEntity(playerB);
    aimOrb->deltaMovement = {};
    aimOrb->tick(world);
    assert(aimOrb->deltaMovement.x > 0.0);

    // Move PlayerA outside 8-block radius -> orb switches to PlayerB (-X).
    const Vec3 oldPlayerAPos = playerA->position;
    playerA->setPos({25.0, 64.0, 4.5});
    world.synchronizeEntityAfterMove(*playerA, oldPlayerAPos);
    aimOrb->deltaMovement = {};
    aimOrb->tick(world);
    assert(aimOrb->deltaMovement.x < 0.0);

    // 3c. Saved-Y bounce: falling orb bounces with -oldYd * 0.4 on landing.
    auto bounceOrb =
        std::make_shared<ExperienceOrb>(world, Vec3{12.5, 64.1, 12.5}, 5);
    bounceOrb->deltaMovement = {0.0, -0.5, 0.0};
    world.addEntity(bounceOrb);
    bounceOrb->tick(world);
    // Gravity (-0.03) applied before move -> oldYd = -0.53 -> bounce = +0.212.
    assert(bounceOrb->verticalCollisionBelow);
    assert(std::abs(bounceOrb->deltaMovement.y - (0.53 * 0.4)) < 1e-5);
  }

  // 4. B-P1-33: Mob::doHurtTarget weapon attack bonus, full knockback + 0.6x
  // attacker slowdown, and Mace smash effects.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    auto attacker = createMob(world, "minecraft:zombie");
    auto victim = createMob(world, "minecraft:zombie");
    assert(attacker != nullptr && victim != nullptr);
    attacker->setNoAi(true);
    victim->setNoAi(true);
    attacker->setPos({4.5, 64.0, 4.5});
    victim->setPos({4.5, 64.0, 6.0});
    attacker->yaw = 0.0f; // facing +Z
    attacker->deltaMovement = {1.0, 0.0, 1.0};
    victim->deltaMovement = {};
    victim->onGround = true;
    ItemStack kbSword = withItemEnchantment(itemStack(Items::IRON_SWORD, 1),
                                            "minecraft:knockback", 1);
    attacker->setItemSlot(EquipmentSlot::MainHand, std::move(kbSword));
    world.addEntity(attacker);
    world.addEntity(victim);

    const float hpBefore = victim->health();
    assert(attacker->doHurtTarget(world, *victim));
    // Zombie base attack (3) + iron_sword bonus (6) = 9, minus zombie 2 armor
    // (~0.92x -> ~8.28 damage, strictly > 5 compared to old bare-hand 3 dmg).
    assert((hpBefore - victim->health()) > 6.0f);
    // Attacker horizontal speed scaled by 0.6 on extra knockback.
    assert(std::abs(attacker->deltaMovement.x - 0.6) < 1e-6);
    assert(std::abs(attacker->deltaMovement.z - 0.6) < 1e-6);
    // Full knockback (1.0, not 0.5) pushes victim strongly along +Z.
    assert(victim->deltaMovement.z > 0.9);

    // Mace smash from Mob::doHurtTarget triggers MaceSmash bonus & AoE wave.
    int smashEvents = 0;
    world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      if (ev.type == LevelEvents::PARTICLES_SMASH_ATTACK)
        ++smashEvents;
    };
    auto maceMob = createMob(world, "minecraft:zombie");
    auto maceVictim = createMob(world, "minecraft:iron_golem");
    auto bystander = createMob(world, "minecraft:zombie");
    assert(maceMob != nullptr && maceVictim != nullptr && bystander != nullptr);
    maceMob->setNoAi(true);
    maceVictim->setNoAi(true);
    bystander->setNoAi(true);
    maceMob->setPos({10.5, 66.0, 10.5});
    maceVictim->setPos({10.5, 64.0, 10.5});
    bystander->setPos({12.0, 64.0, 10.5});
    maceVictim->onGround = true;
    maceMob->fallDistance = 4.0;
    maceMob->deltaMovement = {0.0, -0.5, 0.0};
    maceMob->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::MACE, 1));
    world.addEntity(maceMob);
    world.addEntity(maceVictim);
    world.addEntity(bystander);
    const float golemHp0 = maceVictim->health();
    assert(maceMob->doHurtTarget(world, *maceVictim));
    // Base (3) + Mace (5) + 4-block fall smash (14) = 22 damage.
    assert((golemHp0 - maceVictim->health()) >= 20.0f);
    assert(maceMob->deltaMovement.y >= 0.01);
    assert(smashEvents >= 1);
    assert(bystander->deltaMovement.x > 0.1 && bystander->deltaMovement.y > 0.5);
  }

  // 5. B-P1-31 & B-P1-32: Mob negative pickupDelay, 5-tick boat Jump flag
  // disable/re-enable, and NoAI player-controlled mount travel.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    // 5a. Negative pickupDelay (-1) is picked up by Mob::aiStep.
    auto looter = createMob(world, "minecraft:zombie");
    assert(looter != nullptr);
    looter->setNoAi(true);
    looter->setCanPickUpLoot(true);
    looter->setPos({2.5, 64.0, 2.5});
    world.addEntity(looter);
    auto negItem = std::make_shared<ItemEntity>(
        world, Vec3{2.5, 64.0, 2.5}, itemStack(Items::IRON_SWORD, 1), Vec3{},
        RestoreFromStorageTag{});
    negItem->pickupDelay = -1;
    world.addEntity(negItem);
    world.tick();
    assert(negItem->isRemoved());
    assert(looter->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_SWORD));

    // 5b. 5-tick control flags: mob riding a Boat disables Goal::Flag::Jump.
    auto boat = std::make_shared<Boat>(world, Vec3{6.5, 64.0, 6.5});
    auto passengerMob = createMob(world, "minecraft:zombie");
    assert(passengerMob != nullptr);
    passengerMob->setNoAi(true);
    passengerMob->setPos({6.5, 64.0, 6.5});
    world.addEntity(boat);
    world.addEntity(passengerMob);
    assert(passengerMob->startRiding(*boat, true));
    for (int t = 0; t < 5; ++t)
      world.tick();
    assert((passengerMob->goalSelector().disabledFlags() &
            static_cast<Goal::GoalFlags>(Goal::Flag::Jump)) != 0);
    assert((passengerMob->goalSelector().disabledFlags() &
            static_cast<Goal::GoalFlags>(Goal::Flag::Move)) == 0);
    passengerMob->stopRiding();
    for (int t = 0; t < 5; ++t)
      world.tick();
    assert((passengerMob->goalSelector().disabledFlags() &
            static_cast<Goal::GoalFlags>(Goal::Flag::Jump)) == 0);

    // 5c. NoAI saddled horse controlled by a player passenger still executes travel.
    auto horse = std::make_shared<Horse>();
    horse->setTamed(true);
    horse->setItemSlot(EquipmentSlot::Saddle, itemStack(Items::SADDLE, 1));
    horse->setNoAi(true);
    horse->setPos({10.5, 64.0, 10.5});
    horse->onGround = true;
    horse->yaw = 0.0f; // +Z forward
    horse->setSpeed(0.25f);
    auto rider =
        std::make_shared<ServerPlayer>(world, Vec3{10.5, 64.0, 10.5}, "Jockey");
    world.addEntity(horse);
    world.addEntity(rider);
    assert(rider->startRiding(*horse, true));
    assert(horse->getControllingPassenger().get() == rider.get());
    rider->zza = 1.0f;
    const double startZ = horse->position.z;
    world.tick();
    assert(horse->position.z > startZ + 0.01);
  }

  // 6. B-P1-4: ItemEntity explicit damage type resistance & wind-burst ignoreExplosion.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    ItemComponentData cactusResComp;
    nbt::Tag dr = nbt::Tag::makeCompound();
    dr.put("types", nbt::Tag::makeString("minecraft:cactus"));
    cactusResComp.setExtra("minecraft:damage_resistant", std::move(dr));
    ItemStack cactusResStack = withItemComponents(
        itemStack(Items::PAPER, 1), std::move(cactusResComp));
    auto itemEnt = std::make_shared<ItemEntity>(
        world, Vec3{4.5, 64.0, 4.5}, std::move(cactusResStack), Vec3{},
        RestoreFromStorageTag{});
    world.addEntity(itemEnt);
    assert(!itemEnt->hurt(world, DamageKind::Cactus, 10.0f));
    assert(!itemEnt->isRemoved());
    assert(itemEnt->hurt(world, DamageKind::Lava, 10.0f));
    assert(itemEnt->isRemoved());

    ItemComponentData fireResComp;
    nbt::Tag drFire = nbt::Tag::makeCompound();
    drFire.put("types", nbt::Tag::makeString("#minecraft:is_fire"));
    fireResComp.setExtra("minecraft:damage_resistant",
std::move(drFire));
    auto fireItem = std::make_shared<ItemEntity>(
        world, Vec3{5.5, 64.0, 4.5},
        withItemComponents(itemStack(Items::PAPER, 1), std::move(fireResComp)),
        Vec3{}, RestoreFromStorageTag{});
    world.addEntity(fireItem);
    assert(!fireItem->hurt(world, DamageKind::OnFire, 10.0f));
    assert(!fireItem->isRemoved());

    auto wc = std::make_shared<WindCharge>();
    assert(fireItem->ignoreExplosion(world, ExplosionInteraction::Trigger,
                                     nullptr));
    assert(fireItem->ignoreExplosion(world, ExplosionInteraction::None,
                                     wc.get()));
    // Live wind-burst trigger explosion does not push ItemEntity.
    fireItem->deltaMovement = {};
    world.explodeTriggerBlock(wc.get(), Vec3{5.0, 64.0, 4.5}, 2.0f, 1.22f);
    assert(fireItem->deltaMovement.lengthSqr() < 1e-12);
    world.rules.mobGriefing = false;
    assert(fireItem->ignoreExplosion(world, ExplosionInteraction::Mob, nullptr));
    assert(!fireItem->ignoreExplosion(world, ExplosionInteraction::Tnt, nullptr));
  }

  // 7. B-P1-7 & N-P2-1: FallingBlockEntity clipBlockAndSourceFluid, anvil 1031,
  // dripstone 1045, and brushable 2001 + BlockDestroy + drop suppression.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    std::vector<LevelEventBroadcast> levelEvents;
    int blockDestroyGameEvents = 0;
    world.observers().levelEventObserver =
        [&](const LevelEventBroadcast &ev) { levelEvents.push_back(ev); };
    world.observers().gameEventObserver =
        [&](GameEventId id, Vec3, const GameEventContext &) {
          if (id == GameEventId::BlockDestroy)
            ++blockDestroyGameEvents;
        };

    // 7a. Fast concrete powder sweep passing dry stone at y=67 BEFORE water
    // source at y=65: combined collider/source-fluid clip hits stone first so
    // it must NOT solidify into the water source behind the solid wall.
    world.setBlock({2, 65, 2}, defaultState("water"), 3);
    world.setBlock({2, 67, 2}, defaultState("stone"), 3);
    auto powder = std::make_shared<FallingBlockEntity>(
        world, Vec3{2.5, 69.5, 2.5}, defaultState("red_concrete_powder"));
    powder->noPhysics = true;
    powder->deltaMovement = {0.0, -5.0, 0.0};
    world.addEntity(powder);
    world.tick();
    assert(!powder->isRemoved());
    assert(world.getBlock({2, 65, 2}).is(Blocks::WATER));
    powder->discard();

    // 7b. Normal non-silent anvil landing emits 1031; silent anvil does not.
    levelEvents.clear();
    auto anvil = std::make_shared<FallingBlockEntity>(
        world, Vec3{4.5, 64.5, 4.5}, defaultState("anvil"));
    world.addEntity(anvil);
    for (int t = 0; t < 15 && !anvil->isRemoved(); ++t)
      world.tick();
    assert(anvil->isRemoved());
    assert(world.getBlock({4, 64, 4}).is(Blocks::ANVIL));
    bool got1031 = false;
    for (const auto &ev : levelEvents)
      if (ev.type == LevelEvents::SOUND_ANVIL_LAND)
        got1031 = true;
    assert(got1031);

    levelEvents.clear();
    auto silentAnvil = std::make_shared<FallingBlockEntity>(
        world, Vec3{5.5, 64.5, 4.5}, defaultState("anvil"));
    silentAnvil->setSilent(true);
    world.addEntity(silentAnvil);
    for (int t = 0; t < 15 && !silentAnvil->isRemoved(); ++t)
      world.tick();
    for (const auto &ev : levelEvents)
      assert(ev.type != LevelEvents::SOUND_ANVIL_LAND);

    // 7c. Pointed dripstone breaking emits 1045.
    levelEvents.clear();
    world.setBlock({7, 64, 4}, defaultState("torch"), 3);
    auto drip = std::make_shared<FallingBlockEntity>(
        world, Vec3{7.5, 64.5, 4.5}, defaultState("pointed_dripstone"));
    drip->dropItem = true;
    world.addEntity(drip);
    for (int t = 0; t < 15 && !drip->isRemoved(); ++t)
      world.tick();
    assert(drip->isRemoved());
    bool got1045 = false;
    for (const auto &ev : levelEvents)
      if (ev.type == LevelEvents::SOUND_POINTED_DRIPSTONE_LAND)
        got1045 = true;
    assert(got1045);

    // 7d. Brushable block (suspicious_sand) disables drop, breaks on landing,
    // emits 2001 + GameEvent::BlockDestroy, and drops no item.
    levelEvents.clear();
    blockDestroyGameEvents = 0;
    world.setBlock({9, 66, 4}, Blocks::SUSPICIOUS_SAND.defaultState(), 3);
    auto *brushFb = FallingBlockEntity::fall(
        world, {9, 66, 4}, Blocks::SUSPICIOUS_SAND.defaultState());
    assert(brushFb != nullptr && brushFb->cancelDrop);
    std::shared_ptr<Entity> brushKeepAlive = brushFb->shared_from_this();
    const std::size_t itemsBefore = [&]() {
      std::size_t n = 0;
      for (const auto &e : world.entities)
        if (e && !e->isRemoved() && e->isItemEntity())
          ++n;
      return n;
    }();
    for (int t = 0; t < 20 && !brushKeepAlive->isRemoved(); ++t)
      world.tick();
    assert(brushKeepAlive->isRemoved());
    assert(world.getBlock({9, 64, 4}).isAir());
    bool got2001 = false;
    for (const auto &ev : levelEvents)
      if (ev.type == LevelEvents::PARTICLES_DESTROY_BLOCK)
        got2001 = true;
    assert(got2001);
    assert(blockDestroyGameEvents >= 1);
    std::size_t itemsAfter = 0;
    for (const auto &e : world.entities)
      if (e && !e->isRemoved() && e->isItemEntity())
        ++itemsAfter;
    assert(itemsAfter == itemsBefore);
  }

  // 8. N-P1-6: PrimedTnt with usedPortal=true protects NETHER_PORTAL with 0 resistance.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    // Frame the Z-axis nether portal with obsidian so neighbor shape updates
    // from nearby destroyed blocks do not collapse the portal.
    world.rawSetBlock({5, 63, 5}, Blocks::OBSIDIAN.defaultState());
    world.rawSetBlock({5, 65, 5}, Blocks::OBSIDIAN.defaultState());
    world.rawSetBlock({5, 64, 4}, Blocks::OBSIDIAN.defaultState());
    world.rawSetBlock({5, 64, 6}, Blocks::OBSIDIAN.defaultState());
    world.rawSetBlock({5, 64, 5},
                      Blocks::NETHER_PORTAL.defaultState().with("axis", "z"));
    world.rawSetBlock({6, 64, 5}, Blocks::DIRT.defaultState());
    auto portalTnt =
        std::make_shared<PrimedTnt>(world, Vec3{4.5, 64.0, 5.5}, Vec3{});
    portalTnt->fuse = 1;
    portalTnt->usedPortal = true;
    world.addEntity(portalTnt);
    world.tick();
    assert(portalTnt->isRemoved());
    assert(world.getBlock({5, 64, 5}).is(Blocks::NETHER_PORTAL));
    assert(world.getBlock({6, 64, 5}).isAir());

    // Without usedPortal, NETHER_PORTAL is destroyed normally.
    auto normalTnt =
        std::make_shared<PrimedTnt>(world, Vec3{4.5, 64.0, 5.5}, Vec3{});
    normalTnt->fuse = 1;
    normalTnt->usedPortal = false;
    world.addEntity(normalTnt);
    world.tick();
    assert(world.getBlock({5, 64, 5}).isAir());
  }

  // 9. B-P1-19, B-P2-4, N-P1-9, N-P2-2: ThrownPotion & potion.cpp fixes.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    // 9a. B-P1-19: Radial horizontal knockback direction away from impact.
    auto waterPot = std::make_shared<ThrownPotion>(
        makePotionStack("minecraft:splash_potion", "water", 1));
    waterPot->setPos({4.0, 64.0, 4.0});
    auto blaze = createMob(world, "minecraft:blaze");
    assert(blaze != nullptr);
    blaze->setPos({6.0, 64.0, 7.0});
    const auto kbDir = waterPot->calculateHorizontalHurtKnockbackDirection(
        *blaze, DamageSource::fromKind(DamageKind::Magic, nullptr, waterPot.get()));
    assert(kbDir.has_value());
    assert(std::abs(kbDir->first - 2.0) < 1e-6);
    assert(std::abs(kbDir->second - 3.0) < 1e-6);

    // 9b. N-P2-2: 2007 vs 2002 uses base potion's instant flag, not custom effects.
    std::vector<int> splashEventTypes;
    world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      if (ev.type == LevelEvents::PARTICLES_SPELL_POTION_SPLASH ||
          ev.type == LevelEvents::PARTICLES_INSTANT_POTION_SPLASH) {
        splashEventTypes.push_back(ev.type);
      }
    };
    ItemComponentData customInstantComp;
    auto &cipc = customInstantComp.getOrEmplace<ComponentId::PotionContents>();
cipc.potionId = "minecraft:swiftness";
cipc.customEffects.push_back(
        MobEffectInstance{MobEffectId::InstantDamage, 1, 0});
    auto customInstantPot = std::make_shared<ThrownPotion>(withItemComponents(
        itemStack(Items::SPLASH_POTION, 1), std::move(customInstantComp)));
    customInstantPot->setPos({4.5, 64.3, 4.5});
    customInstantPot->setDeltaMovement(0.0, -1.0, 0.0);
    world.addEntity(customInstantPot);
    world.tick();
    assert(!splashEventTypes.empty());
    assert(splashEventTypes.back() ==
           LevelEvents::PARTICLES_SPELL_POTION_SPLASH);

    auto baseInstantPot = std::make_shared<ThrownPotion>(
        makePotionStack("minecraft:splash_potion", "healing", 1));
    baseInstantPot->setPos({6.5, 64.3, 4.5});
    baseInstantPot->setDeltaMovement(0.0, -1.0, 0.0);
    world.addEntity(baseInstantPot);
    world.tick();
    assert(splashEventTypes.back() ==
           LevelEvents::PARTICLES_INSTANT_POTION_SPLASH);

    // 9c. B-P2-4: Removed minecraft:potion_duration_scale leaves cloud at 1.0f.
    ItemStack removedScaleLingering = withRemovedItemComponent(
        makePotionStack("minecraft:lingering_potion", "swiftness", 1),
        "minecraft:potion_duration_scale");
    auto ling = std::make_shared<ThrownLingeringPotion>(
        std::move(removedScaleLingering));
    ling->setPos({10.5, 64.3, 10.5});
    ling->setDeltaMovement(0.0, -1.0, 0.0);
    world.addEntity(ling);
    world.tick();
    assert(ling->isRemoved());
    AreaEffectCloud *spawnedCloud = nullptr;
    for (const auto &e : world.entities) {
      if (auto *c = dynamic_cast<AreaEffectCloud *>(e.get())) {
        spawnedCloud = c;
      }
    }
    assert(spawnedCloud != nullptr);
    assert(std::abs(spawnedCloud->potionDurationScale() - 1.0f) < 1e-6f);

    // 9d. N-P1-9: Zero instant damage (amplifier 31) wakes sleeping target.
    world.setBlock({12, 64, 12},
                   defaultState("red_bed").with("part", "head"), 3);
    auto sleeper = createMob(world, "minecraft:villager");
    assert(sleeper != nullptr);
    sleeper->setNoAi(true);
    world.addEntity(sleeper);
    sleeper->startSleeping(world, {12, 64, 12});
    assert(sleeper->isSleeping());
    const float sleeperHp = sleeper->health();
    const std::array<MobEffectInstance, 1> zeroHarm{
        MobEffectInstance{MobEffectId::InstantDamage, 1, 31}};
    applyPotionEffects(world, *sleeper, zeroHarm, nullptr, nullptr, 1.0);
    assert(!sleeper->isSleeping());
    assert(std::abs(sleeper->health() - sleeperHp) < 1e-6f);
  }
}

void testBatch2Worker1ProjectileReauditParity() {
  // 1. A-P1-14: Projectile returns (deltaMovement.x, deltaMovement.z) even
  // when (0, 0) on vertical shots; FireworkRocketEntity returns radial vector
  // (victim - rocket).
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    auto victim = createMob(world, "minecraft:villager");
    assert(victim != nullptr);
    victim->setNoAi(true);
    victim->setPos({4.5, 64.0, 4.5});
    victim->onGround = true;
    world.addEntity(victim);

    // Vertical arrow returns (0, 0) rather than nullopt.
    auto vertArrow = std::make_shared<Arrow>();
    vertArrow->setPos({4.5, 68.0, 4.5});
    vertArrow->setDeltaMovement(0.0, -2.0, 0.0);
    const DamageSource arrowSrc =
        DamageSource::fromKind(DamageKind::Projectile, nullptr, vertArrow.get());
    const auto vertKb =
        vertArrow->calculateHorizontalHurtKnockbackDirection(*victim, arrowSrc);
    assert(vertKb.has_value());
    assert(std::abs(vertKb->first) < 1e-9 && std::abs(vertKb->second) < 1e-9);

    // Horizontal arrow flying +X pushes victim +X even when arrow sits at +X of victim.
    auto horizArrow = std::make_shared<Arrow>();
    horizArrow->setPos({5.5, 65.0, 4.5});
    horizArrow->setDeltaMovement(2.0, 0.0, 0.0);
    victim->deltaMovement = {};
    const DamageSource hSrc = DamageSource::fromKind(
        DamageKind::Projectile, nullptr, horizArrow.get());
    assert(victim->hurtServer(world, hSrc, 1.0f));
    assert(victim->deltaMovement.x > 0.1);

    // FireworkRocketEntity flying +X but exploding at +X of victim pushes victim -X (radial).
    ItemComponentData fwComp;
    auto &fwData = fwComp.getOrEmplace<ComponentId::Fireworks>();
    fwData.flightDuration = 1;
    fwData.explosions.emplace_back();
    ItemStack fwStack =
        withItemComponents(itemStack(Items::FIREWORK_ROCKET, 1), std::move(fwComp));
    auto fw = std::make_shared<FireworkRocketEntity>(
        world, Vec3{6.5, 64.5, 4.5}, std::move(fwStack));
    fw->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(fw);
    const auto fwKb =
        fw->calculateHorizontalHurtKnockbackDirection(*victim, hSrc);
    assert(fwKb.has_value());
    assert(fwKb->first < -1.5 && std::abs(fwKb->second) < 1e-6);
    victim->invulnerableTime = 0;
    victim->hurtTime = 0;
    victim->deltaMovement = {};
    fw->explode(world);
    assert(victim->deltaMovement.x < -0.1);
  }

  // 2. B-P1-10: AbstractArrow processes portal at segment boundary BEFORE hit
  // dispatch, preventing hits on targets/blocks behind the portal and keeping
  // portalCooldown == 2 on the transfer tick.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.setBlock({3, 65, 2}, Blocks::NETHER_PORTAL.defaultState(), 3);
    world.setBlock({6, 65, 2}, defaultState("stone"), 3);

    auto behindMob = createMob(world, "minecraft:villager");
    assert(behindMob != nullptr);
    behindMob->setNoAi(true);
    behindMob->setPos({4.5, 64.0, 2.5});
    world.addEntity(behindMob);
    const float hpBefore = behindMob->health();

    auto arrow = std::make_shared<Arrow>();
    arrow->setNoGravity(true);
    arrow->setPos({1.5, 65.5, 2.5});
    arrow->setDeltaMovement(5.0, 0.0, 0.0);
    world.addEntity(arrow);

    world.tick();
    auto pending = world.takePendingPortalTransfers();
    assert(pending.size() == 1 && pending[0].entity.get() == arrow.get());
    assert(arrow->portalCooldown == 2);
    assert(!arrow->isInGround());
    assert(std::abs(behindMob->health() - hpBefore) < 1e-6f);
  }

  // 3. B-P1-12: AbstractArrow piercing collects & sorts hits by distanceToSqr
  // to entity.position, and continues past rejected targets to subsequent
  // entities and the wall behind.
  {
    struct OrderProbe final : LivingEntity {
      OrderProbe(std::vector<int> *log, int tagVal, bool rejectHit)
          : LivingEntity("minecraft:villager"), hitLog(log), tag(tagVal),
            reject(rejectHit) {}
      bool hurtServer(World &, const DamageSource &, float) override {
        hitLog->push_back(tag);
        return !reject;
      }
      std::vector<int> *hitLog = nullptr;
      int tag = 0;
      bool reject = false;
    };

    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.setBlock({7, 65, 2}, defaultState("stone"), 3);

    std::vector<int> hitOrder;
    // Add FAR target first to prove sorting does not rely on world entity order.
    auto farTarget = std::make_shared<OrderProbe>(&hitOrder, 2, false);
    auto nearRejected = std::make_shared<OrderProbe>(&hitOrder, 1, true);
    farTarget->setPos({5.0, 64.5, 2.5});
    nearRejected->setPos({2.5, 64.5, 2.5});
    world.addEntity(farTarget);
    world.addEntity(nearRejected);

    auto arrow = std::make_shared<Arrow>();
    arrow->setPierceLevel(1);
    arrow->setNoGravity(true);
    arrow->setPos({1.0, 65.5, 2.5});
    arrow->setDeltaMovement(7.0, 0.0, 0.0);
    world.addEntity(arrow);
    world.tick();

    assert(hitOrder.size() == 2);
    assert(hitOrder[0] == 1 && hitOrder[1] == 2);
    assert(!arrow->isRemoved());
    assert(arrow->isInGround());
  }

  // 4. B-P1-14: ThrownTrident derives Loyalty & Channeling from pickupItemStack_
  // (including after NBT load with only "item" and no "weapon" tag).
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.setWeatherParameters(0, 6000, true, true);
    world.prepareWeather();

    auto owner =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 2.5}, "Neptune");
    owner->creative = false;
    world.addEntity(owner);

    ItemStack enchTrident = withItemEnchantment(
        withItemEnchantment(itemStack(Items::TRIDENT, 1), "minecraft:loyalty", 3),
        "minecraft:channeling", 1);
    ThrownTrident srcTrident;
    srcTrident.setOwner(owner.get());
    srcTrident.setPickupItemStack(enchTrident);
    assert(!srcTrident.firedFromWeapon().has_value());
    nbt::Tag saved = nbt::Tag::makeCompound();
    srcTrident.addAdditionalSaveData(saved);
    assert(saved.get("item") != nullptr);
    assert(saved.get("weapon") == nullptr);

    auto loaded = std::make_shared<ThrownTrident>();
    loaded->readAdditionalSaveData(saved);
    assert(loaded->loyalty == 3);
    assert(loaded->foil);
    assert(loaded->entityData().get<std::int8_t>(ThrownTrident::kDataLoyaltyId) ==
           3);
    assert(!loaded->firedFromWeapon().has_value());

    // Entity hit triggers Channeling lightning & Loyalty return from pickupItemStack_.
    auto target = createMob(world, "minecraft:cow");
    assert(target != nullptr);
    target->setNoAi(true);
    target->setPos({5.5, 64.0, 2.5});
    world.addEntity(target);

    loaded->setPos({4.0, 65.0, 2.5});
    loaded->setDeltaMovement(2.5, 0.0, 0.0);
    world.addEntity(loaded);
    world.tick();

    int bolts = 0;
    for (const auto &e : world.entities) {
      if (dynamic_cast<LightningBolt *>(e.get()))
        ++bolts;
    }
    assert(bolts == 1);
    world.tick();
    assert(loaded->noPhysics || loaded->isRemoved());

    // Lightning-rod hit also triggers Channeling from NBT-loaded pickupItemStack_.
    world.setBlock({10, 64, 6}, Blocks::LIGHTNING_ROD.defaultState(), 3);
    auto rodLoaded = std::make_shared<ThrownTrident>();
    rodLoaded->readAdditionalSaveData(saved);
    rodLoaded->setPos({10.5, 65.5, 5.2});
    rodLoaded->setDeltaMovement(0.0, -0.6, 0.8);
    world.addEntity(rodLoaded);
    for (int t = 0; t < 4; ++t)
      world.tick();
    int boltsAfterRod = 0;
    for (const auto &e : world.entities) {
      if (dynamic_cast<LightningBolt *>(e.get()))
        ++boltsAfterRod;
    }
    assert(boltsAfterRod >= 2);
  }

  // 5. B-P1-15: ThrownEgg copies chicken variant (brown->warm, blue->cold,
  // explicit component) and aborts hatching when baby chicken cannot fit.
  {
    auto testEggVariant = [](ItemStack stack, std::string_view expectedVariant) {
      World world;
      world.setSeed(26101);
      world.loadChunk(0, 0);
      buildFloor(world, 63);
      int hatched = 0;
      for (int i = 0; i < 64; ++i) {
        auto egg = std::make_shared<ThrownEgg>();
        egg->item = stack;
        egg->setPos({4.5, 64.2, 4.5});
        egg->setDeltaMovement(0.0, -1.0, 0.0);
        world.addEntity(egg);
        world.tick();
      }
      for (const auto &e : world.entities) {
        if (e && !e->isRemoved() && e->typeName() == "minecraft:chicken") {
          ++hatched;
          assert(e->extraNbt && e->extraNbt->isCompound());
          const nbt::Tag *v = e->extraNbt->get("variant");
          assert(v != nullptr && v->isString() &&
                 v->asStringView() == expectedVariant);
        }
      }
      assert(hatched >= 1);
    };

    testEggVariant(itemStack("minecraft:brown_egg", 1), "minecraft:warm");
    testEggVariant(itemStack("minecraft:blue_egg", 1), "minecraft:cold");
    ItemComponentData explicitComp;
    explicitComp.setExtra("minecraft:chicken/variant",
nbt::Tag::makeString("minecraft:cold"));
    testEggVariant(
        withItemComponents(itemStack("minecraft:egg", 1), std::move(explicitComp)),
        "minecraft:cold");

    // Fully enclosed stone blocks leave no room for a baby chicken -> 0 hatched.
    World tightWorld;
    tightWorld.setSeed(26102);
    tightWorld.loadChunk(0, 0);
    for (int x = 3; x <= 5; ++x)
      for (int y = 63; y <= 66; ++y)
        for (int z = 3; z <= 5; ++z)
          tightWorld.setBlock({x, y, z}, defaultState("stone"), 3);
    for (int i = 0; i < 64; ++i) {
      auto egg = std::make_shared<ThrownEgg>();
      egg->setPos({4.5, 64.5, 4.5});
      egg->setDeltaMovement(0.0, -0.5, 0.0);
      tightWorld.addEntity(egg);
      tightWorld.tick();
    }
    int tightChicks = 0;
    for (const auto &e : tightWorld.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:chicken")
        ++tightChicks;
    }
    assert(tightChicks == 0);
  }

  // 6. B-P1-17: ThrownEnderpearl dismounts riding owner, preserves velocity,
  // resets fallDistance & current impulse context, and applies 5.0 EnderPearl dmg.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.setBlock({10, 65, 4}, defaultState("stone"), 3);

    auto boat = std::make_shared<Boat>(world, Vec3{2.5, 64.0, 4.5});
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 4.5}, "Blinker");
    player->creative = false;
    world.addEntity(boat);
    world.addEntity(player);
    assert(player->startRiding(*boat, true));
    player->setDeltaMovement(0.75, 0.25, -0.5);
    player->fallDistance = 12.0;
    player->setIgnoreFallDamageFromCurrentImpulse(true, Vec3{2.5, 64.0, 4.5});

    auto pearl = std::make_shared<ThrownEnderpearl>();
    pearl->setOwner(player.get());
    pearl->setNoGravity(true);
    pearl->setPos({8.5, 65.5, 4.5});
    pearl->oldPosition = {8.5, 65.5, 4.5};
    pearl->setDeltaMovement(2.0, 0.0, 0.0);
    world.addEntity(pearl);
    pearl->tick(world);

    assert(pearl->isRemoved());
    assert(!player->isPassenger());
    assert(std::abs(player->deltaMovement.x - 0.75) < 1e-6);
    assert(std::abs(player->deltaMovement.y - 0.25) < 1e-6);
    assert(std::abs(player->deltaMovement.z - (-0.5)) < 1e-6);
    assert(player->fallDistance == 0.0);
    assert(!player->isIgnoringFallDamageFromCurrentImpulse());
    assert(player->currentImpulseImpactPos().lengthSqr() < 1e-12);
    assert(std::abs(player->health() - 15.0f) < 1e-4f);
  }

  // 7. B-P1-20: Active deflection assigns explicit newOwner (including nullptr
  // clearing previous owner), while passive deflection preserves owner.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    auto ghast = createMob(world, "minecraft:ghast");
    assert(ghast != nullptr);
    ghast->setNoAi(true);
    ghast->setPos({0.5, 70.0, 4.5});
    world.addEntity(ghast);

    auto fb = std::make_shared<LargeFireball>(1);
    fb->setOwner(ghast.get());
    fb->setPos({6.0, 65.0, 4.5});
    fb->assignDirectionalMovement({-1.0, 0.0, 0.0}, 0.2);
    world.addEntity(fb);
    assert(fb->getOwner(world) == ghast.get());

    // Ownerless snowball redirects fireball -> clears Ghast owner to nullptr.
    auto snowball = std::make_shared<Snowball>();
    snowball->setNoGravity(true);
    snowball->setPos({4.0, 65.5, 4.5});
    snowball->setDeltaMovement(3.0, 0.0, 0.0);
    world.addEntity(snowball);
    snowball->tick(world);
    assert(fb->getOwner(world) == nullptr);
    assert(std::abs(fb->accelerationPower() - 0.1) < 1e-6);

    // Explicit deflector != newOwner: aims along player look while setting owner=nullptr.
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 4.5}, "Aim");
    player->yaw = -90.0f; // +X
    player->pitch = 0.0f;
    world.addEntity(player);
    fb->setOwner(ghast.get());
    assert(fb->deflect(world, ProjectileDeflection::AimDeflect, player.get(),
                       nullptr, true));
    assert(fb->deltaMovement.x > 0.5);
    assert(fb->getOwner(world) == nullptr);

    // Passive deflection keeps previous owner.
    fb->setOwner(ghast.get());
    assert(fb->deflect(world, ProjectileDeflection::Reverse, player.get(),
                       nullptr, false));
    assert(fb->getOwner(world) == ghast.get());
  }

  // 8. N-P1-1: AbstractArrow persists "weapon" independently of "item" in NBT.
  {
    Arrow src;
    src.setPickupItemStack(itemStack(Items::ARROW, 1));
    src.setFiredFromWeapon(
        withItemEnchantment(itemStack(Items::BOW, 1), "minecraft:power", 5));
    nbt::Tag tag = nbt::Tag::makeCompound();
    src.addAdditionalSaveData(tag);
    assert(tag.get("item") != nullptr);
    assert(tag.get("weapon") != nullptr);

    Arrow restored;
    restored.readAdditionalSaveData(tag);
    assert(restored.pickupItemStack().is(Items::ARROW));
    assert(restored.firedFromWeapon().has_value());
    assert(restored.firedFromWeapon()->is(Items::BOW));
    assert(restored.firedFromWeapon()->enchantmentLevel("minecraft:power") == 5);
  }

  // 9. N-P1-2: Tipped Arrow derives effects, color, duration scale, and decay
  // from pickupItemStack_.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    // 9a. Custom potion_duration_scale = 0.5f via NBT round-trip.
    ItemStack basePoison =
        makePotionStack("minecraft:tipped_arrow", "poison", 1);
    ItemComponentData scaledComp = *basePoison.components;
    scaledComp.setExtra("minecraft:potion_duration_scale",
nbt::Tag::makeFloat(0.5f));
    ItemStack halfPoison =
        withItemComponents(itemStack(Items::TIPPED_ARROW, 1), std::move(scaledComp));

    Arrow src;
    src.setPickupItemStack(halfPoison);
    nbt::Tag tag = nbt::Tag::makeCompound();
    src.addAdditionalSaveData(tag);

    auto loaded = std::make_shared<Arrow>();
    loaded->readAdditionalSaveData(tag);
    assert(loaded->effectColor == potionContentsColor(halfPoison));
    assert(loaded->entityData().get<std::int32_t>(Arrow::kDataEffectColorId) ==
           loaded->effectColor);

    auto victim = createMob(world, "minecraft:villager");
    assert(victim != nullptr);
    victim->setNoAi(true);
    victim->setPos({5.0, 64.0, 4.5});
    world.addEntity(victim);

    loaded->setNoGravity(true);
    loaded->setPos({3.0, 65.0, 4.5});
    loaded->setDeltaMovement(3.0, 0.0, 0.0);
    world.addEntity(loaded);
    world.tick();
    const MobEffectInstance *pois = victim->getEffect(MobEffectId::Poison);
    assert(pois != nullptr);
    // minecraft:poison is 900 ticks; 900 * 0.5 = 450 ticks (allowing 1 tick elapsed).
    assert(pois->duration >= 449 && pois->duration <= 450);

    // 9b. addEffect promotes plain arrow to tipped_arrow and survives NBT round-trip.
    Arrow strayArrow;
    strayArrow.addEffect(MobEffectInstance{MobEffectId::Slowness, 600, 0});
    assert(strayArrow.pickupItemStack().is(Items::TIPPED_ARROW));
    assert(strayArrow.effectColor != -1);
    nbt::Tag strayTag = nbt::Tag::makeCompound();
    strayArrow.addAdditionalSaveData(strayTag);
    auto restoredStray = std::make_shared<Arrow>();
    restoredStray->readAdditionalSaveData(strayTag);
    assert(restoredStray->effectColor == strayArrow.effectColor);
    assert(std::abs(restoredStray->potionDurationScale() - 1.0f) < 1e-6f);

    // 9c. Decay after inGroundTime >= 600 replaces pickupItemStack_ with plain ARROW.
    auto decayArrow = std::make_shared<Arrow>();
    decayArrow->setPickupItemStack(
        makePotionStack("minecraft:tipped_arrow", "swiftness", 1));
    assert(decayArrow->pickupItemStack().is(Items::TIPPED_ARROW));
    assert(decayArrow->effectColor != -1);
    decayArrow->setPos({8.5, 64.05, 8.5});
    decayArrow->setDeltaMovement(0.0, -0.5, 0.0);
    world.addEntity(decayArrow);
    for (int t = 0; t < 610; ++t)
      decayArrow->tick(world);
    assert(decayArrow->pickupItemStack().is(Items::ARROW));
    assert(decayArrow->effectColor == -1);
    assert(decayArrow->entityData().get<std::int32_t>(
               Arrow::kDataEffectColorId) == -1);
  }

  // 10. N-P1-3: Projectile checkLeftOwner & canHitEntity respect owner's entire
  // root vehicle tree (boat + owner + co-passenger).
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);

    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 4.5});
    auto shooter =
        std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5}, "Rower");
    auto coPassenger = createMob(world, "minecraft:villager");
    assert(coPassenger != nullptr);
    coPassenger->setNoAi(true);
    coPassenger->setPos({4.5, 64.0, 4.5});
    world.addEntity(boat);
    world.addEntity(shooter);
    world.addEntity(coPassenger);
    assert(shooter->startRiding(*boat, true));
    assert(coPassenger->startRiding(*boat, true));
    const float coHpBefore = coPassenger->health();

    // Shoot arrow inside the boat/co-passenger footprint: must NOT hit boat or
    // co-passenger while !leftOwner.
    auto arrow = std::make_shared<Arrow>();
    arrow->setOwner(shooter.get());
    arrow->setNoGravity(true);
    arrow->setPos({4.0, 64.5, 4.5});
    arrow->setDeltaMovement(0.8, 0.0, 0.0);
    world.addEntity(arrow);
    arrow->tick(world);
    assert(!arrow->hasLeftOwner());
    assert(!arrow->isRemoved());
    assert(std::abs(coPassenger->health() - coHpBefore) < 1e-6f);

    // Move arrow well clear of the entire vehicle tree -> leftOwner becomes true.
    arrow->setPos({12.0, 65.0, 4.5});
    arrow->setDeltaMovement(0.1, 0.0, 0.0);
    arrow->tick(world);
    assert(arrow->hasLeftOwner());
  }

  // 11. N-P1-4: Projectiles clip against world border; arrows passively bounce
  // on border hit instead of embedding or escaping.
  {
    World world;
    world.loadChunk(0, 0);
    buildFloor(world, 63);
    world.worldBorder().setCenter(0.0, 0.0);
    world.worldBorder().setSize(10.0); // bounds [-5, 5) x [-5, 5)

    auto shooter =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Border");
    world.addEntity(shooter);

    // Arrow bounces passively off the +X border at x=5.0, preserving owner.
    auto arrow = std::make_shared<Arrow>();
    arrow->setOwner(shooter.get());
    arrow->setNoGravity(true);
    arrow->setPos({4.0, 65.5, 0.5});
    arrow->setDeltaMovement(3.0, 0.0, 0.0);
    world.addEntity(arrow);
    arrow->tick(world);
    assert(!arrow->isRemoved());
    assert(!arrow->isInGround());
    assert(arrow->deltaMovement.x < 0.0);
    assert(arrow->getOwner(world) == shooter.get());
    assert(arrow->position.x <= 5.0);

    // Snowball shatters at world border instead of flying past x=5.0.
    auto sb = std::make_shared<Snowball>();
    sb->setNoGravity(true);
    sb->setPos({4.0, 65.5, 1.5});
    sb->setDeltaMovement(3.0, 0.0, 0.0);
    world.addEntity(sb);
    sb->tick(world);
    assert(sb->isRemoved());
    assert(sb->position.x <= 5.0);

    // LargeFireball explodes & discards at world border.
    auto fb = std::make_shared<LargeFireball>(1);
    fb->setPos({4.0, 66.5, 2.5});
    fb->assignDirectionalMovement({1.0, 0.0, 0.0}, 0.1);
    fb->setDeltaMovement(3.0, 0.0, 0.0);
    world.addEntity(fb);
    fb->tick(world);
    assert(fb->isRemoved());
    assert(fb->position.x <= 5.0);

    // WindCharge bursts & discards at world border.
    auto wc = std::make_shared<WindCharge>();
    wc->setPos({4.0, 65.5, 3.5});
    wc->setDeltaMovement(3.0, 0.0, 0.0);
    world.addEntity(wc);
    wc->tick(world);
    assert(wc->isRemoved());
    assert(wc->position.x <= 5.0);

    // ShulkerBullet destroys at world border.
    auto bullet = std::make_shared<ShulkerBullet>();
    bullet->setNoGravity(true);
    bullet->setPos({4.0, 65.5, -1.5});
    bullet->setDeltaMovement(3.0, 0.0, 0.0);
    world.addEntity(bullet);
    bullet->tick(world);
    assert(bullet->isRemoved());
  }
}

void testExplosionCallbackSharesWorldRandom() {
  World world;
  world.loadChunk(0, 0);
  world.random.setSeed(42);
  Random expected;
  expected.setSeed(42);
  expected.nextFloat();
  struct Probe {
    Random &rng;
    std::uint64_t firstState;
    bool called = false;
  } probe{world.random, expected.rawState()};
  ExplosionDamageCalculator calc;
  calc.userData = &probe;
  calc.shouldBlockExplode = [](void *data, const World &, Pos,
                               const BlockState &, float) {
    auto &p = *static_cast<Probe *>(data);
    if (!p.called) {
      p.called = true;
      assert(p.rng.rawState() == p.firstState);
      p.rng.nextFloat();
    }
    return true;
  };
  // Keep mode consumes one draw per ray and no block shuffle.
  world.explode(nullptr, {8.5, 64.5, 8.5}, 4.0f, false, nullptr,
                ExplosionInteraction::None, &calc);
  for (int i = 0; i < 1352; ++i)
    expected.nextFloat();
  assert(probe.called && world.random.rawState() == expected.rawState());
}

void testExplosionFastPathAndDeduperBitExactParity() {
  // Custom default damage calculator forces the general ray-march path even
  // when disableExplosionGrid == false, verifying 100% bit-exact World::random
  // state parity between the all-air fast path and the general path.
  ExplosionDamageCalculator passthroughCalc;
  passthroughCalc.getBlockExplosionResistance =
      [](void *, const World &, Pos, const BlockState &, const FluidState &,
         std::optional<float> defaultRes) -> std::optional<float> {
    return defaultRes;
  };
  passthroughCalc.shouldBlockExplode = [](void *, const World &, Pos,
                                          const BlockState &,
                                          float) -> bool { return true; };

  auto loadBox = [](World &w, int minCx, int maxCx, int minCz, int maxCz) {
    for (int cx = minCx; cx <= maxCx; ++cx)
      for (int cz = minCz; cz <= maxCz; ++cz)
        w.loadChunk(cx, cz);
  };

  // 1. All-air explosions: radius 0.5 / 4.0 (16^3) / 5.5 (24^3) / 7.5 (32^3),
  //    positive & negative fractional centers, TNT source vs nullptr, Keep vs Tnt.
  struct AllAirCase {
    Vec3 center;
    float radius;
    bool withTntSource;
    ExplosionInteraction interaction;
    std::uint64_t seed;
    std::optional<int> expectedNextInt = std::nullopt;
  };
  const AllAirCase allAirCases[] = {
      {{8.5, 64.5, 8.5}, 4.0f, false, ExplosionInteraction::Tnt, 3425, -1346215463},
      {{8.5, 64.5, 8.5}, 4.0f, false, ExplosionInteraction::Tnt, 967, 884606448},
      {{8.0, 64.0, 8.0}, 0.5f, false, ExplosionInteraction::Block, 3},
      {{8.5, 64.5, 8.5}, 4.0f, true, ExplosionInteraction::Tnt, 0x12345678ull},
      {{-12.37, 64.91, -45.03}, 4.0f, true, ExplosionInteraction::Tnt, 99991},
      {{8.25, 80.75, 8.125}, 5.5f, false, ExplosionInteraction::Block, 424242},
      {{8.5, 96.5, 8.5}, 7.5f, true, ExplosionInteraction::Tnt, 777777},
      {{8.5, 64.5, 8.5}, 4.0f, true, ExplosionInteraction::None, 314159},
  };
  for (const auto &c : allAirCases) {
    World fastWorld;
    World slowGridOffWorld;
    World slowCalcWorld;
    loadBox(fastWorld, -4, 2, -4, 2);
    loadBox(slowGridOffWorld, -4, 2, -4, 2);
    loadBox(slowCalcWorld, -4, 2, -4, 2);
    fastWorld.random.setSeed(c.seed);
    slowGridOffWorld.random.setSeed(c.seed);
    slowCalcWorld.random.setSeed(c.seed);
    slowGridOffWorld.disableExplosionGrid = true;

    std::shared_ptr<PrimedTnt> tntFast, tntOff, tntCalc;
    if (c.withTntSource) {
      tntFast = std::make_shared<PrimedTnt>(fastWorld, c.center);
      tntOff = std::make_shared<PrimedTnt>(slowGridOffWorld, c.center);
      tntCalc = std::make_shared<PrimedTnt>(slowCalcWorld, c.center);
    }
    const auto rFast = fastWorld.explode(tntFast.get(), c.center, c.radius,
                                         false, nullptr, c.interaction);
    const auto rOff = slowGridOffWorld.explode(tntOff.get(), c.center, c.radius,
                                               false, nullptr, c.interaction);
    const auto rCalc = slowCalcWorld.explode(
        tntCalc.get(), c.center, c.radius, false, nullptr, c.interaction,
        &passthroughCalc);

    assert(rFast.blockCount == 0 && rOff.blockCount == 0 &&
           rCalc.blockCount == 0);
    // Java 26.1 float ray loop + shuffle visits 1105 / 1130 distinct
    // positions. Pin these independently of C++ fast vs. fallback parity.
    if (c.expectedNextInt) {
      Random check = fastWorld.random;
      assert(check.nextInt() == *c.expectedNextInt);
    }
    const std::int64_t rngFast = fastWorld.random.nextLong();
    const std::int64_t rngOff = slowGridOffWorld.random.nextLong();
    const std::int64_t rngCalc = slowCalcWorld.random.nextLong();
    assert(rngFast == rngOff && rngFast == rngCalc);
  }

  // 2. All-air explodeTriggerBlock (WindCharge) bit-exact RNG parity.
  for (const float r : {0.5f, 1.2f, 4.0f, 5.5f}) {
    World fastWorld;
    World slowWorld;
    loadBox(fastWorld, -2, 2, -2, 2);
    loadBox(slowWorld, -2, 2, -2, 2);
    fastWorld.random.setSeed(202601);
    slowWorld.random.setSeed(202601);
    slowWorld.disableExplosionGrid = true;
    const auto rFast =
        fastWorld.explodeTriggerBlock(nullptr, {8.3, 64.7, 8.9}, r, 1.22f);
    const auto rSlow =
        slowWorld.explodeTriggerBlock(nullptr, {8.3, 64.7, 8.9}, r, 1.22f);
    assert(rFast.blockCount == 0 && rSlow.blockCount == 0);
    assert(fastWorld.random.nextLong() == slowWorld.random.nextLong());
  }

  // 3. Unloaded chunk boundary & world minY boundary fall back cleanly with
  //    bit-exact RNG state (rays stop at unloaded sections / out-of-bounds Y).
  {
    World fastWorld;
    World slowWorld;
    fastWorld.loadChunk(0, 0);
    slowWorld.loadChunk(0, 0);
    fastWorld.random.setSeed(55555);
    slowWorld.random.setSeed(55555);
    slowWorld.disableExplosionGrid = true;
    (void)fastWorld.explode(nullptr, {1.5, 64.5, 8.5}, 4.0f, false);
    (void)slowWorld.explode(nullptr, {1.5, 64.5, 8.5}, 4.0f, false);
    assert(fastWorld.random.nextLong() == slowWorld.random.nextLong());

    (void)fastWorld.explode(nullptr, {8.5, fastWorld.minY() + 2.0, 8.5}, 4.0f,
                            false);
    (void)slowWorld.explode(nullptr, {8.5, slowWorld.minY() + 2.0, 8.5}, 4.0f,
                            false);
    assert(fastWorld.random.nextLong() == slowWorld.random.nextLong());
  }

  // 4. Mixed explosion (non-air terrain + air + fire=false/true): on-insert
  //    deduper + grid2b/sectionCache air skip must match raw reference path
  //    on every block state, blockCount, and World::random state.
  for (const bool withFire : {false, true}) {
    auto runMixed = [&](bool disableGrid) {
      World w;
      loadBox(w, -1, 1, -1, 1);
      for (int x = 0; x <= 15; ++x)
        for (int z = 0; z <= 15; ++z)
          w.setBlock({x, 60, z}, Blocks::STONE.defaultState(), 0);
      for (int x = 5; x <= 11; ++x) {
        w.setBlock({x, 61, 6}, Blocks::COBBLESTONE.defaultState(), 0);
        w.setBlock({x, 62, 10}, Blocks::OAK_PLANKS.defaultState(), 0);
      }
      w.setBlock({8, 61, 8}, Blocks::WATER.defaultState(), 0);
      w.setBlock({10, 61, 8}, Blocks::TNT.defaultState(), 0);
      w.random.setSeed(0xC0FFEEull);
      w.disableExplosionGrid = disableGrid;
      const auto res = w.explode(nullptr, {8.5, 62.5, 8.5}, 4.0f, withFire);
      std::vector<BlockState::Id> states;
      for (int x = 0; x <= 15; ++x)
        for (int y = 58; y <= 68; ++y)
          for (int z = 0; z <= 15; ++z)
            states.push_back(w.getBlock({x, y, z}).id());
      return std::tuple{res.blockCount, w.random.nextLong(), std::move(states)};
    };
    const auto [countFast, rngFast, statesFast] = runMixed(false);
    const auto [countSlow, rngSlow, statesSlow] = runMixed(true);
    assert(countFast == countSlow && countFast > 0);
    assert(rngFast == rngSlow);
    assert(statesFast == statesSlow);
  }
}
} // namespace

int main() {
  testFallingBlockConcreteAnvilAndBlockData();
  testMinecartVariantsAndHopperInteraction();
  testProjectilesTargetWoodenButtonEnderPearlAndWindCharge();
  testBoatsItemFramesEndCrystalAndXpOrbs();
  testEnderPearlChunkTicketIntegration();
  testPhase3VirtualHooksAndMinecartTntRailProtection();
  testEntityOopHierarchyAndVirtualDispatch();
  testBatch1PhysicsAndContainerP0Regressions();
  testProjectiles26_1ParityP1();
  testTrackBP1P2PhysicsProjectileVehicleParity();
  testBatch1Worker4TrackBReauditParity();
  testBatch2Worker1ProjectileReauditParity();
  testExplosionCallbackSharesWorldRandom();
  testExplosionFastPathAndDeduperBitExactParity();
  return 0;
}
