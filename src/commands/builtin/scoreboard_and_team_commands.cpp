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
// 2. /scoreboard
// ---------------------------------------------------------------------------

void registerScoreboardCommand(Dispatcher &dispatcher) {
  auto listObjectivesFn = [](const Context &ctx, Source &src,
                             const CommandContext &) -> int {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    if (!sb)
      return 0;
    const auto list = sb->listObjectives();
    if (list.empty()) {
      src.success("commands.scoreboard.objectives.list.empty", {}, false);
    } else {
      src.success("commands.scoreboard.objectives.list.success",
                  {std::to_string(list.size())}, false);
    }
    return static_cast<int>(list.size());
  };

  auto addObjectiveFn = [](const Context &ctx, Source &src,
                           const CommandContext &cc,
                           bool hasDisplay) -> int {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    if (!sb)
      return 0;
    const std::string &name = cc.getString("objective");
    const std::string &criteria = cc.getString("criteria");
    const std::string display =
        hasDisplay ? componentToPlainText(cc.getNbt("displayName")) : name;
    std::string errKey;
    Objective *obj = sb->addObjective(
        name, criteria, display, defaultRenderTypeForCriteria(criteria), false,
        {}, &errKey);
    if (!obj) {
      src.failure(errKey.empty() ? "commands.scoreboard.objectives.add.duplicate"
                                 : errKey);
      return 0;
    }
    src.success("commands.scoreboard.objectives.add.success",
                {std::string(obj->effectiveDisplayName())}, true);
    return static_cast<int>(sb->listObjectives().size());
  };

  auto objectivesModify =
      literal("modify").then(
          argument("objective", Node::ArgumentKind::Objective)
              .then(literal("displayname").then(
                  argument("displayName", Node::ArgumentKind::Component)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->displayName =
                            componentToPlainText(cc.getNbt("displayName"));
                        src.success(
                            "commands.scoreboard.objectives.modify.displayname",
                            {obj->name, obj->displayName}, true);
                        return 0;
                      })))
              .then(
                  literal("rendertype")
                      .then(literal("hearts").executes([](const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->renderType = ScoreRenderType::Hearts;
                        src.success(
                            "commands.scoreboard.objectives.modify.rendertype",
                            {}, true);
                        return 0;
                      }))
                      .then(literal("integer").executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->renderType = ScoreRenderType::Integer;
                        src.success(
                            "commands.scoreboard.objectives.modify.rendertype",
                            {}, true);
                        return 0;
                      })))
              .then(literal("displayautoupdate").then(
                  argument("value", Node::ArgumentKind::Bool)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->displayAutoUpdate = cc.getBool("value");
                        src.success(
                            "commands.scoreboard.objectives.modify.displayAutoUpdate",
                            {}, true);
                        return 0;
                      })))
              .then(
                  literal("numberformat")
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->numberFormat = {};
                        return 0;
                      })
                      .then(literal("blank").executes([](const Context &ctx,
                                                         Source &src,
                                                         const CommandContext
                                                             &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->numberFormat = {ScoreNumberFormat::Kind::Blank,
                                             {}};
                        return 0;
                      }))
                      .then(literal("fixed").then(
                          argument("component", Node::ArgumentKind::Component)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj) {
                                  src.failure("arguments.objective.notFound",
                                              {cc.getString("objective")});
                                  return 0;
                                }
                                obj->numberFormat = {
                                    ScoreNumberFormat::Kind::Fixed,
                                    cc.getNbt("component")};
                                return 0;
                              })))
                      .then(literal("styled").then(
                          argument("style", Node::ArgumentKind::Style)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj) {
                                  src.failure("arguments.objective.notFound",
                                              {cc.getString("objective")});
                                  return 0;
                                }
                                obj->numberFormat = {
                                    ScoreNumberFormat::Kind::Styled,
                                    cc.getNbt("style")};
                                return 0;
                              })))));

  auto objectivesNode =
      literal("objectives")
          .then(literal("list").executes(listObjectivesFn))
          .then(
              literal("add").then(
                  argument("objective", Node::ArgumentKind::Objective)
                      .then(
                          argument("criteria",
                                   Node::ArgumentKind::ObjectiveCriteria)
                              .executes([addObjectiveFn](
                                            const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                                return addObjectiveFn(ctx, src, cc, false);
                              })
                              .then(argument("displayName",
                                             Node::ArgumentKind::Component)
                                        .executes(
                                            [addObjectiveFn](
                                                const Context &ctx, Source &src,
                                                const CommandContext &cc)
                                                -> int {
                                              return addObjectiveFn(ctx, src,
                                                                    cc, true);
                                            })))))
          .then(literal("remove").then(
              argument("objective", Node::ArgumentKind::Objective)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    const std::string &name = cc.getString("objective");
                    const Objective *obj = sb ? sb->getObjective(name) : nullptr;
                    if (!obj) {
                      src.failure("arguments.objective.notFound", {name});
                      return 0;
                    }
                    const std::string display(obj->effectiveDisplayName());
                    sb->removeObjective(name);
                    src.success("commands.scoreboard.objectives.remove.success",
                                {display}, true);
                    return static_cast<int>(sb->listObjectives().size());
                  })))
          .then(
              literal("setdisplay")
                  .then(
                      argument("slot", Node::ArgumentKind::ScoreboardSlot)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            Scoreboard *sb = resolveScoreboard(ctx, src);
                            const auto slot =
                                parseDisplaySlot(cc.getString("slot"));
                            if (!sb || !slot)
                              return 0;
                            if (sb->getDisplayObjective(*slot) == nullptr) {
                              src.failure(
                                  "commands.scoreboard.objectives.display.alreadyEmpty");
                              return 0;
                            }
                            sb->setDisplayObjective(*slot, "");
                            src.success(
                                "commands.scoreboard.objectives.display.cleared",
                                {std::string(displaySlotName(*slot))}, true);
                            return 0;
                          })
                          .then(argument("objective",
                                         Node::ArgumentKind::Objective)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                      Scoreboard *sb =
                                          resolveScoreboard(ctx, src);
                                      const auto slot = parseDisplaySlot(
                                          cc.getString("slot"));
                                      if (!sb || !slot)
                                        return 0;
                                      const Objective *obj = sb->getObjective(
                                          cc.getString("objective"));
                                      if (!obj) {
                                        src.failure(
                                            "arguments.objective.notFound",
                                            {cc.getString("objective")});
                                        return 0;
                                      }
                                      if (sb->getDisplayObjective(*slot) ==
                                          obj) {
                                        src.failure(
                                            "commands.scoreboard.objectives.display.alreadySet");
                                        return 0;
                                      }
                                      sb->setDisplayObjective(*slot, obj->name);
                                      src.success(
                                          "commands.scoreboard.objectives.display.set",
                                          {std::string(displaySlotName(*slot)),
                                           std::string(
                                               obj->effectiveDisplayName())},
                                          true);
                                      return 0;
                                    }))))
          .then(std::move(objectivesModify));

  auto playersDisplayNode =
      literal("display")
          .then(
              literal("name").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj) {
                                  src.failure("arguments.objective.notFound",
                                              {cc.getString("objective")});
                                  return 0;
                                }
                                const auto holders =
                                    cc.getScoreHolder("targets").resolve(ctx,
                                                                         src);
                                for (const std::string &h : holders) {
                                  if (Score *s = sb->getOrCreatePlayerScore(
                                          h, obj->name)) {
                                    s->display.reset();
                                  }
                                }
                                return static_cast<int>(holders.size());
                              })
                              .then(argument("name",
                                             Node::ArgumentKind::Component)
                                        .executes(
                                            [](const Context &ctx, Source &src,
                                               const CommandContext &cc)
                                                -> int {
                                              Scoreboard *sb =
                                                  resolveScoreboard(ctx, src);
                                              Objective *obj =
                                                  sb ? sb->getObjective(
                                                           cc.getString(
                                                               "objective"))
                                                     : nullptr;
                                              if (!obj) {
                                                src.failure(
                                                    "arguments.objective.notFound",
                                                    {cc.getString(
                                                        "objective")});
                                                return 0;
                                              }
                                              const auto holders =
                                                  cc.getScoreHolder("targets")
                                                      .resolve(ctx, src);
                                              const std::string text =
                                                  componentToPlainText(
                                                      cc.getNbt("name"));
                                              for (const std::string &h :
                                                   holders) {
                                                if (Score *s =
                                                        sb->getOrCreatePlayerScore(
                                                            h, obj->name)) {
                                                  s->display = text;
                                                }
                                              }
                                              return static_cast<int>(
                                                  holders.size());
                                            })))))
          .then(
              literal("numberformat").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj)
                                  return 0;
                                const auto holders =
                                    cc.getScoreHolder("targets").resolve(ctx,
                                                                         src);
                                for (const std::string &h : holders) {
                                  if (Score *s = sb->getOrCreatePlayerScore(
                                          h, obj->name)) {
                                    s->numberFormat = {};
                                  }
                                }
                                return static_cast<int>(holders.size());
                              })
                              .then(literal("blank").executes(
                                  [](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                                    Scoreboard *sb =
                                        resolveScoreboard(ctx, src);
                                    Objective *obj =
                                        sb ? sb->getObjective(
                                                 cc.getString("objective"))
                                           : nullptr;
                                    if (!obj)
                                      return 0;
                                    const auto holders =
                                        cc.getScoreHolder("targets").resolve(
                                            ctx, src);
                                    for (const std::string &h : holders) {
                                      if (Score *s = sb->getOrCreatePlayerScore(
                                              h, obj->name)) {
                                        s->numberFormat = {
                                            ScoreNumberFormat::Kind::Blank, {}};
                                      }
                                    }
                                    return static_cast<int>(holders.size());
                                  }))
                              .then(literal("fixed").then(
                                  argument("component",
                                           Node::ArgumentKind::Component)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cc)
                                                    -> int {
                                        Scoreboard *sb =
                                            resolveScoreboard(ctx, src);
                                        Objective *obj =
                                            sb ? sb->getObjective(
                                                     cc.getString("objective"))
                                               : nullptr;
                                        if (!obj)
                                          return 0;
                                        const auto holders =
                                            cc.getScoreHolder("targets")
                                                .resolve(ctx, src);
                                        const nbt::Tag &comp =
                                            cc.getNbt("component");
                                        for (const std::string &h : holders) {
                                          if (Score *s =
                                                  sb->getOrCreatePlayerScore(
                                                      h, obj->name)) {
                                            s->numberFormat = {
                                                ScoreNumberFormat::Kind::Fixed,
                                                comp};
                                          }
                                        }
                                        return static_cast<int>(holders.size());
                                      })))
                              .then(literal("styled").then(
                                  argument("style", Node::ArgumentKind::Style)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cc)
                                                    -> int {
                                        Scoreboard *sb =
                                            resolveScoreboard(ctx, src);
                                        Objective *obj =
                                            sb ? sb->getObjective(
                                                     cc.getString("objective"))
                                               : nullptr;
                                        if (!obj)
                                          return 0;
                                        const auto holders =
                                            cc.getScoreHolder("targets")
                                                .resolve(ctx, src);
                                        const nbt::Tag &st = cc.getNbt("style");
                                        for (const std::string &h : holders) {
                                          if (Score *s =
                                                  sb->getOrCreatePlayerScore(
                                                      h, obj->name)) {
                                            s->numberFormat = {
                                                ScoreNumberFormat::Kind::Styled,
                                                st};
                                          }
                                        }
                                        return static_cast<int>(holders.size());
                                      }))))));

  auto playersNode =
      literal("players")
          .then(
              literal("list")
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    if (!sb)
                      return 0;
                    const auto tracked = sb->getTrackedPlayers();
                    if (tracked.empty()) {
                      src.success("commands.scoreboard.players.list.empty", {},
                                  false);
                    } else {
                      src.success("commands.scoreboard.players.list.success",
                                  {std::to_string(tracked.size())}, false);
                    }
                    return static_cast<int>(tracked.size());
                  })
                  .then(argument("target",
                                 Node::ArgumentKind::ScoreHolderSingle)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              Scoreboard *sb = resolveScoreboard(ctx, src);
                              if (!sb)
                                return 0;
                              const auto names =
                                  cc.getScoreHolder("target").resolve(ctx, src);
                              if (names.size() != 1) {
                                src.failure(
                                    "argument.entity.notfound.entity");
                                return 0;
                              }
                              const auto scores =
                                  sb->listPlayerScores(names.front());
                              if (scores.empty()) {
                                src.success(
                                    "commands.scoreboard.players.list.entity.empty",
                                    {names.front()}, false);
                              } else {
                                src.success(
                                    "commands.scoreboard.players.list.entity.success",
                                    {std::to_string(scores.size()),
                                     names.front()},
                                    false);
                              }
                              return static_cast<int>(scores.size());
                            })))
          .then(
              literal("get").then(
                  argument("target", Node::ArgumentKind::ScoreHolderSingle)
                      .then(argument("objective",
                                     Node::ArgumentKind::Objective)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  if (!sb)
                                    return 0;
                                  const Objective *obj = sb->getObjective(
                                      cc.getString("objective"));
                                  if (!obj) {
                                    src.failure("arguments.objective.notFound",
                                                {cc.getString("objective")});
                                    return 0;
                                  }
                                  const auto names =
                                      cc.getScoreHolder("target").resolve(ctx,
                                                                          src);
                                  if (names.size() != 1) {
                                    src.failure(
                                        "argument.entity.notfound.entity");
                                    return 0;
                                  }
                                  const Score *sc = sb->getPlayerScoreInfo(
                                      names.front(), obj->name);
                                  if (!sc) {
                                    src.failure(
                                        "commands.scoreboard.players.get.null",
                                        {obj->name, names.front()});
                                    return 0;
                                  }
                                  src.success(
                                      "commands.scoreboard.players.get.success",
                                      {names.front(),
                                       std::to_string(sc->value), obj->name},
                                      false);
                                  return sc->value;
                                }))))
          .then(
              literal("set").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .then(argument("score",
                                             Node::ArgumentKind::Integer)
                                        .executes([](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cc)
                                                      -> int {
                                          Scoreboard *sb =
                                              resolveScoreboard(ctx, src);
                                          if (!sb)
                                            return 0;
                                          Objective *obj = sb->getObjective(
                                              cc.getString("objective"));
                                          if (!obj) {
                                            src.failure(
                                                "arguments.objective.notFound",
                                                {cc.getString("objective")});
                                            return 0;
                                          }
                                          if (obj->readOnly ||
                                              isReadOnlyObjectiveCriteria(
                                                  obj->criteria)) {
                                            src.failure(
                                                "arguments.objective.readonly",
                                                {obj->name});
                                            return 0;
                                          }
                                          const auto names =
                                              cc.getScoreHolder("targets")
                                                  .resolve(ctx, src);
                                          if (names.empty()) {
                                            src.failure(
                                                "argument.scoreHolder.empty");
                                            return 0;
                                          }
                                          const int val = cc.getInt("score");
                                          for (const std::string &h : names) {
                                            if (Score *sc =
                                                    sb->getOrCreatePlayerScore(
                                                        h, obj->name)) {
                                              sc->value = val;
                                            }
                                          }
                                          src.success(
                                              names.size() == 1
                                                  ? "commands.scoreboard.players.set.success.single"
                                                  : "commands.scoreboard.players.set.success.multiple",
                                              {std::string(
                                                   obj->effectiveDisplayName()),
                                               names.size() == 1
                                                   ? names.front()
                                                   : std::to_string(
                                                         names.size()),
                                               std::to_string(val)},
                                              true);
                                          return val *
                                                 static_cast<int>(names.size());
                                        })))))
          .then(
              literal("add").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .then(argument("score",
                                             Node::ArgumentKind::Integer)
                                        .min(0.0)
                                        .executes([](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cc)
                                                      -> int {
                                          Scoreboard *sb =
                                              resolveScoreboard(ctx, src);
                                          if (!sb)
                                            return 0;
                                          Objective *obj = sb->getObjective(
                                              cc.getString("objective"));
                                          if (!obj) {
                                            src.failure(
                                                "arguments.objective.notFound",
                                                {cc.getString("objective")});
                                            return 0;
                                          }
                                          if (obj->readOnly ||
                                              isReadOnlyObjectiveCriteria(
                                                  obj->criteria)) {
                                            src.failure(
                                                "arguments.objective.readonly",
                                                {obj->name});
                                            return 0;
                                          }
                                          const auto names =
                                              cc.getScoreHolder("targets")
                                                  .resolve(ctx, src);
                                          if (names.empty()) {
                                            src.failure(
                                                "argument.scoreHolder.empty");
                                            return 0;
                                          }
                                          const int delta = cc.getInt("score");
                                          int sum = 0;
                                          for (const std::string &h : names) {
                                            if (Score *sc =
                                                    sb->getOrCreatePlayerScore(
                                                        h, obj->name)) {
                                              sc->value = wrapInt32Add(
                                                  sc->value, delta);
                                              sum += sc->value;
                                            }
                                          }
                                          src.success(
                                              names.size() == 1
                                                  ? "commands.scoreboard.players.add.success.single"
                                                  : "commands.scoreboard.players.add.success.multiple",
                                              {std::to_string(delta),
                                               std::string(
                                                   obj->effectiveDisplayName()),
                                               names.size() == 1
                                                   ? names.front()
                                                   : std::to_string(
                                                         names.size()),
                                               std::to_string(sum)},
                                              true);
                                          return sum;
                                        })))))
          .then(
              literal("remove").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .then(argument("score",
                                             Node::ArgumentKind::Integer)
                                        .min(0.0)
                                        .executes([](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cc)
                                                      -> int {
                                          Scoreboard *sb =
                                              resolveScoreboard(ctx, src);
                                          if (!sb)
                                            return 0;
                                          Objective *obj = sb->getObjective(
                                              cc.getString("objective"));
                                          if (!obj) {
                                            src.failure(
                                                "arguments.objective.notFound",
                                                {cc.getString("objective")});
                                            return 0;
                                          }
                                          if (obj->readOnly ||
                                              isReadOnlyObjectiveCriteria(
                                                  obj->criteria)) {
                                            src.failure(
                                                "arguments.objective.readonly",
                                                {obj->name});
                                            return 0;
                                          }
                                          const auto names =
                                              cc.getScoreHolder("targets")
                                                  .resolve(ctx, src);
                                          if (names.empty()) {
                                            src.failure(
                                                "argument.scoreHolder.empty");
                                            return 0;
                                          }
                                          const int delta = cc.getInt("score");
                                          int sum = 0;
                                          for (const std::string &h : names) {
                                            if (Score *sc =
                                                    sb->getOrCreatePlayerScore(
                                                        h, obj->name)) {
                                              sc->value = wrapInt32Sub(
                                                  sc->value, delta);
                                              sum += sc->value;
                                            }
                                          }
                                          src.success(
                                              names.size() == 1
                                                  ? "commands.scoreboard.players.remove.success.single"
                                                  : "commands.scoreboard.players.remove.success.multiple",
                                              {std::to_string(delta),
                                               std::string(
                                                   obj->effectiveDisplayName()),
                                               names.size() == 1
                                                   ? names.front()
                                                   : std::to_string(
                                                         names.size()),
                                               std::to_string(sum)},
                                              true);
                                          return sum;
                                        })))))
          .then(
              literal("reset").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        if (!sb)
                          return 0;
                        const auto names =
                            cc.getScoreHolder("targets").resolve(ctx, src);
                        for (const std::string &h : names)
                          sb->resetAllPlayerScores(h);
                        src.success(
                            names.size() == 1
                                ? "commands.scoreboard.players.reset.all.single"
                                : "commands.scoreboard.players.reset.all.multiple",
                            {names.size() == 1
                                 ? names.front()
                                 : std::to_string(names.size())},
                            true);
                        return static_cast<int>(names.size());
                      })
                      .then(argument("objective", Node::ArgumentKind::Objective)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  if (!sb)
                                    return 0;
                                  const Objective *obj = sb->getObjective(
                                      cc.getString("objective"));
                                  if (!obj) {
                                    src.failure("arguments.objective.notFound",
                                                {cc.getString("objective")});
                                    return 0;
                                  }
                                  const auto names =
                                      cc.getScoreHolder("targets").resolve(ctx,
                                                                           src);
                                  for (const std::string &h : names)
                                    sb->resetSinglePlayerScore(h, obj->name);
                                  src.success(
                                      names.size() == 1
                                          ? "commands.scoreboard.players.reset.specific.single"
                                          : "commands.scoreboard.players.reset.specific.multiple",
                                      {std::string(obj->effectiveDisplayName()),
                                       names.size() == 1
                                           ? names.front()
                                           : std::to_string(names.size())},
                                      true);
                                  return static_cast<int>(names.size());
                                }))))
          .then(
              literal("enable").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(argument("objective",
                                     Node::ArgumentKind::Objective)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  if (!sb)
                                    return 0;
                                  Objective *obj = sb->getObjective(
                                      cc.getString("objective"));
                                  if (!obj) {
                                    src.failure("arguments.objective.notFound",
                                                {cc.getString("objective")});
                                    return 0;
                                  }
                                  if (obj->criteria != "trigger") {
                                    src.failure(
                                        "commands.scoreboard.players.enable.invalid");
                                    return 0;
                                  }
                                  const auto names =
                                      cc.getScoreHolder("targets").resolve(ctx,
                                                                           src);
                                  int enabled = 0;
                                  for (const std::string &h : names) {
                                    if (Score *sc = sb->getOrCreatePlayerScore(
                                            h, obj->name)) {
                                      if (sc->locked) {
                                        sc->locked = false;
                                        ++enabled;
                                      }
                                    }
                                  }
                                  if (enabled == 0) {
                                    src.failure(
                                        "commands.scoreboard.players.enable.failed");
                                    return 0;
                                  }
                                  src.success(
                                      names.size() == 1
                                          ? "commands.scoreboard.players.enable.success.single"
                                          : "commands.scoreboard.players.enable.success.multiple",
                                      {std::string(obj->effectiveDisplayName()),
                                       names.size() == 1
                                           ? names.front()
                                           : std::to_string(names.size())},
                                      true);
                                  return enabled;
                                }))))
          .then(
              literal("operation").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("targetObjective",
                                   Node::ArgumentKind::Objective)
                              .then(
                                  argument("operation",
                                           Node::ArgumentKind::Operation)
                                      .then(
                                          argument("source",
                                                   Node::ArgumentKind::
                                                       ScoreHolderMultiple)
                                              .then(argument(
                                                        "sourceObjective",
                                                        Node::ArgumentKind::
                                                            Objective)
                                                        .executes([](const Context
                                                                         &ctx,
                                                                     Source
                                                                         &src,
                                                                     const CommandContext
                                                                         &cc)
                                                                      -> int {
                                                          Scoreboard *sb =
                                                              resolveScoreboard(
                                                                  ctx, src);
                                                          if (!sb)
                                                            return 0;
                                                          Objective *tObj =
                                                              sb->getObjective(
                                                                  cc.getString(
                                                                      "targetObjective"));
                                                          Objective *sObj =
                                                              sb->getObjective(
                                                                  cc.getString(
                                                                      "sourceObjective"));
                                                          if (!tObj || !sObj) {
                                                            src.failure(
                                                                "arguments.objective.notFound");
                                                            return 0;
                                                          }
                                                          const ScoreOperation op =
                                                              cc.getOperation(
                                                                  "operation");
                                                          if (tObj->readOnly ||
                                                              isReadOnlyObjectiveCriteria(
                                                                  tObj->criteria)) {
                                                            src.failure(
                                                                "arguments.objective.readonly",
                                                                {tObj->name});
                                                            return 0;
                                                          }
                                                          if (op == ScoreOperation::Swap &&
                                                              (sObj->readOnly ||
                                                               isReadOnlyObjectiveCriteria(
                                                                   sObj->criteria))) {
                                                            src.failure(
                                                                "arguments.objective.readonly",
                                                                {sObj->name});
                                                            return 0;
                                                          }
                                                          const auto tNames =
                                                              cc.getScoreHolder(
                                                                    "targets")
                                                                  .resolve(ctx,
                                                                           src);
                                                          const auto sNames =
                                                              cc.getScoreHolder(
                                                                    "source")
                                                                  .resolve(ctx,
                                                                           src);
                                                          if (tNames.empty() ||
                                                              sNames.empty()) {
                                                            src.failure(
                                                                "argument.scoreHolder.empty");
                                                            return 0;
                                                          }
                                                          int sum = 0;
                                                          for (const std::string
                                                                   &th :
                                                               tNames) {
                                                            Score *ts =
                                                                sb->getOrCreatePlayerScore(
                                                                    th,
                                                                    tObj->name);
                                                            if (!ts)
                                                              continue;
                                                            for (const std::string
                                                                     &sh :
                                                                 sNames) {
                                                              Score *ss =
                                                                  sb->getOrCreatePlayerScore(
                                                                      sh,
                                                                      sObj->name);
                                                              if (!ss)
                                                                continue;
                                                              switch (op) {
                                                              case ScoreOperation::
                                                                  Assign:
                                                                ts->value =
                                                                    ss->value;
                                                                break;
                                                              case ScoreOperation::
                                                                  Add:
                                                                ts->value =
                                                                    wrapInt32Add(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Subtract:
                                                                ts->value =
                                                                    wrapInt32Sub(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Multiply:
                                                                ts->value =
                                                                    wrapInt32Mul(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Divide:
                                                                if (ss->value ==
                                                                    0) {
                                                                  src.failure(
                                                                      "arguments.operation.div0");
                                                                  return 0;
                                                                }
                                                                ts->value =
                                                                    floorDivInt(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Modulo:
                                                                if (ss->value ==
                                                                    0) {
                                                                  src.failure(
                                                                      "arguments.operation.div0");
                                                                  return 0;
                                                                }
                                                                ts->value =
                                                                    floorModInt(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Min:
                                                                ts->value =
                                                                    std::min(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Max:
                                                                ts->value =
                                                                    std::max(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Swap:
                                                                std::swap(
                                                                    ts->value,
                                                                    ss->value);
                                                                break;
                                                              }
                                                            }
                                                            sum += ts->value;
                                                          }
                                                          src.success(
                                                              tNames.size() == 1
                                                                  ? "commands.scoreboard.players.operation.success.single"
                                                                  : "commands.scoreboard.players.operation.success.multiple",
                                                              {std::string(
                                                                   tObj->effectiveDisplayName()),
                                                               tNames.size() == 1
                                                                   ? tNames
                                                                         .front()
                                                                   : std::to_string(
                                                                         tNames
                                                                             .size()),
                                                               std::to_string(
                                                                   sum)},
                                                              true);
                                                          return sum;
                                                        })))))))
          .then(std::move(playersDisplayNode));

  dispatcher.registerCommand(literal("scoreboard")
                                 .requiresPermission(2)
                                 .then(std::move(objectivesNode))
                                 .then(std::move(playersNode)));
}

// ---------------------------------------------------------------------------
// 3. /team
// ---------------------------------------------------------------------------

void registerTeamCommand(Dispatcher &dispatcher) {
  auto resolveTeam = [](const Context &ctx, Source &src,
                        std::string_view name) -> PlayerTeam * {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    PlayerTeam *team = sb ? sb->getPlayerTeam(name) : nullptr;
    if (!team)
      src.failure("team.notFound", {std::string(name)});
    return team;
  };

  auto addTeamFn = [](const Context &ctx, Source &src, const CommandContext &cc,
                      bool hasDisplay) -> int {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    if (!sb)
      return 0;
    std::string errKey;
    PlayerTeam *team = sb->addPlayerTeam(cc.getString("team"), &errKey);
    if (!team) {
      src.failure(errKey.empty() ? "commands.team.add.duplicate" : errKey);
      return 0;
    }
    if (hasDisplay)
      team->displayName = componentToPlainText(cc.getNbt("displayName"));
    src.success("commands.team.add.success",
                {std::string(team->effectiveDisplayName())}, true);
    return static_cast<int>(sb->listPlayerTeams().size());
  };

  auto modifyNode =
      literal("modify").then(
          argument("team", Node::ArgumentKind::Team)
              .then(literal("displayName").then(
                  argument("displayName", Node::ArgumentKind::Component)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->displayName =
                            componentToPlainText(cc.getNbt("displayName"));
                        src.success("commands.team.option.name.success",
                                    {t->name, t->displayName}, true);
                        return 0;
                      })))
              .then(literal("color").then(
                  argument("value", Node::ArgumentKind::Color)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->color = cc.getString("value");
                        src.success("commands.team.option.color.success",
                                    {t->name, t->color}, true);
                        return 0;
                      })))
              .then(literal("friendlyFire").then(
                  argument("allowed", Node::ArgumentKind::Bool)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->allowFriendlyFire = cc.getBool("allowed");
                        src.success(
                            t->allowFriendlyFire
                                ? "commands.team.option.friendlyfire.enabled"
                                : "commands.team.option.friendlyfire.disabled",
                            {t->name}, true);
                        return 0;
                      })))
              .then(literal("seeFriendlyInvisibles").then(
                  argument("allowed", Node::ArgumentKind::Bool)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->canSeeFriendlyInvisibles = cc.getBool("allowed");
                        src.success(
                            t->canSeeFriendlyInvisibles
                                ? "commands.team.option.seeFriendlyInvisibles.enabled"
                                : "commands.team.option.seeFriendlyInvisibles.disabled",
                            {t->name}, true);
                        return 0;
                      })))
              .then(
                  literal("nametagVisibility")
                      .then(literal("never").executes([resolveTeam](
                                                          const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->nameTagVisibility = TeamVisibility::Never;
                        return 0;
                      }))
                      .then(literal("hideForOtherTeams")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->nameTagVisibility =
                                      TeamVisibility::HideForOtherTeams;
                                  return 0;
                                }))
                      .then(literal("hideForOwnTeam")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->nameTagVisibility =
                                      TeamVisibility::HideForOwnTeam;
                                  return 0;
                                }))
                      .then(literal("always").executes([resolveTeam](
                                                           const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->nameTagVisibility = TeamVisibility::Always;
                        return 0;
                      })))
              .then(
                  literal("deathMessageVisibility")
                      .then(literal("never").executes([resolveTeam](
                                                          const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->deathMessageVisibility = TeamVisibility::Never;
                        return 0;
                      }))
                      .then(literal("hideForOtherTeams")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->deathMessageVisibility =
                                      TeamVisibility::HideForOtherTeams;
                                  return 0;
                                }))
                      .then(literal("hideForOwnTeam")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->deathMessageVisibility =
                                      TeamVisibility::HideForOwnTeam;
                                  return 0;
                                }))
                      .then(literal("always").executes([resolveTeam](
                                                           const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->deathMessageVisibility = TeamVisibility::Always;
                        return 0;
                      })))
              .then(
                  literal("collisionRule")
                      .then(literal("never").executes([resolveTeam](
                                                          const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->collisionRule = TeamCollisionRule::Never;
                        return 0;
                      }))
                      .then(literal("pushOwnTeam")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->collisionRule =
                                      TeamCollisionRule::PushOwnTeam;
                                  return 0;
                                }))
                      .then(literal("pushOtherTeams")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->collisionRule =
                                      TeamCollisionRule::PushOtherTeams;
                                  return 0;
                                }))
                      .then(literal("always").executes([resolveTeam](
                                                           const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->collisionRule = TeamCollisionRule::Always;
                        return 0;
                      })))
              .then(literal("prefix").then(
                  argument("prefix", Node::ArgumentKind::Component)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->prefix = componentToPlainText(cc.getNbt("prefix"));
                        src.success("commands.team.option.prefix.success",
                                    {t->prefix}, true);
                        return 0;
                      })))
              .then(literal("suffix").then(
                  argument("suffix", Node::ArgumentKind::Component)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->suffix = componentToPlainText(cc.getNbt("suffix"));
                        src.success("commands.team.option.suffix.success",
                                    {t->suffix}, true);
                        return 0;
                      }))));

  dispatcher.registerCommand(
      literal("team")
          .requiresPermission(2)
          .then(
              literal("list")
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    if (!sb)
                      return 0;
                    const auto teams = sb->listPlayerTeams();
                    src.success(teams.empty()
                                    ? "commands.team.list.teams.empty"
                                    : "commands.team.list.teams.success",
                                {std::to_string(teams.size())}, false);
                    return static_cast<int>(teams.size());
                  })
                  .then(argument("team", Node::ArgumentKind::Team)
                            .executes([resolveTeam](const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cc)
                                          -> int {
                              PlayerTeam *t =
                                  resolveTeam(ctx, src, cc.getString("team"));
                              if (!t)
                                return 0;
                              src.success(
                                  t->players.empty()
                                      ? "commands.team.list.members.empty"
                                      : "commands.team.list.members.success",
                                  {std::string(t->effectiveDisplayName()),
                                   std::to_string(t->players.size())},
                                  false);
                              return static_cast<int>(t->players.size());
                            })))
          .then(
              literal("add").then(
                  argument("team", Node::ArgumentKind::Team)
                      .executes([addTeamFn](const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                        return addTeamFn(ctx, src, cc, false);
                      })
                      .then(argument("displayName",
                                     Node::ArgumentKind::Component)
                                .executes([addTeamFn](const Context &ctx,
                                                      Source &src,
                                                      const CommandContext &cc)
                                              -> int {
                                  return addTeamFn(ctx, src, cc, true);
                                }))))
          .then(literal("remove").then(
              argument("team", Node::ArgumentKind::Team)
                  .executes([resolveTeam](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                    PlayerTeam *t = resolveTeam(ctx, src, cc.getString("team"));
                    if (!t)
                      return 0;
                    const std::string display(t->effectiveDisplayName());
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    sb->removePlayerTeam(t->name);
                    src.success("commands.team.remove.success", {display},
                                true);
                    return static_cast<int>(sb->listPlayerTeams().size());
                  })))
          .then(literal("empty").then(
              argument("team", Node::ArgumentKind::Team)
                  .executes([resolveTeam](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                    PlayerTeam *t = resolveTeam(ctx, src, cc.getString("team"));
                    if (!t)
                      return 0;
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    const int cleared = sb->emptyTeam(t->name);
                    if (cleared == 0) {
                      src.failure("commands.team.empty.unchanged");
                      return 0;
                    }
                    src.success("commands.team.empty.success",
                                {std::to_string(cleared),
                                 std::string(t->effectiveDisplayName())},
                                true);
                    return cleared;
                  })))
          .then(
              literal("join").then(
                  argument("team", Node::ArgumentKind::Team)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        if (!src.entity) {
                          src.failure("permissions.requires.entity");
                          return 0;
                        }
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        const std::string member =
                            entityScoreboardName(*src.entity);
                        sb->addPlayerToTeam(member, t->name);
                        src.success("commands.team.join.success.single",
                                    {member,
                                     std::string(t->effectiveDisplayName())},
                                    true);
                        return 1;
                      })
                      .then(argument("members",
                                     Node::ArgumentKind::ScoreHolderMultiple)
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  const auto members =
                                      cc.getScoreHolder("members").resolve(
                                          ctx, src);
                                  for (const std::string &m : members)
                                    sb->addPlayerToTeam(m, t->name);
                                  src.success(
                                      members.size() == 1
                                          ? "commands.team.join.success.single"
                                          : "commands.team.join.success.multiple",
                                      {members.size() == 1
                                           ? members.front()
                                           : std::to_string(members.size()),
                                       std::string(t->effectiveDisplayName())},
                                      true);
                                  return static_cast<int>(members.size());
                                }))))
          .then(literal("leave").then(
              argument("members", Node::ArgumentKind::ScoreHolderMultiple)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    if (!sb)
                      return 0;
                    const auto members =
                        cc.getScoreHolder("members").resolve(ctx, src);
                    if (members.empty()) {
                      src.failure("argument.scoreHolder.empty");
                      return 0;
                    }
                    for (const std::string &m : members) {
                      (void)sb->removePlayerFromTeam(m);
                    }
                    src.success(
                        members.size() == 1
                            ? "commands.team.leave.success.single"
                            : "commands.team.leave.success.multiple",
                        {members.size() == 1
                             ? members.front()
                             : std::to_string(members.size())},
                        true);
                    // Matches TeamCommand.leaveTeam (TeamCommand.java:197-211):
                    // returns members.size(), even if some weren't in a team.
                    return static_cast<int>(members.size());
                  })))
          .then(std::move(modifyNode)));
}


} // namespace tuff::command
