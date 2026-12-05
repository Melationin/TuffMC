#include "tuff/network/protocol_sync.hpp"

#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/level/world_border.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <utility>

namespace tuff::net {
namespace {

constexpr std::array<std::string_view, 35> kVanillaAttributeRegistryOrder = {
    "minecraft:armor",
    "minecraft:armor_toughness",
    "minecraft:attack_damage",
    "minecraft:attack_knockback",
    "minecraft:attack_speed",
    "minecraft:block_break_speed",
    "minecraft:block_interaction_range",
    "minecraft:burning_time",
    "minecraft:camera_distance",
    "minecraft:explosion_knockback_resistance",
    "minecraft:entity_interaction_range",
    "minecraft:fall_damage_multiplier",
    "minecraft:flying_speed",
    "minecraft:follow_range",
    "minecraft:gravity",
    "minecraft:jump_strength",
    "minecraft:knockback_resistance",
    "minecraft:luck",
    "minecraft:max_absorption",
    "minecraft:max_health",
    "minecraft:mining_efficiency",
    "minecraft:movement_efficiency",
    "minecraft:movement_speed",
    "minecraft:oxygen_bonus",
    "minecraft:safe_fall_distance",
    "minecraft:scale",
    "minecraft:sneaking_speed",
    "minecraft:spawn_reinforcements",
    "minecraft:step_height",
    "minecraft:submerged_mining_speed",
    "minecraft:sweeping_damage_ratio",
    "minecraft:tempt_range",
    "minecraft:water_movement_efficiency",
    "minecraft:waypoint_transmit_range",
    "minecraft:waypoint_receive_range",
};

constexpr std::array<std::string_view, 50> kVanillaDamageTypeRegistryOrder = {
    "minecraft:arrow",
    "minecraft:bad_respawn_point",
    "minecraft:cactus",
    "minecraft:campfire",
    "minecraft:cramming",
    "minecraft:dragon_breath",
    "minecraft:drown",
    "minecraft:dry_out",
    "minecraft:ender_pearl",
    "minecraft:explosion",
    "minecraft:fall",
    "minecraft:falling_anvil",
    "minecraft:falling_block",
    "minecraft:falling_stalactite",
    "minecraft:fireball",
    "minecraft:fireworks",
    "minecraft:fly_into_wall",
    "minecraft:freeze",
    "minecraft:generic",
    "minecraft:generic_kill",
    "minecraft:hot_floor",
    "minecraft:in_fire",
    "minecraft:in_wall",
    "minecraft:indirect_magic",
    "minecraft:lava",
    "minecraft:lightning_bolt",
    "minecraft:mace_smash",
    "minecraft:magic",
    "minecraft:mob_attack",
    "minecraft:mob_attack_no_aggro",
    "minecraft:mob_projectile",
    "minecraft:on_fire",
    "minecraft:out_of_world",
    "minecraft:outside_border",
    "minecraft:player_attack",
    "minecraft:player_explosion",
    "minecraft:sonic_boom",
    "minecraft:spear",
    "minecraft:spit",
    "minecraft:stalagmite",
    "minecraft:starve",
    "minecraft:sting",
    "minecraft:sweet_berry_bush",
    "minecraft:thorns",
    "minecraft:thrown",
    "minecraft:trident",
    "minecraft:unattributed_fireball",
    "minecraft:wind_charge",
    "minecraft:wither",
    "minecraft:wither_skull",
};

std::string normalizeIdentifier(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  std::string out;
  out.reserve(10 + id.size());
  out.append("minecraft:");
  out.append(id);
  return out;
}

void writeComponentText(Writer &out, std::string_view text) {
  if (text.size() > std::numeric_limits<std::uint16_t>::max())
    throw ProtocolError("NBT string too long");
  out.u8(8); // TAG_String
  out.i16(static_cast<std::int16_t>(static_cast<std::uint16_t>(text.size())));
  out.raw({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
}

void writeComponentTag(Writer &out, const nbt::Tag &tag) {
  if (tag.isEnd()) {
    writeComponentText(out, "");
    return;
  }
  const std::vector<std::uint8_t> encoded = nbt::writeNetworkAny(tag);
  out.raw(encoded);
}

void writeOptionalNumberFormat(Writer &out, const ScoreNumberFormat &fmt) {
  if (fmt.kind == ScoreNumberFormat::Kind::None) {
    out.bool_(false);
    return;
  }
  out.bool_(true);
  switch (fmt.kind) {
  case ScoreNumberFormat::Kind::Blank:
    out.varInt(0); // BuiltInRegistries.NUMBER_FORMAT_TYPE: "blank" = 0
    break;
  case ScoreNumberFormat::Kind::Styled:
    out.varInt(1); // "styled" = 1
    if (fmt.payload.isCompound()) {
      const std::vector<std::uint8_t> encoded =
          nbt::writeNetworkAny(fmt.payload);
      out.raw(encoded);
    } else {
      out.u8(10); // Empty TAG_Compound
      out.u8(0);  // TAG_End
    }
    break;
  case ScoreNumberFormat::Kind::Fixed:
    out.varInt(2); // "fixed" = 2
    writeComponentTag(out, fmt.payload);
    break;
  case ScoreNumberFormat::Kind::None:
    break;
  }
}

int chatFormattingOrdinal(std::string_view colorName) noexcept {
  static constexpr std::array<std::string_view, 22> kNames = {
      "black",      "dark_blue",   "dark_green",   "dark_aqua",
      "dark_red",   "dark_purple", "gold",         "gray",
      "dark_gray",  "blue",        "green",        "aqua",
      "red",        "light_purple","yellow",       "white",
      "obfuscated", "bold",        "strikethrough","underline",
      "italic",     "reset",
  };
  for (std::size_t i = 0; i < kNames.size(); ++i) {
    if (colorName == kNames[i])
      return static_cast<int>(i);
  }
  return 21; // ChatFormatting.RESET
}

std::uint8_t encodeBossBarPropertiesByte(bool darkenScreen, bool playMusic,
                                          bool createWorldFog) noexcept {
  std::uint8_t flags = 0;
  if (darkenScreen)
    flags |= 0x01;
  if (playMusic)
    flags |= 0x02;
  if (createWorldFog)
    flags |= 0x04;
  return flags;
}

} // namespace

std::optional<int> attributeRegistryId(AttributeId id) noexcept {
  if (static_cast<std::size_t>(id) >=
      static_cast<std::size_t>(AttributeId::Count))
    return std::nullopt;
  return attributeRegistryIdByName(attributeDef(id).name);
}

std::optional<int> attributeRegistryIdByName(std::string_view name) noexcept {
  if (name.empty())
    return std::nullopt;
  const bool hasNamespace = name.find(':') != std::string_view::npos;
  for (std::size_t i = 0; i < kVanillaAttributeRegistryOrder.size(); ++i) {
    const std::string_view entry = kVanillaAttributeRegistryOrder[i];
    if (name == entry)
      return static_cast<int>(i);
    if (!hasNamespace && entry.substr(sizeof("minecraft:") - 1) == name)
      return static_cast<int>(i);
  }
  return std::nullopt;
}

bool isProtocolSyncableAttribute(AttributeId id) noexcept {
  if (static_cast<std::size_t>(id) >=
      static_cast<std::size_t>(AttributeId::Count))
    return false;
  if (attributeDef(id).syncable)
    return true;
  // Attributes.java marks these syncable in 26.1 even where tuff_core's local
  // AttributeDef::syncable only flags a subset.
  switch (id) {
  case AttributeId::Gravity:
  case AttributeId::BurningTime:
  case AttributeId::ExplosionKnockbackResistance:
  case AttributeId::FallDamageMultiplier:
  case AttributeId::OxygenBonus:
  case AttributeId::SafeFallDistance:
    return true;
  default:
    return false;
  }
}

Bytes encodeUpdateAttributes(int entityId,
                             std::span<const AttributeSnapshotEntry> entries,
                             const ProtocolData &protocol) {
  Writer out;
  out.varInt(entityId);
  out.varInt(static_cast<int>(entries.size()));
  for (const AttributeSnapshotEntry &entry : entries) {
    out.varInt(entry.registryId);
    out.f64(entry.baseValue);
    out.varInt(static_cast<int>(entry.modifiers.size()));
    for (const AttributeModifier &mod : entry.modifiers) {
      out.string(normalizeIdentifier(mod.id));
      out.f64(mod.amount);
      out.varInt(static_cast<int>(mod.operation));
    }
  }
  return frame(protocol.packet("play", "clientbound", "update_attributes"),
               out.data);
}

Bytes encodeLivingAttributes(const LivingEntity &entity,
                             const ProtocolData &protocol) {
  std::vector<AttributeSnapshotEntry> entries;
  const AttributeMap &map = entity.attributes();
  for (std::size_t i = 0; i < static_cast<std::size_t>(AttributeId::Count);
       ++i) {
    const auto attrId = static_cast<AttributeId>(i);
    if (!isProtocolSyncableAttribute(attrId))
      continue;
    const AttributeInstance *inst = map.getInstance(attrId);
    if (!inst)
      continue;
    const auto regId = attributeRegistryId(attrId);
    if (!regId)
      continue;
    entries.push_back(AttributeSnapshotEntry{
        *regId, inst->baseValue(), inst->getModifiers()});
  }
  std::sort(entries.begin(), entries.end(),
            [](const AttributeSnapshotEntry &a, const AttributeSnapshotEntry &b) {
              return a.registryId < b.registryId;
            });
  return encodeUpdateAttributes(entity.id, entries, protocol);
}

std::optional<Bytes> encodeDirtyLivingAttributesImpl(const LivingEntity &entity,
                                                     AttributeMap *mutableMap,
                                                     const ProtocolData &protocol) {
  std::vector<AttributeSnapshotEntry> entries;
  const AttributeMap &map = entity.attributes();
  for (std::size_t i = 0; i < static_cast<std::size_t>(AttributeId::Count);
       ++i) {
    const auto attrId = static_cast<AttributeId>(i);
    if (!isProtocolSyncableAttribute(attrId))
      continue;
    const AttributeInstance *inst = map.getInstance(attrId);
    if (!inst || !inst->isSyncDirty())
      continue;
    if (mutableMap) {
      if (AttributeInstance *mutInst = mutableMap->getInstance(attrId))
        mutInst->clearSyncDirty();
    }
    const auto regId = attributeRegistryId(attrId);
    if (!regId)
      continue;
    entries.push_back(AttributeSnapshotEntry{
        *regId, inst->baseValue(), inst->getModifiers()});
  }
  if (entries.empty())
    return std::nullopt;
  std::sort(entries.begin(), entries.end(),
            [](const AttributeSnapshotEntry &a, const AttributeSnapshotEntry &b) {
              return a.registryId < b.registryId;
            });
  return encodeUpdateAttributes(entity.id, entries, protocol);
}

std::optional<Bytes> encodeDirtyLivingAttributes(LivingEntity &entity,
                                                 const ProtocolData &protocol) {
  return encodeDirtyLivingAttributesImpl(entity, &entity.attributes(),
                                         protocol);
}

std::optional<Bytes>
encodeDirtyLivingAttributesSnapshot(const LivingEntity &entity,
                                    const ProtocolData &protocol) {
  return encodeDirtyLivingAttributesImpl(entity, nullptr, protocol);
}

Bytes encodeSetDisplayObjective(DisplaySlot slot,
                                std::string_view objectiveName,
                                const ProtocolData &protocol) {
  Writer out;
  out.varInt(static_cast<int>(slot));
  out.string(objectiveName);
  return frame(protocol.packet("play", "clientbound", "set_display_objective"),
               out.data);
}

Bytes encodeSetObjective(const Objective &objective,
                         ObjectivePacketMethod method,
                         const ProtocolData &protocol) {
  Writer out;
  out.string(objective.name);
  out.u8(static_cast<std::uint8_t>(method));
  if (method == ObjectivePacketMethod::Add ||
      method == ObjectivePacketMethod::Update) {
    writeComponentText(out, objective.effectiveDisplayName());
    out.varInt(static_cast<int>(objective.renderType));
    writeOptionalNumberFormat(out, objective.numberFormat);
  }
  return frame(protocol.packet("play", "clientbound", "set_objective"),
               out.data);
}

Bytes encodeSetPlayerTeamCreateOrUpdate(const PlayerTeam &team, bool create,
                                        const ProtocolData &protocol) {
  Writer out;
  out.string(team.name);
  out.u8(create ? static_cast<std::uint8_t>(TeamPacketMethod::Add)
                : static_cast<std::uint8_t>(TeamPacketMethod::Update));
  writeComponentText(out, team.effectiveDisplayName());
  std::uint8_t options = 0;
  if (team.allowFriendlyFire)
    options |= 0x01;
  if (team.canSeeFriendlyInvisibles)
    options |= 0x02;
  out.u8(options);
  out.varInt(static_cast<int>(team.nameTagVisibility));
  out.varInt(static_cast<int>(team.collisionRule));
  out.varInt(chatFormattingOrdinal(team.color));
  writeComponentText(out, team.prefix);
  writeComponentText(out, team.suffix);
  if (create) {
    out.varInt(static_cast<int>(team.players.size()));
    for (const std::string &member : team.players)
      out.string(member);
  }
  return frame(protocol.packet("play", "clientbound", "set_player_team"),
               out.data);
}

Bytes encodeSetPlayerTeamRemove(std::string_view teamName,
                                const ProtocolData &protocol) {
  Writer out;
  out.string(teamName);
  out.u8(static_cast<std::uint8_t>(TeamPacketMethod::Remove));
  return frame(protocol.packet("play", "clientbound", "set_player_team"),
               out.data);
}

Bytes encodeSetPlayerTeamMembership(std::string_view teamName,
                                    std::span<const std::string> entities,
                                    bool add, const ProtocolData &protocol) {
  Writer out;
  out.string(teamName);
  out.u8(add ? static_cast<std::uint8_t>(TeamPacketMethod::AddEntities)
             : static_cast<std::uint8_t>(TeamPacketMethod::RemoveEntities));
  out.varInt(static_cast<int>(entities.size()));
  for (const std::string &entityName : entities)
    out.string(entityName);
  return frame(protocol.packet("play", "clientbound", "set_player_team"),
               out.data);
}

Bytes encodeSetScore(std::string_view owner, std::string_view objectiveName,
                     const Score &score, const ProtocolData &protocol) {
  Writer out;
  out.string(owner);
  out.string(objectiveName);
  out.varInt(score.value);
  out.bool_(score.display.has_value());
  if (score.display.has_value())
    writeComponentText(out, *score.display);
  writeOptionalNumberFormat(out, score.numberFormat);
  return frame(protocol.packet("play", "clientbound", "set_score"), out.data);
}

Bytes encodeResetScore(std::string_view owner,
                       std::optional<std::string_view> objectiveName,
                       const ProtocolData &protocol) {
  Writer out;
  out.string(owner);
  out.bool_(objectiveName.has_value());
  if (objectiveName.has_value())
    out.string(*objectiveName);
  return frame(protocol.packet("play", "clientbound", "reset_score"), out.data);
}

std::vector<Bytes> encodeFullScoreboardSync(const Scoreboard &scoreboard,
                                            const ProtocolData &protocol) {
  std::vector<Bytes> packets;
  for (const PlayerTeam *team : scoreboard.listPlayerTeams()) {
    if (team)
      packets.push_back(encodeSetPlayerTeamCreateOrUpdate(*team, true, protocol));
  }
  std::set<std::string_view> syncedObjectives;
  for (std::size_t i = 0; i < static_cast<std::size_t>(DisplaySlot::Count);
       ++i) {
    const auto slot = static_cast<DisplaySlot>(i);
    const Objective *obj = scoreboard.getDisplayObjective(slot);
    if (!obj || syncedObjectives.contains(obj->name))
      continue;
    packets.push_back(
        encodeSetObjective(*obj, ObjectivePacketMethod::Add, protocol));
    for (std::size_t j = 0; j < static_cast<std::size_t>(DisplaySlot::Count);
         ++j) {
      const auto slot2 = static_cast<DisplaySlot>(j);
      if (scoreboard.getDisplayObjective(slot2) == obj)
        packets.push_back(encodeSetDisplayObjective(slot2, obj->name, protocol));
    }
    for (const auto &[holder, score] : scoreboard.listObjectiveScores(obj->name)) {
      if (score)
        packets.push_back(encodeSetScore(holder, obj->name, *score, protocol));
    }
    syncedObjectives.insert(obj->name);
  }
  return packets;
}

Bytes encodeInitializeBorder(const WorldBorder &border,
                             const ProtocolData &protocol) {
  Writer out;
  out.f64(border.centerX());
  out.f64(border.centerZ());
  out.f64(border.size());
  out.f64(border.lerpTarget());
  out.varLong(border.lerpTime());
  out.varInt(border.absoluteMaxSize());
  out.varInt(border.warningBlocks());
  out.varInt(border.warningTime());
  return frame(protocol.packet("play", "clientbound", "initialize_border"),
               out.data);
}

Bytes encodeSetBorderCenter(double centerX, double centerZ,
                            const ProtocolData &protocol) {
  Writer out;
  out.f64(centerX);
  out.f64(centerZ);
  return frame(protocol.packet("play", "clientbound", "set_border_center"),
               out.data);
}

Bytes encodeSetBorderLerpSize(double oldSize, double newSize,
                              std::int64_t lerpTime,
                              const ProtocolData &protocol) {
  Writer out;
  out.f64(oldSize);
  out.f64(newSize);
  out.varLong(lerpTime);
  return frame(protocol.packet("play", "clientbound", "set_border_lerp_size"),
               out.data);
}

Bytes encodeSetBorderSize(double size, const ProtocolData &protocol) {
  Writer out;
  out.f64(size);
  return frame(protocol.packet("play", "clientbound", "set_border_size"),
               out.data);
}

Bytes encodeSetBorderWarningDelay(int warningDelaySeconds,
                                  const ProtocolData &protocol) {
  Writer out;
  out.varInt(warningDelaySeconds);
  return frame(
      protocol.packet("play", "clientbound", "set_border_warning_delay"),
      out.data);
}

Bytes encodeSetBorderWarningDistance(int warningBlocks,
                                     const ProtocolData &protocol) {
  Writer out;
  out.varInt(warningBlocks);
  return frame(
      protocol.packet("play", "clientbound", "set_border_warning_distance"),
      out.data);
}

Bytes encodeBossEventAdd(const Uuid &id, const nbt::Tag &nameComponent,
                         float progress, BossBarColor color,
                         BossBarOverlay overlay, bool darkenScreen,
                         bool playMusic, bool createWorldFog,
                         const ProtocolData &protocol) {
  Writer out;
  out.raw(id);
  out.varInt(static_cast<int>(BossEventOperation::Add));
  writeComponentTag(out, nameComponent);
  out.f32(progress);
  out.varInt(static_cast<int>(color));
  out.varInt(static_cast<int>(overlay));
  out.u8(encodeBossBarPropertiesByte(darkenScreen, playMusic, createWorldFog));
  return frame(protocol.packet("play", "clientbound", "boss_event"), out.data);
}

Bytes encodeBossEventAdd(const CustomBossBar &bar,
                         const ProtocolData &protocol) {
  const nbt::Tag nameTag =
      bar.name.isEnd() ? nbt::Tag::makeString(bar.displayText) : bar.name;
  return encodeBossEventAdd(uuidFromWords(bar.uuidWords), nameTag,
                            bar.progress(), bar.color, bar.overlay,
                            bar.darkenScreen, bar.playMusic, bar.createWorldFog,
                            protocol);
}

Bytes encodeBossEventRemove(const Uuid &id, const ProtocolData &protocol) {
  Writer out;
  out.raw(id);
  out.varInt(static_cast<int>(BossEventOperation::Remove));
  return frame(protocol.packet("play", "clientbound", "boss_event"), out.data);
}

Bytes encodeBossEventUpdateProgress(const Uuid &id, float progress,
                                    const ProtocolData &protocol) {
  Writer out;
  out.raw(id);
  out.varInt(static_cast<int>(BossEventOperation::UpdateProgress));
  out.f32(progress);
  return frame(protocol.packet("play", "clientbound", "boss_event"), out.data);
}

Bytes encodeBossEventUpdateName(const Uuid &id, const nbt::Tag &nameComponent,
                                const ProtocolData &protocol) {
  Writer out;
  out.raw(id);
  out.varInt(static_cast<int>(BossEventOperation::UpdateName));
  writeComponentTag(out, nameComponent);
  return frame(protocol.packet("play", "clientbound", "boss_event"), out.data);
}

Bytes encodeBossEventUpdateStyle(const Uuid &id, BossBarColor color,
                                 BossBarOverlay overlay,
                                 const ProtocolData &protocol) {
  Writer out;
  out.raw(id);
  out.varInt(static_cast<int>(BossEventOperation::UpdateStyle));
  out.varInt(static_cast<int>(color));
  out.varInt(static_cast<int>(overlay));
  return frame(protocol.packet("play", "clientbound", "boss_event"), out.data);
}

Bytes encodeBossEventUpdateProperties(const Uuid &id, bool darkenScreen,
                                      bool playMusic, bool createWorldFog,
                                      const ProtocolData &protocol) {
  Writer out;
  out.raw(id);
  out.varInt(static_cast<int>(BossEventOperation::UpdateProperties));
  out.u8(encodeBossBarPropertiesByte(darkenScreen, playMusic, createWorldFog));
  return frame(protocol.packet("play", "clientbound", "boss_event"), out.data);
}

std::optional<int> damageTypeRegistryId(std::string_view damageTypeId) noexcept {
  if (damageTypeId.empty())
    return std::nullopt;
  const bool hasNamespace = damageTypeId.find(':') != std::string_view::npos;
  for (std::size_t i = 0; i < kVanillaDamageTypeRegistryOrder.size(); ++i) {
    const std::string_view entry = kVanillaDamageTypeRegistryOrder[i];
    if (damageTypeId == entry)
      return static_cast<int>(i);
    if (!hasNamespace && entry.substr(sizeof("minecraft:") - 1) == damageTypeId)
      return static_cast<int>(i);
  }
  return std::nullopt;
}

Bytes encodeDamageEventById(int entityId, int damageTypeId, int sourceCauseId,
                            int sourceDirectId,
                            std::optional<Vec3> sourcePosition,
                            const ProtocolData &protocol) {
  Writer out;
  out.varInt(entityId);
  out.varInt(damageTypeId);
  out.varInt(sourceCauseId >= 0 ? sourceCauseId + 1 : 0);
  out.varInt(sourceDirectId >= 0 ? sourceDirectId + 1 : 0);
  out.bool_(sourcePosition.has_value());
  if (sourcePosition.has_value()) {
    out.f64(sourcePosition->x);
    out.f64(sourcePosition->y);
    out.f64(sourcePosition->z);
  }
  return frame(protocol.packet("play", "clientbound", "damage_event"),
               out.data);
}

Bytes encodeDamageEvent(int entityId, std::string_view damageTypeId,
                        int sourceCauseId, int sourceDirectId,
                        std::optional<Vec3> sourcePosition,
                        const ProtocolData &protocol) {
  const auto id = damageTypeRegistryId(damageTypeId);
  if (!id)
    throw ProtocolError("unknown damage type: " + std::string(damageTypeId));
  return encodeDamageEventById(entityId, *id, sourceCauseId, sourceDirectId,
                               sourcePosition, protocol);
}

Bytes encodeSetEntityLink(int sourceEntityId, int destEntityId,
                          const ProtocolData &protocol) {
  Writer out;
  out.i32(sourceEntityId);
  out.i32(destEntityId);
  return frame(protocol.packet("play", "clientbound", "set_entity_link"),
               out.data);
}

Bytes encodeStopSound(std::optional<SoundSource> source,
                      std::optional<std::string_view> soundId,
                      const ProtocolData &protocol) {
  const bool hasSource = source.has_value();
  const bool hasSound = soundId.has_value() && !soundId->empty();
  std::uint8_t flags = 0;
  if (hasSource)
    flags |= 0x01;
  if (hasSound)
    flags |= 0x02;
  Writer out;
  out.u8(flags);
  if (hasSource)
    out.varInt(static_cast<int>(*source));
  if (hasSound)
    out.string(normalizeIdentifier(*soundId));
  return frame(protocol.packet("play", "clientbound", "stop_sound"), out.data);
}

Bytes encodeTabList(const nbt::Tag &headerComponent,
                    const nbt::Tag &footerComponent,
                    const ProtocolData &protocol) {
  Writer out;
  writeComponentTag(out, headerComponent);
  writeComponentTag(out, footerComponent);
  return frame(protocol.packet("play", "clientbound", "tab_list"), out.data);
}

Bytes encodeTabListText(std::string_view headerText,
                        std::string_view footerText,
                        const ProtocolData &protocol) {
  Writer out;
  writeComponentText(out, headerText);
  writeComponentText(out, footerText);
  return frame(protocol.packet("play", "clientbound", "tab_list"), out.data);
}

Bytes encodeSetSimulationDistance(int simulationDistance,
                                  const ProtocolData &protocol) {
  Writer out;
  out.varInt(simulationDistance);
  return frame(
      protocol.packet("play", "clientbound", "set_simulation_distance"),
      out.data);
}

Bytes encodeServerData(const nbt::Tag &motdComponent,
                       std::optional<std::span<const std::uint8_t>> iconBytes,
                       const ProtocolData &protocol) {
  Writer out;
  writeComponentTag(out, motdComponent);
  out.bool_(iconBytes.has_value());
  if (iconBytes.has_value()) {
    out.varInt(static_cast<int>(iconBytes->size()));
    out.raw(*iconBytes);
  }
  return frame(protocol.packet("play", "clientbound", "server_data"), out.data);
}

Bytes encodeServerDataText(
    std::string_view motdText,
    std::optional<std::span<const std::uint8_t>> iconBytes,
    const ProtocolData &protocol) {
  Writer out;
  writeComponentText(out, motdText);
  out.bool_(iconBytes.has_value());
  if (iconBytes.has_value()) {
    out.varInt(static_cast<int>(iconBytes->size()));
    out.raw(*iconBytes);
  }
  return frame(protocol.packet("play", "clientbound", "server_data"), out.data);
}

} // namespace tuff::net
