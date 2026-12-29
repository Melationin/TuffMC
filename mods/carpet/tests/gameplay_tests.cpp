#include "gameplay.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/wither.hpp"
#include "tuff/world/entity/projectile/fireballs.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include <stdexcept>

using namespace tuff;
using namespace tuff::command;

static void check(bool ok, const std::string &message) {
  if (!ok)
    throw std::runtime_error(message);
}

int main() {
  World world;
  world.loadChunk(0, 0);
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);
  Context ctx;
  ctx.world = &world;
  ctx.dispatcher = &dispatcher;
  Source src;
  src.world = &world;
  src.permissionLevel = 4;
  src.position = {8.5, 64, 8.5};
  auto rule = [&](std::string value) {
    src.messages.clear();
    src.hadFailure = false;
    const int code = dispatcher.run("carpet " + value, src, ctx);
    check(code == 1 && !src.hadFailure, value);
  };

  auto box = itemStack("minecraft:red_shulker_box");
  check(box.maxStackSize() == 1, "default shulker limit");
  rule("stackableShulkerBoxes 16");
  check(box.maxStackSize() == 16, "colored box limit");
  auto data = std::make_shared<ItemComponentData>();
  data->set<ComponentId::Container>({itemStack("minecraft:stone")});
  box.components = data;
  check(box.maxStackSize() == 1, "filled box");
  rule("stackableShulkerBoxes true");
  check(itemStack("minecraft:shulker_box").maxStackSize() == 64, "empty box");

  auto pick = itemStack("minecraft:diamond_pickaxe");
  rule("missingTools true");
  check(pick.destroySpeed(Blocks::GLASS.defaultState()) > 1 &&
        pick.destroySpeed(Blocks::GLASS.defaultState()) ==
            pick.destroySpeed(Blocks::STONE.defaultState()), "pickaxe glass");
  check(itemStack("minecraft:stick").destroySpeed(Blocks::GLASS.defaultState()) == 1,
        "stick glass");

  rule("renewableBlackstone true");
  world.rawSetBlock({2, 64, 2}, Blocks::BLUE_ICE.defaultState());
  world.setBlock({3, 64, 2}, Blocks::LAVA.defaultState(), 3);
  check(world.getBlock({3, 64, 2}).is(Blocks::BLACKSTONE), "blackstone");
  world.rawSetBlock({2, 63, 3}, Blocks::SOUL_SOIL.defaultState());
  world.setBlock({2, 64, 3}, Blocks::LAVA.defaultState(), 3);
  check(world.getBlock({2, 64, 3}).is(Blocks::BASALT), "basalt priority");

  rule("renewableDeepslate true");
  for (int y : {-1, 0}) {
    const Pos side{3, y, 9};
    world.rawSetBlock({2, y, 9}, Blocks::WATER.defaultState());
    world.rawSetBlock(side, Blocks::LAVA.defaultState().with("level", "3"));
    liquidShouldSpreadLiquid(world, side, world.getBlock(side));
    check(world.getBlock(side).is(y < 0 ? Blocks::COBBLED_DEEPSLATE : Blocks::COBBLESTONE),
          "flowing lava boundary");
    world.rawSetBlock(side, Blocks::LAVA.defaultState());
    liquidShouldSpreadLiquid(world, side, world.getBlock(side));
    check(world.getBlock(side).is(Blocks::OBSIDIAN), "source priority");
    const Pos above{11, y + 1, 9};
    world.rawSetBlock(above, Blocks::LAVA.defaultState());
    world.rawSetBlock({11, y, 9}, Blocks::WATER.defaultState());
    fluidSpread(world, above, world.getBlock(above), fluidStateOf(world.getBlock(above)));
    check(world.getBlock({11, y, 9}).is(y < 0 ? Blocks::DEEPSLATE : Blocks::STONE),
          "downward lava boundary");
  }
  rule("silverFishDropGravel true");
  const auto before = world.entities.size();
  auto infested = Blocks::INFESTED_STONE.defaultState();
  infested.block().spawnAfterBreak(world, {14, 64, 14}, infested, {}, true);
  check(world.entities.size() == before + 2, "silverfish and gravel");
  auto *gravel = dynamic_cast<ItemEntity *>(world.entities.back().get());
  check(gravel && gravel->item.id() == "minecraft:gravel" && gravel->item.count == 1,
        "one gravel");
  world.rules.blockDrops = false;
  infested.block().spawnAfterBreak(world, {14, 64, 14}, infested, {}, true);
  check(world.entities.size() == before + 2, "block drops disabled");
  world.rules.blockDrops = true;

  rule("desertShrubs true");
  world.setSectionBiomes(0, 4, 0, makeUniformSectionBiomes("minecraft:desert"));
  const Pos sapling{8, 72, 8};
  const auto tree = Blocks::OAK_SAPLING.defaultState().with("stage", "1");
  world.rawSetBlock({8, 71, 8}, Blocks::DIRT.defaultState());
  world.rawSetBlock(sapling, tree);
  tree.block().performBonemeal(world, sapling, tree);
  check(world.getBlock(sapling).is(Blocks::DEAD_BUSH), "dry sapling");

  rule("thickFungusGrowth all");
  const Pos fungus{8, 90, 8};
  auto crimson = Blocks::CRIMSON_FUNGUS.defaultState();
  world.rawSetBlock({8, 89, 8}, Blocks::CRIMSON_NYLIUM.defaultState());
  world.rawSetBlock(fungus, crimson);
  crimson.block().performBonemeal(world, fungus, crimson);
  for (int x = 7; x <= 9; ++x)
    for (int z = 7; z <= 9; ++z)
      check(world.getBlock({x, 90, z}).is(Blocks::CRIMSON_STEM), "thick stem");

  rule("maxEntityCollisions 1");
  struct Pusher final : LivingEntity {
    Pusher() : LivingEntity("minecraft:zombie") {}
    using LivingEntity::pushEntities;
  };
  auto first = std::make_shared<Pusher>();
  auto second = std::make_shared<Pusher>();
  auto self = std::make_shared<Pusher>();
  self->setPos(5.5, 65, 5.5);
  first->setPos(5.6, 65, 5.5);
  second->setPos(5.7, 65, 5.5);
  world.addEntity(self);
  world.addEntity(first);
  world.addEntity(second);
  world.rules.maxEntityCramming = 0;
  self->pushEntities(world);
  check(first->deltaMovement.x > 0 && second->deltaMovement.x == 0, "push prefix");
  rule("maxEntityCollisions 0");
  self->pushEntities(world);
  check(second->deltaMovement.x > 0, "push unlimited");

  LightningBolt bolt;
  const auto strike = DamageSource::fromKind(DamageKind::LightningBolt, &bolt, &bolt,
                                             bolt.position);
  rule("lightningKillsDropsFix true");
  ItemEntity drop(world, {5, 65, 5}, itemStack("minecraft:stone"));
  drop.age = 8;
  drop.igniteForSeconds(8);
  drop.hurtServer(world, strike, 5);
  check(drop.health == 5 && !drop.isOnFire(), "age 8 protected");
  drop.age = 9;
  drop.hurtServer(world, strike, 5);
  check(drop.isRemoved(), "age 9 vulnerable");

  rule("renewableSponges true");
  auto guardian = std::make_shared<Guardian>();
  guardian->setPos(10, 65, 10);
  guardian->setNoAi(true);
  guardian->setCustomName("test");
  world.addEntity(guardian);
  guardian->hurtServer(world, strike, 5);
  auto *elder = dynamic_cast<ElderGuardian *>(world.entities.back().get());
  check(guardian->isRemoved() && elder && elder->isNoAi() &&
        elder->customName() == "test", "guardian conversion");

  WitherBoss wither;
  wither.setPos(10, 70, 10);
  int seed = 0;
  for (; seed < 100000; ++seed) {
    const float roll = Random(seed).nextFloat();
    if (roll >= 0.001f && roll < 0.09f)
      break;
  }
  auto blue = [&]() {
    world.random.setSeed(seed);
    wither.performRangedAttack(world, 0, *first);
    auto *shot = dynamic_cast<WitherSkull *>(world.entities.back().get());
    check(shot != nullptr, "skull spawned");
    return shot->isDangerous();
  };
  check(!blue(), "ordinary skull");
  rule("moreBlueSkulls true");
  check(blue(), "blue skull with same draw");
}
