#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/entity/mob_category.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/level/spawning/mobs_at.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/levelgen/world_gen_region.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef TUFF_HAVE_PROTOCOL
#include "tuff/network/session.hpp"
#endif

using namespace tuff;
using namespace tuff::entity_codec;
namespace worldgen_ns = tuff::worldgen;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  world.addEntity(player);
  return player;
}

std::shared_ptr<Mob> spawnMob(World &world, const char *typeId, Vec3 pos) {
  auto mob = createMob(world, typeId);
  require(mob != nullptr, std::string("createMob failed for ") + typeId);
  mob->setPos(pos);
  mob->setYHeadRot(mob->yaw);
  world.addEntity(mob);
  return mob;
}

// ===========================================================================
// 支持表 vs 资产（受支持集合必须覆盖 assets 中全部刷怪类型）
// ===========================================================================
void testSupportedTypesCoverAssets(const std::filesystem::path &worldgenDir) {
  World world(-64, 320);
  const worldgen_ns::WorldgenRegistries registry =
      worldgen_ns::WorldgenRegistries::loadFromDirectory(worldgenDir);
  std::set<std::string> assetTypes;
  for (const auto &[id, settings] : registry.biomeSpawnSettings()) {
    (void)id;
    for (const auto &categorySpawns : settings.spawners)
      for (const auto &spawn : categorySpawns)
        assetTypes.insert(spawn.entityType);
  }
  for (const auto &[id, settings] : registry.structureSpawnSettings()) {
    (void)id;
    for (const auto &overrideEntry : settings.overrides)
      if (overrideEntry)
        for (const auto &spawn : overrideEntry->spawns)
          assetTypes.insert(spawn.entityType);
  }
  // S-5：custom spawner 额外生成 phantom / trader_llama / wandering_trader，
  // O-1 另行启用 cave_spider（原版矿井刷怪笼生成，不在群系刷怪表里），
  // O-3 启用 iron_golem / snow_golem（玩家/村庄构造傀儡，MobCategory::Misc），
  // E-1 启用 endermite / shulker（末影珍珠/潜影贝结构生成，不在群系刷怪表里），
  // N-2 启用 piglin_brute（猪灵堡垒结构生成，不在群系刷怪表里），
  // Villager 阶段启用 villager（村庄结构/繁殖/治疗转化生成，MobCategory::Misc），
  // Wave 1A 启用 elder_guardian / warden / wither，
  // Wave 1B 启用 breeze / creaking / giant / silverfish / zoglin，
  // Wave 1C 启用 bee / allay / sniffer / tadpole / mule / skeleton_horse / happy_ghast / camel_husk / zombie_nautilus，
  // Stage 2 启用 evoker / illusioner / ravager / vex / vindicator，
  // Stage 3 启用 ender_dragon，
  // 因此支持表为资产集 + 34（全部 89 个生物，含 copper_golem）。
  require(assetTypes.size() == 55,
          "assets must expose 55 spawnable mob types, got " +
              std::to_string(assetTypes.size()));
  require(supportedMobTypeIds().size() == assetTypes.size() + 34,
          "supportedMobTypeIds must be the asset set plus the three S-5 "
          "custom-spawner types, cave_spider, golems (incl. copper_golem), E-1 end mobs, piglin_brute, villager, Wave 1A/1B/1C, Stage 2 Illagers, and EnderDragon");
  for (const char *extra : {"minecraft:allay",
                            "minecraft:bee",
                            "minecraft:breeze",
                            "minecraft:camel_husk",
                            "minecraft:cave_spider",
                            "minecraft:copper_golem",
                            "minecraft:creaking",
                            "minecraft:elder_guardian",
                            "minecraft:ender_dragon",
                            "minecraft:endermite",
                            "minecraft:evoker",
                            "minecraft:giant",
                            "minecraft:happy_ghast",
                            "minecraft:illusioner",
                            "minecraft:iron_golem",
                            "minecraft:mule",
                            "minecraft:phantom",
                            "minecraft:piglin_brute",
                            "minecraft:ravager",
                            "minecraft:shulker",
                            "minecraft:silverfish",
                            "minecraft:skeleton_horse",
                            "minecraft:sniffer",
                            "minecraft:snow_golem",
                            "minecraft:tadpole",
                            "minecraft:trader_llama",
                            "minecraft:vex",
                            "minecraft:villager",
                            "minecraft:vindicator",
                            "minecraft:wandering_trader",
                            "minecraft:warden",
                            "minecraft:wither",
                            "minecraft:zoglin",
                            "minecraft:zombie_nautilus"}) {
    require(isSupportedMobType(extra),
            std::string("extra supported mob type missing: ") + extra);
  }
  for (const std::string &typeId : assetTypes) {
    require(isSupportedMobType(typeId),
            "assets spawn type is missing from supportedMobTypeIds: " +
                typeId);
    const EntityType *type = entityType(typeId);
    require(type != nullptr, "asset spawn type is not registered: " + typeId);
    require(type->category != MobCategory::Misc,
            "spawnable type must not be MISC: " + typeId);
    require(createMob(world, typeId) != nullptr,
            "createMob must accept asset spawn type: " + typeId);
  }
  for (std::string_view typeId : supportedMobTypeIds()) {
    const EntityType *type = entityType(std::string(typeId));
    require(type != nullptr, "supported type is not registered");
    const bool isGolemOrVillager =
        typeId == "minecraft:copper_golem" ||
        typeId == "minecraft:iron_golem" || typeId == "minecraft:snow_golem" ||
        typeId == "minecraft:villager";
    require(isGolemOrVillager || type->category != MobCategory::Misc,
            "supported non-golem/non-villager type must not be MISC");
  }
  std::cout << "mob_spawning supported_assets=" << assetTypes.size()
            << " supported_table=" << supportedMobTypeIds().size()
            << std::endl;
}

// ===========================================================================
// E-01：checkDespawn 硬规则 + 统计清除
// ===========================================================================
void testCheckDespawnPeaceful() {
  World world(-64, 320);
  const auto zombie = spawnMob(world, "minecraft:zombie", {8.5, 64, 8.5});
  const auto cow = spawnMob(world, "minecraft:cow", {12.5, 64, 8.5});
  world.setDifficulty(Difficulty::Peaceful);
  zombie->checkDespawn(world);
  cow->checkDespawn(world);
  require(zombie->isRemoved(), "PEACEFUL must discard hostile mobs");
  require(!cow->isRemoved(),
          "PEACEFUL must keep mobs whose EntityType allows peaceful");
  require(!zombie->type().allowedInPeaceful, "zombie must not be peaceful");
  require(cow->type().allowedInPeaceful, "cow must be peaceful");
  std::cout << "mob_spawning e01_peaceful=1" << std::endl;
}

void testCheckDespawnInstantDistance() {
  World world(-64, 320);
  spawnPlayer(world, {8.5, 64, 8.5});
  world.setDifficulty(Difficulty::Normal);
  const auto zombie = spawnMob(world, "minecraft:zombie", {137.5, 64, 8.5});
  zombie->checkDespawn(world);
  require(zombie->isRemoved(), "mob beyond 128 blocks must despawn at once");
  require(mobCategorySettings(entityType("minecraft:cod")->category)
              .despawnDistance == 64,
          "cod must be WATER_AMBIENT with despawnDistance 64");
  const auto farCod = spawnMob(world, "minecraft:cod", {73.5, 64, 8.5});
  farCod->checkDespawn(world);
  require(farCod->isRemoved(),
          "WATER_AMBIENT beyond 64 blocks must despawn at once");
  const auto nearCod = spawnMob(world, "minecraft:cod", {71.5, 64, 8.5});
  nearCod->noActionTime = 5000;
  nearCod->checkDespawn(world);
  require(!nearCod->isRemoved(),
          "WATER_AMBIENT inside 64 blocks must survive one check");
  std::cout << "mob_spawning e01_instant_distance=1" << std::endl;
}

void testCheckDespawnNoDespawnDistance() {
  World world(-64, 320);
  spawnPlayer(world, {8.5, 64, 8.5});
  world.setDifficulty(Difficulty::Normal);
  const auto zombie = spawnMob(world, "minecraft:zombie", {39.5, 64, 8.5});
  zombie->noActionTime = 5000;
  for (int i = 0; i < 200; ++i)
    zombie->checkDespawn(world);
  require(!zombie->isRemoved(),
          "mob within 32 blocks must never be randomly despawned");
  require(zombie->noActionTime == 0,
          "mob within noDespawnDistance must reset noActionTime");
  std::cout << "mob_spawning e01_no_despawn_distance=1" << std::endl;
}

void testCheckDespawnStatistical() {
  World world(-64, 320);
  spawnPlayer(world, {8.5, 64, 8.5});
  world.setDifficulty(Difficulty::Normal);
  std::vector<std::shared_ptr<Mob>> farMobs;
  std::vector<std::shared_ptr<Mob>> nearMobs;
  farMobs.reserve(200);
  nearMobs.reserve(50);
  for (int i = 0; i < 200; ++i) {
    const auto mob =
        spawnMob(world, "minecraft:zombie",
                 {8.5 + static_cast<double>(i % 20) * 0.01, 64,
                  8.5 + 64.0 + static_cast<double>(i) * 0.01});
    mob->noActionTime = 700;
    farMobs.push_back(mob);
  }
  for (int i = 0; i < 50; ++i) {
    const auto mob = spawnMob(world, "minecraft:zombie",
                              {8.5 + static_cast<double>(i) * 0.01, 64, 38.5});
    mob->noActionTime = 700;
    nearMobs.push_back(mob);
  }
  for (int tick = 0; tick < 1000; ++tick) {
    for (const auto &mob : farMobs)
      mob->checkDespawn(world);
    for (const auto &mob : nearMobs)
      mob->checkDespawn(world);
  }
  const auto removedFar =
      std::count_if(farMobs.begin(), farMobs.end(),
                    [](const auto &mob) { return mob->isRemoved(); });
  const auto removedNear =
      std::count_if(nearMobs.begin(), nearMobs.end(),
                    [](const auto &mob) { return mob->isRemoved(); });
  require(removedFar >= 30,
          "random despawn must remove a clear fraction of far mobs, got " +
              std::to_string(removedFar));
  require(removedNear == 0,
          "mobs inside 32 blocks must stay during the same run, got " +
              std::to_string(removedNear));
  std::cout << "mob_spawning e01_statistical_removed=" << removedFar
            << " near_removed=" << removedNear << std::endl;
}

void testNoActionTimeAdvancesInServerAiStep() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  const auto cow = spawnMob(world, "minecraft:cow", {8.5, 64.0, 8.5});
  cow->noActionTime = 0;
  world.tickEntities();
  require(cow->noActionTime == 1,
          "Mob::tick must advance noActionTime through serverAiStep");
  cow->setNoAi(true);
  world.tickEntities();
  require(cow->noActionTime == 1,
          "NoAI must skip serverAiStep (noActionTime stays frozen)");
  std::cout << "mob_spawning no_action_time=1" << std::endl;
}

void testTickEntitiesCallsCheckDespawn() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  world.loadChunk(8, 0);
  spawnPlayer(world, {8.5, 64, 8.5});
  world.setDifficulty(Difficulty::Normal);
  const auto zombie = spawnMob(world, "minecraft:zombie", {137.5, 64, 8.5});
  require(world.entities.size() == 2, "player + zombie registered");
  world.tickEntities();
  require(zombie->isRemoved(), "tickEntities must run checkDespawn first");
  require(world.entities.size() == 1,
          "despawned entity must be swept in the same tick");
  std::cout << "mob_spawning e01_tick_integration=1" << std::endl;
}

// ===========================================================================
// E-02：持久化 / 骑乘 / 拴绳豁免
// ===========================================================================
void testPersistenceExemptions() {
  World world(-64, 320);
  spawnPlayer(world, {8.5, 64, 8.5});
  world.setDifficulty(Difficulty::Normal);
  const Vec3 farPosition{208.5, 64, 8.5};
  const auto persistent = spawnMob(world, "minecraft:zombie", farPosition);
  persistent->setPersistenceRequired();
  require(persistent->isPersistenceRequired(), "persistence flag set");

  const auto vehicle = spawnMob(world, "minecraft:cow", farPosition);
  const auto passenger = spawnMob(world, "minecraft:chicken", farPosition);
  require(passenger->startRiding(*vehicle, true, false),
          "chicken must ride the cow");
  require(passenger->isPassenger() && passenger->requiresCustomPersistence(),
          "passenger requires custom persistence");

  const auto leashed = spawnMob(world, "minecraft:cow",
                                {farPosition.x + 1.0, 64, farPosition.z});
  leashed->setLeashed(true);
  require(leashed->requiresCustomPersistence(), "leashed requires persistence");

  const auto control = spawnMob(world, "minecraft:zombie",
                                {farPosition.x, 64, farPosition.z + 1.0});
  for (int tick = 0; tick < 1000; ++tick) {
    persistent->checkDespawn(world);
    passenger->checkDespawn(world);
    leashed->checkDespawn(world);
    control->checkDespawn(world);
  }
  require(!persistent->isRemoved() && !passenger->isRemoved() &&
              !leashed->isRemoved(),
          "PersistenceRequired / passenger / leashed must never despawn");
  require(persistent->noActionTime == 0 && leashed->noActionTime == 0,
          "persistent mobs keep noActionTime at zero");
  require(control->isRemoved(),
          "the non-exempt control mob at the same distance must despawn");
  std::cout << "mob_spawning e02_exemptions=1" << std::endl;
}

// ===========================================================================
// E-03：Mob NBT 编解码往返
// ===========================================================================
struct MobChecksum {
  EntityUuid uuid{};
  Vec3 position{};
  float yaw = 0.0f;
  float pitch = 0.0f;
  float health = 0.0f;
  bool persistence = false;
  bool noAi = false;
  bool leftHanded = false;
  int noActionTime = 0;
  std::string customName;
};

std::shared_ptr<Mob> makeMobWithState(World &world, const char *typeId,
                                      MobChecksum &checksum) {
  auto mob = createMob(world, typeId);
  require(mob != nullptr, std::string("createMob failed for ") + typeId);
  checksum.uuid = {11, 22, 33, 44};
  checksum.position = {4.5, 64.0, 4.5};
  checksum.yaw = 37.5f;
  checksum.pitch = -12.25f;
  checksum.health = 7.5f;
  checksum.persistence = true;
  checksum.noAi = true;
  checksum.leftHanded = true;
  checksum.noActionTime = 321;
  checksum.customName = R"({"text":"Bessie"})";
  mob->uuid = checksum.uuid;
  mob->setPos(checksum.position);
  mob->setYHeadRot(checksum.yaw);
  mob->yaw = checksum.yaw;
  mob->pitch = checksum.pitch;
  mob->setHealth(checksum.health);
  mob->setPersistenceRequired();
  mob->setNoAi(checksum.noAi);
  mob->setLeftHanded(checksum.leftHanded);
  mob->noActionTime = checksum.noActionTime;
  mob->setCustomName(checksum.customName);
  mob->setCustomNameVisible(true);
  return mob;
}

void verifyMobRoundTrip(const char *typeId) {
  World world(-64, 320);
  MobChecksum checksum;
  const auto mob = makeMobWithState(world, typeId, checksum);
  std::string error;
  const nbt::Tag tag = encodeEntityNbt(*mob, error);
  require(tag.type() == 10, std::string("encode failed for ") + typeId + ": " +
                                error);
  World restored(-64, 320);
  DecodedGeneralEntity decoded = decodeEntityNbt(restored, tag);
  require(decoded.status == DecodeStatus::Ok && decoded.entity,
          std::string("decode failed for ") + typeId + ": " + decoded.detail);
  auto *restoredMob = dynamic_cast<Mob *>(decoded.entity.get());
  require(restoredMob != nullptr, std::string("not a Mob: ") + typeId);
  require(restoredMob->typeName() == typeId, "type id must round-trip");
  require(restoredMob->uuid == checksum.uuid, "UUID must round-trip");
  require(std::abs(restoredMob->position.x - checksum.position.x) < 1e-9 &&
              std::abs(restoredMob->position.y - checksum.position.y) < 1e-9 &&
              std::abs(restoredMob->position.z - checksum.position.z) < 1e-9,
          "Pos must round-trip");
  require(restoredMob->yaw == checksum.yaw &&
              restoredMob->pitch == checksum.pitch,
          "Rotation must round-trip");
  require(std::abs(restoredMob->health() - checksum.health) < 1e-6,
          "Health must round-trip");
  require(restoredMob->isPersistenceRequired() == checksum.persistence,
          "PersistenceRequired must round-trip");
  require(restoredMob->isNoAi() == checksum.noAi, "NoAI must round-trip");
  require(restoredMob->isLeftHanded() == checksum.leftHanded,
          "LeftHanded must round-trip");
  require(restoredMob->noActionTime == 0 && tag.get("NoActionTime") == nullptr,
          "NoActionTime must not persist in NBT (26.1 Mob.java:374-397)");
  require(restoredMob->customName() ==
              std::optional<std::string>(checksum.customName),
          "CustomName must round-trip");
  require(restoredMob->getYHeadRot() == checksum.yaw,
          "loaded mob head rotation must align to yaw");
  restoredMob->syncDataFields();
  require(restoredMob->entityData().get<std::int8_t>(Mob::kDataMobFlagsId) ==
              (Mob::kMobFlagNoAi | Mob::kMobFlagLeftHanded),
          "mob flags must expose NoAI|LeftHanded");
  std::cout << "mob_spawning e03_roundtrip=" << typeId << std::endl;
}

void testMobPassengerRoundTrip() {
  World world(-64, 320);
  const auto cow = spawnMob(world, "minecraft:cow", {4.5, 64.0, 4.5});
  cow->uuid = {51, 52, 53, 54};
  const auto chicken = spawnMob(world, "minecraft:chicken", {4.5, 64.0, 4.5});
  chicken->uuid = {55, 56, 57, 58};
  chicken->setPersistenceRequired();
  require(chicken->startRiding(*cow, true, false), "chicken rides cow");
  std::string error;
  const nbt::Tag tag = encodeEntityNbt(*cow, error);
  require(tag.isCompound(), "cow with passenger encodes: " + error);
  World restored(-64, 320);
  DecodedGeneralEntity decoded = decodeEntityNbt(restored, tag);
  require(decoded.status == DecodeStatus::Ok && decoded.entity,
          "cow with passenger decodes: " + decoded.detail);
  const auto passengers = decoded.entity->getPassengers();
  require(passengers.size() == 1, "passenger must be re-linked");
  const auto *restoredChicken =
      dynamic_cast<const Mob *>(passengers.front().get());
  require(restoredChicken &&
              restoredChicken->typeName() == "minecraft:chicken" &&
              restoredChicken->isPersistenceRequired(),
          "passenger state must round-trip");
  std::cout << "mob_spawning e03_passenger=1" << std::endl;
}

void testGeneralEntityRecord() {
  World world(-64, 320);
  MobChecksum checksum;
  const auto mob = makeMobWithState(world, "minecraft:cow", checksum);
  std::string error;
  nbt::Tag tag = encodeEntityNbt(*mob, error);
  require(tag.isCompound(), "cow encodes: " + error);
  GeneralEntityData record;
  record.tag = tag;
  record.uuid = mob->uuid;
  record.pos = {mob->position.x, mob->position.y, mob->position.z};
  ItemEntityData item;
  item.uuid = {91, 92, 93, 94};
  item.pos = {5.5, 64.0, 5.5};
  item.motion = {0.0, 0.0, 0.0};
  item.rotation = {0.0f, 0.0f};
  item.itemId = "minecraft:stone";
  item.itemCount = 2;
  const std::array records{EntityRecord{record}, EntityRecord{item}};
  nbt::RootTag root = emptyEntityRoot(0, 0);
  require(patchEntitySequence(root, records, error), error);
  const auto bytes = encodeEntityChunk(root);
  DecodedEntityChunk decoded = decodeEntityChunk(bytes);
  require(decoded.status == DecodeStatus::Ok, decoded.detail);
  require(decoded.records.size() == 2, "both records must survive");
  require(std::holds_alternative<GeneralEntityData>(decoded.records[0].payload),
          "mob record keeps its order");
  require(std::holds_alternative<ItemEntityData>(decoded.records[1].payload),
          "item record keeps its order");
  const auto &decodedMob =
      std::get<GeneralEntityData>(decoded.records[0].payload);
  require(decodedMob.uuid == mob->uuid, "mob record UUID");
  require(recordUuid(decoded.records[0]) == mob->uuid, "recordUuid(mob)");
  require(std::abs(decodedMob.pos[0] - mob->position.x) < 1e-9,
          "mob record position");
  std::cout << "mob_spawning e03_general_record=1" << std::endl;
}

void testUnsupportedPaths() {
  World world(-64, 320);
  require(createMob(world, "minecraft:item") == nullptr,
          "non-mob type must be rejected by createMob");
  require(createMob(world, "minecraft:text_display") == nullptr,
          "unsupported mob type must be rejected by createMob");
  nbt::Tag unknownId = nbt::Tag::makeCompound();
  unknownId.put("id", nbt::Tag::makeString("minecraft:unknown_entity"));
  unknownId.put("Pos", nbt::Tag::makeList(
                           6, {nbt::Tag::makeDouble(4.0), nbt::Tag::makeDouble(64.0),
                               nbt::Tag::makeDouble(4.0)}));
  const DecodedGeneralEntity unsupported = decodeEntityNbt(world, unknownId);
  require(unsupported.status == DecodeStatus::Unsupported,
          "unmodeled entity must be explicitly Unsupported");

  MobChecksum checksum;
  const auto mob = makeMobWithState(world, "minecraft:zombie", checksum);
  std::string error;
  nbt::Tag tag = encodeEntityNbt(*mob, error);
  require(tag.isCompound(), error);
  tag.put("UnknownCustomField", nbt::Tag::makeList(10));
  const DecodedGeneralEntity rejected = decodeEntityNbt(world, tag);
  require(rejected.status == DecodeStatus::Unsupported &&
              rejected.detail.find("UnknownCustomField") != std::string::npos,
          "unknown mob field must be explicitly rejected");

  nbt::Tag entityEntry = unknownId;
  entityEntry.put("UUID", nbt::Tag::makeIntArray({1, 2, 3, 4}));
  nbt::RootTag root = emptyEntityRoot(0, 0);
  nbt::Tag *list = root.value.get("Entities");
  require(list != nullptr && list->isList(), "Entities list must exist");
  list->asList().push_back(entityEntry);
  const DecodedEntityChunk chunkDecoded =
      decodeEntityChunk(encodeEntityChunk(root));
  require(chunkDecoded.status == DecodeStatus::Unsupported,
          "chunk codec must reject unsupported entity ids");
  std::cout << "mob_spawning e03_unsupported=1" << std::endl;
}

void testFactoryUsesEntityTypeMetadata() {
  World world(-64, 320);
  const auto cow = createMob(world, "minecraft:cow");
  require(cow && cow->type().category == MobCategory::Creature,
          "cow category from EntityType");
  require(cow->dimensions().width == 0.9f && cow->dimensions().height == 1.4f,
          "cow dimensions from EntityType");
  const auto ghast = createMob(world, "minecraft:ghast");
  require(ghast && ghast->dimensions().width == 4.0f,
          "ghast dimensions from EntityType");
  const auto piglin = createMob(world, "minecraft:piglin");
  require(piglin && piglin->type().allowedInPeaceful,
          "piglin is allowed in peaceful (26.1)");
  const auto piglinBrute = createMob(world, "minecraft:piglin_brute");
  require(piglinBrute && !piglinBrute->type().allowedInPeaceful,
          "piglin_brute is supported and disallowed in peaceful (26.1)");
  const auto warden = createMob(world, "minecraft:warden");
  require(warden && !warden->type().allowedInPeaceful,
          "warden is supported and disallowed in peaceful (26.1)");
  const auto vex = createMob(world, "minecraft:vex");
  require(vex && !vex->type().allowedInPeaceful,
          "vex is supported and disallowed in peaceful (26.1)");
  const auto enderDragon = createMob(world, "minecraft:ender_dragon");
  require(enderDragon && enderDragon->type().allowedInPeaceful,
          "ender_dragon is supported and allowed in peaceful (26.1)");
  require(supportedMobTypeIds().size() == 89,
          "all 89 mob types are now supported");
  const auto zombified = createMob(world, "minecraft:zombified_piglin");
  require(zombified && zombified->type().fireImmune,
          "zombified piglin fire immunity from EntityType");
  std::cout << "mob_spawning factory_metadata=1" << std::endl;
}

#ifdef TUFF_HAVE_PROTOCOL
// ===========================================================================
// E-05：协议 775 严格解帧
// ===========================================================================
using namespace tuff::net;

std::vector<Bytes> drainFrames(Session &session,
                              std::vector<Bytes> *capture = nullptr) {
  std::vector<Bytes> bodies;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    require(body.has_value(), "frame must decode");
    require(bytes.empty(), "frame must consume its buffer");
    bodies.push_back(std::move(*body));
    if (capture)
      capture->push_back(bodies.back());
  }
  return bodies;
}

void handshake(Session &session) {
  Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(frame(0, out.data));
}

void join(Session &session) {
  handshake(session);
  Writer out;
  out.string("Tester");
  out.raw(Uuid{});
  session.receive(frame(0, out.data));
  require(session.phase() == Phase::Login, "login phase");
  drainFrames(session);
  session.receive(frame(3, {}));
  require(session.phase() == Phase::Configuration, "configuration phase");
  drainFrames(session);
  out = {};
  out.varInt(0);
  session.receive(frame(7, out.data));
  drainFrames(session);
  session.receive(frame(3, {}));
  require(session.phase() == Phase::Play, "play phase");
  // Play 阶段的 chunk 包是 deferred 编码的，必须由 tick() 冲刷；add_entity 与
  // 区块包同批产生，因此不要在这里丢弃输出（调用方需要严格解帧）。
}

// 对应 26.1 `LpVec3` 的线上长度（add_entity 用低精度速度向量，长度 1/6/7+ 字节可变）。
void skipLpVector(Reader &in) {
  const std::uint8_t lowest = in.u8();
  if (lowest == 0)
    return;
  (void)in.u8();
  (void)in.i32();
  if ((lowest & 4u) == 4u)
    (void)in.varInt();
}

std::uint8_t packDegrees(float value) {
  const double scaled = static_cast<double>(value) * 256.0 / 360.0;
  return static_cast<std::uint8_t>(
      static_cast<std::int64_t>(std::floor(scaled)));
}

void testSerializerRegistryMatchesAssets(
    const std::filesystem::path &protocolDir) {
  const std::array<std::pair<EntityDataSerializer, const char *>, 43> expected = {{
      {EntityDataSerializer::Byte, "BYTE"},
      {EntityDataSerializer::Int, "INT"},
      {EntityDataSerializer::Long, "LONG"},
      {EntityDataSerializer::Float, "FLOAT"},
      {EntityDataSerializer::String, "STRING"},
      {EntityDataSerializer::Component, "COMPONENT"},
      {EntityDataSerializer::OptionalComponent, "OPTIONAL_COMPONENT"},
      {EntityDataSerializer::ItemStack, "ITEM_STACK"},
      {EntityDataSerializer::Boolean, "BOOLEAN"},
      {EntityDataSerializer::Rotations, "ROTATIONS"},
      {EntityDataSerializer::BlockPos, "BLOCK_POS"},
      {EntityDataSerializer::OptionalBlockPos, "OPTIONAL_BLOCK_POS"},
      {EntityDataSerializer::Direction, "DIRECTION"},
      {EntityDataSerializer::OptionalLivingEntityReference,
       "OPTIONAL_LIVING_ENTITY_REFERENCE"},
      {EntityDataSerializer::BlockState, "BLOCK_STATE"},
      {EntityDataSerializer::OptionalBlockState, "OPTIONAL_BLOCK_STATE"},
      {EntityDataSerializer::Particle, "PARTICLE"},
      {EntityDataSerializer::Particles, "PARTICLES"},
      {EntityDataSerializer::VillagerData, "VILLAGER_DATA"},
      {EntityDataSerializer::OptionalUnsignedInt, "OPTIONAL_UNSIGNED_INT"},
      {EntityDataSerializer::Pose, "POSE"},
      {EntityDataSerializer::CatVariant, "CAT_VARIANT"},
      {EntityDataSerializer::CatSoundVariant, "CAT_SOUND_VARIANT"},
      {EntityDataSerializer::CowVariant, "COW_VARIANT"},
      {EntityDataSerializer::CowSoundVariant, "COW_SOUND_VARIANT"},
      {EntityDataSerializer::WolfVariant, "WOLF_VARIANT"},
      {EntityDataSerializer::WolfSoundVariant, "WOLF_SOUND_VARIANT"},
      {EntityDataSerializer::FrogVariant, "FROG_VARIANT"},
      {EntityDataSerializer::PigVariant, "PIG_VARIANT"},
      {EntityDataSerializer::PigSoundVariant, "PIG_SOUND_VARIANT"},
      {EntityDataSerializer::ChickenVariant, "CHICKEN_VARIANT"},
      {EntityDataSerializer::ChickenSoundVariant, "CHICKEN_SOUND_VARIANT"},
      {EntityDataSerializer::ZombieNautilusVariant, "ZOMBIE_NAUTILUS_VARIANT"},
      {EntityDataSerializer::OptionalGlobalPos, "OPTIONAL_GLOBAL_POS"},
      {EntityDataSerializer::PaintingVariant, "PAINTING_VARIANT"},
      {EntityDataSerializer::SnifferState, "SNIFFER_STATE"},
      {EntityDataSerializer::ArmadilloState, "ARMADILLO_STATE"},
      {EntityDataSerializer::CopperGolemState, "COPPER_GOLEM_STATE"},
      {EntityDataSerializer::WeatheringCopperState, "WEATHERING_COPPER_STATE"},
      {EntityDataSerializer::Vector3, "VECTOR3"},
      {EntityDataSerializer::Quaternion, "QUATERNION"},
      {EntityDataSerializer::ResolvableProfile, "RESOLVABLE_PROFILE"},
      {EntityDataSerializer::HumanoidArm, "HUMANOID_ARM"},
  }};
  std::ifstream input(protocolDir / "entity_data_serializers.tsv");
  require(input.good(), "open entity_data_serializers.tsv");
  std::map<int, std::string> assetIds;
  for (std::string line; std::getline(input, line);) {
    if (line.empty())
      continue;
    const auto tab = line.find('\t');
    require(tab != std::string::npos, "serializer tsv must be id<TAB>NAME");
    std::string name = line.substr(tab + 1);
    // 导出资产使用 CRLF；文件名比较前去掉行尾的 \r。
    if (!name.empty() && name.back() == '\r')
      name.pop_back();
    assetIds.emplace(std::stoi(line.substr(0, tab)), std::move(name));
  }
  require(assetIds.size() == expected.size(),
          "serializer registry size must match the asset table");
  for (const auto &[serializer, name] : expected) {
    const int id = static_cast<int>(serializer);
    const auto found = assetIds.find(id);
    require(found != assetIds.end(),
            std::string("serializer id missing from assets: ") + name);
    require(found->second == name,
            std::string("serializer id ") + std::to_string(id) + " is " +
                found->second + " but the enum says " + name);
  }
  std::cout << "mob_spawning serializer_registry=1 count=" << assetIds.size()
            << std::endl;
}

void testProtocolSync(const std::filesystem::path &protocolDir) {
  ProtocolData data(protocolDir);
  World world(-64, 320);
  world.loadChunk(0, 0);
  const auto cow = spawnMob(world, "minecraft:cow", {8.5, 64.0, 8.5});
  const auto zombie = spawnMob(world, "minecraft:zombie", {11.5, 64.0, 8.5});
  zombie->setNoAi(true);
  zombie->setLeftHanded(true);
  zombie->syncDataFields();

  ServerOptions options;
  options.chunks = {{0, 0}};
  options.spawn = {8.5, 66, 8.5};
  Session session(world, data, options);
  join(session);

  // finishJoin 会在 chunk 批次之后立即 broadcastEntities，因此 add_entity 与本批
  // 区块包一起由 tick() 冲刷出来（对应 ServerEntity 的追踪条件：只有已发送区块内的
  // 实体才会 add_entity）。
  session.tick();

  const int addEntityId = data.packet("play", "clientbound", "add_entity");
  const int setDataId = data.packet("play", "clientbound", "set_entity_data");
  std::vector<Bytes> frames;
  auto bodies = drainFrames(session, &frames);
  require(std::any_of(bodies.begin(), bodies.end(), [&](const Bytes &body) {
            Reader in(body);
            return in.varInt() == addEntityId;
          }),
          "join must send add_entity for the spawned mobs");

  bool cowSpawnSeen = false, zombieSpawnSeen = false;
  bool zombieFlagsSeen = false;
  for (const Bytes &body : frames) {
    Reader in(body);
    const int packetId = in.varInt();
    if (packetId == addEntityId) {
      const int entityId = in.varInt();
      Uuid wire{};
      for (auto &byte : wire)
        byte = in.u8();
      const int typeId = in.varInt();
      (void)in.f64();
      (void)in.f64();
      (void)in.f64();
      skipLpVector(in);
      const std::uint8_t pitch = in.u8();
      const std::uint8_t yaw = in.u8();
      const std::uint8_t headYaw = in.u8();
      (void)in.varInt();
      require(in.empty(), "add_entity payload must be fully consumed");
      if (entityId == zombie->id) {
        zombieSpawnSeen = true;
        require(typeId == data.registry.entityTypeId("minecraft:zombie"),
                "zombie protocol type id");
        require(wire == uuidFromWords(zombie->uuid),
                "add_entity must use the persistent entity UUID");
        require(pitch == 0 && yaw == 0 && headYaw == 0,
                "zombie rotation bytes");
      }
      if (entityId == cow->id) {
        cowSpawnSeen = true;
        require(typeId == data.registry.entityTypeId("minecraft:cow"),
                "cow protocol type id");
        require(wire == uuidFromWords(cow->uuid),
                "cow must use the persistent entity UUID");
        require(wire != offlineUuid("entity_" + std::to_string(cow->id)),
                "add_entity must not fabricate an entity UUID");
      }
    } else if (packetId == setDataId) {
      const int entityId = in.varInt();
      if (entityId != zombie->id) {
        in.raw(in.remaining());
        continue;
      }
      for (;;) {
        const std::uint8_t field = in.u8();
        if (field == 255)
          break;
        const int serializer = in.varInt();
        if (field == LivingEntity::kDataHealthId) {
          // 生命值从构造器的 1.0 默认值变成 20（maxHealth）后属于非默认值，
          // 它会和生物标志一起进入首次 set_entity_data。
          require(serializer ==
                      static_cast<int>(EntityDataSerializer::Float),
                  "health serializer must be FLOAT");
          require(in.f32() == zombie->health(), "health value");
          continue;
        }
        require(field == Mob::kDataMobFlagsId, "mob flags field id");
        require(serializer == static_cast<int>(EntityDataSerializer::Byte),
                "mob flags serializer must be BYTE");
        const std::uint8_t flags = in.u8();
        require(flags == (Mob::kMobFlagNoAi | Mob::kMobFlagLeftHanded),
                "NoAI|LeftHanded flags must be synchronized");
        zombieFlagsSeen = true;
      }
      require(in.empty(), "set_entity_data must be fully consumed");
    } else {
      in.raw(in.remaining());
    }
  }
  require(cowSpawnSeen && zombieSpawnSeen, "both mobs must spawn on the wire");
  require(zombieFlagsSeen, "zombie metadata must be synchronized");

  const int rotateHeadId = data.packet("play", "clientbound", "rotate_head");
  zombie->yaw = 90.0f;
  zombie->setYHeadRot(90.0f);
  session.tick();
  session.broadcastEntities();
  frames.clear();
  bodies = drainFrames(session, &frames);
  bool rotateSeen = false;
  for (const Bytes &body : frames) {
    Reader in(body);
    if (in.varInt() != rotateHeadId) {
      in.raw(in.remaining());
      continue;
    }
    require(in.varInt() == zombie->id, "rotate_head entity id");
    require(in.u8() == packDegrees(90.0f), "rotate_head packed yaw");
    require(in.empty(), "rotate_head payload must be fully consumed");
    rotateSeen = true;
  }
  require(rotateSeen, "rotate_head must be sent when head rotation changes");
  session.broadcastEntities();
  frames.clear();
  bodies = drainFrames(session, &frames);
  for (const Bytes &body : frames) {
    Reader in(body);
    require(in.varInt() != rotateHeadId,
            "rotate_head must not repeat without a change");
  }

  cow->entityData().define(40, EntityDataSerializer::Component,
                           std::string("default"));
  cow->entityData().define(41, EntityDataSerializer::VillagerData,
                           VillagerDataValue{0, 0, 1});
  cow->entityData().define(42, EntityDataSerializer::CowVariant, 0);
  cow->entityData().define(43, EntityDataSerializer::Quaternion,
                           Quaternionf{0.0f, 0.0f, 0.0f, 1.0f});
  cow->entityData().define(44, EntityDataSerializer::OptionalGlobalPos,
                           std::optional<GlobalPosValue>{});
  cow->entityData().define(45, EntityDataSerializer::ResolvableProfile,
                           ProfileValue{});
  cow->entityData().define(46, EntityDataSerializer::HumanoidArm, 0);
  cow->entityData().set(40, std::string("hello"));
  cow->entityData().set(41, VillagerDataValue{1, 2, 3});
  cow->entityData().set(42, 2);
  cow->entityData().set(43, Quaternionf{0.5f, 0.25f, 0.125f, 1.0f});
  cow->entityData().set(
      44, std::optional<GlobalPosValue>{GlobalPosValue{0, Pos{1, 2, 3}}});
  cow->entityData().set(
      45, ProfileValue{std::string("Tester"), EntityUuid{1, 2, 3, 4}});
  cow->entityData().set(46, 1);
  session.broadcastEntities();
  frames.clear();
  bodies = drainFrames(session, &frames);
  std::set<std::uint8_t> seenFields;
  for (const Bytes &body : frames) {
    Reader in(body);
    if (in.varInt() != setDataId) {
      in.raw(in.remaining());
      continue;
    }
    if (in.varInt() != cow->id) {
      in.raw(in.remaining());
      continue;
    }
    for (;;) {
      const std::uint8_t field = in.u8();
      if (field == 255)
        break;
      const int serializer = in.varInt();
      seenFields.insert(field);
      if (field == 40) {
        require(serializer == 5, "Component serializer id");
        require(in.u8() == 8, "component is a TAG_String");
        require(in.i16() == 5, "component string length");
        const auto text = in.raw(5);
        require(std::string(text.begin(), text.end()) == "hello",
                "component text");
      } else if (field == 41) {
        require(serializer == 18, "VillagerData serializer id");
        require(in.varInt() == 1 && in.varInt() == 2 && in.varInt() == 3,
                "villager type/profession/level");
      } else if (field == 42) {
        require(serializer == 23, "CowVariant serializer id");
        require(in.varInt() == 2, "cow variant registry id");
      } else if (field == 43) {
        require(serializer == 40, "Quaternion serializer id");
        require(in.f32() == 0.5f && in.f32() == 0.25f &&
                    in.f32() == 0.125f && in.f32() == 1.0f,
                "quaternion components");
      } else if (field == 44) {
        require(serializer == 33, "OptionalGlobalPos serializer id");
        require(in.bool_(), "global pos present");
        require(in.varInt() == 0, "dimension id");
        require(in.position() == (Pos{1, 2, 3}), "global pos block pos");
      } else if (field == 45) {
        require(serializer == 41, "ResolvableProfile serializer id");
        require(!in.bool_(), "profile uses the Partial branch");
        require(in.bool_(), "profile name present");
        require(in.string() == "Tester", "profile name");
        require(in.bool_(), "profile id present");
        require(in.i32() == 1 && in.i32() == 2 && in.i32() == 3 &&
                    in.i32() == 4,
                "profile uuid words");
        require(in.varInt() == 0, "empty profile properties");
        require(!in.bool_() && !in.bool_() && !in.bool_() && !in.bool_(),
                "no skin patch");
      } else if (field == 46) {
        require(serializer == 42, "HumanoidArm serializer id");
        require(in.varInt() == 1, "humanoid arm");
      }
    }
    require(in.empty(), "set_entity_data payload must be fully consumed");
  }
  require(seenFields == std::set<std::uint8_t>{40, 41, 42, 43, 44, 45, 46},
          "every extra serializer branch must reach the wire");

  const int removeId = data.packet("play", "clientbound", "remove_entities");
  zombie->discard();
  session.broadcastEntities();
  frames.clear();
  bodies = drainFrames(session, &frames);
  bool removedSeen = false;
  for (const Bytes &body : frames) {
    Reader in(body);
    if (in.varInt() != removeId) {
      in.raw(in.remaining());
      continue;
    }
    const int count = in.varInt();
    for (int i = 0; i < count; ++i)
      if (in.varInt() == zombie->id)
        removedSeen = true;
    require(in.empty(), "remove_entities payload must be fully consumed");
  }
  require(removedSeen, "remove_entities must name the despawned mob");
  std::cout << "mob_spawning e05_protocol=1 serializers=7" << std::endl;
}

void testProtocolEquipmentBabyAndJockey(const std::filesystem::path &protocolDir) {
  const ProtocolData data(protocolDir);
  World world(-64, 320);
  world.loadChunk(0, 0);
  ServerOptions opts;
  opts.chunks = {{0, 0}};
  opts.spawn = {8.5, 64.0, 8.5};
  Session session(world, data, opts);
  join(session);
  session.tick();
  (void)drainFrames(session);

  // 1. Baby cow (slot 16 Boolean) + sized slime (slot 16 Int) + mob equipment (set_equipment).
  const auto babyCow = createMob(world, "minecraft:cow");
  babyCow->setPos({4.5, 64.0, 4.5});
  babyCow->setBaby(true);
  babyCow->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:diamond_sword", 1));
  babyCow->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:iron_helmet", 1));
  world.addEntity(babyCow);

  const auto slime = createMob(world, "minecraft:slime");
  slime->setPos({6.5, 64.0, 6.5});
  slime->setSize(4, true);
  world.addEntity(slime);

  // 2. Chicken jockey via entityAdded: even if startRiding ran before addEntity(jockey),
  // set_passengers must NEVER send entity id 0, and sends valid zombie->id once added.
  const auto chicken = createMob(world, "minecraft:chicken");
  chicken->setPos({7.5, 64.0, 7.5});
  const auto jockeyZombie = createMob(world, "minecraft:zombie");
  jockeyZombie->setPos({7.5, 64.0, 7.5});
  jockeyZombie->setBaby(true);
  jockeyZombie->startRiding(*chicken, false, false);
  world.addEntity(chicken);
  session.entityAdded(*chicken);
  world.addEntity(jockeyZombie);
  session.entityAdded(*jockeyZombie);

  session.broadcastEntities();

  std::vector<Bytes> frames;
  (void)drainFrames(session, &frames);

  const int setDataId = data.packet("play", "clientbound", "set_entity_data");
  const int setEquipId = data.packet("play", "clientbound", "set_equipment");
  const int setPassengersId = data.packet("play", "clientbound", "set_passengers");

  bool babyCowSlot16Seen = false;
  bool slimeSizeSlot16Seen = false;
  bool cowEquipmentSeen = false;
  bool validJockeyPassengersSeen = false;

  for (const Bytes &body : frames) {
    Reader in(body);
    const int pktId = in.varInt();
    if (pktId == setDataId) {
      const int eid = in.varInt();
      for (;;) {
        const std::uint8_t field = in.u8();
        if (field == 255)
          break;
        const int ser = in.varInt();
        if (ser == static_cast<int>(EntityDataSerializer::Byte))
          (void)in.u8();
        else if (ser == static_cast<int>(EntityDataSerializer::Int)) {
          const int val = in.varInt();
          if (eid == slime->id && field == Mob::kDataSizeId) {
            require(val == 4, "slime slot 16 ID_SIZE must be 4");
            slimeSizeSlot16Seen = true;
          }
        } else if (ser == static_cast<int>(EntityDataSerializer::Float)) {
          (void)in.f32();
        } else if (ser == static_cast<int>(EntityDataSerializer::Boolean)) {
          const bool val = in.bool_();
          if (eid == babyCow->id && field == Mob::kDataBabyId) {
            require(val, "baby cow slot 16 DATA_BABY_ID must be true");
            babyCowSlot16Seen = true;
          }
        } else {
          in.raw(in.remaining());
          break;
        }
      }
    } else if (pktId == setEquipId) {
      const int eid = in.varInt();
      if (eid == babyCow->id) {
        std::vector<int> slots;
        for (;;) {
          const std::uint8_t sb = in.u8();
          slots.push_back(sb & 0x7f);
          const int count = in.varInt();
          if (count > 0) {
            (void)in.varInt(); // item id
            (void)in.varInt(); // add components
            (void)in.varInt(); // remove components
          }
          if ((sb & 0x80u) == 0)
            break;
        }
        require(in.empty(), "set_equipment must be fully consumed");
        require(slots.size() == 2 && slots[0] == 0 && slots[1] == 5,
                "set_equipment must encode MainHand(0) and Head(5)");
        cowEquipmentSeen = true;
      } else {
        in.raw(in.remaining());
      }
    } else if (pktId == setPassengersId) {
      const int vehicleId = in.varInt();
      const int pCount = in.varInt();
      for (int i = 0; i < pCount; ++i) {
        const int pid = in.varInt();
        require(pid > 0, "set_passengers must NEVER send entity id 0");
        if (vehicleId == chicken->id && pid == jockeyZombie->id)
          validJockeyPassengersSeen = true;
      }
      require(in.empty(), "set_passengers must be fully consumed");
    } else {
      in.raw(in.remaining());
    }
  }
  require(babyCowSlot16Seen, "baby cow slot 16 must reach the wire");
  require(slimeSizeSlot16Seen, "slime size slot 16 must reach the wire");
  require(cowEquipmentSeen, "mob set_equipment packet must reach the wire");
  require(validJockeyPassengersSeen,
          "chicken jockey set_passengers must carry valid non-zero zombie id");
  std::cout << "mob_spawning protocol_slot16_equip_jockey=1" << std::endl;
}
#endif // TUFF_HAVE_PROTOCOL

void testAquaticSurvivalAndCategoryDespawn() {
  // 1. Aquatic mobs and zombies survive underwater. A cow drowns.
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        world.rawSetBlock(Pos{x, 60, z}, Blocks::STONE.defaultState());
        for (int y = 61; y <= 65; ++y)
          world.rawSetBlock(Pos{x, y, z}, Blocks::WATER.defaultState());
      }
    const char *aquaticIds[] = {
        "minecraft:cod",       "minecraft:salmon",
        "minecraft:squid",     "minecraft:glow_squid",
        "minecraft:axolotl",   "minecraft:guardian",
        "minecraft:drowned",   "minecraft:turtle",
        "minecraft:dolphin",   "minecraft:nautilus",
    };
    std::vector<std::shared_ptr<Mob>> aquaticMobs;
    for (int i = 0; i < 10; ++i) {
      auto mob = spawnMob(world, aquaticIds[i], {2.5 + i, 62.0, 4.5});
      mob->setNoAi(true);
      mob->setNoGravity(true);
      aquaticMobs.push_back(mob);
    }
    auto zombie = spawnMob(world, "minecraft:zombie", {4.5, 62.0, 8.5});
    zombie->setNoAi(true);
    zombie->setNoGravity(true);
    auto cow = spawnMob(world, "minecraft:cow", {8.5, 62.0, 8.5});
    cow->setNoAi(true);
    cow->setNoGravity(true);

    for (int t = 0; t < 420; ++t)
      world.tickEntities();

    for (const auto &mob : aquaticMobs) {
      require(!mob->isRemoved() && mob->health() == mob->maxHealth(),
              "aquatic mob must survive >400 ticks underwater: " +
                  mob->typeName());
    }
    require(!zombie->isRemoved() && zombie->health() == zombie->maxHealth(),
            "zombie is in #can_breathe_under_water via #undead");
    require(cow->isRemoved() || cow->health() < cow->maxHealth(),
            "cow must drown underwater");
  }

  // 2. Creature / WanderingTrader / Golems do NOT despawn >128m; Cat follows 2400t rule.
  {
    World world(-64, 320);
    spawnPlayer(world, {8.5, 64, 8.5});
    world.setDifficulty(Difficulty::Normal);
    const Vec3 farPos{208.5, 64.0, 8.5};
    const auto cow = spawnMob(world, "minecraft:cow", farPos);
    const auto trader = spawnMob(world, "minecraft:wandering_trader", farPos);
    const auto catEarly = spawnMob(world, "minecraft:cat", farPos);
    const auto catLate = spawnMob(world, "minecraft:cat", farPos);
    catLate->tickCount = 2401;
    const auto zombie = spawnMob(world, "minecraft:zombie", farPos);
    const auto cod = spawnMob(world, "minecraft:cod", {80.5, 64.0, 8.5});

    cow->noActionTime = 2000;
    trader->noActionTime = 2000;
    for (int i = 0; i < 200; ++i) {
      cow->checkDespawn(world);
      trader->checkDespawn(world);
      catEarly->checkDespawn(world);
    }
    catLate->checkDespawn(world);
    zombie->checkDespawn(world);
    cod->checkDespawn(world);

    require(!cow->isRemoved(), "cow (Creature) must never despawn >128m");
    require(!trader->isRemoved(), "wandering_trader must not despawn via removeWhenFarAway");
    require(!catEarly->isRemoved(), "cat with tickCount <= 2400 must not despawn");
    require(catLate->isRemoved(), "non-persistent cat with tickCount > 2400 must despawn >128m");
    require(zombie->isRemoved(), "zombie (Monster) must despawn >128m");
    require(cod->isRemoved(), "cod (WaterAmbient) must despawn >64m");
  }

  // 3. DefaultAttributes + slot 16 + Mob equipment NBT round-trip.
  {
    World world(-64, 320);
    const auto cow = createMob(world, "minecraft:cow");
    const auto chicken = createMob(world, "minecraft:chicken");
    const auto enderman = createMob(world, "minecraft:enderman");
    const auto ghast = createMob(world, "minecraft:ghast");
    require(cow->maxHealth() == 10.0f && cow->health() == 10.0f, "cow 10 HP");
    require(chicken->maxHealth() == 4.0f && chicken->health() == 4.0f, "chicken 4 HP");
    require(enderman->maxHealth() == 40.0f && enderman->health() == 40.0f, "enderman 40 HP");
    require(ghast->maxHealth() == 10.0f && ghast->health() == 10.0f, "ghast 10 HP");

    const auto piglin = createMob(world, "minecraft:piglin");
    piglin->setBaby(true);
    require(piglin->entityData().get<bool>(Mob::kDataPiglinBabyId),
            "piglin DATA_BABY_ID at slot 17");

    auto skeleton = createMob(world, "minecraft:skeleton");
    skeleton->uuid = {71, 72, 73, 74};
    skeleton->setPos({4.5, 64.0, 4.5});
    skeleton->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:bow", 1));
    skeleton->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:golden_helmet", 1));
    std::string error;
    const nbt::Tag tag = encodeEntityNbt(*skeleton, error);
    require(tag.isCompound(), "mob with equipment must encode: " + error);
    const DecodedGeneralEntity decoded = decodeEntityNbt(world, tag);
    require(decoded.status == DecodeStatus::Ok && decoded.entity,
            "mob with equipment must decode: " + decoded.detail);
    const auto *restored = dynamic_cast<const Mob *>(decoded.entity.get());
    require(restored != nullptr &&
                restored->getItemBySlot(EquipmentSlot::MainHand).id() == "minecraft:bow" &&
                restored->getItemBySlot(EquipmentSlot::Head).id() == "minecraft:golden_helmet",
            "mob equipment must round-trip through NBT");
  }
  std::cout << "mob_spawning aquatic_despawn_attributes_equipment=1" << std::endl;
}

void testAquaticAndFluidCheckSpawnObstruction() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  for (int x = 0; x < 6; ++x) {
    for (int z = 0; z < 6; ++z) {
      world.rawSetBlock(Pos{x, 60, z}, Blocks::WATER.defaultState());
      world.rawSetBlock(Pos{x, 61, z}, Blocks::WATER.defaultState());
      world.rawSetBlock(Pos{x, 62, z}, Blocks::WATER.defaultState());
      world.rawSetBlock(Pos{x + 8, 60, z}, Blocks::LAVA.defaultState());
      world.rawSetBlock(Pos{x + 8, 61, z}, Blocks::LAVA.defaultState());
    }
  }
  const Vec3 inWater{3.5, 61.0, 3.5};
  const Vec3 inLava{11.5, 60.5, 3.5};
  for (const char *id : {"minecraft:cod", "minecraft:salmon", "minecraft:squid",
                         "minecraft:glow_squid", "minecraft:axolotl",
                         "minecraft:dolphin", "minecraft:guardian",
                         "minecraft:drowned"}) {
    auto mob = createMob(world, id);
    require(mob != nullptr, std::string("createMob failed for ") + id);
    mob->setPos(inWater.x, inWater.y, inWater.z);
    require(mob->checkSpawnObstruction(world),
            std::string(id) + " must pass checkSpawnObstruction inside water");
  }
  {
    auto strider = createMob(world, "minecraft:strider");
    require(strider != nullptr, "createMob failed for minecraft:strider");
    strider->setPos(inLava.x, inLava.y, inLava.z);
    require(strider->checkSpawnObstruction(world),
            "strider must pass checkSpawnObstruction inside lava");
  }
  for (const char *id : {"minecraft:zombie", "minecraft:cow", "minecraft:pig"}) {
    auto mob = createMob(world, id);
    require(mob != nullptr, std::string("createMob failed for ") + id);
    mob->setPos(inWater.x, inWater.y, inWater.z);
    require(!mob->checkSpawnObstruction(world),
            std::string(id) + " must reject liquid in checkSpawnObstruction");
  }
  // Even aquatic mobs must still reject a blocking entity occupying the same AABB.
  auto blocker = createMob(world, "minecraft:squid");
  blocker->setPos(inWater.x, inWater.y, inWater.z);
  world.addEntity(blocker);
  auto overlapped = createMob(world, "minecraft:squid");
  overlapped->setPos(inWater.x, inWater.y, inWater.z);
  require(!overlapped->checkSpawnObstruction(world),
          "water mob must still fail checkSpawnObstruction when blocked by entity");
}

void testSignedOverflowRegressions();
void testSpawningP1Regressions();

} // namespace

int main(int argc, char **argv) {
  try {
    if (argc < 2) {
      std::cerr << "usage: mob_spawning_tests <worldgen26_1> [protocol775]"
                << '\n';
      return 1;
    }
    const std::filesystem::path worldgenDir = argv[1];
    testSupportedTypesCoverAssets(worldgenDir);
    testCheckDespawnPeaceful();
    testCheckDespawnInstantDistance();
    testCheckDespawnNoDespawnDistance();
    testCheckDespawnStatistical();
    testTickEntitiesCallsCheckDespawn();
    testNoActionTimeAdvancesInServerAiStep();
    testPersistenceExemptions();
    verifyMobRoundTrip("minecraft:cow");
    verifyMobRoundTrip("minecraft:zombie");
    verifyMobRoundTrip("minecraft:glow_squid");
    verifyMobRoundTrip("minecraft:zombified_piglin");
    testMobPassengerRoundTrip();
    testGeneralEntityRecord();
    testUnsupportedPaths();
    testFactoryUsesEntityTypeMetadata();
    testAquaticSurvivalAndCategoryDespawn();
    testAquaticAndFluidCheckSpawnObstruction();
#ifdef TUFF_HAVE_PROTOCOL
    require(argc >= 3, "protocol775 asset directory is required");
    testSerializerRegistryMatchesAssets(argv[2]);
    testProtocolSync(argv[2]);
    testProtocolEquipmentBabyAndJockey(argv[2]);
#else
    std::cout << "mob_spawning protocol_skipped=1" << std::endl;
#endif
    testSignedOverflowRegressions();
    testSpawningP1Regressions();
    std::cout << "mob spawning tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "mob spawning test failure: " << error.what() << '\n';
    return 1;
  }
}

namespace {

constexpr auto kIntMin = std::numeric_limits<std::int32_t>::min();
constexpr auto kIntMax = std::numeric_limits<std::int32_t>::max();

void testExtremeSlimeChunkSeed() {
  constexpr auto seed = std::numeric_limits<std::int64_t>::max();
  // Java's seedSlimeChunk polynomial and nextInt(10) give 0, 6 and 0.
  require(isSlimeChunk(seed, 16, 16) && !isSlimeChunk(seed, 1, 1) &&
              isSlimeChunk(seed, 123456, -50000),
          "Long.MAX_VALUE slime chunks must match Java's mixed seed rolls");
  require(isSlimeChunk(248349960517927LL, 0, 0),
          "a slime chunk roll must reject the first sample when it is out of range");
}

void testExtremeSpawnPackSize() {
  worldgen_ns::BiomeSpawnSettings settings;
  settings.creatureSpawnProbability = 0.5f;
  settings.spawners[mobCategoryIndex(MobCategory::Creature)] = {
      {"minecraft:cow", 1, kIntMax, 1}};

  const auto &step = worldgen_ns::ChunkPyramid::generationPyramid().getStepTo(
      worldgen_ns::ChunkStatusId::Spawn);
  const int radius = step.directDependencies().getRadius();
  const auto stride = static_cast<std::size_t>(2 * radius + 1);
  worldgen_ns::ProtoChunk chunk(ChunkTicketPos{0, 0}, -64, 384);
  std::vector<BaseChunk *> cache(stride * stride, nullptr);
  cache[cache.size() / 2] = &chunk;
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z)
      chunk.setBlockState(x, 63, z, Blocks::GRASS_BLOCK.defaultState(), 0);
  }
  worldgen_ns::WorldGenRegion region(step, chunk, std::move(cache), radius, 0);
  // The legacy RNG selects one pack of one cow from the full positive range.
  worldgen_ns::LegacyRandomSource random(240722931411572LL);
  require(worldgen_ns::spawnMobsForChunkGeneration(
              region, nullptr, settings, ChunkTicketPos{0, 0}, random, true) ==
              1,
          "chunk generation must sample a pack whose maxCount is INT32_MAX");
}

void testExtremeSpawnWeights() {
  const auto requireRejected = [](
      const std::vector<worldgen_ns::MobSpawnerData> &entries) {
    const WeightedSpawnList list(entries);
    Random runtimeRandom(0);
    worldgen_ns::LegacyRandomSource generationRandom(0);
    require(list.isEmpty() && !list.getRandom(runtimeRandom) &&
                !list.getRandom(generationRandom) &&
                !weightedSpawnListGetRandom(entries, runtimeRandom),
            "all weighted spawn samplers must reject invalid weights");
  };
  requireRejected({{"minecraft:cow", 1, 1, kIntMax},
                   {"minecraft:pig", 1, 1, 1}});
  requireRejected({{"minecraft:cow", 1, 1, 5},
                   {"minecraft:pig", 1, 1, -1}});

  const std::vector<worldgen_ns::MobSpawnerData> entries{
      {"minecraft:cow", 1, 1, 1000000000},
      {"minecraft:pig", 1, 1, 500000000}};
  Random random(0);
  const auto selected = weightedSpawnListGetRandom(entries, random);
  // Java rejects the first two draws for this bound.
  require(selected && selected->entityType == "minecraft:cow" &&
              random.nextInt() == -1690734402,
          "a valid large weight total must preserve Java's rejection sampling");
}

void testExtremeWanderingTraderData() {
  World world(-64, 320);
  world.rules.spawnWanderingTraders = true;
  spawnPlayer(world, {8.5, 64.0, 8.5});
  const auto check = [&](int delay, int chance, int expectedDelay,
                         int expectedChance, std::uint64_t expectedAttempts) {
    nbt::Tag saved = nbt::Tag::makeCompound();
    saved.put("spawn_delay", nbt::Tag::makeInt(delay));
    saved.put("spawn_chance", nbt::Tag::makeInt(chance));
    worldgen_ns::WanderingTraderSpawner spawner;
    spawner.loadNbt(saved);
    spawner.setTickDelayForTesting(1);
    worldgen_ns::CustomSpawnerStats stats;
    world.random.setSeed(0);
    spawner.tick(world, false, stats);
    require(spawner.spawnDelay() == expectedDelay &&
                spawner.spawnChance() == expectedChance &&
                stats.traderDelayAttempts == expectedAttempts,
            "trader timers and chance must wrap before applying Java's bounds");
  };
  check(kIntMin, kIntMax, kIntMax - 1199, kIntMax, 0);
  check(kIntMax, kIntMin, kIntMax - 1200, kIntMin, 0);
  check(1, kIntMax, 24000, 25, 1);
  check(1, kIntMin, 24000, 25, 1);
}

void testExtremeMerchantOffer() {
  MerchantOffer saved;
  saved.baseCostA = itemStack("minecraft:emerald", 2);
  saved.result = itemStack("minecraft:bread", 1);
  saved.uses = kIntMax;
  saved.maxUses = kIntMin;
  saved.demand = kIntMax;
  saved.specialPriceDiff = kIntMax;
  saved.priceMultiplier = 1.0f;
  auto offer = MerchantOffer::load(saved.save());
  require(offer && offer->getCostA().count == 1,
          "the final merchant price must wrap before clamping");
  offer->resetSpecialPriceDiff();
  require(offer->getCostA().count == 2,
          "the integer demand product must wrap before float multiplication");
  offer->updateDemand();
  require(offer->demand == -3, "restocking must wrap the Java demand update");

  offer->specialPriceDiff = kIntMax;
  offer->addToSpecialPriceDiff(1);
  offer->increaseUses();
  require(offer->specialPriceDiff == kIntMin && offer->uses == kIntMin,
          "merchant use and special price counters must wrap");

  offer->demand = 1;
  offer->specialPriceDiff = -kIntMax + 8;
  offer->priceMultiplier = std::numeric_limits<float>::max();
  require(offer->getCostA().count == 10,
          "an infinite demand bonus must saturate to INT32_MAX");
  offer->resetSpecialPriceDiff();
  offer->priceMultiplier = std::numeric_limits<float>::quiet_NaN();
  require(offer->getCostA().count == 2, "a NaN demand bonus must become zero");
}

void testExtremeSlimeSize() {
  Slime slime;
  slime.setSize(4, true);
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("Size", nbt::Tag::makeInt(kIntMax));
  slime.readAdditionalSaveData(tag);
  require(slime.entityData().get<int>(Mob::kDataSizeId) == 1,
          "a saved slime Size of INT32_MAX must wrap and clamp to size 1");
}

void testSignedOverflowRegressions() {
  testExtremeSlimeChunkSeed();
  testExtremeSpawnPackSize();
  testExtremeSpawnWeights();
  testExtremeWanderingTraderData();
  testExtremeMerchantOffer();
  testExtremeSlimeSize();
}

void testActiveSpawnBorderAndDragonPlacement() {
  World world;
  world.loadChunk(2, 0);
  world.loadChunk(3, 0);
  const Pos inside{40, 64, 8};
  const Pos outside{48, 64, 8};
  for (const Pos pos : {inside, outside})
    world.setBlock(pos.relative(Direction::Down), Blocks::STONE.defaultState());
  world.worldBorder().setCenter(40.0, 8.0);
  world.worldBorder().setSize(16.0);

  const auto *dragon = entityType("minecraft:ender_dragon");
  require(dragon && SpawnPlacements::instance().placementType(*dragon) ==
                        SpawnPlacementType::OnGround,
          "ender dragon must use ground placement");
  require(isSpawnPositionOk(world, inside, *dragon),
          "supported position inside the moved border should pass placement");
  require(!isSpawnPositionOk(world, outside, *dragon),
          "ground placement rejects the exclusive border edge");
  require(!isSpawnPositionOk(world, inside.relative(Direction::Up), *dragon),
          "dragon placement rejects unsupported air");
  world.worldBorder().setSize(18.0);
  require(isSpawnPositionOk(world, outside, *dragon),
          "widening the border makes the adjacent block eligible");
  require(worldgen_ns::canSpawnEntitiesInChunk(world, 2, 0) &&
              !worldgen_ns::canSpawnEntitiesInChunk(world, 3, 0),
          "natural spawning must check both corners against the active border");
  require(!worldgen_ns::isRightDistanceToPlayerAndSpawnPoint(
              world, 2, 0, outside, 625.0),
          "a pack cannot drift into an out-of-border neighboring chunk");
}

void testPatrolClockAndNeighboringChunks() {
  World world;
  world.setDifficulty(Difficulty::Normal);
  world.setSkyDarken(0);
  spawnPlayer(world, {0.5, 64.0, 0.5});
  // Seed 3 selects (37, -42), whose +/-10 block footprint crosses six chunks.
  for (int x = 1; x <= 2; ++x) {
    for (int z = -4; z <= -2; ++z) {
      if (x != 1 || z != -4)
        world.loadChunk(x, z);
    }
  }
  world.setBlock({37, 63, -42}, Blocks::STONE.defaultState());
  world.setGameTime(150000);
  world.setDayTime(120000);
  const auto attempt = [&] {
    worldgen_ns::PatrolSpawner spawner;
    worldgen_ns::CustomSpawnerStats stats;
    world.random.setSeed(3);
    spawner.tick(world, true, stats);
    return stats;
  };
  require(attempt().patrolChunksRejected == 1,
          "a missing diagonal patrol chunk prevents the attempt");
  world.loadChunk(1, -4);
  world.setDayTime(119999);
  require(attempt().patrolPillagers == 0,
          "the patrol gate uses the Overworld clock before tick 120000");
  world.setDayTime(120000);
  require(attempt().patrolPillagers > 0,
          "patrols are allowed at Overworld clock tick 120000");
}

void testCatNeighboringChunksAndSiegeReset() {
  World world;
  spawnPlayer(world, {0.5, 64.0, 0.5});
  // Seed 0 selects (12, -31). Leave one diagonally adjacent chunk unloaded.
  world.loadChunk(0, -2);
  world.loadChunk(0, -3);
  world.loadChunk(1, -2);
  const auto attempt = [&] {
    worldgen_ns::CatSpawner spawner;
    worldgen_ns::CustomSpawnerStats stats;
    world.random.setSeed(0);
    spawner.tick(world, false, stats);
    return stats;
  };
  require(attempt().catChunksRejected == 1,
          "cat spawns require their full chunk rectangle at negative Z");
  world.loadChunk(1, -3);
  require(attempt().catPlacementRejected == 1,
          "with all chunks ready, a cat attempt proceeds to ground placement");

  world.setSkyDarken(11);
  world.setDayTime(18001);
  worldgen_ns::VillageSiege siege;
  worldgen_ns::CustomSpawnerStats stats;
  siege.setSiegeStateForTesting(worldgen_ns::VillageSiege::State::SiegeTonight);
  siege.setHasSetupSiegeForTesting(true);
  siege.tick(world, false, stats);
  siege.tick(world, true, stats);
  require(siege.siegeState() == worldgen_ns::VillageSiege::State::SiegeDone &&
              !siege.hasSetupSiege(),
          "turning off enemy spawning clears the siege during the same night");
}

void testTraderLlamaUsesGroundPlacement() {
  World world;
  world.rules.spawnWanderingTraders = true;
  spawnPlayer(world, {0.5, 64.0, 0.5});
  // The trader's seed selects (-8, 5) for its first position probe.
  world.loadChunk(-1, 0);
  world.setBlock({-8, 63, 5}, Blocks::STONE.defaultState());
  worldgen_ns::WanderingTraderSpawner spawner(22);
  spawner.setTickDelayForTesting(1);
  spawner.setSpawnDelayForTesting(1);
  spawner.setSpawnChanceForTesting(100);
  world.random.setSeed(2);
  worldgen_ns::CustomSpawnerStats stats;
  spawner.tick(world, false, stats);
  require(stats.traderSuccesses == 1,
          "trader must spawn on the supported column");
  require(stats.traderLlamasSpawned > 0, "fixture must spawn a trader llama");
  for (const auto &entity : world.entities) {
    if (entity->typeName() == "minecraft:trader_llama") {
      require(entity->blockPosition() == Pos{-8, 64, 5},
              "trader llama must use the trader's heightmap and ground check");
    }
  }
}

void testOcelotGenerationObstruction() {
  const auto spawn = [](const Block &floor, int floorY,
                        const worldgen_ns::WorldGenRegionBorder &border,
                        std::int64_t regionSeed = 0,
                        std::int64_t decorationSeed = 240722931411572LL) {
    worldgen_ns::BiomeSpawnSettings settings;
    settings.creatureSpawnProbability = 0.5f;
    settings.spawners[mobCategoryIndex(MobCategory::Creature)] = {
        {"minecraft:ocelot", 1, 1, 1}};
    const auto &step = worldgen_ns::ChunkPyramid::generationPyramid().getStepTo(
        worldgen_ns::ChunkStatusId::Spawn);
    const int radius = step.directDependencies().getRadius();
    const auto stride = static_cast<std::size_t>(2 * radius + 1);
    worldgen_ns::ProtoChunk chunk(ChunkTicketPos{0, 0}, -64, 384);
    std::vector<BaseChunk *> cache(stride * stride, nullptr);
    cache[cache.size() / 2] = &chunk;
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z)
        chunk.setBlockState(x, floorY, z, floor.defaultState(), 0);
    }
    worldgen_ns::WorldGenRegion region(step, chunk, std::move(cache), radius,
                                       regionSeed);
    worldgen_ns::LegacyRandomSource random(decorationSeed);
    return worldgen_ns::spawnMobsForChunkGeneration(
        region, nullptr, settings, ChunkTicketPos{0, 0}, random, true, border);
  };
  require(spawn(Blocks::GRASS_BLOCK, 62, {}) > 0,
          "ocelot generation accepts grass at sea level");
  require(spawn(Blocks::GRASS_BLOCK, 61, {}) == 0,
          "ocelot generation rejects grass below sea level");
  require(spawn(Blocks::STONE, 62, {}) == 0,
          "ocelot generation rejects bright stone at sea level");
  // Seed 30 produces four zeros on the positional stream's nextInt(3).
  // Decoration seed 4096 starts exactly one pack if all attempts fail.
  require(spawn(Blocks::GRASS_BLOCK, 62, {}, 30, 4096) == 0,
          "ocelot placement uses the positional stream for all four attempts");

  WorldBorder border;
  border.setCenter(100.0, 100.0);
  border.setSize(20.0);
  const worldgen_ns::WorldGenRegionBorder snapshot(border);
  border.setCenter(0.0, 0.0);
  require(snapshot.isWithinBounds({90, 64, 90}) &&
              !snapshot.isWithinBounds({110, 64, 90}),
          "generation border snapshot keeps its original half-open bounds");
  require(spawn(Blocks::GRASS_BLOCK, 62, snapshot) == 0,
          "generation placement rejects a chunk outside the border snapshot");
}

void testMobBucketRestoration() {
  for (const bool dispense : {false, true}) {
    World world;
    world.loadChunk(0, 0);
    world.setBlock({8, 63, 8}, Blocks::STONE.defaultState());
    const auto makeBucket = [&](const Item &item, int age) {
      auto tag = nbt::Tag::makeCompound();
      tag.put("Health", nbt::Tag::makeFloat(3.0f));
      tag.put("Age", nbt::Tag::makeInt(age));
      tag.put("AgeLocked", nbt::Tag::makeByte(1));
      ItemComponentData data;
      data.setExtra("minecraft:bucket_entity_data",
                    std::move(tag));
      if (&item == &Items::AXOLOTL_BUCKET) {
        data.setExtra("minecraft:axolotl/variant",
                      nbt::Tag::makeString("blue"));
      }
      return withItemComponents(itemStack(item, 1), std::move(data));
    };
    const Pos dispenserPos{7, 64, 8};
    const BlockState dispenserState =
        Blocks::DISPENSER.defaultState().with("facing", "east");
    DispenserBlockEntity dispenser(dispenserPos);
    ServerPlayer player(world, Vec3{8.5, 66.0, 8.5});
    const auto release = [&](const Item &item, int age) {
      ItemStack bucket = makeBucket(item, age);
      if (dispense) {
        const DispenseSource source{world, dispenserPos, dispenserState,
                                    Direction::East, dispenser, 0};
        bucket = lookupDispenseBehavior(&item)(source, item, std::move(bucket));
      } else {
        ItemUseParams params;
        params.eyePos = {8.5, 66.0, 8.5};
        params.pitch = 90.0f;
        params.reach = 5.0;
        params.player = &player;
        require(useItemInAir(world, bucket, params).consumesAction(),
                "using a mob bucket must release its inhabitant");
      }
      require(bucket.is(Items::BUCKET), "mob release returns an empty bucket");
      world.setBlock({8, 64, 8}, Blocks::AIR.defaultState());
    };

    release(Items::AXOLOTL_BUCKET, -128);
    release(Items::TADPOLE_BUCKET, 5000);
    const Axolotl *axolotl = nullptr;
    const Tadpole *tadpole = nullptr;
    for (const auto &entity : world.entities) {
      if (const auto *released = dynamic_cast<const Axolotl *>(entity.get()))
        axolotl = released;
      if (const auto *released = dynamic_cast<const Tadpole *>(entity.get()))
        tadpole = released;
    }
    require(axolotl && axolotl->fromBucket() && axolotl->getAge() == -128 &&
                axolotl->isAgeLocked() && axolotl->health() == 3.0f &&
                axolotl->variant() == Axolotl::Variant::Blue,
            "axolotl release restores age, age lock, health and variant");
    require(tadpole && tadpole->tadpoleAge() == 5000 &&
                tadpole->isAgeLocked() && tadpole->health() == 3.0f,
            "tadpole release restores age, age lock and health");
  }
}

void testSpawningP1Regressions() {
  testActiveSpawnBorderAndDragonPlacement();
  testPatrolClockAndNeighboringChunks();
  testCatNeighboringChunksAndSiegeReset();
  testTraderLlamaUsesGroundPlacement();
  testOcelotGenerationObstruction();
  testMobBucketRestoration();
}

} // namespace
