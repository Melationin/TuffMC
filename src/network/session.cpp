#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#include "mods/plugin_loader/bridge/gui.hpp"
#endif
#include "network/inbound.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "network/session_internal.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/rules.hpp"
#include "mods/carpet/monitor.hpp"
#include "tuff/network/player_list_store.hpp"
#include <random>
#endif
#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world_border.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <numbers>
#include "tuff/world/level/world_observers.hpp"

#include "tuff/world/entity/player_pickup.hpp"

namespace tuff::net {
namespace session_detail {

bool shapeBoxOverlapsAabb(const ShapeBox &b, const Aabb &a) noexcept {
  return b.x1 > a.minX && b.x0 < a.maxX && b.y1 > a.minY && b.y0 < a.maxY &&
         b.z1 > a.minZ && b.z0 < a.maxZ;
}

bool isEntityCollidingWithAnythingNew(World &world, const Entity &entity,
                                      const Aabb &oldBox,
                                      const Aabb &newBox) {
  const Aabb oldDeflated = oldBox.deflate(1.0e-5);
  const Aabb newDeflated = newBox.deflate(1.0e-5);
  std::vector<ShapeBox> boxes;
  world.collectCollisionBoxes(newDeflated, boxes);
  world.collectEntityCollisions(&entity, newDeflated, boxes);
  for (const ShapeBox &b : boxes) {
    if (shapeBoxOverlapsAabb(b, newDeflated) &&
        !shapeBoxOverlapsAabb(b, oldDeflated)) {
      return true;
    }
  }
  return false;
}

std::string jsonEscape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (unsigned char c : text) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        char buf[7];
        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
        out += buf;
      } else {
        out.push_back(static_cast<char>(c));
      }
      break;
    }
  }
  return out;
}

std::mutex &peerRegistryMutex() {
  static std::mutex m;
  return m;
}

phmap::flat_hash_map<World *, std::vector<Session *>> &peerRegistryMap() {
  static phmap::flat_hash_map<World *, std::vector<Session *>> map;
  return map;
}

std::string entityDisplayNameForDeath(const Entity &e) {
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&e))
    return sp->username;
  if (const auto &cn = e.customName(); cn && !cn->empty())
    return *cn;
  return std::string(e.typeName());
}

std::string damageKindMsgId(const DamageSource &source,
                            const ServerPlayer &victim,
                            const World &world) {
  switch (source.kind) {
  case DamageKind::Fire:
    return "inFire";
  case DamageKind::OnFire:
    return "onFire";
  case DamageKind::Lava:
    return "lava";
  case DamageKind::HotFloor:
    return "hotFloor";
  case DamageKind::Explosion:
    return (source.causingEntity && source.causingEntity->isPlayer())
               ? "explosion.player"
               : "explosion";
  case DamageKind::FallingBlock:
    return "fallingBlock";
  case DamageKind::Anvil:
    return "anvil";
  case DamageKind::FallingStalactite:
    return "fallingStalactite";
  case DamageKind::Projectile:
    if (source.directEntity) {
      const std::string_view tid = source.directEntity->typeName();
      if (tid == "minecraft:arrow" || tid == "minecraft:spectral_arrow")
        return "arrow";
      if (tid == "minecraft:trident")
        return "trident";
      if (tid == "minecraft:fireball" || tid == "minecraft:small_fireball")
        return "fireball";
      if (tid == "minecraft:wither_skull")
        return "witherSkull";
      if (tid == "minecraft:firework_rocket")
        return "fireworks";
      return "thrown";
    }
    return "thrown";
  case DamageKind::Magic:
    return "magic";
  case DamageKind::IndirectMagic:
    return "indirectMagic";
  case DamageKind::Fall:
  case DamageKind::EnderPearl:
    return "fall";
  case DamageKind::FlyIntoWall:
    return "flyIntoWall";
  case DamageKind::Attack:
    if (source.causingEntity)
      return source.causingEntity->isPlayer() ? "player" : "mob";
    return "generic";
  case DamageKind::PlayerAttack:
    return "player";
  case DamageKind::MobAttack:
    return "mob";
  case DamageKind::Cramming:
    return "cramming";
  case DamageKind::Drown:
    return "drown";
  case DamageKind::Freeze:
    return "freeze";
  case DamageKind::Starve:
    return "starve";
  case DamageKind::Cactus:
    return "cactus";
  case DamageKind::SweetBerryBush:
    return "sweetBerryBush";
  case DamageKind::InWall:
    return "inWall";
  case DamageKind::OutOfBorder:
    return "outsideBorder";
  case DamageKind::FellOutOfWorld:
    return "outOfWorld";
  case DamageKind::Wither:
    return "wither";
  case DamageKind::GenericKill:
    return (victim.position.y < static_cast<double>(world.minY()))
               ? "outOfWorld"
               : "genericKill";
  case DamageKind::LightningBolt:
    return "lightningBolt";
  case DamageKind::Thorns:
    return "thorns";
  case DamageKind::Sting:
    return "sting";
  case DamageKind::SonicBoom:
    return "sonic_boom";
  case DamageKind::MaceSmash:
    return "mace_smash";
  case DamageKind::Generic:
  default:
    return "generic";
  }
}

std::pair<std::string, std::vector<std::string>>
buildDeathMessage(const DamageSource &source, const ServerPlayer &victim,
                  const World &world) {
  const std::string base =
      "death.attack." + damageKindMsgId(source, victim, world);
  const std::string victimName =
      victim.username.empty() ? std::string("Player") : victim.username;
  if (source.causingEntity || source.directEntity) {
    const Entity *attacker =
        source.causingEntity ? source.causingEntity : source.directEntity;
    const std::string attackerName = entityDisplayNameForDeath(*attacker);
    if (const auto *living = dynamic_cast<const LivingEntity *>(source.causingEntity)) {
      const ItemStack &held = living->getItemBySlot(EquipmentSlot::MainHand);
      if (!held.empty() && held.components) {
        if (const auto cn = held.components->customNamePlain();
            cn && !cn->empty()) {
          return {base + ".item", {victimName, attackerName, *cn}};
        }
      }
    }
    return {base, {victimName, attackerName}};
  }
  if (auto killer = victim.lastHurtByPlayer()) {
    return {base + ".player", {victimName, entityDisplayNameForDeath(*killer)}};
  }
  return {base, {victimName}};
}

int mountChestSlotCount(const AbstractChestedHorse *horse) {
  return horse && horse->hasChest()
             ? static_cast<int>(horse->chestInventory().size())
             : 0;
}

// Keep the parent alive if an attack mutates the world's entity list.
static std::shared_ptr<Entity> entityOrPart(World &world, int id) {
  const auto &index = world.entitySectionManager();
  if (auto entity = index.findById(id))
    return entity;
  if (!index.hasId(id))
    return {};
  for (int dragonId : index.dragonIds()) {
    auto entity = index.findById(dragonId);
    if (auto *dragon = dynamic_cast<EnderDragon *>(entity.get())) {
      for (auto *part : dragon->subEntities())
        if (part->id == id && !part->isRemoved())
          return std::shared_ptr<Entity>(entity, part);
    }
  }
  return {};
}

} // namespace session_detail
using namespace session_detail;
ProtocolData::ProtocolData(const std::filesystem::path &directory)
    : registry(directory) {
  std::ifstream ids(directory / "packet_ids.tsv");
  if (!ids)
    throw ProtocolError("missing packet_ids.tsv");
  for (std::string line; std::getline(ids, line);) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto f = fields(line);
    if (f.size() == 4) {
      const int id = std::stoi(f[3]);
      packetIds.emplace(f[0] + "/" + f[1] + "/" + f[2], id);
      if (f[1] == "serverbound" && (f[0] == "play" || f[0] == "configuration")) {
        if (id < 0 || id > 65535)
          throw ProtocolError("invalid serverbound packet id");
        auto &names = f[0] == "play" ? playServerbound : configServerbound;
        if (names.size() <= static_cast<std::size_t>(id))
          names.resize(id + 1);
        names[id] = f[2].starts_with("minecraft:") ? f[2].substr(10) : f[2];
      }
    }
  }
  std::ifstream blocks(directory / "blocks.tsv");
  if (!blocks)
    throw ProtocolError("missing blocks.tsv");
  for (std::string line; std::getline(blocks, line);) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto f = fields(line);
    if (f.size() == 2)
      blockIds.emplace(f[1], std::stoi(f[0]));
  }
  std::ifstream registries(directory / "registry_ids.tsv");
  bool overworld = false;
  for (std::string line; std::getline(registries, line);) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto f = fields(line);
    if (f.size() != 3)
      continue;
    if (f[0] == "minecraft:dimension_type") {
      const int id = std::stoi(f[1]);
      const std::string normalized = normalizeDimensionId(f[2]);
      dimensionTypeIds.emplace(normalized, id);
      if (normalized == "minecraft:overworld") {
        dimensionId = id;
        overworld = true;
      }
    } else if (f[0] == "minecraft:chat_type") {
      if (f[2] == "minecraft:chat")
        chatTypeChatId = std::stoi(f[1]);
    }
  }
  if (!overworld)
    throw ProtocolError("missing overworld dimension registry ID");
  std::ifstream effects(directory / "explosion_effects.tsv");
  for (std::string line; std::getline(effects, line);) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto f = fields(line);
    if (f.size() == 2)
      explosionEffectIds.emplace(f[0], std::stoi(f[1]));
  }
  for (const auto *name : {"explosion", "explosion_emitter", "poof", "smoke", "sound"})
    if (!explosionEffectIds.contains(name))
      throw ProtocolError("missing explosion effect ID in explosion_effects.tsv");
  std::ifstream config(directory / "configuration.bin", std::ios::binary);
  if (!config)
    throw ProtocolError(
        "missing configuration.bin; run validation/protocol775/export.ps1");
  Bytes bytes((std::istreambuf_iterator<char>(config)), {});
  if (bytes.size() > 16 * 1024 * 1024)
    throw ProtocolError("configuration data too large");
  const auto registryDataId = packetIds.find(
      key("configuration", "clientbound", "registry_data"));
  if (registryDataId == packetIds.end())
    throw ProtocolError("missing registry_data packet ID");
  bool worldClockRegistryFrame = false;
  bool timelineRegistryFrame = false;
  Reader reader(bytes);
  while (!reader.empty()) {
    int length = reader.i32();
    if (length <= 0 || length > static_cast<int>(maxFrameSize))
      throw ProtocolError("invalid configuration packet length");
    auto body = reader.raw(length);
    Reader packetReader(body);
    int id = packetReader.varInt();
    if (id == registryDataId->second) {
      Reader registry(body.subspan(packetReader.pos));
      const std::string registryName = registry.string();
      if (registryName == "minecraft:timeline") {
        if (timelineRegistryFrame)
          throw ProtocolError("duplicate timeline registry_data frame");
        timelineRegistryFrame = true;
      }
      if (registryName == "minecraft:world_clock") {
        if (worldClockRegistryFrame)
          throw ProtocolError("duplicate world_clock registry_data frame");
        worldClockRegistryFrame = true;
        const int count = registry.varInt();
        if (count < 2)
          throw ProtocolError("world_clock registry must contain at least two entries");
        std::array<bool, 2> seen{};
        for (int holderId = 0; holderId < count; ++holderId) {
          const std::string entry = registry.string();
          int target = -1;
          if (entry == "minecraft:overworld")
            target = 0;
          else if (entry == "minecraft:the_end")
            target = 1;
          if (target >= 0) {
            if (seen[target])
              throw ProtocolError("duplicate world_clock registry entry: " +
                                  entry);
            seen[target] = true;
            // The current official WorldClock.DIRECT_CODEC is an empty compound.
            // Optional<Tag> is present and encoded as TAG_Compound followed by
            // its immediate TAG_End. Reject richer profiles instead of silently
            // assigning an ID for a codec this server does not implement.
            if (!registry.bool_() || registry.u8() != 10 ||
                registry.u8() != 0)
              throw ProtocolError("unsupported world_clock registry payload");
            worldClockIds[target] = holderId;
            worldClockIdsByName[entry] = holderId;
          } else {
            // Skip optional NBT payload on custom datapack clocks cleanly.
            if (registry.bool_()) {
              std::size_t consumed = 0;
              (void)nbt::readNetworkAny(registry.data.subspan(registry.pos),
                                        &consumed);
              registry.pos += consumed;
            }
            worldClockIdsByName[entry] = holderId;
          }
        }
        if (!seen[0] || !seen[1] || !registry.empty())
          throw ProtocolError("invalid world_clock registry frame");
      }
    }
    configuration.push_back(frame(id, body.subspan(packetReader.pos)));
  }
  if (!worldClockRegistryFrame)
    throw ProtocolError(
        "configuration is missing the world_clock registry frame");
  if (!timelineRegistryFrame)
    throw ProtocolError(
        "configuration is missing the timeline registry frame");
  playClientbound.blockUpdate = packet("play", "clientbound", "block_update");
  playClientbound.sectionBlocksUpdate =
      packet("play", "clientbound", "section_blocks_update");
  playClientbound.blockDestruction =
      packet("play", "clientbound", "block_destruction");
  playClientbound.blockEvent = packet("play", "clientbound", "block_event");
  playClientbound.levelEvent = packet("play", "clientbound", "level_event");
  playClientbound.sound = packet("play", "clientbound", "sound");
  playClientbound.soundEntity = packet("play", "clientbound", "sound_entity");
  playClientbound.levelParticles =
      packet("play", "clientbound", "level_particles");
  playClientbound.blockEntityData =
      packet("play", "clientbound", "block_entity_data");
  playClientbound.explode = packet("play", "clientbound", "explode");
  playClientbound.forgetLevelChunk =
      packet("play", "clientbound", "forget_level_chunk");
  playClientbound.chunkBatchStart =
      packet("play", "clientbound", "chunk_batch_start");
  playClientbound.chunkBatchFinished =
      packet("play", "clientbound", "chunk_batch_finished");
  playClientbound.levelChunkWithLight =
      packet("play", "clientbound", "level_chunk_with_light");
  playClientbound.lightUpdate = packet("play", "clientbound", "light_update");
  playClientbound.setChunkCacheCenter =
      packet("play", "clientbound", "set_chunk_cache_center");
  playClientbound.bundleDelimiter =
      packet("play", "clientbound", "bundle_delimiter");
  playClientbound.addEntity = packet("play", "clientbound", "add_entity");
  playClientbound.removeEntities =
      packet("play", "clientbound", "remove_entities");
  playClientbound.setEntityData =
      packet("play", "clientbound", "set_entity_data");
  playClientbound.setEquipment = packet("play", "clientbound", "set_equipment");
  playClientbound.setPassengers =
      packet("play", "clientbound", "set_passengers");
  playClientbound.setEntityMotion =
      packet("play", "clientbound", "set_entity_motion");
  playClientbound.entityPositionSync =
      packet("play", "clientbound", "entity_position_sync");
  playClientbound.moveEntityPosRot =
      packet("play", "clientbound", "move_entity_pos_rot");
  playClientbound.moveEntityPos =
      packet("play", "clientbound", "move_entity_pos");
  playClientbound.moveEntityRot =
      packet("play", "clientbound", "move_entity_rot");
  playClientbound.rotateHead = packet("play", "clientbound", "rotate_head");
  playClientbound.entityEvent = packet("play", "clientbound", "entity_event");
  playClientbound.hurtAnimation =
      packet("play", "clientbound", "hurt_animation");
  playClientbound.animate = packet("play", "clientbound", "animate");
  playClientbound.takeItemEntity =
      packet("play", "clientbound", "take_item_entity");
  playClientbound.playerInfoUpdate =
      packet("play", "clientbound", "player_info_update");
  playClientbound.playerInfoRemove =
      packet("play", "clientbound", "player_info_remove");
  statusPongResponse = packet("status", "clientbound", "pong_response");
  configurationKeepAlive = packet("configuration", "clientbound", "keep_alive");
  playClientbound.keepAlive = packet("play", "clientbound", "keep_alive");
  playClientbound.pongResponse = packet("play", "clientbound", "pong_response");
  playClientbound.blockChangedAck = packet("play", "clientbound", "block_changed_ack");
  playClientbound.setHeldSlot = packet("play", "clientbound", "set_held_slot");
  playClientbound.setChunkCacheRadius = packet("play", "clientbound", "set_chunk_cache_radius");
  playClientbound.playerAbilities = packet("play", "clientbound", "player_abilities");
  playClientbound.moveVehicle = packet("play", "clientbound", "move_vehicle");
  playClientbound.commandSuggestions = packet("play", "clientbound", "command_suggestions");
  playClientbound.setTime = packet("play", "clientbound", "set_time");
  playClientbound.setHealth = packet("play", "clientbound", "set_health");
  playClientbound.cooldown = packet("play", "clientbound", "cooldown");
  playClientbound.gameEvent = packet("play", "clientbound", "game_event");
  playClientbound.disguisedChat =
      packet("play", "clientbound", "disguised_chat");
  playClientbound.systemChat = packet("play", "clientbound", "system_chat");
  playClientbound.mapItemData = packet("play", "clientbound", "map_item_data");
  playClientbound.openBook = packet("play", "clientbound", "open_book");
  playClientbound.playerPosition =
      packet("play", "clientbound", "player_position");
  playClientbound.containerSetSlot =
      packet("play", "clientbound", "container_set_slot");
  playClientbound.containerSetContent =
      packet("play", "clientbound", "container_set_content");
  playClientbound.containerSetData =
      packet("play", "clientbound", "container_set_data");
  playClientbound.setExperience =
      packet("play", "clientbound", "set_experience");
  playClientbound.updateMobEffect =
      packet("play", "clientbound", "update_mob_effect");
  playClientbound.removeMobEffect =
      packet("play", "clientbound", "remove_mob_effect");
  playClientbound.tickingState = packet("play", "clientbound", "ticking_state");
  playClientbound.tickingStep = packet("play", "clientbound", "ticking_step");
  playClientbound.changeDifficulty =
      packet("play", "clientbound", "change_difficulty");
  playClientbound.setPlayerInventory =
      packet("play", "clientbound", "set_player_inventory");
  playClientbound.setCamera = packet("play", "clientbound", "set_camera");
}
int ProtocolData::packet(std::string_view phase, std::string_view flow,
                         std::string_view name) const {
  char buf[128];
  const std::size_t total = phase.size() + 1 + flow.size() + 11 + name.size();
  if (total <= sizeof(buf)) {
    char *p = buf;
    std::memcpy(p, phase.data(), phase.size());
    p += phase.size();
    *p++ = '/';
    std::memcpy(p, flow.data(), flow.size());
    p += flow.size();
    std::memcpy(p, "/minecraft:", 11);
    p += 11;
    std::memcpy(p, name.data(), name.size());
    const auto it = packetIds.find(std::string_view(buf, total));
    if (it == packetIds.end())
      throw ProtocolError("unknown packet " + key(phase, flow, name));
    return it->second;
  }
  const std::string full = key(phase, flow, name);
  const auto it = packetIds.find(std::string_view(full));
  if (it == packetIds.end())
    throw ProtocolError("unknown packet " + full);
  return it->second;
}

Uuid offlineUuid(std::string_view name) {
  // UUID.nameUUIDFromBytes("OfflinePlayer:" + name), MD5 with RFC4122 v3 bits.
  std::string text = "OfflinePlayer:" + std::string(name);
  Bytes bytes(text.begin(), text.end());
  const std::uint64_t bitLength = bytes.size() * 8;
  bytes.push_back(0x80);
  while (bytes.size() % 64 != 56)
    bytes.push_back(0);
  for (int i = 0; i < 8; ++i)
    bytes.push_back(static_cast<std::uint8_t>(bitLength >> (8 * i)));
  constexpr int shift[]{7, 12, 17, 22, 5, 9,  14, 20,
                        4, 11, 16, 23, 6, 10, 15, 21};
  std::array<std::uint32_t, 4> h{0x67452301, 0xefcdab89, 0x98badcfe,
                                 0x10325476};
  for (std::size_t offset = 0; offset < bytes.size(); offset += 64) {
    std::uint32_t words[16]{};
    for (int i = 0; i < 64; ++i)
      words[i / 4] |= std::uint32_t(bytes[offset + i]) << (8 * (i % 4));
    auto [a, b, c, d] = h;
    for (int i = 0; i < 64; ++i) {
      std::uint32_t f;
      int g;
      if (i < 16) {
        f = (b & c) | (~b & d);
        g = i;
      } else if (i < 32) {
        f = (d & b) | (~d & c);
        g = (5 * i + 1) % 16;
      } else if (i < 48) {
        f = b ^ c ^ d;
        g = (3 * i + 5) % 16;
      } else {
        f = c ^ (b | ~d);
        g = (7 * i) % 16;
      }
      const auto k = static_cast<std::uint32_t>(
          std::floor(std::abs(std::sin(double(i + 1))) * 4294967296.0));
      auto temp = d;
      d = c;
      c = b;
      b += std::rotl(a + f + k + words[g], shift[(i / 16) * 4 + i % 4]);
      a = temp;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
  }
  Uuid result{};
  for (int i = 0; i < 16; ++i)
    result[i] = static_cast<std::uint8_t>(h[i / 4] >> (8 * (i % 4)));
  result[6] = (result[6] & 15) | 0x30;
  result[8] = (result[8] & 63) | 0x80;
  return result;
}

int ProtocolData::dimensionTypeId(std::string_view id) const {
  if (!id.empty()) {
    try {
      const std::string normalized = normalizeDimensionId(id);
      if (auto it = dimensionTypeIds.find(normalized);
          it != dimensionTypeIds.end()) {
        return it->second;
      }
    } catch (const std::invalid_argument &) {
    }
  }
  return dimensionId;
}

Session::Session(World &world, const ProtocolData &data, ServerOptions options)
    : MenuController(world, this, options.spawn), homeWorld_(&world), data_(data),
      options_(std::move(options)), worldThreadId_(std::this_thread::get_id()),
      currentDimensionId_(options_.dimensionId.empty()
                                ? world.dimensionId()
                                : normalizeDimensionId(options_.dimensionId)),
      currentDimensionTypeId_(
          options_.dimensionTypeId.empty()
              ? (world.dimension().id.empty() ? currentDimensionId_
                                              : world.dimension().id)
              : normalizeDimensionId(options_.dimensionTypeId)) {
#ifdef TUFF_CARPET
  options_.viewDistance = std::clamp(options_.viewDistance, 2, 32);
#else
  options_.viewDistance = std::clamp(options_.viewDistance, 2, maxViewDistance);
#endif
  effectiveViewDistance_ = options_.viewDistance;
  clientViewDistance_ = options_.viewDistance;
  keepAliveLastWall_ = std::chrono::steady_clock::now();
  keepAliveSentWall_ = keepAliveLastWall_;
  if (options_.onlineMode) {
    rsaKeyPair_ = options_.rsaKeyPair
                      ? options_.rsaKeyPair
                      : std::make_shared<const crypto::RsaKeyPair>(
                            crypto::generateRsa1024KeyPair());
  }
  availableChunks_.reserve(options_.chunks.size());
  for (const auto &[cx, cz] : options_.chunks)
    availableChunks_.insert(packChunkPosKey(cx, cz));
  firstGoodPos_ = playerPos();
  lastGoodPos_ = playerPos();
  onCommandBroadcast = options_.onCommandBroadcast;
  registerAdminBroadcast();
  registerPeerSession();
}
Session::~Session() {
  assertWorldThread("Session::~Session");
  detachFromWorld();
}

void Session::assertWorldThread(const char *context) const noexcept {
  if (std::this_thread::get_id() != worldThreadId_) {
    std::fprintf(stderr, "FATAL: %s invoked off world/main thread\n", context);
    std::abort();
  }
}

bool Session::canUseGameMasterBlocks() const noexcept {
  if (phase_ != Phase::Play || options_.commandPermissionLevel < 2)
    return false;
  return playerEntity_ ? playerEntity_->creative : (playerMode() == 1);
}

void Session::detachFromWorld() {
  assertWorldThread("Session::detachFromWorld");
  if (worldDetached_ || detachingFromWorld_)
    return;
  detachingFromWorld_ = true;
#ifdef TUFF_PLUGIN_LOADER
  if (plugin::guiHooks)
    plugin::guiHooks->detach(*this, true);
#endif
#ifdef TUFF_CARPET
  if (commandRevision_)
    carpet::monitor::loggerDisconnected(username_);
#endif
  if (asyncAuth_ && asyncAuth_->cancelled)
    asyncAuth_->cancelled->store(true, std::memory_order_release);
  asyncAuth_.reset();
  clearBlockDestructionProgress();
  // 1. Align with vanilla ServerGamePacketListenerImpl.onDisconnect ->
  //    AbstractContainerMenu.removed: while playerEntity_ is STILL valid and
  //    bound, close any open container menu AND drain player inventory (cid 0)
  //    cursor + 2x2 crafting grid items, syncing them into playerEntity_.
  closeCurrentContainer(false);
  // 2. Align with vanilla PlayerList.remove -> save(player): invoke host leave
  //    callback ONCE while playerEntity_ is still bound and holds all returned
  //    menu/cursor/crafting items.
  if (options_.onSessionLeave && !leaveHookNotified_) {
    leaveHookNotified_ = true;
    options_.onSessionLeave(*this);
  }
  // 3. Only AFTER saving: broadcast peer leave, unregister peer/admin
  //    tracking, detach playerEntity_, and invalidate chunk tokens.
  broadcastPeerLeave();
  unregisterPeerSession();
  unregisterAdminBroadcast();
  detachPlayerEntity();
  for (auto &[_, token] : chunkGenerations_) {
    if (token)
      token->store(false, std::memory_order_release);
  }
  chunkGenerations_.clear();
  managedResidency_ = {};
  managedChunks_ = {};
  respawnDimensionResolver_ = {};
  worldDetached_ = true;
  detachingFromWorld_ = false;
}

void Session::attachPlayerEntity() {
  assertWorldThread("Session::attachPlayerEntity");
  if (worldDetached_ || (playerEntity_ && !playerEntity_->isRemoved()))
    return;
  auto player = std::make_shared<ServerPlayer>(
      *world_, playerPos(), username_.empty() ? std::string("Player") : username_);
  for (std::size_t i = 0; i < 4; ++i) {
    const std::uint32_t word =
        (static_cast<std::uint32_t>(uuid_[i * 4]) << 24) |
        (static_cast<std::uint32_t>(uuid_[i * 4 + 1]) << 16) |
        (static_cast<std::uint32_t>(uuid_[i * 4 + 2]) << 8) |
        static_cast<std::uint32_t>(uuid_[i * 4 + 3]);
    player->uuid[i] = static_cast<std::int32_t>(word);
  }
  player->yaw = playerYaw();
  player->pitch = playerPitch();
  player->flying = playerMode() == 1 || playerMode() == 3;
  player->applyGameMode(playerMode());
  player->entityData().set(ServerPlayer::kDataPlayerMainHandId,
                           playerMainHand_);
  player->entityData().set(
      ServerPlayer::kDataPlayerModeCustomisationId,
      static_cast<std::int8_t>(playerModelCustomisation_));
  player->setTextFilteringEnabled(textFilteringEnabled_);
  player->onItemPickup = [this](const ItemStack &item) -> int {
    if (item.empty() || phase_ != Phase::Play)
      return 0;
    return insertPlayerPickup(
        item, playerSelectedSlot(), playerEntity_ && playerEntity_->creative,
        [&](int slot) -> const ItemStack & { return playerInventory()[slot]; },
        [&](int slot, ItemStack stack) { setSlot(slot, std::move(stack)); });
  };
  // ServerPlayer.awardStat also updates all objectives for this stat.
  auto award = [this](StatCategory category, std::string_view key, int count) {
    if (progression_)
      progression_->stats().increment(category, key, count);
    auto &board = world_->scoreboard();
    const auto objectives = board.listObjectives();
    if (objectives.empty())
      return;
    std::string criterion(statCategoryId(category));
    std::replace(criterion.begin(), criterion.end(), ':', '.');
    criterion += ':';
    for (char c : key)
      criterion += c == ':' ? '.' : c;
    for (const auto *obj : objectives) {
      if (obj->criteria != criterion)
        continue;
      const auto *score = board.getPlayerScoreInfo(username_, obj->name);
      // ScoreAccess.add uses wrapping Java int arithmetic.
      const auto value = static_cast<std::uint32_t>(score ? score->value : 0);
      board.setScore(username_, obj->name, static_cast<std::int32_t>(value + count));
    }
  };
  player->onHandDrop = [award](const ItemStack &item) {
    award(StatCategory::Dropped, item.id(), item.count);
    award(StatCategory::Custom, "minecraft:drop", 1);
  };
  player->onItemCollected = [award](const ItemStack &item, int count) {
    award(StatCategory::PickedUp, item.id(), count);
  };
  player->onFishingRodHooked =
      [this](const ItemStack &rod, const Entity &target,
             std::span<const ItemStack> loot) {
        if (progression_)
          progression_->onFishingRodHooked(rod, target, loot, &world_->tagBundle());
      };
  player->onFishCaught = [award] {
    award(StatCategory::Custom, "minecraft:fish_caught", 1);
  };
  auto pickupTrigger = [this](CriteriaTriggerId trigger) {
    return [this, trigger](const ItemStack &item, const Entity &other) {
      if (progression_ && playerEntity_)
        progression_->onThrownItemPickup(trigger, item, *playerEntity_, other,
                                         &world_->tagBundle());
    };
  };
  player->onThrownItemPickedUpByEntity =
      pickupTrigger(CriteriaTriggerId::ThrownItemPickedUpByEntity);
  player->onThrownItemPickedUpByPlayer =
      pickupTrigger(CriteriaTriggerId::ThrownItemPickedUpByPlayer);
  player->onInventorySlotChanged = [this](int slot, const ItemStack &item) {
    if (syncingPlayerEquipment_ || !playerEntity_ || slot < 0 ||
        slot >= static_cast<int>(playerInventory().size()))
      return;

    if (phase_ == Phase::Play) {
      Writer out;
      out.varInt(slot);
      stack(out, item);
      packet(data_.playClientbound.setPlayerInventory, std::move(out));
    }
  };
  player->onExperienceChanged = [this]() { sendExperience(); };
  player->onPositionTeleport = [this](Vec3 pos) {
    if (!playerEntity_ || phase_ != Phase::Play)
      return;
    lastReportedPos_ = pos;
    resetMovePosition();
    // Relative.ROTATION | Relative.DELTA, including ROTATE_DELTA (26.1).
    constexpr int rotationAndDelta = (3 << 3) | (15 << 5);
    sendTeleportPosition(rotationAndDelta);
  };
  player->cooldowns.onCooldownChanged = [this](std::string_view itemId,
                                               int ticks) {
    sendCooldown(itemId, ticks);
  };
  player->onDied = [this](const DamageSource &source) {
    handlePlayerDied(source);
  };
  player->onMobEffectAdded = [this](const MobEffectInstance &inst) {
    if (phase_ == Phase::Play && playerEntity_)
      sendMobEffectUpdate(options_.playerId, inst);
  };
  player->onMobEffectRemoved = [this](MobEffectId id) {
    if (phase_ == Phase::Play && playerEntity_)
      sendMobEffectRemove(options_.playerId, id);
  };
  player->profileProperties.clear();
  player->profileProperties.reserve(loginProperties_.size());
  for (const auto &prop : loginProperties_) {
    player->profileProperties.push_back(
        ProfileProperty{prop.name, prop.value, prop.signature});
  }
  if (playerEntity_)
    player->progression = playerEntity_->progression;
  player->menus = menuState_;
  player->inventory = std::move(playerInventory());
  player->selectedSlot = playerSelectedSlot();
  playerEntity_ = player;
  pendingSlots_.reset();
  if (progression_)
    progression_->bindPlayer(*playerEntity_);
  syncHeldEquipment();
  world_->addEntityWithId(std::move(player), options_.playerId);
}

void Session::setProgression(SessionProgression *progression) {
  progression_ = progression;
  if (progression_ && playerEntity_)
    progression_->bindPlayer(*playerEntity_);
}

void Session::detachPlayerEntity() {
  assertWorldThread("Session::detachPlayerEntity");
  if (!playerEntity_)
    return;
  lastReportedPos_ = playerPos();
  pendingYaw_ = playerYaw();
  pendingPitch_ = playerPitch();
  pendingMode_ = playerMode();
  pendingSelection_ = playerSelectedSlot();
  pendingShift_ = playerShift();
  pendingSlots_ = std::make_unique<Slots>(playerInventory());
  auto player = std::move(playerEntity_);
  player->onItemPickup = {};
  player->onItemCollected = {};
  player->onHandDrop = {};
  player->onFishingRodHooked = {};
  player->onFishCaught = {};
  player->onThrownItemPickedUpByEntity = {};
  player->onThrownItemPickedUpByPlayer = {};
  player->onInventorySlotChanged = {};
  player->onExperienceChanged = {};
  player->onPositionTeleport = {};
  player->cooldowns.onCooldownChanged = {};
  player->onDied = {};
  player->onMobEffectAdded = {};
  player->onMobEffectRemoved = {};
  if (!player->isRemoved() && world_) {
    player->stopRiding();
    player->stopSleeping();
    world_->removeEntity(player);
  }
}
void Session::setWorldClockSource(const WorldClocks &clocks,
                                  bool advanceTime) {
  worldClocks_ = &clocks;
  advanceTime_ = advanceTime;
}
void Session::writeWorldClock(Writer &out, int holderId,
                              const WorldClockState &state) const {
  // ClientboundSetTimePacket / ClockNetworkState: registry holder identity,
  // VarLong total, partial, then the effective rate. A paused clock and the
  // global advance_time rule both advertise zero; tick-freeze is represented
  // separately by the existing ticking-state packet and does not change this.
  out.varInt(holderId);
  out.varLong(state.totalTicks);
  out.f32(state.partialTick);
  out.f32(state.paused || !advanceTime_ ? 0.0f : state.rate);
}
void Session::writeWorldClock(Writer &out,
                              BuiltinWorldClock clock) const {
  const std::size_t index = static_cast<std::size_t>(clock);
  writeWorldClock(out, data_.worldClockIds[index], worldClocks_->state(clock));
}
void Session::sendSetTime() {
  Writer out;
  out.i64(world_->gameTime());
  if (!worldClocks_) {
    out.varInt(0);
    packet(data_.playClientbound.setTime, std::move(out));
    return;
  }
  struct ClockWireEntry {
    int holderId = -1;
    const WorldClockState *state = nullptr;
  };
  std::vector<ClockWireEntry> entries;
  entries.reserve(worldClocks_->clocks().size());
  // Emit the two built-in clocks first in fixed order (overworld, the_end) for
  // deterministic wire parity, followed by all other registered clocks present
  // in the client's world_clock registry.
  if (const auto *ov = worldClocks_->findClock("minecraft:overworld");
      ov && data_.worldClockIds[0] >= 0) {
    entries.push_back({data_.worldClockIds[0], ov});
  }
  if (const auto *end = worldClocks_->findClock("minecraft:the_end");
      end && data_.worldClockIds[1] >= 0) {
    entries.push_back({data_.worldClockIds[1], end});
  }
  for (const auto &[clockId, state] : worldClocks_->clocks()) {
    if (clockId == "minecraft:overworld" || clockId == "minecraft:the_end")
      continue;
    if (const auto it = data_.worldClockIdsByName.find(clockId);
        it != data_.worldClockIdsByName.end() && it->second >= 0) {
      entries.push_back({it->second, &state});
    }
  }
  out.varInt(static_cast<int>(entries.size()));
  for (const ClockWireEntry &entry : entries)
    writeWorldClock(out, entry.holderId, *entry.state);
  packet(data_.playClientbound.setTime, std::move(out));
}
void Session::sendWorldClockUpdate(BuiltinWorldClock clock) {
  if (!worldClocks_ || phase_ != Phase::Play)
    return;
  Writer out;
  out.i64(world_->gameTime());
  out.varInt(1);
  writeWorldClock(out, clock);
  packet(data_.playClientbound.setTime, std::move(out));
}
void Session::sendWorldClockUpdate(std::string_view clockId) {
  if (!worldClocks_ || phase_ != Phase::Play || clockId.empty())
    return;
  const std::string key = (clockId.find(':') != std::string_view::npos)
                              ? std::string(clockId)
                              : ("minecraft:" + std::string(clockId));
  const WorldClockState *state = worldClocks_->findClock(key);
  if (!state)
    return;
  const auto it = data_.worldClockIdsByName.find(key);
  if (it == data_.worldClockIdsByName.end() || it->second < 0)
    return;
  Writer out;
  out.i64(world_->gameTime());
  out.varInt(1);
  writeWorldClock(out, it->second, *state);
  packet(data_.playClientbound.setTime, std::move(out));
}
void appendEncodedOutPacket(Bytes &dst, OutPacket &packet,
                            std::optional<crypto::Aes128Cfb8> &txCipher) {
  if (packet.enableTxEncryptionKey)
    txCipher.emplace(*packet.enableTxEncryptionKey);
  if (packet.stillValid && !packet.stillValid())
    return;
  const std::size_t prevSize = dst.size();
  if (packet.deferred) {
    Bytes produced = packet.deferred();
    if (produced.empty())
      return;
    if (dst.empty())
      dst = std::move(produced);
    else
      dst.insert(dst.end(), produced.begin(), produced.end());
  } else if (packet.packetId >= 0) {
    framePacketInto(dst, packet.packetId, packet.payload(),
                    packet.compressionThreshold);
  } else if (!packet.bytes.empty()) {
    if (packet.preframedBody && packet.compressionThreshold >= 0) {
      std::size_t off = 0;
      const auto body = popFrameView(packet.bytes, off);
      if (!body || off != packet.bytes.size())
        throw ProtocolError("invalid preframed packet");
      frameBodyCompressedInto(dst, *body, packet.compressionThreshold);
    } else if (dst.empty()) {
      dst = std::move(packet.bytes);
    } else {
      dst.insert(dst.end(), packet.bytes.begin(), packet.bytes.end());
    }
  } else {
    return;
  }
  if (packet.encrypted) {
    if (!txCipher)
      throw ProtocolError("tx encryption requested without cipher");
    txCipher->encryptInPlace(std::span<std::uint8_t>(dst).subspan(prevSize));
  }
}

void Session::packet(int id, const Writer &payload) {
  if (closed())
    return;
  // Framing/compression/encryption is left to takeOutput() or the writer thread.
  enqueue(OutPacket{payload.data, id, {}, 0, {}, activeCompressionThreshold(),
                    false, encryptionEnabled_, std::nullopt});
}
void Session::packet(int id, Writer &&payload) {
  if (!closed())
    enqueue(OutPacket{std::move(payload.data), id, {}, 0, {},
                      activeCompressionThreshold(), false, encryptionEnabled_,
                      std::nullopt});
}
void Session::scalarPacket(int id, ScalarPayload payload) {
  OutPacket item{};
  item.packetId = id;
  item.compressionThreshold = activeCompressionThreshold();
  item.encrypted = encryptionEnabled_;
  item.scalar = payload;
  enqueue(std::move(item));
}
void Session::enqueue(OutPacket item) {
  if (closed())
    return;
  const std::size_t charge = outPacketCharge(item);
  if (!options_.unlimitedNetwork &&
      (output_.size() >= maxQueuedOutputPackets ||
       charge > maxQueuedOutputBytes ||
       outputBytes_ > maxQueuedOutputBytes - charge)) {
    output_.clear();
    outputBytes_ = 0;
    error_ = "Connection output backlog exceeded";
    backpressureClosed_ = true;
    phase_ = Phase::Closed;
    detachFromWorld();
    if (diagnostic)
      diagnostic(error_);
    return;
  }
  outputBytes_ += charge;
  if (output_.empty() && output_.capacity() < 16)
    output_.reserve(16);
#ifdef TUFF_CARPET
  carpet::monitor::packetOut();
#endif
  output_.push_back(std::move(item));
}
void Session::queue(Bytes bytes) {
  enqueue(OutPacket{std::move(bytes), -1, {}, 0, {},
                    activeCompressionThreshold(), true, encryptionEnabled_,
                    std::nullopt});
}
void Session::queueDeferred(std::function<Bytes()> producer,
                            std::size_t retainedBytes,
                            std::function<bool()> stillValid) {
  enqueue(OutPacket{{}, -1, std::move(producer), retainedBytes,
                    std::move(stillValid), -1, false, encryptionEnabled_,
                    std::nullopt});
}
void Session::send(std::string_view name, const Writer &payload) {
  if (closed())
    return;
  packet(data_.packet(phaseName(phase_), "clientbound", name), payload);
}
void Session::send(std::string_view name, Writer &&payload) {
#ifdef TUFF_PLUGIN_LOADER
  if (plugin::guiHooks && (name == "open_screen" || name == "mount_screen_open" ||
                           name == "player_combat_kill"))
    plugin::guiHooks->detach(*this, false);
#endif
  if (!closed())
    packet(data_.packet(phaseName(phase_), "clientbound", name),
           std::move(payload));
}
std::vector<OutPacket> Session::takeOutputItems() {
  outputBytes_ = 0;
  if (output_.empty())
    return {};
  return std::exchange(output_, {});
}
std::vector<Bytes> Session::takeOutput() {
  std::vector<OutPacket> items = takeOutputItems();
  std::vector<Bytes> packets;
  packets.reserve(items.size());
  for (auto &item : items) {
    Bytes produced;
    appendEncodedOutPacket(produced, item, txCipher_);
    if (!produced.empty())
      packets.push_back(std::move(produced));
  }
  return packets;
}
void Session::disconnect(const std::string &reason) {
  assertWorldThread("Session::disconnect");
  if (closed() || detachingFromWorld_)
    return;
  error_ = reason;
  Writer payload;
  if (phase_ == Phase::Login) {
    payload.string("{\"text\":\"" + jsonEscape(reason) + "\"}");
    send("login_disconnect", payload);
  } else if (phase_ == Phase::Play || phase_ == Phase::Configuration) {
    nbtText(payload, reason);
    send("disconnect", payload);
  }
  phase_ = Phase::Closed;
  detachFromWorld();
  if (diagnostic)
    diagnostic(reason);
}
std::optional<Session::ReceiveSettings> Session::takeReceiveSettings() {
  assertWorldThread("Session::takeReceiveSettings");
  if (phase_ == Phase::Login && loginState_ == LoginState::Verifying)
    return {};
  return ReceiveSettings{phase_, rxCompressionActive_ ? options_.compressionThreshold : -1,
                         std::exchange(pendingRxKey_, std::nullopt)};
}

void Session::receive(std::span<const std::uint8_t> bytes) {
  assertWorldThread("Session::receive");
  if (closed())
    return;
  try {
    if (!embeddedInput_)
      embeddedInput_ = std::make_unique<InboundStream>();
    auto &stream = *embeddedInput_;
    stream.append(bytes);
    while (!closed()) {
      auto settings = takeReceiveSettings();
      if (!settings)
        break;
      stream.configure(std::move(*settings));
      auto packet = stream.next(data_);
      if (!packet)
        break;
      dispatch(*packet);
    }
  } catch (const std::exception &) {
    disconnect("Invalid or unsupported protocol packet");
  }
}

void Session::dispatch(const InboundPacket &in) {
  assertWorldThread("Session::dispatch");
  if (closed())
    return;
  try {
    if (in.phase != phase_)
      throw ProtocolError("unexpected packet phase");
#ifdef TUFF_CARPET
    carpet::monitor::packetIn();
#endif
    handle(in);
  } catch (const std::exception &) {
    disconnect("Invalid or unsupported protocol packet");
  }
}

void Session::handle(const InboundPacket &in) {
  const int id = in.id;
  if (phase_ == Phase::Handshake) {
    if (id != 0)
      throw ProtocolError("expected handshake");
    const auto &[version, next] = in.get<inbound::Handshake>();
    if (next != 1 && next != 2 && next != 3)
      throw ProtocolError("invalid handshake");
    if (next == 1) {
      phase_ = Phase::Status;
    } else if (next == 3) {
      // Matches 26.1 ServerHandshakePacketListenerImpl.handleIntention (41-50).
      phase_ = Phase::Login;
      loginTicks_ = 0;
      if (!options_.acceptsTransfers) {
        error_ = "multiplayer.disconnect.transfers_disabled";
        Writer payload;
        payload.string(
            "{\"translate\":\"multiplayer.disconnect.transfers_disabled\"}");
        send("login_disconnect", payload);
        phase_ = Phase::Closed;
        detachFromWorld();
        if (diagnostic)
          diagnostic(error_);
        return;
      }
      isTransfer_ = true;
      if (version != 775)
        disconnect("Requires Minecraft 26.1 protocol 775");
    } else {
      phase_ = Phase::Login;
      loginTicks_ = 0;
      isTransfer_ = false;
      if (version != 775)
        disconnect("Requires Minecraft 26.1 protocol 775");
    }
  } else if (phase_ == Phase::Status) {
    if (id == 0) {
      int online = 0;
      if (options_.onlineCount) {
        online = std::max(0, options_.onlineCount());
      } else {
        for (Session *peer : collectPeerSessions()) {
          if (peer && !peer->closed() && peer->phase() == Phase::Play)
            ++online;
        }
      }
      const int maxPlayers = std::max(0, options_.maxPlayers);
      std::string sample;
#ifdef TUFF_CARPET
      if (online && carpet::pingPlayerListLimit > 0) {
        std::vector<carpet::ListedProfile> profiles;
        for (Session *peer : collectPeerSessions()) {
          if (!peer || peer->closed() || peer->phase() != Phase::Play)
            continue;
          if (peer->allowsListing_)
            profiles.emplace_back(peer->username_, PlayerListStore::formatUuid(peer->uuid()));
          else
            profiles.emplace_back("Anonymous Player", "00000000-0000-0000-0000-000000000000");
        }
        if (commandContext_ && carpet::allowListingFakePlayers)
          for (auto &profile : carpet::fakeProfiles(*commandContext_))
            profiles.push_back(std::move(profile));
        // Status pings must not advance the world's simulation RNG.
        static thread_local std::mt19937 random(std::random_device{}());
        const size_t size = std::min<size_t>(profiles.size(), carpet::pingPlayerListLimit);
        const auto offset = std::uniform_int_distribution<size_t>(0, profiles.size() - size)(random);
        std::shuffle(profiles.begin() + offset, profiles.begin() + offset + size, random);
        sample = ",\"sample\":[";
        for (size_t i = 0; i < size; ++i) {
          auto &[name, id] = profiles[offset + i];
          auto json = "{\"name\":\"" + jsonEscape(name) + "\",\"id\":\"" + id + "\"}";
          if (sample.size() + json.size() > 30000)
            break;
          if (i)
            sample += ',';
          sample += json;
        }
        sample += ']';
      }
#endif
      Writer out;
      out.string("{\"version\":{\"name\":\"26.1 Tuff\",\"protocol\":775},"
                 "\"players\":{\"max\":" +
                 std::to_string(maxPlayers) +
                 ",\"online\":" + std::to_string(online) + sample +
                 "},\"description\":{\"text\":\"" + jsonEscape(options_.motd) +
                 "\"},\"enforcesSecureChat\":false}");
      send("status_response", std::move(out));
    } else if (id == 1) {
      scalarPacket(data_.statusPongResponse, ScalarPayload::i64(in.get<std::int64_t>()));
      phase_ = Phase::Closed;
    } else
      throw ProtocolError("bad status packet");
  } else if (phase_ == Phase::Login) {
    if (id == 0 && loginState_ == LoginState::Hello && username_.empty()) {
      username_ = in.get<std::string>();
      if (username_.empty() ||
          !std::all_of(username_.begin(), username_.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_';
          }))
        throw ProtocolError("invalid username");
      if (options_.onlineMode) {
        if (!rsaKeyPair_)
          throw ProtocolError("missing rsa key pair");
        crypto::secureRandomBytes(challenge_);
        loginState_ = LoginState::Key;
        Writer out;
        out.string("");
        out.varInt(
            static_cast<std::int32_t>(rsaKeyPair_->publicKey.spkiDer.size()));
        out.raw(rsaKeyPair_->publicKey.spkiDer);
        out.varInt(static_cast<std::int32_t>(challenge_.size()));
        out.raw(challenge_);
        out.bool_(true);
        send("hello", std::move(out));
      } else {
        uuid_ = offlineUuid(username_);
        loginProperties_.clear();
        completeLogin();
      }
    } else if (id == 1 && loginState_ == LoginState::Key) {
      handleLoginKey(in);
    } else if (id == 3 && loginState_ == LoginState::Finished &&
               !username_.empty()) {
      phase_ = Phase::Configuration;
      keepAlive_.reset();
      keepAliveSent_ = connectionTicks_;
      keepAliveLastWall_ = std::chrono::steady_clock::now();
      keepAliveSentWall_ = keepAliveLastWall_;
      // Offer no known packs: all registry values in the exported stream are
      // present. This also avoids trusting a different patch client's cache.
      Writer out;
      out.varInt(0);
      send("select_known_packs", out);
      awaitingKnownPacks_ = true;
    } else
      throw ProtocolError("unexpected login packet");
  } else if (phase_ == Phase::Configuration) {
    const auto isCfg = [&](std::string_view name) {
      return in.name == name;
    };
    if (isCfg("select_known_packs")) {
      if (!awaitingKnownPacks_ || in.get<int>() != 0)
        throw ProtocolError("bad known packs reply");
      awaitingKnownPacks_ = false;
      for (const auto &bytes : data_.configuration) {
        std::size_t off = 0;
        const auto body = popFrameView(bytes, off);
        if (!body) throw ProtocolError("invalid configuration frame");
        Reader packet(*body);
        const int packetId = packet.varInt();
        if (world_->customBlockTags() && packetId == data_.packet("configuration", "clientbound", "update_tags"))
          queue(replaceBlockTagPacket(bytes, data_, *world_->customBlockTags(), packetId));
        else
          queue(bytes);
      }
      configuredBlockTagRevision_ = world_->blockTagRevision();
      send("finish_configuration");
      finishSent_ = true;
    } else if (isCfg("finish_configuration")) {
      if (!finishSent_)
        throw ProtocolError("early configuration finish");
      phase_ = Phase::Play;
      keepAlive_.reset();
      keepAliveSent_ = connectionTicks_;
      keepAliveLastWall_ = std::chrono::steady_clock::now();
      keepAliveSentWall_ = keepAliveLastWall_;
      syncManagedResidency();
      join();
      if (configuredBlockTagRevision_ != world_->blockTagRevision())
        sendBlockTagUpdate();
    } else if (isCfg("client_information")) {
      handleClientInformation(in);
    } else if (isCfg("keep_alive")) {
      handleKeepAlive(in);
#ifdef TUFF_SERVUX
    } else if (isCfg("custom_payload")) {
      const auto &payload = in.get<inbound::Payload>();
      Reader body(payload.data);
      handleServuxPayload(payload.channel, body);
#endif
    } else if (!isCfg("cookie_response") && !isCfg("resource_pack") &&
               !isCfg("accept_code_of_conduct") &&
               !isCfg("custom_click_action") &&
               !isCfg("pong") && !isCfg("custom_payload")) {
      throw ProtocolError("unsupported configuration packet");
    }
    // Client information and optional configuration ack/keepalive/payload packets need no world state.
  } else if (phase_ == Phase::Play)
    play(in);
}

void Session::handleLoginKey(const InboundPacket &in) {
  const auto &[encryptedSecret, encryptedChallenge] = in.get<inbound::LoginKey>();
  if (!rsaKeyPair_)
    throw ProtocolError("bad key packet");
  const auto secret = crypto::rsaDecryptPkcs1v15(*rsaKeyPair_, encryptedSecret);
  const auto decryptedChallenge =
      crypto::rsaDecryptPkcs1v15(*rsaKeyPair_, encryptedChallenge);
  if (!secret || secret->size() != 16 || !decryptedChallenge ||
      decryptedChallenge->size() != challenge_.size() ||
      !std::equal(challenge_.begin(), challenge_.end(),
                  decryptedChallenge->begin())) {
    throw ProtocolError("invalid encryption challenge or secret");
  }
  std::array<std::uint8_t, 16> sharedSecret{};
  std::copy_n(secret->begin(), 16, sharedSecret.begin());
  pendingRxKey_ = sharedSecret;
  encryptionEnabled_ = true;
  OutPacket enableTx{};
  enableTx.enableTxEncryptionKey = sharedSecret;
  enqueue(std::move(enableTx));

  const std::string serverHash =
      crypto::digestData("", sharedSecret, rsaKeyPair_->publicKey.spkiDer);
  const bool hasCustomVerifier = static_cast<bool>(options_.authVerifier);
  const bool runAsync = options_.asyncOnlineAuth.value_or(!hasCustomVerifier);
  crypto::AuthVerifierFn verifier =
      hasCustomVerifier
          ? options_.authVerifier
          : crypto::AuthVerifierFn(&crypto::defaultMojangHasJoinedVerifier);
  if (runAsync) {
    loginState_ = LoginState::Verifying;
    asyncAuth_ = crypto::startAsyncAuthVerification(std::move(verifier),
                                                    username_, serverHash);
    return;
  }
  finishOnlineLogin(verifier(username_, serverHash));
}

void Session::pollAsyncLogin() {
  assertWorldThread("Session::pollAsyncLogin");
  if (closed() || phase_ != Phase::Login ||
      loginState_ != LoginState::Verifying || !asyncAuth_) {
    return;
  }
  if (!asyncAuth_->future.valid() ||
      asyncAuth_->future.wait_for(std::chrono::seconds(0)) !=
          std::future_status::ready) {
    return;
  }
  const auto profile = asyncAuth_->future.get();
  asyncAuth_.reset();
  finishOnlineLogin(profile);
}

void Session::finishOnlineLogin(
    const std::optional<crypto::AuthProfile> &profile) {
  if (!profile) {
    disconnect("Failed to verify username!");
    return;
  }
  if (!profile->name.empty())
    username_ = profile->name;
  uuid_ = profile->uuid;
  loginProperties_ = profile->properties;
  completeLogin();
}

void Session::completeLogin() {
  if (options_.onBeforeLoginComplete) {
    if (!options_.onBeforeLoginComplete(*this)) {
      if (!closed())
        disconnect("Disconnected by server");
      return;
    }
  }
  if (options_.onCheckDuplicateUuid) {
    if (!options_.onCheckDuplicateUuid(uuid_, this)) {
      if (!closed())
        disconnect("You logged in from another location");
      return;
    }
  } else if (shouldTrackPeers()) {
    for (Session *peer : collectPeerSessions()) {
      if (peer && peer != this && !peer->closed() &&
          peer->phase() != Phase::Closed && peer->uuid() == uuid_) {
        peer->disconnect("You logged in from another location");
      }
    }
  }
  if (options_.compressionThreshold >= 0) {
    Writer compOut;
    compOut.varInt(options_.compressionThreshold);
    send("login_compression", std::move(compOut));
    rxCompressionActive_ = true;
    txCompressionActive_ = true;
  }
  loginState_ = LoginState::Finished;
  Writer out;
  session_internal::uuid(out, uuid_);
  out.string(username_);
  out.varInt(static_cast<std::int32_t>(loginProperties_.size()));
  for (const auto &prop : loginProperties_) {
    out.string(prop.name);
    out.string(prop.value);
    out.bool_(prop.signature.has_value());
    if (prop.signature)
      out.string(*prop.signature);
  }
  send("login_finished", std::move(out));
}

void Session::positionPacket(Writer &out, Vec3 pos, Vec3 motion, float yaw,
                             float pitch, int relativeFlags) {
  out.f64(pos.x);
  out.f64(pos.y);
  out.f64(pos.z);
  out.f64(motion.x);
  out.f64(motion.y);
  out.f64(motion.z);
  out.f32(yaw);
  out.f32(pitch);
  out.i32(relativeFlags);
}
void Session::writeCommonPlayerSpawnInfo(Writer &out, const std::string &dimId,
                                         int dimTypeRegistryId,
                                         std::int64_t hashedSeed, bool isFlat,
                                         int seaLevel) const {
  out.varInt(dimTypeRegistryId);
  out.string(dimId);
  out.i64(hashedSeed);
  out.u8(static_cast<std::uint8_t>(playerMode()));
  out.u8(255);
  out.bool_(false);
  out.bool_(isFlat);
  out.bool_(lastDeathLocation_.has_value());
  if (lastDeathLocation_) {
    out.string(lastDeathLocation_->dimensionId);
    out.position(lastDeathLocation_->pos);
  }
  out.varInt(playerEntity_ ? playerEntity_->portalCooldown : 0);
  out.varInt(seaLevel);
}

void Session::resetDimensionViewState() {
  for (auto &[pos, token] : chunkGenerations_)
    if (token)
      token->store(false, std::memory_order_release);
  chunkGenerations_.clear();
  trackedEntities_.clear();
  knownPlayerInfo_.clear();
  changedBlocks_.clear();
  sentChunks_.clear();
  pendingChunks_.clear();
  awaitingLightChunks_.clear();
  availableChunks_.clear();
  managedPendingResidency_.clear();
  sentChunkBlockLight_.clear();
  sentChunkSkyLight_.clear();
  chunkCenter_.reset();
  cancelActiveUse();
  clearBlockDestructionProgress();
  bundleSelectedItems_.clear();
  lastSelfDataRevision_ = 0;
  hasSentHealth_ = false;
  wasSleeping_ = false;
  cameraEntityId_ = 0;
  unacknowledgedBatches_ = 0;
  batchQuota_ = 0.0f;
  lastChunkQuotaTick_ = -1;
  joinPositionPending_ = false;
  clientIsFloating_ = false;
  aboveGroundTickCount_ = 0;
}

void Session::join() {
  const int height = world_->maxY() - world_->minY();
  if (height < kDimensionMinHeight || (height & 15) != 0 ||
      (world_->minY() & 15) != 0)
    throw ProtocolError("network dimension height must be section-aligned");
  Writer out;
  out.i32(options_.playerId);
  out.bool_(options_.hardcore);
  std::vector<std::string> dims;
  dims.reserve(options_.availableDimensions.size() + 1);
  bool hasCurrent = false;
  for (const auto &raw : options_.availableDimensions) {
    const std::string normalized = normalizeDimensionId(raw);
    if (std::find(dims.begin(), dims.end(), normalized) == dims.end())
      dims.push_back(normalized);
    if (normalized == currentDimensionId_)
      hasCurrent = true;
  }
  if (!hasCurrent)
    dims.insert(dims.begin(), currentDimensionId_);
  out.varInt(static_cast<int>(dims.size()));
  for (const auto &dim : dims)
    out.string(dim);
  out.varInt(std::max(1, options_.maxPlayers));
  out.varInt(effectiveViewDistance_);
  out.varInt(std::clamp(options_.simulationDistance, 1, 32));
  out.bool_(world_->rules.reducedDebugInfo);
  const bool immediateRespawn = [](const auto &rules) {
    if constexpr (requires { rules.immediateRespawn; }) {
      return static_cast<bool>(rules.immediateRespawn);
    } else {
      return false;
    }
  }(world_->rules);
  out.bool_(!immediateRespawn);
  out.bool_(world_->rules.limitedCrafting);
  writeCommonPlayerSpawnInfo(
      out, currentDimensionId_, data_.dimensionTypeId(currentDimensionTypeId_),
      options_.hashedSeed, options_.isFlat, options_.seaLevel);
  out.bool_(false);
  send("login", out);
  {
    // Matches 26.1 PlayerList.placeNewPlayer (PlayerList.java:185).
    const bool difficultyLocked = [](const auto &w) {
      if constexpr (requires { w.difficultyLocked; }) {
        return static_cast<bool>(w.difficultyLocked);
      } else {
        (void)w;
        return false;
      }
    }(*world_);
    sendDifficulty(world_->difficulty, difficultyLocked);
  }
  sendPlayerInfoUpdateFor(*this, 0x1D);
  knownTabUuids_.insert(uuid_);
  out = {};
  const std::uint8_t abilityFlags =
      (playerMode() == 1) ? 0x0F : ((playerMode() == 3) ? 0x07 : 0x00);
  out.u8(abilityFlags);
  out.f32(0.05f);
  out.f32(0.1f);
  packet(data_.playClientbound.playerAbilities, std::move(out));
  out = {};
  const Pos defaultWorldSpawn{0, 64, 0};
  const Vec3 defaultOptionSpawn = ServerOptions{}.spawn;
  const bool usesDefaultOptionSpawn =
      (options_.spawn - defaultOptionSpawn).lengthSqr() < 1.0e-12;
  const Pos spawnBlock =
      (world_->worldSpawn != defaultWorldSpawn || usesDefaultOptionSpawn)
          ? world_->worldSpawn
          : Pos{static_cast<int>(std::floor(playerPos().x)),
                static_cast<int>(std::floor(playerPos().y)),
                static_cast<int>(std::floor(playerPos().z))};
  const float spawnYaw = [](const auto &w) -> float {
    if constexpr (requires { w.spawnAngle(); }) {
      return w.spawnAngle();
    } else {
      (void)w;
      return 0.0f;
    }
  }(*world_);
  out.string(currentDimensionId_);
  out.position(spawnBlock);
  out.f32(spawnYaw);
  out.f32(world_->worldSpawnPitch);
  send("set_default_spawn_position", std::move(out));
  scalarPacket(data_.playClientbound.setChunkCacheRadius,
               ScalarPayload::varInt(effectiveViewDistance_));
  sendCommands();
  sendUpdateRecipes();
  {
    // 26.1 PlayerList.sendPlayerPermissionLevel: entity_event 24..28 notifies
    // the client of its OP permission level (required for F3+F4 switcher).
    sendEntityEvent(options_.playerId,
                    permissionLevelEntityEvent(options_.commandPermissionLevel),
                    EntityEventScope::SelfOnly);
    sendReducedDebugInfo(world_->rules.reducedDebugInfo);
  }
  if (commandContext_ && commandContext_->ticks) {
    // ServerTickRateManager.updateJoiningPlayer.
    sendTickingState(*commandContext_->ticks);
    sendTickingStep(*commandContext_->ticks);
  }
  refreshChunkView();
  if (world_->isRaining()) {
    sendGameEvent(1, 0.0f);
    sendGameEvent(7, world_->getRainLevel(1.0f));
    sendGameEvent(8, world_->getThunderLevel(1.0f));
  }
  out = {};
  out.u8(13);
  out.f32(0);
  packet(data_.playClientbound.gameEvent, std::move(out));
#ifdef TUFF_SERVUX
  syncServux(true);
#endif
#ifdef TUFF_CARPET
  // Keep the initial entity bundles at the end of the join sequence.
  commandRevision_ = carpet::commandsRevision;
  auto greeting = nbt::Tag::makeCompound();
  greeting.put("69", nbt::Tag::makeString(carpet::version()));
  sendCarpetPayload(greeting);
#endif
  sendChunkBatch();
  if (awaitingLightChunks_.empty())
    finishJoin();
  else
    joinPositionPending_ = true;
  broadcastPeerJoin();
#ifdef TUFF_CARPET
  carpet::monitor::loggerConnected(username_);
#endif
}
void Session::finishJoin() {
  joinPositionPending_ = false;
  respawning_ = false;
  Writer out;
  sendSetTime();
  if (options_.grantDebugRedstoneKit) {
    constexpr const char *initial[]{
        "smooth_stone",        "sticky_piston",  "slime_block",
        "white_carpet",        "redstone_block", "observer",
        "dead_tube_coral_fan", "honey_block",    "tnt"};
    for (int i = 0; i < 9; ++i)
      setSlot(i, itemStack(initial[i], 64));
  }
  if (options_.spawnPlayerEntity && !playerEntity_)
    attachPlayerEntity();
  sendSetHealth();
  if (playerEntity_) {
    playerEntity_->syncDataFields();
    const auto initData = playerEntity_->entityData().getNonDefaultValues();
    if (!initData.empty())
      sendEntityDataValues(playerEntity_->id, initData);
    lastSelfDataRevision_ = playerEntity_->entityData().revision();
  }
  syncPlayerMobEffects();
  if (world_) {
    sendSyncedPacket(encodeInitializeBorder(world_->worldBorder(), data_));
    for (const Bytes &sbFrame :
         encodeFullScoreboardSync(world_->scoreboard(), data_)) {
      sendSyncedPacket(sbFrame);
    }
  }
  if (playerEntity_) {
    sendSyncedPacket(encodeLivingAttributes(*playerEntity_, data_));
  }
  if (progression_) {
    for (const Bytes &frameBytes : progression_->buildInitialSyncFrames(
             data_, world_ ? world_->rules.showAdvancementMessages : true)) {
      sendSyncedPacket(frameBytes);
    }
  }
  awaitingTeleportFlags_ = 0;
  awaitingTeleportPos_ = playerPos();
  awaitingTeleportTime_ = playTickCount_;
  teleportPending_ = true;
  resetMovePosition();
  out = {};
  out.varInt(pendingTeleportId_);
  positionPacket(out, playerPos(), {}, playerYaw(), playerPitch());
  packet(data_.playClientbound.playerPosition, std::move(out));
  broadcastEntities();
  // TODO: recipes, commands, achievements, player avatars and
  // player physics/pushes. This endpoint is a creative editor of loaded chunks.
}

void Session::finishRespawn() {
  joinPositionPending_ = false;
  respawning_ = false;
  awaitingTeleportPos_ = playerPos();
  awaitingTeleportTime_ = playTickCount_;
  teleportPending_ = true;
  resetMovePosition();
  Writer out;
  out.varInt(pendingTeleportId_);
  positionPacket(out, playerPos(), respawnMotion_, playerYaw(), playerPitch(), awaitingTeleportFlags_);
  respawnMotion_ = {};
  packet(data_.playClientbound.playerPosition, std::move(out));
  sendSetHealth();
  sendExperience();
  sendPlayerInventoryContent();
  syncHeldEquipment();
  if (playerEntity_) {
    playerEntity_->syncDataFields();
    const auto initData = playerEntity_->entityData().getNonDefaultValues();
    if (!initData.empty())
      sendEntityDataValues(playerEntity_->id, initData);
    lastSelfDataRevision_ = playerEntity_->entityData().revision();
  }
  syncPlayerMobEffects();
  broadcastEntities();
}

void Session::switchDimension(World &targetWorld, const DimensionStem &stem,
                              Vec3 spawnPos, float yaw, float pitch,
                              Vec3 deltaMovement, int deltaFlags) {
  switchOrRespawnDimension(targetWorld, stem, spawnPos, yaw, pitch,
                           deltaMovement, 3, deltaFlags);
}

void Session::switchOrRespawnDimension(World &targetWorld,
                                       const DimensionStem &stem, Vec3 spawnPos,
                                       float yaw, float pitch,
                                       Vec3 deltaMovement,
                                       std::uint8_t dataToKeep, int deltaFlags) {
  const int height = targetWorld.maxY() - targetWorld.minY();
  if (height < kDimensionMinHeight || (height & 15) != 0 ||
      (targetWorld.minY() & 15) != 0)
    throw ProtocolError("network dimension height must be section-aligned");
  if (openContainer_)
    closeCurrentContainer(true);
#ifdef TUFF_PLUGIN_LOADER
  if (plugin::guiHooks)
    plugin::guiHooks->detach(*this, false);
#endif
  World *const oldWorld = world_;
  const auto oldDimensionId = currentDimensionId_;
  unregisterAdminBroadcast();
  if (playerEntity_ && !playerEntity_->isRemoved()) {
    playerEntity_->stopRiding();
    playerEntity_->stopSleeping();
    transferringDimension_ = true;
    world_->detachEntityForDimensionTransfer(playerEntity_);
    transferringDimension_ = false;
  }
  resetDimensionViewState();
  world_ = &targetWorld;
  registerAdminBroadcast();
  currentDimensionId_ =
      stem.id.empty() ? targetWorld.dimensionId() : normalizeDimensionId(stem.id);
  currentDimensionTypeId_ = !stem.type.id.empty()
                                ? normalizeDimensionId(stem.type.id)
                                : (!stem.typeId.empty()
                                       ? normalizeDimensionId(stem.typeId)
                                       : normalizeDimensionId(targetWorld.dimension().id));
  lastReportedPos_ = spawnPos;
  playerYaw() = std::fmod(yaw, 360.0f);
  playerPitch() = std::clamp(pitch, -90.0f, 90.0f);
  // /tp sends a zero delta on preserved axes. Other transitions (e.g.
  // portals) send an absolute velocity. The server keeps the resolved value.
  respawnMotion_ = {(deltaFlags & (1 << 5)) ? 0.0 : deltaMovement.x,
                    (deltaFlags & (1 << 6)) ? 0.0 : deltaMovement.y,
                    (deltaFlags & (1 << 7)) ? 0.0 : deltaMovement.z};
  if (playerEntity_) {
    playerEntity_->setYHeadRot(playerYaw());
    playerEntity_->yHeadRotO = playerYaw();
    playerEntity_->setPos(spawnPos);
    playerEntity_->setDeltaMovement(deltaMovement);
    ++playerEntity_->motionRevision;
    playerEntity_->setOldPosAndRot();
    playerEntity_->clearPortalProcess();
    if (&targetWorld != oldWorld)
      playerEntity_->setChangingDimension(true);
    world_->addEntityWithId(playerEntity_, options_.playerId);
    if (progression_ && currentDimensionId_ != oldDimensionId)
      progression_->onDimensionChanged(oldDimensionId, currentDimensionId_,
                                       *playerEntity_, &world_->tagBundle());
  }
  teleportPending_ = true;
  awaitingTeleportFlags_ = deltaFlags;
  awaitingTeleportPos_ = playerPos();
  awaitingTeleportTime_ = playTickCount_;
  if (++pendingTeleportId_ == std::numeric_limits<int>::max())
    pendingTeleportId_ = 0;
  respawning_ = true;
  if (phase_ != Phase::Play)
    return;
  if (world_->customBlockTags() &&
      configuredBlockTagRevision_ != world_->blockTagRevision()) {
    sendBlockTagUpdate();
    configuredBlockTagRevision_ = world_->blockTagRevision();
  }
  Writer out;
  writeCommonPlayerSpawnInfo(
      out, currentDimensionId_, data_.dimensionTypeId(currentDimensionTypeId_),
      options_.hashedSeed, options_.isFlat, targetWorld.seaLevel);
  out.u8(dataToKeep);
  send("respawn", out);
  {
    const bool difficultyLocked = [](const auto &w) {
      if constexpr (requires { w.difficultyLocked; }) {
        return static_cast<bool>(w.difficultyLocked);
      } else {
        (void)w;
        return false;
      }
    }(*world_);
    sendDifficulty(world_->difficulty, difficultyLocked);
  }
  out = {};
  // Matches 26.1 PlayerList.respawn / sendLevelInfo (PlayerList.java:417, 648):
  // send the level's saved world spawn + rotation, not the player's personal respawn pos.
  const std::string &spawnDim = world_->worldSpawnDimension();
  out.string(spawnDim.empty() ? currentDimensionId_ : spawnDim);
  out.position(world_->worldSpawn);
  out.f32(world_->worldSpawnYaw);
  out.f32(world_->worldSpawnPitch);
  send("set_default_spawn_position", std::move(out));
  out = {};
  const std::uint8_t abilityFlags =
      (playerMode() == 1) ? 0x0F : ((playerMode() == 3) ? 0x07 : 0x00);
  out.u8(abilityFlags);
  out.f32(0.05f);
  out.f32(0.1f);
  packet(data_.playClientbound.playerAbilities, std::move(out));
  sendSetHealth();
  sendExperience();
  sendPlayerInventoryContent();
  sendSetTime();
  scalarPacket(data_.playClientbound.setChunkCacheRadius,
               ScalarPayload::varInt(effectiveViewDistance_));
  if (managedResidency_ || managedChunks_) {
    syncManagedResidency();
  } else {
    const int cx0 = chunkCoord(playerPos().x);
    const int cz0 = chunkCoord(playerPos().z);
    for (int dx = -effectiveViewDistance_; dx <= effectiveViewDistance_; ++dx)
      for (int dz = -effectiveViewDistance_; dz <= effectiveViewDistance_; ++dz)
        if (world_->isChunkLoaded(cx0 + dx, cz0 + dz))
          availableChunks_.insert(packChunkPosKey(cx0 + dx, cz0 + dz));
  }
  refreshChunkView();
  if (world_->isRaining()) {
    sendGameEvent(1, 0.0f);
    sendGameEvent(7, world_->getRainLevel(1.0f));
    sendGameEvent(8, world_->getThunderLevel(1.0f));
  }
  out = {};
  out.u8(13);
  out.f32(0);
  packet(data_.playClientbound.gameEvent, std::move(out));
  sendChunkBatch();
  if (awaitingLightChunks_.empty())
    finishRespawn();
  else
    joinPositionPending_ = true;
}
void Session::encodeItemComponents(
    const ItemStack &item, std::vector<std::pair<int, Writer>> &encoded) const {
  if (item.components)
    tuff::net::encodeItemComponents(data_.registry, *item.components,
                                        encoded);
}

void Session::writeExactComponents(Writer &out, const ItemStack &item) const {
  tuff::net::writeExactComponents(out, data_.registry, item);
}

void Session::writeComponentPatch(Writer &out, const ItemStack &item) const {
  if (item.components) {
    tuff::net::writeComponentPatch(out, data_.registry, *item.components);
  } else {
    out.varInt(0);
    out.varInt(0);
  }
}

void Session::stack(Writer &out, const ItemStack &item) const {
  tuff::net::writeItemStack(out, data_.registry, item);
}
void MenuController::syncHeldEquipment() {
  if (playerEntity_)
    playerEntity_->refreshInventoryEquipment();
}

void Session::publishRestoredInventory() {
  if (!playerEntity_ || phase_ != Phase::Play)
    return;
  scalarPacket(data_.playClientbound.setHeldSlot, ScalarPayload::varInt(playerSelectedSlot()));
  sendPlayerInventoryContent();
}

void Session::sendExperience() {
  if (phase_ != Phase::Play || !playerEntity_)
    return;
  Writer out;
  out.f32(playerEntity_->experienceProgress);
  out.varInt(playerEntity_->experienceLevel);
  out.varInt(playerEntity_->totalExperience);
  packet(data_.playClientbound.setExperience, std::move(out));
}

void Session::sendMapItemData(int mapId, const MapItemSavedData &data) {
  if (phase_ != Phase::Play || closed())
    return;
  Writer out;
  out.varInt(mapId);
  out.u8(data.scale);
  out.bool_(data.locked);
  out.bool_(!data.decorations.empty());
  if (!data.decorations.empty()) {
    out.varInt(static_cast<int>(data.decorations.size()));
    for (const auto &dec : data.decorations) {
      out.varInt(dec.type);
      out.u8(static_cast<std::uint8_t>(dec.x));
      out.u8(static_cast<std::uint8_t>(dec.y));
      out.u8(static_cast<std::uint8_t>(dec.rot & 15));
      out.bool_(dec.name.has_value());
      if (dec.name.has_value())
        nbtText(out, *dec.name);
    }
  }
  out.u8(128);
  out.u8(128);
  out.u8(0);
  out.u8(0);
  out.varInt(static_cast<int>(data.colors.size()));
  out.raw(data.colors);
  packet(data_.playClientbound.mapItemData, std::move(out));
}

void Session::sendMobEffectUpdate(int entityId,
                                  const MobEffectInstance &effect, bool blend) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.varInt(entityId);
  out.varInt(mobEffectRegistryId(effect.effect));
  out.varInt(effect.amplifier);
  out.varInt(effect.duration);
  std::uint8_t flags = 0;
  if (effect.ambient)
    flags |= 0x01;
  if (effect.visible)
    flags |= 0x02;
  if (effect.showIcon)
    flags |= 0x04;
  if (blend)
    flags |= 0x08;
  out.u8(flags);
  packet(data_.playClientbound.updateMobEffect, std::move(out));
}

void Session::sendMobEffectRemove(int entityId, MobEffectId id) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.varInt(entityId);
  out.varInt(mobEffectRegistryId(id));
  packet(data_.playClientbound.removeMobEffect, std::move(out));
}

void Session::syncPlayerMobEffects() {
  if (phase_ != Phase::Play || !playerEntity_)
    return;
  for (const auto &[_, inst] : playerEntity_->activeEffects())
    sendMobEffectUpdate(options_.playerId, inst, false);
}

void Session::setSlot(int slot, ItemStack item) {
  if (playerEntity_) {
    const bool previous = syncingPlayerEquipment_;
    syncingPlayerEquipment_ = true;
    playerEntity_->setInventoryItem(slot, std::move(item));
    syncingPlayerEquipment_ = previous;
  } else {
    playerInventory().at(slot) = std::move(item);
  }
  Writer out;
  out.varInt(slot);
  stack(out, playerInventory()[slot]);
  packet(data_.playClientbound.setPlayerInventory, std::move(out));
}
bool Session::canInteract(Pos p) const {
  if (teleportPending_ || !world_ || !world_->isLoaded(p) || !hasChunk(p))
    return false;
  if (!world_->worldBorder().isWithinBounds(p))
    return false;
  return isWithinBlockInteractionRange(p, 1.0);
}

bool Session::isUnderSpawnProtection(Pos pos) const {
  // Matches 26.1 DedicatedServer.isUnderSpawnProtection (DedicatedServer.java:588-605).
  if (!world_ || options_.spawnProtectionRadius <= 0)
    return false;
  if (options_.hasOperators && !options_.hasOperators())
    return false;
  if (options_.isOperatorSession && options_.isOperatorSession(*this))
    return false;
  return withinSpawnProtection(*world_, currentDimensionId_, pos, options_.spawnProtectionRadius);
}

void Session::sendSpawnProtectionMessage(Pos pos) {
  if (phase_ != Phase::Play || closed())
    return;
  nbt::Tag withList = nbt::Tag::makeList(8);
  withList.asList().push_back(nbt::Tag::makeString(
      std::to_string(pos.x) + ", " + std::to_string(pos.y) + ", " +
      std::to_string(pos.z)));
  nbt::Tag msg = nbt::Tag::makeCompound();
  msg.put("translate", nbt::Tag::makeString("build.spawn_protection"));
  msg.put("color", nbt::Tag::makeString("red"));
  msg.put("with", std::move(withList));
  sendSystemComponent(msg, /*overlay=*/true);
}

bool Session::isWithinBlockInteractionRange(Pos pos, double buffer) const {
  const Vec3 eye =
      (playerEntity_ && !playerEntity_->isRemoved())
          ? playerEntity_->eyePosition()
          : (playerPos() + Vec3{0.0, playerShift() ? 1.27 : 1.62, 0.0});
  double blockReach = (playerMode() == 1) ? 5.0 : 4.5;
  if (playerEntity_ && !playerEntity_->isRemoved()) {
    blockReach = playerEntity_->attributeValue(AttributeId::BlockInteractionRange);
  }
  return inBlockRange(eye, pos, blockReach + buffer);
}

void Session::playerInteract(const InboundPacket &in) {
  const auto &[targetId, hand, location, secondary] = in.get<inbound::Interact>();
  if (!playerEntity_ || playerEntity_->isRemoved() ||
      teleportPending_)
    return;
  if (hand < 0 || hand > 1)
    return;
  playerEntity_->setShiftKeyDown(secondary);
  // Keep the target alive through callbacks that can remove it.
  if (auto target = world_->entitySectionManager().findById(targetId)) {
    if (!playerEntity_->isWithinEntityInteractionRange(*target, 3.0))
      return;
    syncHeldEquipment();
    EntityInteractionHooks action;
    action.syncingEquipment = &syncingPlayerEquipment_;
    action.openVehicle = [&](Entity &) { return openVehicleInventory(target); };
    action.openTrade = [&](AbstractVillager &merchant) {
      if (openContainer_ && openContainer_->isVehicleInventoryMenu)
        closeVehicleInventoryContainer(true);
      openMerchantScreen(merchant);
    };
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action useEntity(*world_, playerEntity_.get(), TP_INTERACT_ENTITY);
    if (useEntity) {
      useEntity.flags = hand | (secondary ? 2u : 0u);
      useEntity.text = target->typeName();
      useEntity.value = targetId;
      useEntity.destination = {location.x, location.y, location.z};
      if (!useEntity.allow()) {
        sendPlayerInventoryContent();
        return;
      }
      useEntity.finish(actions().interact(*target, location, hand == 1, action));
      return;
    }
#endif
    actions().interact(*target, location, hand == 1, action);
    return;
  }
}

void Session::resetMovePosition() {
  const Vec3 cur = (playerEntity_ && !playerEntity_->isRemoved())
                       ? playerEntity_->position
                       : playerPos();
  firstGoodPos_ = cur;
  lastGoodPos_ = cur;
}

bool Session::updateAwaitingTeleport() {
  // Matches 26.1 ServerGamePacketListenerImpl.updateAwaitingTeleport (1200-1214).
  if (teleportPending_) {
    if (awaitingTeleportPos_.has_value() &&
        playTickCount_ - awaitingTeleportTime_ > 20) {
      awaitingTeleportTime_ = playTickCount_;
      if (awaitingTeleportFlags_ != 0)
        sendTeleportPosition(awaitingTeleportFlags_);
      else
        teleportPlayer(*awaitingTeleportPos_, playerYaw(), playerPitch());
    }
    return true;
  }
  awaitingTeleportTime_ = playTickCount_;
  return false;
}

bool Session::keepConnectionAlive() {
  // Matches 26.1 ServerCommonPacketListenerImpl.keepConnectionAlive (121-136),
  // running in both Configuration and Play phases.
  const auto now = std::chrono::steady_clock::now();
  const auto intervalMs = std::chrono::milliseconds(
      std::max<std::int64_t>(1, options_.keepAliveIntervalMs));
  const auto timeoutMs = std::chrono::milliseconds(
      std::max<std::int64_t>(1, options_.keepAliveTimeoutMs));
  if (keepAlive_) {
    if (now - keepAliveSentWall_ > timeoutMs ||
        connectionTicks_ - keepAliveSent_ > 600) {
      disconnect("Keepalive timed out");
      return false;
    }
  } else if (now - keepAliveLastWall_ >= intervalMs ||
             connectionTicks_ - keepAliveSent_ >= 200) {
    keepAlive_ = connectionTicks_;
    keepAliveSent_ = connectionTicks_;
    keepAliveSentWall_ = now;
    keepAliveLastWall_ = now;
    scalarPacket(phase_ == Phase::Configuration ? data_.configurationKeepAlive
                                                : data_.playClientbound.keepAlive,
                 ScalarPayload::i64(*keepAlive_));
  }
  return true;
}

void Session::handleKeepAlive(const InboundPacket &in) {
  if (!keepAlive_ || in.get<std::int64_t>() != *keepAlive_)
    throw ProtocolError("bad keepalive");
  const auto now = std::chrono::steady_clock::now();
  const int rttMs = std::max(
      0, static_cast<int>(
             std::chrono::duration_cast<std::chrono::milliseconds>(
                 now - keepAliveSentWall_)
                 .count()));
  latencyMs_ = hasLatencySample_ ? ((latencyMs_ * 3 + rttMs) / 4) : rttMs;
  hasLatencySample_ = true;
  keepAliveLastWall_ = now;
  keepAlive_.reset();
  if (phase_ == Phase::Play) {
    sendPlayerInfoUpdateFor(*this, 0x10);
    if (shouldTrackPeers())
      broadcastPeerPlayerInfoUpdate(0x10);
  }
}

void Session::play(const InboundPacket &in) {
  const auto is = [&](std::string_view name) { return in.name == name; };
#ifdef TUFF_PLUGIN_LOADER
  if (plugin::guiHooks) {
    if (is("container_close") && plugin::guiHooks->close(*this, in.get<int>()))
      return;
    if ((is("set_creative_mode_slot") || is("container_button_click") ||
         is("container_slot_state_changed") || is("place_recipe") ||
         is("bundle_item_selected")) && plugin::guiHooks->correct(*this))
      return;
  }
#endif
  if (is("accept_teleportation")) {
    const int tpId = in.get<int>();
    if (tpId == pendingTeleportId_) {
      if (awaitingTeleportPos_) {
        lastReportedPos_ = *awaitingTeleportPos_;
        if (playerEntity_ && !playerEntity_->isRemoved()) {
          playerEntity_->setPos(*awaitingTeleportPos_);
          playerEntity_->setYHeadRot(playerYaw());
          playerEntity_->setOldPosAndRot();
        }
        firstGoodPos_ = playerPos();
        lastGoodPos_ = playerPos();
        awaitingTeleportPos_.reset();
      }
      teleportPending_ = false;
      if (playerEntity_)
        playerEntity_->hasChangedDimension();
    }
  } else if (is("keep_alive")) {
    handleKeepAlive(in);
  } else if (is("ping_request")) {
    scalarPacket(data_.playClientbound.pongResponse,
                 ScalarPayload::i64(in.get<std::int64_t>()));
  } else if (is("move_player_pos") || is("move_player_pos_rot") ||
             is("move_player_rot") || is("move_player_status_only")) {
    const bool hasPos = is("move_player_pos") || is("move_player_pos_rot");
    const bool hasRot = is("move_player_rot") || is("move_player_pos_rot");
    Vec3 pos = (playerEntity_ && !playerEntity_->isRemoved())
                   ? playerEntity_->position
                   : playerPos();
    float yaw = playerYaw(), pitch = playerPitch();
    const auto &move = in.get<inbound::Move>();
    if (hasPos)
      pos = move.pos;
    if (hasRot) {
      yaw = move.yaw;
      pitch = move.pitch;
    }
    const std::uint8_t moveFlags = move.flags;
    const bool onGroundNow = (moveFlags & 1) != 0;
    const bool horizontalCollisionNow = (moveFlags & 2) != 0;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) ||
        !std::isfinite(pos.z) || !std::isfinite(yaw) || !std::isfinite(pitch))
      throw ProtocolError("invalid movement");

    if (playTickCount_ == 0)
      resetMovePosition();

    const float wrappedYaw = std::remainder(yaw, 360.0f);
    const float clampedPitch = std::clamp(pitch, -90.0f, 90.0f);
    if (updateAwaitingTeleport()) {
      // Matches ServerGamePacketListenerImpl.handleMovePlayer (1067-1069):
      // allow rotation updates while awaiting teleport ack.
      playerYaw() = wrappedYaw;
      playerPitch() = clampedPitch;
      if (playerEntity_ && !playerEntity_->isRemoved()) {
        playerEntity_->setYHeadRot(playerYaw());
      }
      return;
    }

    // Matches clampHorizontal [-3e7, 3e7] / clampVertical [-2e7, 2e7]
    // (ServerGamePacketListenerImpl.java:440-446, 1070-1072).
    if (hasPos) {
      pos.x = std::clamp(pos.x, -3.0e7, 3.0e7);
      pos.y = std::clamp(pos.y, -2.0e7, 2.0e7);
      pos.z = std::clamp(pos.z, -3.0e7, 3.0e7);
    }

    if (!playerEntity_ || playerEntity_->isRemoved()) {
      lastReportedPos_ = pos;
      playerYaw() = wrappedYaw;
      playerPitch() = clampedPitch;
      lastGoodPos_ = playerPos();
      return;
    }

    if (playerEntity_->isPassenger()) {
      lastReportedPos_ = playerEntity_->position;
      playerYaw() = wrappedYaw;
      playerPitch() = clampedPitch;
      playerEntity_->applyClientMovement(*world_, playerPos(), playerYaw(), playerPitch(),
                                         onGroundNow);
      return;
    }

    const Vec3 startPos = playerEntity_->position;
    if (playerEntity_->isSleeping()) {
      if (hasPos && (pos - firstGoodPos_).lengthSqr() > 1.0) {
        teleportPlayer(startPos, wrappedYaw, clampedPitch);
      } else {
        playerYaw() = wrappedYaw;
        playerPitch() = clampedPitch;
        playerEntity_->setYHeadRot(playerYaw());
      }
      return;
    }

    std::optional<Vec3> resolvedMovement;
    if (hasPos) {
      // Matches 26.1 Entity.move + Player.tick + ServerGamePacketListenerImpl.handleMovePlayer
      // (Entity.java:1149-1176, Player.java:232, ServerGamePacketListenerImpl.java:1119-1143):
      // spectators / noPhysics entities bypass world border collision and are not clamped.
      if (!playerEntity_->noPhysics && !playerEntity_->isSpectator() &&
          world_->worldBorder().isWithinBounds(startPos) &&
          !world_->worldBorder().isWithinBounds(pos)) {
        const Vec3 clamped = world_->worldBorder().clampVec3ToBound(pos);
        teleportPlayer(clamped, wrappedYaw, clampedPitch);
        return;
      }
      const bool isFallFlying = playerEntity_->isFallFlying();
      if (world_->runsNormally()) {
        ++receivedMovePackets_;
        int deltaPackets = receivedMovePackets_ - knownMovePackets_;
        if (deltaPackets > 5)
          deltaPackets = 1;
        deltaPackets = std::max(1, deltaPackets);
        const bool shouldCheckMovement =
            !playerEntity_->isChangingDimension() &&
            !playerEntity_->isSpectator() &&
            world_->rules.playerMovementCheck &&
            (!isFallFlying || world_->rules.elytraMovementCheck);
        if (shouldCheckMovement) {
          const float metersPerTick = isFallFlying ? 300.0f : 100.0f;
          const Vec3 firstDelta = pos - firstGoodPos_;
          const double movedDistSq = firstDelta.lengthSqr();
          const double expectedDistSq =
              playerEntity_->deltaMovement.lengthSqr();
          if ((movedDistSq - expectedDistSq) >
              static_cast<double>(metersPerTick) *
                  static_cast<double>(deltaPackets)) {
            teleportPlayer(startPos, playerEntity_->yaw, playerEntity_->pitch);
            return;
          }
        }
      }

      const Vec3 delta = pos - startPos;
      if (!playerEntity_->noPhysics && !playerEntity_->isSpectator()
#ifndef TUFF_CARPET
          && !playerEntity_->creative && !playerEntity_->isChangingDimension()
#endif
      ) {
        const Aabb oldBox = playerEntity_->boundingBox();
        const Vec3 resolved =
            playerEntity_->resolveMoveCollision(*world_, delta);
        resolvedMovement = resolved;
        const double rx = delta.x - resolved.x;
        double ry = delta.y - resolved.y;
        // Match vanilla ServerGamePacketListenerImpl.handleMovePlayer (1124-1126):
        // yDist > -0.5 || yDist < 0.5 intentionally zeroes vertical residual here;
        // destination vertical collisions are caught by isEntityCollidingWithAnythingNew.
        if (ry > -0.5 || ry < 0.5)
          ry = 0.0;
        const double rz = delta.z - resolved.z;
        const double residualSq = rx * rx + ry * ry + rz * rz;
        // Carpet redirects isChangingDimension only in handleMovePlayer,
        // not in shouldCheckPlayerMovement or the new-collision check.
        const bool fail = residualSq > 0.0625
#ifdef TUFF_CARPET
            && !playerEntity_->creative && !playerEntity_->isChangingDimension()
            && !carpet::antiCheatDisabled
#endif
            ;
        const bool oldFree =
            world_->noCollision(playerEntity_.get(), oldBox);
        const Aabb newBox = oldBox.move(delta.x, delta.y, delta.z);
        if ((fail && oldFree) ||
            isEntityCollidingWithAnythingNew(*world_, *playerEntity_, oldBox,
                                             newBox)) {
          teleportPlayer(startPos, wrappedYaw, clampedPitch);
          return;
        }
      }
    }

#ifdef TUFF_PLUGIN_LOADER
    plugin::Action moving(*world_, playerEntity_.get(), TP_MOVE);
    if (moving && hasPos) {
      moving.destination = {pos.x, pos.y, pos.z};
      moving.flags = moveFlags;
      if (!moving.allow()) {
        teleportPlayer(startPos, playerYaw(), playerPitch());
        return;
      }
    }
#endif
    const Vec3 moveDelta = pos - startPos;
    const bool standsOnSomething =
        onGroundNow || playerEntity_->verticalCollisionBelow;
    lastReportedPos_ = pos;
    playerEntity_->applyClientMovement(*world_, pos, wrappedYaw, clampedPitch,
                                       onGroundNow, resolvedMovement);
    playerEntity_->horizontalCollision = horizontalCollisionNow;
    lastGoodPos_ = playerEntity_->position;
    clientIsFloating_ =
        moveDelta.y >= -0.03125 && !standsOnSomething &&
        !playerEntity_->isSpectator() && !options_.allowFlight &&
        !playerEntity_->creative && !playerEntity_->flying &&
        !playerEntity_->hasEffect(MobEffectId::Levitation) &&
        !playerEntity_->hasEffect(MobEffectId::SlowFalling) &&
        !playerEntity_->isFallFlying() && !playerEntity_->isInWater(*world_) &&
        !playerEntity_->isInLava(*world_) &&
        !playerEntity_->onClimbable(*world_) && noBlocksAroundPlayer();
#ifdef TUFF_PLUGIN_LOADER
    if (hasPos) moving.finish(true);
#endif
  } else if (is("set_carried_item")) {
    int slot = in.get<int>();
    if (slot < 0 || slot > 8)
      throw ProtocolError("invalid held slot");
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action held(*world_, playerEntity_.get(), TP_HELD_SLOT);
    held.flags = playerSelectedSlot();
    held.value = slot;
    if (!held.allow()) {
      scalarPacket(data_.playClientbound.setHeldSlot, ScalarPayload::varInt(playerSelectedSlot()));
      return;
    }
#endif

    if (playerEntity_)
      playerEntity_->resetAttackStrengthTicker();
    if (slot != playerSelectedSlot() && activeUse_ && activeUse_->handSlot != 40)
      cancelActiveUse();
    selectPlayerSlot(slot);
#ifdef TUFF_PLUGIN_LOADER
    held.finish(true);
#endif
  } else if (is("set_creative_mode_slot"))
    creativeSlot(in);
  else if (is("player_action"))
    playerAction(in);
  else if (is("use_item_on"))
    useItemOn(in);
  else if (is("pick_item_from_block")) {
    const Pos p = in.get<Pos>();
    const std::string itemName = blockItem(world_->getBlock(p));
    if (canInteract(p) && !itemName.empty())
      tryPickItem(itemStack(itemName));
  } else if (is("pick_item_from_entity")) {
    const auto &[targetId, includeData] = in.get<inbound::PickEntity>();
    (void)includeData;
    if (!playerEntity_ || playerEntity_->isRemoved() || teleportPending_)
      return;
    const double maxDistSq = playerEntity_->creative ? 64.0 : 36.0;
    if (auto ptr = world_->entitySectionManager().findById(targetId)) {
      if ((ptr->position - playerEntity_->position).lengthSqr() > maxDistSq)
        return;
      std::optional<ItemStack> picked;
      if (const auto *veh = dynamic_cast<const VehicleEntity *>(ptr.get())) {
        const std::string itemId = veh->vehicleItemId();
        if (!itemId.empty())
          picked = itemStack(itemId);
      } else if (const auto *ie = dynamic_cast<const ItemEntity *>(ptr.get())) {
        if (!ie->item.empty()) {
          picked = ie->item;
          picked->count = 1;
        }
      } else {
        const std::string_view typeId = ptr->typeName();
        if (typeId == "minecraft:armor_stand" ||
            typeId == "minecraft:item_frame" ||
            typeId == "minecraft:glow_item_frame" ||
            typeId == "minecraft:end_crystal" ||
            typeId == "minecraft:painting" ||
            typeId == "minecraft:arrow" ||
            typeId == "minecraft:spectral_arrow" ||
            typeId == "minecraft:tnt") {
          picked = itemStack(std::string(typeId));
        } else {
          const std::string eggId = std::string(typeId) + "_spawn_egg";
          if (const Item *egg = itemByName(eggId))
            picked = itemStack(*egg, 1);
        }
      }
      if (picked && !picked->empty())
        tryPickItem(*picked);
      return;
    }
  } else if (is("use_item")) {
    useItem(in);
  } else if (is("interact")) {
    playerInteract(in);
  } else if (is("attack")) {
    const int targetId = in.get<int>();
    if (!playerEntity_ || playerEntity_->isRemoved() || teleportPending_)
      return;
    const auto target = entityOrPart(*world_, targetId);
    if (!target || !target->isAlive() || target.get() == playerEntity_.get() ||
        target->isSpectator() ||
        !playerEntity_->isWithinEntityInteractionRange(*target, 3.0))
      return;
    syncHeldEquipment();
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action attack(*world_, playerEntity_.get(), TP_ATTACK);
    if (attack) {
      attack.text = target->typeName();
      attack.value = targetId;
      if (attack.allow()) attack.finish(playerEntity_->attack(*world_, *target));
      return;
    }
#endif
    (void)playerEntity_->attack(*world_, *target);
  } else if (is("chat")) {
    handleChatPacket(in);
  } else if (is("chat_command")) {
    const std::string line = in.get<std::string>();
    runCommand(line);
  } else if (is("chat_command_signed")) {
    handleSignedChatCommandPacket(in);
  } else if (is("chat_ack")) {
    handleChatAckPacket(in);
  } else if (is("command_suggestion")) {
    const auto &[requestId, line] = in.get<inbound::Suggestion>();
    sendSuggestions(requestId, line);
  } else if (is("player_input")) {
    const auto flags = in.get<std::uint8_t>();
    const bool forward = (flags & 1) != 0;
    const bool backward = (flags & 2) != 0;
    const bool left = (flags & 4) != 0;
    const bool right = (flags & 8) != 0;
    const bool jump = (flags & 16) != 0;
    const bool shift = (flags & 32) != 0;
    // Input.sprint is a key, not the sprint state (e.g. double-tap W).
    // START_SPRINTING / STOP_SPRINTING are handled by player_command.
    if (!playerEntity_)
      pendingShift_ = shift;
    if (playerEntity_ && !playerEntity_->isRemoved()) {
      playerEntity_->zza =
          (forward == backward) ? 0.0f : (forward ? 1.0f : -1.0f);
      playerEntity_->xxa = (left == right) ? 0.0f : (left ? 1.0f : -1.0f);
      playerEntity_->jumping = jump;
#ifdef TUFF_PLUGIN_LOADER
    const bool wasShift = playerShift();
#endif
      playerEntity_->setShiftKeyDown(shift);
#ifdef TUFF_PLUGIN_LOADER
      if (wasShift != shift) {
        plugin::Action key(*world_, playerEntity_.get(), TP_SNEAK);
        key.value = shift;
        key.finish(true);
      }
#endif
      if (playerShift() && playerEntity_->isPassenger())
        playerEntity_->stopRiding();
    }
  } else if (is("chunk_batch_received")) {
    // Matches 26.1 PlayerChunkSender.onChunkBatchReceivedByClient (112-120).
    const float desired = in.get<float>();
    if (unacknowledgedBatches_ > 0)
      --unacknowledgedBatches_;
    desiredChunksPerTick_ =
        std::isnan(desired) ? 0.01f : std::clamp(desired, 0.01f, 64.0f);
    if (unacknowledgedBatches_ == 0)
      batchQuota_ = 1.0f;
    maxUnacknowledgedBatches_ = 10;
  } else if (is("container_click")) {
    containerClick(in);
  } else if (is("set_beacon")) {
    handleSetBeaconPacket(in);
  } else if (is("set_command_block")) {
    handleSetCommandBlockPacket(in);
  } else if (is("set_command_minecart")) {
    handleSetCommandMinecartPacket(in);
  } else if (is("teleport_to_entity")) {
    handleTeleportToEntityPacket(in);
  } else if (is("set_structure_block")) {
    handleSetStructureBlockPacket(in);
  } else if (is("set_jigsaw_block")) {
    handleSetJigsawBlockPacket(in);
  } else if (is("jigsaw_generate")) {
    handleJigsawGeneratePacket(in);
  } else if (is("set_test_block")) {
    handleSetTestBlockPacket(in);
  } else if (is("test_instance_block_action")) {
    handleTestInstanceBlockActionPacket(in);
  } else if (is("sign_update")) {
    handleSignUpdatePacket(in);
  } else if (is("container_button_click")) {
    containerButtonClick(in);
  } else if (is("container_slot_state_changed")) {
    containerSlotStateChanged(in);
  } else if (is("container_close")) {
    if (openContainer_ && openContainer_->isVehicleInventoryMenu) {
      handleVehicleInventoryContainerClose(in);
    } else if (openContainer_ &&
               (openContainer_->isEnderChestMenu ||
                openContainer_->isLecternMenu)) {
      handleEnderOrLecternContainerClose(in);
    } else {
      containerClose(in);
    }
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action closedMenu(*world_, playerEntity_.get(), TP_MENU_CLOSE);
    closedMenu.value = in.get<int>();
    closedMenu.finish(true);
#endif
  } else if (is("client_command")) {
    const int action = in.get<int>();
    if (action == 0)
      performRespawn();
    else if (action == 1 && progression_)
      sendSyncedPacket(progression_->buildStatsResponseFrame(data_));
  } else if (is("recipe_book_change_settings")) {
    if (progression_) {
      for (const Bytes &frameBytes :
           progression_->handleRecipeBookChangeSettings(data_, in.get<RecipeBookChangeSettingsPacket>())) {
        sendSyncedPacket(frameBytes);
      }
    }
  } else if (is("recipe_book_seen_recipe")) {
    if (progression_)
      progression_->handleRecipeBookSeenRecipe(in.get<RecipeBookSeenRecipePacket>());
  } else if (is("seen_advancements")) {
    if (progression_)
      progression_->handleSeenAdvancements(in.get<SeenAdvancementsPacket>());
  } else if (is("place_recipe")) {
    handlePlaceRecipe(in);
  } else if (is("change_game_mode")) {
    const int mode = in.get<int>();
    if (options_.commandPermissionLevel >= 2 && mode >= 0 && mode <= 3)
      setGameMode(mode);
  } else if (is("player_command")) {
    const auto &[eid, action, dataVal] = in.get<inbound::Command>();
    (void)eid;
    if (playerEntity_) {
      if (action == 0) {
        if (playerEntity_->isSleeping()) {
          const auto bedOpt = playerEntity_->sleepingPos();
          playerEntity_->stopSleeping(*world_);
          if (bedOpt)
            sendBlockUpdate(*bedOpt);
          lastReportedPos_ = playerEntity_->position;
          wasSleeping_ = false;
          teleportPending_ = true;
          ++pendingTeleportId_;
          Writer tp;
          tp.varInt(pendingTeleportId_);
          positionPacket(tp, playerPos(), {}, playerYaw(), playerPitch());
          packet(data_.playClientbound.playerPosition, std::move(tp));
        }
      } else if (action == 1 || action == 2) {
        if (!playerEntity_->isRemoved()) {
#ifdef TUFF_PLUGIN_LOADER
          const bool previous = playerEntity_->isSprinting();
#endif
          playerEntity_->setSprinting(action == 1);
#ifdef TUFF_PLUGIN_LOADER
          if (previous != playerEntity_->isSprinting()) {
            plugin::Action sprint(*world_, playerEntity_.get(), TP_SPRINT);
            sprint.value = playerEntity_->isSprinting();
            sprint.finish(true);
          }
#endif
        }
      } else if (action == 3) {
        auto veh = playerEntity_->getVehicle();
        if (auto *horse = dynamic_cast<AbstractHorse *>(veh.get());
            horse &&
            horse->getControllingPassenger().get() == playerEntity_.get() &&
            horse->isSaddled() && dataVal >= 0) {
          const int clamped = std::clamp(dataVal, 0, 100);
          const float scale =
              (clamped >= 90)
                  ? 1.0f
                  : (0.4f + 0.4f * static_cast<float>(clamped) / 90.0f);
          horse->setStanding(20);
          if (auto *camel = dynamic_cast<CamelHusk *>(horse)) {
            camel->executeDashJump(scale);
            if (camel->isDashing()) {
              camel->hurtMarked = true;
              ++camel->motionRevision;
              world_->playEntitySound("minecraft:entity.camel_husk.dash",
                                      SoundSource::Neutral, *camel, 1.0f, 1.0f);
            }
          } else {
            if (horse->onGround) {
              const double impulse =
                  horse->attributeValue(AttributeId::JumpStrength) *
                  static_cast<double>(scale);
              const double rad =
                  static_cast<double>(horse->yaw) * (std::numbers::pi / 180.0);
              const Vec3 cur = horse->deltaMovement;
              double hx = cur.x;
              double hz = cur.z;
              if (playerEntity_->zza > 0.0f) {
                hx += -0.4 * std::sin(rad) * static_cast<double>(scale);
                hz += 0.4 * std::cos(rad) * static_cast<double>(scale);
              }
              horse->setDeltaMovement({hx, impulse, hz});
              horse->hurtMarked = true;
              ++horse->motionRevision;
            }
            world_->playEntitySound("minecraft:entity.horse.jump",
                                    SoundSource::Neutral, *horse, 0.4f, 1.0f);
          }
        }
      } else if (action == 4) {
        auto veh = playerEntity_->getVehicle();
        if (auto *horse = dynamic_cast<AbstractHorse *>(veh.get());
            horse &&
            horse->getControllingPassenger().get() == playerEntity_.get()) {
          horse->clearStanding();
        }
      } else if (action == 5) {
        (void)openVehicleInventory(playerEntity_->getVehicle());
      } else if (action == 6) {
        if (playerEntity_->isAlive()) {
          if (!playerEntity_->tryToStartFallFlying(*world_))
            playerEntity_->stopFallFlying(*world_);
        }
      }
    }
  } else if (is("player_abilities")) {
    const std::uint8_t flags = in.get<std::uint8_t>();
    if (playerEntity_) {
      const bool canFly = playerEntity_->creative || playerEntity_->spectator;
#ifdef TUFF_PLUGIN_LOADER
      const bool wasFlying = playerEntity_->flying;
#endif
      playerEntity_->flying = ((flags & 0x02) != 0) && canFly;
#ifdef TUFF_PLUGIN_LOADER
      if (playerEntity_->flying != wasFlying) {
        plugin::Action flying(*world_, playerEntity_.get(), TP_FLIGHT);
        flying.value = playerEntity_->flying;
        flying.finish(true);
      }
#endif
#ifdef TUFF_CARPET
      carpet::syncPhysics(*playerEntity_);
#endif
      if (playerEntity_->flying)
        playerEntity_->resetFallDistance();
    }
  } else if (is("select_trade")) {
    const int tradeIdx = in.get<int>();
    selectTrade(tradeIdx);
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action trade(*world_, playerEntity_.get(), TP_TRADE_SELECT);
    trade.value = tradeIdx;
    trade.finish(true);
#endif
  } else if (is("rename_item")) {
    renameItem(in);
  } else if (is("bundle_item_selected")) {
    const auto &[slotId, selectedItemIndex] = in.get<inbound::Bundle>();
    if ((selectedItemIndex < 0 && selectedItemIndex != -1))
      throw ProtocolError("invalid bundle_item_selected");
    if (slotId < 0 || slotId >= activeMenuSlotCount())
      return;
    const ItemStack targetSlot = activeMenuSlotItem(slotId);
    const auto selected = bundleSelectedItems_.find(slotId);
    const auto *bc = targetSlot.components
                         ? targetSlot.components->get<ComponentId::BundleContents>()
                         : nullptr;
    if (selectedItemIndex < 0 || !isBundleItem(targetSlot) || !bc ||
        static_cast<std::size_t>(selectedItemIndex) >= bc->size() ||
        (selected != bundleSelectedItems_.end() &&
         selected->second == selectedItemIndex)) {
      bundleSelectedItems_.erase(slotId);
    } else {
      bundleSelectedItems_[slotId] = selectedItemIndex;
    }
  } else if (is("edit_book")) {
    const auto &[slot, pages, title] = in.get<inbound::Book>();
    if ((slot >= 0 && slot <= 8) || slot == 40) {
      ItemStack slotStack = playerInventory()[slot];
      if (editBookItem(slotStack, pages, title, username_))
        setSlot(slot, std::move(slotStack));
    }
  } else if (is("move_vehicle")) {
    auto [pos, yaw, pitch, onGroundNow] = in.get<inbound::Vehicle>();
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) ||
        !std::isfinite(pos.z) || !std::isfinite(yaw) ||
        !std::isfinite(pitch) || std::abs(pos.x) > 29999984 ||
        std::abs(pos.z) > 29999984 || std::abs(pos.y) > 20000000) {
      throw ProtocolError("invalid vehicle movement");
    }
    if (teleportPending_ || !playerEntity_ || playerEntity_->isRemoved())
      return;
    Entity &root = playerEntity_->getRootVehicle();
    if (&root == playerEntity_.get() ||
        root.getControllingPassenger().get() != playerEntity_.get()) {
      return;
    }
    const double movedDist = (pos - root.position).lengthSqr();
    const double expectedDist = root.deltaMovement.lengthSqr();
    if (!playerEntity_->creative &&
#ifdef TUFF_CARPET
        !carpet::antiCheatDisabled &&
#endif
        movedDist - expectedDist > 100.0) {
      Writer mv;
      mv.f64(root.position.x);
      mv.f64(root.position.y);
      mv.f64(root.position.z);
      mv.f32(root.yaw);
      mv.f32(root.pitch);
      packet(data_.playClientbound.moveVehicle, std::move(mv));
      return;
    }
    const Vec3 prevRoot = root.position;
    bool borderClamped = false;
    if (!root.noPhysics && !playerEntity_->noPhysics &&
        !playerEntity_->isSpectator() &&
        world_->worldBorder().isWithinBounds(prevRoot) &&
        !world_->worldBorder().isWithinBounds(pos)) {
      pos = world_->worldBorder().clampVec3ToBound(pos);
      borderClamped = true;
    }
    root.oldPosition = prevRoot;
    root.yaw = std::remainder(yaw, 360.0f);
    root.pitch = std::clamp(pitch, -90.0f, 90.0f);
    root.onGround = onGroundNow;
    root.setPos(pos);
    world_->synchronizeEntityAfterMove(root, prevRoot);
    for (const auto &p : root.getPassengers()) {
      if (p && !p->isRemoved())
        root.positionRider(*p);
    }
    lastReportedPos_ = playerEntity_->position;
    root.applyEffectsFromBlocks(*world_, prevRoot, pos);
    if (borderClamped) {
      Writer mv;
      mv.f64(root.position.x);
      mv.f64(root.position.y);
      mv.f64(root.position.z);
      mv.f32(root.yaw);
      mv.f32(root.pitch);
      packet(data_.playClientbound.moveVehicle, std::move(mv));
    }
  } else if (is("paddle_boat")) {
    const auto &[left, right] = in.get<inbound::Paddle>();
    if (playerEntity_ && !playerEntity_->isRemoved()) {
      if (const auto veh = playerEntity_->getVehicle()) {
        if (auto *boat = dynamic_cast<AbstractBoat *>(veh.get());
            boat && boat->getControllingPassenger().get() == playerEntity_.get()) {
          boat->setPaddleState(left, right);
        }
      }
    }
  } else if (is("swing")) {
    const int hand = in.get<int>();
    if (hand < 0 || hand > 1)
      throw ProtocolError("invalid swing");
    if (playerEntity_ && !playerEntity_->isRemoved()) {
#ifdef TUFF_PLUGIN_LOADER
      plugin::Action swing(*world_, playerEntity_.get(), TP_SWING);
      swing.flags = hand;
      swing.finish(true);
#endif
      const std::uint8_t action = (hand == 0) ? 0 : 3;
      if (world_->observers().entityAnimateObserver)
        world_->observers().entityAnimateObserver(playerEntity_->id, action);
    }
  } else if (is("client_information")) {
    handleClientInformation(in);
#if defined(TUFF_CARPET) || defined(TUFF_SERVUX) || defined(TUFF_PLUGIN_LOADER)
  } else if (is("custom_payload")) {
#ifdef TUFF_PLUGIN_LOADER
    const auto &payload = in.get<inbound::Payload>();
    if (payload.channel.size() <= 128 && payload.data.size() <= 32767) {
      plugin::Action message(*world_, playerEntity_.get(), TP_PAYLOAD);
      if (message) {
        message.text = payload.channel;
        if (!payload.data.empty())
          message.data.assign(reinterpret_cast<const char *>(payload.data.data()), payload.data.size());
        message.finish(true);
      }
    }
#endif

#ifdef TUFF_SERVUX
    const auto &servux = in.get<inbound::Payload>();
    Reader servuxBody(servux.data);
    handleServuxPayload(servux.channel, servuxBody);
#endif
#ifdef TUFF_CARPET
    const auto &carpetData = in.get<inbound::Payload>();
    Reader carpetBody(carpetData.data);
    handleCarpetPayload(carpetData.channel, carpetBody);
#endif
#endif
  } else if (is("client_tick_end") || is("player_loaded") ||
             is("custom_payload") || is("chat_session_update") ||
             is("pong")) {
    // These packets do not modify simulated world state.
  } else if (diagnostic)
    diagnostic("TODO: unsupported play packet ignored");
}


} // namespace tuff::net
