#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/chunk/region.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace tuff;
using namespace tuff::entity_codec;

namespace {
void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}
void add(nbt::Tag &compound, std::string name, nbt::Tag value) {
  compound.put(std::move(name), std::move(value));
}
nbt::Tag number(std::uint8_t type, std::int64_t value) {
  return nbt::Tag::makeIntKind(type, value);
}
nbt::Tag real(std::uint8_t type, double value) {
  return nbt::Tag::makeRealKind(type, value);
}
nbt::Tag string(std::string value) {
  return nbt::Tag::makeString(value);
}
nbt::Tag list(std::uint8_t type, std::vector<nbt::Tag> values) {
  return nbt::Tag::makeList(type, std::move(values));
}
nbt::Tag realList(std::uint8_t type, std::initializer_list<double> values) {
  nbt::Tag tag = nbt::Tag::makeList(type);
  for (double value : values)
    tag.asList().push_back(real(type, value));
  return tag;
}

template <class T>
std::vector<T> project(const DecodedEntityChunk &decoded) {
  std::vector<T> result;
  for (const EntityRecord &record : decoded.records)
    if (const T *value = std::get_if<T>(&record.payload))
      result.push_back(*value);
  return result;
}
nbt::RootTag fixture() {
  nbt::RootTag root;
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "Position", nbt::Tag::makeIntArray({-1, -1}));
  nbt::Tag entity = nbt::Tag::makeCompound();
  add(entity, "id", string("minecraft:item"));
  add(entity, "UUID",
      nbt::Tag::makeIntArray(
          {1000665188, 1491226247, -1939110731, 1144620115}));
  add(entity, "Pos", realList(6, {-13.25, -58.2, -13.75}));
  add(entity, "Motion", realList(6, {0.125, 0.0, -0.125}));
  add(entity, "Rotation", realList(5, {0.0, 0.0}));
  add(entity, "Health", number(2, 5));
  add(entity, "Age", number(2, 17));
  add(entity, "PickupDelay", number(2, 200));
  nbt::Tag item = nbt::Tag::makeCompound();
  add(item, "id", string("minecraft:stone"));
  add(item, "count", number(3, 3));
  add(entity, "Item", std::move(item));
  add(entity, "OnGround", number(1, 0));
  add(entity, "Fire", number(2, 0));
  add(entity, "fall_distance", real(6, 0.0));
  add(entity, "Air", number(2, 300));
  add(entity, "PortalCooldown", number(3, 0));
  add(entity, "Invulnerable", number(1, 0));
  nbt::Tag entities = nbt::Tag::makeList(10);
  entities.asList().push_back(std::move(entity));
  add(root.value, "Entities", std::move(entities));
  return root;
}
TntEntityData tntFixture() {
  TntEntityData tnt;
  tnt.uuid = {31, 32, 33, 34};
  tnt.pos = {-13.75, -58.0, -13.25};
  tnt.motion = {0.0, 0.0, 0.0625};
  tnt.rotation = {0.0f, 0.0f};
  tnt.fuse = 47;
  tnt.explosionPower = 6.5f;
  return tnt;
}

MinecartEntityData minecartFixture() {
  MinecartEntityData entity;
  entity.uuid = {71, 72, 73, 74};
  entity.pos = {-13.25, -58.0, -13.75};
  entity.motion = {0.125, 0.02, 0.0625};
  entity.rotation = {90.0f, -10.0f};
  entity.flipped = true;
  entity.firstTick = false;
  return entity;
}

FallingBlockEntityData fallingFixture() {
  FallingBlockEntityData entity;
  entity.uuid = {51, 52, 53, 54};
  entity.pos = {-13.25, -58.0, -13.75};
  entity.motion = {0.0, -0.04, 0.0};
  entity.rotation = {0.0f, 0.0f};
  entity.time = 23;
  entity.dropItem = false;
  entity.cancelDrop = true;
  return entity;
}

ItemEntityData itemFixture(std::array<std::int32_t, 4> uuid, double x) {
  ItemEntityData item;
  item.uuid = uuid;
  item.pos = {x, -58.0, -13.5};
  item.motion = {0.125, 0.0, 0.0};
  item.rotation = {0.0f, 0.0f};
  item.age = 17;
  item.pickupDelay = 200;
  item.health = 5;
  item.itemId = "minecraft:stone";
  item.itemCount = 3;
  return item;
}

struct MixedOrderFixture {
  nbt::RootTag root;
  std::array<std::int32_t, 4> itemUuid{};
  std::array<std::int32_t, 4> tntUuid{};
  std::array<std::int32_t, 4> secondItemUuid{};
};

MixedOrderFixture mixedOrderFixture() {
  ItemEntityData first = itemFixture({1, 2, 3, 4}, -13.75);
  TntEntityData tnt = tntFixture();
  ItemEntityData second = itemFixture({41, 42, 43, 44}, -12.75);
  const std::array records{EntityRecord{first}, EntityRecord{tnt},
                           EntityRecord{second}};
  MixedOrderFixture fixture;
  fixture.root = entity_codec::emptyEntityRoot(-1, -1);
  fixture.itemUuid = first.uuid;
  fixture.tntUuid = tnt.uuid;
  fixture.secondItemUuid = second.uuid;
  std::string error;
  require(patchEntitySequence(fixture.root, records, error), error);
  return fixture;
}

void testStockStyleTntRecord() {
  // Direct tag form mirrors PrimedTnt.addAdditionalSaveData + Entity base
  // fields. It validates the codec without needing a live server restart.
  nbt::Tag entity = nbt::Tag::makeCompound();
  add(entity, "id", string("minecraft:tnt"));
  add(entity, "UUID", nbt::Tag::makeIntArray({31, 32, 33, 34}));
  add(entity, "Pos", realList(6, {-13.75, -58.0, -13.25}));
  add(entity, "Motion", realList(6, {0.0, 0.0, 0.0625}));
  add(entity, "Rotation", realList(5, {0.0, 0.0}));
  add(entity, "OnGround", number(1, 0));
  add(entity, "Fire", number(2, 0));
  add(entity, "fall_distance", real(6, 0.0));
  add(entity, "Air", number(2, 300));
  add(entity, "PortalCooldown", number(3, 0));
  add(entity, "Invulnerable", number(1, 0));
  add(entity, "fuse", number(2, 47));
  nbt::Tag state = nbt::Tag::makeCompound();
  add(state, "Name", string("minecraft:tnt"));
  nbt::Tag properties = nbt::Tag::makeCompound();
  add(properties, "unstable", string("false"));
  add(state, "Properties", std::move(properties));
  add(entity, "block_state", std::move(state));
  add(entity, "explosion_power", real(5, 6.5));
  std::string error;
  const auto decoded =
      decodeTntRecord(entity, -1, -1, error);
  require(decoded && error.empty() && decoded->fuse == 47 &&
              decoded->explosionPower == 6.5f &&
              decoded->uuid == std::array<std::int32_t, 4>{31, 32, 33, 34},
          "stock-shape tnt fields decode");
  nbt::Tag mixed = entity;
  add(mixed, "Passengers", list(10, {}));
  require(!decodeTntRecord(mixed, -1, -1, error),
          "unsupported tnt relation is rejected as a whole");
  nbt::Tag unstable = entity;
  unstable.asCompound()["block_state"].asCompound()["Properties"]
      .asCompound()["unstable"].stringRef() = "true";
  require(!decodeTntRecord(unstable, -1, -1, error),
          "nondefault tnt block state is rejected");
  std::cout << "entity_codec tnt_stock_fields=1 properties_default=1 "
               "unsupported_relation=1"
            << std::endl;
}

void testTntRoundTrip() {
  const TntEntityData tnt = tntFixture();
  nbt::RootTag root = entity_codec::emptyEntityRoot(-1, -1);
  std::string error;
  require(patchEntityItems(root, {}, {&tnt, 1}, error), error);
  DecodedEntityChunk decoded = decodeEntityChunk(encodeEntityChunk(root));
  const auto tnts = project<TntEntityData>(decoded);
  require(decoded.status == DecodeStatus::Ok && decoded.records.size() == 1 &&
              tnts.size() == 1,
          decoded.detail);
  const auto &roundTrip = tnts[0];
  require(roundTrip.uuid == tnt.uuid && roundTrip.pos == tnt.pos &&
              roundTrip.motion == tnt.motion &&
              roundTrip.fuse == tnt.fuse &&
              roundTrip.explosionPower == tnt.explosionPower,
          "primed tnt fields round-trip");
  const auto &savedState =
      root.value.asCompound()["Entities"].asList()[0].asCompound()["block_state"];
  require(savedState.get("Name")->asStringView() == "minecraft:tnt" &&
              savedState.get("Properties")
                      ->get("unstable")->asStringView() == "false",
          "codec writes vanilla default TNT block state properties");

  nbt::RootTag unknown = root;
  add(unknown.value.asCompound()["Entities"].asList()[0], "Owner", number(11, 0));
  require(decodeEntityChunk(encodeEntityChunk(unknown)).status ==
              DecodeStatus::Unsupported,
          "tnt owner is explicitly unsupported");
  nbt::RootTag custom = root;
  nbt::Tag state = nbt::Tag::makeCompound();
  add(state, "Name", string("minecraft:stone"));
  custom.value.asCompound()["Entities"].asList()[0].asCompound()["block_state"] =
      std::move(state);
  require(decodeEntityChunk(encodeEntityChunk(custom)).status ==
              DecodeStatus::Unsupported,
          "custom tnt block state is rejected atomically");
  std::cout << "entity_codec tnt_roundtrip=1 owner=unsupported "
               "custom_state=unsupported" << std::endl;
}

void testMixedEntitySequenceOrder() {
  MixedOrderFixture fixture = mixedOrderFixture();
  DecodedEntityChunk decoded =
      decodeEntityChunk(encodeEntityChunk(fixture.root));
  require(decoded.status == DecodeStatus::Ok && decoded.records.size() == 3,
          decoded.detail);
  const auto *first =
      std::get_if<ItemEntityData>(&decoded.records[0].payload);
  const auto *tnt =
      std::get_if<TntEntityData>(&decoded.records[1].payload);
  const auto *second =
      std::get_if<ItemEntityData>(&decoded.records[2].payload);
  require(first && first->uuid == fixture.itemUuid && tnt &&
              tnt->uuid == fixture.tntUuid && second &&
              second->uuid == fixture.secondItemUuid,
          "mixed item/tnt sequence survives decode and encode");
  std::cout << "entity_codec mixed_order=1" << std::endl;
}

void testExtendedFallingBlockRoundTrip() {
  World world;
  world.loadChunk(0, 0);
  auto anvil = std::make_shared<FallingBlockEntity>(
      world, Vec3{3.5, 100, 3.5}, defaultState("anvil"));
  anvil->uuid = {121, 122, 123, 124};
  anvil->setSilent(true);
  anvil->setInvulnerable(true);
  anvil->setNoGravity(true);
  anvil->commandTags.insert("tagged");
  anvil->portalCooldown = 8;
  anvil->setAirSupply(123);
  anvil->hurtEntities = false;
  anvil->time = 34;
  world.addEntity(anvil);
  auto snap = world.snapshotChunkItemEntities(0, 0);
  require(!snap.hasUnsupported && snap.records.size() == 1, snap.detail);
  auto root = emptyEntityRoot(0, 0);
  std::string error;
  require(patchEntitySequence(root, snap.records, error), error);
  auto decoded = decodeEntityChunk(encodeEntityChunk(root));
  require(decoded.status == DecodeStatus::Ok && decoded.records.size() == 1,
          decoded.detail);
  const auto *full = std::get_if<GeneralEntityData>(&decoded.records[0].payload);
  require(full != nullptr, "custom falling block must retain base entity data");
  World restored;
  restored.loadChunk(0, 0);
  auto result = decodeEntityNbt(restored, full->tag);
  auto copy = std::dynamic_pointer_cast<FallingBlockEntity>(result.entity);
  require(copy && copy->uuid == anvil->uuid && copy->isNoGravity() &&
              copy->isSilent() && copy->isInvulnerable() &&
              copy->commandTags.contains("tagged") && copy->time == 34 &&
              copy->portalCooldown == 8 && copy->airSupply() == 123 &&
              !copy->hurtEntities && copy->blockState == anvil->blockState,
          "falling block lost base state or explicit anvil damage setting");
  restored.addEntity(copy);
  restored.tick();
  require(copy->position.y == 100 && copy->time == 35,
          "restored no-gravity anvil stays suspended while ticking");

  for (const auto *key : {"Time", "Tags", "TileEntityData"}) {
    auto invalid = root;
    invalid.value.get("Entities")->asList()[0].put(key, nbt::Tag::makeInt(-1));
    require(decodeEntityChunk(encodeEntityChunk(invalid)).status ==
                DecodeStatus::Unsupported,
            "extended falling block must still validate stored fields");
  }
}

void testFallingBlockRoundTrip() {
  FallingBlockEntityData falling = fallingFixture();
  nbt::RootTag root = entity_codec::emptyEntityRoot(-1, -1);
  std::string error;
  const std::array records{EntityRecord{falling}};
  require(patchEntitySequence(root, records, error), error);
  DecodedEntityChunk decoded = decodeEntityChunk(encodeEntityChunk(root));
  const auto values = project<FallingBlockEntityData>(decoded);
  require(decoded.status == DecodeStatus::Ok && values.size() == 1,
          decoded.detail);
  const auto &value = values[0];
  require(value.uuid == falling.uuid && value.pos == falling.pos &&
              value.motion == falling.motion && value.time == 23 &&
              !value.dropItem && value.cancelDrop && !value.hurtEntities &&
              value.blockId == "minecraft:sand",
          "supported falling block fields round-trip");
  const auto &saved = root.value.asCompound()["Entities"].asList()[0];
  auto anvil = saved;
  anvil.erase("HurtEntities");
  anvil.asCompound()["BlockState"].put("Name", nbt::Tag::makeString("minecraft:anvil"));
  const auto legacy = decodeFallingBlockRecord(anvil, -1, -1, error);
  require(legacy && legacy->hurtEntities, "legacy record honors missing anvil damage flag");
  require(saved.get("BlockState")->get("Name")->asStringView() ==
                  "minecraft:sand" &&
              saved.get("BlockState")->asCompound().size() == 1 &&
              saved.get("Time")->asNumber() == 23 &&
              saved.get("DropItem")->asNumber() == 0 &&
              saved.get("CancelDrop")->asNumber() == 1 &&
              saved.get("HurtEntities")->asNumber() == 0 &&
              saved.get("FallHurtMax")->asNumber() == 40,
          "falling block writes the vanilla sand state shape");

  nbt::RootTag tile = root;
  add(tile.value.asCompound()["Entities"].asList()[0], "TileEntityData",
      nbt::Tag::makeCompound());
  require(decodeEntityChunk(encodeEntityChunk(tile)).status ==
              DecodeStatus::Unsupported,
          "falling block TileEntityData is rejected atomically");
  nbt::RootTag unsupported = root;
  unsupported.value.asCompound()["Entities"].asList()[0]
      .asCompound()["BlockState"].asCompound()["Name"].stringRef() =
      "minecraft:unregistered_falling_block";
  require(decodeEntityChunk(encodeEntityChunk(unsupported)).status ==
              DecodeStatus::Unsupported,
          "unsupported falling block state is rejected atomically");

  nbt::RootTag gravel = root;
  gravel.value.asCompound()["Entities"].asList()[0]
      .asCompound()["BlockState"].asCompound()["Name"].stringRef() = "minecraft:gravel";
  gravel.value.asCompound()["Entities"].asList()[0]
      .asCompound()["HurtEntities"].numberRef() = 1;
  gravel.value.asCompound()["Entities"].asList()[0]
      .asCompound()["FallHurtAmount"].realRef() = 6.0;
  gravel.value.asCompound()["Entities"].asList()[0]
      .asCompound()["FallHurtMax"].numberRef() = 40;
  const DecodedEntityChunk decodedGravel =
      decodeEntityChunk(encodeEntityChunk(gravel));
  const auto gravelValues = project<FallingBlockEntityData>(decodedGravel);
  require(decodedGravel.status == DecodeStatus::Ok &&
              gravelValues.size() == 1 &&
              gravelValues[0].blockId == "minecraft:gravel" &&
              gravelValues[0].hurtEntities &&
              gravelValues[0].fallDamagePerDistance == 6.0f &&
              gravelValues[0].fallDamageMax == 40,
          "registered falling block state and damage settings round-trip");

  nbt::RootTag badHurt = gravel;
  badHurt.value.asCompound()["Entities"].asList()[0]
      .asCompound()["FallHurtAmount"].realRef() = -1.0;
  require(decodeEntityChunk(encodeEntityChunk(badHurt)).status ==
              DecodeStatus::Unsupported,
          "negative falling block damage state is rejected");
  std::cout << "entity_codec falling_stock=1 tile_data=unsupported "
               "unsupported_state=rejected gravel_damage=1\n";
}

void testMixedEntitySequenceWithFalling() {
  ItemEntityData first = itemFixture({1, 2, 3, 4}, -13.75);
  FallingBlockEntityData falling = fallingFixture();
  TntEntityData tnt = tntFixture();
  ItemEntityData last = itemFixture({61, 62, 63, 64}, -12.75);
  nbt::RootTag root = entity_codec::emptyEntityRoot(-1, -1);
  const std::array records{EntityRecord{first}, EntityRecord{falling},
                           EntityRecord{tnt}, EntityRecord{last}};
  std::string error;
  require(patchEntitySequence(root, records, error), error);
  DecodedEntityChunk decoded = decodeEntityChunk(encodeEntityChunk(root));
  require(decoded.status == DecodeStatus::Ok && decoded.records.size() == 4,
          decoded.detail);
  const auto *fallingValue =
      std::get_if<FallingBlockEntityData>(&decoded.records[1].payload);
  require(std::holds_alternative<ItemEntityData>(decoded.records[0].payload) &&
              fallingValue && fallingValue->uuid == falling.uuid &&
              std::holds_alternative<TntEntityData>(decoded.records[2].payload) &&
              std::holds_alternative<ItemEntityData>(decoded.records[3].payload),
          "item/falling/tnt/item order survives codec");
  std::cout << "entity_codec mixed_falling_order=1" << std::endl;
}

void testMinecartRoundTrip() {
  MinecartEntityData minecart = minecartFixture();
  nbt::RootTag root = entity_codec::emptyEntityRoot(-1, -1);
  std::string error;
  const std::array records{EntityRecord{minecart}};
  require(patchEntitySequence(root, records, error), error);
  DecodedEntityChunk decoded = decodeEntityChunk(encodeEntityChunk(root));
  const auto values = project<MinecartEntityData>(decoded);
  require(decoded.status == DecodeStatus::Ok && values.size() == 1,
          decoded.detail);
  const auto &value = values[0];
  require(value.uuid == minecart.uuid && value.pos == minecart.pos &&
              value.motion == minecart.motion &&
              value.rotation == minecart.rotation && value.flipped &&
              !value.firstTick,
          "ordinary empty minecart fields round-trip");
  const auto &saved = root.value.asCompound()["Entities"].asList()[0];
  require(saved.get("HasTicked")->asNumber() == 0 &&
              saved.get("FlippedRotation")->asNumber() == 1 &&
              !saved.contains("DisplayState") &&
              !saved.contains("DisplayOffset"),
          "minecart writes vanilla empty-cart fields");
  nbt::RootTag display = root;
  add(display.value.asCompound()["Entities"].asList()[0], "DisplayState",
      nbt::Tag::makeCompound());
  require(decodeEntityChunk(encodeEntityChunk(display)).status ==
              DecodeStatus::Unsupported,
          "custom minecart display state is rejected atomically");
  nbt::RootTag offset = root;
  offset.value.asCompound()["Entities"].asList()[0]
      .put("DisplayOffset", number(3, 7));
  auto custom = decodeEntityChunk(encodeEntityChunk(offset));
  require(custom.status == DecodeStatus::Ok && custom.records.size() == 1,
          "custom minecart not routed to general storage");
  World destination;
  auto tree = decodeStoredEntity(
      destination, std::get<GeneralEntityData>(custom.records[0].payload).tag);
  auto *cart = dynamic_cast<Minecart *>(tree.entity.get());
  require(cart && cart->displayOffset == 7, "unoccupied cart lost offset");
  nbt::RootTag passengers = root;
  add(passengers.value.asCompound()["Entities"].asList()[0], "Passengers",
      list(10, {}));
  require(decodeEntityChunk(encodeEntityChunk(passengers)).status ==
              DecodeStatus::Unsupported,
          "minecart passengers are rejected atomically");
  std::cout << "entity_codec minecart_roundtrip=1 malformed_display=rejected "
               "offset=7 empty_passengers=rejected"
            << std::endl;
}

void testMinecartSequenceOrder() {
  ItemEntityData item = itemFixture({81, 82, 83, 84}, -13.75);
  MinecartEntityData minecart = minecartFixture();
  TntEntityData tnt = tntFixture();
  FallingBlockEntityData falling = fallingFixture();
  nbt::RootTag root = entity_codec::emptyEntityRoot(-1, -1);
  const std::array records{EntityRecord{item}, EntityRecord{minecart},
                           EntityRecord{tnt}, EntityRecord{falling}};
  std::string error;
  require(patchEntitySequence(root, records, error), error);
  DecodedEntityChunk decoded = decodeEntityChunk(encodeEntityChunk(root));
  require(decoded.status == DecodeStatus::Ok && decoded.records.size() == 4 &&
              std::holds_alternative<ItemEntityData>(
                  decoded.records[0].payload) &&
              std::holds_alternative<MinecartEntityData>(
                  decoded.records[1].payload) &&
              std::holds_alternative<TntEntityData>(
                  decoded.records[2].payload) &&
              std::holds_alternative<FallingBlockEntityData>(
                  decoded.records[3].payload),
          "item/minecart/tnt/falling sequence survives codec");
  std::cout << "entity_codec mixed_minecart_order=1" << std::endl;
}

void testRoundTrip() {
  nbt::RootTag root = fixture();
  const auto bytes = encodeEntityChunk(root);
  DecodedEntityChunk decoded = decodeEntityChunk(bytes);
  const auto items = project<ItemEntityData>(decoded);
  require(decoded.status == DecodeStatus::Ok && items.size() == 1,
          decoded.detail);
  const auto &item = items[0];
  require(item.uuid == std::array<std::int32_t, 4>{
                            1000665188, 1491226247, -1939110731, 1144620115} &&
              item.pos == std::array<double, 3>{-13.25, -58.2, -13.75} &&
              item.motion == std::array<double, 3>{0.125, 0.0, -0.125} &&
              item.age == 17 && item.pickupDelay == 200 &&
              item.health == 5 && item.itemId == "minecraft:stone" &&
              item.itemCount == 3 && !item.thrower.has_value() &&
              !item.owner.has_value(),
          "official item fields round-trip");

  // Thrower and Owner UUID round-trip through ItemEntityData chunk codec.
  ItemEntityData owned = itemFixture({5, 6, 7, 8}, -13.5);
  owned.thrower = std::array<std::int32_t, 4>{101, 102, 103, 104};
  owned.owner = std::array<std::int32_t, 4>{201, 202, 203, 204};
  nbt::RootTag ownedRoot = entity_codec::emptyEntityRoot(-1, -1);
  std::string ownedErr;
  const std::array ownedRecords{EntityRecord{owned}};
  require(patchEntitySequence(ownedRoot, ownedRecords, ownedErr), ownedErr);
  const DecodedEntityChunk ownedDecoded =
      decodeEntityChunk(encodeEntityChunk(ownedRoot));
  const auto ownedItems = project<ItemEntityData>(ownedDecoded);
  require(ownedDecoded.status == DecodeStatus::Ok && ownedItems.size() == 1 &&
              ownedItems[0].thrower == owned.thrower &&
              ownedItems[0].owner == owned.owner,
          "item Thrower and Owner UUIDs round-trip in ItemEntityData");

  // Thrower and Owner UUID round-trip through general entity NBT codec & snapshot.
  {
    World itemWorld;
    itemWorld.loadChunk(0, 0);
    auto itemEnt = std::make_shared<ItemEntity>(
        itemWorld, Vec3{4.5, 64.0, 4.5}, itemStack("minecraft:diamond", 2));
    itemEnt->uuid = {301, 302, 303, 304};
    itemEnt->thrower = std::array<std::int32_t, 4>{401, 402, 403, 404};
    itemEnt->owner = std::array<std::int32_t, 4>{501, 502, 503, 504};
    itemWorld.addEntity(itemEnt);

    const auto snap = itemWorld.snapshotChunkItemEntities(0, 0);
    require(!snap.hasUnsupported && snap.records.size() == 1, snap.detail);
    const auto *snapItem = std::get_if<ItemEntityData>(&snap.records[0].payload);
    require(snapItem && snapItem->thrower == itemEnt->thrower &&
                snapItem->owner == itemEnt->owner,
            "snapshotChunkItemEntities preserves Thrower and Owner");

    std::string genErr;
    const std::vector<const Entity *> roots{itemEnt.get()};
    const auto genBytes = encodeGeneralEntityChunk(0, 0, roots, genErr);
    require(!genBytes.empty(), "encodeGeneralEntityChunk item failed: " + genErr);
    World restoredWorld;
    restoredWorld.loadChunk(0, 0);
    const auto genDecoded = decodeGeneralEntityChunk(restoredWorld, genBytes);
    require(genDecoded.status == DecodeStatus::Ok &&
                genDecoded.roots.size() == 1,
            genDecoded.detail);
    const auto *restoredItem =
        dynamic_cast<const ItemEntity *>(genDecoded.roots[0].get());
    require(restoredItem && restoredItem->thrower == itemEnt->thrower &&
                restoredItem->owner == itemEnt->owner,
            "general entity codec preserves ItemEntity Thrower and Owner");
  }

  std::string error;
  require(patchEntityItems(root, {}, {}, error) && error.empty(),
          "empty entity snapshot patches");
  require(decodeEntityChunk(encodeEntityChunk(root)).records.empty(),
          "empty entity snapshot persists as an empty list");
}
void testRejections() {
  nbt::RootTag unknown = fixture();
  add(unknown.value.asCompound()["Entities"].asList()[0], "UnknownField",
      number(11, 0));
  require(decodeEntityChunk(encodeEntityChunk(unknown)).status ==
              DecodeStatus::Unsupported,
          "unknown entity fields are rejected");
  nbt::RootTag badOwner = fixture();
  add(badOwner.value.asCompound()["Entities"].asList()[0], "Owner",
      number(11, 0));
  require(decodeEntityChunk(encodeEntityChunk(badOwner)).status ==
              DecodeStatus::Unsupported,
          "malformed item Owner UUID array is rejected");
  nbt::RootTag nondefault = fixture();
  nondefault.value.asCompound()["Entities"].asList()[0]
      .asCompound()["Air"].numberRef() = 299;
  {
    auto chunk = decodeEntityChunk(encodeEntityChunk(nondefault));
    require(chunk.status == DecodeStatus::Ok && chunk.records.size() == 1,
            chunk.detail);
    World airWorld;
    auto tree = decodeStoredEntity(
        airWorld, std::get<GeneralEntityData>(chunk.records[0].payload).tag);
    require(tree.entity && tree.entity->airSupply() == 299,
            "nondefault item Air must survive disk decoding");
  }
  nbt::RootTag components = fixture();
  nbt::Tag values = nbt::Tag::makeCompound();
  add(values, "minecraft:custom", string("x"));
  add(components.value.asCompound()["Entities"].asList()[0].asCompound()["Item"],
      "components", std::move(values));
  const DecodedEntityChunk decodedComponents =
      decodeEntityChunk(encodeEntityChunk(components));
  require(decodedComponents.status == DecodeStatus::Ok &&
              decodedComponents.records.size() == 1 &&
              std::holds_alternative<GeneralEntityData>(
                  decodedComponents.records[0].payload),
          "component-bearing item entity decodes as GeneralEntityData");
  {
    World probe(-64, 320);
    const auto &rec = std::get<GeneralEntityData>(
        decodedComponents.records[0].payload);
    const auto materialized = entity_codec::decodeEntityNbt(probe, rec.tag);
    const auto *itemEnt =
        dynamic_cast<const ItemEntity *>(materialized.entity.get());
    require(materialized.status == DecodeStatus::Ok && itemEnt != nullptr &&
                itemEnt->item.components &&
                itemEnt->item.components->hasAnyExtra() &&
                itemEnt->item.components->getExtra("minecraft:custom") != nullptr &&
                itemEnt->item.components->getExtra("minecraft:custom")
                        ->asStringView() == "x",
            "component-bearing item entity preserves custom components");
  }
  nbt::RootTag badComponents = fixture();
  add(badComponents.value.asCompound()["Entities"].asList()[0]
          .asCompound()["Item"],
      "components", number(3, 1));
  require(decodeEntityChunk(encodeEntityChunk(badComponents)).status ==
              DecodeStatus::Unsupported,
          "malformed non-compound item components are rejected");
  nbt::RootTag duplicate = fixture();
  nbt::Tag copy = duplicate.value.asCompound()["Entities"].asList()[0];
  duplicate.value.asCompound()["Entities"].asList().push_back(std::move(copy));
  require(decodeEntityChunk(encodeEntityChunk(duplicate)).status ==
              DecodeStatus::Unsupported,
          "duplicate persisted UUIDs are rejected");
  nbt::RootTag wrong = fixture();
  wrong.value.asCompound()["Entities"].asList()[0]
      .asCompound()["Pos"].asList()[0].realRef() = 0;
  require(decodeEntityChunk(encodeEntityChunk(wrong)).status ==
              DecodeStatus::Unsupported,
          "entity positions outside the entity chunk are rejected");

  nbt::RootTag hugeMotion = fixture();
  hugeMotion.value.asCompound()["Entities"]
      .asList()[0].asCompound()["Motion"].asList()[0].realRef() = 1.0e300;
  const auto motionDecoded = decodeEntityChunk(encodeEntityChunk(hugeMotion));
  require(motionDecoded.status == DecodeStatus::Ok &&
              project<ItemEntityData>(motionDecoded)[0].motion[0] == 0.0,
          "oversized finite motion is zeroed like Entity.load");

  nbt::RootTag hugePosition = fixture();
  hugePosition.value.asCompound()["Entities"]
      .asList()[0].asCompound()["Pos"].asList()[0].realRef() = 1.0e300;
  require(decodeEntityChunk(encodeEntityChunk(hugePosition)).status ==
              DecodeStatus::Unsupported,
          "extreme finite position is clamped before out-of-chunk rejection");

  nbt::RootTag nanPosition = fixture();
  nanPosition.value.asCompound()["Entities"]
      .asList()[0].asCompound()["Pos"].asList()[0].realRef() =
      std::numeric_limits<double>::quiet_NaN();
  require(decodeEntityChunk(encodeEntityChunk(nanPosition)).status ==
              DecodeStatus::Unsupported,
          "NaN positions are rejected");

  ItemEntityData patchHuge;
  patchHuge.uuid = {20, 21, 22, 23};
  patchHuge.pos = {1.0e300, 0.0, -1.0};
  patchHuge.itemId = "minecraft:stone";
  patchHuge.itemCount = 1;
  nbt::RootTag patchRoot = fixture();
  std::string patchError;
  require(!patchEntityItems(patchRoot, {&patchHuge, 1}, {}, patchError) &&
              patchError.find("chunk") != std::string::npos,
          "save rejects extreme position before integer conversion");
  std::cout << "entity_codec motion_clamped=1 huge_position=rejected "
               "nan=rejected\n";
}
void testOfficial(const std::filesystem::path &regionDirectory) {
  const auto raw = region::readChunkNbt(regionDirectory, -1, -1);
  require(raw.status == region::ReadStatus::Found, raw.detail);
  DecodedEntityChunk decoded = decodeEntityChunk(raw.nbt);
  const auto items = project<ItemEntityData>(decoded);
  require(decoded.status == DecodeStatus::Ok && decoded.chunkX == -1 &&
              decoded.chunkZ == -1 && items.size() == 1 &&
              items[0].age == 17 && items[0].pickupDelay == 200 &&
              items[0].itemCount == 3,
          "official 26.1 item fixture decodes");
  std::cout << "official_item age=" << items[0].age
            << " pickup=" << items[0].pickupDelay << "\n";
}
} // namespace

void testGeneralStageE6Codec() {
  World world;
  world.loadChunk(0, 0);

  // Boat with ArmorStand passenger carrying custom pose & helmet equipment.
  auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 4.5},
                                     "minecraft:spruce_boat",
                                     "minecraft:spruce_boat");
  boat->uuid = {10, 20, 30, 40};
  auto stand = std::make_shared<ArmorStand>(world, Vec3{4.5, 64.0, 4.5});
  stand->uuid = {11, 21, 31, 41};
  stand->setSmall(true);
  stand->setShowArms(true);
  stand->setHeadPose({15.0f, -20.0f, 5.0f});
  stand->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:iron_helmet", 1));
  addEntityTreeToWorld(world, boat);
  world.addEntity(stand);
  require(stand->startRiding(*boat, true, false), "stand rides boat");

  // MinecartChest with items.
  auto chestCart =
      std::make_shared<MinecartChest>(world, Vec3{8.5, 64.0625, 8.5});
  chestCart->uuid = {12, 22, 32, 42};
  chestCart->setContainerItem(3, itemStack("minecraft:redstone", 17));
  world.addEntity(chestCart);

  // Glow ItemFrame, EndCrystal, ExperienceOrb, Arrow, SpectralArrow, EnderPearl.
  auto frame =
      std::make_shared<GlowItemFrame>(Pos{2, 65, 2}, Direction::North);
  frame->uuid = {13, 23, 33, 43};
  frame->setFramedItem(world, itemStack("minecraft:comparator", 1));
  frame->setRotation(world, 3);
  frame->fixed = true;
  world.addEntity(frame);

  auto crystal = std::make_shared<EndCrystal>(world, Vec3{10.5, 66.0, 10.5});
  crystal->uuid = {14, 24, 34, 44};
  crystal->showBottom = false;
  crystal->beamTarget = Pos{0, 128, 0};
  world.addEntity(crystal);

  auto orb = std::make_shared<ExperienceOrb>(world, Vec3{6.5, 64.0, 6.5}, 25);
  orb->uuid = {15, 25, 35, 45};
  world.addEntity(orb);

  auto arrow = std::make_shared<Arrow>();
  arrow->uuid = {16, 26, 36, 46};
  arrow->setPos({7.5, 65.0, 7.5});
  arrow->setCritArrow(true);
  arrow->setPierceLevel(2);
  world.addEntity(arrow);

  auto pearl = std::make_shared<ThrownEnderpearl>();
  pearl->uuid = {17, 27, 37, 47};
  pearl->setPos({9.5, 66.0, 9.5});
  pearl->setOwnerUuid({99, 98, 97, 96});
  world.addEntity(pearl);

  std::vector<const Entity *> roots{
      boat.get(), chestCart.get(), frame.get(), crystal.get(),
      orb.get(),  arrow.get(),     pearl.get(),
  };
  std::string error;
  // The standalone codec below bypasses both the live chunk snapshot and
  // the managed store's stricter entity-tree validation. Exercise both here.
  {
    auto bolt = std::make_shared<LightningBolt>();
    auto hook = std::make_shared<FishingHook>();
    bolt->setPos({3.5, 65.0, 3.5});
    hook->setPos({5.5, 65.0, 5.5});
    world.addEntity(bolt);
    world.addEntity(hook);
    require(!bolt->canSerialize() && !hook->canSerialize() &&
                world.entities.size() == roots.size() + 3,
            "both noSave entities must be present alongside the passenger");
    const auto snapshot = world.snapshotChunkItemEntities(0, 0);
    require(!snapshot.hasUnsupported, snapshot.detail);
    require(snapshot.records.size() == roots.size(),
            "noSave entities and nested armor stand must not become roots");
    auto root = emptyEntityRoot(0, 0);
    require(patchEntitySequence(root, snapshot.records, error), error);
    const auto chunk = decodeEntityChunk(encodeEntityChunk(root));
    require(chunk.status == DecodeStatus::Ok &&
                chunk.records.size() == roots.size(),
            "managed mixed entity chunk: " + chunk.detail);
    World target;
    target.loadChunk(0, 0);
    auto remaining = roots;
    for (const auto &record : chunk.records) {
      const auto *data = std::get_if<GeneralEntityData>(&record.payload);
      require(data != nullptr, "expected general entity record");
      const auto tree = decodeStoredEntity(target, data->tag);
      require(tree.status == DecodeStatus::Ok && tree.entity,
              "managed entity tree: " + tree.detail);
      const auto &saved = *tree.entity;
      const auto it = std::find_if(remaining.begin(), remaining.end(),
          [&](const Entity *e) { return e->uuid == saved.uuid; });
      require(it != remaining.end() && (*it)->typeName() == saved.typeName(),
              "managed entity type or UUID changed");
      if (saved.uuid == boat->uuid) {
        require(tree.entities.size() == 2 && saved.getPassengers().size() == 1 &&
                    saved.getPassengers().front()->uuid == stand->uuid,
                "managed boat lost armor stand passenger");
      } else {
        require(tree.entities.size() == 1, "unexpected managed passenger");
      }
      remaining.erase(it);
    }
    require(remaining.empty(), "missing managed entity root");
    // A valid UUID and position must not make an unknown type saveable.
    auto invalid = chunk.records;
    std::get<GeneralEntityData>(invalid.back().payload).tag.put(
        "id", string("minecraft:unknown_entity"));
    const auto before = encodeEntityChunk(root);
    std::string rejection;
    require(!patchEntitySequence(root, invalid, rejection) &&
                !rejection.empty() && encodeEntityChunk(root) == before,
            "unknown type must not overwrite the valid entity list");
    root.value.get("Entities")->asList().back().put(
        "id", string("minecraft:unknown_entity"));
    require(decodeEntityChunk(encodeEntityChunk(root)).status ==
                DecodeStatus::Unsupported,
            "unknown type must reject the whole mixed chunk");
  }
  const std::vector<std::uint8_t> encoded =
      encodeGeneralEntityChunk(0, 0, roots, error);
  require(!encoded.empty(), "encodeGeneralEntityChunk failed: " + error);

  World restored;
  restored.loadChunk(0, 0);
  DecodedGeneralEntityChunk decoded =
      decodeGeneralEntityChunk(restored, encoded);
  require(decoded.status == DecodeStatus::Ok,
          "decodeGeneralEntityChunk failed: " + decoded.detail);
  require(decoded.roots.size() == 7, "expected 7 decoded root entities");
  for (const auto &e : decoded.entities)
    restored.addEntity(e);

  // 7 roots + 1 passenger ArmorStand = 8 entities.
  require(restored.entities.size() == 8, "expected 8 restored entities");
  auto *restoredBoat =
      dynamic_cast<Boat *>(restored.entities[0].get());
  require(restoredBoat != nullptr &&
              restoredBoat->typeName() == "minecraft:spruce_boat",
          "restored boat mismatch");
  require(restoredBoat->getPassengers().size() == 1,
          "restored boat must re-link ArmorStand passenger");
  auto *restoredStand =
      dynamic_cast<ArmorStand *>(restoredBoat->getPassengers().front().get());
  require(restoredStand != nullptr && restoredStand->isSmall() &&
              restoredStand->showArms(),
          "restored ArmorStand flags mismatch");
  require(restoredStand->headPose().x == 15.0f &&
              restoredStand->headPose().y == -20.0f,
          "restored ArmorStand head pose mismatch");
  require(restoredStand->getItemBySlot(EquipmentSlot::Head).id() ==
              "minecraft:iron_helmet",
          "restored ArmorStand equipment mismatch");

  auto *restoredCart = dynamic_cast<MinecartChest *>(restored.entities[2].get());
  require(restoredCart != nullptr &&
              restoredCart->getContainerItem(3).id() == "minecraft:redstone" &&
              restoredCart->getContainerItem(3).count == 17,
          "restored MinecartChest items mismatch");

  auto *restoredFrame = dynamic_cast<ItemFrame *>(restored.entities[3].get());
  require(restoredFrame != nullptr && restoredFrame->isGlow() &&
              restoredFrame->fixed && restoredFrame->rotation() == 3 &&
              restoredFrame->framedItem().id() == "minecraft:comparator",
          "restored glow ItemFrame mismatch");

  auto *restoredCrystal = dynamic_cast<EndCrystal *>(restored.entities[4].get());
  require(restoredCrystal != nullptr && !restoredCrystal->showBottom &&
              restoredCrystal->beamTarget == std::optional<Pos>{{0, 128, 0}},
          "restored EndCrystal mismatch");

  auto *restoredOrb = dynamic_cast<ExperienceOrb *>(restored.entities[5].get());
  require(restoredOrb != nullptr && restoredOrb->xpValue == 25,
          "restored ExperienceOrb mismatch");

  auto *restoredArrow = dynamic_cast<Arrow *>(restored.entities[6].get());
  require(restoredArrow != nullptr && restoredArrow->isCritArrow() &&
              restoredArrow->pierceLevel() == 2,
          "restored Arrow mismatch");

  auto *restoredPearl =
      dynamic_cast<ThrownEnderpearl *>(restored.entities[7].get());
  require(restoredPearl != nullptr &&
              restoredPearl->ownerUuid() ==
                  (std::array<std::int32_t, 4>{99, 98, 97, 96}),
          "restored ThrownEnderpearl owner UUID mismatch");

  // S-1：受支持生物（zombie 在 supportedMobTypeIds 内）现在必须解码成 Mob；
  // 未建模的实体 id 仍必须显式 Unsupported（S-5 之前的 AI 生物不在白名单里）。
  nbt::Tag zombieTag = nbt::Tag::makeCompound();
  add(zombieTag, "id", nbt::Tag::makeString("minecraft:zombie"));
  add(zombieTag, "Pos",
      nbt::Tag::makeList(6, {nbt::Tag::makeDouble(4.5), nbt::Tag::makeDouble(64.0),
                             nbt::Tag::makeDouble(4.5)}));
  // Real 26.1 animal saves include both registry keys, even for a passenger.
  for (const auto id : {"minecraft:pig", "minecraft:cow"}) {
    auto animal = zombieTag;
    animal.put("id", nbt::Tag::makeString(id));
    animal.put("variant", nbt::Tag::makeString("minecraft:warm"));
    animal.put("sound_variant", nbt::Tag::makeString("minecraft:classic"));
    auto cart = zombieTag;
    cart.put("id", nbt::Tag::makeString("minecraft:minecart"));
    cart.put("Passengers", nbt::Tag::makeList(10, {animal}));
    auto tree = decodeStoredEntity(world, cart);
    require(tree.entities.size() == 2 && tree.detail.empty(), tree.detail);
    auto saved = encodeEntityNbt(*tree.entity, error);
    const auto *children = saved.get("Passengers");
    require(children && children->asList().size() == 1, "lost passenger");
    const auto &child = children->asList().front();
    require(child.get("variant") && child.get("sound_variant") &&
                child.get("variant")->asStringView() == "minecraft:warm" &&
                child.get("sound_variant")->asStringView() == "minecraft:classic",
            "registry keys must survive a passenger round trip");
    animal.put("unknown_saved_field", nbt::Tag::makeString("do not discard"));
    cart.put("Passengers", nbt::Tag::makeList(10, {animal}));
    auto incomplete = decodeStoredEntity(world, cart);
    require(incomplete.status == DecodeStatus::Unsupported && !incomplete.entity &&
                incomplete.entities.empty() &&
                incomplete.detail.find("unknown_saved_field") != std::string::npos,
            "a failed passenger must block a partial disk load");
  }
  {
    World loaded;
    loaded.loadChunk(0, 0);
    auto xp = std::make_shared<ExperienceOrb>(loaded, Vec3{4, 64, 4}, 7);
    xp->age = 123;
    xp->count = 3;
    loaded.addEntity(xp);
    require(xp->canSerialize(), "experience orb blocked managed chunk saves");
    auto snap = loaded.snapshotChunkItemEntities(0, 0);
    require(!snap.hasUnsupported && snap.records.size() == 1, snap.detail);
    auto root = emptyEntityRoot(0, 0);
    require(patchEntitySequence(root, snap.records, error), error);
    auto chunk = decodeEntityChunk(encodeEntityChunk(root));
    require(chunk.status == DecodeStatus::Ok && chunk.records.size() == 1,
            chunk.detail);
    auto decoded = decodeEntityNbt(
        loaded, std::get<GeneralEntityData>(chunk.records[0].payload).tag);
    auto *saved = dynamic_cast<ExperienceOrb *>(decoded.entity.get());
    require(saved && saved->xpValue == 7 && saved->count == 3 &&
                saved->age == 123 && saved->uuid == xp->uuid,
            "experience orb must survive the managed chunk codec");
  }
  {
    World loaded;
    loaded.loadChunk(0, 0);
    auto frame = std::make_shared<GlowItemFrame>(Pos{4, 65, 4}, Direction::West);
    loaded.addEntity(frame);
    frame->setFramedItem(loaded, itemStack("minecraft:diamond", 1));
    require(frame->canSerialize(), "glow frame blocked managed chunk saves");
    auto snap = loaded.snapshotChunkItemEntities(0, 0);
    require(!snap.hasUnsupported && snap.records.size() == 1, snap.detail);
    auto root = emptyEntityRoot(0, 0);
    require(patchEntitySequence(root, snap.records, error), error);
    auto chunk = decodeEntityChunk(encodeEntityChunk(root));
    require(chunk.status == DecodeStatus::Ok && chunk.records.size() == 1,
            chunk.detail);
    auto tree = decodeStoredEntity(
        loaded, std::get<GeneralEntityData>(chunk.records[0].payload).tag);
    auto *saved = dynamic_cast<GlowItemFrame *>(tree.entity.get());
    require(saved && saved->uuid == frame->uuid &&
                saved->framedItem().id() == "minecraft:diamond",
            "managed glow frame lost identity or item");
  }
  DecodedGeneralEntity zResult = decodeEntityNbt(world, zombieTag);
  require(zResult.status == DecodeStatus::Ok && zResult.entity &&
              dynamic_cast<Mob *>(zResult.entity.get()) != nullptr,
          "S-1 zombie must decode as Mob: " + zResult.detail);
  nbt::Tag unmodeledTag = zombieTag;
  unmodeledTag.put("id", nbt::Tag::makeString("minecraft:unknown_entity"));
  require(decodeEntityNbt(world, unmodeledTag).status ==
              DecodeStatus::Unsupported,
          "unmodeled entity must be rejected with Unsupported");

  // Player entities must not be serialized into chunk entity lists.
  auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5}, "P");
  require(encodeEntityNbt(*player, error).isEnd(),
          "player must not encode as chunk entity");
}

void testRegistryPersistence() {
  World world;
  world.loadChunk(0, 0);
  int count = 0;
  for (const auto &type : entityRegistry()) {
    const auto &id = type.name;
    const bool skip = id == "minecraft:player" || id == "minecraft:leash_knot" ||
                      id == "minecraft:lightning_bolt" || id == "minecraft:fishing_bobber";
    require(type.canSerialize == !skip && canSerializeEntityById(id) == !skip,
            "unexpected persistence policy " + id);
    if (skip || !isGeneralRoot(id))
      continue;
    auto ent = createEntityById(world, id, {5.5, 65, 5.5}, true);
    require(ent && ent->canSerialize() && ent->typeName() == id,
            "missing persistence factory " + id);
    ent->uuid = {1, 2, 3, ++count};
    ent->setPos({5.5, 65, 5.5});
    std::string error;
    auto tag = encodeEntityNbt(*ent, error);
    require(!tag.isEnd(), "encoding " + id + ": " + error);
    auto tree = decodeStoredEntity(world, tag);
    require(tree.status == DecodeStatus::Ok && tree.entity &&
                tree.entity->uuid == ent->uuid && tree.entity->typeName() == id,
            "restoring " + id + ": " + tree.detail);
  }
  require(count + 8 == int(entityRegistry().size()), "unexpected general root count");
  std::cout << "entity_codec registered general roots=" << count << '\n';
}

void testFallingAnvilDamageDefaults() {
  World world;
  world.loadChunk(0, 0);
  const Vec3 pos{3.5, 64.0, 3.5};
  auto input = [&](const char *block) {
    FallingBlockEntity original(world, pos, defaultState(block));
    original.uuid = {131, 1, 1, 1};
    std::string error;
    auto tag = encodeEntityNbt(original, error);
    require(error.empty() && tag.erase("HurtEntities") &&
                tag.erase("FallHurtAmount") && tag.erase("FallHurtMax"),
            "prepare falling block without damage fields");
    return tag;
  };
  auto decode = [&](const nbt::Tag &tag) {
    auto result = decodeEntityNbt(world, tag);
    auto block = std::dynamic_pointer_cast<FallingBlockEntity>(result.entity);
    require(result.status == DecodeStatus::Ok && block,
            "decode falling block: " + result.detail);
    return block;
  };
  for (const char *name : {"anvil", "chipped_anvil", "damaged_anvil", "sand"}) {
    auto block = decode(input(name));
    const bool anvil = std::string(name) != "sand";
    require(block->hurtEntities == anvil && block->fallDamagePerDistance == 0 &&
                block->fallDamageMax == 40,
            std::string("missing damage fields for ") + name);
    std::string error;
    const auto saved = encodeEntityNbt(*block, error);
    const auto *flag = saved.get("HurtEntities");
    require(error.empty() && flag && flag->type() == 1 &&
                flag->asNumber() == (anvil ? 1 : 0),
            "save resolved HurtEntities as a byte");
  }

  struct HitProbe final : LivingEntity {
    HitProbe() : LivingEntity("minecraft:villager") {}
    int hits = 0;
    float last = -1;
    DamageKind kind = DamageKind::Generic;
    bool hurtServer(World &, const DamageSource &source, float amount) override {
      ++hits;
      last = amount;
      kind = source.kind;
      return true;
    }
  };
  auto target = std::make_shared<HitProbe>();
  target->setPos(pos);
  world.addEntity(target);
  struct PlayerProbe final : ServerPlayer {
    using ServerPlayer::ServerPlayer;
    int hits = 0;
    bool hurtServer(World &, const DamageSource &, float) override {
      ++hits;
      return true;
    }
  };
  auto player = std::make_shared<PlayerProbe>(world, pos, "AnvilTarget");
  player->creative = true;
  world.addEntity(player);
  auto tag = input("anvil");
  auto block = decode(tag);
  block->causeFallDamage(world, 4.25, 1.0f, DamageKind::Fall);
  require(target->hits == 1 && target->last == 0 && target->kind == DamageKind::Anvil,
          "default anvil still dispatches zero damage");
  require(player->hits == 0, "exclude creative players");
  player->creative = false;
  player->setSpectator(true);
  add(tag, "FallHurtAmount", real(5, 2.5));
  add(tag, "FallHurtMax", number(3, 9));
  block = decode(tag);
  block->causeFallDamage(world, 4.25, 1.0f, DamageKind::Fall);
  require(target->hits == 2 && target->last == 9,
          "omitted HurtEntities enables capped anvil damage");
  require(player->hits == 0, "exclude spectator players");
  player->setSpectator(false);
  target->setHealth(0);
  block = decode(tag);
  block->causeFallDamage(world, 4.25, 1.0f, DamageKind::Fall);
  require(player->hits == 1 && target->hits == 2,
          "include survival players and exclude dead mobs");
  target->setHealth(10);
  add(tag, "HurtEntities", number(1, 0));
  block = decode(tag);
  block->causeFallDamage(world, 4.25, 1.0f, DamageKind::Fall);
  require(!block->hurtEntities && target->hits == 2 && player->hits == 1,
          "explicit false suppresses damage");
  add(tag, "HurtEntities", number(3, 256));
  require(!decode(tag)->hurtEntities, "HurtEntities uses the low byte");
  add(tag, "HurtEntities", real(6, 0.75));
  require(!decode(tag)->hurtEntities, "fractional boolean is floored");
  add(tag, "HurtEntities", string("false"));
  require(decode(tag)->hurtEntities, "non-numeric flag uses the anvil tag");
  auto sand = input("sand");
  add(sand, "HurtEntities", number(1, 1));
  require(decode(sand)->hurtEntities, "explicit true overrides non-anvil default");
}

void testVirtualSaveDataAndEntityFactory() {
  World world;
  world.loadChunk(0, 0);

  // Centralized entity factory checks (canonical + short IDs, all boats/rafts,
  // non-AI entities, supported mobs, and explicit rejections).
  require(canCreateEntityById("minecraft:zombie") &&
              canCreateEntityById("zombie") &&
              canCreateEntityById("minecraft:bamboo_raft") &&
              canCreateEntityById("bamboo_chest_raft") &&
              canCreateEntityById("minecraft:tnt_minecart") &&
              canCreateEntityById("spectral_arrow"),
          "canCreateEntityById accepts supported canonical and short IDs");
  require(!canCreateEntityById("minecraft:player") &&
              !canCreateEntityById("minecraft:unknown_entity") &&
              createEntityById(world, "minecraft:player") == nullptr &&
              createEntityById(world, "minecraft:unknown_entity") == nullptr,
          "factory rejects player and unmodeled entities");

  // Managed chunk serialization excludes players and transient entities.
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5}, "Steve");
  require(!player->canSerialize(), "ServerPlayer::canSerialize must be false");
  require(createEntityById(world, "minecraft:item", {}, true)->canSerialize(),
          "ItemEntity::canSerialize must be true");
  require(createEntityById(world, "minecraft:tnt", {}, true)->canSerialize(),
          "PrimedTnt::canSerialize must be true");
  require(createEntityById(world, "minecraft:falling_block", {}, true)
              ->canSerialize(),
          "FallingBlockEntity::canSerialize must be true");
  require(
      createEntityById(world, "minecraft:minecart", {}, true)->canSerialize(),
      "Minecart::canSerialize must be true");
  require(createEntityById(world, "minecraft:zombie", {}, true)->canSerialize(),
          "supported Mob::canSerialize must be true");
  require(createEntityById(world, "minecraft:armor_stand", {}, true)
              ->canSerialize(),
          "ArmorStand::canSerialize matches managed-chunk persistence gate");

  auto roundTrip = [&](const Entity &src) -> std::shared_ptr<Entity> {
    std::string err;
    nbt::Tag encoded = encodeEntityNbt(src, err);
    require(encoded.isCompound() && err.empty(),
            "encodeEntityNbt failed for " + src.typeName() + ": " + err);
    DecodedGeneralEntity dec = decodeEntityNbt(world, encoded);
    require(dec.status == DecodeStatus::Ok && dec.entity != nullptr,
            "decodeEntityNbt failed for " + src.typeName() + ": " + dec.detail);
    return dec.entity;
  };

  // PrimedTnt
  {
    auto tnt = std::make_shared<PrimedTnt>(world, Vec3{2.5, 64.0, 2.5}, Vec3{});
    tnt->uuid = {101, 1, 1, 1};
    tnt->fuse = 37;
    tnt->explosionPower = 5.5f;
    tnt->blockState = defaultState("stone");
    auto out = std::dynamic_pointer_cast<PrimedTnt>(roundTrip(*tnt));
    require(out && out->fuse == 37 && std::abs(out->explosionPower - 5.5f) < 1e-6f &&
                out->blockState == defaultState("stone"),
            "PrimedTnt virtual save data round-trip");
  }

  // FallingBlockEntity
  {
    auto fb = std::make_shared<FallingBlockEntity>(world, Vec3{3.5, 68.0, 3.5},
                                                   defaultState("gravel"));
    fb->uuid = {102, 1, 1, 1};
    fb->time = 19;
    fb->dropItem = false;
    fb->cancelDrop = true;
    fb->setHurtsEntities(2.5f, 30);
    nbt::Tag tile = nbt::Tag::makeCompound();
    add(tile, "Custom", number(3, 7));
    fb->blockData = tile;
    auto out = std::dynamic_pointer_cast<FallingBlockEntity>(roundTrip(*fb));
    require(out && out->blockState == defaultState("gravel") && out->time == 19 &&
                !out->dropItem && out->cancelDrop && out->hurtEntities &&
                std::abs(out->fallDamagePerDistance - 2.5f) < 1e-6f &&
                out->fallDamageMax == 30 && out->blockData.has_value(),
            "FallingBlockEntity virtual save data round-trip");
  }

  // Minecart variants (plain + Hopper + TNT + Furnace) & ChestBoat (bamboo_chest_raft)
  {
    auto cart = std::make_shared<Minecart>(world, Vec3{4.5, 64.0, 4.5});
    cart->uuid = {103, 1, 1, 1};
    cart->displayOffset = 12;
    cart->flipped = true;
    cart->restoreFirstTick(false);
    cart->customDisplayBlock = defaultState("redstone_block");
    auto out = std::dynamic_pointer_cast<Minecart>(roundTrip(*cart));
    require(out && out->displayOffset == 12 && out->flipped && !out->isFirstTick() &&
                out->customDisplayBlock == defaultState("redstone_block"),
            "Minecart virtual save data round-trip");

    // Entity.saveWithoutId (Entity.java:1990-1994): passenger serializes
    // (vehicle.x, passenger.y, vehicle.z) even before first rideTick().
    auto passenger = createEntityById(world, "minecraft:villager",
                                      Vec3{4.5, 64.0, 6.5}, true);
    require(passenger && passenger->startRiding(*cart, true, false),
            "villager mounts minecart for Pos serialization check");
    std::string perr;
    const nbt::Tag pTag = encodeEntityNbt(*passenger, perr);
    require(pTag.isCompound() && perr.empty(),
            "encodeEntityNbt passenger succeeds: " + perr);
    const nbt::Tag *posTag = pTag.get("Pos");
    require(posTag && posTag->isList() && posTag->asList().size() == 3 &&
                std::abs(posTag->asList()[0].asReal() - 4.5) < 1e-6 &&
                std::abs(posTag->asList()[1].asReal() - 64.0) < 1e-6 &&
                std::abs(posTag->asList()[2].asReal() - 4.5) < 1e-6,
            "passenger Pos NBT uses vehicle X/Z and passenger Y");
    passenger->stopRiding();
  }
  {
    auto hopper = std::make_shared<MinecartHopper>(world, Vec3{4.5, 64.0, 5.5});
    hopper->uuid = {104, 1, 1, 1};
    hopper->enabled = false;
    hopper->setContainerItem(2, itemStack("minecraft:iron_ingot", 9));
    auto out = std::dynamic_pointer_cast<MinecartHopper>(roundTrip(*hopper));
    require(out && !out->enabled &&
                out->getContainerItem(2).id() == "minecraft:iron_ingot" &&
                out->getContainerItem(2).count == 9,
            "MinecartHopper virtual save data round-trip");
  }
  {
    auto tntCart = std::make_shared<MinecartTNT>(world, Vec3{5.5, 64.0, 5.5});
    tntCart->uuid = {105, 1, 1, 1};
    tntCart->fuse = 42;
    tntCart->explosionPowerBase = 6.0f;
    tntCart->explosionSpeedFactor = 1.5f;
    auto out = std::dynamic_pointer_cast<MinecartTNT>(roundTrip(*tntCart));
    require(out && out->fuse == 42 &&
                std::abs(out->explosionPowerBase - 6.0f) < 1e-6f &&
                std::abs(out->explosionSpeedFactor - 1.5f) < 1e-6f,
            "MinecartTNT virtual save data round-trip");
  }
  {
    auto furnace =
        std::make_shared<MinecartFurnace>(world, Vec3{6.5, 64.0, 5.5});
    furnace->uuid = {106, 1, 1, 1};
    furnace->fuel = 1800;
    furnace->pushForce = {0.25, 0.0, -0.5};
    auto out = std::dynamic_pointer_cast<MinecartFurnace>(roundTrip(*furnace));
    require(out && out->fuel == 1800 &&
                std::abs(out->pushForce.x - 0.25) < 1e-6 &&
                std::abs(out->pushForce.z + 0.5) < 1e-6,
            "MinecartFurnace virtual save data round-trip");
  }
  {
    auto raft = std::make_shared<ChestRaft>(world, Vec3{7.5, 64.0, 5.5});
    raft->uuid = {107, 1, 1, 1};
    raft->setContainerItem(5, itemStack("minecraft:bamboo", 12));
    auto out = std::dynamic_pointer_cast<ChestBoat>(roundTrip(*raft));
    require(out && out->typeName() == "minecraft:bamboo_chest_raft" &&
                out->getContainerItem(5).id() == "minecraft:bamboo" &&
                out->getContainerItem(5).count == 12,
            "ChestBoat (bamboo_chest_raft) virtual save data round-trip");
  }

  // SpectralArrow
  {
    auto spec = std::make_shared<SpectralArrow>();
    spec->uuid = {108, 1, 1, 1};
    spec->setPos({8.5, 65.0, 8.5});
    spec->setOwnerUuid({7, 8, 9, 10});
    spec->pickup = AbstractArrow::Pickup::Allowed;
    spec->shakeTime = 4;
    spec->setBaseDamage(3.5);
    spec->setCritArrow(true);
    spec->setPierceLevel(3);
    spec->setInGround(true);
    spec->setLife(120);
    spec->duration = 350;
    auto out = std::dynamic_pointer_cast<SpectralArrow>(roundTrip(*spec));
    require(out && out->ownerUuid() == (std::array<std::int32_t, 4>{7, 8, 9, 10}) &&
                out->pickup == AbstractArrow::Pickup::Allowed &&
                out->shakeTime == 4 && std::abs(out->baseDamage() - 3.5) < 1e-6 &&
                out->isCritArrow() && out->pierceLevel() == 3 &&
                out->isInGround() && out->life() == 120 && out->duration == 350,
            "SpectralArrow virtual save data round-trip");
  }

  // Mob variants: Slime (Size -> MaxHealth before Health), Zombie (IsBaby),
  // Cow (Age), WanderingTrader (DespawnDelay + CustomName + Leashed).
  {
    auto slime = createMob(world, "minecraft:slime");
    slime->uuid = {109, 1, 1, 1};
    slime->setPos({3.5, 64.0, 3.5});
    slime->setSize(4, true);
    slime->setHealth(12.0f);
    auto out = std::dynamic_pointer_cast<Mob>(roundTrip(*slime));
    require(out && out->getSize() == 4 &&
                std::abs(out->maxHealth() - 16.0f) < 1e-6f &&
                std::abs(out->health() - 12.0f) < 1e-6f,
            "Slime Size and Health round-trip via virtual Mob save data");
  }
  {
    auto zombie = createMob(world, "minecraft:zombie");
    zombie->uuid = {110, 1, 1, 1};
    zombie->setPos({4.5, 64.0, 4.5});
    zombie->setBaby(true);
    zombie->setPersistenceRequired();
    zombie->setNoAi(true);
    zombie->setLeftHanded(true);
    zombie->setCanPickUpLoot(true);
    auto out = std::dynamic_pointer_cast<Mob>(roundTrip(*zombie));
    require(out && out->isBaby() && out->isPersistenceRequired() &&
                out->isNoAi() && out->isLeftHanded() && out->canPickUpLoot(),
            "Zombie baby & flags round-trip");
  }
  {
    auto cow = createMob(world, "minecraft:cow");
    cow->uuid = {111, 1, 1, 1};
    cow->setPos({5.5, 64.0, 4.5});
    cow->setAge(-12345);
    auto out = std::dynamic_pointer_cast<Mob>(roundTrip(*cow));
    require(out && out->getAge() == -12345 && out->isBaby(),
            "Ageable Mob Age round-trip");
  }
  {
    auto trader = createMob(world, "minecraft:wandering_trader");
    trader->uuid = {112, 1, 1, 1};
    trader->setPos({6.5, 64.0, 4.5});
    trader->setDespawnDelay(48000);
    trader->setLeashed(true);
    trader->setCustomName(std::string(R"({"text":"Trader"})"));
    trader->setCustomNameVisible(true);
    auto out = std::dynamic_pointer_cast<Mob>(roundTrip(*trader));
    require(out && out->getDespawnDelay() == 48000 && out->isLeashed() &&
                out->customName() == std::optional<std::string>(R"({"text":"Trader"})") &&
                out->isCustomNameVisible(),
            "WanderingTrader DespawnDelay/Leashed/CustomName round-trip");
  }

  // Direct virtual addAdditionalSaveData / readAdditionalSaveData call on Entity&.
  {
    auto orbSrc = std::make_shared<ExperienceOrb>(world, Vec3{2.5, 64.0, 2.5}, 17);
    orbSrc->age = 88;
    orbSrc->health = 3;
    orbSrc->count = 5;
    nbt::Tag compound = nbt::Tag::makeCompound();
    const Entity &baseSrc = *orbSrc;
    baseSrc.addAdditionalSaveData(compound);
    auto orbDst = std::make_shared<ExperienceOrb>(world, Vec3{0.0, 64.0, 0.0}, 1);
    Entity &baseDst = *orbDst;
    baseDst.readAdditionalSaveData(compound);
    require(orbDst->xpValue == 17 && orbDst->age == 88 &&
                orbDst->health == 3 && orbDst->count == 5,
            "direct Entity::addAdditionalSaveData/readAdditionalSaveData works");
  }
}

int main(int argc, char **argv) {
  try {
    if (argc == 3 && std::string(argv[1]) == "--decode-tnt") {
      std::ifstream input(argv[2], std::ios::binary);
      require(input.good(), "open official-generated TNT NBT");
      const std::vector<std::uint8_t> bytes{
          std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
      DecodedEntityChunk decoded = decodeEntityChunk(bytes);
      require(decoded.status == DecodeStatus::Ok &&
                  decoded.records.size() == 3 &&
                  std::holds_alternative<ItemEntityData>(
                      decoded.records[0].payload) &&
                  std::holds_alternative<TntEntityData>(
                      decoded.records[1].payload) &&
                  std::get<TntEntityData>(decoded.records[1].payload).uuid ==
                      std::array<std::int32_t, 4>{31, 32, 33, 34} &&
                  std::get<TntEntityData>(decoded.records[1].payload).fuse ==
                      47 &&
                  std::get<TntEntityData>(decoded.records[1].payload).motion ==
                      std::array<double, 3>{0.0, 0.0, 0.0625} &&
                  std::holds_alternative<ItemEntityData>(
                      decoded.records[2].payload),
              decoded.detail);
      std::cout << "entity_codec official_codec_input=1 order=item,tnt,item"
                << std::endl;
      return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--decode-falling") {
      std::ifstream input(argv[2], std::ios::binary);
      require(input.good(), "open official-generated falling block NBT");
      const std::vector<std::uint8_t> bytes{
          std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
      DecodedEntityChunk decoded = decodeEntityChunk(bytes);
      require(decoded.status == DecodeStatus::Ok &&
                  decoded.records.size() == 4 &&
                  std::holds_alternative<ItemEntityData>(
                      decoded.records[0].payload) &&
                  std::holds_alternative<FallingBlockEntityData>(
                      decoded.records[1].payload) &&
                  std::get<FallingBlockEntityData>(
                      decoded.records[1].payload).uuid ==
                      std::array<std::int32_t, 4>{51, 52, 53, 54} &&
                  std::holds_alternative<TntEntityData>(
                      decoded.records[2].payload) &&
                  std::holds_alternative<ItemEntityData>(
                      decoded.records[3].payload),
              decoded.detail);
      std::cout << "entity_codec official_falling_input=1"
                   " order=item,falling,tnt,item" << std::endl;
      return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--decode-minecart") {
      std::ifstream input(argv[2], std::ios::binary);
      require(input.good(), "open official-generated minecart NBT");
      const std::vector<std::uint8_t> bytes{
          std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
      DecodedEntityChunk decoded = decodeEntityChunk(bytes);
      require(decoded.status == DecodeStatus::Ok &&
                  decoded.records.size() == 4 &&
                  std::holds_alternative<ItemEntityData>(
                      decoded.records[0].payload) &&
                  std::holds_alternative<MinecartEntityData>(
                      decoded.records[1].payload) &&
                  std::get<MinecartEntityData>(
                      decoded.records[1].payload).uuid ==
                      std::array<std::int32_t, 4>{71, 72, 73, 74} &&
                  std::holds_alternative<TntEntityData>(
                      decoded.records[2].payload) &&
                  std::holds_alternative<FallingBlockEntityData>(
                      decoded.records[3].payload),
              decoded.detail);
      std::cout << "entity_codec official_minecart_input=1"
                   " order=item,minecart,tnt,falling" << std::endl;
      return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--emit-minecart") {
      ItemEntityData item = itemFixture({81, 82, 83, 84}, -13.75);
      MinecartEntityData minecart = minecartFixture();
      TntEntityData tnt = tntFixture();
      FallingBlockEntityData falling = fallingFixture();
      nbt::RootTag root = entity_codec::emptyEntityRoot(-1, -1);
      const std::array records{EntityRecord{item}, EntityRecord{minecart},
                               EntityRecord{tnt}, EntityRecord{falling}};
      std::string error;
      require(patchEntitySequence(root, records, error), error);
      const auto bytes = encodeEntityChunk(root);
      std::ofstream output(argv[2], std::ios::binary | std::ios::trunc);
      output.write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
      require(output.good(), "write C++ minecart codec fixture");
      std::cout << "entity_codec emitted mixed minecart NBT bytes="
                << bytes.size() << std::endl;
      return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--emit-falling") {
      ItemEntityData first = itemFixture({1, 2, 3, 4}, -13.75);
      FallingBlockEntityData falling = fallingFixture();
      TntEntityData tnt = tntFixture();
      ItemEntityData last = itemFixture({61, 62, 63, 64}, -12.75);
      nbt::RootTag root = entity_codec::emptyEntityRoot(-1, -1);
      const std::array records{EntityRecord{first}, EntityRecord{falling},
                               EntityRecord{tnt}, EntityRecord{last}};
      std::string error;
      require(patchEntitySequence(root, records, error), error);
      const auto bytes = encodeEntityChunk(root);
      std::ofstream output(argv[2], std::ios::binary | std::ios::trunc);
      output.write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
      require(output.good(), "write C++ falling block codec fixture");
      std::cout << "entity_codec emitted mixed falling NBT bytes="
                << bytes.size() << std::endl;
      return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--emit-tnt") {
      MixedOrderFixture fixture = mixedOrderFixture();
      const auto bytes = encodeEntityChunk(fixture.root);
      std::ofstream output(argv[2], std::ios::binary | std::ios::trunc);
      output.write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
      require(output.good(), "write C++ TNT codec fixture");
      std::cout << "entity_codec emitted mixed item/tnt NBT bytes="
                << bytes.size() << std::endl;
      return 0;
    }
    testRoundTrip();
    if (argc == 1) {
      testStockStyleTntRecord();
      testTntRoundTrip();
      testMixedEntitySequenceOrder();
      testFallingBlockRoundTrip();
      testExtendedFallingBlockRoundTrip();
      testMixedEntitySequenceWithFalling();
      testMinecartRoundTrip();
      testMinecartSequenceOrder();
      testGeneralStageE6Codec();
      testRegistryPersistence();
      testFallingAnvilDamageDefaults();
      testVirtualSaveDataAndEntityFactory();
    }
    testRejections();
    if (argc == 2)
      testOfficial(argv[1]);
    std::cout << "entity codec tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "entity codec test failure: " << error.what() << '\n';
    return 1;
  }
}
