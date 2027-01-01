#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/core/hash.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
namespace {

using EntityFactoryFn = std::shared_ptr<Entity> (*)(World &, std::string_view,
                                                    Vec3, bool);

struct EntityFactoryEntry {
  std::string_view id;
  EntityFactoryFn create;
};

Pos floorBlockPos(Vec3 pos) {
  return Pos{static_cast<int>(std::floor(pos.x)),
             static_cast<int>(std::floor(pos.y)),
             static_cast<int>(std::floor(pos.z))};
}

std::shared_ptr<Entity> makePlainBoat(World &world, std::string_view id,
                                      Vec3 pos, bool) {
  return std::make_shared<Boat>(world, pos, std::string(id), std::string(id));
}

std::shared_ptr<Entity> makeRaft(World &world, std::string_view id, Vec3 pos,
                                 bool) {
  return std::make_shared<Raft>(world, pos, std::string(id), std::string(id));
}

std::shared_ptr<Entity> makeChestBoat(World &world, std::string_view id,
                                      Vec3 pos, bool) {
  return std::make_shared<ChestBoat>(world, pos, std::string(id),
                                     std::string(id));
}

std::shared_ptr<Entity> makeChestRaft(World &world, std::string_view id,
                                      Vec3 pos, bool) {
  return std::make_shared<ChestRaft>(world, pos, std::string(id),
                                     std::string(id));
}

template <class T>
std::shared_ptr<Entity> makePosLessEntity(World &, std::string_view, Vec3 pos,
                                          bool) {
  auto e = std::make_shared<T>();
  e->setPos(pos);
  e->oldPosition = pos;
  return e;
}

// 全部非 AI 已建模实体的集中式工厂表（含 26.1 全部 20 种木船/竹筏/运输船变体）。
// 编解码器与 `/summon` 共享此注册表与 `supportedMobTypeIds()`，不再分散硬编码实体 ID 字符串。
constexpr auto kNonMobFactories = std::to_array<EntityFactoryEntry>({
    {"minecraft:item",
     [](World &world, std::string_view, Vec3 pos,
        bool forRestore) -> std::shared_ptr<Entity> {
       if (forRestore) {
         return std::make_shared<ItemEntity>(world, pos, ItemStack{}, Vec3{},
                                             RestoreFromStorageTag{});
       }
       return std::make_shared<ItemEntity>(world, pos, ItemStack{});
     }},
    {"minecraft:tnt",
     [](World &world, std::string_view, Vec3 pos,
        bool forRestore) -> std::shared_ptr<Entity> {
       if (forRestore)
         return std::make_shared<PrimedTnt>(world, pos, Vec3{});
       return std::make_shared<PrimedTnt>(world, pos);
     }},
    {"minecraft:falling_block",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<FallingBlockEntity>(world, pos,
                                                   defaultState("sand"));
     }},
    {"minecraft:minecart",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<Minecart>(world, pos);
     }},
    {"minecraft:chest_minecart",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<MinecartChest>(world, pos);
     }},
    {"minecraft:hopper_minecart",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<MinecartHopper>(world, pos);
     }},
    {"minecraft:tnt_minecart",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<MinecartTNT>(world, pos);
     }},
    {"minecraft:furnace_minecart",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<MinecartFurnace>(world, pos);
     }},
    {"minecraft:command_block_minecart",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<MinecartCommandBlock>(world, pos);
     }},
    {"minecraft:acacia_boat", &makePlainBoat},
    {"minecraft:acacia_chest_boat", &makeChestBoat},
    {"minecraft:bamboo_raft", &makeRaft},
    {"minecraft:bamboo_chest_raft", &makeChestRaft},
    {"minecraft:birch_boat", &makePlainBoat},
    {"minecraft:birch_chest_boat", &makeChestBoat},
    {"minecraft:cherry_boat", &makePlainBoat},
    {"minecraft:cherry_chest_boat", &makeChestBoat},
    {"minecraft:dark_oak_boat", &makePlainBoat},
    {"minecraft:dark_oak_chest_boat", &makeChestBoat},
    {"minecraft:jungle_boat", &makePlainBoat},
    {"minecraft:jungle_chest_boat", &makeChestBoat},
    {"minecraft:mangrove_boat", &makePlainBoat},
    {"minecraft:mangrove_chest_boat", &makeChestBoat},
    {"minecraft:oak_boat", &makePlainBoat},
    {"minecraft:oak_chest_boat", &makeChestBoat},
    {"minecraft:pale_oak_boat", &makePlainBoat},
    {"minecraft:pale_oak_chest_boat", &makeChestBoat},
    {"minecraft:spruce_boat", &makePlainBoat},
    {"minecraft:spruce_chest_boat", &makeChestBoat},
    {"minecraft:arrow", &makePosLessEntity<Arrow>},
    {"minecraft:spectral_arrow", &makePosLessEntity<SpectralArrow>},
    {"minecraft:trident", &makePosLessEntity<ThrownTrident>},
    {"minecraft:snowball", &makePosLessEntity<Snowball>},
    {"minecraft:egg", &makePosLessEntity<ThrownEgg>},
    {"minecraft:ender_pearl", &makePosLessEntity<ThrownEnderpearl>},
    {"minecraft:experience_bottle",
     &makePosLessEntity<ThrownExperienceBottle>},
    {"minecraft:splash_potion", &makePosLessEntity<ThrownPotion>},
    {"minecraft:lingering_potion", &makePosLessEntity<ThrownLingeringPotion>},
    {"minecraft:area_effect_cloud", &makePosLessEntity<AreaEffectCloud>},
    {"minecraft:wind_charge", &makePosLessEntity<WindCharge>},
    {"minecraft:breeze_wind_charge", &makePosLessEntity<BreezeWindCharge>},
    {"minecraft:lightning_bolt", &makePosLessEntity<LightningBolt>},
    {"minecraft:fishing_bobber", &makePosLessEntity<FishingHook>},
    {"minecraft:firework_rocket", &makePosLessEntity<FireworkRocketEntity>},
    {"minecraft:small_fireball", &makePosLessEntity<SmallFireball>},
    {"minecraft:fireball", &makePosLessEntity<LargeFireball>},
    {"minecraft:wither_skull", &makePosLessEntity<WitherSkull>},
    {"minecraft:dragon_fireball", &makePosLessEntity<DragonFireball>},
    {"minecraft:shulker_bullet", &makePosLessEntity<ShulkerBullet>},
    {"minecraft:evoker_fangs", &makePosLessEntity<EvokerFangs>},
    {"minecraft:item_frame",
     [](World &, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<ItemFrame>(floorBlockPos(pos), Direction::South);
     }},
    {"minecraft:glow_item_frame",
     [](World &, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<GlowItemFrame>(floorBlockPos(pos),
                                              Direction::South);
     }},
    {"minecraft:end_crystal",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<EndCrystal>(world, pos);
     }},
    {"minecraft:experience_orb",
     [](World &, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<ExperienceOrb>(pos);
     }},
    {"minecraft:armor_stand",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<ArmorStand>(world, pos);
     }},
    {"minecraft:block_display", &makePosLessEntity<BlockDisplayEntity>},
    {"minecraft:item_display", &makePosLessEntity<ItemDisplayEntity>},
    {"minecraft:text_display", &makePosLessEntity<TextDisplayEntity>},
    {"minecraft:interaction", &makePosLessEntity<InteractionEntity>},
    {"minecraft:marker", &makePosLessEntity<MarkerEntity>},
    {"minecraft:mannequin", &makePosLessEntity<MannequinEntity>},
    {"minecraft:ominous_item_spawner",
     &makePosLessEntity<OminousItemSpawnerEntity>},
    {"minecraft:painting",
     [](World &, std::string_view, Vec3 pos, bool) -> std::shared_ptr<Entity> {
       return std::make_shared<PaintingEntity>(floorBlockPos(pos),
                                               Direction::South);
     }},
    {"minecraft:leash_knot",
     [](World &, std::string_view, Vec3 pos, bool) -> std::shared_ptr<Entity> {
       return std::make_shared<LeashFenceKnotEntity>(floorBlockPos(pos));
     }},
    {"minecraft:eye_of_ender", &makePosLessEntity<EyeOfEnderEntity>},
    {"minecraft:llama_spit", &makePosLessEntity<LlamaSpitEntity>},
    {"minecraft:spawner_minecart",
     [](World &world, std::string_view, Vec3 pos,
        bool) -> std::shared_ptr<Entity> {
       return std::make_shared<MinecartSpawnerEntity>(world, pos);
     }},
});

const phmap::flat_hash_map<std::string_view, EntityFactoryFn> &
nonMobFactoryIndex() {
  static const auto index = [] {
    phmap::flat_hash_map<std::string_view, EntityFactoryFn> map;
    map.reserve(kNonMobFactories.size());
    for (const EntityFactoryEntry &entry : kNonMobFactories)
      map.emplace(entry.id, entry.create);
    return map;
  }();
  return index;
}

const EntityFactoryEntry *findNonMobFactory(std::string_view canonicalId) {
  const auto &index = nonMobFactoryIndex();
  const auto it = index.find(canonicalId);
  if (it == index.end())
    return nullptr;
  for (const EntityFactoryEntry &entry : kNonMobFactories) {
    if (entry.id == it->first)
      return &entry;
  }
  return nullptr;
}

} // namespace

bool canCreateEntityById(std::string_view typeId) {
  if (typeId.find(':') != std::string_view::npos) {
    if (nonMobFactoryIndex().contains(typeId))
      return true;
    return isSupportedMobType(typeId);
  }
  const std::string normalized = canonicalName(std::string(typeId));
  return nonMobFactoryIndex().contains(normalized) ||
         isSupportedMobType(normalized);
}

std::shared_ptr<Entity> createEntityById(World &world, std::string_view typeId,
                                         Vec3 pos, bool forRestore) {
  const auto lookup = [&](std::string_view id) -> std::shared_ptr<Entity> {
    if (const EntityFactoryEntry *entry = findNonMobFactory(id))
      return entry->create(world, entry->id, pos, forRestore);
    if (const MobTypeSpec *spec = findMobTypeSpec(id);
        spec != nullptr && spec->isSupported()) {
      auto mob = createMob(world, spec->id);
      if (mob) {
        mob->setPos(pos);
        mob->oldPosition = pos;
      }
      return mob;
    }
    return nullptr;
  };
  if (typeId.find(':') != std::string_view::npos)
    return lookup(typeId);
  return lookup(canonicalName(std::string(typeId)));
}

const std::vector<std::string_view> &registeredEntityFactoryIds() {
  static const std::vector<std::string_view> kIds = [] {
    std::vector<std::string_view> ids;
    const auto &mobs = supportedMobTypeIds();
    ids.reserve(kNonMobFactories.size() + mobs.size());
    for (std::string_view id : mobs)
      ids.push_back(id);
    for (const EntityFactoryEntry &entry : kNonMobFactories)
      ids.push_back(entry.id);
    return ids;
  }();
  return kIds;
}

} // namespace tuff

namespace tuff::entity_codec {
namespace {

using namespace tuff::entity_nbt;

constexpr int kDataVersion = 4786;
constexpr int kMaxPassengerDepth = 32;

template <std::size_t N>
nbt::Tag makeRealList(const std::array<double, N> &values,
                      std::uint8_t elemType) {
  nbt::Tag list = nbt::Tag::makeList(elemType);
  auto &items = list.asList();
  items.reserve(N);
  for (double v : values)
    items.push_back(realTag(elemType, v));
  return list;
}

template <std::size_t N>
bool readRealArray(const nbt::Tag *t, std::array<double, N> &out) {
  if (!t || !t->isList() || t->asList().size() != N)
    return false;
  const auto &items = t->asList();
  for (std::size_t i = 0; i < N; ++i) {
    const nbt::Tag &e = items[i];
    if ((!e.isFloat() && !e.isDouble()) || !std::isfinite(e.asReal()))
      return false;
    out[i] = e.asReal();
  }
  return true;
}

bool readVec3List(const nbt::Tag &compound, std::string_view key, Vec3 &out) {
  std::array<double, 3> vals{};
  if (!readRealArray(field(compound, key), vals))
    return false;
  out = {vals[0], vals[1], vals[2]};
  return true;
}

bool readRot2List(const nbt::Tag &compound, std::string_view key, float &yaw,
                  float &pitch) {
  const nbt::Tag *t = field(compound, key);
  if (!t) {
    yaw = pitch = 0.0f;
    return true;
  }
  std::array<double, 2> vals{};
  if (!readRealArray(t, vals))
    return false;
  yaw = static_cast<float>(vals[0]);
  pitch = static_cast<float>(vals[1]);
  return true;
}

nbt::Tag encodeEntityRecursive(const Entity &entity, std::string &error,
                               int depth, bool includeId = true) {
  if (depth > kMaxPassengerDepth) {
    error = "entity passenger hierarchy exceeds max depth";
    return {};
  }
  if (entity.isPlayer()) {
    error = "player entities are not chunk-serialized";
    return {};
  }
  const std::string &typeId = entity.typeName();
  // 类型白名单与统一实体工厂保持同一事实源，确保「能存」与「能物化」不会分叉。
  if (!canCreateEntityById(typeId)) {
    error = "unsupported entity type for codec: " + typeId;
    return {};
  }

  nbt::Tag tag = nbt::Tag::makeCompound();
  if (includeId)
    addTag(tag, "id", strTag(typeId));
  addTag(tag, "UUID",
         makeIntArray({entity.uuid[0], entity.uuid[1], entity.uuid[2],
                       entity.uuid[3]}));
  // Matches Entity.saveWithoutId (Entity.java:1990-1994):
  // passengers serialize X/Z from their vehicle and Y from themselves.
  Vec3 savedPos = entity.position;
  if (const auto veh = entity.getVehicle()) {
    savedPos = {veh->position.x, entity.position.y, veh->position.z};
  }
  addTag(tag, "Pos",
         makeRealList<3>({savedPos.x, savedPos.y, savedPos.z}, 6));
  addTag(tag, "Motion",
         makeRealList<3>({entity.deltaMovement.x, entity.deltaMovement.y,
                          entity.deltaMovement.z},
                         6));
  addTag(tag, "Rotation", makeFloatList({entity.yaw, entity.pitch}));
  addTag(tag, "OnGround", intTag(1, entity.onGround ? 1 : 0));
  addTag(tag, "Fire",
         intTag(2, std::clamp<int>(entity.remainingFireTicks, -32768, 32767)));
  addTag(tag, "fall_distance", realTag(6, entity.fallDistance));
  addTag(tag, "Air", intTag(2, entity.airSupply()));
  addTag(tag, "PortalCooldown", intTag(3, entity.portalCooldown));
  addTag(tag, "Invulnerable", intTag(1, entity.isInvulnerable() ? 1 : 0));
  if (entity.isNoGravity())
    addTag(tag, "NoGravity", intTag(1, 1));
  if (entity.isSilent())
    addTag(tag, "Silent", intTag(1, 1));
  if (entity.isInvisible())
    addTag(tag, "Invisible", intTag(1, 1));
  if (entity.hasGlowingTag())
    addTag(tag, "Glowing", intTag(1, 1));
  if (entity.ticksFrozen() > 0)
    addTag(tag, "TicksFrozen", intTag(3, entity.ticksFrozen()));
  if (entity.hasVisualFire())
    addTag(tag, "HasVisualFire", intTag(1, 1));
  if (const auto &name = entity.customName(); name.has_value())
    addTag(tag, "CustomName", strTag(*name));
  if (entity.isCustomNameVisible())
    addTag(tag, "CustomNameVisible", intTag(1, 1));
  if (!entity.commandTags.empty()) {
    nbt::Tag tagsList = nbt::Tag::makeList(8);
    auto &items = tagsList.asList();
    items.reserve(entity.commandTags.size());
    for (const std::string &t : entity.commandTags)
      items.push_back(strTag(t));
    addTag(tag, "Tags", std::move(tagsList));
  }

  entity.addAdditionalSaveData(tag);

  if (entity.extraNbt && entity.extraNbt->isCompound()) {
    for (const auto &[key, val] : entity.extraNbt->asCompound()) {
      if (tag.get(key) != nullptr)
        continue;
      addTag(tag, key, val);
    }
  }

  const auto passengers = entity.getPassengers();
  if (!passengers.empty()) {
    nbt::Tag pList = nbt::Tag::makeList(10);
    auto &pItems = pList.asList();
    pItems.reserve(passengers.size());
    for (const auto &p : passengers) {
      if (!p || p->isRemoved() || p->excludedFromChunkStorage())
        continue;
      nbt::Tag pt = encodeEntityRecursive(*p, error, depth + 1);
      if (pt.isEnd())
        return {};
      pItems.push_back(std::move(pt));
    }
    if (!pItems.empty())
      addTag(tag, "Passengers", std::move(pList));
  }

  return tag;
}

DecodedGeneralEntity decodeEntityRecursive(World &world, const nbt::Tag &tag,
                                           int depth, std::shared_ptr<Entity> ent = {}) {
  DecodedGeneralEntity out;
  if (depth > kMaxPassengerDepth) {
    out.status = DecodeStatus::Corrupt;
    out.detail = "entity Passengers depth limit exceeded";
    return out;
  }
  if (!tag.isCompound()) {
    out.status = DecodeStatus::Corrupt;
    out.detail = "entity entry must be TAG_Compound";
    return out;
  }
  const nbt::Tag *idTag = field(tag, "id");
  if (!ent && (!idTag || !idTag->isString() || idTag->asStringView().empty())) {
    out.status = DecodeStatus::Corrupt;
    out.detail = "entity missing id string";
    return out;
  }
  const std::string typeId = ent ? ent->typeName() : idTag->asString();

  Vec3 pos{};
  Vec3 motion{};
  if (!readVec3List(tag, "Pos", pos)) {
    out.status = DecodeStatus::Corrupt;
    out.detail = "entity missing valid Pos";
    return out;
  }
  if (field(tag, "Motion") && !readVec3List(tag, "Motion", motion)) {
    out.status = DecodeStatus::Corrupt;
    out.detail = "entity invalid Motion";
    return out;
  }
  // Matches Entity.load (Entity.java:2064-2070) and entity_codec.cpp:119-127:
  // clamp loaded position and zero oversized/non-finite motion components.
  constexpr double kMaxHorizontalPosition = 3.0000512E7;
  constexpr double kMaxVerticalPosition = 2.0E7;
  pos.x = std::clamp(pos.x, -kMaxHorizontalPosition, kMaxHorizontalPosition);
  pos.y = std::clamp(pos.y, -kMaxVerticalPosition, kMaxVerticalPosition);
  pos.z = std::clamp(pos.z, -kMaxHorizontalPosition, kMaxHorizontalPosition);
  const auto normalizeMotion = [](double v) -> double {
    return (!std::isfinite(v) || std::abs(v) > 10.0) ? 0.0 : v;
  };
  motion.x = normalizeMotion(motion.x);
  motion.y = normalizeMotion(motion.y);
  motion.z = normalizeMotion(motion.z);
  float yaw = 0.0f;
  float pitch = 0.0f;
  if (!readRot2List(tag, "Rotation", yaw, pitch)) {
    out.status = DecodeStatus::Corrupt;
    out.detail = "entity invalid Rotation";
    return out;
  }

  if (!ent)
    ent = createEntityById(world, typeId, pos, /*forRestore=*/true);
  if (!ent) {
    // TODO(S-5): 未进入统一实体工厂的实体类型显式拒绝，避免静默丢弃。
    out.status = DecodeStatus::Unsupported;
    out.detail = "unsupported entity type: " + typeId;
    return out;
  }

  bool unsupported = false;
  // Plugin data belongs to the base entity. Keep it out of strict subtype
  // field validators, including on a host built without the plugin loader.
  const auto *saved = field(tag, "tuff:plugin_data");
  std::optional<nbt::Tag> subtype;
  if (saved) {
    subtype.emplace(tag);
    subtype->erase("tuff:plugin_data");
  }
  if (!ent->readAdditionalSaveDataChecked(world, subtype ? *subtype : tag, unsupported,
                                          out.detail)) {
    out.status =
        unsupported ? DecodeStatus::Unsupported : DecodeStatus::Corrupt;
    return out;
  }

  ent->setPos(pos);
  ent->deltaMovement = motion;
  ent->yaw = yaw;
  ent->pitch = pitch;
  // 源码对照 `Entity.load`：载入时 `setYHeadRot(getYRot())`（非生物基类为空操作）。
  ent->setYHeadRot(yaw);
  if (const nbt::Tag *u = field(tag, "UUID")) {
    if (!u->isIntArray() || u->asInts().size() != 4) {
      out.status = DecodeStatus::Corrupt;
      out.detail = "entity UUID must be IntArray[4]";
      return out;
    }
    const auto &ints = u->asInts();
    ent->uuid = {ints[0], ints[1], ints[2], ints[3]};
  }
  if (auto og = integerField(tag, "OnGround"))
    ent->onGround = *og != 0;
  if (auto fr = integerField(tag, "Fire"))
    ent->remainingFireTicks = static_cast<int>(*fr);
  if (auto fd = realField(tag, "fall_distance"))
    ent->fallDistance = *fd;
  else if (auto fdLegacy = realField(tag, "FallDistance"))
    ent->fallDistance = *fdLegacy;
  if (auto air = integerField(tag, "Air"))
    ent->setAirSupply(static_cast<int>(*air));
  if (auto pc = integerField(tag, "PortalCooldown"))
    ent->portalCooldown = static_cast<int>(*pc);
  if (auto iv = integerField(tag, "Invulnerable"))
    ent->setInvulnerable(*iv != 0);
  if (auto ng = integerField(tag, "NoGravity"))
    ent->setNoGravity(*ng != 0);
  if (auto si = integerField(tag, "Silent"))
    ent->setSilent(*si != 0);
  if (auto inv = integerField(tag, "Invisible"))
    ent->setInvisible(*inv != 0);
  if (auto gl = integerField(tag, "Glowing"))
    ent->setGlowingTag(*gl != 0);
  if (auto tf = integerField(tag, "TicksFrozen"))
    ent->setTicksFrozen(static_cast<int>(*tf));
  if (auto vf = integerField(tag, "HasVisualFire"))
    ent->setHasVisualFire(*vf != 0);
  if (const nbt::Tag *name = field(tag, "CustomName")) {
    if (auto text = DataFixer::textComponentTagToString(*name)) {
      ent->setCustomName(std::move(*text));
    } else {
      out.status = DecodeStatus::Corrupt;
      out.detail =
          "entity CustomName must be TAG_String, text component compound, or non-empty list";
      return out;
    }
  }
  if (auto v = integerField(tag, "CustomNameVisible"))
    ent->setCustomNameVisible(*v != 0);
  if (const nbt::Tag *tags = field(tag, "Tags"); tags && tags->isList()) {
    for (const nbt::Tag &entry : tags->asList()) {
      if (entry.isString() && !entry.asStringView().empty())
        ent->commandTags.insert(entry.asString());
    }
  }
  if (saved) {
    if (!ent->extraNbt) ent->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    ent->extraNbt->put("tuff:plugin_data", *saved);
  }
  ent->syncDataFields();

  out.status = DecodeStatus::Ok;
  out.entity = ent;
  out.entities.push_back(ent);

  if (const nbt::Tag *passengers = field(tag, "Passengers")) {
    if (!passengers->isList()) {
      // Matches ValueInput.childrenList / EntityType.loadPassengersRecursive:
      // treat a wrong-type Passengers field as empty with a non-fatal
      // diagnostic instead of rejecting the valid root entity.
      if (!out.detail.empty())
        out.detail += "; ";
      out.detail += "ignored non-list Passengers field";
    } else {
      for (const nbt::Tag &pTag : passengers->asList()) {
        DecodedGeneralEntity child =
            decodeEntityRecursive(world, pTag, depth + 1);
        if (child.status != DecodeStatus::Ok || !child.entity) {
          // Matches EntityType.loadPassengersRecursive (EntityType.java:1467-1477):
          // skip only the failing/unrecognized passenger subtree and retain the
          // valid root vehicle and valid sibling passengers.
          if (!out.detail.empty())
            out.detail += "; ";
          out.detail += "skipped passenger: ";
          if (const auto *id = field(pTag, "id"); id && id->isString())
            out.detail += id->asString() + ": ";
          out.detail += child.detail;
          continue;
        }
        if (!child.detail.empty()) {
          if (!out.detail.empty())
            out.detail += "; ";
          out.detail += child.detail;
        }
        if (!child.entity->startRiding(*ent, true, false)) {
          out.detail += "failed to attach passenger: " + child.entity->typeName();
          continue;
        }
        for (auto &owned : child.entities)
          out.entities.push_back(std::move(owned));
      }
    }
  }

  return out;
}

} // namespace

std::shared_ptr<Entity> restoreForDimensionChange(World &target, const Entity &old) {
  auto fresh = createEntityById(target, old.typeName(), {}, /*forRestore=*/true);
  if (!fresh)
    return {};
  std::string error;
  auto tag = encodeEntityRecursive(old, error, 0, /*includeId=*/false);
  if (tag.isEnd())
    return {};
  auto loaded = decodeEntityRecursive(target, tag, 0, std::move(fresh));
  if (loaded.status != DecodeStatus::Ok || !loaded.entity)
    return {};
  loaded.entity->restorePortalStateFrom(old);
  return loaded.entity;
}

nbt::Tag encodeEntityNbt(const Entity &entity, std::string &error) {
  error.clear();
  return encodeEntityRecursive(entity, error, 0);
}

DecodedGeneralEntity decodeEntityNbt(World &world, const nbt::Tag &tag) {
  if (const auto dv = DataFixer::extractDataVersion(tag, FixDomain::Entity);
      dv && *dv < kCurrentDataVersion) {
    nbt::Tag upgraded = tag;
    (void)DataFixer::upgradeEntityNbt(upgraded);
    return decodeEntityRecursive(world, upgraded, 0);
  }
  return decodeEntityRecursive(world, tag, 0);
}

DecodedGeneralEntity decodeStoredEntity(World &world, const nbt::Tag &tag) {
  auto tree = decodeEntityNbt(world, tag);
  // Commands tolerate an invalid child. A persisted tree must be complete.
  if (tree.status != DecodeStatus::Ok)
    return tree;
  for (const auto &node : tree.entities) {
    if (!node->canSerialize()) {
      tree.detail = "entity cannot be saved in a managed chunk: " + node->typeName();
      break;
    }
  }
  if (!tree.detail.empty()) {
    tree.status = DecodeStatus::Unsupported;
    tree.entity.reset();
    tree.entities.clear();
  }
  return tree;
}

DecodedGeneralEntityChunk
decodeGeneralEntityChunk(World &world, std::span<const std::uint8_t> bytes) {
  DecodedGeneralEntityChunk result;
  try {
    result.root = nbt::parseRoot(bytes);
  } catch (const std::exception &error) {
    result.status = DecodeStatus::Corrupt;
    result.detail = error.what();
    return result;
  }
  if (const auto rawDv = DataFixer::extractDataVersion(result.root.value,
                                                       FixDomain::Entity);
      rawDv && *rawDv < kDataVersion) {
    (void)DataFixer::upgradeEntityChunkNbt(result.root);
  }
  const auto version = integerField(result.root.value, "DataVersion");
  const nbt::Tag *position = field(result.root.value, "Position");
  const nbt::Tag *entities = field(result.root.value, "Entities");
  if (!version || *version != kDataVersion) {
    result.status = DecodeStatus::Unsupported;
    result.detail = "entity DataVersion is not 4786";
    return result;
  }
  if (!position || !position->isIntArray() || position->asInts().size() != 2 ||
      !entities || !entities->isList()) {
    result.status = DecodeStatus::Corrupt;
    result.detail = "invalid entity chunk root Position or Entities";
    return result;
  }
  result.chunkX = position->asInts()[0];
  result.chunkZ = position->asInts()[1];
  for (const nbt::Tag &entry : entities->asList()) {
    DecodedGeneralEntity decoded = decodeEntityNbt(world, entry);
    if (decoded.status != DecodeStatus::Ok || !decoded.entity) {
      result.status = decoded.status;
      result.detail = std::move(decoded.detail);
      result.roots.clear();
      result.entities.clear();
      return result;
    }
    if (!decoded.detail.empty()) {
      if (!result.detail.empty())
        result.detail += "; ";
      result.detail += decoded.detail;
    }
    result.roots.push_back(std::move(decoded.entity));
    for (auto &owned : decoded.entities)
      result.entities.push_back(std::move(owned));
  }
  result.status = DecodeStatus::Ok;
  return result;
}

std::vector<std::uint8_t> encodeGeneralEntityChunk(
    std::int32_t chunkX, std::int32_t chunkZ,
    std::span<const Entity *const> rootEntities, std::string &error) {
  error.clear();
  nbt::RootTag root = emptyEntityRoot(chunkX, chunkZ);
  auto &list = root.value.get("Entities")->asList();
  std::set<std::array<std::int32_t, 4>> seenUuids;
  for (const Entity *e : rootEntities) {
    if (!e || e->isRemoved() || e->isPlayer() || e->isPassenger())
      continue;
    if (e->uuid == std::array<std::int32_t, 4>{} ||
        !seenUuids.insert(e->uuid).second) {
      error = "duplicate or zero entity UUID";
      return {};
    }
    nbt::Tag encoded = encodeEntityNbt(*e, error);
    if (encoded.isEnd())
      return {};
    list.push_back(std::move(encoded));
  }
  return nbt::writeRoot(root);
}

void addEntityTreeToWorld(World &world, const std::shared_ptr<Entity> &root) {
  if (!root || root->isRemoved())
    return;
  std::vector<std::shared_ptr<Entity>> tree;
  std::set<const Entity *> seenPtrs;
  auto collect = [&](auto &self, const std::shared_ptr<Entity> &node) -> bool {
    if (!node || !seenPtrs.insert(node.get()).second)
      return true;
    if (node->isRemoved())
      return false;
    tree.push_back(node);
    for (const auto &passenger : node->getPassengers()) {
      if (passenger && !self(self, passenger))
        return false;
    }
    return true;
  };
  if (!collect(collect, root))
    return;

  constexpr std::array<std::int32_t, 4> kZeroUuid{};
  std::set<std::array<std::int32_t, 4>> seenUuids;
  for (const auto &node : tree) {
    if (world.entitySectionManager().findById(node->id) == node) {
      return;
    }
    if (node->uuid != kZeroUuid) {
      if (world.hasEntityUuid(node->uuid) || !seenUuids.insert(node->uuid).second)
        return;
    }
  }
  for (const auto &node : tree)
    world.addEntity(node);
}

} // namespace tuff::entity_codec
