#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/sniffer.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace tuff;

namespace {

int gFailures = 0;

void check(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    ++gFailures;
  }
}

#define B5_CHECK(cond) check(static_cast<bool>(cond), #cond, __LINE__)

template <class T>
std::shared_ptr<T> roundTrip(World &world, const Entity &entity) {
  std::string err;
  nbt::Tag tag = entity_codec::encodeEntityNbt(entity, err);
  B5_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  B5_CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
  B5_CHECK(decoded.entity != nullptr);
  return std::dynamic_pointer_cast<T>(decoded.entity);
}

void buildFlatFloor(World &world, int y, int minX, int maxX, int minZ, int maxZ,
                    BlockState state) {
  const int minCx = blockToSection(minX);
  const int maxCx = blockToSection(maxX);
  const int minCz = blockToSection(minZ);
  const int maxCz = blockToSection(maxZ);
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      if (!world.isChunkLoaded(cx, cz))
        world.loadChunk(cx, cz);
    }
  }
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, state);
    }
  }
}

void testVillageDefense() {
  for (bool built : {false, true}) {
    World world;
    world.difficulty = Difficulty::Normal;
    buildFlatFloor(world, 63, 0, 15, 0, 15, Blocks::STONE.defaultState());
    auto golem = std::make_shared<IronGolem>();
    auto villager = std::make_shared<Villager>();
    auto player = std::make_shared<ServerPlayer>(world);
    golem->setPos({5.5, 64, 5.5});
    golem->setPlayerCreated(built);
    villager->setPos({5.5, 64, 8.5});
    player->setPos({8.5, 64, 5.5});
    player->creative = false;
    world.addEntity(golem);
    world.addEntity(villager);
    world.addEntity(player);
    golem->ensureAiInitialized();
    villager->gossips().add(player->uuid, GossipType::MinorNegative, 99);
    B5_CHECK(villager->getPlayerReputation(player->uuid) == -99);
    golem->targetSelector().tick(world);
    B5_CHECK(!golem->getTarget());
    villager->gossips().add(player->uuid, GossipType::MinorNegative, 1);
    B5_CHECK(villager->getPlayerReputation(player->uuid) == -100);
    player->creative = true;
    golem->targetSelector().tick(world);
    B5_CHECK(!golem->getTarget());
    player->creative = false;
    golem->targetSelector().tick(world);
    B5_CHECK(golem->getTarget().get() == (built ? nullptr : player.get()));
  }
}

void testStrandedDolphin() {
  World world;
  buildFlatFloor(world, 63, 0, 15, 0, 15, Blocks::STONE.defaultState());
  auto dolphin = std::make_shared<Dolphin>();
  dolphin->setPos({5.5, 64, 5.5});
  world.addEntity(dolphin);
  dolphin->setMoistnessLevel(2);
  dolphin->tick(world);
  B5_CHECK(dolphin->moistnessLevel() == 1);
  const auto revision = dolphin->motionRevision;
  dolphin->tick(world);
  B5_CHECK(dolphin->moistnessLevel() == 0);
  const auto *source = dolphin->getLastDamageSource(world);
  B5_CHECK(source && source->kind == DamageKind::DryOut);
  B5_CHECK(!dolphin->onGround && !dolphin->mainSupportingBlockPos);
  B5_CHECK(dolphin->motionRevision > revision);
  B5_CHECK(std::abs(dolphin->deltaMovement.y - (0.5 - 0.08 * 0.98f)) < 1e-8);
  B5_CHECK(std::abs(dolphin->deltaMovement.x) <= 0.2f &&
           std::abs(dolphin->deltaMovement.z) <= 0.2f);
  dolphin->tick(world);
  B5_CHECK(std::abs(dolphin->position.y - 64.4216) < 1e-7);
  dolphin->setNoAi(true);
  dolphin->setMoistnessLevel(3);
  dolphin->onGround = true;
  dolphin->setDeltaMovement({});
  dolphin->tick(world);
  B5_CHECK(dolphin->moistnessLevel() == 3 && dolphin->deltaMovement.y == 0);
}

void testDolphinAirAndPlay() {
  World world;
  buildFlatFloor(world, 63, 0, 15, 0, 15, Blocks::STONE.defaultState());
  auto dolphin = std::make_shared<Dolphin>();
  dolphin->setPos({5.5, 64, 5.5});
  world.addEntity(dolphin);
  dolphin->ensureAiInitialized();
  dolphin->setAirSupply(100);
  dolphin->baseTick(world);
  B5_CHECK(dolphin->airSupply() == 4800);
  for (int y : {64, 65})
    buildFlatFloor(world, y, 2, 12, 2, 12, Blocks::WATER.defaultState());
  dolphin->setAirSupply(100);
  dolphin->baseTick(world);
  B5_CHECK(dolphin->isEyeInWater() && dolphin->airSupply() == 99);
  dolphin->setNoAi(true);
  dolphin->tick(world);
  B5_CHECK(dolphin->airSupply() == 4800);
  dolphin->setNoAi(false);

  auto &goals = dolphin->goalSelector();
  auto item = std::make_shared<ItemEntity>(
      world, Vec3{9.5, 64.2, 5.5}, ItemStack(Items::STONE, 7), Vec3{});
  world.addEntity(item);
  int plays = 0;
  world.observers().soundObserver = [&](const SoundBroadcast &sound) {
    if (sound.soundId == "minecraft:entity.dolphin.play")
      ++plays;
  };
  item->updateFluidInteraction(world);
  B5_CHECK(item->isInWater());
  item->pickupDelay = 1;
  goals.tick(world);
  B5_CHECK(plays == 0);
  item->pickupDelay = 0;
  goals.tick(world);
  B5_CHECK(plays == 1 && goals.hasRunningGoalWithFlag(Goal::Flag::Move));
  item->setPos(dolphin->position);
  dolphin->aiStep(world);
  constexpr auto hand = EquipmentSlot::MainHand;
  B5_CHECK(item->isRemoved() && dolphin->getItemBySlot(hand).count == 7);
  B5_CHECK(dolphin->dropChance(hand) == 2.0f);
  dolphin->yaw = 0;
  dolphin->pitch = 90;
  const double y = dolphin->eyePosition().y - 0.3f;
  goals.tick(world);
  B5_CHECK(dolphin->getItemBySlot(hand).empty());
  int thrown = 0;
  for (const auto &entity : world.entities) {
    auto *drop = dynamic_cast<ItemEntity *>(entity.get());
    if (!drop || drop->isRemoved())
      continue;
    ++thrown;
    B5_CHECK(drop->item.is(Items::STONE) && drop->item.count == 7);
    B5_CHECK(drop->thrower == dolphin->uuid && drop->pickupDelay == 40);
    B5_CHECK(drop->position.y == y && drop->deltaMovement.y == 0.3f * 1.5f);
  }
  B5_CHECK(thrown == 1);

  // Stopping with a stack in hand throws it and applies a random cooldown.
  dolphin->setItemSlot(hand, ItemStack(Items::STONE, 2));
  dolphin->getRandom().setSeed(42);
  Random reference(42);
  (void)reference.nextFloat();
  (void)reference.nextFloat();
  const int delay = reference.nextInt(100);
  goals.disableControlFlag(Goal::Flag::Move);
  goals.tick(world);
  B5_CHECK(dolphin->getItemBySlot(hand).empty());
  goals.enableControlFlag(Goal::Flag::Move);
  dolphin->setItemSlot(hand, ItemStack(Items::STONE, 3));
  dolphin->tickCount += delay - 1;
  goals.tick(world);
  B5_CHECK(dolphin->getItemBySlot(hand).count == 3);
  ++dolphin->tickCount;
  goals.tick(world);
  B5_CHECK(dolphin->getItemBySlot(hand).empty());
}

void testMissing12EntityTypes() {
  World world;
  buildFlatFloor(world, 63, -16, 31, -16, 31, Blocks::STONE.defaultState());

  // 1. minecraft:block_display
  {
    auto ent = createEntityById(world, "minecraft:block_display", Vec3{1, 64, 1});
    auto *bd = dynamic_cast<BlockDisplayEntity *>(ent.get());
    B5_CHECK(bd != nullptr);
    bd->setBlockState(Blocks::DIAMOND_BLOCK.defaultState());
    bd->setInterpolationDuration(15);
    bd->setStartInterpolation(2);
    bd->setTeleportDuration(3);
    bd->setBillboard(BillboardConstraints::Center);
    bd->setBrightness(DisplayBrightness{12, 14});
    bd->setViewRange(2.5f);
    bd->setShadowRadius(1.25f);
    bd->setShadowStrength(0.75f);
    bd->setWidth(2.0f);
    bd->setHeight(3.0f);
    bd->setGlowColorOverride(0x00FF00);
    DisplayTransformation xf;
    xf.translation = Vector3f{1.0f, 2.0f, 3.0f};
    xf.scale = Vector3f{2.0f, 2.0f, 2.0f};
    bd->setTransformation(xf);
    bd->tick(world);
    auto rt = roundTrip<BlockDisplayEntity>(world, *bd);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->blockState().is(Blocks::DIAMOND_BLOCK));
      B5_CHECK(rt->interpolationDuration() == 15);
      B5_CHECK(rt->teleportDuration() == 3);
      B5_CHECK(rt->billboard() == BillboardConstraints::Center);
      B5_CHECK(rt->brightness().has_value() && rt->brightness()->block == 12 &&
               rt->brightness()->sky == 14);
      B5_CHECK(std::abs(rt->viewRange() - 2.5f) < 1e-4f);
      B5_CHECK(std::abs(rt->shadowRadius() - 1.25f) < 1e-4f);
      B5_CHECK(rt->glowColorOverride() == 0x00FF00);
      B5_CHECK(rt->transformation().translation == xf.translation);
      B5_CHECK(rt->transformation().scale == xf.scale);
    }
  }

  // 2. minecraft:item_display
  {
    auto ent = createEntityById(world, "minecraft:item_display", Vec3{2, 64, 1});
    auto *id = dynamic_cast<ItemDisplayEntity *>(ent.get());
    B5_CHECK(id != nullptr);
    id->setItem(ItemStack(Items::DIAMOND_SWORD, 1));
    id->setItemDisplay(ItemDisplayContext::Ground);
    id->tick(world);
    auto rt = roundTrip<ItemDisplayEntity>(world, *id);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->item().is(Items::DIAMOND_SWORD));
      B5_CHECK(rt->itemDisplay() == ItemDisplayContext::Ground);
    }
  }

  // 3. minecraft:text_display
  {
    auto ent = createEntityById(world, "minecraft:text_display", Vec3{3, 64, 1});
    auto *td = dynamic_cast<TextDisplayEntity *>(ent.get());
    B5_CHECK(td != nullptr);
    td->setText("Hello TuffMC");
    td->setLineWidth(120);
    td->setBackground(0x550000FF);
    td->setTextOpacity(static_cast<std::int8_t>(200));
    td->setShadow(true);
    td->setSeeThrough(true);
    td->setDefaultBackground(true);
    td->setAlignment(TextDisplayAlign::Right);
    td->tick(world);
    auto rt = roundTrip<TextDisplayEntity>(world, *td);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->text() == "Hello TuffMC");
      B5_CHECK(rt->lineWidth() == 120);
      B5_CHECK(rt->background() == 0x550000FF);
      B5_CHECK(rt->shadow());
      B5_CHECK(rt->seeThrough());
      B5_CHECK(rt->defaultBackground());
      B5_CHECK(rt->alignment() == TextDisplayAlign::Right);
    }
  }

  // 4. minecraft:interaction
  {
    auto ent = createEntityById(world, "minecraft:interaction", Vec3{4, 64, 1});
    auto *ia = dynamic_cast<InteractionEntity *>(ent.get());
    B5_CHECK(ia != nullptr);
    ia->setWidth(2.5f);
    ia->setHeight(3.5f);
    ia->setResponse(true);
    auto player = std::make_shared<ServerPlayer>(world);
    player->uuid = EntityUuid{1, 2, 3, 4};
    ia->recordAttack(world, *player);
    B5_CHECK(ia->interact(world, *player));
    ia->tick(world);
    auto rt = roundTrip<InteractionEntity>(world, *ia);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(std::abs(rt->width() - 2.5f) < 1e-4f);
      B5_CHECK(std::abs(rt->height() - 3.5f) < 1e-4f);
      B5_CHECK(rt->response());
      B5_CHECK(rt->attackRecord().has_value() &&
               rt->attackRecord()->player == player->uuid);
      B5_CHECK(rt->interactionRecord().has_value() &&
               rt->interactionRecord()->player == player->uuid);
    }
  }

  // 5. minecraft:marker
  {
    auto ent = createEntityById(world, "minecraft:marker", Vec3{5, 64, 1});
    auto *mk = dynamic_cast<MarkerEntity *>(ent.get());
    B5_CHECK(mk != nullptr);
    mk->data.put("tag", nbt::Tag::makeString("custom_marker"));
    const Vec3 before = mk->position;
    mk->tick(world);
    B5_CHECK(mk->position.x == before.x && mk->position.y == before.y &&
             mk->position.z == before.z);
    B5_CHECK(mk->isIgnoringBlockTriggers());
    auto rt = roundTrip<MarkerEntity>(world, *mk);
    B5_CHECK(rt != nullptr);
    if (rt) {
      const nbt::Tag *val = rt->data.get("tag");
      B5_CHECK(val != nullptr && val->isString() &&
               val->asStringView() == "custom_marker");
    }
  }

  // 6. minecraft:mannequin
  {
    auto ent = createEntityById(world, "minecraft:mannequin", Vec3{6, 64, 1});
    auto *mq = dynamic_cast<MannequinEntity *>(ent.get());
    B5_CHECK(mq != nullptr);
    mq->setPose(Pose::Crouching);
    mq->setProfile(ProfileValue{"Steve", EntityUuid{10, 20, 30, 40}});
    mq->setDescription("Shopkeeper");
    mq->setImmovable(true);
    mq->setHideDescription(true);
    mq->setMainHand(MannequinEntity::kMainHandLeft);
    mq->tick(world);
    auto rt = roundTrip<MannequinEntity>(world, *mq);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->pose() == Pose::Crouching);
      B5_CHECK(rt->profile().name.has_value() && *rt->profile().name == "Steve");
      B5_CHECK(rt->immovable());
      B5_CHECK(rt->hideDescription());
      B5_CHECK(rt->mainHand() == MannequinEntity::kMainHandLeft);
    }
  }

  // 7. minecraft:ominous_item_spawner
  {
    auto ent = createEntityById(world, "minecraft:ominous_item_spawner",
                                Vec3{7, 65, 1});
    auto *ois = dynamic_cast<OminousItemSpawnerEntity *>(ent.get());
    B5_CHECK(ois != nullptr);
    ois->setItem(ItemStack(Items::GOLDEN_APPLE, 1));
    ois->spawnItemAfterTicks = 2;
    auto rt = roundTrip<OminousItemSpawnerEntity>(world, *ois);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->item().is(Items::GOLDEN_APPLE));
      B5_CHECK(rt->spawnItemAfterTicks == 2);
      world.addEntity(rt);
      world.tick();
      world.tick();
      B5_CHECK(rt->isRemoved());
      bool foundSpawnedItem = false;
      for (Entity *e : world.entitiesIn(Aabb{5, 63, -1, 9, 68, 3})) {
        if (auto *ie = dynamic_cast<ItemEntity *>(e);
            ie && ie->item.is(Items::GOLDEN_APPLE)) {
          foundSpawnedItem = true;
        }
      }
      B5_CHECK(foundSpawnedItem);
    }
  }

  // 8. minecraft:painting
  {
    world.setBlock(Pos{10, 65, 10}, Blocks::STONE.defaultState());
    world.setBlock(Pos{11, 65, 10}, Blocks::STONE.defaultState());
    auto ent = createEntityById(world, "minecraft:painting", Vec3{10, 65, 11});
    auto *pt = dynamic_cast<PaintingEntity *>(ent.get());
    B5_CHECK(pt != nullptr);
    pt->setVariant("minecraft:aztec");
    B5_CHECK(pt->variant() == "minecraft:aztec");
    B5_CHECK(pt->survives(world));
    auto rt = roundTrip<PaintingEntity>(world, *pt);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->variant() == "minecraft:aztec");
      B5_CHECK(rt->attachDirection() == Direction::South);
    }
    B5_CHECK(pt->hurtServer(world, DamageSource::fromKind(DamageKind::Generic),
                            1.0f));
    B5_CHECK(pt->isRemoved());
  }

  // 9. minecraft:leash_knot
  {
    world.setBlock(Pos{12, 64, 12}, Blocks::OAK_FENCE.defaultState());
    auto ent =
        createEntityById(world, "minecraft:leash_knot", Vec3{12.5, 64.5, 12.5});
    auto *lk = dynamic_cast<LeashFenceKnotEntity *>(ent.get());
    B5_CHECK(lk != nullptr);
    B5_CHECK(lk->survives(world));
    auto rt = roundTrip<LeashFenceKnotEntity>(world, *lk);
    B5_CHECK(rt != nullptr);
    world.addEntity(ent);
    auto pig = createMob(world, "minecraft:pig");
    B5_CHECK(pig != nullptr);
    pig->setPos(Vec3{13, 64, 12});
    world.addEntity(pig);
    pig->setLeashedTo(*lk);
    auto player = std::make_shared<ServerPlayer>(world);
    player->uuid = EntityUuid{99, 88, 77, 66};
    player->creative = false;
    player->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::SHEARS, 1));
    B5_CHECK(lk->interact(world, *player));
    B5_CHECK(!pig->isLeashed());
  }

  // 10. minecraft:eye_of_ender
  {
    auto ent = createEntityById(world, "minecraft:eye_of_ender", Vec3{1, 66, 1});
    auto *eye = dynamic_cast<EyeOfEnderEntity *>(ent.get());
    B5_CHECK(eye != nullptr);
    eye->setItem(ItemStack(Items::ENDER_EYE, 1));
    eye->signalTo(world, Vec3{50, 64, 50});
    eye->setSurviveAfterDeath(true);
    auto rt = roundTrip<EyeOfEnderEntity>(world, *eye);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->item().is(Items::ENDER_EYE));
    }
    for (int i = 0; i <= EyeOfEnderEntity::kMaxLifeTicks + 2 && !eye->isRemoved();
         ++i) {
      eye->tick(world);
    }
    B5_CHECK(eye->isRemoved());
  }

  // 11. minecraft:llama_spit
  {
    auto llama = std::dynamic_pointer_cast<Llama>(createMob(world, "minecraft:llama"));
    B5_CHECK(llama != nullptr);
    llama->setPos(Vec3{0, 64, 0});
    world.addEntity(llama);

    auto target = createMob(world, "minecraft:zombie");
    B5_CHECK(target != nullptr);
    target->setPos(Vec3{0.0, 64.0, 2.0});
    const float hpBefore = target->health();
    world.addEntity(target);

    auto ent = createEntityById(world, "minecraft:llama_spit", Vec3{0, 65, 0.5});
    auto *spit = dynamic_cast<LlamaSpitEntity *>(ent.get());
    B5_CHECK(spit != nullptr);
    spit->setOwner(llama.get());
    spit->shoot(world, 0.0, 0.0, 1.0, 1.5f, 0.0f);
    world.addEntity(ent);
    for (int i = 0; i < 10 && !spit->isRemoved(); ++i) {
      spit->tick(world);
    }
    B5_CHECK(target->health() < hpBefore);
    auto rt = roundTrip<LlamaSpitEntity>(world, *spit);
    B5_CHECK(rt != nullptr);
  }

  // 12. minecraft:spawner_minecart
  {
    auto ent =
        createEntityById(world, "minecraft:spawner_minecart", Vec3{15, 64, 15});
    auto *ms = dynamic_cast<MinecartSpawnerEntity *>(ent.get());
    B5_CHECK(ms != nullptr);
    ms->setEntityId("minecraft:pig");
    ms->spawnDelay = 0;
    ms->minSpawnDelay = 10;
    ms->maxSpawnDelay = 20;
    ms->spawnCount = 1;
    ms->maxNearbyEntities = 6;
    ms->requiredPlayerRange = 16;
    ms->spawnRange = 2;
    auto rt = roundTrip<MinecartSpawnerEntity>(world, *ms);
    B5_CHECK(rt != nullptr);
    if (rt) {
      B5_CHECK(rt->entityId() == "minecraft:pig");
      B5_CHECK(rt->spawnDelay == 0);
      B5_CHECK(rt->minSpawnDelay == 10);
      B5_CHECK(rt->maxSpawnDelay == 20);
      B5_CHECK(rt->spawnCount == 1);
      B5_CHECK(rt->spawnRange == 2);
      auto player = std::make_shared<ServerPlayer>(world);
      player->setPos(Vec3{15, 64, 16});
      world.addEntity(player);
      world.addEntity(rt);
      rt->tick(world);
      bool spawnedPig = false;
      for (Entity *e : world.entitiesIn(Aabb{10, 60, 10, 20, 70, 20})) {
        if (e->typeName() == "minecraft:pig")
          spawnedPig = true;
      }
      B5_CHECK(spawnedPig);
    }
  }
}

void testWired11Mobs() {
  World world;
  buildFlatFloor(world, 63, -20, 40, -20, 40, Blocks::GRASS_BLOCK.defaultState());

  auto assertFactoryType = [&](std::string_view id, auto checkPtr) {
    auto m1 = createMob(world, id);
    auto m2 = createEntityById(world, id, Vec3{0, 64, 0});
    B5_CHECK(m1 != nullptr && m2 != nullptr);
    B5_CHECK(checkPtr(m1.get()));
    B5_CHECK(checkPtr(m2.get()));
    return m1;
  };

  // 1. Horse
  {
    auto m = assertFactoryType("minecraft:horse", [](Entity *e) {
      return dynamic_cast<Horse *>(e) != nullptr;
    });
    auto *horse = dynamic_cast<Horse *>(m.get());
    horse->setVariantAndMarkings(Horse::Variant::Black,
                                 Horse::Markings::WhiteDots);
    auto rt = roundTrip<Horse>(world, *horse);
    B5_CHECK(rt != nullptr && rt->variant() == Horse::Variant::Black &&
             rt->markings() == Horse::Markings::WhiteDots);
    auto donkey =
        std::dynamic_pointer_cast<Donkey>(createMob(world, "minecraft:donkey"));
    horse->setTamed(true);
    donkey->setTamed(true);
    horse->setInLove(world, nullptr);
    donkey->setInLove(world, nullptr);
    B5_CHECK(horse->canMate(*donkey));
    auto mule = horse->getBreedOffspring(world, *donkey);
    B5_CHECK(dynamic_cast<Mule *>(mule.get()) != nullptr);
  }

  // 2. Donkey
  {
    auto m = assertFactoryType("minecraft:donkey", [](Entity *e) {
      return dynamic_cast<Donkey *>(e) != nullptr;
    });
    auto *donkey = dynamic_cast<Donkey *>(m.get());
    donkey->setChest(true);
    auto rt = roundTrip<Donkey>(world, *donkey);
    B5_CHECK(rt != nullptr && rt->hasChest());
  }

  // 3. Camel
  {
    world.tick();
    auto m = assertFactoryType("minecraft:camel", [](Entity *e) {
      return dynamic_cast<Camel *>(e) != nullptr;
    });
    auto *camel = dynamic_cast<Camel *>(m.get());
    camel->sitDown(world);
    B5_CHECK(camel->isCamelSitting());
    auto rt = roundTrip<Camel>(world, *camel);
    B5_CHECK(rt != nullptr && rt->isCamelSitting());
    auto p1 = std::make_shared<ServerPlayer>(world);
    auto p2 = std::make_shared<ServerPlayer>(world);
    B5_CHECK(camel->canAddPassenger(*p1));
    p1->startRiding(*camel, true, false);
    B5_CHECK(camel->canAddPassenger(*p2));
  }

  // 4. Llama
  {
    auto m = assertFactoryType("minecraft:llama", [](Entity *e) {
      return dynamic_cast<Llama *>(e) != nullptr &&
             dynamic_cast<TraderLlama *>(e) == nullptr;
    });
    auto *llama = dynamic_cast<Llama *>(m.get());
    llama->setStrength(4);
    llama->setVariant(Llama::Variant::Gray);
    auto rt = roundTrip<Llama>(world, *llama);
    B5_CHECK(rt != nullptr && rt->strength() == 4 &&
             rt->variant() == Llama::Variant::Gray);
    auto target = createMob(world, "minecraft:wolf");
    target->setPos(Vec3{5, 64, 0});
    llama->performRangedAttack(world, *target, 1.0f);
    B5_CHECK(llama->didSpit());
  }

  // 5. TraderLlama
  {
    auto m = assertFactoryType("minecraft:trader_llama", [](Entity *e) {
      return dynamic_cast<TraderLlama *>(e) != nullptr;
    });
    auto *tl = dynamic_cast<TraderLlama *>(m.get());
    tl->setTraderDespawnDelay(2);
    auto rt = roundTrip<TraderLlama>(world, *tl);
    B5_CHECK(rt != nullptr && rt->traderDespawnDelay() == 2 &&
             rt->isTraderLlama());
    tl->aiStep(world);
    tl->aiStep(world);
    B5_CHECK(tl->isRemoved());
  }

  // 6. ZombieHorse
  {
    auto m = assertFactoryType("minecraft:zombie_horse", [](Entity *e) {
      return dynamic_cast<ZombieHorse *>(e) != nullptr;
    });
    auto *zh = dynamic_cast<ZombieHorse *>(m.get());
    B5_CHECK(zh->isInvertedHealAndHarm());
    zh->setPos(Vec3{10, 64, 10});
    world.addEntity(m);
    zh->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Natural);
    B5_CHECK(zh->isVehicle());
    auto rt = roundTrip<ZombieHorse>(world, *zh);
    B5_CHECK(rt != nullptr);
  }

  // 7. Panda
  {
    auto m = assertFactoryType("minecraft:panda", [](Entity *e) {
      return dynamic_cast<Panda *>(e) != nullptr;
    });
    auto *panda = dynamic_cast<Panda *>(m.get());
    panda->setMainGene(Panda::Gene::Weak);
    panda->setHiddenGene(Panda::Gene::Weak);
    panda->applyGeneAttributes();
    B5_CHECK(panda->isWeak());
    B5_CHECK(std::abs(panda->maxHealth() - 10.0f) < 1e-4f);
    panda->setMainGene(Panda::Gene::Brown);
    panda->setHiddenGene(Panda::Gene::Brown);
    auto rt = roundTrip<Panda>(world, *panda);
    B5_CHECK(rt != nullptr && rt->isBrown());
  }

  // 8. PolarBear
  {
    auto m = assertFactoryType("minecraft:polar_bear", [](Entity *e) {
      return dynamic_cast<PolarBear *>(e) != nullptr;
    });
    auto *bear = dynamic_cast<PolarBear *>(m.get());
    auto attacker = std::make_shared<ServerPlayer>(world);
    attacker->creative = false;
    attacker->uuid = EntityUuid{7, 8, 9, 10};
    bear->hurtServer(world,
                     DamageSource::fromKind(DamageKind::PlayerAttack,
                                            attacker.get(), attacker.get()),
                     1.0f);
    B5_CHECK(bear->isAngry());
    auto rt = roundTrip<PolarBear>(world, *bear);
    B5_CHECK(rt != nullptr && rt->isAngry());
  }

  // 9. Turtle
  {
    auto m = assertFactoryType("minecraft:turtle", [](Entity *e) {
      return dynamic_cast<Turtle *>(e) != nullptr;
    });
    auto *turtle = dynamic_cast<Turtle *>(m.get());
    turtle->setHomePos(Pos{5, 64, 5});
    turtle->setHasEgg(true);
    B5_CHECK(!turtle->isPushedByFluid());
    auto rt = roundTrip<Turtle>(world, *turtle);
    const Pos expectedHome{5, 64, 5};
    B5_CHECK(rt != nullptr && rt->homePos() == expectedHome && rt->hasEgg());
    world.setBlock(Pos{5, 63, 5}, Blocks::SAND.defaultState());
    world.setBlock(Pos{5, 64, 5}, Blocks::AIR.defaultState());
    turtle->setPos(Vec3{5.5, 64.0, 5.5});
    for (int i = 0; i < 205; ++i)
      turtle->aiStep(world);
    B5_CHECK(world.getBlock(Pos{5, 64, 5}).is(Blocks::TURTLE_EGG));
    B5_CHECK(!turtle->hasEgg());
  }

  // 10. Axolotl
  {
    auto m = assertFactoryType("minecraft:axolotl", [](Entity *e) {
      return dynamic_cast<Axolotl *>(e) != nullptr;
    });
    auto *ax = dynamic_cast<Axolotl *>(m.get());
    ax->setVariant(Axolotl::Variant::Blue);
    ax->setFromBucket(true);
    B5_CHECK(ax->maxAirSupply() == 6000);
    auto rt = roundTrip<Axolotl>(world, *ax);
    B5_CHECK(rt != nullptr && rt->variant() == Axolotl::Variant::Blue &&
             rt->fromBucket());
    auto sp = std::make_shared<ServerPlayer>(world);
    sp->creative = false;
    sp->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::WATER_BUCKET, 1));
    B5_CHECK(ax->interact(world, *sp));
    B5_CHECK(sp->getItemBySlot(EquipmentSlot::MainHand)
                 .is(Items::AXOLOTL_BUCKET));
    B5_CHECK(ax->isRemoved());
  }

  // 11. Nautilus
  {
    auto m = assertFactoryType("minecraft:nautilus", [](Entity *e) {
      return dynamic_cast<Nautilus *>(e) != nullptr;
    });
    auto *naut = dynamic_cast<Nautilus *>(m.get());
    naut->setTamed(true);
    B5_CHECK(naut->maxAirSupply() == 300);
    auto rt = roundTrip<Nautilus>(world, *naut);
    B5_CHECK(rt != nullptr && rt->isTamed());
    auto baby = naut->getBreedOffspring(world, *naut);
    auto *babyNaut = dynamic_cast<Nautilus *>(baby.get());
    B5_CHECK(babyNaut != nullptr && babyNaut->isTamed());
  }
}

void testUpgraded6MobAis() {
  World world;
  buildFlatFloor(world, 63, -20, 40, -20, 40, Blocks::STONE.defaultState());

  // 1. Drowned trident throw
  {
    auto drowned =
        std::dynamic_pointer_cast<Drowned>(createMob(world, "minecraft:drowned"));
    B5_CHECK(drowned != nullptr);
    drowned->setPos(Vec3{0, 64, 0});
    drowned->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::TRIDENT, 1));
    world.addEntity(drowned);
    auto sp = std::make_shared<ServerPlayer>(world);
    sp->setPos(Vec3{0, 64, 6});
    world.addEntity(sp);
    drowned->performRangedAttack(world, *sp, 1.0f);
    bool foundTrident = false;
    for (Entity *e : world.entitiesIn(Aabb{-5, 60, -5, 10, 70, 10})) {
      if (dynamic_cast<ThrownTrident *>(e) != nullptr)
        foundTrident = true;
    }
    B5_CHECK(foundTrident);
  }

  // 2. Dolphin cod feed + Dolphin's Grace + drying out
  {
    auto dolphin =
        std::dynamic_pointer_cast<Dolphin>(createMob(world, "minecraft:dolphin"));
    B5_CHECK(dolphin != nullptr);
    dolphin->setPos(Vec3{10, 64, 10});
    world.addEntity(dolphin);
    auto sp = std::make_shared<ServerPlayer>(world);
    sp->creative = false;
    sp->setPos(Vec3{10, 64, 12});
    sp->setSwimming(true);
    sp->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::COD, 2));
    world.addEntity(sp);
    auto otherSwimmer = std::make_shared<ServerPlayer>(world);
    otherSwimmer->creative = false;
    otherSwimmer->setPos(Vec3{10, 64, 14});
    otherSwimmer->setSwimming(true);
    world.addEntity(otherSwimmer);

    dolphin->aiStep(world);
    const auto *grace = sp->getEffect(MobEffectId::DolphinsGrace);
    B5_CHECK(grace && grace->duration == 100);
    B5_CHECK(!otherSwimmer->hasEffect(MobEffectId::DolphinsGrace));

    sp->setPos(Vec3{10, 64, 22});
    sp->removeEffect(MobEffectId::DolphinsGrace);
    world.random.setSeed(1); // First nextInt(6) is nonzero.
    dolphin->aiStep(world);
    B5_CHECK(!sp->hasEffect(MobEffectId::DolphinsGrace));
    world.random.setSeed(0); // First nextInt(6) is zero.
    dolphin->aiStep(world);
    B5_CHECK(sp->hasEffect(MobEffectId::DolphinsGrace));
    B5_CHECK(!otherSwimmer->hasEffect(MobEffectId::DolphinsGrace));
    sp->setSwimming(false);
    dolphin->aiStep(world);
    B5_CHECK(otherSwimmer->hasEffect(MobEffectId::DolphinsGrace));

    B5_CHECK(dolphin->interact(world, *sp));
    B5_CHECK(dolphin->gotFish());
    B5_CHECK(sp->getItemBySlot(EquipmentSlot::MainHand).count == 1);
    dolphin->setMoistnessLevel(1);
    const float hpBefore = dolphin->health();
    dolphin->tick(world);
    B5_CHECK(dolphin->health() < hpBefore);
  }

  // 3. Fox sleeping/sitting/crouching/Trusted + picking up food
  {
    auto fox = std::dynamic_pointer_cast<Fox>(createMob(world, "minecraft:fox"));
    B5_CHECK(fox != nullptr);
    fox->setPos(Vec3{20, 64, 20});
    fox->setSitting(true);
    fox->setIsCrouching(true);
    fox->setSleeping(false);
    fox->addTrustedUuid(EntityUuid{11, 22, 33, 44});
    auto rt = roundTrip<Fox>(world, *fox);
    B5_CHECK(rt != nullptr && rt->isSitting() && rt->isCrouching() &&
             rt->trusts(EntityUuid{11, 22, 33, 44}));

    auto berry = std::make_shared<ItemEntity>(world, Vec3{20.5, 64, 20.5},
                                              ItemStack(Items::SWEET_BERRIES, 1));
    berry->pickupDelay = 0;
    world.addEntity(berry);
    fox->aiStep(world);
    B5_CHECK(fox->getItemBySlot(EquipmentSlot::MainHand)
                 .is(Items::SWEET_BERRIES));
    B5_CHECK(berry->isRemoved());
  }

  // 4. Goat milking + ram knockback + horn drop
  {
    auto goat = std::dynamic_pointer_cast<Goat>(createMob(world, "minecraft:goat"));
    B5_CHECK(goat != nullptr);
    goat->setPos(Vec3{30, 64, 30});
    goat->uuid = {1, 2, 3, 4};
    world.addEntity(goat);
    auto sp = std::make_shared<ServerPlayer>(world);
    sp->creative = false;
    sp->setPos(Vec3{30, 64, 32});
    sp->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::BUCKET, 1));
    B5_CHECK(goat->interact(world, *sp));
    B5_CHECK(sp->getItemBySlot(EquipmentSlot::MainHand).is(Items::MILK_BUCKET));
    const float hpBefore = sp->health();
    B5_CHECK(goat->ramTarget(world, *sp));
    B5_CHECK(sp->health() < hpBefore);
    B5_CHECK(goat->ramCooldown() > 0);
    world.setBlock(Pos{31, 64, 30}, Blocks::STONE.defaultState());
    B5_CHECK(goat->ramBlock(world, Pos{31, 64, 30}));
    B5_CHECK(!goat->hasLeftHorn() || !goat->hasRightHorn());
    B5_CHECK(goat->dropHorn(world));
    B5_CHECK(!goat->dropHorn(world));
    int regularHorns = 0;
    for (Entity *e : world.entitiesIn(Aabb{28, 62, 28, 33, 67, 33})) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e);
          ie && ie->item.is(Items::GOAT_HORN)) {
        ++regularHorns;
        B5_CHECK(ie->item.components &&
                 ie->item.components->get<ComponentId::Instrument>() &&
                 *ie->item.components->get<ComponentId::Instrument>() ==
                     "minecraft:seek_goat_horn");
      }
    }
    B5_CHECK(regularHorns == 2);

    Goat screamingGoat;
    screamingGoat.uuid = goat->uuid;
    screamingGoat.setScreamingGoat(true);
    screamingGoat.setPos(Vec3{36, 64, 30});
    B5_CHECK(screamingGoat.dropHorn(world));
    int screamingHorns = 0;
    for (Entity *e : world.entitiesIn(Aabb{35, 63, 29, 37, 66, 31})) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e);
          ie && ie->item.is(Items::GOAT_HORN)) {
        ++screamingHorns;
        B5_CHECK(ie->item.components &&
                 ie->item.components->get<ComponentId::Instrument>() &&
                 *ie->item.components->get<ComponentId::Instrument>() ==
                     "minecraft:yearn_goat_horn");
      }
    }
    B5_CHECK(screamingHorns == 1);
  }

  // 5. Armadillo scared/rolled-up, damage reduction, scute_time shed, brush
  {
    auto arm =
        std::dynamic_pointer_cast<Armadillo>(createMob(world, "minecraft:armadillo"));
    B5_CHECK(arm != nullptr);
    arm->setPos(Vec3{-10, 64, -10});
    arm->setScuteTime(1);
    world.addEntity(arm);
    auto sp = std::make_shared<ServerPlayer>(world);
    sp->creative = false;
    sp->setPos(Vec3{-9, 64, -10});
    sp->setSprinting(true);
    world.addEntity(sp);
    for (int i = 0; i < 12; ++i)
      arm->aiStep(world);
    B5_CHECK(arm->state() == Armadillo::ArmadilloState::Scared);
    const float dmgBefore = arm->health();
    arm->hurtServer(world, DamageSource::fromKind(DamageKind::Generic), 5.0f);
    B5_CHECK(std::abs((dmgBefore - arm->health()) - 2.0f) < 1e-4f);

    sp->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::BRUSH, 1));
    B5_CHECK(arm->interact(world, *sp));
    B5_CHECK(sp->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 16);
    int scuteCount = 0;
    for (Entity *e : world.entitiesIn(Aabb{-13, 62, -13, -7, 67, -7})) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e);
          ie && ie->item.is(Items::ARMADILLO_SCUTE))
        ++scuteCount;
    }
    B5_CHECK(scuteCount >= 2);

    const auto cactus = DamageSource::fromKind(DamageKind::Cactus);
    B5_CHECK(!arm->hurtServer(world, cactus, 3.0f));
    B5_CHECK(arm->isScared());
    B5_CHECK(arm->hurtServer(world, cactus, 7.0f));
    B5_CHECK(arm->state() == Armadillo::ArmadilloState::Idle);
  }

  // 6. Frog eating tiny Slime & tiny MagmaCube (variant froglights)
  {
    auto frog = std::dynamic_pointer_cast<Frog>(createMob(world, "minecraft:frog"));
    B5_CHECK(frog != nullptr);
    frog->setVariantId(Frog::kVariantCold);
    frog->setPos(Vec3{0, 64, -10});
    world.addEntity(frog);

    auto slime =
        std::dynamic_pointer_cast<Slime>(createMob(world, "minecraft:slime"));
    B5_CHECK(slime != nullptr);
    slime->setSize(1, true);
    slime->setPos(Vec3{0.5, 64, -10});
    world.addEntity(slime);
    B5_CHECK(Frog::canEat(*slime));
    // An edible custom slime with enough health survives one tongue attack.
    slime->attributes().setBaseValue(AttributeId::MaxHealth, 30.0);
    slime->setHealth(30.0f);
    B5_CHECK(frog->eatEntity(world, *slime));
    B5_CHECK(slime->isAlive() && slime->health() == 20.0f);

    slime->invulnerableTime = 0;
    slime->setSize(1, true);
    B5_CHECK(frog->eatEntity(world, *slime));
    B5_CHECK(slime->isRemoved());

    auto magma = std::dynamic_pointer_cast<Slime>(
        createMob(world, "minecraft:magma_cube"));
    B5_CHECK(magma != nullptr);
    magma->setSize(1, true);
    magma->setPos(Vec3{0.5, 64, -10});
    world.addEntity(magma);
    B5_CHECK(Frog::canEat(*magma));
    B5_CHECK(frog->eatEntity(world, *magma));
    B5_CHECK(magma->isRemoved());

    bool foundSlimeBall = false;
    bool foundVerdant = false;
    for (Entity *e : world.entitiesIn(Aabb{-3, 62, -13, 3, 67, -7})) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e)) {
        if (ie->item.is(Items::SLIME_BALL))
          foundSlimeBall = true;
        if (ie->item.is(Items::VERDANT_FROGLIGHT))
          foundVerdant = true;
      }
    }
    B5_CHECK(foundSlimeBall);
    B5_CHECK(foundVerdant);
  }
}

int countNearbyItems(World &world, const Item &item) {
  int count = 0;
  for (auto *entity : world.entitiesIn(Aabb{0, 60, 0, 16, 70, 16})) {
    auto *drop = dynamic_cast<ItemEntity *>(entity);
    if (drop && !drop->isRemoved() && drop->item.is(item))
      count += drop->item.count;
  }
  return count;
}

void testFoxBerryGoal() {
  {
    World world;
    buildFlatFloor(world, 63, 0, 15, 0, 15, Blocks::DIRT.defaultState());
    world.rules.mobGriefing = true;
    world.rules.blockDrops = true;
    const Pos pos{9, 64, 8};
    const auto bush = Blocks::SWEET_BERRY_BUSH.defaultState();
    world.setBlock(pos, bush.with(PropertyKind::Age, 2), 2);
    auto fox = std::dynamic_pointer_cast<Fox>(createMob(world, "minecraft:fox"));
    fox->setPos(Vec3{8.5, 64, 8.5});
    fox->setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::STICK, 1));
    fox->setSleeping(true);
    fox->setSitting(true);
    world.addEntity(fox);
    // Keep the stand position fixed to isolate the sleep and distance gates.
    auto &goals = fox->goalSelector();
    goals.tick(world);
    B5_CHECK(fox->isSitting());
    fox->setSleeping(false);
    fox->setPos(Vec3{6.5, 64, 8.5});
    for (int i = 0; i < 45; ++i)
      goals.tick(world);
    B5_CHECK(!fox->isSitting());
    B5_CHECK(world.getBlock(pos) == bush.with(PropertyKind::Age, 2));
    fox->setPos(Vec3{8.5, 64, 8.5});
    for (int i = 0; i < 42; ++i)
      goals.tick(world);
    B5_CHECK(world.getBlock(pos) == bush.with(PropertyKind::Age, 1));
    B5_CHECK(fox->getItemBySlot(EquipmentSlot::MainHand).is(Items::STICK));
    const int dropped = countNearbyItems(world, Items::SWEET_BERRIES);
    B5_CHECK(dropped == 1 || dropped == 2);
  }
  for (const auto *plant : {&Blocks::SWEET_BERRY_BUSH, &Blocks::CAVE_VINES,
                            &Blocks::CAVE_VINES_PLANT}) {
    World world;
    buildFlatFloor(world, 63, 0, 15, 0, 15, Blocks::DIRT.defaultState());
    const Pos pos{9, 64, 8};
    const bool bush = plant == &Blocks::SWEET_BERRY_BUSH;
    if (!bush) {
      auto loot = std::make_shared<LootTableRegistry>();
      std::string error;
      B5_CHECK(loot->loadSingleJson("minecraft:harvest/cave_vine",
          R"({"type":"minecraft:block_interact","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:glow_berries"}]}]})",
          error));
      world.setLootTables(loot);
      world.setBlock(Pos{9, 65, 8}, Blocks::STONE.defaultState());
    }
    const auto ripe = bush ? plant->defaultState().with(PropertyKind::Age, 3)
                           : plant->defaultState().with("berries", "true");
    world.setBlock(pos, ripe, 2);
    auto fox = std::dynamic_pointer_cast<Fox>(createMob(world, "minecraft:fox"));
    fox->setPos(Vec3{8.5, 64, 8.5});
    fox->setSitting(true);
    fox->onGround = true;
    world.addEntity(fox);
    world.rules.mobGriefing = bush;
    world.rules.blockDrops = plant != &Blocks::CAVE_VINES_PLANT;
    // The first tick reaches the target, then 40 waits precede harvesting.
    for (int i = 0; i < 41; ++i)
      fox->tick(world);
    B5_CHECK(!fox->isSitting());
    B5_CHECK(world.getBlock(pos) == ripe);
    if (!bush) {
      fox->tick(world);
      B5_CHECK(world.getBlock(pos) == ripe);
      B5_CHECK(countNearbyItems(world, Items::GLOW_BERRIES) == 0);
      world.rules.mobGriefing = true;
    }
    fox->tick(world);
    if (bush) {
      B5_CHECK(world.getBlock(pos) == ripe.with(PropertyKind::Age, 1));
      B5_CHECK(fox->getItemBySlot(EquipmentSlot::MainHand).is(Items::SWEET_BERRIES));
      const int dropped = countNearbyItems(world, Items::SWEET_BERRIES);
      B5_CHECK(dropped == 1 || dropped == 2);
    } else {
      B5_CHECK(world.getBlock(pos) == ripe.with("berries", "false"));
      B5_CHECK(fox->getItemBySlot(EquipmentSlot::MainHand).empty());
      B5_CHECK(countNearbyItems(world, Items::GLOW_BERRIES) ==
               (world.rules.blockDrops ? 1 : 0));
    }
  }
}

void testPandaSneezeGoal() {
  World world;
  buildFlatFloor(world, 63, 0, 15, 0, 15, Blocks::STONE.defaultState());
  auto loot = std::make_shared<LootTableRegistry>();
  std::string error;
  // A guaranteed, non-vanilla gift distinguishes table dispatch from a
  // hard-coded slime ball roll without relying on a rare drop.
  B5_CHECK(loot->loadSingleJson("minecraft:gameplay/panda_sneeze",
      R"({"type":"minecraft:gift","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:emerald"}]}]})",
      error));
  world.setLootTables(loot);
  auto baby = std::dynamic_pointer_cast<Panda>(createMob(world, "minecraft:panda"));
  baby->setAge(-24000);
  baby->setMainGene(Panda::Gene::Weak);
  baby->setHiddenGene(Panda::Gene::Weak);
  baby->setPos(Vec3{8.5, 64, 8.5});
  world.addEntity(baby);
  baby->getRandom().setSeed(42);
  world.random.setSeed(42);
  world.rules.mobDrops = true;
  // Run the actual Mob selector, without injecting the sneeze flag.
  for (int i = 0; i < 10000 && !baby->isSneezing(); ++i) {
    baby->setPos(Vec3{8.5, 64, 8.5});
    baby->deltaMovement = {};
    baby->onGround = true;
    baby->tick(world);
  }
  B5_CHECK(baby->isSneezing() && baby->sneezeCounter() == 1);
  auto adult = std::dynamic_pointer_cast<Panda>(createMob(world, "minecraft:panda"));
  adult->setPos(Vec3{11.5, 64, 8.5});
  world.addEntity(adult);
  adult->onGround = true;
  auto sitting = std::dynamic_pointer_cast<Panda>(createMob(world, "minecraft:panda"));
  sitting->setPos(Vec3{5.5, 64, 8.5});
  world.addEntity(sitting);
  sitting->onGround = true;
  sitting->sit(true);
  for (int i = 0; i < 19; ++i)
    baby->tick(world);
  B5_CHECK(baby->isSneezing() && baby->sneezeCounter() == 20);
  B5_CHECK(adult->deltaMovement.y == 0.0);
  B5_CHECK(countNearbyItems(world, Items::EMERALD) == 0);
  baby->tick(world);
  B5_CHECK(!baby->isSneezing() && baby->sneezeCounter() == 0);
  B5_CHECK(adult->deltaMovement.y > 0.0);
  B5_CHECK(sitting->deltaMovement.y == 0.0);
  B5_CHECK(countNearbyItems(world, Items::EMERALD) == 1);
  world.rules.mobDrops = false;
  adult->deltaMovement = {};
  baby->sneeze(true);
  baby->setSneezeCounter(20);
  baby->tick(world);
  B5_CHECK(adult->deltaMovement.y > 0.0);
  B5_CHECK(countNearbyItems(world, Items::EMERALD) == 1);
}

void testParrotAndSniffer() {
  World world;
  buildFlatFloor(world, 63, -4, 4, -4, 4, Blocks::GRASS_BLOCK.defaultState());

  ServerPlayer owner(world);
  Parrot parrot;
  parrot.tame(owner);
  parrot.onGround = false;
  B5_CHECK(!parrot.interact(world, owner));
  B5_CHECK(!parrot.isOrderedToSit());
  parrot.onGround = true;
  B5_CHECK(parrot.interact(world, owner));
  B5_CHECK(parrot.isOrderedToSit());

  Sniffer sniffer;
  sniffer.setPos(Vec3{0.5, 64.0, 0.5});
  sniffer.onGround = true;
  B5_CHECK(sniffer.canDig(world));
  const Pos raisedDigSite{0, 70, 2};
  B5_CHECK(world.setBlock(raisedDigSite, Blocks::GRASS_BLOCK.defaultState()));
  B5_CHECK(!sniffer.canDigAt(world, raisedDigSite));

  world.worldBorder().setSize(2.0);
  B5_CHECK(!sniffer.canDig(world));
  world.worldBorder().setCenter(50.0, 50.0);
  B5_CHECK(!sniffer.calculateDigPosition(world));
}

void testAquaticInteractions() {
  World world;
  world.difficulty = Difficulty::Normal;
  buildFlatFloor(world, 63, 0, 4, 0, 4, Blocks::STONE.defaultState());

  ServerPlayer feeder(world);
  feeder.creative = false;
  feeder.setItemSlot(EquipmentSlot::MainHand,
                     ItemStack(Items::GOLDEN_DANDELION, 2));
  Tadpole tadpole;
  tadpole.setNoAi(true);
  tadpole.setTadpoleAge(&world, 100);
  B5_CHECK(tadpole.interact(world, feeder));
  B5_CHECK(tadpole.isAgeLocked() && tadpole.isPersistenceRequired());
  B5_CHECK(tadpole.tadpoleAge() == 0);
  B5_CHECK(!tadpole.interact(world, feeder));
  for (int i = 0; i < 39; ++i)
    tadpole.aiStep(world);
  B5_CHECK(!tadpole.interact(world, feeder));
  B5_CHECK(tadpole.isAgeLocked() && tadpole.tadpoleAge() == 0);
  B5_CHECK(feeder.getItemBySlot(EquipmentSlot::MainHand).count == 1);
  tadpole.aiStep(world);
  B5_CHECK(tadpole.interact(world, feeder));
  B5_CHECK(!tadpole.isAgeLocked());
  B5_CHECK(feeder.getItemBySlot(EquipmentSlot::MainHand).empty());

  auto player = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64, 2.5});
  player->creative = false;
  world.addEntity(player);
  auto cod = createMob(world, "minecraft:cod");
  cod->setPos(player->position);
  world.addEntity(cod);
  auto pig = createMob(world, "minecraft:pig");
  pig->setPos(player->position);
  world.addEntity(pig);
  Pufferfish pufferfish;
  pufferfish.setPos(player->position);
  pufferfish.setNoAi(true);
  pufferfish.setPuffState(Pufferfish::kStateFull);
  pufferfish.aiStep(world);
  B5_CHECK(pig->health() < pig->maxHealth() &&
           pig->hasEffect(MobEffectId::Poison));
  B5_CHECK(cod->health() == cod->maxHealth());
  B5_CHECK(player->health() == player->maxHealth());
  pufferfish.playerTouch(world, *player);
  const auto *poison = player->getEffect(MobEffectId::Poison);
  B5_CHECK(player->health() < player->maxHealth());
  B5_CHECK(poison && poison->duration == 120);
}

void testGolemEventsAndSounds() {
  World world;
  buildFlatFloor(world, 63, 0, 4, 0, 4, Blocks::STONE.defaultState());
  ServerPlayer player(world);
  player.creative = false;
  SnowGolem snowGolem;
  snowGolem.setPos(Vec3{1.5, 64.0, 1.5});
  snowGolem.setNoAi(true);
  int snowPlacements = 0;
  int shearEvents = 0;
  world.observers().gameEventObserver =
      [&](GameEventId event, Vec3 pos, const GameEventContext &context) {
        if (event == GameEventId::BlockPlace) {
          ++snowPlacements;
          B5_CHECK(context.sourceEntity == &snowGolem);
          B5_CHECK(context.affectedState &&
                   context.affectedState->is(Blocks::SNOW));
          B5_CHECK(pos.x == 1.5 && pos.y == 64.5 && pos.z == 1.5);
          B5_CHECK(world.getBlock(Pos{1, 64, 1}).is(Blocks::SNOW));
        } else if (event == GameEventId::Shear) {
          ++shearEvents;
          B5_CHECK(context.sourceEntity == &player);
          B5_CHECK(!snowGolem.hasPumpkin());
        }
      };
  snowGolem.aiStep(world);
  snowGolem.aiStep(world);
  B5_CHECK(snowPlacements == 1);
  player.setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::SHEARS, 1));
  B5_CHECK(snowGolem.interact(world, player));
  B5_CHECK(!snowGolem.interact(world, player));
  B5_CHECK(shearEvents == 1);

  IronGolem ironGolem;
  int damageSounds = 0;
  int repairSounds = 0;
  world.observers().soundObserver = [&](const SoundBroadcast &sound) {
    if (sound.soundId == "minecraft:entity.iron_golem.damage")
      ++damageSounds;
    if (sound.soundId == "minecraft:entity.iron_golem.repair")
      ++repairSounds;
  };
  player.setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::IRON_INGOT, 2));
  B5_CHECK(!ironGolem.interact(world, player));
  B5_CHECK(player.getItemBySlot(EquipmentSlot::MainHand).count == 2);
  B5_CHECK(repairSounds == 0);

  ironGolem.setHealth(80.0f);
  const auto damage = DamageSource::fromKind(DamageKind::Generic);
  B5_CHECK(ironGolem.hurtServer(world, damage, 5.0f));
  B5_CHECK(damageSounds == 0);
  B5_CHECK(ironGolem.hurtServer(world, damage, 6.0f));
  B5_CHECK(!ironGolem.hurtServer(world, damage, 6.0f));
  B5_CHECK(damageSounds == 1);
  B5_CHECK(ironGolem.interact(world, player));
  B5_CHECK(ironGolem.health() == 99.0f);
  B5_CHECK(player.getItemBySlot(EquipmentSlot::MainHand).count == 1);
  B5_CHECK(repairSounds == 1);
}

} // namespace

int main() {
  testVillageDefense();
  testStrandedDolphin();
  testDolphinAirAndPlay();
  testMissing12EntityTypes();
  testWired11Mobs();
  testUpgraded6MobAis();
  testFoxBerryGoal();
  testPandaSneezeGoal();
  testParrotAndSniffer();
  testAquaticInteractions();
  testGolemEventsAndSounds();
  if (gFailures != 0) {
    std::fprintf(stderr, "batch5_entities_mobs_test: %d failure(s)\n",
                 gFailures);
    return 1;
  }
  std::printf("batch5_entities_mobs_test: ALL PASSED\n");
  return 0;
}
