#include "commands/builtin/scoreboard_data_internal.hpp"
#include "tuff/core/json.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <iomanip>
#include <mutex>
#include <sstream>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tuff::command {
using namespace sb_detail;

// ---------------------------------------------------------------------------
// 11. /attribute
// ---------------------------------------------------------------------------

namespace {

const std::map<std::string, int> &attributeRegistryValues() {
  static const std::map<std::string, int> kAttrs = {
      {"minecraft:armor", 0},
      {"minecraft:armor_toughness", 1},
      {"minecraft:attack_damage", 2},
      {"minecraft:attack_knockback", 3},
      {"minecraft:attack_speed", 4},
      {"minecraft:block_break_speed", 5},
      {"minecraft:block_interaction_range", 6},
      {"minecraft:burning_time", 7},
      {"minecraft:camera_distance", 8},
      {"minecraft:explosion_knockback_resistance", 9},
      {"minecraft:entity_interaction_range", 10},
      {"minecraft:fall_damage_multiplier", 11},
      {"minecraft:flying_speed", 12},
      {"minecraft:follow_range", 13},
      {"minecraft:gravity", 14},
      {"minecraft:jump_strength", 15},
      {"minecraft:knockback_resistance", 16},
      {"minecraft:luck", 17},
      {"minecraft:max_absorption", 18},
      {"minecraft:max_health", 19},
      {"minecraft:mining_efficiency", 20},
      {"minecraft:movement_efficiency", 21},
      {"minecraft:movement_speed", 22},
      {"minecraft:oxygen_bonus", 23},
      {"minecraft:safe_fall_distance", 24},
      {"minecraft:scale", 25},
      {"minecraft:sneaking_speed", 26},
      {"minecraft:spawn_reinforcements", 27},
      {"minecraft:step_height", 28},
      {"minecraft:submerged_mining_speed", 29},
      {"minecraft:sweeping_damage_ratio", 30},
      {"minecraft:tempt_range", 31},
      {"minecraft:water_movement_efficiency", 32},
      {"minecraft:waypoint_transmit_range", 33},
      {"minecraft:waypoint_receive_range", 34},
  };
  return kAttrs;
}

std::string cmdEntityDisplayName(const Entity &entity) {
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&entity))
    return sp->username;
  if (const auto &custom = entity.customName(); custom.has_value())
    return *custom;
  return entity.typeName();
}

std::string attributeDescriptionKey(AttributeId id) {
  std::string_view name = attributeDef(id).name;
  if (name.starts_with("minecraft:"))
    name.remove_prefix(10);
  return "attribute.name." + std::string(name);
}

std::string formatCommandNumber(double value) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%g", value);
  return buf;
}

float wrapDegreesFloat(float deg) noexcept {
  float f = std::fmod(deg, 360.0f);
  if (f >= 180.0f)
    f -= 360.0f;
  if (f < -180.0f)
    f += 360.0f;
  return f;
}

// Matches AttributeMap.resetBaseValue (AttributeMap.java:124-135):
// resolves the entity type's default base value (not the generic Attribute
// registry default), so e.g. a Ghast resets max_health to 10.0.
double entityDefaultAttributeBase(const LivingEntity &living, AttributeId id) {
  if (living.isPlayer()) {
    switch (id) {
    case AttributeId::AttackDamage:
      return 1.0;
    case AttributeId::AttackSpeed:
      return 4.0;
    case AttributeId::MovementSpeed:
      return 0.1;
    case AttributeId::BlockInteractionRange:
      return 4.5;
    case AttributeId::Luck:
      return 0.0;
    case AttributeId::BlockBreakSpeed:
      return 1.0;
    case AttributeId::SubmergedMiningSpeed:
      return 0.2;
    case AttributeId::SneakingSpeed:
      return 0.3;
    case AttributeId::MiningEfficiency:
      return 0.0;
    case AttributeId::SweepingDamageRatio:
      return 0.0;
    case AttributeId::EntityInteractionRange:
      return 3.0;
    case AttributeId::WaypointTransmitRange:
      return 60000000.0;
    case AttributeId::WaypointReceiveRange:
      return 60000000.0;
    default:
      return attributeDef(id).defaultValue;
    }
  }
  if (dynamic_cast<const Mob *>(&living) != nullptr) {
    static constexpr std::size_t kAttrCount =
        static_cast<std::size_t>(AttributeId::Count);
    using BaseTable = std::array<double, kAttrCount>;
    static std::mutex cacheMu;
    static std::unordered_map<std::string, BaseTable> mobDefaultsCache;
    const std::string key = normalizeResourceId(living.typeName());
    {
      std::lock_guard<std::mutex> lock(cacheMu);
      if (auto it = mobDefaultsCache.find(key); it != mobDefaultsCache.end()) {
        return it->second[static_cast<std::size_t>(id)];
      }
    }
    BaseTable table{};
    for (std::size_t i = 0; i < kAttrCount; ++i) {
      table[i] = attributeDef(static_cast<AttributeId>(i)).defaultValue;
    }
    if (const auto proto = createMob(key)) {
      for (std::size_t i = 0; i < kAttrCount; ++i) {
        const auto attrId = static_cast<AttributeId>(i);
        if (const auto *inst = proto->attributes().getInstance(attrId)) {
          table[i] = inst->baseValue();
        }
      }
    } else if (const MobTypeSpec *spec = findMobTypeSpec(key)) {
      table[static_cast<std::size_t>(AttributeId::MaxHealth)] =
          spec->attributes.maxHealth;
      table[static_cast<std::size_t>(AttributeId::MovementSpeed)] =
          spec->attributes.movementSpeed;
      table[static_cast<std::size_t>(AttributeId::FollowRange)] =
          spec->attributes.followRange;
      table[static_cast<std::size_t>(AttributeId::AttackDamage)] =
          spec->attributes.attackDamage;
      table[static_cast<std::size_t>(AttributeId::Armor)] =
          spec->attributes.armor;
      table[static_cast<std::size_t>(AttributeId::StepHeight)] =
          spec->attributes.stepHeight;
    }
    {
      std::lock_guard<std::mutex> lock(cacheMu);
      mobDefaultsCache.try_emplace(key, table);
    }
    return table[static_cast<std::size_t>(id)];
  }
  if (normalizeResourceId(living.typeName()) == "minecraft:armor_stand") {
    // Matches ArmorStand.createAttributes (ArmorStand.java:101-103) and
    // ArmorStand::ArmorStand (armor_stand.cpp:57).
    if (id == AttributeId::StepHeight)
      return 0.0;
    return attributeDef(id).defaultValue;
  }
  return attributeDef(id).defaultValue;
}

void syncMutatedAttribute(LivingEntity &living, AttributeId id) {
  if (id == AttributeId::MaxHealth && living.health() > living.maxHealth()) {
    living.setHealth(living.maxHealth());
  } else if (id == AttributeId::MaxAbsorption &&
             living.absorptionAmount() > living.maxAbsorption()) {
    living.setAbsorptionAmount(living.maxAbsorption());
  } else if (id == AttributeId::Scale) {
    living.refreshDimensions();
  }
}

bool resolveTargetAttribute(const Context &ctx, Source &src,
                            const CommandContext &cc, LivingEntity *&outLiving,
                            AttributeId &outId,
                            AttributeInstance *&outInst) {
  CommandSyntaxError err;
  Entity *target = cc.getSelector("target").findSingleEntity(ctx, src, &err);
  if (!target) {
    src.failure(err.key.empty() ? "argument.entity.notfound.entity" : err.key,
                err.args);
    return false;
  }
  outLiving = dynamic_cast<LivingEntity *>(target);
  if (!outLiving) {
    src.failure("commands.attribute.failed.entity",
                {cmdEntityDisplayName(*target)});
    return false;
  }
  const std::string rawAttr = normalizeResourceId(cc.getString("attribute"));
  const auto parsed = attributeIdFromName(rawAttr);
  if (!parsed) {
    src.failure("commands.attribute.failed.no_attribute",
                {cmdEntityDisplayName(*outLiving), rawAttr});
    return false;
  }
  outId = *parsed;
  outInst = outLiving->attributes().getInstance(outId);
  if (!outInst) {
    src.failure("commands.attribute.failed.no_attribute",
                {cmdEntityDisplayName(*outLiving),
                 attributeDescriptionKey(outId)});
    return false;
  }
  return true;
}

std::vector<ServerPlayer *> collectAllPlayers(const Context &ctx,
                                              const Source &src) {
  std::vector<ServerPlayer *> out;
  auto collect = [&](World *w) {
    if (!w)
      return;
    for (Entity *e : w->players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved())
        continue;
      if (std::find(out.begin(), out.end(), sp) == out.end())
        out.push_back(sp);
    }
  };
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world)
        collect(lvl->world.get());
    }
  }
  collect(resolveWorld(ctx, src));
  return out;
}

} // namespace

void registerAttributeCommand(Dispatcher &dispatcher) {
  auto attrArg =
      argument("attribute", Node::ArgumentKind::Resource)
          .registry("minecraft:attribute", attributeRegistryValues())
          .then(
              literal("get")
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    LivingEntity *living = nullptr;
                    AttributeId id{};
                    AttributeInstance *inst = nullptr;
                    if (!resolveTargetAttribute(ctx, src, cc, living, id, inst))
                      return 0;
                    const double val = inst->getValue();
                    src.success("commands.attribute.value.get.success",
                                {attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(val)},
                                false);
                    return static_cast<int>(val);
                  })
                  .then(argument("scale", Node::ArgumentKind::Double)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              LivingEntity *living = nullptr;
                              AttributeId id{};
                              AttributeInstance *inst = nullptr;
                              if (!resolveTargetAttribute(ctx, src, cc, living,
                                                          id, inst))
                                return 0;
                              const double val = inst->getValue();
                              const double scale = cc.getDouble("scale");
                              src.success("commands.attribute.value.get.success",
                                          {attributeDescriptionKey(id),
                                           cmdEntityDisplayName(*living),
                                           formatCommandNumber(val)},
                                          false);
                              return static_cast<int>(val * scale);
                            })))
          .then(
              literal("base")
                  .then(
                      literal("get")
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            LivingEntity *living = nullptr;
                            AttributeId id{};
                            AttributeInstance *inst = nullptr;
                            if (!resolveTargetAttribute(ctx, src, cc, living,
                                                        id, inst))
                              return 0;
                            const double base = inst->baseValue();
                            src.success(
                                "commands.attribute.base_value.get.success",
                                {attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(base)},
                                false);
                            return static_cast<int>(base);
                          })
                          .then(argument("scale", Node::ArgumentKind::Double)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                      LivingEntity *living = nullptr;
                                      AttributeId id{};
                                      AttributeInstance *inst = nullptr;
                                      if (!resolveTargetAttribute(
                                              ctx, src, cc, living, id, inst))
                                        return 0;
                                      const double base = inst->baseValue();
                                      const double scale =
                                          cc.getDouble("scale");
                                      src.success(
                                          "commands.attribute.base_value.get."
                                          "success",
                                          {attributeDescriptionKey(id),
                                           cmdEntityDisplayName(*living),
                                           formatCommandNumber(base)},
                                          false);
                                      return static_cast<int>(base * scale);
                                    })))
                  .then(literal("set").then(
                      argument("value", Node::ArgumentKind::Double)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            LivingEntity *living = nullptr;
                            AttributeId id{};
                            AttributeInstance *inst = nullptr;
                            if (!resolveTargetAttribute(ctx, src, cc, living,
                                                        id, inst))
                              return 0;
                            const double value = cc.getDouble("value");
                            inst->setBaseValue(value);
                            syncMutatedAttribute(*living, id);
                            src.success(
                                "commands.attribute.base_value.set.success",
                                {attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(value)},
                                false);
                            return 1;
                          })))
                  .then(literal("reset").executes(
                      [](const Context &ctx, Source &src,
                         const CommandContext &cc) -> int {
                        LivingEntity *living = nullptr;
                        AttributeId id{};
                        AttributeInstance *inst = nullptr;
                        if (!resolveTargetAttribute(ctx, src, cc, living, id,
                                                    inst))
                          return 0;
                        const double defVal =
                            entityDefaultAttributeBase(*living, id);
                        inst->setBaseValue(defVal);
                        syncMutatedAttribute(*living, id);
                        src.success(
                            "commands.attribute.base_value.reset.success",
                            {attributeDescriptionKey(id),
                             cmdEntityDisplayName(*living),
                             formatCommandNumber(defVal)},
                            false);
                        return 1;
                      })))
          .then(
              literal("modifier")
                  .then(
                      literal("add").then(
                          argument("id", Node::ArgumentKind::Identifier)
                              .then(
                                  argument("value", Node::ArgumentKind::Double)
                                      .then(
                                          literal("add_value")
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                LivingEntity *living = nullptr;
                                                AttributeId id{};
                                                AttributeInstance *inst =
                                                    nullptr;
                                                if (!resolveTargetAttribute(
                                                        ctx, src, cc, living,
                                                        id, inst))
                                                  return 0;
                                                const std::string modId =
                                                    normalizeResourceId(
                                                        cc.getString("id"));
                                                if (inst->hasModifier(modId)) {
                                                  src.failure(
                                                      "commands.attribute."
                                                      "failed.modifier_already_"
                                                      "present",
                                                      {modId,
                                                       attributeDescriptionKey(
                                                           id),
                                                       cmdEntityDisplayName(
                                                           *living)});
                                                  return 0;
                                                }
                                                inst->addPermanentModifier(
                                                    AttributeModifier{
                                                        modId,
                                                        cc.getDouble("value"),
                                                        AttributeOp::AddValue,
                                                        true});
                                                syncMutatedAttribute(*living,
                                                                     id);
                                                src.success(
                                                    "commands.attribute."
                                                    "modifier.add.success",
                                                    {modId,
                                                     attributeDescriptionKey(
                                                         id),
                                                     cmdEntityDisplayName(
                                                         *living)},
                                                    false);
                                                return 1;
                                              }))
                                      .then(
                                          literal("add_multiplied_base")
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                LivingEntity *living = nullptr;
                                                AttributeId id{};
                                                AttributeInstance *inst =
                                                    nullptr;
                                                if (!resolveTargetAttribute(
                                                        ctx, src, cc, living,
                                                        id, inst))
                                                  return 0;
                                                const std::string modId =
                                                    normalizeResourceId(
                                                        cc.getString("id"));
                                                if (inst->hasModifier(modId)) {
                                                  src.failure(
                                                      "commands.attribute."
                                                      "failed.modifier_already_"
                                                      "present",
                                                      {modId,
                                                       attributeDescriptionKey(
                                                           id),
                                                       cmdEntityDisplayName(
                                                           *living)});
                                                  return 0;
                                                }
                                                inst->addPermanentModifier(
                                                    AttributeModifier{
                                                        modId,
                                                        cc.getDouble("value"),
                                                        AttributeOp::
                                                            AddMultipliedBase,
                                                        true});
                                                syncMutatedAttribute(*living,
                                                                     id);
                                                src.success(
                                                    "commands.attribute."
                                                    "modifier.add.success",
                                                    {modId,
                                                     attributeDescriptionKey(
                                                         id),
                                                     cmdEntityDisplayName(
                                                         *living)},
                                                    false);
                                                return 1;
                                              }))
                                      .then(
                                          literal("add_multiplied_total")
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                LivingEntity *living = nullptr;
                                                AttributeId id{};
                                                AttributeInstance *inst =
                                                    nullptr;
                                                if (!resolveTargetAttribute(
                                                        ctx, src, cc, living,
                                                        id, inst))
                                                  return 0;
                                                const std::string modId =
                                                    normalizeResourceId(
                                                        cc.getString("id"));
                                                if (inst->hasModifier(modId)) {
                                                  src.failure(
                                                      "commands.attribute."
                                                      "failed.modifier_already_"
                                                      "present",
                                                      {modId,
                                                       attributeDescriptionKey(
                                                           id),
                                                       cmdEntityDisplayName(
                                                           *living)});
                                                  return 0;
                                                }
                                                inst->addPermanentModifier(
                                                    AttributeModifier{
                                                        modId,
                                                        cc.getDouble("value"),
                                                        AttributeOp::
                                                            AddMultipliedTotal,
                                                        true});
                                                syncMutatedAttribute(*living,
                                                                     id);
                                                src.success(
                                                    "commands.attribute."
                                                    "modifier.add.success",
                                                    {modId,
                                                     attributeDescriptionKey(
                                                         id),
                                                     cmdEntityDisplayName(
                                                         *living)},
                                                    false);
                                                return 1;
                                              })))))
                  .then(
                      literal("remove").then(
                          argument("id", Node::ArgumentKind::Identifier)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                LivingEntity *living = nullptr;
                                AttributeId id{};
                                AttributeInstance *inst = nullptr;
                                if (!resolveTargetAttribute(ctx, src, cc,
                                                            living, id, inst))
                                  return 0;
                                const std::string modId =
                                    normalizeResourceId(cc.getString("id"));
                                const bool removed =
                                    inst->removeModifier(modId) ||
                                    inst->removeModifier(cc.getString("id"));
                                if (!removed) {
                                  src.failure(
                                      "commands.attribute.failed.no_modifier",
                                      {attributeDescriptionKey(id),
                                       cmdEntityDisplayName(*living), modId});
                                  return 0;
                                }
                                syncMutatedAttribute(*living, id);
                                src.success(
                                    "commands.attribute.modifier.remove."
                                    "success",
                                    {modId, attributeDescriptionKey(id),
                                     cmdEntityDisplayName(*living)},
                                    false);
                                return 1;
                              })))
                  .then(literal("value").then(literal("get").then(
                      argument("id", Node::ArgumentKind::Identifier)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            LivingEntity *living = nullptr;
                            AttributeId id{};
                            AttributeInstance *inst = nullptr;
                            if (!resolveTargetAttribute(ctx, src, cc, living,
                                                        id, inst))
                              return 0;
                            const std::string modId =
                                normalizeResourceId(cc.getString("id"));
                            auto mod = inst->getModifier(modId);
                            if (!mod)
                              mod = inst->getModifier(cc.getString("id"));
                            if (!mod) {
                              src.failure(
                                  "commands.attribute.failed.no_modifier",
                                  {attributeDescriptionKey(id),
                                   cmdEntityDisplayName(*living), modId});
                              return 0;
                            }
                            src.success(
                                "commands.attribute.modifier.value.get.success",
                                {modId, attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(mod->amount)},
                                false);
                            return static_cast<int>(mod->amount);
                          })
                          .then(argument("scale", Node::ArgumentKind::Double)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                      LivingEntity *living = nullptr;
                                      AttributeId id{};
                                      AttributeInstance *inst = nullptr;
                                      if (!resolveTargetAttribute(
                                              ctx, src, cc, living, id, inst))
                                        return 0;
                                      const std::string modId =
                                          normalizeResourceId(
                                              cc.getString("id"));
                                      auto mod = inst->getModifier(modId);
                                      if (!mod)
                                        mod =
                                            inst->getModifier(cc.getString("id"));
                                      if (!mod) {
                                        src.failure(
                                            "commands.attribute.failed.no_"
                                            "modifier",
                                            {attributeDescriptionKey(id),
                                             cmdEntityDisplayName(*living),
                                             modId});
                                        return 0;
                                      }
                                      const double scale =
                                          cc.getDouble("scale");
                                      src.success(
                                          "commands.attribute.modifier.value."
                                          "get.success",
                                          {modId, attributeDescriptionKey(id),
                                           cmdEntityDisplayName(*living),
                                           formatCommandNumber(mod->amount)},
                                          false);
                                      return static_cast<int>(mod->amount *
                                                              scale);
                                    }))))));

  dispatcher.registerCommand(
      literal("attribute")
          .requiresPermission(2)
          .then(argument("target", Node::ArgumentKind::EntitySingle)
                    .then(std::move(attrArg))));
}

// ---------------------------------------------------------------------------
// 12. /bossbar
// ---------------------------------------------------------------------------

void registerBossBarCommand(Dispatcher &dispatcher) {
  auto lookupBar = [](const Context &ctx, Source &src,
                      const CommandContext &cc) -> CustomBossBar * {
    BossBarManager *mgr = resolveBossBarManager(ctx, src);
    if (!mgr)
      return nullptr;
    const std::string id = normalizeResourceId(cc.getString("id"));
    CustomBossBar *bar = mgr->get(id);
    if (!bar)
      src.failure("commands.bossbar.unknown", {id});
    return bar;
  };

  auto setColorBranch = [lookupBar](const char *literalName,
                                    BossBarColor color) {
    return literal(literalName)
        .executes([lookupBar, color](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
          CustomBossBar *bar = lookupBar(ctx, src, cc);
          if (!bar)
            return 0;
          if (bar->color == color) {
            src.failure("commands.bossbar.set.color.unchanged");
            return 0;
          }
          bar->color = color;
          if (BossBarManager *mgr = resolveBossBarManager(ctx, src))
            mgr->notifyUpdated(bar->id, 4);
          src.success("commands.bossbar.set.color.success", {bar->displayText},
                      true);
          return 0;
        });
  };

  auto setStyleBranch = [lookupBar](const char *literalName,
                                    BossBarOverlay overlay) {
    return literal(literalName)
        .executes([lookupBar, overlay](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
          CustomBossBar *bar = lookupBar(ctx, src, cc);
          if (!bar)
            return 0;
          if (bar->overlay == overlay) {
            src.failure("commands.bossbar.set.style.unchanged");
            return 0;
          }
          bar->overlay = overlay;
          if (BossBarManager *mgr = resolveBossBarManager(ctx, src))
            mgr->notifyUpdated(bar->id, 4);
          src.success("commands.bossbar.set.style.success", {bar->displayText},
                      true);
          return 0;
        });
  };

  auto setPlayersFn = [lookupBar](const Context &ctx, Source &src,
                                  const CommandContext &cc,
                                  bool hasTargets) -> int {
    CustomBossBar *bar = lookupBar(ctx, src, cc);
    if (!bar)
      return 0;
    std::set<std::string> nextPlayers;
    std::vector<ServerPlayer *> selectedPlayers;
    if (hasTargets) {
      for (ServerPlayer *p :
           cc.getSelector("targets").findPlayers(ctx, src)) {
        if (!p)
          continue;
        const std::string uuidStr = formatBossBarUuid(p->uuid);
        if (nextPlayers.insert(uuidStr).second)
          selectedPlayers.push_back(p);
      }
    }
    if (bar->players == nextPlayers) {
      src.failure("commands.bossbar.set.players.unchanged");
      return 0;
    }
    bar->players = std::move(nextPlayers);
    if (BossBarManager *mgr = resolveBossBarManager(ctx, src))
      mgr->notifyUpdated(bar->id, BossBarManager::kOpSyncPlayers);
    const auto onlinePlayers = collectOnlineBossBarPlayers(ctx, src, *bar);
    if (onlinePlayers.empty()) {
      src.success("commands.bossbar.set.players.success.none",
                  {bar->displayText}, true);
    } else {
      std::string joined;
      for (const ServerPlayer *p : selectedPlayers) {
        if (!joined.empty())
          joined += ", ";
        joined += p->username;
      }
      src.success("commands.bossbar.set.players.success.some",
                  {bar->displayText, std::to_string(selectedPlayers.size()),
                   joined},
                  true);
    }
    return static_cast<int>(onlinePlayers.size());
  };

  dispatcher.registerCommand(
      literal("bossbar")
          .requiresPermission(2)
          .then(
              literal("add").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .then(argument("name", Node::ArgumentKind::Component)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  BossBarManager *mgr =
                                      resolveBossBarManager(ctx, src);
                                  if (!mgr)
                                    return 0;
                                  const std::string id =
                                      normalizeResourceId(cc.getString("id"));
                                  if (mgr->get(id) != nullptr) {
                                    src.failure("commands.bossbar.create.failed",
                                                {id});
                                    return 0;
                                  }
                                  const nbt::Tag &comp = cc.getNbt("name");
                                  const std::string plain =
                                      componentToPlainText(comp);
                                  CustomBossBar *created =
                                      mgr->create(id, comp, plain);
                                  src.success("commands.bossbar.create.success",
                                              {created->displayText}, true);
                                  return static_cast<int>(mgr->size());
                                }))))
          .then(
              literal("remove").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .executes([lookupBar](const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                        CustomBossBar *bar = lookupBar(ctx, src, cc);
                        if (!bar)
                          return 0;
                        const std::string barId = bar->id;
                        const std::string disp = bar->displayText;
                        BossBarManager *mgr = resolveBossBarManager(ctx, src);
                        if (!mgr)
                          return 0;
                        mgr->remove(barId);
                        src.success("commands.bossbar.remove.success", {disp},
                                    true);
                        return static_cast<int>(mgr->size());
                      })))
          .then(literal("list").executes([](const Context &ctx, Source &src,
                                            const CommandContext &) -> int {
            BossBarManager *mgr = resolveBossBarManager(ctx, src);
            if (!mgr)
              return 0;
            const auto bars = mgr->list();
            if (bars.empty()) {
              src.success("commands.bossbar.list.bars.none", {}, false);
              return 0;
            }
            std::string joined;
            for (const CustomBossBar *b : bars) {
              if (!joined.empty())
                joined += ", ";
              joined += b->displayText;
            }
            src.success("commands.bossbar.list.bars.some",
                        {std::to_string(bars.size()), joined}, false);
            return static_cast<int>(bars.size());
          }))
          .then(
              literal("set").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .then(
                          literal("name").then(
                              argument("name", Node::ArgumentKind::Component)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const nbt::Tag &comp = cc.getNbt("name");
                                    const std::string plain =
                                        componentToPlainText(comp);
                                    if (bar->name == comp &&
                                        bar->displayText == plain) {
                                      src.failure(
                                          "commands.bossbar.set.name."
                                          "unchanged");
                                      return 0;
                                    }
                                    bar->name = comp;
                                    bar->displayText = plain;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, 3);
                                    }
                                    src.success(
                                        "commands.bossbar.set.name.success",
                                        {bar->displayText}, true);
                                    return 0;
                                  })))
                      .then(literal("color")
                                .then(setColorBranch("pink", BossBarColor::Pink))
                                .then(setColorBranch("blue", BossBarColor::Blue))
                                .then(setColorBranch("red", BossBarColor::Red))
                                .then(
                                    setColorBranch("green", BossBarColor::Green))
                                .then(setColorBranch("yellow",
                                                     BossBarColor::Yellow))
                                .then(setColorBranch("purple",
                                                     BossBarColor::Purple))
                                .then(setColorBranch("white",
                                                     BossBarColor::White)))
                      .then(literal("style")
                                .then(setStyleBranch("progress",
                                                     BossBarOverlay::Progress))
                                .then(setStyleBranch("notched_6",
                                                     BossBarOverlay::Notched6))
                                .then(setStyleBranch("notched_10",
                                                     BossBarOverlay::Notched10))
                                .then(setStyleBranch("notched_12",
                                                     BossBarOverlay::Notched12))
                                .then(setStyleBranch("notched_20",
                                                     BossBarOverlay::Notched20)))
                      .then(
                          literal("value").then(
                              argument("value", Node::ArgumentKind::Integer)
                                  .min(0)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const int val = cc.getInt("value");
                                    if (bar->value == val) {
                                      src.failure(
                                          "commands.bossbar.set.value."
                                          "unchanged");
                                      return 0;
                                    }
                                    bar->value = val;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, 2);
                                    }
                                    src.success(
                                        "commands.bossbar.set.value.success",
                                        {bar->displayText,
                                         std::to_string(val)},
                                        true);
                                    return val;
                                  })))
                      .then(
                          literal("max").then(
                              argument("max", Node::ArgumentKind::Integer)
                                  .min(1)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const int maxVal = cc.getInt("max");
                                    if (bar->max == maxVal) {
                                      src.failure(
                                          "commands.bossbar.set.max.unchanged");
                                      return 0;
                                    }
                                    bar->max = maxVal;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, 2);
                                    }
                                    src.success(
                                        "commands.bossbar.set.max.success",
                                        {bar->displayText,
                                         std::to_string(maxVal)},
                                        true);
                                    return maxVal;
                                  })))
                      .then(
                          literal("visible").then(
                              argument("visible", Node::ArgumentKind::Bool)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const bool vis = cc.getBool("visible");
                                    if (bar->visible == vis) {
                                      src.failure(
                                          vis ? "commands.bossbar.set."
                                                "visibility.unchanged.visible"
                                              : "commands.bossbar.set."
                                                "visibility.unchanged.hidden");
                                      return 0;
                                    }
                                    bar->visible = vis;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, vis ? 0 : 1);
                                    }
                                    src.success(
                                        vis ? "commands.bossbar.set.visible."
                                              "success.visible"
                                            : "commands.bossbar.set.visible."
                                              "success.hidden",
                                        {bar->displayText}, true);
                                    return 0;
                                  })))
                      .then(
                          literal("players")
                              .executes([setPlayersFn](
                                            const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                                return setPlayersFn(ctx, src, cc, false);
                              })
                              .then(argument("targets",
                                             Node::ArgumentKind::Players)
                                        .executes([setPlayersFn](
                                                      const Context &ctx,
                                                      Source &src,
                                                      const CommandContext &cc)
                                                      -> int {
                                          return setPlayersFn(ctx, src, cc,
                                                              true);
                                        })))))
          .then(
              literal("get").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .then(literal("value").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            src.success("commands.bossbar.get.value",
                                        {bar->displayText,
                                         std::to_string(bar->value)},
                                        true);
                            return bar->value;
                          }))
                      .then(literal("max").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            src.success("commands.bossbar.get.max",
                                        {bar->displayText,
                                         std::to_string(bar->max)},
                                        true);
                            return bar->max;
                          }))
                      .then(literal("visible").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            src.success(bar->visible
                                            ? "commands.bossbar.get.visible."
                                              "visible"
                                            : "commands.bossbar.get.visible."
                                              "hidden",
                                        {bar->displayText}, true);
                            return bar->visible ? 1 : 0;
                          }))
                      .then(literal("players").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            const auto onlinePlayers =
                                collectOnlineBossBarPlayers(ctx, src, *bar);
                            if (onlinePlayers.empty()) {
                              src.success("commands.bossbar.get.players.none",
                                          {bar->displayText}, true);
                              return 0;
                            }
                            std::string joined;
                            for (const ServerPlayer *p : onlinePlayers) {
                              if (!joined.empty())
                                joined += ", ";
                              joined += p->username;
                            }
                            src.success("commands.bossbar.get.players.some",
                                        {bar->displayText,
                                         std::to_string(onlinePlayers.size()),
                                         joined},
                                        true);
                            return static_cast<int>(onlinePlayers.size());
                          })))));
}

// ---------------------------------------------------------------------------
// 13. /me, /msg (/tell, /w), /teammsg (/tm)
// ---------------------------------------------------------------------------

void registerMeCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("me").then(
          argument("action", Node::ArgumentKind::Message)
              .executes([](const Context &ctx, Source &src,
                           const CommandContext &cc) -> int {
                const std::string &action = cc.getString("action");
                const std::string senderName =
                    src.entity
                        ? cmdEntityDisplayName(*src.entity)
                        : (src.name.empty() ? std::string("Server") : src.name);
                src.success("chat.type.emote", {senderName, action}, true);
                if (ctx.broadcastChat)
                  ctx.broadcastChat("* " + senderName + " " + action);
                return 1;
              })));
}

void registerMsgCommand(Dispatcher &dispatcher) {
  Node &msgNode = dispatcher.registerCommand(
      literal("msg").then(
          argument("targets", Node::ArgumentKind::Players)
              .then(argument("message", Node::ArgumentKind::Message)
                        .executes([](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                          const EntitySelector &targets =
                              cc.getSelector("targets");
                          if (targets.usesSelector && src.permissionLevel < 2) {
                            src.failure("argument.entity.selector.not_allowed");
                            return 0;
                          }
                          const auto players = targets.findPlayers(ctx, src);
                          if (players.empty()) {
                            src.failure("argument.entity.notfound.player");
                            return 0;
                          }
                          const std::string &message = cc.getString("message");
                          const std::string senderName =
                              src.entity
                                  ? cmdEntityDisplayName(*src.entity)
                                  : (src.name.empty() ? std::string("Server")
                                                      : src.name);
                          for (ServerPlayer *p : players) {
                            if (World *pw = findEntityWorld(ctx, src, p)) {
                              nbt::Tag comp = nbt::Tag::makeCompound();
                              comp.put("translate",
                                       nbt::Tag::makeString(
                                           "commands.message.display.incoming"));
                              comp.put("with",
                                       nbt::Tag::makeList(
                                           8, {nbt::Tag::makeString(senderName),
                                               nbt::Tag::makeString(message)}));
                              pw->sendSystemMessage(p->id, comp, false);
                            }
                            src.success("commands.message.display.outgoing",
                                        {p->username, message}, false);
                          }
                          return static_cast<int>(players.size());
                        }))));

  dispatcher.registerCommand(literal("tell").redirect(msgNode));
  dispatcher.registerCommand(literal("w").redirect(msgNode));
}

void registerTeamMsgCommand(Dispatcher &dispatcher) {
  Node &teamMsgNode = dispatcher.registerCommand(
      literal("teammsg").then(
          argument("message", Node::ArgumentKind::Message)
              .executes([](const Context &ctx, Source &src,
                           const CommandContext &cc) -> int {
                if (!src.entity) {
                  src.failure("permissions.requires.entity");
                  return 0;
                }
                Scoreboard *sb = resolveScoreboard(ctx, src);
                const std::string senderScoreName =
                    entityScoreboardName(*src.entity);
                const PlayerTeam *team =
                    sb ? sb->getPlayersTeam(senderScoreName) : nullptr;
                if (!team) {
                  src.failure("commands.teammsg.failed.noteam");
                  return 0;
                }
                const std::string &message = cc.getString("message");
                const std::string senderName = cmdEntityDisplayName(*src.entity);
                const std::string teamDisplay(team->effectiveDisplayName());

                const auto allPlayers = collectAllPlayers(ctx, src);
                std::vector<ServerPlayer *> receivers;
                for (ServerPlayer *p : allPlayers) {
                  if (p == src.entity ||
                      sb->getPlayersTeam(entityScoreboardName(*p)) == team) {
                    receivers.push_back(p);
                  }
                }
                for (ServerPlayer *receiver : receivers) {
                  if (World *pw = findEntityWorld(ctx, src, receiver)) {
                    const bool isSender = (receiver == src.entity);
                    nbt::Tag comp = nbt::Tag::makeCompound();
                    comp.put("translate",
                             nbt::Tag::makeString(isSender
                                                      ? "chat.type.team.sent"
                                                      : "chat.type.team.text"));
                    comp.put("with",
                             nbt::Tag::makeList(
                                 8, {nbt::Tag::makeString(teamDisplay),
                                     nbt::Tag::makeString(senderName),
                                     nbt::Tag::makeString(message)}));
                    pw->sendSystemMessage(receiver->id, comp, false);
                  }
                }
                src.success("chat.type.team.sent",
                            {teamDisplay, senderName, message}, false);
                return static_cast<int>(receivers.size());
              })));

  dispatcher.registerCommand(literal("tm").redirect(teamMsgNode));
}

// ---------------------------------------------------------------------------
// 14. /spawnpoint
// ---------------------------------------------------------------------------

void registerSpawnPointCommand(Dispatcher &dispatcher) {
  auto applySpawn = [](const Context &ctx, Source &src,
                       const std::vector<ServerPlayer *> &targets, Pos pos,
                       float yaw, float pitch) -> int {
    if (targets.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }
    World *w = resolveWorld(ctx, src);
    const std::string dimId =
        w ? w->dimensionId() : std::string("minecraft:overworld");
    const float wrappedYaw = wrapDegreesFloat(yaw);
    const float clampedPitch = std::clamp(pitch, -90.0f, 90.0f);
    for (ServerPlayer *p : targets) {
      // Matches 26.1 SetSpawnCommand.setSpawn (SetSpawnCommand.java:65):
      // /spawnpoint always marks the respawn config as forced = true.
      p->respawnPos = pos;
      p->respawnDimensionId = dimId;
      p->respawnYaw = wrappedYaw;
      p->respawnPitch = clampedPitch;
      p->respawnForced = true;
    }
    if (targets.size() == 1) {
      src.success("commands.spawnpoint.success.single",
                  {std::to_string(pos.x), std::to_string(pos.y),
                   std::to_string(pos.z), formatCommandNumber(wrappedYaw),
                   formatCommandNumber(clampedPitch), dimId,
                   targets.front()->username},
                  true);
    } else {
      src.success("commands.spawnpoint.success.multiple",
                  {std::to_string(pos.x), std::to_string(pos.y),
                   std::to_string(pos.z), formatCommandNumber(wrappedYaw),
                   formatCommandNumber(clampedPitch), dimId,
                   std::to_string(targets.size())},
                  true);
    }
    return static_cast<int>(targets.size());
  };

  auto floorSrcPos = [](const Source &src) -> Pos {
    return Pos{static_cast<int>(std::floor(src.position.x)),
               static_cast<int>(std::floor(src.position.y)),
               static_cast<int>(std::floor(src.position.z))};
  };

  dispatcher.registerCommand(
      literal("spawnpoint")
          .requiresPermission(2)
          .executes([applySpawn, floorSrcPos](const Context &ctx, Source &src,
                                              const CommandContext &) -> int {
            auto *sp = dynamic_cast<ServerPlayer *>(src.entity);
            if (!sp) {
              src.failure("permissions.requires.player");
              return 0;
            }
            return applySpawn(ctx, src, {sp}, floorSrcPos(src), 0.0f, 0.0f);
          })
          .then(
              argument("targets", Node::ArgumentKind::Players)
                  .executes([applySpawn, floorSrcPos](
                                const Context &ctx, Source &src,
                                const CommandContext &cc) -> int {
                    return applySpawn(
                        ctx, src,
                        cc.getSelector("targets").findPlayers(ctx, src),
                        floorSrcPos(src), 0.0f, 0.0f);
                  })
                  .then(
                      argument("pos", Node::ArgumentKind::BlockPos)
                          .executes([applySpawn](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                        -> int {
                            return applySpawn(
                                ctx, src,
                                cc.getSelector("targets").findPlayers(ctx, src),
                                cc.getCoords("pos").resolveBlockPos(src), 0.0f,
                                0.0f);
                          })
                          .then(argument("angle", Node::ArgumentKind::Angle)
                                    .executes([applySpawn](
                                                  const Context &ctx,
                                                  Source &src,
                                                  const CommandContext &cc)
                                                  -> int {
                                      const float yaw = static_cast<float>(
                                          cc.getAngle("angle").resolve(
                                              src.yaw));
                                      return applySpawn(
                                          ctx, src,
                                          cc.getSelector("targets").findPlayers(
                                              ctx, src),
                                          cc.getCoords("pos").resolveBlockPos(
                                              src),
                                          yaw, 0.0f);
                                    }))
                          .then(
                              argument("rotation", Node::ArgumentKind::Rotation)
                                  .executes([applySpawn](
                                                const Context &ctx, Source &src,
                                                const CommandContext &cc)
                                                -> int {
                                    const auto [yaw, pitch] =
                                        cc.getRotation("rotation").resolve(src);
                                    return applySpawn(
                                        ctx, src,
                                        cc.getSelector("targets").findPlayers(
                                            ctx, src),
                                        cc.getCoords("pos").resolveBlockPos(
                                            src),
                                        yaw, pitch);
                                  })))));
}

// ---------------------------------------------------------------------------
// 15. /stopsound
// ---------------------------------------------------------------------------

void registerStopSoundCommand(Dispatcher &dispatcher) {
  static constexpr std::array<std::pair<const char *, SoundSource>, 11>
      kSources = {{
          {"master", SoundSource::Master},
          {"music", SoundSource::Music},
          {"record", SoundSource::Records},
          {"weather", SoundSource::Weather},
          {"block", SoundSource::Blocks},
          {"hostile", SoundSource::Hostile},
          {"neutral", SoundSource::Neutral},
          {"player", SoundSource::Players},
          {"ambient", SoundSource::Ambient},
          {"voice", SoundSource::Voice},
          {"ui", SoundSource::Ui},
      }};

  auto runStop = [](const Context &ctx, Source &src, const CommandContext &cc,
                    std::optional<std::string> sourceName,
                    std::optional<std::uint8_t> sourceId,
                    bool hasSound) -> int {
    const auto players = cc.getSelector("targets").findPlayers(ctx, src);
    if (players.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }
    const std::optional<std::string> soundId =
        hasSound ? std::optional<std::string>(
                       normalizeResourceId(cc.getString("sound")))
                 : std::nullopt;
    std::vector<int> playerIds;
    playerIds.reserve(players.size());
    for (const ServerPlayer *p : players) {
      if (p)
        playerIds.push_back(p->id);
    }
    const int affected =
        ctx.stopSound
            ? ctx.stopSound(playerIds,
                            soundId ? std::optional<std::string_view>(*soundId)
                                    : std::nullopt,
                            sourceId)
            : static_cast<int>(players.size());
    if (sourceName.has_value()) {
      if (soundId.has_value()) {
        src.success("commands.stopsound.success.source.sound",
                    {*soundId, *sourceName}, true);
      } else {
        src.success("commands.stopsound.success.source.any", {*sourceName},
                    true);
      }
    } else if (soundId.has_value()) {
      src.success("commands.stopsound.success.sourceless.sound", {*soundId},
                  true);
    } else {
      src.success("commands.stopsound.success.sourceless.any", {}, true);
    }
    return affected;
  };

  ArgumentBuilder targetNode =
      argument("targets", Node::ArgumentKind::Players)
          .executes([runStop](const Context &ctx, Source &src,
                              const CommandContext &cc) -> int {
            return runStop(ctx, src, cc, std::nullopt, std::nullopt, false);
          })
          .then(literal("*").then(
              argument("sound", Node::ArgumentKind::Identifier)
                  .executes([runStop](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                    return runStop(ctx, src, cc, std::nullopt, std::nullopt,
                                   true);
                  })));

  for (const auto &[sourceName, sourceEnum] : kSources) {
    const std::string nameCopy(sourceName);
    const std::uint8_t idCopy = static_cast<std::uint8_t>(sourceEnum);
    targetNode.then(
        literal(nameCopy)
            .executes([runStop, nameCopy, idCopy](
                          const Context &ctx, Source &src,
                          const CommandContext &cc) -> int {
              return runStop(ctx, src, cc, nameCopy, idCopy, false);
            })
            .then(argument("sound", Node::ArgumentKind::Identifier)
                      .executes([runStop, nameCopy, idCopy](
                                    const Context &ctx, Source &src,
                                    const CommandContext &cc) -> int {
                        return runStop(ctx, src, cc, nameCopy, idCopy, true);
                      })));
  }

  dispatcher.registerCommand(
      literal("stopsound").requiresPermission(2).then(std::move(targetNode)));
}

// ---------------------------------------------------------------------------
// 16. /version
// ---------------------------------------------------------------------------

void registerVersionCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("version").requiresPermission(2).executes(
          [](const Context &, Source &src, const CommandContext &) -> int {
            src.success("commands.version.header", {}, false);
            src.success("commands.version.id", {"26.1"}, false);
            src.success("commands.version.name", {"TuffMC 26.1"}, false);
            src.success("commands.version.data", {"4786"}, false);
            src.success("commands.version.series", {"main"}, false);
            src.success("commands.version.protocol", {"775", "0x307"}, false);
            src.success("commands.version.stable.yes", {}, false);
            return 1;
          }));
}

// ---------------------------------------------------------------------------
// 17. /transfer
// ---------------------------------------------------------------------------

void registerTransferCommand(Dispatcher &dispatcher) {
  auto runTransfer = [](const Context &ctx, Source &src,
                        const std::string &hostname, int port,
                        const std::vector<ServerPlayer *> &players) -> int {
    if (players.empty()) {
      src.failure("commands.transfer.error.no_players");
      return 0;
    }
    std::vector<int> ids;
    ids.reserve(players.size());
    for (const ServerPlayer *p : players) {
      if (p)
        ids.push_back(p->id);
    }
    const int affected = ctx.transferPlayer
                             ? ctx.transferPlayer(ids, hostname, port)
                             : static_cast<int>(ids.size());
    if (players.size() == 1 && players.front()) {
      src.success("commands.transfer.success.single",
                  {players.front()->username, hostname, std::to_string(port)},
                  true);
    } else {
      src.success("commands.transfer.success.multiple",
                  {std::to_string(affected), hostname, std::to_string(port)},
                  true);
    }
    return affected;
  };

  dispatcher.registerCommand(
      literal("transfer")
          .requiresPermission(3)
          .then(
              argument("hostname", Node::ArgumentKind::StringQuotable)
                  .executes([runTransfer](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                    auto *sp = dynamic_cast<ServerPlayer *>(src.entity);
                    if (!sp) {
                      src.failure("permissions.requires.player");
                      return 0;
                    }
                    return runTransfer(ctx, src, cc.getString("hostname"),
                                       25565, {sp});
                  })
                  .then(
                      argument("port", Node::ArgumentKind::Integer)
                          .bounds(1.0, 65535.0)
                          .executes([runTransfer](
                                        const Context &ctx, Source &src,
                                        const CommandContext &cc) -> int {
                            auto *sp = dynamic_cast<ServerPlayer *>(src.entity);
                            if (!sp) {
                              src.failure("permissions.requires.player");
                              return 0;
                            }
                            return runTransfer(ctx, src,
                                               cc.getString("hostname"),
                                               cc.getInt("port"), {sp});
                          })
                          .then(argument("players", Node::ArgumentKind::Players)
                                    .executes([runTransfer](
                                                  const Context &ctx,
                                                  Source &src,
                                                  const CommandContext &cc)
                                                  -> int {
                                      return runTransfer(
                                          ctx, src, cc.getString("hostname"),
                                          cc.getInt("port"),
                                          cc.getSelector("players").findPlayers(
                                              ctx, src));
                                    })))));
}

// ---------------------------------------------------------------------------
// 18. /fetchprofile
// ---------------------------------------------------------------------------

namespace {

std::string formatEntityUuidCanonical(const std::array<std::int32_t, 4> &w) {
  std::uint32_t w0 = static_cast<std::uint32_t>(w[0]);
  std::uint32_t w1 = static_cast<std::uint32_t>(w[1]);
  std::uint32_t w2 = static_cast<std::uint32_t>(w[2]);
  std::uint32_t w3 = static_cast<std::uint32_t>(w[3]);
  char buf[40];
  std::snprintf(buf, sizeof(buf),
                "%08x-%04x-%04x-%04x-%04x%08x",
                w0,
                (w1 >> 16) & 0xffffu,
                w1 & 0xffffu,
                (w2 >> 16) & 0xffffu,
                w2 & 0xffffu,
                w3);
  return std::string(buf);
}

const ServerPlayer *findOnlinePlayerByName(const Context &ctx, const Source &src,
                                           std::string_view name) {
  auto scan = [&](const World *w) -> const ServerPlayer * {
    if (!w)
      return nullptr;
    for (const auto &ent : w->entities) {
      if (ent && ent->isPlayer() && !ent->isRemoved()) {
        const auto *sp = static_cast<const ServerPlayer *>(ent.get());
        if (sp->username == name)
          return sp;
      }
    }
    return nullptr;
  };
  if (const auto *hit = scan(resolveWorld(ctx, src)))
    return hit;
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world) {
        if (const auto *hit = scan(lvl->world.get()))
          return hit;
      }
    }
  }
  return nullptr;
}

const ServerPlayer *
findOnlinePlayerByUuid(const Context &ctx, const Source &src,
                       const std::array<std::int32_t, 4> &words) {
  auto scan = [&](const World *w) -> const ServerPlayer * {
    if (!w)
      return nullptr;
    for (const auto &ent : w->entities) {
      if (ent && ent->isPlayer() && !ent->isRemoved() && ent->uuid == words) {
        return static_cast<const ServerPlayer *>(ent.get());
      }
    }
    return nullptr;
  };
  if (const auto *hit = scan(resolveWorld(ctx, src)))
    return hit;
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world) {
        if (const auto *hit = scan(lvl->world.get()))
          return hit;
      }
    }
  }
  return nullptr;
}

std::optional<std::uint32_t> chatColorNameToRgb(std::string_view name) noexcept {
  struct ColorPair {
    std::string_view name;
    std::uint32_t rgb;
  };
  static constexpr std::array<ColorPair, 16> kColors{{
      {"black", 0x000000},
      {"dark_blue", 0x0000AA},
      {"dark_green", 0x00AA00},
      {"dark_aqua", 0x00AAAA},
      {"dark_red", 0xAA0000},
      {"dark_purple", 0xAA00AA},
      {"gold", 0xFFAA00},
      {"gray", 0xAAAAAA},
      {"dark_gray", 0x555555},
      {"blue", 0x5555FF},
      {"green", 0x55FF55},
      {"aqua", 0x55FFFF},
      {"red", 0xFF5555},
      {"light_purple", 0xFF55FF},
      {"yellow", 0xFFFF55},
      {"white", 0xFFFFFF},
  }};
  for (const auto &c : kColors) {
    if (c.name == name)
      return c.rgb;
  }
  return std::nullopt;
}

std::optional<std::uint32_t> parseHexColorArg(std::string_view raw) noexcept {
  auto hexDigit = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
      return 10 + (c - 'A');
    return -1;
  };
  if (raw.size() == 3) {
    const int r = hexDigit(raw[0]);
    const int g = hexDigit(raw[1]);
    const int b = hexDigit(raw[2]);
    if (r < 0 || g < 0 || b < 0)
      return std::nullopt;
    return static_cast<std::uint32_t>(((r * 17) << 16) | ((g * 17) << 8) |
                                      (b * 17));
  }
  if (raw.size() == 6) {
    std::uint32_t rgb = 0;
    for (char c : raw) {
      const int d = hexDigit(c);
      if (d < 0)
        return std::nullopt;
      rgb = (rgb << 4) | static_cast<std::uint32_t>(d);
    }
    return rgb;
  }
  return std::nullopt;
}

Context::WaypointIcon readEntityWaypointIcon(const Entity &e) {
  Context::WaypointIcon icon;
  if (!e.extraNbt || !e.extraNbt->isCompound())
    return icon;
  const nbt::Tag *tag = e.extraNbt->get("locator_bar_icon");
  if (!tag || !tag->isCompound())
    return icon;
  if (const nbt::Tag *styleTag = tag->get("style");
      styleTag && styleTag->isString()) {
    icon.style = styleTag->asString();
  }
  if (const nbt::Tag *colorTag = tag->get("color");
      colorTag && colorTag->isInt()) {
    icon.color =
        static_cast<std::uint32_t>(colorTag->asNumber()) & 0xFFFFFFu;
  }
  return icon;
}

void writeEntityWaypointIcon(Entity &e, const Context::WaypointIcon &icon) {
  if (!icon.hasData()) {
    if (e.extraNbt && e.extraNbt->isCompound())
      e.extraNbt->erase("locator_bar_icon");
    return;
  }
  if (!e.extraNbt || !e.extraNbt->isCompound())
    e.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("style", nbt::Tag::makeString(icon.style));
  if (icon.color.has_value()) {
    tag.put("color",
            nbt::Tag::makeInt(static_cast<std::int32_t>(*icon.color & 0xFFFFFFu)));
  }
  e.extraNbt->put("locator_bar_icon", std::move(tag));
}

bool isUuidLiveInContext(const Context &ctx, const Source &src,
                         const std::array<std::int32_t, 4> &uuid) {
  auto hasInWorld = [&](const World *w) -> bool {
    if (!w)
      return false;
    for (const auto &ent : w->entities) {
      if (ent && !ent->isRemoved() && ent->uuid == uuid)
        return true;
    }
    return false;
  };
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && hasInWorld(lvl->world.get()))
        return true;
    }
    return false;
  }
  return hasInWorld(resolveWorld(ctx, src));
}

void pruneOwnedWaypointIcons(const Context &ctx, const Source &src) {
  if (!ctx.ownedWaypointIcons || ctx.ownedWaypointIcons->empty())
    return;
  for (auto it = ctx.ownedWaypointIcons->begin();
       it != ctx.ownedWaypointIcons->end();) {
    if (!isUuidLiveInContext(ctx, src, it->first)) {
      it = ctx.ownedWaypointIcons->erase(it);
    } else {
      ++it;
    }
  }
}

bool isWaypointTransmitter(const Entity &e) {
  if (e.isRemoved() || !e.isLiving())
    return false;
  const auto &living = static_cast<const LivingEntity &>(e);
  const auto *inst =
      living.attributes().getInstance(AttributeId::WaypointTransmitRange);
  return inst != nullptr && inst->getValue() > 0.0;
}

} // namespace

void registerFetchProfileCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("fetchprofile")
          .requiresPermission(2)
          .then(literal("name").then(
              argument("name", Node::ArgumentKind::StringGreedy)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    const std::string &name = cc.getString("name");
                    if (ctx.fetchProfile) {
                      return ctx.fetchProfile(src, name, false) ? 1 : 0;
                    }
                    if (const ServerPlayer *sp =
                            findOnlinePlayerByName(ctx, src, name)) {
                      src.success("commands.fetchprofile.name.success",
                                  {sp->username,
                                   formatEntityUuidCanonical(sp->uuid)},
                                  false);
                      return 1;
                    }
                    src.failure("commands.fetchprofile.name.failure", {name});
                    return 0;
                  })))
          .then(literal("id").then(
              argument("id", Node::ArgumentKind::Uuid)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    const UuidValue &uuid = cc.getUuid("id");
                    if (ctx.fetchProfile) {
                      return ctx.fetchProfile(src, uuid.canonical, true) ? 1
                                                                         : 0;
                    }
                    if (const ServerPlayer *sp =
                            findOnlinePlayerByUuid(ctx, src, uuid.words)) {
                      src.success("commands.fetchprofile.id.success",
                                  {uuid.canonical, sp->username}, false);
                      return 1;
                    }
                    src.failure("commands.fetchprofile.id.failure",
                                {uuid.canonical});
                    return 0;
                  })))
          .then(literal("entity").then(
              argument("entity", Node::ArgumentKind::EntitySingle)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    CommandSyntaxError err;
                    Entity *ent = cc.getSelector("entity")
                                      .findSingleEntity(ctx, src, &err);
                    if (!ent) {
                      src.failure(err.key.empty()
                                      ? "argument.entity.notfound.entity"
                                      : err.key,
                                  err.args);
                      return 0;
                    }
                    if (!ent->isPlayer()) {
                      src.failure("commands.fetchprofile.no_profile",
                                  {cmdEntityDisplayName(*ent)});
                      return 0;
                    }
                    const auto &sp = static_cast<const ServerPlayer &>(*ent);
                    src.success("commands.fetchprofile.entity.success",
                                {sp.username,
                                 formatEntityUuidCanonical(sp.uuid)},
                                false);
                    return 1;
                  }))));
}

// ---------------------------------------------------------------------------
// 19. /waypoint
// ---------------------------------------------------------------------------

void registerWaypointCommand(Dispatcher &dispatcher) {
  auto mutateWaypoint = [](const Context &ctx, Source &src,
                           const CommandContext &cc, auto mutator) -> bool {
    CommandSyntaxError err;
    Entity *ent =
        cc.getSelector("waypoint").findSingleEntity(ctx, src, &err);
    if (!ent) {
      src.failure(err.key.empty() ? "argument.entity.notfound.entity"
                                  : err.key,
                  err.args);
      return false;
    }
    if (!isWaypointTransmitter(*ent)) {
      src.failure("argument.waypoint.invalid");
      return false;
    }
    pruneOwnedWaypointIcons(ctx, src);
    // Entity extraNbt["locator_bar_icon"] is the single mutable source of truth:
    // external/owned maps are strictly updated as read-only mirrors so a stale
    // context cache can never resurrect a reset made by another context or
    // overwrite entity state.
    Context::WaypointIcon iconCopy = readEntityWaypointIcon(*ent);
    mutator(iconCopy);
    writeEntityWaypointIcon(*ent, iconCopy);
    if (ctx.waypointIcons) {
      if (iconCopy.hasData()) {
        (*ctx.waypointIcons)[ent->uuid] = iconCopy;
      } else {
        ctx.waypointIcons->erase(ent->uuid);
      }
    }
    if (ctx.ownedWaypointIcons) {
      if (iconCopy.hasData()) {
        (*ctx.ownedWaypointIcons)[ent->uuid] = iconCopy;
      } else {
        ctx.ownedWaypointIcons->erase(ent->uuid);
      }
    }
    if (ctx.waypointChanged)
      ctx.waypointChanged(*ent, iconCopy);
    return true;
  };

  dispatcher.registerCommand(
      literal("waypoint")
          .requiresPermission(2)
          .then(literal("list").executes([](const Context &ctx, Source &src,
                                            const CommandContext &) -> int {
            pruneOwnedWaypointIcons(ctx, src);
            World *w = resolveWorld(ctx, src);
            if (!w)
              return 0;
            std::vector<std::string> names;
            for (const auto &ent : w->entities) {
              if (ent && isWaypointTransmitter(*ent))
                names.push_back(cmdEntityDisplayName(*ent));
            }
            if (names.empty()) {
              src.success("commands.waypoint.list.empty", {w->dimensionId()},
                          false);
              return 0;
            }
            std::string joined;
            for (std::size_t i = 0; i < names.size(); ++i) {
              if (i > 0)
                joined += ", ";
              joined += names[i];
            }
            src.success("commands.waypoint.list.success",
                        {std::to_string(names.size()), w->dimensionId(), joined},
                        false);
            return static_cast<int>(names.size());
          }))
          .then(
              literal("modify")
                  .then(
                      argument("waypoint", Node::ArgumentKind::EntitySingle)
                          .then(
                              literal("color")
                                  .then(literal("reset").executes(
                                      [mutateWaypoint](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                                        if (!mutateWaypoint(
                                                ctx, src, cc,
                                                [](Context::WaypointIcon &ic) {
                                                  ic.color.reset();
                                                })) {
                                          return 0;
                                        }
                                        src.success(
                                            "commands.waypoint.modify.color.reset",
                                            {}, false);
                                        return 0;
                                      }))
                                  .then(
                                      literal("hex").then(
                                          argument("color",
                                                   Node::ArgumentKind::StringWord)
                                              .executes([mutateWaypoint](
                                                            const Context &ctx,
                                                            Source &src,
                                                            const CommandContext
                                                                &cc) -> int {
                                                const auto rgb =
                                                    parseHexColorArg(
                                                        cc.getString("color"));
                                                if (!rgb) {
                                                  src.failure(
                                                      "argument.hexcolor.invalid");
                                                  return 0;
                                                }
                                                if (!mutateWaypoint(
                                                        ctx, src, cc,
                                                        [rgb](
                                                            Context::WaypointIcon
                                                                &ic) {
                                                          ic.color = *rgb;
                                                        })) {
                                                  return 0;
                                                }
                                                char hexBuf[8];
                                                std::snprintf(hexBuf,
                                                              sizeof(hexBuf),
                                                              "%06X", *rgb);
                                                src.success(
                                                    "commands.waypoint.modify.color",
                                                    {std::string(hexBuf)},
                                                    false);
                                                return 0;
                                              })))
                                  .then(
                                      argument("color",
                                               Node::ArgumentKind::Color)
                                          .executes([mutateWaypoint](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                            const std::string &cname =
                                                cc.getString("color");
                                            const auto rgb =
                                                chatColorNameToRgb(cname);
                                            if (!rgb) {
                                              src.failure(
                                                  "argument.color.invalid",
                                                  {cname});
                                              return 0;
                                            }
                                            if (!mutateWaypoint(
                                                    ctx, src, cc,
                                                    [rgb](
                                                        Context::WaypointIcon
                                                            &ic) {
                                                      ic.color = *rgb;
                                                    })) {
                                              return 0;
                                            }
                                            src.success(
                                                "commands.waypoint.modify.color",
                                                {cname}, false);
                                            return 0;
                                          })))
                          .then(
                              literal("style")
                                  .then(literal("reset").executes(
                                      [mutateWaypoint](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                                        if (!mutateWaypoint(
                                                ctx, src, cc,
                                                [](Context::WaypointIcon &ic) {
                                                  ic.style = "minecraft:default";
                                                })) {
                                          return 0;
                                        }
                                        src.success(
                                            "commands.waypoint.modify.style",
                                            {}, false);
                                        return 0;
                                      }))
                                  .then(literal("set").then(
                                      argument("style",
                                               Node::ArgumentKind::Identifier)
                                          .executes([mutateWaypoint](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                            const std::string styleId =
                                                normalizeResourceId(
                                                    cc.getString("style"));
                                            if (!mutateWaypoint(
                                                    ctx, src, cc,
                                                    [&styleId](
                                                        Context::WaypointIcon
                                                            &ic) {
                                                      ic.style = styleId;
                                                    })) {
                                              return 0;
                                            }
                                            src.success(
                                                "commands.waypoint.modify.style",
                                                {}, false);
                                            return 0;
                                          })))))));
}

// ---------------------------------------------------------------------------
// 20. /dialog
// ---------------------------------------------------------------------------

void registerDialogCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("dialog")
          .requiresPermission(2)
          .then(literal("show").then(
              argument("targets", Node::ArgumentKind::Players)
                  .then(argument("dialog", Node::ArgumentKind::StringGreedy)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              const auto players =
                                  cc.getSelector("targets").findPlayers(ctx,
                                                                        src);
                              if (players.empty()) {
                                src.failure("argument.entity.notfound.player");
                                return 0;
                              }
                              std::vector<int> ids;
                              ids.reserve(players.size());
                              for (const ServerPlayer *p : players) {
                                if (p)
                                  ids.push_back(p->id);
                              }
                              const std::string &dialogSpec =
                                  cc.getString("dialog");
                              const int count =
                                  ctx.showDialog
                                      ? ctx.showDialog(ids, dialogSpec)
                                      : static_cast<int>(ids.size());
                              if (players.size() == 1 && players.front()) {
                                src.success("commands.dialog.show.single",
                                            {players.front()->username}, true);
                              } else {
                                src.success("commands.dialog.show.multiple",
                                            {std::to_string(count)}, true);
                              }
                              return count;
                            }))))
          .then(literal("clear").then(
              argument("targets", Node::ArgumentKind::Players)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    const auto players =
                        cc.getSelector("targets").findPlayers(ctx, src);
                    if (players.empty()) {
                      src.failure("argument.entity.notfound.player");
                      return 0;
                    }
                    std::vector<int> ids;
                    ids.reserve(players.size());
                    for (const ServerPlayer *p : players) {
                      if (p)
                        ids.push_back(p->id);
                    }
                    const int count = ctx.clearDialog
                                          ? ctx.clearDialog(ids)
                                          : static_cast<int>(ids.size());
                    if (players.size() == 1 && players.front()) {
                      src.success("commands.dialog.clear.single",
                                  {players.front()->username}, true);
                    } else {
                      src.success("commands.dialog.clear.multiple",
                                  {std::to_string(count)}, true);
                    }
                    return count;
                  }))));
}


} // namespace tuff::command
