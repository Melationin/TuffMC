#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/random_sequences.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;
using namespace tuff::command;

namespace {

void require(bool condition, const std::string &msg) {
  if (!condition)
    throw std::runtime_error(msg);
}

bool hasMessageKey(const Source &src, std::string_view key) {
  for (const auto &m : src.messages) {
    if (m.key == key)
      return true;
  }
  return false;
}

const Message &findMessage(const Source &src, std::string_view key) {
  for (const auto &m : src.messages) {
    if (m.key == key)
      return m;
  }
  throw std::runtime_error("missing message key: " + std::string(key));
}

int runCmd(const Dispatcher &d, Source &src, const Context &ctx,
           const std::string &cmd) {
  src.messages.clear();
  src.hadFailure = false;
  return d.run(cmd, src, ctx);
}

Bytes extractPayloadAndCheckId(Bytes frameBytes, int expectedPacketId) {
  auto body = popFrame(frameBytes);
  require(body.has_value() && frameBytes.empty(),
          "expected exactly one valid framed packet");
  Reader r(*body);
  const int pid = r.varInt();
  require(pid == expectedPacketId,
          "packet id mismatch: got " + std::to_string(pid) + ", expected " +
              std::to_string(expectedPacketId));
  auto rest = r.raw(r.remaining());
  return Bytes(rest.begin(), rest.end());
}

void testAttributesSyncPackets(const ProtocolData &protocol) {
  const int expectedPid =
      protocol.packet("play", "clientbound", "update_attributes");

  // 1. Explicit encodeUpdateAttributes
  std::vector<AttributeSnapshotEntry> entries;
  entries.push_back(AttributeSnapshotEntry{
      *attributeRegistryId(AttributeId::MaxHealth),
      20.0,
      {AttributeModifier{"minecraft:health_boost", 4.0, AttributeOp::AddValue,
                         true},
       AttributeModifier{"custom:multiplier", 0.5,
                         AttributeOp::AddMultipliedTotal, false}}});
  const Bytes pkt = encodeUpdateAttributes(42, entries, protocol);
  const Bytes payload = extractPayloadAndCheckId(pkt, expectedPid);
  Reader r(payload);
  require(r.varInt() == 42, "entityId mismatch");
  require(r.varInt() == 1, "attribute count mismatch");
  require(r.varInt() == 19, "minecraft:max_health registry ID must be 19");
  require(std::abs(r.f64() - 20.0) < 1e-9, "base value mismatch");
  require(r.varInt() == 2, "modifier count mismatch");
  require(r.string() == "minecraft:health_boost", "mod0 id mismatch");
  require(std::abs(r.f64() - 4.0) < 1e-9, "mod0 amount mismatch");
  require(r.varInt() == 0, "mod0 op mismatch");
  require(r.string() == "custom:multiplier", "mod1 id mismatch");
  require(std::abs(r.f64() - 0.5) < 1e-9, "mod1 amount mismatch");
  require(r.varInt() == 2, "mod1 op mismatch");
  require(r.empty(), "trailing bytes in update_attributes");

  // 2. LivingEntity / ServerPlayer helper covering MaxHealth, MovementSpeed,
  // AttackSpeed, Scale, StepHeight, Gravity, BlockInteractionRange, Armor,
  // ArmorToughness, JumpStrength
  World world;
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "AttrTest");
  player->id = 77;
  // Clear initial dirty flags, then mutate specific attributes including Gravity.
  (void)encodeDirtyLivingAttributes(*player, protocol);
  require(!encodeDirtyLivingAttributes(*player, protocol).has_value(),
          "dirty attributes must be empty after draining");

  player->attributes().ensure(AttributeId::Gravity).setBaseValue(0.04);
  player->attributes().ensure(AttributeId::Scale).setBaseValue(1.5);
  player->attributes().ensure(AttributeId::MaxHealth).addPermanentModifier(
      AttributeModifier{"test:vitality", 6.0, AttributeOp::AddValue, true});
  const auto dirtyOpt = encodeDirtyLivingAttributes(*player, protocol);
  require(dirtyOpt.has_value(), "mutated attributes must be dirty");
  const Bytes dirtyPayload = extractPayloadAndCheckId(*dirtyOpt, expectedPid);
  Reader dr(dirtyPayload);
  require(dr.varInt() == 77, "dirty packet entityId");
  const int dirtyCount = dr.varInt();
  require(dirtyCount == 3, "expected 3 dirty syncable attributes");
  std::set<int> dirtyRegIds;
  for (int i = 0; i < dirtyCount; ++i) {
    const int regId = dr.varInt();
    dirtyRegIds.insert(regId);
    (void)dr.f64();
    const int modCount = dr.varInt();
    for (int j = 0; j < modCount; ++j) {
      (void)dr.string();
      (void)dr.f64();
      (void)dr.varInt();
    }
  }
  require(dr.empty(), "trailing bytes in dirty attributes packet");
  require(dirtyRegIds.contains(*attributeRegistryId(AttributeId::Gravity)),
          "Gravity must be synced");
  require(dirtyRegIds.contains(*attributeRegistryId(AttributeId::Scale)),
          "Scale must be synced");
  require(dirtyRegIds.contains(*attributeRegistryId(AttributeId::MaxHealth)),
          "MaxHealth must be synced");

  // Full living attributes snapshot must contain all key syncable attributes.
  const Bytes fullPkt = encodeLivingAttributes(*player, protocol);
  const Bytes fullPayload = extractPayloadAndCheckId(fullPkt, expectedPid);
  Reader fr(fullPayload);
  require(fr.varInt() == 77, "full packet entityId");
  const int fullCount = fr.varInt();
  std::set<int> fullRegIds;
  for (int i = 0; i < fullCount; ++i) {
    fullRegIds.insert(fr.varInt());
    (void)fr.f64();
    const int mc = fr.varInt();
    for (int j = 0; j < mc; ++j) {
      (void)fr.string();
      (void)fr.f64();
      (void)fr.varInt();
    }
  }
  require(fr.empty(), "trailing bytes in full attributes packet");
  for (AttributeId id : {AttributeId::MaxHealth, AttributeId::MovementSpeed,
                         AttributeId::AttackSpeed, AttributeId::Scale,
                         AttributeId::StepHeight, AttributeId::Gravity,
                         AttributeId::BlockInteractionRange, AttributeId::Armor,
                         AttributeId::ArmorToughness, AttributeId::JumpStrength}) {
    require(fullRegIds.contains(*attributeRegistryId(id)),
            "missing expected attribute in encodeLivingAttributes");
  }
}

void testScoreboardAndTeamPackets(const ProtocolData &protocol) {
  Scoreboard sb;
  Objective *kills =
      sb.addObjective("kills", "dummy", "Player Kills", ScoreRenderType::Hearts,
                      false, ScoreNumberFormat{ScoreNumberFormat::Kind::Blank, {}});
  require(kills != nullptr, "addObjective kills failed");
  Score *s = sb.getOrCreatePlayerScore("Alice", "kills");
  require(s != nullptr, "getOrCreatePlayerScore failed");
  s->value = 12;
  s->display = "12 pts";
  nbt::Tag styled = nbt::Tag::makeCompound();
  styled.put("color", nbt::Tag::makeString("gold"));
  s->numberFormat = {ScoreNumberFormat::Kind::Styled, styled};
  sb.setDisplayObjective(DisplaySlot::Sidebar, "kills");

  PlayerTeam *team = sb.addPlayerTeam("red");
  require(team != nullptr, "addPlayerTeam failed");
  team->displayName = "Red Team";
  team->prefix = "[R] ";
  team->suffix = "!";
  team->allowFriendlyFire = false;
  team->canSeeFriendlyInvisibles = true;
  team->nameTagVisibility = TeamVisibility::HideForOtherTeams;
  team->collisionRule = TeamCollisionRule::PushOwnTeam;
  team->color = "red";
  require(sb.addPlayerToTeam("Alice", "red"), "addPlayerToTeam failed");

  // 1. set_display_objective
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetDisplayObjective(DisplaySlot::Sidebar, "kills", protocol),
        protocol.packet("play", "clientbound", "set_display_objective"));
    Reader r(payload);
    require(r.varInt() == static_cast<int>(DisplaySlot::Sidebar), "slot");
    require(r.string() == "kills", "objective name");
    require(r.empty(), "trailing bytes");
  }

  // 2. set_objective (Add, Update, Remove)
  {
    const int pid = protocol.packet("play", "clientbound", "set_objective");
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetObjective(*kills, ObjectivePacketMethod::Add, protocol), pid);
      Reader r(payload);
      require(r.string() == "kills", "obj name");
      require(r.u8() == 0, "method ADD");
      std::size_t consumed = 0;
      const nbt::Tag comp =
          nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
      r.pos += consumed;
      require(comp.isString() && comp.asStringView() == "Player Kills",
              "objective display name");
      require(r.varInt() == static_cast<int>(ScoreRenderType::Hearts),
              "add renderType");
      require(r.bool_() == true, "add numberFormat present");
      require(r.varInt() == 0, "add Blank number format ID = 0");
      require(r.empty(), "trailing bytes in set_objective add");
    }
    // Cleanly decode with offset tracking using Reader::raw + consumed:
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetObjective(*kills, ObjectivePacketMethod::Update, protocol),
          pid);
      Reader r(payload);
      require(r.string() == "kills", "obj name update");
      require(r.u8() == 2, "method CHANGE");
      std::size_t consumed = 0;
      const auto span = r.data.subspan(r.pos);
      const nbt::Tag comp = nbt::readNetworkAny(span, &consumed);
      r.pos += consumed;
      require(comp.isString() && comp.asStringView() == "Player Kills",
              "update display name");
      require(r.varInt() == static_cast<int>(ScoreRenderType::Hearts),
              "renderType");
      require(r.bool_() == true, "numberFormat present");
      require(r.varInt() == 0, "Blank number format ID = 0");
      require(r.empty(), "trailing bytes in set_objective update");
    }
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetObjective(*kills, ObjectivePacketMethod::Remove, protocol),
          pid);
      Reader r(payload);
      require(r.string() == "kills", "obj name remove");
      require(r.u8() == 1, "method REMOVE");
      require(r.empty(), "remove has no extra fields");
    }
  }

  // 3. set_player_team (Create, Update, Remove, AddEntities, RemoveEntities)
  {
    const int pid = protocol.packet("play", "clientbound", "set_player_team");
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetPlayerTeamCreateOrUpdate(*team, true, protocol), pid);
      Reader r(payload);
      require(r.string() == "red", "team name");
      require(r.u8() == 0, "method ADD");
      std::size_t consumed = 0;
      const nbt::Tag dn = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
      r.pos += consumed;
      require(dn.isString() && dn.asStringView() == "Red Team", "team display");
      require(r.u8() == 0x02, "options bitmask");
      require(r.varInt() == static_cast<int>(TeamVisibility::HideForOtherTeams),
              "nametag visibility");
      require(r.varInt() == static_cast<int>(TeamCollisionRule::PushOwnTeam),
              "collision rule");
      require(r.varInt() == 12, "ChatFormatting.RED ordinal = 12");
      const nbt::Tag pfx = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
      r.pos += consumed;
      require(pfx.isString() && pfx.asStringView() == "[R] ", "prefix");
      const nbt::Tag sfx = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
      r.pos += consumed;
      require(sfx.isString() && sfx.asStringView() == "!", "suffix");
      require(r.varInt() == 1, "player count");
      require(r.string() == "Alice", "player name");
      require(r.empty(), "trailing bytes in team ADD");
    }
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetPlayerTeamCreateOrUpdate(*team, false, protocol), pid);
      Reader r(payload);
      require(r.string() == "red", "team name update");
      require(r.u8() == 2, "method CHANGE");
    }
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetPlayerTeamRemove("red", protocol), pid);
      Reader r(payload);
      require(r.string() == "red", "team name remove");
      require(r.u8() == 1, "method REMOVE");
      require(r.empty(), "trailing bytes in team REMOVE");
    }
    {
      const std::vector<std::string> entities = {"Bob", "Charlie"};
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetPlayerTeamMembership("red", entities, true, protocol), pid);
      Reader r(payload);
      require(r.string() == "red", "team name join");
      require(r.u8() == 3, "method JOIN");
      require(r.varInt() == 2, "join count");
      require(r.string() == "Bob", "join 0");
      require(r.string() == "Charlie", "join 1");
      require(r.empty(), "trailing bytes in team JOIN");
    }
    {
      const std::vector<std::string> entities = {"Bob"};
      const Bytes payload = extractPayloadAndCheckId(
          encodeSetPlayerTeamMembership("red", entities, false, protocol), pid);
      Reader r(payload);
      require(r.string() == "red", "team name leave");
      require(r.u8() == 4, "method LEAVE");
      require(r.varInt() == 1, "leave count");
      require(r.string() == "Bob", "leave 0");
      require(r.empty(), "trailing bytes in team LEAVE");
    }
  }

  // 4. set_score & reset_score
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetScore("Alice", "kills", *s, protocol),
        protocol.packet("play", "clientbound", "set_score"));
    Reader r(payload);
    require(r.string() == "Alice", "score owner");
    require(r.string() == "kills", "score objective");
    require(r.varInt() == 12, "score value");
    require(r.bool_() == true, "display present");
    std::size_t consumed = 0;
    const nbt::Tag disp = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
    r.pos += consumed;
    require(disp.isString() && disp.asStringView() == "12 pts", "score display");
    require(r.bool_() == true, "numberFormat present");
    require(r.varInt() == 1, "Styled number format ID = 1");
    const nbt::Tag fmtTag =
        nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
    r.pos += consumed;
    require(fmtTag.isCompound() && fmtTag.get("color")->asStringView() == "gold",
            "styled compound");
    require(r.empty(), "trailing bytes in set_score");
  }
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeResetScore("Alice", std::string_view("kills"), protocol),
        protocol.packet("play", "clientbound", "reset_score"));
    Reader r(payload);
    require(r.string() == "Alice", "reset owner");
    require(r.bool_() == true, "has objective");
    require(r.string() == "kills", "reset objective");
    require(r.empty(), "trailing bytes in reset_score");
  }
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeResetScore("Alice", std::nullopt, protocol),
        protocol.packet("play", "clientbound", "reset_score"));
    Reader r(payload);
    require(r.string() == "Alice", "reset all owner");
    require(r.bool_() == false, "null objective");
    require(r.empty(), "trailing bytes in reset_score null");
  }

  // 5. encodeFullScoreboardSync
  {
    const std::vector<Bytes> sync = encodeFullScoreboardSync(sb, protocol);
    // 1 team + 1 objective + 1 display slot + 1 score = 4 packets
    require(sync.size() == 4, "expected 4 packets in full scoreboard sync");
    (void)extractPayloadAndCheckId(
        sync[0], protocol.packet("play", "clientbound", "set_player_team"));
    (void)extractPayloadAndCheckId(
        sync[1], protocol.packet("play", "clientbound", "set_objective"));
    (void)extractPayloadAndCheckId(
        sync[2], protocol.packet("play", "clientbound", "set_display_objective"));
    (void)extractPayloadAndCheckId(
        sync[3], protocol.packet("play", "clientbound", "set_score"));
  }
}

void testWorldBorderPackets(const ProtocolData &protocol) {
  WorldBorder border;
  border.setCenter(12.5, -34.25);
  border.setAbsoluteMaxSize(29999984);
  border.setWarningBlocks(10);
  border.setWarningTime(15);
  border.lerpSizeBetween(100.0, 200.0, 500, 0);

  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeInitializeBorder(border, protocol),
        protocol.packet("play", "clientbound", "initialize_border"));
    Reader r(payload);
    require(std::abs(r.f64() - 12.5) < 1e-9, "centerX");
    require(std::abs(r.f64() - (-34.25)) < 1e-9, "centerZ");
    require(std::abs(r.f64() - 100.0) < 1e-9, "oldSize");
    require(std::abs(r.f64() - 200.0) < 1e-9, "newSize");
    require(r.varLong() == 500, "lerpTime");
    require(r.varInt() == 29999984, "absoluteMaxSize");
    require(r.varInt() == 10, "warningBlocks");
    require(r.varInt() == 15, "warningTime");
    require(r.empty(), "trailing bytes in initialize_border");
  }
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetBorderCenter(1.0, 2.0, protocol),
        protocol.packet("play", "clientbound", "set_border_center"));
    Reader r(payload);
    require(std::abs(r.f64() - 1.0) < 1e-9 && std::abs(r.f64() - 2.0) < 1e-9 &&
                r.empty(),
            "set_border_center");
  }
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetBorderLerpSize(50.0, 150.0, 200, protocol),
        protocol.packet("play", "clientbound", "set_border_lerp_size"));
    Reader r(payload);
    require(std::abs(r.f64() - 50.0) < 1e-9 &&
                std::abs(r.f64() - 150.0) < 1e-9 && r.varLong() == 200 &&
                r.empty(),
            "set_border_lerp_size");
  }
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetBorderSize(256.0, protocol),
        protocol.packet("play", "clientbound", "set_border_size"));
    Reader r(payload);
    require(std::abs(r.f64() - 256.0) < 1e-9 && r.empty(), "set_border_size");
  }
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetBorderWarningDelay(20, protocol),
        protocol.packet("play", "clientbound", "set_border_warning_delay"));
    Reader r(payload);
    require(r.varInt() == 20 && r.empty(), "set_border_warning_delay");
  }
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetBorderWarningDistance(8, protocol),
        protocol.packet("play", "clientbound", "set_border_warning_distance"));
    Reader r(payload);
    require(r.varInt() == 8 && r.empty(), "set_border_warning_distance");
  }
}

void testBossBarAndMiscSyncPackets(const ProtocolData &protocol) {
  const Uuid id = offlineUuid("BossBar1");
  const int bossPid = protocol.packet("play", "clientbound", "boss_event");

  // BossEvent: Add
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeBossEventAdd(id, nbt::Tag::makeString("Ender Boss"), 0.75f,
                           BossBarColor::Purple, BossBarOverlay::Notched10,
                           true, false, true, protocol),
        bossPid);
    Reader r(payload);
    auto u = r.raw(16);
    require(std::equal(u.begin(), u.end(), id.begin(), id.end()), "boss uuid");
    require(r.varInt() == 0, "op ADD");
    std::size_t consumed = 0;
    const nbt::Tag name = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
    r.pos += consumed;
    require(name.isString() && name.asStringView() == "Ender Boss", "boss name");
    require(std::abs(r.f32() - 0.75f) < 1e-6f, "boss progress");
    require(r.varInt() == 5, "BossBarColor::Purple = 5");
    require(r.varInt() == 2, "BossBarOverlay::Notched10 = 2");
    require(r.u8() == 0x05, "flags darken|fog = 5");
    require(r.empty(), "trailing bytes in boss_event ADD");
  }
  // BossEvent: Remove
  {
    const Bytes payload =
        extractPayloadAndCheckId(encodeBossEventRemove(id, protocol), bossPid);
    Reader r(payload);
    (void)r.raw(16);
    require(r.varInt() == 1 && r.empty(), "boss_event REMOVE");
  }
  // BossEvent: UpdateProgress
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeBossEventUpdateProgress(id, 0.25f, protocol), bossPid);
    Reader r(payload);
    (void)r.raw(16);
    require(r.varInt() == 2 && std::abs(r.f32() - 0.25f) < 1e-6f && r.empty(),
            "boss_event UPDATE_PROGRESS");
  }
  // BossEvent: UpdateName
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeBossEventUpdateName(id, nbt::Tag::makeString("Phase 2"), protocol),
        bossPid);
    Reader r(payload);
    (void)r.raw(16);
    require(r.varInt() == 3, "boss_event UPDATE_NAME");
    std::size_t consumed = 0;
    const nbt::Tag n = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
    r.pos += consumed;
    require(n.isString() && n.asStringView() == "Phase 2" && r.empty(),
            "boss_event UPDATE_NAME payload");
  }
  // BossEvent: UpdateStyle
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeBossEventUpdateStyle(id, BossBarColor::Red,
                                   BossBarOverlay::Notched20, protocol),
        bossPid);
    Reader r(payload);
    (void)r.raw(16);
    require(r.varInt() == 4 && r.varInt() == 2 && r.varInt() == 4 && r.empty(),
            "boss_event UPDATE_STYLE");
  }
  // BossEvent: UpdateProperties
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeBossEventUpdateProperties(id, false, true, false, protocol),
        bossPid);
    Reader r(payload);
    (void)r.raw(16);
    require(r.varInt() == 5 && r.u8() == 0x02 && r.empty(),
            "boss_event UPDATE_PROPERTIES");
  }

  // damage_event
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeDamageEvent(11, "minecraft:player_attack", 5, -1,
                          Vec3{1.5, 64.0, -2.5}, protocol),
        protocol.packet("play", "clientbound", "damage_event"));
    Reader r(payload);
    require(r.varInt() == 11, "damage entityId");
    require(r.varInt() == *damageTypeRegistryId("minecraft:player_attack"),
            "damage type id");
    require(r.varInt() == 6, "causeId + 1 = 6");
    require(r.varInt() == 0, "absent directId = 0");
    require(r.bool_() == true, "has source pos");
    require(std::abs(r.f64() - 1.5) < 1e-9 &&
                std::abs(r.f64() - 64.0) < 1e-9 &&
                std::abs(r.f64() - (-2.5)) < 1e-9 && r.empty(),
            "damage source pos");
  }

  // set_entity_link (leash + unleash)
  {
    const int pid = protocol.packet("play", "clientbound", "set_entity_link");
    const Bytes p1 =
        extractPayloadAndCheckId(encodeSetEntityLink(101, 202, protocol), pid);
    Reader r1(p1);
    require(r1.i32() == 101 && r1.i32() == 202 && r1.empty(), "leash link");
    const Bytes p2 =
        extractPayloadAndCheckId(encodeSetEntityLink(101, 0, protocol), pid);
    Reader r2(p2);
    require(r2.i32() == 101 && r2.i32() == 0 && r2.empty(), "unleash link");
  }

  // stop_sound (all 4 combinations)
  {
    const int pid = protocol.packet("play", "clientbound", "stop_sound");
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeStopSound(std::nullopt, std::nullopt, protocol), pid);
      Reader r(payload);
      require(r.u8() == 0 && r.empty(), "stop_sound none");
    }
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeStopSound(SoundSource::Players, std::nullopt, protocol), pid);
      Reader r(payload);
      require(r.u8() == 1 && r.varInt() == 7 && r.empty(),
              "stop_sound source only");
    }
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeStopSound(std::nullopt, "entity.pig.ambient", protocol), pid);
      Reader r(payload);
      require(r.u8() == 2 && r.string() == "minecraft:entity.pig.ambient" &&
                  r.empty(),
              "stop_sound sound only");
    }
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeStopSound(SoundSource::Hostile, "minecraft:entity.zombie.hurt",
                          protocol),
          pid);
      Reader r(payload);
      require(r.u8() == 3 && r.varInt() == 5 &&
                  r.string() == "minecraft:entity.zombie.hurt" && r.empty(),
              "stop_sound both");
    }
  }

  // tab_list
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeTabListText("Header", "Footer", protocol),
        protocol.packet("play", "clientbound", "tab_list"));
    Reader r(payload);
    std::size_t consumed = 0;
    const nbt::Tag h = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
    r.pos += consumed;
    const nbt::Tag f = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
    r.pos += consumed;
    require(h.isString() && h.asStringView() == "Header", "tab header");
    require(f.isString() && f.asStringView() == "Footer", "tab footer");
    require(r.empty(), "trailing bytes in tab_list");
  }

  // set_simulation_distance
  {
    const Bytes payload = extractPayloadAndCheckId(
        encodeSetSimulationDistance(10, protocol),
        protocol.packet("play", "clientbound", "set_simulation_distance"));
    Reader r(payload);
    require(r.varInt() == 10 && r.empty(), "simulation distance");
  }

  // server_data (with and without favicon)
  {
    const int pid = protocol.packet("play", "clientbound", "server_data");
    {
      const Bytes payload = extractPayloadAndCheckId(
          encodeServerDataText("TuffMC 26.1", std::nullopt, protocol), pid);
      Reader r(payload);
      std::size_t consumed = 0;
      const nbt::Tag motd =
          nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
      r.pos += consumed;
      require(motd.isString() && motd.asStringView() == "TuffMC 26.1", "motd");
      require(r.bool_() == false && r.empty(), "server_data no icon");
    }
    {
      const std::array<std::uint8_t, 4> icon = {0x89, 0x50, 0x4E, 0x47};
      const Bytes payload = extractPayloadAndCheckId(
          encodeServerDataText("With Icon", icon, protocol), pid);
      Reader r(payload);
      std::size_t consumed = 0;
      const nbt::Tag motd =
          nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
      r.pos += consumed;
      require(motd.isString() && motd.asStringView() == "With Icon", "motd2");
      require(r.bool_() == true && r.varInt() == 4, "icon len");
      auto bytes = r.raw(4);
      require(std::equal(bytes.begin(), bytes.end(), icon.begin(), icon.end()) &&
                  r.empty(),
              "server_data with icon");
    }
  }
}

void testSavedDataLegacyMigration(const std::filesystem::path &scratch) {
  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
  std::filesystem::create_directories(scratch / "data" / "minecraft");

  // 1. Legacy 1.21 (DataVersion 3953) world_border.dat
  {
    const auto borderPath =
        scratch / "data" / "minecraft" / "world_border.dat";
    nbt::RootTag legacy;
    legacy.value = nbt::Tag::makeCompound();
    legacy.value.put("DataVersion", nbt::Tag::makeInt(3953));
    nbt::Tag data = nbt::Tag::makeCompound();
    data.put("BorderCenterX", nbt::Tag::makeDouble(128.0));
    data.put("BorderCenterZ", nbt::Tag::makeDouble(-64.0));
    data.put("BorderSize", nbt::Tag::makeDouble(512.0));
    data.put("BorderWarningBlocks", nbt::Tag::makeInt(12));
    legacy.value.put("data", std::move(data));
    saved_data::writeGzipNbtAtomic(borderPath, legacy);

    WorldBorder border = WorldBorder::load(borderPath);
    require(std::abs(border.centerX() - 128.0) < 1e-9 &&
                std::abs(border.centerZ() - (-64.0)) < 1e-9,
            "legacy world_border center must load");
    require(std::abs(border.size() - 512.0) < 1e-9 &&
                border.warningBlocks() == 12,
            "legacy world_border size/warning must load");
  }

  // 2. Legacy 1.21 (DataVersion 3953) raids.dat
  {
    const auto raidsPath = scratch / "data" / "minecraft" / "raids.dat";
    nbt::RootTag legacy;
    legacy.value = nbt::Tag::makeCompound();
    legacy.value.put("DataVersion", nbt::Tag::makeInt(3953));
    nbt::Tag data = nbt::Tag::makeCompound();
    data.put("NextAvailableID", nbt::Tag::makeInt(7));
    data.put("Tick", nbt::Tag::makeInt(42));
    nbt::Tag raidEntry = nbt::Tag::makeCompound();
    raidEntry.put("Id", nbt::Tag::makeInt(7));
    raidEntry.put("Started", nbt::Tag::makeByte(1));
    raidEntry.put("Active", nbt::Tag::makeByte(1));
    raidEntry.put("BadOmenLevel", nbt::Tag::makeInt(2));
    raidEntry.put("CX", nbt::Tag::makeInt(100));
    raidEntry.put("CY", nbt::Tag::makeInt(64));
    raidEntry.put("CZ", nbt::Tag::makeInt(-20));
    data.put("Raids", nbt::Tag::makeList(10, {std::move(raidEntry)}));
    legacy.value.put("data", std::move(data));
    saved_data::writeGzipNbtAtomic(raidsPath, legacy);

    Raids raids;
    require(raids.loadFile(raidsPath), "legacy raids.dat must load");
    const Raid *r7 = raids.get(7);
    require(r7 != nullptr && r7->isStarted() && r7->raidOmenLevel() == 2 &&
                r7->center() == (Pos{100, 64, -20}),
            "legacy raid entry fields must survive migration");
  }

  // 3. Legacy 1.21 (DataVersion 3953) random_sequences.dat
  {
    const auto seqPath =
        scratch / "data" / "minecraft" / "random_sequences.dat";
    nbt::RootTag legacy;
    legacy.value = nbt::Tag::makeCompound();
    legacy.value.put("DataVersion", nbt::Tag::makeInt(3953));
    nbt::Tag data = nbt::Tag::makeCompound();
    data.put("salt", nbt::Tag::makeInt(99));
    data.put("sequences", nbt::Tag::makeCompound());
    legacy.value.put("data", std::move(data));
    saved_data::writeGzipNbtAtomic(seqPath, legacy);

    RandomSequences seqs = RandomSequences::load(seqPath);
    require(seqs.salt() == 99, "legacy random_sequences salt must load");
  }

  // 4. Future DataVersion 99999 MUST still be rejected!
  {
    const auto futurePath =
        scratch / "data" / "minecraft" / "future_border.dat";
    nbt::RootTag future;
    future.value = nbt::Tag::makeCompound();
    future.value.put("DataVersion", nbt::Tag::makeInt(99999));
    future.value.put("data", nbt::Tag::makeCompound());
    saved_data::writeGzipNbtAtomic(futurePath, future);

    bool rejected = false;
    try {
      (void)WorldBorder::load(futurePath);
    } catch (const nbt::Error &) {
      rejected = true;
    }
    require(rejected, "future DataVersion 99999 must throw nbt::Error");
  }

  std::filesystem::remove_all(scratch, ignored);
}

void testVanillaCommands(const Dispatcher &d, const ProtocolData &protocol) {
  World world;
  world.loadChunk(0, 0);
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{4.5, 65.0, -3.5}, "Alice");
  auto bob =
      std::make_shared<ServerPlayer>(world, Vec3{10.0, 65.0, 10.0}, "Bob");
  world.addEntity(alice);
  world.addEntity(bob);

  auto droppedItem = std::make_shared<ItemEntity>(
      world, Vec3{1.0, 65.0, 1.0},
      ItemStack(itemByName("minecraft:diamond"), 1), Vec3{});
  world.addEntity(droppedItem);

  std::vector<SystemChatBroadcast> sysChats;
  world.observers().systemChatObserver = [&](const SystemChatBroadcast &sc) {
    sysChats.push_back(sc);
  };

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  ctx.dispatcher = &d;
  std::vector<std::string> chatLog;
  ctx.broadcastChat = [&](std::string_view msg) {
    chatLog.emplace_back(msg);
  };

  Source admin;
  admin.permissionLevel = 2;
  admin.name = "Admin";
  admin.world = &world;
  admin.position = {4.5, 65.0, -3.5};
  admin.entity = alice.get();

  // /attribute
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health base set 30.0") == 1,
          "/attribute base set");
  require(std::abs(alice->maxHealth() - 30.0f) < 1e-5f,
          "Alice maxHealth must be 30");
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health base get 2") == 60,
          "/attribute base get scaled");
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health modifier add "
                 "test:bonus 10.0 add_value") == 1,
          "/attribute modifier add");
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health modifier add "
                 "test:bonus 10.0 add_value") == 0 &&
              hasMessageKey(admin,
                            "commands.attribute.failed.modifier_already_present"),
          "duplicate attribute modifier must fail");
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health modifier value get "
                 "test:bonus") == 10,
          "/attribute modifier value get");
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health get") == 40,
          "/attribute get");
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health modifier remove "
                 "test:bonus") == 1,
          "/attribute modifier remove");
  require(runCmd(d, admin, ctx,
                 "attribute Alice minecraft:max_health base reset") == 1,
          "/attribute base reset");
  require(std::abs(alice->maxHealth() - 20.0f) < 1e-5f,
          "Alice maxHealth reset to 20");
  require(runCmd(d, admin, ctx,
                 "attribute @e[type=minecraft:item,limit=1] "
                 "minecraft:max_health get") == 0 &&
              hasMessageKey(admin, "commands.attribute.failed.entity"),
          "non-living entity must fail /attribute");

  // /bossbar
  require(runCmd(d, admin, ctx, "bossbar add test:raid \"Raid Bar\"") == 1,
          "/bossbar add");
  require(runCmd(d, admin, ctx, "bossbar list") == 1 &&
              hasMessageKey(admin, "commands.bossbar.list.bars.some"),
          "/bossbar list");
  require(runCmd(d, admin, ctx, "bossbar set test:raid color red") == 0 &&
              !admin.hadFailure,
          "/bossbar set color");
  require(runCmd(d, admin, ctx, "bossbar set test:raid style notched_10") == 0 &&
              !admin.hadFailure,
          "/bossbar set style");
  require(runCmd(d, admin, ctx, "bossbar set test:raid max 200") == 200,
          "/bossbar set max");
  require(runCmd(d, admin, ctx, "bossbar set test:raid value 50") == 50,
          "/bossbar set value");
  require(runCmd(d, admin, ctx, "bossbar set test:raid visible false") == 0 &&
              !admin.hadFailure,
          "/bossbar set visible");
  require(runCmd(d, admin, ctx, "bossbar set test:raid players @a") == 2,
          "/bossbar set players");
  require(runCmd(d, admin, ctx, "bossbar get test:raid value") == 50,
          "/bossbar get value");
  require(runCmd(d, admin, ctx, "bossbar get test:raid max") == 200,
          "/bossbar get max");
  require(runCmd(d, admin, ctx, "bossbar get test:raid visible") == 0 &&
              hasMessageKey(admin, "commands.bossbar.get.visible.hidden"),
          "/bossbar get visible");
  require(runCmd(d, admin, ctx, "bossbar get test:raid players") == 2,
          "/bossbar get players");
  require(runCmd(d, admin, ctx, "bossbar remove test:raid") == 0 &&
              !admin.hadFailure,
          "/bossbar remove");

  // /me, /msg (/tell, /w), /teammsg (/tm)
  Source playerSrc = admin;
  playerSrc.permissionLevel = 0;
  require(runCmd(d, playerSrc, ctx, "me waves hello") == 1 &&
              hasMessageKey(playerSrc, "chat.type.emote"),
          "/me");
  require(!chatLog.empty() && chatLog.back() == "* Alice waves hello",
          "/me broadcastChat");

  sysChats.clear();
  require(runCmd(d, playerSrc, ctx, "msg Bob secret plan") == 1 &&
              hasMessageKey(playerSrc, "commands.message.display.outgoing"),
          "/msg");
  require(sysChats.size() == 1 && sysChats[0].targetEntityId == bob->id,
          "/msg delivers system chat to Bob");
  require(runCmd(d, playerSrc, ctx, "tell Bob hey") == 1 &&
              runCmd(d, playerSrc, ctx, "w Bob yo") == 1,
          "/tell and /w aliases");

  require(runCmd(d, playerSrc, ctx, "teammsg hi") == 0 &&
              hasMessageKey(playerSrc, "commands.teammsg.failed.noteam"),
          "/teammsg without team must fail");
  world.scoreboard().addPlayerTeam("blue");
  world.scoreboard().addPlayerToTeam("Alice", "blue");
  world.scoreboard().addPlayerToTeam("Bob", "blue");
  sysChats.clear();
  require(runCmd(d, playerSrc, ctx, "tm go team") == 2, "/tm with 2 members");
  require(sysChats.size() == 2, "/tm delivers to both teammates");

  // /spawnpoint
  require(runCmd(d, admin, ctx, "spawnpoint Bob 10 70 -5 90") == 1,
          "/spawnpoint with pos and angle");
  require(bob->respawnPos.has_value() && *bob->respawnPos == (Pos{10, 70, -5}) &&
              std::abs(bob->respawnYaw - 90.0f) < 1e-4f,
          "Bob respawnPos/respawnYaw updated");

  // /stopsound
  require(runCmd(d, admin, ctx, "stopsound @a") == 2 &&
              hasMessageKey(admin, "commands.stopsound.success.sourceless.any"),
          "/stopsound all");
  require(runCmd(d, admin, ctx, "stopsound Bob * minecraft:music.menu") == 1 &&
              hasMessageKey(admin, "commands.stopsound.success.sourceless.sound"),
          "/stopsound * sound");
  require(runCmd(d, admin, ctx, "stopsound Bob master") == 1 &&
              hasMessageKey(admin, "commands.stopsound.success.source.any"),
          "/stopsound source");
  require(runCmd(d, admin, ctx,
                 "stopsound Bob player minecraft:entity.player.hurt") == 1 &&
              hasMessageKey(admin, "commands.stopsound.success.source.sound"),
          "/stopsound source sound");

  // /version
  require(runCmd(d, admin, ctx, "version") == 1, "/version");
  require(findMessage(admin, "commands.version.name").args[0] == "TuffMC 26.1",
          "/version name");
  require(findMessage(admin, "commands.version.data").args[0] == "4786",
          "/version dataVersion");
  require(findMessage(admin, "commands.version.protocol").args[0] == "775",
          "/version protocol");

  // Command tree encoding with all new commands
  const Bytes tree = encodeCommandTree(d.root());
  require(!tree.empty(), "encodeCommandTree must succeed with new commands");
  (void)protocol;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "usage: batch4_client_sync_packets_test <protocol775_dir> "
                 "[scratch_dir]\n";
    return 2;
  }
  const std::filesystem::path protocolDir = argv[1];
  const std::filesystem::path scratch =
      argc >= 3 ? std::filesystem::path(argv[2])
                : std::filesystem::temp_directory_path() /
                      "tuff-batch4-client-sync-scratch";

  ProtocolData protocol(protocolDir);
  testAttributesSyncPackets(protocol);
  testScoreboardAndTeamPackets(protocol);
  testWorldBorderPackets(protocol);
  testBossBarAndMiscSyncPackets(protocol);
  testSavedDataLegacyMigration(scratch);

  Dispatcher d;
  registerVanillaCommands(d);
  testVanillaCommands(d, protocol);

  std::cout << "[batch4] client sync packets, SavedData DataFixer, and "
               "vanilla commands ok\n";
  return 0;
}
