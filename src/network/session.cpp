#include "tuff/world/entity/decoration/hanging.hpp"
#include "network/session_internal.hpp"
#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/session_progression.hpp"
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

namespace tuff::net {
namespace {
constexpr int kCursorBundleSelection = -1;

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

} // namespace
ProtocolData::ProtocolData(const std::filesystem::path &directory)
    : registry(directory) {
  std::ifstream ids(directory / "packet_ids.tsv");
  if (!ids)
    throw ProtocolError("missing packet_ids.tsv");
  for (std::string line; std::getline(ids, line);) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto f = fields(line);
    if (f.size() == 4)
      packetIds.emplace(f[0] + "/" + f[1] + "/" + f[2], std::stoi(f[3]));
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
  playClientbound.keepAlive = packet("play", "clientbound", "keep_alive");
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
    : world_(&world), homeWorld_(&world), data_(data),
      options_(std::move(options)), worldThreadId_(std::this_thread::get_id()),
      currentDimensionId_(options_.dimensionId.empty()
                                ? world.dimensionId()
                                : normalizeDimensionId(options_.dimensionId)),
      currentDimensionTypeId_(
          options_.dimensionTypeId.empty()
              ? (world.dimension().id.empty() ? currentDimensionId_
                                              : world.dimension().id)
              : normalizeDimensionId(options_.dimensionTypeId)),
      position_(options_.spawn) {
  options_.viewDistance = std::clamp(options_.viewDistance, 2, maxViewDistance);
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
  firstGoodPos_ = position_;
  lastGoodPos_ = position_;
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
  return playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
}

void Session::detachFromWorld() {
  assertWorldThread("Session::detachFromWorld");
  if (worldDetached_ || detachingFromWorld_)
    return;
  detachingFromWorld_ = true;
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
      *world_, position_, username_.empty() ? std::string("Player") : username_);
  for (std::size_t i = 0; i < 4; ++i) {
    const std::uint32_t word =
        (static_cast<std::uint32_t>(uuid_[i * 4]) << 24) |
        (static_cast<std::uint32_t>(uuid_[i * 4 + 1]) << 16) |
        (static_cast<std::uint32_t>(uuid_[i * 4 + 2]) << 8) |
        static_cast<std::uint32_t>(uuid_[i * 4 + 3]);
    player->uuid[i] = static_cast<std::int32_t>(word);
  }
  player->yaw = yaw_;
  player->pitch = pitch_;
  player->creative = (gameMode_ == 1);
  {
    auto &reachAttr =
        player->attributes().ensure(AttributeId::BlockInteractionRange);
    if (player->creative) {
      reachAttr.addOrUpdateTransientModifier(AttributeModifier{
          "minecraft:creative_mode_block_range", 0.5, AttributeOp::AddValue});
    } else {
      reachAttr.removeModifier("minecraft:creative_mode_block_range");
    }
  }
  player->setSpectator(gameMode_ == 3);
  player->noPhysics = (gameMode_ == 3);
  player->mayBuild = (gameMode_ == 0 || gameMode_ == 1);
  player->flying = (gameMode_ == 1 || gameMode_ == 3);
  player->entityData().set(ServerPlayer::kDataPlayerMainHandId,
                           playerMainHand_);
  player->entityData().set(
      ServerPlayer::kDataPlayerModeCustomisationId,
      static_cast<std::int8_t>(playerModelCustomisation_));
  player->setTextFilteringEnabled(textFilteringEnabled_);
  player->onItemPickup = [this](const ItemStack &item) -> int {
    if (item.empty() || phase_ != Phase::Play)
      return 0;
    const int maxStack = std::max(1, item.maxStackSize());
    int remaining = item.count;
    for (int slot = 0; slot < 36 && remaining > 0; ++slot) {
      if (inventory_[slot].isSameItemSameComponents(item) &&
          inventory_[slot].count < maxStack) {
        const int add =
            std::min(remaining, maxStack - inventory_[slot].count);
        ItemStack updated = inventory_[slot];
        updated.count += add;
        setSlot(slot, std::move(updated));
        remaining -= add;
      }
    }
    for (int slot = 0; slot < 36 && remaining > 0; ++slot) {
      if (inventory_[slot].empty()) {
        const int add = std::min(remaining, maxStack);
        ItemStack updated = item;
        updated.count = add;
        setSlot(slot, std::move(updated));
        remaining -= add;
      }
    }
    return item.count - remaining;
  };
  player->onInventorySlotChanged = [this](int slot, const ItemStack &item) {
    if (syncingPlayerEquipment_ || !playerEntity_ || slot < 0 ||
        slot >= static_cast<int>(inventory_.size()))
      return;
    inventory_[static_cast<std::size_t>(slot)] = item;
    if (phase_ == Phase::Play) {
      Writer out;
      out.varInt(slot);
      stack(out, inventory_[static_cast<std::size_t>(slot)]);
      packet(data_.playClientbound.setPlayerInventory, std::move(out));
    }
  };
  player->onEquipmentChanged = [this](EquipmentSlot, const ItemStack &) {
    if (syncingPlayerEquipment_ || !playerEntity_ || phase_ != Phase::Play)
      return;
    auto syncSlotFromPlayer = [&](int invSlot, EquipmentSlot eqSlot) {
      const ItemStack &cur = playerEntity_->getItemBySlot(eqSlot);
      if (!cur.isSameItemSameComponents(inventory_[invSlot]) ||
          cur.count != inventory_[invSlot].count) {
        inventory_[invSlot] = cur;
        Writer out;
        out.varInt(invSlot);
        stack(out, inventory_[invSlot]);
        packet(data_.playClientbound.setPlayerInventory, std::move(out));
      }
    };
    syncSlotFromPlayer(selectedSlot_, EquipmentSlot::MainHand);
    syncSlotFromPlayer(40, EquipmentSlot::OffHand);
    syncSlotFromPlayer(36, EquipmentSlot::Feet);
    syncSlotFromPlayer(37, EquipmentSlot::Legs);
    syncSlotFromPlayer(38, EquipmentSlot::Chest);
    syncSlotFromPlayer(39, EquipmentSlot::Head);
  };
  player->onExperienceChanged = [this]() { sendExperience(); };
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
  playerEntity_ = player;
  syncHeldEquipment();
  world_->addEntityWithId(std::move(player), options_.playerId);
}

void Session::detachPlayerEntity() {
  assertWorldThread("Session::detachPlayerEntity");
  if (!playerEntity_)
    return;
  auto player = std::move(playerEntity_);
  player->onItemPickup = {};
  player->onInventorySlotChanged = {};
  player->onEquipmentChanged = {};
  player->onExperienceChanged = {};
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
    framePacketInto(dst, packet.packetId, packet.bytes,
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
void Session::receive(std::span<const std::uint8_t> bytes) {
  assertWorldThread("Session::receive");
  if (closed())
    return;
  try {
    if (input_.size() + bytes.size() > 2 * maxFrameSize)
      throw ProtocolError("input backlog exceeded");
    const std::size_t appendOffset = input_.size();
    input_.insert(input_.end(), bytes.begin(), bytes.end());
    if (rxCipher_) {
      rxCipher_->decryptInPlace(
          std::span<std::uint8_t>(input_).subspan(appendOffset));
    }
    std::size_t offset = 0;
    int count = 0;
    while (true) {
      std::optional<Bytes> compressedOwned;
      std::optional<std::span<const std::uint8_t>> body;
      if (rxCompressionActive_) {
        compressedOwned = popCompressedFrameView(input_, offset,
                                                 options_.compressionThreshold);
        if (compressedOwned)
          body = *compressedOwned;
      } else {
        body = popFrameView(input_, offset);
      }
      if (!body)
        break;
      if (++count > 4096)
        throw ProtocolError("too many packets in one read");
      const bool hadRxCipher = rxCipher_.has_value();
      Reader reader(*body);
      handle(reader);
      if (!hadRxCipher && rxCipher_ && offset < input_.size()) {
        rxCipher_->decryptInPlace(
            std::span<std::uint8_t>(input_).subspan(offset));
      }
      if (closed())
        break;
    }
    if (offset == input_.size()) {
      input_.clear();
    } else if (offset > 0) {
      input_.erase(input_.begin(),
                   input_.begin() + static_cast<std::ptrdiff_t>(offset));
    }
  } catch (const std::exception &) {
    // Avoid copying attacker-controlled parser strings into JSON/NBT errors.
    disconnect("Invalid or unsupported protocol packet");
  }
}
void Session::handle(Reader &in) {
  const int id = in.varInt();
  if (phase_ == Phase::Handshake) {
    if (id != 0)
      throw ProtocolError("expected handshake");
    const int version = in.varInt();
    (void)in.string(255);
    (void)in.i16();
    const int next = in.varInt();
    if (!in.empty() || (next != 1 && next != 2 && next != 3))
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
    if (id == 0 && in.empty()) {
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
      Writer out;
      out.string("{\"version\":{\"name\":\"26.1 Tuff\",\"protocol\":775},"
                 "\"players\":{\"max\":" +
                 std::to_string(maxPlayers) +
                 ",\"online\":" + std::to_string(online) +
                 "},\"description\":{\"text\":\"" + jsonEscape(options_.motd) +
                 "\"},\"enforcesSecureChat\":false}");
      send("status_response", out);
    } else if (id == 1) {
      Writer out;
      out.i64(in.i64());
      if (!in.empty())
        throw ProtocolError("bad ping");
      send("pong_response", out);
      phase_ = Phase::Closed;
    } else
      throw ProtocolError("bad status packet");
  } else if (phase_ == Phase::Login) {
    if (id == 0 && loginState_ == LoginState::Hello && username_.empty()) {
      username_ = in.string(16);
      if (username_.empty() ||
          !std::all_of(username_.begin(), username_.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_';
          }))
        throw ProtocolError("invalid username");
      (void)in.raw(16);
      if (!in.empty())
        throw ProtocolError("bad hello");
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
               !username_.empty() && in.empty()) {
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
      return id == data_.packet("configuration", "serverbound", name);
    };
    if (isCfg("select_known_packs")) {
      if (!awaitingKnownPacks_ || in.varInt() != 0 || !in.empty())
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
      if (!finishSent_ || !in.empty())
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
    } else if (!isCfg("cookie_response") && !isCfg("resource_pack") &&
               !isCfg("accept_code_of_conduct") &&
               !isCfg("custom_click_action") &&
               !isCfg("pong") && !isCfg("custom_payload")) {
      throw ProtocolError("unsupported configuration packet");
    }
    // Client information and optional configuration ack/keepalive/payload packets need no world state.
  } else if (phase_ == Phase::Play)
    play(id, in);
}

void Session::handleLoginKey(Reader &in) {
  auto readByteArray =
      [&](std::size_t maxBytes) -> std::span<const std::uint8_t> {
    const int len = in.varInt();
    if (len < 0 || static_cast<std::size_t>(len) > maxBytes)
      throw ProtocolError("invalid byte array length");
    return in.raw(static_cast<std::size_t>(len));
  };
  const auto encryptedSecret = readByteArray(512);
  const auto encryptedChallenge = readByteArray(512);
  if (!in.empty() || !rsaKeyPair_)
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
  rxCipher_.emplace(sharedSecret);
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
                             float pitch) {
  out.f64(pos.x);
  out.f64(pos.y);
  out.f64(pos.z);
  out.f64(motion.x);
  out.f64(motion.y);
  out.f64(motion.z);
  out.f32(yaw);
  out.f32(pitch);
  out.i32(0); // no relative flags
}
void Session::writeCommonPlayerSpawnInfo(Writer &out, const std::string &dimId,
                                         int dimTypeRegistryId,
                                         std::int64_t hashedSeed, bool isFlat,
                                         int seaLevel) const {
  out.varInt(dimTypeRegistryId);
  out.string(dimId);
  out.i64(hashedSeed);
  out.u8(static_cast<std::uint8_t>(gameMode_));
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
      (gameMode_ == 1) ? 0x0F : ((gameMode_ == 3) ? 0x07 : 0x00);
  out.u8(abilityFlags);
  out.f32(0.05f);
  out.f32(0.1f);
  send("player_abilities", out);
  out = {};
  const Pos defaultWorldSpawn{0, 64, 0};
  const Vec3 defaultOptionSpawn = ServerOptions{}.spawn;
  const bool usesDefaultOptionSpawn =
      (options_.spawn - defaultOptionSpawn).lengthSqr() < 1.0e-12;
  const Pos spawnBlock =
      (world_->worldSpawn != defaultWorldSpawn || usesDefaultOptionSpawn)
          ? world_->worldSpawn
          : Pos{static_cast<int>(std::floor(position_.x)),
                static_cast<int>(std::floor(position_.y)),
                static_cast<int>(std::floor(position_.z))};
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
  send("set_default_spawn_position", out);
  out = {};
  out.varInt(effectiveViewDistance_);
  send("set_chunk_cache_radius", out);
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
  sendChunkBatch();
  if (awaitingLightChunks_.empty())
    finishJoin();
  else
    joinPositionPending_ = true;
  broadcastPeerJoin();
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
  awaitingTeleportPos_ = position_;
  awaitingTeleportTime_ = playTickCount_;
  teleportPending_ = true;
  resetMovePosition();
  out = {};
  out.varInt(pendingTeleportId_);
  positionPacket(out, position_, {}, yaw_, pitch_);
  packet(data_.playClientbound.playerPosition, std::move(out));
  broadcastEntities();
  // TODO: recipes, commands, achievements, player avatars and
  // player physics/pushes. This endpoint is a creative editor of loaded chunks.
}

void Session::finishRespawn() {
  joinPositionPending_ = false;
  respawning_ = false;
  awaitingTeleportPos_ = position_;
  awaitingTeleportTime_ = playTickCount_;
  teleportPending_ = true;
  resetMovePosition();
  Writer out;
  out.varInt(pendingTeleportId_);
  positionPacket(out, position_, respawnMotion_, yaw_, pitch_);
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
                              Vec3 deltaMovement) {
  switchOrRespawnDimension(targetWorld, stem, spawnPos, yaw, pitch,
                           deltaMovement, 3);
}

void Session::switchOrRespawnDimension(World &targetWorld,
                                       const DimensionStem &stem, Vec3 spawnPos,
                                       float yaw, float pitch,
                                       Vec3 deltaMovement,
                                       std::uint8_t dataToKeep) {
  const int height = targetWorld.maxY() - targetWorld.minY();
  if (height < kDimensionMinHeight || (height & 15) != 0 ||
      (targetWorld.minY() & 15) != 0)
    throw ProtocolError("network dimension height must be section-aligned");
  if (openContainer_)
    closeCurrentContainer(true);
  World *const oldWorld = world_;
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
  position_ = spawnPos;
  yaw_ = std::fmod(yaw, 360.0f);
  pitch_ = std::clamp(pitch, -90.0f, 90.0f);
  respawnMotion_ = deltaMovement;
  if (playerEntity_) {
    playerEntity_->yaw = yaw_;
    playerEntity_->pitch = pitch_;
    playerEntity_->setYHeadRot(yaw_);
    playerEntity_->yHeadRotO = yaw_;
    playerEntity_->setPos(spawnPos);
    playerEntity_->setDeltaMovement(deltaMovement);
    ++playerEntity_->motionRevision;
    playerEntity_->setOldPosAndRot();
    playerEntity_->clearPortalProcess();
    if (&targetWorld != oldWorld)
      playerEntity_->setChangingDimension(true);
    world_->addEntityWithId(playerEntity_, options_.playerId);
  }
  teleportPending_ = true;
  awaitingTeleportPos_ = position_;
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
  send("set_default_spawn_position", out);
  out = {};
  const std::uint8_t abilityFlags =
      (gameMode_ == 1) ? 0x0F : ((gameMode_ == 3) ? 0x07 : 0x00);
  out.u8(abilityFlags);
  out.f32(0.05f);
  out.f32(0.1f);
  send("player_abilities", out);
  sendSetHealth();
  sendExperience();
  sendPlayerInventoryContent();
  sendSetTime();
  out = {};
  out.varInt(effectiveViewDistance_);
  send("set_chunk_cache_radius", out);
  if (managedResidency_ || managedChunks_) {
    syncManagedResidency();
  } else {
    const int cx0 = chunkCoord(position_.x);
    const int cz0 = chunkCoord(position_.z);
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
void Session::syncHeldEquipment() {
  if (!playerEntity_)
    return;
  syncingPlayerEquipment_ = true;
  playerEntity_->syncInventoryFromSession(inventory_, selectedSlot_);
  syncingPlayerEquipment_ = false;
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
  inventory_.at(slot) = std::move(item);
  if (playerEntity_ && !syncingPlayerEquipment_) {
    syncingPlayerEquipment_ = true;
    playerEntity_->setInventoryItem(slot, inventory_[slot]);
    syncingPlayerEquipment_ = false;
  }
  Writer out;
  out.varInt(slot);
  stack(out, inventory_[slot]);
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
  const std::string &spawnDim = world_->worldSpawnDimension();
  const std::string effectiveSpawnDim =
      spawnDim.empty() ? std::string("minecraft:overworld") : spawnDim;
  if (currentDimensionId_ != effectiveSpawnDim)
    return false;
  if (options_.hasOperators && !options_.hasOperators())
    return false;
  if (options_.isOperatorSession && options_.isOperatorSession(*this))
    return false;
  const Pos spawnPos = world_->worldSpawn;
  const int xd = std::abs(pos.x - spawnPos.x);
  const int zd = std::abs(pos.z - spawnPos.z);
  return std::max(xd, zd) <= options_.spawnProtectionRadius;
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
          : (position_ + Vec3{0.0, sneaking_ ? 1.27 : 1.62, 0.0});
  double blockReach = (gameMode_ == 1) ? 5.0 : 4.5;
  if (playerEntity_ && !playerEntity_->isRemoved()) {
    blockReach = playerEntity_->attributeValue(AttributeId::BlockInteractionRange);
  }
  const double maxRange = blockReach + buffer;
  const double dx =
      std::max({double(pos.x) - eye.x, eye.x - (pos.x + 1.0), 0.0});
  const double dy =
      std::max({double(pos.y) - eye.y, eye.y - (pos.y + 1.0), 0.0});
  const double dz =
      std::max({double(pos.z) - eye.z, eye.z - (pos.z + 1.0), 0.0});
  return dx * dx + dy * dy + dz * dz < maxRange * maxRange;
}

void Session::playerInteract(Reader &in) {
  const int targetId = in.varInt();
  const int hand = in.varInt();
  const Vec3 location = readLpVector(in);
  const bool secondary = in.bool_();
  if (!in.empty() || !playerEntity_ || playerEntity_->isRemoved() ||
      teleportPending_)
    return;
  if (hand < 0 || hand > 1)
    return;
  sneaking_ = secondary;
  playerEntity_->setShiftKeyDown(secondary);
  const int handSlot = hand ? 40 : selectedSlot_;
  for (const auto &ptr : world_->entities) {
    if (ptr && ptr->id == targetId && !ptr->isRemoved()) {
      // Interactions can spawn entities and reallocate the world's vector.
      const std::shared_ptr<Entity> target = ptr;
      if (!playerEntity_->isWithinEntityInteractionRange(*target, 3.0))
        return;
      syncHeldEquipment();
      auto *piglin = dynamic_cast<Piglin *>(target.get());
      bool entityHandled = false;
      auto tryInteractAt = [&](auto &targetRef) -> bool {
        if constexpr (requires {
                        targetRef.interactAt(*world_, *playerEntity_, location,
                                             hand == 1);
                      }) {
          return targetRef.interactAt(*world_, *playerEntity_, location,
                                      hand == 1);
        } else {
          (void)targetRef;
          return false;
        }
      };
      auto interactWithHand = [&](bool offhand) -> bool {
        if (auto *frame = dynamic_cast<ItemFrame *>(target.get()))
          return frame->interact(*world_, *playerEntity_, offhand);
        if (auto *knot = dynamic_cast<LeashFenceKnotEntity *>(target.get()))
          return knot->interact(*world_, *playerEntity_, offhand);
        if (piglin)
          return piglin->interact(*world_, *playerEntity_, offhand);
        return offhand ? false : target->interact(*world_, *playerEntity_);
      };
      if (hand == 0) {
        const ItemStack beforeMainHand =
            playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
        entityHandled = tryInteractAt(*target);
        if (!entityHandled)
          entityHandled = interactWithHand(false);
        const ItemStack &afterMainHand =
            playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
        if (afterMainHand != beforeMainHand)
          setSlot(selectedSlot_, afterMainHand);
      } else {
        const ItemStack beforeOffHand =
            playerEntity_->getItemBySlot(EquipmentSlot::OffHand);
        entityHandled = tryInteractAt(*target);
        if (!entityHandled)
          entityHandled = interactWithHand(true);
        const ItemStack &afterOffHand =
            playerEntity_->getItemBySlot(EquipmentSlot::OffHand);
        if (afterOffHand != beforeOffHand)
          setSlot(40, afterOffHand);
      }
      if (entityHandled) {
        if (auto *merchant = dynamic_cast<AbstractVillager *>(target.get());
            merchant &&
            merchant->getTradingPlayer().get() == playerEntity_.get()) {
          if (openContainer_ && openContainer_->isVehicleInventoryMenu)
            closeVehicleInventoryContainer(true);
          openMerchantScreen(*merchant);
        }
      } else {
        bool livingHandled = false;
        if (auto *living = dynamic_cast<LivingEntity *>(target.get())) {
          ItemStack held = inventory_[handSlot];
          if (!held.empty()) {
            const ItemUseResult res = interactItemOnLivingEntity(
                *world_, held, *playerEntity_, *living,
                playerEntity_->creative, hand == 0);
            if (res.consumesAction()) {
              livingHandled = true;
              if (held != inventory_[handSlot])
                setSlot(handSlot, std::move(held));
            }
          }
        }
        if (!livingHandled && !piglin && hand == 1 && !inventory_[40].empty()) {
          const ItemStack savedMain =
              playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
          const ItemStack offBefore = inventory_[40];
          const bool wasSyncing = std::exchange(syncingPlayerEquipment_, true);
          playerEntity_->setItemSlot(EquipmentSlot::MainHand, offBefore);
          const bool offHandled = target->interact(*world_, *playerEntity_);
          const ItemStack afterSwapMain =
              playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
          playerEntity_->setItemSlot(EquipmentSlot::MainHand, savedMain);
          syncingPlayerEquipment_ = wasSyncing;
          if (afterSwapMain != offBefore)
            setSlot(40, afterSwapMain);
          if (offHandled) {
            if (auto *merchant = dynamic_cast<AbstractVillager *>(target.get());
                merchant &&
                merchant->getTradingPlayer().get() == playerEntity_.get()) {
              if (openContainer_ && openContainer_->isVehicleInventoryMenu)
                closeVehicleInventoryContainer(true);
              openMerchantScreen(*merchant);
            }
          }
        }
      }
      return;
    }
  }
}

void Session::resetMovePosition() {
  const Vec3 cur = (playerEntity_ && !playerEntity_->isRemoved())
                       ? playerEntity_->position
                       : position_;
  firstGoodPos_ = cur;
  lastGoodPos_ = cur;
}

bool Session::updateAwaitingTeleport() {
  // Matches 26.1 ServerGamePacketListenerImpl.updateAwaitingTeleport (1200-1214).
  if (teleportPending_) {
    if (awaitingTeleportPos_.has_value() &&
        playTickCount_ - awaitingTeleportTime_ > 20) {
      awaitingTeleportTime_ = playTickCount_;
      teleportPlayer(*awaitingTeleportPos_, yaw_, pitch_);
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
    Writer out;
    out.i64(*keepAlive_);
    if (phase_ == Phase::Configuration)
      send("keep_alive", std::move(out));
    else
      packet(data_.playClientbound.keepAlive, std::move(out));
  }
  return true;
}

void Session::handleKeepAlive(Reader &in) {
  if (!keepAlive_ || in.i64() != *keepAlive_ || !in.empty())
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

void Session::play(int id, Reader &in) {
  const auto is = [&](std::string_view name) {
    return id == data_.packet("play", "serverbound", name);
  };
  if (is("accept_teleportation")) {
    const int tpId = in.varInt();
    if (!in.empty())
      throw ProtocolError("bad teleport ack");
    if (tpId == pendingTeleportId_) {
      if (awaitingTeleportPos_) {
        position_ = *awaitingTeleportPos_;
        if (playerEntity_ && !playerEntity_->isRemoved()) {
          playerEntity_->setPos(position_);
          playerEntity_->yaw = yaw_;
          playerEntity_->pitch = pitch_;
          playerEntity_->setYHeadRot(yaw_);
          playerEntity_->setOldPosAndRot();
        }
        firstGoodPos_ = position_;
        lastGoodPos_ = position_;
        awaitingTeleportPos_.reset();
      }
      teleportPending_ = false;
      if (playerEntity_)
        playerEntity_->hasChangedDimension();
    }
  } else if (is("keep_alive")) {
    handleKeepAlive(in);
  } else if (is("ping_request")) {
    Writer out;
    out.i64(in.i64());
    send("pong_response", out);
  } else if (is("move_player_pos") || is("move_player_pos_rot") ||
             is("move_player_rot") || is("move_player_status_only")) {
    const bool hasPos = is("move_player_pos") || is("move_player_pos_rot");
    const bool hasRot = is("move_player_rot") || is("move_player_pos_rot");
    Vec3 pos = (playerEntity_ && !playerEntity_->isRemoved())
                   ? playerEntity_->position
                   : position_;
    float yaw = yaw_, pitch = pitch_;
    if (hasPos) {
      pos.x = in.f64();
      pos.y = in.f64();
      pos.z = in.f64();
    }
    if (hasRot) {
      yaw = in.f32();
      pitch = in.f32();
    }
    const std::uint8_t moveFlags = in.u8();
    const bool onGroundNow = (moveFlags & 1) != 0;
    const bool horizontalCollisionNow = (moveFlags & 2) != 0;
    if (!in.empty() || !std::isfinite(pos.x) || !std::isfinite(pos.y) ||
        !std::isfinite(pos.z) || !std::isfinite(yaw) || !std::isfinite(pitch))
      throw ProtocolError("invalid movement");

    if (playTickCount_ == 0)
      resetMovePosition();

    const float wrappedYaw = std::remainder(yaw, 360.0f);
    const float clampedPitch = std::clamp(pitch, -90.0f, 90.0f);
    if (updateAwaitingTeleport()) {
      // Matches ServerGamePacketListenerImpl.handleMovePlayer (1067-1069):
      // allow rotation updates while awaiting teleport ack.
      yaw_ = wrappedYaw;
      pitch_ = clampedPitch;
      if (playerEntity_ && !playerEntity_->isRemoved()) {
        playerEntity_->yaw = yaw_;
        playerEntity_->pitch = pitch_;
        playerEntity_->setYHeadRot(yaw_);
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
      position_ = pos;
      yaw_ = wrappedYaw;
      pitch_ = clampedPitch;
      lastGoodPos_ = position_;
      return;
    }

    if (playerEntity_->isPassenger()) {
      position_ = playerEntity_->position;
      yaw_ = wrappedYaw;
      pitch_ = clampedPitch;
      playerEntity_->applyClientMovement(*world_, position_, yaw_, pitch_,
                                         onGroundNow);
      return;
    }

    const Vec3 startPos = playerEntity_->position;
    if (playerEntity_->isSleeping()) {
      if (hasPos && (pos - firstGoodPos_).lengthSqr() > 1.0) {
        teleportPlayer(startPos, wrappedYaw, clampedPitch);
      } else {
        yaw_ = wrappedYaw;
        pitch_ = clampedPitch;
        playerEntity_->yaw = yaw_;
        playerEntity_->pitch = pitch_;
        playerEntity_->setYHeadRot(yaw_);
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
      if (!playerEntity_->noPhysics && !playerEntity_->creative &&
          !playerEntity_->isSpectator() &&
          !playerEntity_->isChangingDimension()) {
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
        const bool fail = residualSq > 0.0625;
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

    const Vec3 moveDelta = pos - startPos;
    const bool standsOnSomething =
        onGroundNow || playerEntity_->verticalCollisionBelow;
    position_ = pos;
    yaw_ = wrappedYaw;
    pitch_ = clampedPitch;
    playerEntity_->applyClientMovement(*world_, position_, yaw_, pitch_,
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
  } else if (is("set_carried_item")) {
    int slot = in.i16();
    if (slot < 0 || slot > 8 || !in.empty())
      throw ProtocolError("invalid held slot");
    if (playerEntity_)
      playerEntity_->resetAttackStrengthTicker();
    if (slot != selectedSlot_ && activeUse_ && activeUse_->handSlot != 40)
      cancelActiveUse();
    selectedSlot_ = slot;
    syncHeldEquipment();
  } else if (is("set_creative_mode_slot"))
    creativeSlot(in);
  else if (is("player_action"))
    playerAction(in);
  else if (is("use_item_on"))
    useItemOn(in);
  else if (is("pick_item_from_block")) {
    Pos p = in.position();
    (void)in.bool_();
    if (!in.empty())
      throw ProtocolError("invalid pick");
    const std::string itemName = blockItem(world_->getBlock(p));
    if (canInteract(p) && !itemName.empty())
      tryPickItem(itemStack(itemName));
  } else if (is("pick_item_from_entity")) {
    const int targetId = in.varInt();
    const bool includeData = in.bool_();
    (void)includeData;
    if (!in.empty())
      throw ProtocolError("invalid pick entity");
    if (!playerEntity_ || playerEntity_->isRemoved() || teleportPending_)
      return;
    const double maxDistSq = playerEntity_->creative ? 64.0 : 36.0;
    for (const auto &ptr : world_->entities) {
      if (!ptr || ptr->id != targetId || ptr->isRemoved())
        continue;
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
    const int targetId = in.varInt();
    if (!in.empty())
      throw ProtocolError("bad attack");
    if (!playerEntity_ || playerEntity_->isRemoved() || teleportPending_)
      return;
    for (const auto &ptr : world_->entities) {
      if (ptr && ptr->id == targetId && ptr->isAlive() &&
          ptr.get() != playerEntity_.get()) {
        if (!playerEntity_->isWithinEntityInteractionRange(*ptr, 3.0))
          return;
        if (ptr->isSpectator())
          return;
        syncHeldEquipment();
        (void)playerEntity_->attack(*world_, *ptr);
        return;
      }
    }
  } else if (is("chat")) {
    handleChatPacket(in);
  } else if (is("chat_command")) {
    const std::string line = in.string();
    if (!in.empty())
      throw ProtocolError("invalid chat command");
    runCommand(line);
  } else if (is("chat_command_signed")) {
    handleSignedChatCommandPacket(in);
  } else if (is("chat_ack")) {
    handleChatAckPacket(in);
  } else if (is("command_suggestion")) {
    const int requestId = in.varInt();
    const std::string line = in.string(32500);
    if (!in.empty())
      throw ProtocolError("invalid command suggestion request");
    sendSuggestions(requestId, line);
  } else if (is("player_input")) {
    const auto flags = in.u8();
    if (!in.empty())
      throw ProtocolError("bad player input");
    const bool forward = (flags & 1) != 0;
    const bool backward = (flags & 2) != 0;
    const bool left = (flags & 4) != 0;
    const bool right = (flags & 8) != 0;
    const bool jump = (flags & 16) != 0;
    const bool shift = (flags & 32) != 0;
    const bool sprint = (flags & 64) != 0;
    sneaking_ = shift;
    if (playerEntity_ && !playerEntity_->isRemoved()) {
      playerEntity_->zza =
          (forward == backward) ? 0.0f : (forward ? 1.0f : -1.0f);
      playerEntity_->xxa = (left == right) ? 0.0f : (left ? 1.0f : -1.0f);
      playerEntity_->jumping = jump;
      playerEntity_->setSprinting(sprint);
      playerEntity_->setShiftKeyDown(sneaking_);
      if (sneaking_ && playerEntity_->isPassenger())
        playerEntity_->stopRiding();
    }
  } else if (is("chunk_batch_received")) {
    // Matches 26.1 PlayerChunkSender.onChunkBatchReceivedByClient (112-120).
    const float desired = in.f32();
    if (!in.empty())
      throw ProtocolError("invalid chunk batch acknowledgement");
    if (unacknowledgedBatches_ > 0)
      --unacknowledgedBatches_;
    desiredChunksPerTick_ =
        std::isnan(desired) ? 0.01f : std::clamp(desired, 0.01f, 64.0f);
    if (unacknowledgedBatches_ == 0)
      batchQuota_ = 1.0f;
    maxUnacknowledgedBatches_ = 10;
  } else if (is("container_click")) {
    if (openContainer_ && openContainer_->isVehicleInventoryMenu) {
      handleVehicleInventoryContainerClick(in);
    } else if (openContainer_ &&
               (openContainer_->isEnderChestMenu ||
                openContainer_->isLecternMenu)) {
      handleEnderOrLecternContainerClick(in);
    } else {
      containerClick(in);
    }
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
  } else if (is("client_command")) {
    const int action = in.varInt();
    if (!in.empty())
      throw ProtocolError("invalid client command");
    if (action == 0)
      performRespawn();
    else if (action == 1 && progression_)
      sendSyncedPacket(progression_->buildStatsResponseFrame(data_));
  } else if (is("recipe_book_change_settings")) {
    if (progression_) {
      for (const Bytes &frameBytes :
           progression_->handleRecipeBookChangeSettings(data_, in)) {
        sendSyncedPacket(frameBytes);
      }
    }
  } else if (is("recipe_book_seen_recipe")) {
    if (progression_)
      progression_->handleRecipeBookSeenRecipe(in);
  } else if (is("seen_advancements")) {
    if (progression_)
      progression_->handleSeenAdvancements(in);
  } else if (is("place_recipe")) {
    handlePlaceRecipe(in);
  } else if (is("change_game_mode")) {
    const int mode = in.varInt();
    if (!in.empty())
      throw ProtocolError("invalid game mode change");
    if (options_.commandPermissionLevel >= 2 && mode >= 0 && mode <= 3)
      setGameMode(mode);
  } else if (is("player_command")) {
    const int eid = in.varInt();
    const int action = in.varInt();
    const int dataVal = in.varInt();
    (void)eid;
    if (!in.empty())
      throw ProtocolError("invalid player command");
    if (playerEntity_) {
      if (action == 0) {
        if (playerEntity_->isSleeping()) {
          const auto bedOpt = playerEntity_->sleepingPos();
          playerEntity_->stopSleeping(*world_);
          if (bedOpt)
            sendBlockUpdate(*bedOpt);
          position_ = playerEntity_->position;
          yaw_ = playerEntity_->yaw;
          pitch_ = playerEntity_->pitch;
          wasSleeping_ = false;
          teleportPending_ = true;
          ++pendingTeleportId_;
          Writer tp;
          tp.varInt(pendingTeleportId_);
          positionPacket(tp, position_, {}, yaw_, pitch_);
          packet(data_.playClientbound.playerPosition, std::move(tp));
        }
      } else if (action == 1) {
        if (!playerEntity_->isRemoved())
          playerEntity_->setSprinting(true);
      } else if (action == 2) {
        if (!playerEntity_->isRemoved())
          playerEntity_->setSprinting(false);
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
        (void)openVehicleInventory();
      } else if (action == 6) {
        if (playerEntity_->isAlive()) {
          if (!playerEntity_->tryToStartFallFlying(*world_))
            playerEntity_->stopFallFlying(*world_);
        }
      }
    }
  } else if (is("player_abilities")) {
    const std::uint8_t flags = in.u8();
    if (!in.empty())
      throw ProtocolError("invalid player abilities");
    if (playerEntity_) {
      const bool canFly = playerEntity_->creative || playerEntity_->spectator;
      playerEntity_->flying = ((flags & 0x02) != 0) && canFly;
      if (playerEntity_->flying)
        playerEntity_->resetFallDistance();
    }
  } else if (is("select_trade")) {
    const int tradeIdx = in.varInt();
    if (!in.empty())
      throw ProtocolError("invalid select_trade");
    selectTrade(tradeIdx);
  } else if (is("rename_item")) {
    renameItem(in);
  } else if (is("bundle_item_selected")) {
    const int slotId = in.varInt();
    const int selectedItemIndex = in.varInt();
    if (!in.empty() || (selectedItemIndex < 0 && selectedItemIndex != -1))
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
    const int slot = in.varInt();
    const int pageCount = in.varInt();
    if (pageCount < 0 || pageCount > static_cast<int>(kBookEditMaxPages))
      throw ProtocolError("invalid edit_book page count");
    std::vector<std::string> pages;
    pages.reserve(static_cast<std::size_t>(pageCount));
    const auto readBookText = [&](std::size_t maxCodeUnits) {
      std::string value = in.string(maxCodeUnits);
      if (!bookEditTextFits(value, maxCodeUnits))
        throw ProtocolError("edit_book text too long");
      return value;
    };
    for (int i = 0; i < pageCount; ++i)
      pages.push_back(readBookText(kBookEditMaxPageLength));
    std::optional<std::string> title;
    if (in.bool_())
      title = readBookText(kBookEditMaxTitleLength);
    if (!in.empty())
      throw ProtocolError("invalid edit_book");
    if ((slot >= 0 && slot <= 8) || slot == 40) {
      ItemStack slotStack = inventory_[slot];
      if (editBookItem(slotStack, pages, title, username_))
        setSlot(slot, std::move(slotStack));
    }
  } else if (is("move_vehicle")) {
    Vec3 pos{in.f64(), in.f64(), in.f64()};
    const float yaw = in.f32();
    const float pitch = in.f32();
    const bool onGroundNow = in.bool_();
    if (!in.empty())
      throw ProtocolError("invalid move_vehicle");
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
    if (!playerEntity_->creative && movedDist - expectedDist > 100.0) {
      Writer mv;
      mv.f64(root.position.x);
      mv.f64(root.position.y);
      mv.f64(root.position.z);
      mv.f32(root.yaw);
      mv.f32(root.pitch);
      send("move_vehicle", std::move(mv));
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
    position_ = playerEntity_->position;
    root.applyEffectsFromBlocks(*world_, prevRoot, pos);
    if (borderClamped) {
      Writer mv;
      mv.f64(root.position.x);
      mv.f64(root.position.y);
      mv.f64(root.position.z);
      mv.f32(root.yaw);
      mv.f32(root.pitch);
      send("move_vehicle", std::move(mv));
    }
  } else if (is("paddle_boat")) {
    const bool left = in.bool_();
    const bool right = in.bool_();
    if (!in.empty())
      throw ProtocolError("invalid paddle_boat");
    if (playerEntity_ && !playerEntity_->isRemoved()) {
      if (const auto veh = playerEntity_->getVehicle()) {
        if (auto *boat = dynamic_cast<AbstractBoat *>(veh.get());
            boat && boat->getControllingPassenger().get() == playerEntity_.get()) {
          boat->setPaddleState(left, right);
        }
      }
    }
  } else if (is("swing")) {
    const int hand = in.varInt();
    if (hand < 0 || hand > 1 || !in.empty())
      throw ProtocolError("invalid swing");
    if (playerEntity_ && !playerEntity_->isRemoved()) {
      const std::uint8_t action = (hand == 0) ? 0 : 3;
      if (world_->observers().entityAnimateObserver)
        world_->observers().entityAnimateObserver(playerEntity_->id, action);
    }
  } else if (is("client_information")) {
    handleClientInformation(in);
  } else if (is("client_tick_end") || is("player_loaded") ||
             is("custom_payload") || is("chat_session_update") ||
             is("pong")) {
    // These packets do not modify simulated world state.
  } else if (diagnostic)
    diagnostic("TODO: unsupported play packet ignored");
}

void Session::sendTickTime(double milliseconds, std::int64_t tick, std::size_t samples) {
  if (phase_ != Phase::Play || !std::isfinite(milliseconds) || milliseconds < 0)
    return;
  try {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << "Tick " << tick << ": " << std::fixed << std::setprecision(3)
         << milliseconds << " ms (1s avg, " << samples << " ticks)";
    Writer out;
    // ComponentSerialization accepts a network NBT StringTag for literal text.
    nbtText(out, text.str());
    out.bool_(false); // Ordinary chat, as requested by the user.
    packet(data_.playClientbound.systemChat, std::move(out));
  } catch (const ProtocolError &) {
    disconnect("Tick timing packet failed");
  }
}
void Session::attachCommands(const command::Dispatcher *dispatcher,
                             const command::Context *context) {
  commands_ = dispatcher;
  commandContext_ = context;
}
void Session::sendCommandMessage(const command::Message &message) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  nbtTranslate(out, message.key, message.args);
  out.bool_(false); // ClientboundSystemChatPacket(component, overlay=false).
  packet(data_.playClientbound.systemChat, std::move(out));
}
void Session::sendSystemChat(std::string_view text) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  nbtText(out, std::string(text));
  out.bool_(false);
  packet(data_.playClientbound.systemChat, std::move(out));
}
void Session::sendDisguisedChat(std::string_view senderName,
                                std::string_view message) {
  if (phase_ != Phase::Play || closed())
    return;
  if (data_.playClientbound.disguisedChat < 0 || data_.chatTypeChatId < 0) {
    sendSystemChat("<" + std::string(senderName) + "> " +
                   std::string(message));
    return;
  }
  Writer out;
  nbtText(out, std::string(message));
  out.varInt(data_.chatTypeChatId + 1); // Holder<ChatType> inline registry id
  nbtText(out, std::string(senderName));
  out.bool_(false); // no targetName
  packet(data_.playClientbound.disguisedChat, std::move(out));
}
void Session::setCommandPermissionLevel(int level) {
  options_.commandPermissionLevel = std::clamp(level, 0, 4);
  if (phase_ == Phase::Play && !closed()) {
    sendEntityEvent(options_.playerId,
                    permissionLevelEntityEvent(options_.commandPermissionLevel),
                    EntityEventScope::SelfOnly);
    sendCommands();
  }
}
void Session::sendPlayerInfoUpdateFor(const Session &target,
                                      std::uint8_t actions) {
  if (phase_ != Phase::Play || closed() || actions == 0)
    return;
  Writer info;
  info.u8(actions);
  info.varInt(1);
  session_internal::uuid(info, target.uuid());
  if ((actions & 0x01) != 0) {
    info.string(target.username());
    const auto &props = target.loginProperties();
    info.varInt(static_cast<int>(props.size()));
    for (const auto &prop : props) {
      info.string(prop.name);
      info.string(prop.value);
      info.bool_(prop.signature.has_value());
      if (prop.signature)
        info.string(*prop.signature);
    }
    knownTabUuids_.insert(target.uuid());
    if (const auto pe = target.playerEntity())
      knownPlayerInfo_[pe->id] = target.uuid();
  }
  if ((actions & 0x04) != 0)
    info.varInt(target.gameMode());
  if ((actions & 0x08) != 0)
    info.bool_(target.allowsListing_);
  if ((actions & 0x10) != 0)
    info.varInt(target.latencyMs());
  packet(data_.playClientbound.playerInfoUpdate, std::move(info));
}
void Session::sendPlayerInfoRemoveFor(const Uuid &targetUuid) {
  if (phase_ != Phase::Play || closed())
    return;
  knownTabUuids_.erase(targetUuid);
  for (auto it = knownPlayerInfo_.begin(); it != knownPlayerInfo_.end();) {
    if (it->second == targetUuid)
      it = knownPlayerInfo_.erase(it);
    else
      ++it;
  }
  Writer infoRemove;
  infoRemove.varInt(1);
  session_internal::uuid(infoRemove, targetUuid);
  packet(data_.playClientbound.playerInfoRemove, std::move(infoRemove));
}
bool Session::shouldTrackPeers() const noexcept {
  return options_.trackPeers.value_or(options_.spawnPlayerEntity);
}
std::vector<Session *> Session::collectPeerSessions() const {
  if (options_.peerSessions) {
    std::vector<Session *> out = options_.peerSessions();
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](Session *s) {
                               return !s || s->closed() || s->worldDetached_;
                             }),
              out.end());
    return out;
  }
  if (!homeWorld_)
    return {};
  std::lock_guard<std::mutex> lock(peerRegistryMutex());
  const auto it = peerRegistryMap().find(homeWorld_);
  if (it == peerRegistryMap().end())
    return {};
  std::vector<Session *> out;
  out.reserve(it->second.size());
  for (Session *s : it->second) {
    if (s && !s->closed() && !s->worldDetached_)
      out.push_back(s);
  }
  return out;
}
Session *Session::findPeerByEntityId(int entityId) const {
  for (Session *s : collectPeerSessions()) {
    if (s && s->playerEntity_ && s->playerEntity_->id == entityId)
      return s;
  }
  return nullptr;
}
void Session::registerPeerSession() {
  if (peerRegistered_ || !shouldTrackPeers() || !homeWorld_)
    return;
  std::lock_guard<std::mutex> lock(peerRegistryMutex());
  auto &vec = peerRegistryMap()[homeWorld_];
  if (std::find(vec.begin(), vec.end(), this) == vec.end())
    vec.push_back(this);
  peerRegistered_ = true;
}
void Session::unregisterPeerSession() {
  if (!peerRegistered_)
    return;
  peerRegistered_ = false;
  if (!homeWorld_)
    return;
  std::lock_guard<std::mutex> lock(peerRegistryMutex());
  auto &reg = peerRegistryMap();
  const auto it = reg.find(homeWorld_);
  if (it == reg.end())
    return;
  auto &vec = it->second;
  vec.erase(std::remove(vec.begin(), vec.end(), this), vec.end());
  if (vec.empty())
    reg.erase(it);
}
void Session::broadcastPeerJoin() {
  if (!shouldTrackPeers() || joinedPeerNotified_)
    return;
  joinedPeerNotified_ = true;
  const std::vector<Session *> peers = collectPeerSessions();
  for (Session *peer : peers) {
    if (!peer || peer == this || peer->phase() != Phase::Play || peer->closed())
      continue;
    peer->sendPlayerInfoUpdateFor(*this, 0x1D);
    sendPlayerInfoUpdateFor(*peer, 0x1D);
  }
  nbt::Tag with = nbt::Tag::makeList(10);
  nbt::Tag nameTag = nbt::Tag::makeCompound();
  nameTag.put("text", nbt::Tag::makeString(username_));
  with.asList().push_back(std::move(nameTag));
  nbt::Tag joinMsg = nbt::Tag::makeCompound();
  joinMsg.put("translate", nbt::Tag::makeString("multiplayer.player.joined"));
  joinMsg.put("color", nbt::Tag::makeString("yellow"));
  joinMsg.put("with", std::move(with));
  if (options_.systemChatBroadcast) {
    options_.systemChatBroadcast(joinMsg, false);
  } else {
    sendSystemComponent(joinMsg, false);
    for (Session *peer : peers) {
      if (peer && peer != this && peer->phase() == Phase::Play &&
          !peer->closed()) {
        peer->sendSystemComponent(joinMsg, false);
      }
    }
  }
  if (options_.onSessionJoin)
    options_.onSessionJoin(*this);
}
void Session::broadcastPeerLeave() {
  if (!joinedPeerNotified_)
    return;
  joinedPeerNotified_ = false;
  if (!shouldTrackPeers())
    return;
  const std::vector<Session *> peers = collectPeerSessions();
  for (Session *peer : peers) {
    if (peer && peer != this && peer->phase() == Phase::Play &&
        !peer->closed()) {
      peer->sendPlayerInfoRemoveFor(uuid_);
    }
  }
  nbt::Tag with = nbt::Tag::makeList(10);
  nbt::Tag nameTag = nbt::Tag::makeCompound();
  nameTag.put("text", nbt::Tag::makeString(username_));
  with.asList().push_back(std::move(nameTag));
  nbt::Tag leaveMsg = nbt::Tag::makeCompound();
  leaveMsg.put("translate", nbt::Tag::makeString("multiplayer.player.left"));
  leaveMsg.put("color", nbt::Tag::makeString("yellow"));
  leaveMsg.put("with", std::move(with));
  if (options_.systemChatBroadcast) {
    options_.systemChatBroadcast(leaveMsg, false);
  } else {
    for (Session *peer : peers) {
      if (peer && peer != this && peer->phase() == Phase::Play &&
          !peer->closed()) {
        peer->sendSystemComponent(leaveMsg, false);
      }
    }
  }
}
void Session::broadcastPeerPlayerInfoUpdate(std::uint8_t actions) {
  if (!shouldTrackPeers() || actions == 0)
    return;
  for (Session *peer : collectPeerSessions()) {
    if (peer && peer != this && peer->phase() == Phase::Play && !peer->closed())
      peer->sendPlayerInfoUpdateFor(*this, actions);
  }
}
void Session::handleClientInformation(Reader &in) {
  const std::string language = in.string(16);
  const int rawViewDist = static_cast<int>(static_cast<std::int8_t>(in.u8()));
  const int chatVis = in.varInt();
  const bool chatColors = in.bool_();
  const std::uint8_t modelCustom = in.u8();
  const int mainHand = in.varInt();
  const bool textFilteringEnabled = in.bool_();
  const bool allowsListing = in.bool_();
  const int particleStatus = in.varInt();
  if (chatVis < 0 || chatVis > 2 || mainHand < 0 || mainHand > 1 ||
      particleStatus < 0 || particleStatus > 2 || !in.empty()) {
    throw ProtocolError("invalid client_information");
  }
  clientLanguage_ = language;
  clientViewDistance_ = std::clamp(rawViewDist, 1, 32);
  chatVisibility_ = chatVis;
  chatColors_ = chatColors;
  playerModelCustomisation_ = modelCustom;
  playerMainHand_ = mainHand;
  textFilteringEnabled_ = textFilteringEnabled;
  const bool listingChanged = (allowsListing_ != allowsListing);
  allowsListing_ = allowsListing;
  particleStatus_ = particleStatus;
  const int oldEffective = effectiveViewDistance_;
  effectiveViewDistance_ =
      std::clamp(clientViewDistance_, 1, std::max(1, options_.viewDistance));
  if (playerEntity_) {
    playerEntity_->entityData().set(ServerPlayer::kDataPlayerMainHandId,
                                    playerMainHand_);
    playerEntity_->entityData().set(
        ServerPlayer::kDataPlayerModeCustomisationId,
        static_cast<std::int8_t>(playerModelCustomisation_));
    playerEntity_->setTextFilteringEnabled(textFilteringEnabled_);
  }
  if (phase_ == Phase::Play && !closed()) {
    if (effectiveViewDistance_ != oldEffective) {
      Writer rad;
      rad.varInt(effectiveViewDistance_);
      send("set_chunk_cache_radius", std::move(rad));
      refreshChunkView(true);
    }
    if (listingChanged) {
      sendPlayerInfoUpdateFor(*this, 0x08);
      if (shouldTrackPeers())
        broadcastPeerPlayerInfoUpdate(0x08);
    }
  }
}
void Session::handleChatPacket(Reader &in) {
  const std::string message = in.string(256);
  (void)in.i64(); // timeStamp
  (void)in.i64(); // salt
  if (in.bool_())
    (void)in.raw(256); // MessageSignature
  const int offset = in.varInt();
  (void)in.raw(3); // acknowledged FixedBitSet(20)
  (void)in.u8();   // checksum
  if (offset < 0 || !in.empty())
    throw ProtocolError("invalid chat");
  for (unsigned char c : message) {
    if (c < 0x20 || c == 0x7F) {
      disconnect("Illegal characters in chat");
      return;
    }
  }
  if (options_.chatBroadcast) {
    options_.chatBroadcast(username_, message);
    return;
  }
  if (shouldTrackPeers()) {
    bool sentSelf = false;
    for (Session *peer : collectPeerSessions()) {
      if (!peer || peer->phase() != Phase::Play || peer->closed())
        continue;
      if (peer == this)
        sentSelf = true;
      if (peer->chatVisibility_ != 2)
        peer->sendDisguisedChat(username_, message);
    }
    if (!sentSelf && chatVisibility_ != 2)
      sendDisguisedChat(username_, message);
  } else if (chatVisibility_ != 2) {
    sendDisguisedChat(username_, message);
  }
}
void Session::handleSignedChatCommandPacket(Reader &in) {
  const std::string command = in.string(32767);
  (void)in.i64(); // timeStamp
  (void)in.i64(); // salt
  const int argSigCount = in.varInt();
  if (argSigCount < 0 || argSigCount > 8)
    throw ProtocolError("invalid chat_command_signed argument signatures");
  for (int i = 0; i < argSigCount; ++i) {
    (void)in.string(16);
    (void)in.raw(256);
  }
  const int offset = in.varInt();
  (void)in.raw(3); // acknowledged FixedBitSet(20)
  (void)in.u8();   // checksum
  if (offset < 0 || !in.empty())
    throw ProtocolError("invalid chat_command_signed");
  runCommand(command);
}
void Session::handleChatAckPacket(Reader &in) {
  const int offset = in.varInt();
  if (offset < 0 || !in.empty())
    throw ProtocolError("invalid chat_ack");
}
void Session::sendSystemComponent(const nbt::Tag &component, bool overlay) {
  if (phase_ != Phase::Play)
    return;
  auto writeComponent = [&](Writer &out) {
    if (component.isString()) {
      nbtText(out, component.asString());
    } else if (component.isCompound()) {
      out.raw(nbt::writeNetwork(component));
    } else {
      nbtText(out, "");
    }
  };
  Writer out;
  writeComponent(out);
  out.bool_(overlay);
  packet(data_.playClientbound.systemChat, std::move(out));
}
void Session::sendTitle(const TitleBroadcast &title) {
  if (phase_ != Phase::Play)
    return;
  auto writeComponent = [&](Writer &out) {
    if (title.component.isString()) {
      nbtText(out, title.component.asString());
    } else if (title.component.isCompound()) {
      out.raw(nbt::writeNetwork(title.component));
    } else {
      nbtText(out, "");
    }
  };
  switch (title.action) {
  case TitleAction::Clear:
  case TitleAction::Reset: {
    Writer out;
    out.bool_(title.action == TitleAction::Reset);
    send("clear_titles", std::move(out));
    break;
  }
  case TitleAction::Title: {
    Writer out;
    writeComponent(out);
    send("set_title_text", std::move(out));
    break;
  }
  case TitleAction::Subtitle: {
    Writer out;
    writeComponent(out);
    send("set_subtitle_text", std::move(out));
    break;
  }
  case TitleAction::ActionBar: {
    Writer out;
    writeComponent(out);
    send("set_action_bar_text", std::move(out));
    break;
  }
  case TitleAction::Times: {
    Writer out;
    out.i32(title.fadeIn);
    out.i32(title.stay);
    out.i32(title.fadeOut);
    send("set_titles_animation", std::move(out));
    break;
  }
  }
}
void Session::teleportPlayer(Vec3 pos, float yaw, float pitch) {
  clientIsFloating_ = false;
  aboveGroundTickCount_ = 0;
  position_ = pos;
  yaw_ = yaw;
  pitch_ = pitch;
  if (playerEntity_) {
    playerEntity_->yaw = yaw;
    playerEntity_->pitch = pitch;
    playerEntity_->setYHeadRot(yaw);
    playerEntity_->yHeadRotO = yaw;
    playerEntity_->setPos(pos);
    playerEntity_->setOldPosAndRot();
  }
  if (phase_ != Phase::Play)
    return;
  awaitingTeleportTime_ = playTickCount_;
  awaitingTeleportPos_ = position_;
  teleportPending_ = true;
  if (++pendingTeleportId_ == std::numeric_limits<int>::max())
    pendingTeleportId_ = 0;
  Writer tp;
  tp.varInt(pendingTeleportId_);
  positionPacket(tp, position_, {}, yaw_, pitch_);
  packet(data_.playClientbound.playerPosition, std::move(tp));
}
void Session::registerAdminBroadcast() {
  if (!world_)
    return;
  world_->registerAdminBroadcastListener(
      this, [this](const World::AdminCommandBroadcast &broadcast,
                   const void *sourceOwner) {
        if (sourceOwner == this || phase_ != Phase::Play ||
            options_.commandPermissionLevel < 2 || !world_ ||
            !world_->rules.sendCommandFeedback) {
          return;
        }
        nbt::Tag senderTag = nbt::Tag::makeCompound();
        senderTag.put("text", nbt::Tag::makeString(broadcast.senderName));
        nbt::Tag msgTag = nbt::Tag::makeCompound();
        msgTag.put("translate", nbt::Tag::makeString(broadcast.key));
        if (!broadcast.args.empty()) {
          nbt::Tag argList = nbt::Tag::makeList(8);
          for (const std::string &arg : broadcast.args)
            argList.asList().push_back(nbt::Tag::makeString(arg));
          msgTag.put("with", std::move(argList));
        }
        nbt::Tag withList = nbt::Tag::makeList(10);
        withList.asList().push_back(std::move(senderTag));
        withList.asList().push_back(std::move(msgTag));
        nbt::Tag adminTag = nbt::Tag::makeCompound();
        adminTag.put("translate", nbt::Tag::makeString("chat.type.admin"));
        adminTag.put("color", nbt::Tag::makeString("gray"));
        adminTag.put("italic", nbt::Tag::makeByte(1));
        adminTag.put("with", std::move(withList));
        sendSystemComponent(adminTag, false);
      });
}

void Session::unregisterAdminBroadcast() {
  if (world_)
    world_->unregisterAdminBroadcastListener(this);
}

std::vector<ItemStack> Session::unreturnedMenuItems() const {
  std::vector<ItemStack> out;
  if (!carriedItem_.empty())
    out.push_back(carriedItem_);
  for (const ItemStack &craftSlot : craftingGrid_) {
    if (!craftSlot.empty())
      out.push_back(craftSlot);
  }
  for (const ItemStack &extra : unreturnedOverflowItems_) {
    if (!extra.empty())
      out.push_back(extra);
  }
  return out;
}

void Session::restoreUnreturnedMenuItems(const std::vector<ItemStack> &items) {
  if (items.empty())
    return;
  bool anyChanged = false;
  for (ItemStack st : items) {
    if (st.empty())
      continue;
    ItemStack rem = returnItemToInventory(std::move(st));
    anyChanged = true;
    if (!rem.empty())
      unreturnedOverflowItems_.push_back(std::move(rem));
  }
  if (anyChanged) {
    syncHeldEquipment();
    if (phase_ == Phase::Play && !closed() && !detachingFromWorld_)
      sendPlayerInventoryContent();
  }
}

void Session::closeCurrentContainer(bool notifyClient) {
  if (openContainer_) {
    if (openContainer_->isVehicleInventoryMenu)
      closeVehicleInventoryContainer(notifyClient);
    else
      closeAnyOpenContainer(notifyClient);
  }
  // Always drain player inventory (cid == 0) cursor + 2x2 crafting grid items
  // even when no external container is open (aligns with vanilla
  // InventoryMenu.removed -> AbstractContainerMenu.removed).
  // Never silently clear a slot whose remainder could neither fit in inventory
  // nor be dropped into a loaded chunk.
  const bool keepInv = world_ && world_->rules.keepInventory;
  const bool dropInsteadOfReturn =
      playerEntity_ && !playerEntity_->isAlive() && !keepInv;
  auto returnOrDrop = [&](ItemStack &s) {
    if (s.empty())
      return;
    if (dropInsteadOfReturn) {
      if (EnchantmentHelper::shouldVanishOnDeath(s)) {
        s = {};
      } else if (world_ &&
                 world_->isChunkLoaded(chunkCoord(position_.x),
                                       chunkCoord(position_.z)) &&
                 playerEntity_->drop(*world_, s, true, false) != nullptr) {
        s = {};
      }
      // If the chunk is unloaded and drop could not occur, preserve `s` so it
      // is never silently discarded.
    } else {
      s = returnItemToInventory(std::move(s));
    }
  };
  bool drainedPlayerMenu = false;
  if (!carriedItem_.empty()) {
    returnOrDrop(carriedItem_);
    drainedPlayerMenu = true;
  }
  for (ItemStack &craftSlot : craftingGrid_) {
    if (!craftSlot.empty()) {
      returnOrDrop(craftSlot);
      drainedPlayerMenu = true;
    }
  }
  craftingOutput_ = {};
  invQuickCraftMode_ = -1;
  invQuickCraftEvent_ = 0;
  invQuickCraftSlots_.clear();
  bundleSelectedItems_.clear();
  if (drainedPlayerMenu) {
    syncHeldEquipment();
    if (notifyClient && phase_ == Phase::Play && !closed() &&
        !detachingFromWorld_) {
      sendPlayerInventoryContent();
    }
  }
}

Entity *Session::findOpenVehicle() const {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu || !world_ ||
      !playerEntity_ || playerEntity_->isRemoved()) {
    return nullptr;
  }
  const int eid = openContainer_->vehicleEntityId;
  for (const auto &e : world_->entities) {
    if (!e || e->id != eid || e->isRemoved() || !e->isAlive())
      continue;
    const double maxReach = playerEntity_->creative ? 9.0 : 7.0;
    const Aabb &box = e->boundingBox();
    const Vec3 eye = playerEntity_->eyePosition();
    const double dx = std::max({box.minX - eye.x, eye.x - box.maxX, 0.0});
    const double dy = std::max({box.minY - eye.y, eye.y - box.maxY, 0.0});
    const double dz = std::max({box.minZ - eye.z, eye.z - box.maxZ, 0.0});
    if (dx * dx + dy * dy + dz * dz >= maxReach * maxReach)
      return nullptr;
    if (openContainer_->isMountMenu) {
      const auto *horse = dynamic_cast<const AbstractHorse *>(e.get());
      if (!horse)
        return nullptr;
      const auto *chested = dynamic_cast<const AbstractChestedHorse *>(horse);
      if (2 + mountChestSlotCount(chested) != openContainer_->slotCount)
        return nullptr;
    } else if (!dynamic_cast<const ContainerEntity *>(e.get())) {
      return nullptr;
    }
    return e.get();
  }
  return nullptr;
}

bool Session::openVehicleInventory() {
  if (phase_ != Phase::Play || !world_ || !playerEntity_ ||
      playerEntity_->isRemoved()) {
    return false;
  }
  std::shared_ptr<Entity> veh = playerEntity_->getVehicle();
  if (!veh || veh->isRemoved() || !veh->isAlive())
    return false;

  if (auto *horse = dynamic_cast<AbstractHorse *>(veh.get())) {
    if (!horse->isTamed() && dynamic_cast<CamelHusk *>(horse) == nullptr)
      return false;
    closeCurrentContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;
    const auto *chested = dynamic_cast<const AbstractChestedHorse *>(horse);
    const int chestSlots = mountChestSlotCount(chested);

    OpenContainer opened;
    opened.containerId = cid;
    opened.menuTypeId = -1;
    opened.slotCount = 2 + chestSlots;
    opened.stateId = 1;
    opened.isVehicleInventoryMenu = true;
    opened.isMountMenu = true;
    opened.vehicleEntityId = horse->id;
    opened.mountInventoryColumns = chestSlots / 3;
    openContainer_ = std::move(opened);

    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(openContainer_->mountInventoryColumns);
    openOut.i32(horse->id);
    send("mount_screen_open", std::move(openOut));
    sendVehicleInventoryContent();
    return true;
  }

  if (auto *ce = dynamic_cast<ContainerEntity *>(veh.get());
      ce && (dynamic_cast<ChestBoat *>(veh.get()) ||
             dynamic_cast<MinecartChest *>(veh.get()))) {
    closeCurrentContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;

    OpenContainer opened;
    opened.containerId = cid;
    opened.menuTypeId = 2; // MenuType.GENERIC_9x3
    opened.slotCount = ce->containerSize();
    opened.stateId = 1;
    opened.isVehicleInventoryMenu = true;
    opened.isMountMenu = false;
    opened.vehicleEntityId = veh->id;
    openContainer_ = std::move(opened);

    std::string title = "Chest Boat";
    if (dynamic_cast<const ChestRaft *>(veh.get()))
      title = "Chest Raft";
    else if (dynamic_cast<const MinecartChest *>(veh.get()))
      title = "Minecart with Chest";
    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(2);
    nbtText(openOut, title);
    send("open_screen", std::move(openOut));
    sendVehicleInventoryContent();
    return true;
  }
  return false;
}

void Session::sendVehicleInventoryContent() {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu ||
      phase_ != Phase::Play) {
    return;
  }
  Entity *veh = findOpenVehicle();
  if (!veh) {
    closeVehicleInventoryContainer(true);
    return;
  }
  const int ext = openContainer_->slotCount;
  Writer out;
  out.varInt(openContainer_->containerId);
  out.varInt(openContainer_->stateId);
  out.varInt(ext + 36);
  if (openContainer_->isMountMenu) {
    const auto *horse = static_cast<const AbstractHorse *>(veh);
    const auto *chested = dynamic_cast<const AbstractChestedHorse *>(horse);
    stack(out, horse->getItemBySlot(EquipmentSlot::Saddle));
    stack(out, horse->getItemBySlot(EquipmentSlot::Body));
    for (int i = 2; i < ext; ++i) {
      const int idx = i - 2;
      if (chested && idx < static_cast<int>(chested->chestInventory().size()))
        stack(out, chested->chestInventory()[static_cast<std::size_t>(idx)]);
      else
        stack(out, ItemStack{});
    }
  } else {
    const auto *ce = dynamic_cast<const ContainerEntity *>(veh);
    for (int i = 0; i < ext; ++i)
      stack(out, ce ? ce->getContainerItem(i) : ItemStack{});
  }
  for (int i = 9; i <= 35; ++i)
    stack(out, inventory_[i]);
  for (int i = 0; i <= 8; ++i)
    stack(out, inventory_[i]);
  stack(out, carriedItem_);
  send("container_set_content", std::move(out));
}

void Session::syncVehicleInventoryContainer() {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu ||
      phase_ != Phase::Play) {
    return;
  }
  if (!findOpenVehicle())
    closeVehicleInventoryContainer(true);
}

void Session::closeVehicleInventoryContainer(bool notifyClient) {
  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu)
    return;
  const int cid = openContainer_->containerId;
  openContainer_.reset();
  bundleSelectedItems_.clear();
  if (!carriedItem_.empty()) {
    if (playerEntity_ && !playerEntity_->isAlive() && world_ &&
        !world_->rules.keepInventory) {
      if (EnchantmentHelper::shouldVanishOnDeath(carriedItem_)) {
        carriedItem_ = {};
      } else if (world_->isChunkLoaded(chunkCoord(position_.x),
                                       chunkCoord(position_.z)) &&
                 playerEntity_->drop(*world_, carriedItem_, true, false) !=
                     nullptr) {
        carriedItem_ = {};
      }
    } else {
      carriedItem_ = returnItemToInventory(std::move(carriedItem_));
    }
  }
  if (notifyClient && phase_ == Phase::Play && !closed() &&
      !detachingFromWorld_) {
    Writer out;
    out.varInt(cid);
    send("container_close", std::move(out));
  }
  if (detachingFromWorld_ || closed()) {
    syncHeldEquipment();
  } else {
    for (int i = 0; i <= 35; ++i)
      setSlot(i, inventory_[i]);
  }
}

void Session::handleVehicleInventoryContainerClose(Reader &in) {
  const int cid = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid container close");
  if (openContainer_ && openContainer_->isVehicleInventoryMenu &&
      cid == openContainer_->containerId) {
    closeVehicleInventoryContainer(false);
  }
}

void Session::handleVehicleInventoryContainerClick(Reader &in) {
  const int cid = in.varInt();
  const int clientStateId = in.varInt();
  const int slotNum = in.i16();
  const int buttonNum = static_cast<int>(static_cast<std::int8_t>(in.u8()));
  const int input = in.varInt();
  const int changedCount = in.varInt();
  if (changedCount < 0 || changedCount > 128)
    throw ProtocolError("invalid container_click slot count");
  std::vector<std::pair<int, HashedStack>> changedSlots;
  changedSlots.reserve(static_cast<std::size_t>(changedCount));
  for (int i = 0; i < changedCount; ++i) {
    const int changedSlot = in.i16();
    changedSlots.emplace_back(changedSlot, readHashedStack(in));
  }
  const HashedStack clientCarried = readHashedStack(in);
  if (!in.empty())
    throw ProtocolError("trailing container_click data");

  if (!openContainer_ || !openContainer_->isVehicleInventoryMenu ||
      cid != openContainer_->containerId) {
    return;
  }
  Entity *veh = findOpenVehicle();
  if (!veh || !world_) {
    closeVehicleInventoryContainer(true);
    return;
  }

  const bool isMount = openContainer_->isMountMenu;
  auto *horse = isMount ? static_cast<AbstractHorse *>(veh) : nullptr;
  auto *chested =
      isMount ? dynamic_cast<AbstractChestedHorse *>(horse) : nullptr;
  auto *ce = isMount ? nullptr : dynamic_cast<ContainerEntity *>(veh);
  const int ext = openContainer_->slotCount;
  const int totalSlots = ext + 36;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);

  auto toPlayerIdx = [ext](int menuSlot) -> int {
    const int rel = menuSlot - ext;
    if (rel >= 0 && rel < 27)
      return rel + 9;
    if (rel >= 27 && rel < 36)
      return rel - 27;
    return -1;
  };
  auto hasSlot = [&](int menuSlot) -> bool {
    if (menuSlot < 0 || menuSlot >= totalSlots)
      return false;
    if (isMount && menuSlot >= 2 && menuSlot < ext) {
      const auto chestIdx = static_cast<std::size_t>(menuSlot - 2);
      return chested && chested->hasChest() &&
             chestIdx < chested->chestInventory().size();
    }
    return true;
  };
  auto getSlot = [&](int menuSlot) -> ItemStack {
    if (!hasSlot(menuSlot))
      return {};
    if (menuSlot < ext) {
      if (isMount) {
        if (menuSlot == 0)
          return horse->getItemBySlot(EquipmentSlot::Saddle);
        if (menuSlot == 1)
          return horse->getItemBySlot(EquipmentSlot::Body);
        return chested->chestInventory()[static_cast<std::size_t>(menuSlot - 2)];
      }
      return ce ? ce->getContainerItem(menuSlot) : ItemStack{};
    }
    const int pIdx = toPlayerIdx(menuSlot);
    return pIdx >= 0 ? inventory_[static_cast<std::size_t>(pIdx)] : ItemStack{};
  };
  auto canPlace = [&](int menuSlot, const ItemStack &st) -> bool {
    if (!hasSlot(menuSlot))
      return false;
    if (st.empty())
      return true;
    if (isMount) {
      if (menuSlot == 0)
        return itemEquipmentSlot(st) == EquipSlotKind::Saddle &&
               itemCanEquipOn(st, *horse, *world_);
      if (menuSlot == 1)
        return itemEquipmentSlot(st) == EquipSlotKind::Body &&
               (horse->typeName() == "minecraft:llama" ||
                horse->typeName() == "minecraft:trader_llama" ||
                world_->hasEntityTypeTag(horse->typeName(), "minecraft:can_wear_horse_armor")
                    .value_or(false)) &&
               itemCanEquipOn(st, *horse, *world_);
    }
    return true;
  };
  auto slotMaxStack = [&](int menuSlot, const ItemStack &st) -> int {
    if (isMount && (menuSlot == 0 || menuSlot == 1))
      return 1;
    return st.empty() ? 64 : std::max(1, st.maxStackSize());
  };
  auto setSlotVal = [&](int menuSlot, ItemStack val) {
    if (!hasSlot(menuSlot))
      return;
    if (menuSlot < ext) {
      if (isMount) {
        if (menuSlot == 0) {
          horse->setItemSlot(EquipmentSlot::Saddle, std::move(val));
        } else if (menuSlot == 1) {
          horse->setItemSlot(EquipmentSlot::Body, std::move(val));
        } else {
          chested->chestInventory()[static_cast<std::size_t>(menuSlot - 2)] =
              std::move(val);
        }
      } else if (ce) {
        ce->setContainerItem(menuSlot, std::move(val));
        ce->setContainerChanged(*world_);
      }
      return;
    }
    const int pIdx = toPlayerIdx(menuSlot);
    if (pIdx >= 0) {
      inventory_[static_cast<std::size_t>(pIdx)] = val;
      if (playerEntity_ && !syncingPlayerEquipment_) {
        syncingPlayerEquipment_ = true;
        playerEntity_->setInventoryItem(pIdx, val);
        syncingPlayerEquipment_ = false;
      }
    }
  };
  auto canMerge = [](const ItemStack &a, const ItemStack &b) {
    return !a.empty() && !b.empty() && a.isSameItemSameComponents(b) &&
           a.count < a.maxStackSize();
  };
  auto insertRange = [&](ItemStack &moving, int startSlot, int endExcl,
                         bool reverse) {
    if (moving.empty())
      return;
    const int first = reverse ? (endExcl - 1) : startSlot;
    const int stop = reverse ? (startSlot - 1) : endExcl;
    const int step = reverse ? -1 : 1;
    if (moving.maxStackSize() > 1) {
      for (int s = first; s != stop && !moving.empty(); s += step) {
        ItemStack cur = getSlot(s);
        if (canPlace(s, moving) && !cur.empty() &&
            cur.isSameItemSameComponents(moving)) {
          const int limit = slotMaxStack(s, moving);
          if (cur.count < limit) {
            const int add = std::min(moving.count, limit - cur.count);
            cur.count += add;
            setSlotVal(s, std::move(cur));
            moving.count -= add;
          }
        }
      }
    }
    for (int s = first; s != stop && !moving.empty(); s += step) {
      if (canPlace(s, moving) && getSlot(s).empty()) {
        const int put = std::min(moving.count, slotMaxStack(s, moving));
        ItemStack placed = moving;
        placed.count = put;
        setSlotVal(s, std::move(placed));
        moving.count -= put;
      }
    }
    if (moving.count <= 0)
      moving = {};
  };

  if (input != 5) {
    openContainer_->quickCraftMode = -1;
    openContainer_->quickCraftSlots.clear();
  }

  switch (input) {
  case 0: { // PICKUP
    if (slotNum == -999) {
      if (!carriedItem_.empty() &&
          world_->isChunkLoaded(chunkCoord(position_.x),
                                chunkCoord(position_.z))) {
        if (buttonNum == 0) {
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0},
                              std::move(carriedItem_));
          carriedItem_ = {};
        } else if (buttonNum == 1) {
          ItemStack drop = carriedItem_;
          drop.count = 1;
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        }
      }
      break;
    }
    if (!hasSlot(slotNum))
      break;
    ItemStack slotStack = getSlot(slotNum);
    const bool cursorBundle = isBundleItem(carriedItem_) &&
        itemHasComponent(carriedItem_, "minecraft:bundle_contents");
    const bool slotBundle = isBundleItem(slotStack) &&
        itemHasComponent(slotStack, "minecraft:bundle_contents");
    const auto selected = bundleSelectedItems_.find(slotNum);
    const int index = selected == bundleSelectedItems_.end() ? -1 : selected->second;
    const bool mayModify = !isMount || slotNum >= 2 || creativeMode ||
                           !EnchantmentHelper::hasBindingCurse(slotStack);
    if (buttonNum == 1 && cursorBundle && slotStack.empty()) {
      const auto cursorSelection = bundleSelectedItems_.find(kCursorBundleSelection);
      const int cursorIndex = cursorSelection == bundleSelectedItems_.end()
                                  ? -1 : cursorSelection->second;
      ItemStack extracted = bundleRemoveOne(carriedItem_, cursorIndex);
      bundleSelectedItems_.erase(kCursorBundleSelection);
      if (!extracted.empty() && canPlace(slotNum, extracted)) {
        ItemStack placed = extracted;
        placed.count = std::min(extracted.count, slotMaxStack(slotNum, extracted));
        extracted.count -= placed.count;
        setSlotVal(slotNum, std::move(placed));
      }
      if (!extracted.empty())
        bundleTryInsert(carriedItem_, extracted);
      break;
    }
    if (buttonNum == 0 && cursorBundle && !slotStack.empty()) {
      if (mayModify) {
        if (bundleTryInsert(carriedItem_, slotStack) > 0) {
          setSlotVal(slotNum, std::move(slotStack));
          bundleSelectedItems_.erase(kCursorBundleSelection);
        }
      }
      bundleSelectedItems_.erase(slotNum);
      break;
    }
    if (buttonNum == 0 && slotBundle && !carriedItem_.empty()) {
      if (mayModify && bundleTryInsert(slotStack, carriedItem_) > 0)
        setSlotVal(slotNum, std::move(slotStack));
      bundleSelectedItems_.erase(slotNum);
      break;
    }
    if (buttonNum == 1 && slotBundle && carriedItem_.empty()) {
      if (mayModify) {
        carriedItem_ = bundleRemoveOne(slotStack, index);
        if (!carriedItem_.empty())
          setSlotVal(slotNum, std::move(slotStack));
      }
      bundleSelectedItems_.erase(slotNum);
      break;
    }
    if (slotBundle)
      bundleSelectedItems_.erase(slotNum);
    if (buttonNum == 0) {
      if (carriedItem_.empty()) {
        if (!slotStack.empty()) {
          carriedItem_ = slotStack;
          setSlotVal(slotNum, {});
        }
      } else if (slotStack.empty()) {
        if (canPlace(slotNum, carriedItem_)) {
          const int maxS = slotMaxStack(slotNum, carriedItem_);
          const int put = std::min(carriedItem_.count, maxS);
          ItemStack placed = carriedItem_;
          placed.count = put;
          carriedItem_.count -= put;
          if (carriedItem_.count <= 0)
            carriedItem_ = {};
          if (cursorBundle && carriedItem_.empty() &&
              bundleSelectedItems_.contains(kCursorBundleSelection)) {
            const int carriedIndex = bundleSelectedItems_.at(kCursorBundleSelection);
            bundleSelectedItems_.erase(kCursorBundleSelection);
            bundleSelectedItems_[slotNum] = carriedIndex;
          }
          setSlotVal(slotNum, std::move(placed));
        }
      } else if (canPlace(slotNum, carriedItem_) &&
                 canMerge(slotStack, carriedItem_) &&
                 slotStack.count < slotMaxStack(slotNum, carriedItem_)) {
        const int maxS = slotMaxStack(slotNum, carriedItem_);
        const int add = std::min(carriedItem_.count, maxS - slotStack.count);
        slotStack.count += add;
        carriedItem_.count -= add;
        if (carriedItem_.count <= 0)
          carriedItem_ = {};
        setSlotVal(slotNum, slotStack);
      } else if (canPlace(slotNum, carriedItem_) &&
                 carriedItem_.count <= slotMaxStack(slotNum, carriedItem_)) {
        setSlotVal(slotNum, carriedItem_);
        carriedItem_ = slotStack;
      }
    } else if (buttonNum == 1) {
      if (carriedItem_.empty() && !slotStack.empty()) {
        const int take = (slotStack.count + 1) / 2;
        ItemStack split = slotStack;
        split.count = take;
        carriedItem_ = std::move(split);
        slotStack.count -= take;
        setSlotVal(slotNum, slotStack.count > 0 ? slotStack : ItemStack{});
      } else if (!carriedItem_.empty() && canPlace(slotNum, carriedItem_)) {
        if (slotStack.empty()) {
          ItemStack single = carriedItem_;
          single.count = 1;
          setSlotVal(slotNum, std::move(single));
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        } else if (canMerge(slotStack, carriedItem_) &&
                   slotStack.count < slotMaxStack(slotNum, carriedItem_)) {
          slotStack.count += 1;
          setSlotVal(slotNum, slotStack);
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        } else if (carriedItem_.count <= slotMaxStack(slotNum, carriedItem_)) {
          setSlotVal(slotNum, carriedItem_);
          carriedItem_ = slotStack;
          bundleSelectedItems_.erase(kCursorBundleSelection);
        }
      }
    }
    break;
  }
  case 1: { // QUICK_MOVE
    if (!hasSlot(slotNum))
      break;
    ItemStack moving = getSlot(slotNum);
    if (moving.empty())
      break;
    if (slotNum < ext) {
      insertRange(moving, ext, totalSlots, true);
    } else if (isMount) {
      if (canPlace(1, moving) && getSlot(1).empty()) {
        insertRange(moving, 1, 2, false);
      } else if (canPlace(0, moving) && getSlot(0).empty()) {
        insertRange(moving, 0, 1, false);
      } else if (ext > 2) {
        insertRange(moving, 2, ext, false);
      }
    } else {
      insertRange(moving, 0, ext, false);
    }
    setSlotVal(slotNum, std::move(moving));
    break;
  }
  case 2: { // SWAP
    if (!hasSlot(slotNum))
      break;
    const int invIdx = (buttonNum >= 0 && buttonNum <= 8)
                           ? buttonNum
                           : (buttonNum == 40 ? 40 : -1);
    if (invIdx < 0)
      break;
    const int hotbarMenuSlot = (invIdx <= 8) ? (ext + 27 + invIdx) : -1;
    if (hotbarMenuSlot != slotNum) {
      ItemStack a = getSlot(slotNum);
      ItemStack b = inventory_[static_cast<std::size_t>(invIdx)];
      if (canPlace(slotNum, b) &&
          b.count <= slotMaxStack(slotNum, b)) {
        setSlot(invIdx, std::move(a));
        setSlotVal(slotNum, std::move(b));
      }
    }
    break;
  }
  case 3: { // CLONE
    if (!creativeMode || !hasSlot(slotNum) || !carriedItem_.empty()) {
      break;
    }
    ItemStack s = getSlot(slotNum);
    if (!s.empty()) {
      const auto selected = bundleSelectedItems_.find(slotNum);
      if (isBundleItem(s) && selected != bundleSelectedItems_.end())
        bundleSelectedItems_[kCursorBundleSelection] = selected->second;
      s.count = s.maxStackSize();
      carriedItem_ = std::move(s);
    }
    break;
  }
  case 4: { // THROW
    if (!hasSlot(slotNum) || !carriedItem_.empty())
      break;
    ItemStack s = getSlot(slotNum);
    if (!s.empty() &&
        world_->isChunkLoaded(chunkCoord(position_.x), chunkCoord(position_.z))) {
      const int dropCount = (buttonNum == 1) ? s.count : 1;
      ItemStack drop = s;
      drop.count = dropCount;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
      s.count -= dropCount;
      setSlotVal(slotNum, s.count > 0 ? s : ItemStack{});
    }
    break;
  }
  case 5: { // QUICK_CRAFT
    const int header = buttonNum & 3;
    int &qcMode = openContainer_->quickCraftMode;
    int &qcEvent = openContainer_->quickCraftEvent;
    std::vector<int> &qcSlots = openContainer_->quickCraftSlots;
    if (header == 0) {
      qcMode = 1;
      qcEvent = (buttonNum >> 2) & 3;
      qcSlots.clear();
    } else if (header == 1 && qcMode == 1 && hasSlot(slotNum)) {
      if (std::find(qcSlots.begin(), qcSlots.end(), slotNum) == qcSlots.end())
        qcSlots.push_back(slotNum);
    } else if (header == 2 && qcMode == 1) {
      const bool allowQuickCraft = (qcEvent != 2) || creativeMode;
      if (allowQuickCraft && !carriedItem_.empty() && !qcSlots.empty()) {
        std::vector<int> eligible;
        for (int s : qcSlots) {
          if (!canPlace(s, carriedItem_))
            continue;
          ItemStack cur = getSlot(s);
          if (cur.empty() ||
              (canMerge(cur, carriedItem_) &&
               cur.count < slotMaxStack(s, carriedItem_))) {
            eligible.push_back(s);
          }
        }
        if (!eligible.empty()) {
          const int count = static_cast<int>(eligible.size());
          for (int s : eligible) {
            if (carriedItem_.empty())
              break;
            int add = 0;
            if (qcEvent == 0)
              add = std::max(1, carriedItem_.count / count);
            else if (qcEvent == 1)
              add = 1;
            else
              add = slotMaxStack(s, carriedItem_);
            ItemStack cur = getSlot(s);
            const int maxS = slotMaxStack(s, carriedItem_);
            const int cap = cur.empty() ? maxS : maxS - cur.count;
            const int place =
                (qcEvent == 2) ? cap : std::min({add, cap, carriedItem_.count});
            if (place > 0) {
              ItemStack placed = carriedItem_;
              placed.count = (cur.empty() ? 0 : cur.count) + place;
              setSlotVal(s, std::move(placed));
              if (qcEvent != 2)
                carriedItem_.count -= place;
            }
          }
          if (qcEvent == 2 || carriedItem_.count <= 0)
            carriedItem_ = {};
        }
      }
      qcMode = -1;
      qcSlots.clear();
    }
    break;
  }
  case 6: { // PICKUP_ALL
    if (carriedItem_.empty() || !hasSlot(slotNum))
      break;
    const ItemStack clicked = getSlot(slotNum);
    if (!clicked.empty())
      break;
    const int start = (buttonNum == 0) ? 0 : (totalSlots - 1);
    const int step = (buttonNum == 0) ? 1 : -1;
    for (int pass = 0; pass < 2; ++pass) {
      for (int s = start;
           s >= 0 && s < totalSlots &&
           carriedItem_.count < carriedItem_.maxStackSize();
           s += step) {
        ItemStack cur = getSlot(s);
        if (cur.empty() || !cur.isSameItemSameComponents(carriedItem_))
          continue;
        if (pass == 0 && cur.count == cur.maxStackSize())
          continue;
        const int take =
            std::min(cur.count, carriedItem_.maxStackSize() - carriedItem_.count);
        carriedItem_.count += take;
        cur.count -= take;
        setSlotVal(s, cur.count > 0 ? cur : ItemStack{});
      }
    }
    break;
  }
  default:
    break;
  }

  if (!isBundleItem(carriedItem_))
    bundleSelectedItems_.erase(kCursorBundleSelection);
  syncHeldEquipment();

  const bool hasClientHashes = !changedSlots.empty() || clientCarried.present;
  bool hashMismatch = (clientStateId != openContainer_->stateId);
  for (const auto &[changedSlotIdx, hashed] : changedSlots) {
    if (!hasSlot(changedSlotIdx) ||
        !hashedStackMatches(data_.registry, hashed, getSlot(changedSlotIdx))) {
      hashMismatch = true;
      break;
    }
  }
  if (!hashMismatch &&
      !hashedStackMatches(data_.registry, clientCarried, carriedItem_)) {
    hashMismatch = true;
  }
  if (!hasClientHashes || hashMismatch) {
    ++openContainer_->stateId;
    sendVehicleInventoryContent();
  }
}

void Session::runCommand(std::string_view line) {
  if (!commands_ || !commandContext_)
    return;
  if (!line.empty() && line.front() == '/')
    line.remove_prefix(1);
  command::Source source;
  source.permissionLevel = options_.commandPermissionLevel;
  source.name = username_;
  source.world = world_;
  source.position = position_;
  source.yaw = yaw_;
  source.pitch = pitch_;
  source.entity = playerEntity_.get();
  source.setGameMode = [this](int mode) { setGameMode(mode); };
  command::Context runCtx = *commandContext_;
  if (!runCtx.setPlayerGameMode) {
    runCtx.setPlayerGameMode = [this](std::string_view target, int mode) -> int {
      if (target == username_) {
        setGameMode(mode);
        return 1;
      }
      return 0;
    };
  }
  const int rc = commands_->run(line, source, runCtx);
  if (rc < 0 && source.messages.empty() && !source.hadFailure) {
    // The client parses against the exported tree before sending, so this is a
    // malformed or unknown line: brigadier would answer with a syntax error.
    Writer out;
    nbtText(out, "Unknown or incomplete command");
    out.bool_(false);
    packet(data_.playClientbound.systemChat, std::move(out));
    return;
  }
  for (const auto &message : source.messages) {
    sendCommandMessage(message);
    if (!source.hadFailure && message.broadcast && !source.silent &&
        (!world_ || world_->rules.sendCommandFeedback)) {
      const std::string senderName =
          source.name.empty() ? std::string("Server") : source.name;
      if (onCommandBroadcast)
        onCommandBroadcast(senderName, message);
      if (world_) {
        world_->notifyAdminCommandBroadcast(
            World::AdminCommandBroadcast{senderName, message.key, message.args},
            this);
      }
    }
  }
}
void Session::sendBlockTagUpdate() {
  if (phase_ != Phase::Play || !world_->customBlockTags()) return;
  for (const auto &bytes : data_.configuration) {
    std::size_t off = 0;
    const auto body = popFrameView(bytes, off);
    if (!body) throw ProtocolError("invalid configuration frame");
    Reader packet(*body);
    if (packet.varInt() == data_.packet("configuration", "clientbound", "update_tags")) {
      queue(replaceBlockTagPacket(bytes, data_, *world_->customBlockTags(),
                                  data_.packet("play", "clientbound", "update_tags")));
      return;
    }
  }
  throw ProtocolError("missing configuration update_tags");
}
void Session::sendSuggestions(int requestId, std::string_view line) {
  if (!commands_ || !commandContext_ || phase_ != Phase::Play)
    return;
  try {
    // ServerGamePacketListenerImpl.handleCustomCommandSuggestions skips a leading
    // slash with StringReader.skip, which leaves the string intact, so every
    // replacement offset is still relative to the text the client sent.
    const bool slash = !line.empty() && line.front() == '/';
    const std::string_view body = slash ? line.substr(1) : line;
    command::Source source;
    source.permissionLevel = options_.commandPermissionLevel;
    source.name = username_;
    source.world = world_;
    source.position = position_;
    source.yaw = yaw_;
    source.pitch = pitch_;
    source.entity = playerEntity_.get();
    auto completion = commands_->suggestions(body, source);
    if (slash)
      ++completion.start;
    Writer out;
    out.varInt(requestId);
    out.varInt(completion.start);
    out.varInt(completion.length);
    out.varInt(static_cast<std::int32_t>(completion.texts.size()));
    for (const auto &text : completion.texts) {
      out.string(text);
      out.bool_(false); // Optional<Component> tooltip: none.
    }
    send("command_suggestions", out);
  } catch (const ProtocolError &) {
    disconnect("Command suggestion packet failed");
  }
}
void Session::sendCommands() {
  if (!commands_ || phase_ != Phase::Play)
    return;
  try {
    command::Source source;
    source.permissionLevel = options_.commandPermissionLevel;
    source.name = username_;
    source.world = world_;
    source.position = position_;
    source.yaw = yaw_;
    source.pitch = pitch_;
    source.entity = playerEntity_.get();
    Writer out;
    const auto tree = encodeCommandTree(commands_->root(), &source);
    out.raw(tree);
    send("commands", out);
  } catch (const ProtocolError &) {
    disconnect("Command tree packet failed");
  }
}
void Session::sendTickingState(const TickRateManager &ticks) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.f32(ticks.tickrate());
  out.bool_(ticks.isFrozen());
  packet(data_.playClientbound.tickingState, std::move(out));
}
void Session::sendTickingStep(const TickRateManager &ticks) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.varInt(ticks.frozenTicksToRun());
  packet(data_.playClientbound.tickingStep, std::move(out));
}
void Session::sendDifficulty(Difficulty difficulty, bool locked) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.varInt(static_cast<int>(difficulty));
  out.bool_(locked);
  packet(data_.playClientbound.changeDifficulty, std::move(out));
}
void Session::sendGameEvent(std::uint8_t event, float param) {
  if (phase_ != Phase::Play || closed())
    return;
  Writer out;
  out.u8(event);
  out.f32(param);
  packet(data_.playClientbound.gameEvent, std::move(out));
}
void Session::tryPickItem(const ItemStack &wanted) {
  if (wanted.empty())
    return;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  // Search existing inventory 0..35 first (ServerGamePacketListenerImpl.tryPickItem).
  int foundSlot = -1;
  for (int i = 0; i <= 35; ++i) {
    if (!inventory_[i].empty() &&
        inventory_[i].isSameItemSameComponents(wanted)) {
      foundSlot = i;
      break;
    }
  }
  if (foundSlot >= 0 && foundSlot <= 8) {
    if (foundSlot != selectedSlot_) {
      selectedSlot_ = foundSlot;
      syncHeldEquipment();
      Writer out;
      out.varInt(selectedSlot_);
      send("set_held_slot", out);
    }
  } else if (foundSlot >= 9 && foundSlot <= 35) {
    int dstSlot = -1;
    for (int i = 0; i <= 8; ++i) {
      if (inventory_[i].empty()) {
        dstSlot = i;
        break;
      }
    }
    if (dstSlot < 0)
      dstSlot = selectedSlot_;
    ItemStack picked = inventory_[foundSlot];
    setSlot(foundSlot, inventory_[dstSlot]);
    setSlot(dstSlot, std::move(picked));
    if (dstSlot != selectedSlot_) {
      selectedSlot_ = dstSlot;
      syncHeldEquipment();
      Writer out;
      out.varInt(selectedSlot_);
      send("set_held_slot", out);
    }
  } else if (creativeMode) {
    int dstSlot = selectedSlot_;
    if (!inventory_[dstSlot].empty()) {
      for (int i = 0; i <= 8; ++i) {
        if (inventory_[i].empty()) {
          dstSlot = i;
          break;
        }
      }
    }
    setSlot(dstSlot, wanted);
    if (dstSlot != selectedSlot_) {
      selectedSlot_ = dstSlot;
      syncHeldEquipment();
      Writer out;
      out.varInt(selectedSlot_);
      send("set_held_slot", out);
    }
  }
}

void Session::setGameMode(int mode) {
  if (mode < 0 || mode > 3)
    return;
  if (mode != 0)
    clearBlockDestructionProgress();
  if (mode != 3)
    cameraEntityId_ = 0;
  gameMode_ = mode;
  if (playerEntity_) {
    playerEntity_->creative = (mode == 1);
    {
      auto &reachAttr =
          playerEntity_->attributes().ensure(AttributeId::BlockInteractionRange);
      if (playerEntity_->creative) {
        reachAttr.addOrUpdateTransientModifier(AttributeModifier{
            "minecraft:creative_mode_block_range", 0.5, AttributeOp::AddValue});
      } else {
        reachAttr.removeModifier("minecraft:creative_mode_block_range");
      }
    }
    playerEntity_->adventure = (mode == 2);
    playerEntity_->setSpectator(mode == 3);
    playerEntity_->noPhysics = (mode == 3);
    playerEntity_->mayBuild = (mode == 0 || mode == 1);
    if (mode != 1 && mode != 3)
      playerEntity_->flying = false;
    else if (mode == 3)
      playerEntity_->flying = true;
  }
  if (mode == 1 || mode == 3) {
    clientIsFloating_ = false;
    aboveGroundTickCount_ = 0;
  }
  if (phase_ != Phase::Play)
    return;
  Writer event;
  event.u8(3);
  event.f32(static_cast<float>(mode));
  packet(data_.playClientbound.gameEvent, std::move(event));
  sendPlayerInfoUpdateFor(*this, 0x04);
  broadcastPeerPlayerInfoUpdate(0x04);
  Writer abilities;
  std::uint8_t flags = (mode == 1) ? 0x0D : ((mode == 3) ? 0x07 : 0x00);
  if ((mode == 1 || mode == 3) && (!playerEntity_ || playerEntity_->flying))
    flags |= 0x02;
  abilities.u8(flags);
  abilities.f32(0.05f);
  abilities.f32(0.1f);
  send("player_abilities", abilities);
}

void Session::handlePlayerDied(const DamageSource &source) {
  if (!playerEntity_ || !world_)
    return;
  // Matches 26.1 ServerPlayer.die (ServerPlayer.java:934):
  // record lastDeathLocation before potential immediateRespawn.
  lastDeathLocation_ = LastDeathLocation{
      currentDimensionId_,
      Pos{static_cast<int>(std::floor(playerEntity_->position.x)),
          static_cast<int>(std::floor(playerEntity_->position.y)),
          static_cast<int>(std::floor(playerEntity_->position.z))}};
  cancelActiveUse();
  if (openContainer_) {
    if (!world_->rules.keepInventory) {
      auto dropTransientSlot = [&](ItemStack &ts) {
        if (!ts.empty() && !EnchantmentHelper::shouldVanishOnDeath(ts)) {
          playerEntity_->drop(*world_, ts, true, false);
        }
        ts = {};
      };
      for (ItemStack &ts : openContainer_->transientSlots)
        dropTransientSlot(ts);
      for (std::size_t i = 1; i < openContainer_->craftingSlots.size(); ++i)
        dropTransientSlot(openContainer_->craftingSlots[i]);
      for (std::size_t i = 0; i < 2; ++i)
        dropTransientSlot(openContainer_->merchantSlots[i]);
      if (openContainer_->isBeaconMenu) {
        dropTransientSlot(openContainer_->stationSlots[0]);
      } else if (openContainer_->stationKind == StationMenuKind::Anvil ||
                 openContainer_->stationKind == StationMenuKind::Grindstone ||
                 openContainer_->stationKind == StationMenuKind::Cartography) {
        for (std::size_t i = 0; i < 2; ++i)
          dropTransientSlot(openContainer_->stationSlots[i]);
      } else if (openContainer_->stationKind == StationMenuKind::Stonecutter) {
        dropTransientSlot(openContainer_->stationSlots[0]);
      } else if (openContainer_->stationKind == StationMenuKind::Smithing ||
                 openContainer_->stationKind == StationMenuKind::Loom) {
        for (std::size_t i = 0; i < 3; ++i)
          dropTransientSlot(openContainer_->stationSlots[i]);
      }
      if (!carriedItem_.empty())
        dropTransientSlot(carriedItem_);
    }
    closeCurrentContainer(true);
  }
  if (!world_->rules.keepInventory) {
    for (int i = 0; i < static_cast<int>(inventory_.size()); ++i) {
      if (!inventory_[i].empty()) {
        if (!EnchantmentHelper::shouldVanishOnDeath(inventory_[i]))
          playerEntity_->drop(*world_, inventory_[i], true, false);
        inventory_[i] = {};
      }
    }
    if (!carriedItem_.empty()) {
      if (!EnchantmentHelper::shouldVanishOnDeath(carriedItem_))
        playerEntity_->drop(*world_, carriedItem_, true, false);
      carriedItem_ = {};
    }
    for (ItemStack &craft : craftingGrid_) {
      if (!craft.empty()) {
        if (!EnchantmentHelper::shouldVanishOnDeath(craft))
          playerEntity_->drop(*world_, craft, true, false);
        craft = {};
      }
    }
    craftingOutput_ = {};
    syncHeldEquipment();
    sendPlayerInventoryContent();

    // ExperienceOrb::award already ran inside ServerPlayer::die -> LivingEntity::dropExperience.
    playerEntity_->experienceLevel = 0;
    playerEntity_->experienceProgress = 0.0f;
    playerEntity_->totalExperience = 0;
    sendExperience();
  }
  sendSetHealth();
  if (phase_ == Phase::Play && !closed()) {
    const auto [deathKey, deathArgs] =
        buildDeathMessage(source, *playerEntity_, *world_);
    Writer kill;
    kill.varInt(playerEntity_->id);
    nbtTranslate(kill, deathKey, deathArgs);
    send("player_combat_kill", std::move(kill));
    const bool immediateRespawn = [](const auto &rules) {
      if constexpr (requires { rules.immediateRespawn; }) {
        return static_cast<bool>(rules.immediateRespawn);
      } else {
        return false;
      }
    }(world_->rules);
    if (immediateRespawn)
      performRespawn();
  }
}

void Session::performRespawn() {
  if (!playerEntity_)
    return;
  const bool endExitRespawn = playerEntity_->wonGame;
  if (!endExitRespawn && playerEntity_->isAlive())
    return;
  if (endExitRespawn)
    playerEntity_->wonGame = false;
  World *targetWorld = world_;
  DimensionStem fallbackStem;
  fallbackStem.id = currentDimensionId_;
  fallbackStem.typeId = currentDimensionTypeId_;
  fallbackStem.type = world_->dimension();
  const DimensionStem *targetStem = &fallbackStem;
  std::function<void(Vec3)> ticketTransfer;
  Vec3 spawnPos = options_.spawn;
  float spawnYaw = 0.0f;
  float spawnPitch = 0.0f;
  bool foundValidRespawn = false;

  if (playerEntity_->respawnPos) {
    World *respawnWorld = nullptr;
    if (playerEntity_->respawnDimensionId == currentDimensionId_) {
      respawnWorld = world_;
    } else if (respawnDimensionResolver_) {
      if (auto resolved =
              respawnDimensionResolver_(playerEntity_->respawnDimensionId)) {
        respawnWorld = resolved->world;
        if (resolved->stem)
          targetStem = resolved->stem;
        ticketTransfer = std::move(resolved->transferPlayerTicket);
      }
    }
    const auto calculateLookAtYaw = [](const Vec3 &standUp, Pos blockPos,
                                       float fallbackYaw) -> float {
      // Matches 26.1 ServerPlayer.RespawnPosAngle.calculateLookAtYaw (ServerPlayer.java:2285-2288).
      const Vec3 lookDir{
          static_cast<double>(blockPos.x) + 0.5 - standUp.x,
          static_cast<double>(blockPos.y) - standUp.y,
          static_cast<double>(blockPos.z) + 0.5 - standUp.z};
      if (lookDir.x * lookDir.x + lookDir.z * lookDir.z > 1.0e-12) {
        double deg = std::atan2(lookDir.z, lookDir.x) *
                         (180.0 / 3.14159265358979323846) -
                     90.0;
        while (deg >= 180.0)
          deg -= 360.0;
        while (deg < -180.0)
          deg += 360.0;
        return static_cast<float>(deg);
      }
      return fallbackYaw;
    };
    const auto isPossibleToRespawnInThis = [](const BlockState &s) -> bool {
      // Matches 26.1 Block.isPossibleToRespawnInThis (Block.java:474-476) plus
      // overrides on AbstractBannerBlock, BasePressurePlateBlock, and SignBlock.
      if (s.isAir())
        return true;
      const Block &b = s.block();
      if (b.isBanner() || b.isPressurePlate() || b.isSign())
        return true;
      return !blocksMotion(s) && !isLiquidBlock(s);
    };
    const Pos respawnBlockPos = *playerEntity_->respawnPos;
    if (respawnWorld && respawnWorld->isLoaded(respawnBlockPos)) {
      const BlockState state = respawnWorld->getBlock(respawnBlockPos);
      const bool forced = playerEntity_->respawnForced;
      if (state.is(Blocks::RESPAWN_ANCHOR)) {
        const int charges =
            static_cast<int>(propertyValue(state, PropertyKind::Charges, 0));
        const bool anchorWorks =
            respawnWorld->dimensionId() == "minecraft:the_nether" ||
            respawnWorld->dimension().id == "minecraft:the_nether" ||
            (respawnWorld->dimension().waterEvaporates &&
             !respawnWorld->dimension().bedWorks);
        if ((forced || charges > 0) && anchorWorks) {
          if (auto standUp = findRespawnAnchorStandUpPosition(
                  playerEntity_->type(), *respawnWorld, respawnBlockPos)) {
            if (!forced) {
              respawnWorld->setBlock(
                  respawnBlockPos,
                  state.with(PropertyKind::Charges,
                             static_cast<std::uint8_t>(charges - 1)),
                  3);
              respawnWorld->playSound("minecraft:block.respawn_anchor.deplete",
                                      SoundSource::Blocks, respawnBlockPos,
                                      1.0f, 1.0f);
            }
            targetWorld = respawnWorld;
            spawnPos = *standUp;
            spawnYaw = calculateLookAtYaw(*standUp, respawnBlockPos,
                                          playerEntity_->respawnYaw);
            spawnPitch = 0.0f;
            foundValidRespawn = true;
          }
        }
      } else if (respawnWorld->dimension().bedWorks && state.block().isBed()) {
        const Direction facing =
            directionFromString(state.getView("facing", "north"));
        if (auto standUp = findBedStandUpPosition(
                playerEntity_->type(), *respawnWorld, respawnBlockPos, facing,
                playerEntity_->respawnYaw)) {
          // Matches 26.1 ServerPlayer.findRespawnAndUseSpawnBlock (ServerPlayer.java:1058-1059):
          // bed respawn faces the bed block with pitch = 0.0f.
          targetWorld = respawnWorld;
          spawnPos = *standUp;
          spawnYaw = calculateLookAtYaw(*standUp, respawnBlockPos,
                                        playerEntity_->respawnYaw);
          spawnPitch = 0.0f;
          foundValidRespawn = true;
        }
      } else if (forced) {
        // Matches 26.1 ServerPlayer.findRespawnAndUseSpawnBlock (ServerPlayer.java:1062-1068):
        // forced respawn (/spawnpoint) allows respawning in a valid 2-block stand-up space
        // with the saved respawn yaw & pitch even when no bed or anchor block is present.
        const BlockState topState =
            respawnWorld->getBlock(respawnBlockPos.relative(Direction::Up));
        if (isPossibleToRespawnInThis(state) &&
            isPossibleToRespawnInThis(topState)) {
          targetWorld = respawnWorld;
          spawnPos = Vec3{static_cast<double>(respawnBlockPos.x) + 0.5,
                          static_cast<double>(respawnBlockPos.y) + 0.1,
                          static_cast<double>(respawnBlockPos.z) + 0.5};
          spawnYaw = playerEntity_->respawnYaw;
          spawnPitch = playerEntity_->respawnPitch;
          foundValidRespawn = true;
        }
      }
    }
  }

  if (!foundValidRespawn) {
    if (playerEntity_->respawnPos)
      sendGameEvent(0, 0.0f); // NO_RESPAWN_BLOCK_AVAILABLE
    ticketTransfer = {};
    // Matches 26.1 TeleportTransition.createDefault / missingRespawnBlock
    // (TeleportTransition.java:61-75): resolve worldSpawnDimension (fallback Overworld)
    // and apply the target level's saved world spawn yaw/pitch.
    const std::string fallbackDim =
        (world_ && !world_->worldSpawnDimension().empty())
            ? world_->worldSpawnDimension()
            : std::string("minecraft:overworld");
    if (currentDimensionId_ != fallbackDim && respawnDimensionResolver_) {
      if (auto resolved = respawnDimensionResolver_(fallbackDim);
          resolved && resolved->world && resolved->stem) {
        targetWorld = resolved->world;
        targetStem = resolved->stem;
        ticketTransfer = std::move(resolved->transferPlayerTicket);
      } else if (fallbackDim != "minecraft:overworld") {
        if (auto ow = respawnDimensionResolver_("minecraft:overworld");
            ow && ow->world && ow->stem) {
          targetWorld = ow->world;
          targetStem = ow->stem;
          ticketTransfer = std::move(ow->transferPlayerTicket);
        }
      }
    } else {
      targetWorld = world_;
      targetStem = &fallbackStem;
    }
    const Pos defaultWorldSpawn{0, 64, 0};
    const Vec3 defaultOptionSpawn = ServerOptions{}.spawn;
    const bool usesDefaultOptionSpawn =
        (options_.spawn - defaultOptionSpawn).lengthSqr() < 1.0e-12;
    if (targetWorld &&
        (targetWorld != world_ ||
         targetWorld->worldSpawn != defaultWorldSpawn ||
         usesDefaultOptionSpawn)) {
      const Pos ws = targetWorld->worldSpawn;
      spawnPos = Vec3{static_cast<double>(ws.x) + 0.5,
                      static_cast<double>(ws.y),
                      static_cast<double>(ws.z) + 0.5};
    }
    if (targetWorld) {
      spawnYaw = [](const auto &w) -> float {
        if constexpr (requires { w.worldSpawnYaw; }) {
          return w.worldSpawnYaw;
        } else if constexpr (requires { w.spawnAngle(); }) {
          return w.spawnAngle();
        } else {
          (void)w;
          return 0.0f;
        }
      }(*targetWorld);
      spawnPitch = [](const auto &w) -> float {
        if constexpr (requires { w.worldSpawnPitch; }) {
          return w.worldSpawnPitch;
        } else {
          (void)w;
          return 0.0f;
        }
      }(*targetWorld);
    }
  }

  // Matches 26.1 PlayerList.respawn (PlayerList.java:412) and
  // ServerGamePacketListenerImpl.handleClientCommand (1848-1865):
  // keepData is derived from respawn reason (End exit / keepAllPlayerData = 0x03,
  // death respawn = 0x00), NOT keepInventory.
  const std::uint8_t dataToKeep = endExitRespawn ? 0x03 : 0x00;
  if (!endExitRespawn && world_ && playerEntity_->isDeadOrDying())
    playerEntity_->triggerOnDeathMobEffects(*world_);
  if (ticketTransfer && targetWorld != world_)
    ticketTransfer(spawnPos);
  if (!endExitRespawn) {
    playerEntity_->resetForRespawn(spawnPos, spawnYaw, spawnPitch);
  } else {
    // Matches 26.1 ServerPlayer.restoreFrom(oldPlayer, restoreAll=true)
    // (ServerPlayer.java:1578-1595) + ServerGamePacketListenerImpl.java:1847-1853:
    // End credits exit keeps living player health, foodData, and active effects.
    playerEntity_->resetFallDistance();
    playerEntity_->clearFire();
    playerEntity_->clearFreeze();
    if (world_)
      playerEntity_->stopFallFlying(*world_);
    playerEntity_->setSprinting(false);
    playerEntity_->setPose(Pose::Standing);
    playerEntity_->yBodyRot = spawnYaw;
    playerEntity_->yBodyRotO = spawnYaw;
  }
  switchOrRespawnDimension(*targetWorld, *targetStem, spawnPos, spawnYaw,
                           spawnPitch, {}, dataToKeep);
  resetMovePosition();
  if (!endExitRespawn && options_.hardcore) {
    // Matches 26.1 ServerGamePacketListenerImpl.handleClientCommand (1862-1865):
    // hardcore death respawn switches to Spectator and disables spectator chunk generation.
    setGameMode(3);
    if (world_)
      world_->rules.spectatorsGenerateChunks = false;
  }
}

void Session::tick() {
  assertWorldThread("Session::tick");
  if (closed())
    return;
  try {
    ++connectionTicks_;
    if (dropSpam_ > 0)
      --dropSpam_;
    pollAsyncLogin();
    if (closed())
      return;
    if (phase_ == Phase::Handshake || phase_ == Phase::Status)
      return;
    if (phase_ == Phase::Login) {
      // Matches 26.1 ServerLoginPacketListenerImpl.tick (77-89): 600-tick login timeout.
      if (++loginTicks_ > 600)
        disconnect("Login timed out");
      return;
    }
    // Matches 26.1 ServerConfigurationPacketListenerImpl.tick (195-211) and
    // ServerGamePacketListenerImpl.tick (307): KeepAlive runs in both Configuration and Play.
    if (!keepConnectionAlive())
      return;
    if (phase_ == Phase::Configuration)
      return;
    resetMovePosition();
    ++playTickCount_;
    knownMovePackets_ = receivedMovePackets_;
    if (connectionTicks_ % 20 == 0)
      sendSetTime();
    if (progression_ && playerEntity_ && world_) {
      progression_->onTick(*playerEntity_, world_);
      for (const Bytes &frameBytes : progression_->flushDirtyFrames(
               data_, world_->rules.showAdvancementMessages)) {
        sendSyncedPacket(frameBytes);
      }
    }
    if (activeUse_) {
      const bool validSlot = (activeUse_->handSlot == selectedSlot_ ||
                              activeUse_->handSlot == 40);
      const ItemStack held =
          validSlot ? inventory_[activeUse_->handSlot] : ItemStack{};
      if (!playerEntity_ || !playerEntity_->isAlive() || teleportPending_ ||
          !validSlot || held.empty() || held.id() != activeUse_->itemId) {
        cancelActiveUse();
      } else {
        const std::int64_t elapsed64 = std::max<std::int64_t>(
            0, connectionTicks_ - activeUse_->startTick);
        if (activeUse_->isConsumable) {
          if (elapsed64 >= activeUse_->useDurationTicks) {
            const ActiveItemUse active = *activeUse_;
            cancelActiveUse();
            ItemUseParams params;
            params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
            params.yaw = yaw_;
            params.pitch = pitch_;
            params.creative = playerEntity_->creative;
            params.sneaking = sneaking_;
            params.mainHand = (active.handSlot != 40);
            params.reach = 5.0;
            params.player = playerEntity_.get();
            ItemStack updated = held;
            const ItemUseResult res = finishUsingItem(*world_, updated, params);
            if (res.consumesAction()) {
              if (updated != held)
                setSlot(active.handSlot, std::move(updated));
              if (world_->observers().entityEventSelfOnlyObserver) {
                world_->sendEntityEventToSelf(*playerEntity_,
                                              EntityEvent::UseItemComplete);
              } else {
                sendEntityEvent(playerEntity_->id, EntityEvent::UseItemComplete,
                                EntityEventScope::SelfOnly);
              }
            }
          }
        } else {
          const Item *heldDef = held.item();
          ItemUseParams params;
          params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
          params.yaw = yaw_;
          params.pitch = pitch_;
          params.creative = playerEntity_->creative;
          params.sneaking = sneaking_;
          params.mainHand = (activeUse_->handSlot != 40);
          params.reach = 5.0;
          params.player = playerEntity_.get();
          params.canVisitBlock = [&](Pos p) {
            return world_->isLoaded(p) && hasChunk(p);
          };
          params.canInteract = [&](Pos p) { return canInteract(p); };
          const auto kind = heldDef->behavior();
          if (kind == ItemBehaviorKind::Brush || kind == ItemBehaviorKind::Bundle ||
              kind == ItemBehaviorKind::Crossbow) {
            const int handSlot = activeUse_->handSlot;
            const std::int64_t useTick = kind == ItemBehaviorKind::Crossbow
                                            ? elapsed64
                                            : std::max<std::int64_t>(0, elapsed64 - 1);
            const int remainingTicks = static_cast<int>(std::max<std::int64_t>(
                0, activeUse_->useDurationTicks - useTick));
            params.eyePos = playerEntity_->eyePosition();
            params.reach = playerEntity_->blockInteractionRange();
            params.stopUsing = [this]() { cancelActiveUse(); };
            params.findOrConsumeProjectile = [&](bool consume) {
              return findOrConsumeArrow(consume);
            };
            int bundleMenuSlot = -1;
            if (kind == ItemBehaviorKind::Bundle &&
                (!openContainer_ || handSlot != 40)) {
              bundleMenuSlot = openContainer_
                                   ? activeMenuSlotCount() - 9 + handSlot
                                   : (handSlot == 40 ? 45 : 36 + handSlot);
              if (const auto selected = bundleSelectedItems_.find(bundleMenuSlot);
                  selected != bundleSelectedItems_.end())
                params.bundleSelectedIndex = selected->second;
            }
            ItemStack updated = held;
            onUseTickItem(*world_, updated, params, remainingTicks);
            if (updated != held) {
              if (bundleMenuSlot >= 0)
                bundleSelectedItems_.erase(bundleMenuSlot);
              setSlot(handSlot, std::move(updated));
            }
          }

          if (activeUse_ && kind != ItemBehaviorKind::Crossbow &&
              activeUse_->useDurationTicks > 0 &&
              elapsed64 >= activeUse_->useDurationTicks) {
            const ActiveItemUse active = *activeUse_;
            const bool alreadyStoppedInWorldTick = !playerEntity_->isUsingItem();
            cancelActiveUse();
            if (!alreadyStoppedInWorldTick ||
                (heldDef && heldDef->behavior() != ItemBehaviorKind::Spyglass)) {
              ItemStack updated = inventory_[active.handSlot];
              if (!updated.empty() && updated.id() == active.itemId) {
                const ItemUseResult res =
                    finishUsingItem(*world_, updated, params);
                if (res.consumesAction()) {
                  if (updated != inventory_[active.handSlot])
                    setSlot(active.handSlot, std::move(updated));
                  if (world_->observers().entityEventSelfOnlyObserver) {
                    world_->sendEntityEventToSelf(*playerEntity_,
                                                  EntityEvent::UseItemComplete);
                  } else {
                    sendEntityEvent(playerEntity_->id,
                                    EntityEvent::UseItemComplete,
                                    EntityEventScope::SelfOnly);
                  }
                }
              }
            }
          }
        }
      }
    }
    if (playerEntity_ && !playerEntity_->isRemoved() && !teleportPending_ &&
        world_->gameTime() % 10 == 0) {
      for (int handSlot : {selectedSlot_, 40}) {
        ItemStack mapStack = inventory_[handSlot];
        if (mapStack.is(Items::FILLED_MAP) &&
            updateHeldMap(*world_, *playerEntity_, mapStack) &&
            mapStack.components) {
          if (const auto *mid = mapStack.components->get<ComponentId::MapId>()) {
            if (const MapItemSavedData *mapData = world_->getMapData(*mid)) {
              sendMapItemData(*mid, *mapData);
            }
          }
        }
      }
    }
    for (int slot = 0; slot < static_cast<int>(inventory_.size()); ++slot) {
      if (!inventory_[slot].is(Items::COMPASS))
        continue;
      ItemStack updated = inventory_[slot];
      tickLodestoneCompass(*world_, updated);
      if (updated != inventory_[slot])
        setSlot(slot, std::move(updated));
    }
    if (playerEntity_ && !playerEntity_->isRemoved()) {
      if (playerEntity_->hurtMarked) {
        Writer out;
        out.varInt(playerEntity_->id);
        lpVector(out, playerEntity_->deltaMovement);
        packet(data_.playClientbound.setEntityMotion, std::move(out));
        playerEntity_->hurtMarked = false;
      }
      if (wasSleeping_ && !playerEntity_->isSleeping()) {
        wasSleeping_ = false;
        if (!teleportPending_ &&
            (playerEntity_->position - position_).lengthSqr() > 1.0e-6) {
          position_ = playerEntity_->position;
          yaw_ = playerEntity_->yaw;
          pitch_ = playerEntity_->pitch;
          teleportPending_ = true;
          ++pendingTeleportId_;
          Writer tp;
          tp.varInt(pendingTeleportId_);
          positionPacket(tp, position_, {}, yaw_, pitch_);
          packet(data_.playClientbound.playerPosition, std::move(tp));
        }
      } else {
        wasSleeping_ = playerEntity_->isSleeping();
      }
      if (!teleportPending_ &&
          (playerEntity_->position - position_).lengthSqr() > 1.0e-6) {
        position_ = playerEntity_->position;
      }
      if (!hasSentHealth_ ||
          playerEntity_->health() != lastSentHealth_ ||
          playerEntity_->foodData.foodLevel != lastSentFoodLevel_ ||
          playerEntity_->foodData.saturationLevel != lastSentSaturation_) {
        sendSetHealth();
      }
      syncSelfEntityData();
      if (const auto dirtyAttrs =
              encodeDirtyLivingAttributes(*playerEntity_, data_)) {
        sendSyncedPacket(*dirtyAttrs);
      }
      if (clientIsFloating_ && !playerEntity_->isSleeping() &&
          !playerEntity_->isPassenger() && playerEntity_->isAlive() &&
          !playerEntity_->isSpectator() && !playerEntity_->creative &&
          !options_.allowFlight && !playerEntity_->flying &&
          !playerEntity_->isFallFlying() &&
          !playerEntity_->hasEffect(MobEffectId::Levitation) &&
          !playerEntity_->hasEffect(MobEffectId::SlowFalling)) {
        const double gravity =
            playerEntity_->attributeValue(AttributeId::Gravity);
        const int maxFlyingTicks =
            (gravity < 1.0e-5)
                ? std::numeric_limits<int>::max()
                : static_cast<int>(
                      std::ceil(80.0 * std::max(0.08 / gravity, 1.0)));
        if (++aboveGroundTickCount_ > maxFlyingTicks) {
          disconnect("Kicked for flying (or related)");
          return;
        }
      } else {
        clientIsFloating_ = false;
        aboveGroundTickCount_ = 0;
      }
    } else {
      clientIsFloating_ = false;
      aboveGroundTickCount_ = 0;
    }
    if (hasDelayedDestroy_) {
      if (!world_->isLoaded(delayedDestroyPos_)) {
        hasDelayedDestroy_ = false;
        lastSentDestroyState_ = -1;
        broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_, -1);
      } else {
        const BlockState blockState = world_->getBlock(delayedDestroyPos_);
        if (blockState.isAir() ||
            blockState.block().metadata().hardness < 0.0f) {
          hasDelayedDestroy_ = false;
          lastSentDestroyState_ = -1;
          broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_, -1);
        } else {
          ItemStack held = inventory_[selectedSlot_];
          if (held.empty() && playerEntity_)
            held = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
          const std::int64_t ticksSpent = std::max<std::int64_t>(
              0, world_->gameTime() - delayedTickStart_);
          const float destroyProgress =
              blockDestroyProgress(blockState, held) *
              static_cast<float>(ticksSpent + 1);
          const int state = static_cast<int>(destroyProgress * 10.0f);
          if (state != lastSentDestroyState_) {
            broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_,
                                      state);
            lastSentDestroyState_ = state;
          }
          if (destroyProgress >= 1.0f) {
            hasDelayedDestroy_ = false;
            lastSentDestroyState_ = -1;
            broadcastBlockDestruction(breakerEntityId(), delayedDestroyPos_,
                                      -1);
            tryDestroyBlock(delayedDestroyPos_);
          }
        }
      }
    } else if (isDestroyingBlock_) {
      if (!world_->isLoaded(destroyPos_)) {
        clearBlockDestructionProgress();
      } else {
        const BlockState blockState = world_->getBlock(destroyPos_);
        if (blockState.isAir() ||
            blockState.block().metadata().hardness < 0.0f) {
          clearBlockDestructionProgress();
        } else {
          ItemStack held = inventory_[selectedSlot_];
          if (held.empty() && playerEntity_)
            held = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
          const std::int64_t ticksSpent = std::max<std::int64_t>(
              0, world_->gameTime() - destroyStartTick_);
          const float destroyProgress =
              blockDestroyProgress(blockState, held) *
              static_cast<float>(ticksSpent + 1);
          const int state = static_cast<int>(destroyProgress * 10.0f);
          if (state != lastSentDestroyState_) {
            broadcastBlockDestruction(breakerEntityId(), destroyPos_, state);
            lastSentDestroyState_ = state;
          }
        }
      }
    }
    refreshChunkView();
    if (openContainer_ && openContainer_->isVehicleInventoryMenu)
      syncVehicleInventoryContainer();
    else
      syncAnyOpenContainer();
    sendChunkBatch();
    if (joinPositionPending_ && !sentChunks_.empty()) {
      if (respawning_)
        finishRespawn();
      else
        finishJoin();
    }
  } catch (const ProtocolError &) {
    disconnect("Unsupported entity state for protocol 775");
  }
}

bool Session::noBlocksAroundPlayer() const {
  if (!world_ || !playerEntity_)
    return false;
  Aabb box = playerEntity_->boundingBox().inflate(0.0625);
  box.minY -= 0.55;
  const int minX = static_cast<int>(std::floor(box.minX));
  const int minY = static_cast<int>(std::floor(box.minY));
  const int minZ = static_cast<int>(std::floor(box.minZ));
  const int maxX = static_cast<int>(std::floor(box.maxX));
  const int maxY = static_cast<int>(std::floor(box.maxY));
  const int maxZ = static_cast<int>(std::floor(box.maxZ));
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      for (int y = minY; y <= maxY; ++y) {
        const Pos p{x, y, z};
        if (!world_->isLoaded(p) || !world_->getBlock(p).isAir())
          return false;
      }
    }
  }
  return true;
}

void Session::handleTeleportToEntityPacket(Reader &in) {
  const auto rawUuid = in.raw(16);
  if (!in.empty())
    throw ProtocolError("invalid teleport_to_entity");
  if (!world_ || !playerEntity_ || playerEntity_->isRemoved() ||
      !playerEntity_->isSpectator() || teleportPending_) {
    return;
  }
  Uuid targetUuid{};
  std::copy(rawUuid.begin(), rawUuid.end(), targetUuid.begin());
  for (const auto &ptr : world_->entities) {
    if (!ptr || ptr->isRemoved() || ptr.get() == playerEntity_.get())
      continue;
    if (uuidFromWords(ptr->uuid) == targetUuid) {
      teleportPlayer(ptr->position, ptr->yaw, ptr->pitch);
      return;
    }
  }
  for (Session *peer : collectPeerSessions()) {
    if (peer && peer != this && peer->uuid() == targetUuid &&
        peer->playerEntity() && !peer->playerEntity()->isRemoved()) {
      const auto &pe = *peer->playerEntity();
      teleportPlayer(pe.position, pe.yaw, pe.pitch);
      return;
    }
  }
}

void Session::handleSetCommandMinecartPacket(Reader &in) {
  const int entityId = in.varInt();
  const std::string command = in.string(32767);
  const bool trackOutput = in.bool_();
  if (!in.empty())
    throw ProtocolError("invalid set_command_minecart");
  if (!canUseGameMasterBlocks()) {
    sendCommandMessage(command::Message{"advMode.notAllowed", {}});
    return;
  }
  if (!world_)
    return;
  for (const auto &ptr : world_->entities) {
    if (!ptr || ptr->id != entityId || ptr->isRemoved())
      continue;
    if (auto *cart = dynamic_cast<MinecartCommandBlock *>(ptr.get())) {
      cart->command = command;
      cart->successCount = 0;
      cart->trackOutput = trackOutput;
      if (!trackOutput)
        cart->lastOutput.reset();
      cart->syncDataFields();
      if (!command.empty()) {
        const char *key = world_->rules.commandBlocksWork
                              ? "advMode.setCommand.success"
                              : "advMode.setCommand.disabled";
        sendCommandMessage(command::Message{key, {command}});
      }
    }
    return;
  }
}

} // namespace tuff::net
