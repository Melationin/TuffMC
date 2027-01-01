#include "tuff/commands/command.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/extra_rules.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#endif
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::command {
namespace {

// Locale-independent "%.1f": the process never calls setlocale, but String.format
// uses Locale.ROOT for exactly this reason and the values reach the client.
std::string oneDecimal(double value) {
  char buffer[64];
  std::snprintf(buffer, sizeof buffer, "%.1f", value);
  return buffer;
}

std::string nanosToMilis(std::int64_t nanos) {
  return oneDecimal(static_cast<double>(nanos) / 1.0e6);
}

std::string_view stripMinecraftPrefix(std::string_view id) {
  if (id.starts_with("minecraft:"))
    id.remove_prefix(10);
  return id;
}

bool iequalsAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const char ca =
        (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] + 32) : a[i];
    const char cb =
        (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] + 32) : b[i];
    if (ca != cb)
      return false;
  }
  return true;
}

World *resolveWorld(const Context &context, const Source &source) noexcept {
  return source.world ? source.world : context.world;
}

std::string entityDisplayName(const Entity &entity) {
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&entity))
    return sp->username;
  if (const auto &custom = entity.customName(); custom.has_value())
    return *custom;
  return entity.typeName();
}

ServerPlayer *findPlayerByName(World *world, std::string_view name) {
  if (!world || name.empty())
    return nullptr;
  const std::string_view wanted = stripMinecraftPrefix(name);
  for (Entity *e : world->players()) {
    auto *sp = dynamic_cast<ServerPlayer *>(e);
    if (sp && iequalsAscii(sp->username, wanted))
      return sp;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// /tick helpers
// ---------------------------------------------------------------------------

// TickCommand.setTickingRate.
int setTickingRate(const Context &context, Source &source, float rate) {
  context.ticks->setTickRate(rate);
  source.success("commands.tick.rate.success", {oneDecimal(rate)}, true);
  return static_cast<int>(rate);
}

// TickCommand.tickQuery.
int tickQuery(const Context &context, Source &source) {
  const TickRateManager &manager = *context.ticks;
  const std::string busyTime = nanosToMilis(context.averageTickTimeNanos);
  const std::string tickRateString = oneDecimal(manager.tickrate());
  if (manager.isSprinting()) {
    source.success("commands.tick.status.sprinting");
    source.success("commands.tick.query.rate.sprinting",
                   {tickRateString, busyTime});
  } else {
    if (manager.isFrozen())
      source.success("commands.tick.status.frozen");
    else if (manager.nanosecondsPerTick() < context.averageTickTimeNanos)
      source.success("commands.tick.status.lagging");
    else
      source.success("commands.tick.status.running");
    source.success(
        "commands.tick.query.rate.running",
        {tickRateString, busyTime, nanosToMilis(manager.nanosecondsPerTick())});
  }
  auto samples = context.tickTimes;
  std::sort(samples.begin(), samples.end());
  source.success("commands.tick.query.percentiles",
                 {nanosToMilis(samples[samples.size() / 2]),
                  nanosToMilis(samples[static_cast<std::size_t>(
                      static_cast<double>(samples.size()) * 0.95)]),
                  nanosToMilis(samples[static_cast<std::size_t>(
                      static_cast<double>(samples.size()) * 0.99)]),
                  std::to_string(samples.size())});
  return static_cast<int>(manager.tickrate());
}

// TickCommand.sprint.
int sprint(const Context &context, Source &source, int time) {
  if (context.ticks->requestGameToSprint(time))
    source.success("commands.tick.sprint.stop.success", {}, true);
  source.success("commands.tick.status.sprinting", {}, true);
  return 1;
}

// TickCommand.setFreeze.
int setFreeze(const Context &context, Source &source, bool freeze) {
  TickRateManager &manager = *context.ticks;
  if (freeze) {
    if (manager.isSprinting())
      manager.stopSprinting();
    if (manager.isSteppingForward())
      manager.stopStepping();
  }
  manager.setFrozen(freeze);
  source.success(freeze ? "commands.tick.status.frozen"
                        : "commands.tick.status.running",
                 {}, true);
  return freeze ? 1 : 0;
}

// TickCommand.step.
int step(const Context &context, Source &source, int advance) {
  if (context.ticks->stepGameIfPaused(advance))
    source.success("commands.tick.step.success", {std::to_string(advance)},
                   true);
  else
    source.failure("commands.tick.step.fail");
  return 1;
}

int stopStepping(const Context &context, Source &source) {
  if (context.ticks->stopStepping()) {
    source.success("commands.tick.step.stop.success", {}, true);
    return 1;
  }
  source.failure("commands.tick.step.stop.fail");
  return 0;
}

int stopSprinting(const Context &context, Source &source) {
  if (context.ticks->stopSprinting()) {
    source.success("commands.tick.sprint.stop.success", {}, true);
    return 1;
  }
  source.failure("commands.tick.sprint.stop.fail");
  return 0;
}

// ---------------------------------------------------------------------------
// /time helpers
// ---------------------------------------------------------------------------

struct TimelineDefinition {
  const char *id;
  BuiltinWorldClock clock;
  int periodTicks; // zero means no period (absolute ticks)
};

constexpr std::array<TimelineDefinition, 4> kTimelines{{
    {"minecraft:day", BuiltinWorldClock::Overworld, 24000},
    {"minecraft:early_game", BuiltinWorldClock::Overworld, 0},
    {"minecraft:moon", BuiltinWorldClock::Overworld, 24000 * 8},
    {"minecraft:villager_schedule", BuiltinWorldClock::Overworld, 24000},
}};

struct MarkerDefinition {
  const char *id;
  BuiltinWorldClock clock;
  int ticks;
  int periodTicks;
  bool showInCommands;
};

// All six registered 26.1 markers are supplied by the overworld day timeline.
constexpr std::array<MarkerDefinition, 6> kTimeMarkers{{
    {"minecraft:day", BuiltinWorldClock::Overworld, 1000, 24000, true},
    {"minecraft:noon", BuiltinWorldClock::Overworld, 6000, 24000, true},
    {"minecraft:night", BuiltinWorldClock::Overworld, 13000, 24000, true},
    {"minecraft:midnight", BuiltinWorldClock::Overworld, 18000, 24000, true},
    {"minecraft:wake_up_from_sleep", BuiltinWorldClock::Overworld, 0, 24000,
     false},
    {"minecraft:roll_village_siege", BuiltinWorldClock::Overworld, 18000,
     24000, false},
}};

std::string normalizeClockId(std::string_view clockId) {
  if (clockId.empty())
    return {};
  if (clockId.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(clockId);
  return std::string(clockId);
}

const char *clockName(BuiltinWorldClock clock) {
  return clock == BuiltinWorldClock::TheEnd ? "minecraft:the_end"
                                            : "minecraft:overworld";
}

std::string clockIdForSuggestions(const Source &source,
                                  const CommandContext &cmd) {
  if (cmd.has("clock"))
    return normalizeClockId(cmd.getString("clock"));
  if (source.world != nullptr)
    return normalizeClockId(source.world->dimension().defaultClock);
  return "minecraft:overworld";
}

// Match vanilla TimeCommand.java:46-60,205-208:
// - Explicit `of <clock>` resolves any registered clock in context.worldClocks
//   (unknown ID fails with argument.resource.not_found and returns -1).
// - Omitted `of <clock>` resolves the executing dimension's defaultClock
//   (empty defaultClock fails with commands.time.no_default_clock; falls back to
//   minecraft:overworld only when no World* is bound in headless unit tests).
std::optional<std::string> resolveClockId(const Context &context,
                                          Source &source,
                                          const CommandContext &cmd,
                                          bool *outUnknownResource = nullptr) {
  if (outUnknownResource)
    *outUnknownResource = false;
  if (cmd.has("clock")) {
    const std::string clockId = normalizeClockId(cmd.getString("clock"));
    if (clockId.empty() || !context.worldClocks ||
        !context.worldClocks->hasClock(clockId)) {
      source.failure("argument.resource.not_found",
                     {clockId, "minecraft:world_clock"});
      if (outUnknownResource)
        *outUnknownResource = true;
      return std::nullopt;
    }
    return clockId;
  }
  World *w = source.world ? source.world : context.world;
  if (w != nullptr) {
    const DimensionTypeSpec &dim = w->dimension();
    if (dim.defaultClock.empty()) {
      source.failure("commands.time.no_default_clock",
                     {dim.id.empty() ? std::string("minecraft:overworld")
                                     : dim.id});
      return std::nullopt;
    }
    const std::string clockId = normalizeClockId(dim.defaultClock);
    if (context.worldClocks && !context.worldClocks->hasClock(clockId)) {
      source.failure("argument.resource.not_found",
                     {clockId, "minecraft:world_clock"});
      if (outUnknownResource)
        *outUnknownResource = true;
      return std::nullopt;
    }
    return clockId;
  }
  return std::string("minecraft:overworld");
}

void clockChanged(const Context &context, std::string_view clockId) {
  if (context.worldClockChangedById) {
    context.worldClockChangedById(clockId);
    return;
  }
  if (context.worldClockChanged) {
    if (clockId == "minecraft:overworld")
      context.worldClockChanged(BuiltinWorldClock::Overworld);
    else if (clockId == "minecraft:the_end")
      context.worldClockChanged(BuiltinWorldClock::TheEnd);
  }
}

int wrapTime(std::int64_t value) {
  return static_cast<int>(value % 2147483647LL);
}

const TimelineDefinition &timelineFrom(const CommandContext &cmd) {
  const std::string &id = cmd.getString("timeline");
  for (const TimelineDefinition &def : kTimelines) {
    if (def.id == id)
      return def;
  }
  return kTimelines.front();
}

const MarkerDefinition *markerById(std::string_view id,
                                   std::string_view clockId) {
  for (const MarkerDefinition &marker : kTimeMarkers)
    if (clockName(marker.clock) == clockId && marker.id == id)
      return &marker;
  return nullptr;
}

std::int64_t moveToMarker(std::int64_t totalTicks,
                          const MarkerDefinition &marker) {
  if (marker.periodTicks == 0)
    return marker.ticks;
  const std::int64_t from = totalTicks % marker.periodTicks;
  const std::int64_t forward = marker.ticks - from;
  const std::int64_t offset =
      forward > 0 ? forward : marker.periodTicks + forward;
  // ClockTimeMarker.resolveTimeToMoveTo uses Java long addition. Preserve its
  // modulo-2^64 wrap instead of invoking C++ signed-overflow UB.
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(totalTicks) +
                                   static_cast<std::uint64_t>(offset));
}

std::vector<std::string> visibleMarkerSuggestions(const Source &source,
                                                  const CommandContext &cmd) {
  const std::string clockId = clockIdForSuggestions(source, cmd);
  std::vector<std::string> result;
  for (const MarkerDefinition &marker : kTimeMarkers)
    if (clockName(marker.clock) == clockId && marker.showInCommands)
      result.emplace_back(marker.id);
  return result;
}

std::vector<std::string> timelineSuggestions(const Source &source,
                                             const CommandContext &cmd) {
  const std::string clockId = clockIdForSuggestions(source, cmd);
  std::vector<std::string> result;
  for (const TimelineDefinition &timeline : kTimelines)
    if (clockName(timeline.clock) == clockId)
      result.emplace_back(timeline.id);
  return result;
}

int timeSetMarker(const Context &context, Source &source,
                  const CommandContext &cmd) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const std::string &id = cmd.getString("timemarker");
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  if (!existing) {
    source.hadFailure = true;
    return -1;
  }
  if (const MarkerDefinition *marker = markerById(id, *clockId)) {
    WorldClockState state = *existing;
    state.totalTicks = moveToMarker(state.totalTicks, *marker);
    state.partialTick = 0.0f;
    (void)context.worldClocks->setClock(*clockId, state);
    clockChanged(context, *clockId);
    source.success("commands.time.set.time_marker", {*clockId, id}, true);
    return wrapTime(state.totalTicks);
  }
  if (id == "minecraft:wake_up_from_sleep" &&
      context.worldClocks->skipToWakeUpFromSleep(*clockId)) {
    const WorldClockState *updated = context.worldClocks->findClock(*clockId);
    clockChanged(context, *clockId);
    source.success("commands.time.set.time_marker", {*clockId, id}, true);
    return updated ? wrapTime(updated->totalTicks) : 0;
  }
  source.failure("commands.time.no_time_marker_found",
                 {"ResourceKey[minecraft:clock_time_marker / " + id + "]",
                  *clockId});
  return 0;
}

int timeQueryTimeline(const Context &context, Source &source,
                      const CommandContext &cmd) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const TimelineDefinition &timeline = timelineFrom(cmd);
  if (clockName(timeline.clock) != *clockId) {
    source.failure("commands.time.wrong_timeline_for_clock",
                   {timeline.id, *clockId});
    return 0;
  }
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  const std::int64_t total = existing ? existing->totalTicks : 0;
  const std::int64_t current =
      timeline.periodTicks ? total % timeline.periodTicks : total;
  source.success("commands.time.query.timeline",
                 {timeline.id, std::to_string(current)});
  return wrapTime(current);
}

int timeQueryTimelineRepetitions(const Context &context, Source &source,
                                 const CommandContext &cmd) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const TimelineDefinition &timeline = timelineFrom(cmd);
  if (clockName(timeline.clock) != *clockId) {
    source.failure("commands.time.wrong_timeline_for_clock",
                   {timeline.id, *clockId});
    return 0;
  }
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  const std::int64_t total = existing ? existing->totalTicks : 0;
  std::int64_t repetitions = 0;
  if (timeline.periodTicks) {
    const std::int64_t quotient = total / timeline.periodTicks;
    // Timeline.getPeriodCount returns an int narrowed from the long quotient;
    // queryTimelineRepetitions then sign-extends that int back to long.
    const auto bits =
        static_cast<std::uint32_t>(static_cast<std::uint64_t>(quotient));
    repetitions = static_cast<std::int64_t>(std::bit_cast<std::int32_t>(bits));
  }
  source.success("commands.time.query.timeline.repetitions",
                 {timeline.id, std::to_string(repetitions)});
  return wrapTime(repetitions);
}

int timeQueryGameTime(const Context &context, Source &source) {
  World *target = context.world ? context.world : source.world;
  if (!target) {
    source.hadFailure = true;
    return 0;
  }
  const std::int64_t time = target->gameTime();
  source.success("commands.time.query.gametime", {std::to_string(time)});
  return wrapTime(time);
}

int timeQuery(const Context &context, Source &source,
              const CommandContext &cmd) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  const std::int64_t total = existing ? existing->totalTicks : 0;
  source.success("commands.time.query.absolute",
                 {*clockId, std::to_string(total)});
  return wrapTime(total);
}

int timeSet(const Context &context, Source &source, const CommandContext &cmd) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  if (!existing) {
    source.hadFailure = true;
    return -1;
  }
  WorldClockState state = *existing;
  const int ticks = cmd.getInt("time");
  state.totalTicks = ticks;
  state.partialTick = 0.0f;
  (void)context.worldClocks->setClock(*clockId, state);
  clockChanged(context, *clockId);
  source.success("commands.time.set.absolute",
                 {*clockId, std::to_string(ticks)}, true);
  return ticks;
}

int timeAdd(const Context &context, Source &source, const CommandContext &cmd) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  if (!existing) {
    source.hadFailure = true;
    return -1;
  }
  WorldClockState state = *existing;
  const int delta = cmd.getInt("time");
  state.totalTicks = static_cast<std::int64_t>(
      static_cast<std::uint64_t>(state.totalTicks) +
      static_cast<std::uint64_t>(static_cast<std::int64_t>(delta)));
  if (state.totalTicks < 0)
    state.totalTicks = 0;
  (void)context.worldClocks->setClock(*clockId, state);
  clockChanged(context, *clockId);
  source.success("commands.time.set.absolute",
                 {*clockId, std::to_string(state.totalTicks)}, true);
  return wrapTime(state.totalTicks);
}

int timePause(const Context &context, Source &source, const CommandContext &cmd,
              bool paused) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  if (!existing) {
    source.hadFailure = true;
    return -1;
  }
  WorldClockState state = *existing;
  state.paused = paused;
  (void)context.worldClocks->setClock(*clockId, state);
  clockChanged(context, *clockId);
  source.success(paused ? "commands.time.pause" : "commands.time.resume",
                 {*clockId}, true);
  return 1;
}

std::string floatText(float value) {
  char buffer[64];
  const auto converted = std::to_chars(
      buffer, buffer + sizeof buffer, value, std::chars_format::general);
  std::string text(buffer, converted.ptr);
  const auto exponent = text.find_first_of("eE");
  if (exponent == std::string::npos) {
    if (text.find('.') == std::string::npos)
      text += ".0";
    return text;
  }
  std::string mantissa = text.substr(0, exponent);
  if (mantissa.find('.') == std::string::npos)
    mantissa += ".0";
  std::string power = text.substr(exponent + 1);
  const bool negative = !power.empty() && power.front() == '-';
  if (!power.empty() && (power.front() == '-' || power.front() == '+'))
    power.erase(power.begin());
  while (power.size() > 1 && power.front() == '0')
    power.erase(power.begin());
  return mantissa + "E" + (negative ? "-" : "") + power;
}

int timeRate(const Context &context, Source &source,
             const CommandContext &cmd) {
  if (!context.worldClocks) {
    source.hadFailure = true;
    return 0;
  }
  bool unknownClock = false;
  const auto clockId = resolveClockId(context, source, cmd, &unknownClock);
  if (!clockId)
    return unknownClock ? -1 : 0;
  const WorldClockState *existing = context.worldClocks->findClock(*clockId);
  if (!existing) {
    source.hadFailure = true;
    return -1;
  }
  WorldClockState state = *existing;
  state.rate = cmd.getFloat("rate");
  (void)context.worldClocks->setClock(*clockId, state);
  clockChanged(context, *clockId);
  source.success("commands.time.rate", {*clockId, floatText(state.rate)}, true);
  return 1;
}

template <class Builder> void addClockActions(Builder &parent) {
  parent.then(
      literal("set")
          .then(argument("time", Node::ArgumentKind::Time)
                    .min(0)
                    .suggests({"0d", "0s", "0t", "0"})
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                      return timeSet(ctx, src, cmd);
                    }))
          .then(argument("timemarker", Node::ArgumentKind::Identifier)
                    .suggests([](const Source &src, const CommandContext &cmd) {
                      return visibleMarkerSuggestions(src, cmd);
                    })
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                      return timeSetMarker(ctx, src, cmd);
                    })));

  parent.then(literal("add").then(
      argument("time", Node::ArgumentKind::Time)
          .min(static_cast<double>(std::numeric_limits<int>::min()))
          .suggests({"0d", "0s", "0t", "0"})
          .executes(
              [](const Context &ctx, Source &src, const CommandContext &cmd) {
                return timeAdd(ctx, src, cmd);
              })));

  parent.then(literal("pause").executes(
      [](const Context &ctx, Source &src, const CommandContext &cmd) {
        return timePause(ctx, src, cmd, true);
      }));

  parent.then(literal("resume").executes(
      [](const Context &ctx, Source &src, const CommandContext &cmd) {
        return timePause(ctx, src, cmd, false);
      }));

  parent.then(literal("rate").then(
      argument("rate", Node::ArgumentKind::Float)
          .bounds(1.0e-5, 1000.0)
          .suggests({"1.0"})
          .executes(
              [](const Context &ctx, Source &src, const CommandContext &cmd) {
                return timeRate(ctx, src, cmd);
              })));

  parent.then(
      literal("query")
          .then(literal("time").executes([](const Context &ctx, Source &src,
                                            const CommandContext &cmd) {
            return timeQuery(ctx, src, cmd);
          }))
          .then(
              argument("timeline", Node::ArgumentKind::Resource)
                  .registry("minecraft:timeline",
                            {{"minecraft:day", 0},
                             {"minecraft:early_game", 1},
                             {"minecraft:moon", 2},
                             {"minecraft:villager_schedule", 3}})
                  .suggests([](const Source &src, const CommandContext &cmd) {
                    return timelineSuggestions(src, cmd);
                  })
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    return timeQueryTimeline(ctx, src, cmd);
                  })
                  .then(literal("repetition")
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                              return timeQueryTimelineRepetitions(ctx, src,
                                                                  cmd);
                            }))));
}

// ---------------------------------------------------------------------------
// /difficulty helpers
// ---------------------------------------------------------------------------

const char *difficultyKey(Difficulty d) {
  switch (d) {
  case Difficulty::Peaceful:
    return "peaceful";
  case Difficulty::Easy:
    return "easy";
  case Difficulty::Normal:
    return "normal";
  case Difficulty::Hard:
    return "hard";
  }
  return "normal";
}

int setDifficultyCmd(const Context &context, Source &source, Difficulty d) {
  if (context.difficultyChanged) {
    context.difficultyChanged(d);
  } else if (World *w = resolveWorld(context, source)) {
    w->setDifficulty(d);
  } else {
    source.failure("commands.difficulty.failure");
    return 0;
  }
  source.success("commands.difficulty.success", {difficultyKey(d)}, true);
  return static_cast<int>(d);
}

// ---------------------------------------------------------------------------
// /gamemode helpers
// ---------------------------------------------------------------------------

const char *gameModeName(GameMode mode) noexcept {
  switch (mode) {
  case GameMode::Survival:
    return "survival";
  case GameMode::Creative:
    return "creative";
  case GameMode::Adventure:
    return "adventure";
  case GameMode::Spectator:
    return "spectator";
  }
  return "survival";
}

void applyGameModeToPlayer(ServerPlayer &sp, GameMode gm) {
  const int mode = static_cast<int>(gm);
  sp.creative = (mode == 1);
  sp.setSpectator(mode == 3);
  sp.adventure = (mode == 2);
  sp.noPhysics = (mode == 3);
  sp.mayBuild = (mode == 0 || mode == 1);
  if (mode != 1 && mode != 3)
    sp.flying = false;
  else if (mode == 3)
    sp.flying = true;
}

int setGameModeSelf(const Context &context, Source &source, GameMode gm) {
  const int mode = static_cast<int>(gm);
  const std::string modeKey = std::string("gameMode.") + gameModeName(gm);

  // Match GameModeCommand.java:28 (`getPlayerOrException()`): when `source.entity`
  // is attached, the command MUST target THAT entity and fail if it is not a
  // ServerPlayer (e.g. `/execute as @e[type=pig] run gamemode creative`).
  if (source.entity != nullptr) {
    auto *selfPlayer = dynamic_cast<ServerPlayer *>(source.entity);
    if (!selfPlayer) {
      source.failure("permissions.requires.player");
      return 0;
    }
    // Match GameModeCommand.java:66-72 (`player.setGameMode(type)` returns false
    // when already in the requested mode: do not count or send success).
    if (selfPlayer->effectiveGameMode() == mode) {
      return 0;
    }
    applyGameModeToPlayer(*selfPlayer, gm);
    bool synced = false;
    if (context.setPlayerGameMode && !selfPlayer->username.empty())
      synced = (context.setPlayerGameMode(selfPlayer->username, mode) > 0);
    if (!synced && source.setGameMode)
      source.setGameMode(mode);
    source.success("commands.gamemode.success.self", {modeKey}, true);
    return 1;
  }

  // Fallback when `source.entity == nullptr` (legacy tests or session hooks
  // without a bound ServerPlayer entity).
  if (!source.name.empty()) {
    if (ServerPlayer *namedPlayer =
            findPlayerByName(resolveWorld(context, source), source.name)) {
      if (namedPlayer->effectiveGameMode() == mode) {
        return 0;
      }
      applyGameModeToPlayer(*namedPlayer, gm);
      bool synced = false;
      if (context.setPlayerGameMode && !namedPlayer->username.empty())
        synced = (context.setPlayerGameMode(namedPlayer->username, mode) > 0);
      if (!synced && source.setGameMode)
        source.setGameMode(mode);
      source.success("commands.gamemode.success.self", {modeKey}, true);
      return 1;
    }
  }

  if (source.setGameMode) {
    source.setGameMode(mode);
    source.success("commands.gamemode.success.self", {modeKey}, true);
    return 1;
  }

  if (context.setPlayerGameMode && !source.name.empty() &&
      context.setPlayerGameMode(source.name, mode) > 0) {
    source.success("commands.gamemode.success.self", {modeKey}, true);
    return 1;
  }

  source.failure("commands.gamemode.failed");
  return 0;
}

int setGameModeTargets(const Context &context, Source &source,
                       const CommandContext &cmd) {
  const GameMode gm = cmd.getGameMode("gamemode");
  const int mode = static_cast<int>(gm);
  const std::string modeKey = std::string("gameMode.") + gameModeName(gm);
  const EntitySelector &sel = cmd.getSelector("target");

  const std::vector<ServerPlayer *> players = sel.findPlayers(context, source);
  if (!players.empty()) {
    // Match GameModeCommand.java:50-72: count and report ONLY players whose
    // game mode actually changed, skipping players already in `gm`.
    int changed = 0;
    for (ServerPlayer *sp : players) {
      if (sp->effectiveGameMode() == mode)
        continue;
      applyGameModeToPlayer(*sp, gm);
      const bool isSelf =
          (source.entity != nullptr)
              ? (sp == source.entity)
              : (!source.name.empty() && iequalsAscii(sp->username, source.name));
      bool synced = false;
      if (context.setPlayerGameMode && !sp->username.empty()) {
        synced = (context.setPlayerGameMode(sp->username, mode) > 0);
      }
      if (!synced && isSelf && source.setGameMode) {
        source.setGameMode(mode);
      }
      if (isSelf) {
        source.success("commands.gamemode.success.self", {modeKey}, true);
      } else {
        source.success("commands.gamemode.success.other",
                       {sp->username, modeKey}, true);
      }
      ++changed;
    }
    return changed;
  }

  // Fallback for session/hook-driven servers or unit tests where ServerPlayer
  // instances are not attached to source.entity or World::players().
  if (source.entity == nullptr &&
      (sel.isSelfSelector() ||
       (sel.playerName && !source.name.empty() &&
        iequalsAscii(*sel.playerName, source.name)))) {
    if (source.setGameMode) {
      source.setGameMode(mode);
      source.success("commands.gamemode.success.self", {modeKey}, true);
      return 1;
    }
  }

  if (context.setPlayerGameMode) {
    const std::string targetToken =
        sel.playerName ? *sel.playerName : std::string(cmd.rawInput("target"));
    const int updated = context.setPlayerGameMode(targetToken, mode);
    if (updated > 0) {
      source.success("commands.gamemode.success.other", {targetToken, modeKey},
                     true);
      return updated;
    }
  }

  source.failure("argument.entity.notfound.player");
  return 0;
}

// ---------------------------------------------------------------------------
// /summon helpers
// ---------------------------------------------------------------------------

nbt::Tag makeDoublePosList(Vec3 pos) {
  nbt::Tag list = nbt::Tag::makeList(6);
  auto &elems = list.asList();
  for (double coord : {pos.x, pos.y, pos.z}) {
    elems.push_back(nbt::Tag::makeDouble(coord));
  }
  return list;
}

void injectMissingSummonPositions(nbt::Tag &compound, Vec3 pos) {
  if (!compound.isCompound())
    return;
  if (!compound.get("Pos"))
    compound.put("Pos", makeDoublePosList(pos));
  if (nbt::Tag *passengers = compound.get("Passengers");
      passengers && passengers->isList()) {
    for (nbt::Tag &passenger : passengers->asList())
      injectMissingSummonPositions(passenger, pos);
  }
}

bool isValidSpawnPosition(Vec3 pos) noexcept {
  return std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z) &&
         pos.x >= -30000000.0 && pos.x <= 30000000.0 &&
         pos.z >= -30000000.0 && pos.z <= 30000000.0 &&
         pos.y >= -20000000.0 && pos.y <= 20000000.0;
}

int summonAt(const Context &context, Source &source,
             const std::string &entityId, Vec3 pos,
             const nbt::Tag *customNbt) {
  World *targetWorld = resolveWorld(context, source);
  if (!targetWorld) {
    source.failure("commands.summon.failed");
    return 0;
  }
  if (!isValidSpawnPosition(pos)) {
    source.failure("commands.summon.invalidPosition");
    return 0;
  }

#ifdef TUFF_CARPET
  auto trap = [&](const Entity &entity) {
    if (!carpet::summonNaturalLightning || !dynamic_cast<const LightningBolt *>(&entity))
      return;
    const auto at = entity.blockPosition();
    const auto difficulty = targetWorld->currentDifficultyAt(at);
    if (targetWorld->rules.spawnMobs &&
        targetWorld->random.nextDouble() < double(difficulty.getEffectiveDifficulty()) * .01) {
      auto horse = std::make_shared<SkeletonHorse>();
      horse->setTrap(true);
      horse->setAge(0);
      horse->setPos(at.x, at.y, at.z);
      horse->oldPosition = horse->position;
      targetWorld->addEntity(std::move(horse));
    }
  };
#endif
  if (customNbt) {
    nbt::Tag tag = *customNbt;
    if (!tag.isCompound())
      tag = nbt::Tag::makeCompound();
    tag.put("id", nbt::Tag::makeString(entityId));
    injectMissingSummonPositions(tag, pos);

    entity_codec::DecodedGeneralEntity decoded =
        entity_codec::decodeEntityNbt(*targetWorld, tag);
    if (decoded.status != entity_codec::DecodeStatus::Ok || !decoded.entity) {
      source.failure("commands.summon.failed");
      return 0;
    }

    std::vector<std::array<std::int32_t, 4>> seenUuids;
    for (const auto &ent : decoded.entities) {
      if (!ent)
        continue;
      if (ent->uuid != std::array<std::int32_t, 4>{}) {
        if (targetWorld->hasEntityUuid(ent->uuid) ||
            std::find(seenUuids.begin(), seenUuids.end(), ent->uuid) !=
                seenUuids.end()) {
          source.failure("commands.summon.failed.uuid");
          return 0;
        }
        seenUuids.push_back(ent->uuid);
      }
    }

    decoded.entity->setPos(pos);
    decoded.entity->oldPosition = pos;
#ifdef TUFF_CARPET
    trap(*decoded.entity);
#endif
    entity_codec::addEntityTreeToWorld(*targetWorld, decoded.entity);
    source.success("commands.summon.success", {entityId}, true);
    return 1;
  }

  std::shared_ptr<Entity> entity =
      createEntityById(*targetWorld, entityId, pos);
  if (!entity) {
    source.failure("commands.summon.failed");
    return 0;
  }
  entity->setYHeadRot(0.0f);
  if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
    mob->finalizeSpawn(*targetWorld, SpawnGroupData{},
                       EntitySpawnReason::Command);
  }
#ifdef TUFF_CARPET
  trap(*entity);
#endif
  targetWorld->addEntity(entity);
  source.success("commands.summon.success", {entityId}, true);
  return 1;
}

// ---------------------------------------------------------------------------
// /weather helpers
// ---------------------------------------------------------------------------

enum class WeatherCmdKind { Clear, Rain, Thunder };

int setWeatherCmd(const Context &context, Source &source, WeatherCmdKind kind,
                  int duration) {
  World *target = context.world ? context.world : source.world;
  if (!target && !context.weatherChanged) {
    source.failure("commands.weather.failed");
    return 0;
  }
  const auto sampleBetween = [&](int minInclusive, int maxInclusive) {
    if (target)
      return minInclusive +
             target->random.nextInt(maxInclusive - minInclusive + 1);
    Random fallback;
    return minInclusive + fallback.nextInt(maxInclusive - minInclusive + 1);
  };
  int resolved = duration;
  int clearTime = 0;
  int rainTime = 0;
  bool isRaining = false;
  bool isThundering = false;
  const char *key = "commands.weather.set.clear";
  switch (kind) {
  case WeatherCmdKind::Clear:
    if (resolved < 0)
      resolved = sampleBetween(12000, 180000);
    clearTime = resolved;
    break;
  case WeatherCmdKind::Rain:
    if (resolved < 0)
      resolved = sampleBetween(12000, 24000);
    rainTime = resolved;
    isRaining = true;
    key = "commands.weather.set.rain";
    break;
  case WeatherCmdKind::Thunder:
    if (resolved < 0)
      resolved = sampleBetween(3600, 15600);
    rainTime = resolved;
    isRaining = true;
    isThundering = true;
    key = "commands.weather.set.thunder";
    break;
  }
  if (context.weatherChanged) {
    context.weatherChanged(clearTime, rainTime, isRaining, isThundering);
  } else {
    target->setWeatherParameters(clearTime, rainTime, isRaining, isThundering);
  }
  source.success(key, {}, true);
  // Match WeatherCommand.java:42,48,54: return the raw `duration` argument
  // (-1 when omitted), even though a random duration was sampled for the world.
  return duration;
}

// ---------------------------------------------------------------------------
// /loot helpers
// ---------------------------------------------------------------------------

std::vector<ItemStack> evaluateCommandLootTable(World &world,
                                                std::string_view tableId,
                                                Vec3 origin,
                                                Entity *sourceEntity = nullptr,
                                                const ItemStack *tool = nullptr) {
  const LootTable *table = world.lootTables().find(tableId);
  if (!table)
    return {};
  LootParams params;
  params.world = &world;
  params.origin = origin;
  params.thisEntity = sourceEntity;
  params.tool = tool;
  return table->getRandomItems(params);
}

bool distributeToContainerView(World &world, ResolvedContainerView &view,
                               ItemStack stack) {
  if (stack.empty() || !view.valid())
    return false;
  const int size = view.size();
  const int maxStack = std::min(64, stack.maxStackSize());
  bool changed = false;
  for (int i = 0; i < size && !stack.empty(); ++i) {
    const ItemStack &cur = view.getItem(i);
    if (!cur.empty() && cur.isSameItemSameComponents(stack) &&
        cur.count < maxStack) {
      const int add = std::min(stack.count, maxStack - cur.count);
      ItemStack merged = cur;
      merged.count += add;
      view.setItem(world, i, merged);
      stack.count -= add;
      changed = true;
    }
  }
  for (int i = 0; i < size && !stack.empty(); ++i) {
    if (view.getItem(i).empty()) {
      view.setItem(world, i, stack);
      stack.count = 0;
      changed = true;
      break;
    }
  }
  if (changed)
    view.setChanged(world);
  return changed;
}

int lootDropReport(Source &source, int droppedStacks) {
  if (droppedStacks == 1)
    source.success("commands.drop.success.single", {"1", "1"}, true);
  else
    source.success("commands.drop.success.multiple",
                   {std::to_string(droppedStacks)}, true);
  return droppedStacks;
}

std::optional<int> parseContainerSlot(std::string_view token) {
  if (token.starts_with("container."))
    token.remove_prefix(10);
  if (token.empty())
    return std::nullopt;
  int slot = -1;
  const auto res =
      std::from_chars(token.data(), token.data() + token.size(), slot);
  if (res.ec != std::errc{} || res.ptr != token.data() + token.size() ||
      slot < 0) {
    return std::nullopt;
  }
  return slot;
}

std::optional<EquipmentSlot> parseEntityEquipmentSlot(std::string_view token) {
  if (token == "weapon.mainhand" || token == "mainhand" || token == "weapon")
    return EquipmentSlot::MainHand;
  if (token == "weapon.offhand" || token == "offhand")
    return EquipmentSlot::OffHand;
  if (token == "armor.feet" || token == "feet")
    return EquipmentSlot::Feet;
  if (token == "armor.legs" || token == "legs")
    return EquipmentSlot::Legs;
  if (token == "armor.chest" || token == "chest")
    return EquipmentSlot::Chest;
  if (token == "armor.head" || token == "head")
    return EquipmentSlot::Head;
  if (token == "armor.body" || token == "body")
    return EquipmentSlot::Body;
  if (token == "saddle")
    return EquipmentSlot::Saddle;
  return std::nullopt;
}

enum class LootTargetKind {
  Spawn,
  Insert,
  Give,
  ReplaceBlock,
  ReplaceEntity,
};

enum class LootSourceKind {
  LootTable,
  Mine,
  Kill,
  Fish,
};

enum class LootToolMode {
  None,
  ExplicitItem,
  MainHand,
  OffHand,
};

std::optional<ItemStack> resolveSourceHandTool(Source &source,
                                               EquipmentSlot slot) {
  if (!source.entity) {
    source.failure("commands.drop.no_held_items", {source.name});
    return std::nullopt;
  }
  auto *living = dynamic_cast<LivingEntity *>(source.entity);
  if (!living) {
    source.failure("commands.drop.no_held_items",
                   {entityDisplayName(*source.entity)});
    return std::nullopt;
  }
  return living->getItemBySlot(slot);
}

std::optional<std::vector<ItemStack>>
evaluateLootSource(const Context &context, Source &source,
                   const CommandContext &cmd, World &world,
                   LootSourceKind srcKind, LootToolMode toolMode) {
  ItemStack tool;
  if (toolMode == LootToolMode::ExplicitItem) {
    tool = cmd.getItem("tool").createStack(1);
  } else if (toolMode == LootToolMode::MainHand) {
    auto hand = resolveSourceHandTool(source, EquipmentSlot::MainHand);
    if (!hand)
      return std::nullopt;
    tool = *hand;
  } else if (toolMode == LootToolMode::OffHand) {
    auto hand = resolveSourceHandTool(source, EquipmentSlot::OffHand);
    if (!hand)
      return std::nullopt;
    tool = *hand;
  }

  switch (srcKind) {
  case LootSourceKind::LootTable:
    return evaluateCommandLootTable(world, cmd.getString("loot_table"),
                                    source.position, source.entity);

  case LootSourceKind::Fish: {
    const Pos pos = cmd.getCoords("pos").resolveBlockPos(source);
    const Vec3 origin{static_cast<double>(pos.x) + 0.5,
                      static_cast<double>(pos.y) + 0.5,
                      static_cast<double>(pos.z) + 0.5};
    return evaluateCommandLootTable(world, cmd.getString("loot_table"), origin,
                                    source.entity, &tool);
  }

  case LootSourceKind::Mine: {
    const Pos blockPos = cmd.getCoords("pos").resolveBlockPos(source);
    const BlockState state = world.getBlock(blockPos);
    if (state.isAir())
      return std::vector<ItemStack>{};
    BlockLootOptions opts;
    opts.tool = &tool;
    return world.evaluateBlockLoot(blockPos, state, opts);
  }

  case LootSourceKind::Kill: {
    CommandSyntaxError err;
    Entity *victim = cmd.getSelector("target").findSingleEntity(context, source,
                                                                &err);
    if (!victim) {
      source.failure(err.key.empty() ? "argument.entity.notfound.entity"
                                     : err.key);
      return std::nullopt;
    }
    auto *living = dynamic_cast<LivingEntity *>(victim);
    if (!living) {
      source.failure("commands.drop.no_loot_table.entity",
                     {entityDisplayName(*victim)});
      return std::nullopt;
    }
    const std::string tableId = living->getLootTableId();
    if (tableId.empty()) {
      source.failure("commands.drop.no_loot_table.entity",
                     {entityDisplayName(*victim)});
      return std::nullopt;
    }
    return evaluateCommandLootTable(world, tableId, source.position, victim);
  }
  }
  return std::vector<ItemStack>{};
}

int applyLootTarget(const Context &context, Source &source,
                    const CommandContext &cmd, LootTargetKind targetKind,
                    LootSourceKind srcKind, LootToolMode toolMode) {
  World *world = resolveWorld(context, source);
  if (!world) {
    source.failure("commands.loot.failed");
    return 0;
  }

  // Validate target preconditions before evaluating loot where appropriate.
  switch (targetKind) {
  case LootTargetKind::Spawn: {
    const Vec3 dropPos = cmd.getCoords("targetPos").resolve(source);
    auto drops =
        evaluateLootSource(context, source, cmd, *world, srcKind, toolMode);
    if (!drops)
      return 0;
    int count = 0;
    for (const auto &drop : *drops) {
      if (!drop.empty()) {
        world->spawnItemAt(dropPos, drop);
        ++count;
      }
    }
    return lootDropReport(source, count);
  }

  case LootTargetKind::Insert: {
    const Pos blockPos = cmd.getCoords("targetPos").resolveBlockPos(source);
    ResolvedContainerView view =
        resolveContainerView(*world, blockPos, true, true, nullptr);
    if (!view.valid()) {
      source.failure("commands.item.target.not_a_container");
      return 0;
    }
    auto drops =
        evaluateLootSource(context, source, cmd, *world, srcKind, toolMode);
    if (!drops)
      return 0;
    int inserted = 0;
    for (const auto &drop : *drops) {
      if (distributeToContainerView(*world, view, drop))
        ++inserted;
    }
    return lootDropReport(source, inserted);
  }

  case LootTargetKind::Give: {
    const std::vector<ServerPlayer *> players =
        cmd.getSelector("players").findPlayers(context, source);
    if (players.empty()) {
      source.failure("argument.entity.notfound.player");
      return 0;
    }
    auto drops =
        evaluateLootSource(context, source, cmd, *world, srcKind, toolMode);
    if (!drops)
      return 0;
    int count = 0;
    for (ServerPlayer *sp : players) {
      for (const auto &drop : *drops) {
        if (drop.empty())
          continue;
        int picked = 0;
        if (sp->onItemPickup)
          picked = sp->onItemPickup(drop);
        if (picked < drop.count) {
          ItemStack rem = drop;
          rem.count -= picked;
          world->spawnItemAt(sp->position, rem);
        }
        ++count;
      }
    }
    return lootDropReport(source, count);
  }

  case LootTargetKind::ReplaceBlock: {
    const Pos blockPos = cmd.getCoords("targetPos").resolveBlockPos(source);
    ResolvedContainerView view =
        resolveContainerView(*world, blockPos, true, true, nullptr);
    if (!view.valid()) {
      source.failure("commands.item.target.not_a_container");
      return 0;
    }
    const auto startSlot = parseContainerSlot(cmd.getString("slot"));
    if (!startSlot || *startSlot >= view.size()) {
      source.failure("commands.item.target.no_such_slot",
                     {cmd.getString("slot")});
      return 0;
    }
    auto drops =
        evaluateLootSource(context, source, cmd, *world, srcKind, toolMode);
    if (!drops)
      return 0;
    const int slotCount = cmd.has("count") ? cmd.getInt("count")
                                           : static_cast<int>(drops->size());
    int replaced = 0;
    for (int i = 0; i < slotCount && (*startSlot + i) < view.size(); ++i) {
      const ItemStack toSet =
          static_cast<std::size_t>(i) < drops->size()
              ? (*drops)[static_cast<std::size_t>(i)]
              : ItemStack{};
      view.setItem(*world, *startSlot + i, toSet);
      ++replaced;
    }
    if (replaced > 0)
      view.setChanged(*world);
    return lootDropReport(source, replaced);
  }

  case LootTargetKind::ReplaceEntity: {
    const std::vector<Entity *> entities =
        cmd.getSelector("entities").findEntities(context, source);
    if (entities.empty()) {
      source.failure("argument.entity.notfound.entity");
      return 0;
    }
    const auto eqSlot = parseEntityEquipmentSlot(cmd.getString("slot"));
    if (!eqSlot) {
      source.failure("commands.item.target.no_such_slot",
                     {cmd.getString("slot")});
      return 0;
    }
    auto drops =
        evaluateLootSource(context, source, cmd, *world, srcKind, toolMode);
    if (!drops)
      return 0;
    const int slotCount = cmd.has("count") ? cmd.getInt("count")
                                           : static_cast<int>(drops->size());
    int replaced = 0;
    if (slotCount >= 1) {
      const ItemStack toSet = drops->empty() ? ItemStack{} : drops->front();
      for (Entity *ent : entities) {
        if (auto *living = dynamic_cast<LivingEntity *>(ent)) {
          living->setItemSlot(*eqSlot, toSet);
          ++replaced;
        }
      }
    }
    return lootDropReport(source, replaced);
  }
  }
  return 0;
}

template <class Builder>
Builder attachLootSources(Builder builder, LootTargetKind targetKind) {
  auto makeExec = [targetKind](LootSourceKind srcKind, LootToolMode toolMode) {
    return [targetKind, srcKind, toolMode](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
      return applyLootTarget(ctx, src, cmd, targetKind, srcKind, toolMode);
    };
  };

  builder.then(
      literal("loot").then(
          argument("loot_table", Node::ArgumentKind::LootTable)
              .executes(makeExec(LootSourceKind::LootTable,
                                 LootToolMode::None))));

  builder.then(
      literal("mine").then(
          argument("pos", Node::ArgumentKind::BlockPos)
              .executes(makeExec(LootSourceKind::Mine, LootToolMode::None))
              .then(argument("tool", Node::ArgumentKind::ItemStack)
                        .executes(makeExec(LootSourceKind::Mine,
                                           LootToolMode::ExplicitItem)))
              .then(literal("mainhand")
                        .executes(makeExec(LootSourceKind::Mine,
                                           LootToolMode::MainHand)))
              .then(literal("offhand")
                        .executes(makeExec(LootSourceKind::Mine,
                                           LootToolMode::OffHand)))));

  builder.then(
      literal("kill").then(
          argument("target", Node::ArgumentKind::EntitySingle)
              .executes(makeExec(LootSourceKind::Kill, LootToolMode::None))));

  builder.then(
      literal("fish").then(
          argument("loot_table", Node::ArgumentKind::LootTable)
              .then(argument("pos", Node::ArgumentKind::BlockPos)
                        .executes(makeExec(LootSourceKind::Fish,
                                           LootToolMode::None))
                        .then(argument("tool", Node::ArgumentKind::ItemStack)
                                  .executes(makeExec(LootSourceKind::Fish,
                                                     LootToolMode::ExplicitItem)))
                        .then(literal("mainhand")
                                  .executes(makeExec(LootSourceKind::Fish,
                                                     LootToolMode::MainHand)))
                        .then(literal("offhand")
                                  .executes(makeExec(LootSourceKind::Fish,
                                                     LootToolMode::OffHand))))));

  return builder;
}

// ---------------------------------------------------------------------------
// /enchant helpers
// ---------------------------------------------------------------------------

std::map<std::string, int> enchantmentRegistryValues() {
  std::map<std::string, int> values;
  for (const auto &spec : allEnchantments())
    values.emplace(std::string(spec.id), spec.registryId);
  return values;
}

int runEnchant(const Context &context, Source &source,
               const CommandContext &cmd, int level) {
  World *targetWorld = resolveWorld(context, source);
  if (!targetWorld) {
    source.failure("commands.enchant.failed");
    return 0;
  }

  const EnchantmentSpec *spec =
      findEnchantmentSpec(cmd.getString("enchantment"));
  if (!spec) {
    source.failure("commands.enchant.failed");
    return 0;
  }
  if (level > spec->maxLevel) {
    source.failure("commands.enchant.failed.level",
                   {std::to_string(level), std::to_string(spec->maxLevel)});
    return 0;
  }
  if (level < 1) {
    source.failure("commands.enchant.failed");
    return 0;
  }

  const EntitySelector &sel = cmd.getSelector("targets");
  const std::vector<Entity *> targets = sel.findEntities(context, source);
  if (targets.empty()) {
    source.failure(sel.playersOnlyType || sel.playerName
                       ? "argument.entity.notfound.player"
                       : "argument.entity.notfound.entity");
    return 0;
  }

  int success = 0;
  for (Entity *entity : targets) {
    auto *living = dynamic_cast<LivingEntity *>(entity);
    if (!living) {
      if (targets.size() == 1) {
        source.failure("commands.enchant.failed.entity",
                       {entityDisplayName(*entity)});
        return 0;
      }
      continue;
    }
    ItemStack held = living->getItemBySlot(EquipmentSlot::MainHand);
    if (held.empty()) {
      if (targets.size() == 1) {
        source.failure("commands.enchant.failed.itemless",
                       {entityDisplayName(*living)});
        return 0;
      }
      continue;
    }
    if (!enchantmentCanApplyToItem(*spec, held, false) ||
        !enchantmentCompatibleWithExisting(held, spec->id)) {
      if (targets.size() == 1) {
        source.failure("commands.enchant.failed.incompatible",
                       {std::string(held.id())});
        return 0;
      }
      continue;
    }
    ItemComponentData data =
        held.components ? *held.components : ItemComponentData{};
    data.getOrEmplace<ComponentId::Enchantments>()[std::string(spec->id)] = level;
    held = withItemComponents(std::move(held), std::move(data));
    living->setItemSlot(EquipmentSlot::MainHand, std::move(held));
    ++success;
  }

  if (success == 0) {
    source.failure("commands.enchant.failed");
    return 0;
  }
  if (targets.size() == 1) {
    source.success(
        "commands.enchant.success.single",
        {std::string(spec->id), entityDisplayName(*targets.front())}, true);
  } else {
    source.success("commands.enchant.success.multiple",
                   {std::string(spec->id), std::to_string(targets.size())},
                   true);
  }
  return success;
}

// ---------------------------------------------------------------------------
// /effect helpers
// ---------------------------------------------------------------------------

std::map<std::string, int> mobEffectRegistryValues() {
  std::map<std::string, int> values;
  for (int i = 0; i < static_cast<int>(MobEffectId::Count); ++i) {
    if (const auto id = mobEffectByRegistryId(i))
      values.emplace(std::string(mobEffectDef(*id).name), i);
  }
  return values;
}

std::vector<Entity *> resolveEffectTargets(const Context &context,
                                           Source &source,
                                           const CommandContext &cmd) {
  if (cmd.has("targets")) {
    const EntitySelector &sel = cmd.getSelector("targets");
    auto entities = sel.findEntities(context, source);
    if (entities.empty()) {
      source.failure(sel.playersOnlyType || sel.playerName
                         ? "argument.entity.notfound.player"
                         : "argument.entity.notfound.entity");
    }
    return entities;
  }
  if (source.entity)
    return {source.entity};
  if (ServerPlayer *sp =
          findPlayerByName(resolveWorld(context, source), source.name))
    return {sp};
  source.failure("argument.entity.notfound.player");
  return {};
}

int clearAllEffectsCmd(const Context &context, Source &source,
                       const CommandContext &cmd) {
  const auto targets = resolveEffectTargets(context, source, cmd);
  if (targets.empty())
    return 0;
  int count = 0;
  for (Entity *ent : targets) {
    if (auto *living = dynamic_cast<LivingEntity *>(ent)) {
      if (living->removeAllEffects())
        ++count;
    }
  }
  if (count == 0) {
    source.failure("commands.effect.clear.everything.failed");
    return 0;
  }
  if (targets.size() == 1) {
    source.success("commands.effect.clear.everything.success.single",
                   {entityDisplayName(*targets.front())}, true);
  } else {
    source.success("commands.effect.clear.everything.success.multiple",
                   {std::to_string(targets.size())}, true);
  }
  return count;
}

int clearSpecificEffectCmd(const Context &context, Source &source,
                           const CommandContext &cmd) {
  const auto targets = resolveEffectTargets(context, source, cmd);
  if (targets.empty())
    return 0;
  const auto id = mobEffectIdFromName(cmd.getString("effect"));
  if (!id) {
    source.failure("commands.effect.clear.specific.failed");
    return 0;
  }
  int count = 0;
  for (Entity *ent : targets) {
    if (auto *living = dynamic_cast<LivingEntity *>(ent)) {
      if (living->removeEffect(*id))
        ++count;
    }
  }
  if (count == 0) {
    source.failure("commands.effect.clear.specific.failed");
    return 0;
  }
  const std::string effectName(mobEffectDef(*id).name);
  if (targets.size() == 1) {
    source.success("commands.effect.clear.specific.success.single",
                   {effectName, entityDisplayName(*targets.front())}, true);
  } else {
    source.success("commands.effect.clear.specific.success.multiple",
                   {effectName, std::to_string(targets.size())}, true);
  }
  return count;
}

int giveEffectCmd(const Context &context, Source &source,
                  const CommandContext &cmd, bool infinite) {
  const auto targets = resolveEffectTargets(context, source, cmd);
  if (targets.empty())
    return 0;
  const auto id = mobEffectIdFromName(cmd.getString("effect"));
  if (!id) {
    source.failure("commands.effect.give.failed");
    return 0;
  }

  int duration = 0;
  if (infinite) {
    duration = MobEffectInstance::kInfiniteDuration;
  } else if (cmd.has("seconds")) {
    const int sec = cmd.getInt("seconds");
    duration = mobEffectDef(*id).instantaneous ? sec : sec * 20;
  } else {
    duration = mobEffectDef(*id).instantaneous ? 1 : 600;
  }

  const int amplifier = cmd.has("amplifier") ? cmd.getInt("amplifier") : 0;
  const bool visible =
      cmd.has("hideParticles") ? !cmd.getBool("hideParticles") : true;

  int count = 0;
  for (Entity *ent : targets) {
    if (auto *living = dynamic_cast<LivingEntity *>(ent)) {
      MobEffectInstance inst{*id, duration, amplifier, false, visible, true};
      if (living->addEffect(std::move(inst)))
        ++count;
    }
  }
  if (count == 0) {
    source.failure("commands.effect.give.failed");
    return 0;
  }

  const std::string effectName(mobEffectDef(*id).name);
  const std::string durText = std::to_string(
      duration == MobEffectInstance::kInfiniteDuration ? -1 : duration / 20);
  if (targets.size() == 1) {
    source.success(
        "commands.effect.give.success.single",
        {effectName, entityDisplayName(*targets.front()), durText}, true);
  } else {
    source.success("commands.effect.give.success.multiple",
                   {effectName, std::to_string(targets.size()), durText}, true);
  }
  return count;
}

template <class Builder>
Builder attachEffectDurationTail(Builder parent, bool isInfinite) {
  auto exec = [isInfinite](const Context &ctx, Source &src,
                           const CommandContext &cmd) {
    return giveEffectCmd(ctx, src, cmd, isInfinite);
  };
  parent.executes(exec).then(
      argument("amplifier", Node::ArgumentKind::Integer)
          .bounds(0, 255)
          .suggests({"0", "1", "2"})
          .executes(exec)
          .then(argument("hideParticles", Node::ArgumentKind::Bool)
                    .executes(exec)));
  return parent;
}

} // namespace

// ---------------------------------------------------------------------------
// Core 10 Command Registrations (Stage 1 Brigadier Fluent Builder API)
// ---------------------------------------------------------------------------

void registerTickCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("tick")
          // Commands.hasPermission(Commands.LEVEL_ADMINS).
          .requiresPermission(3)
          .then(literal("query").executes(
              [](const Context &ctx, Source &src, const CommandContext &) {
                return tickQuery(ctx, src);
              }))
          .then(literal("rate").then(
              argument("rate", Node::ArgumentKind::Float)
                  .bounds(1.0, 10000.0)
                  .suggests({"20"})
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    return setTickingRate(ctx, src, cmd.getFloat("rate"));
                  })))
          .then(literal("step")
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &) {
                      return step(ctx, src, 1);
                    })
                    .then(literal("stop").executes(
                        [](const Context &ctx, Source &src,
                           const CommandContext &) {
                          return stopStepping(ctx, src);
                        }))
                    .then(argument("time", Node::ArgumentKind::Time)
                              .min(1)
                              .suggests({"1t", "1s"})
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return step(ctx, src, cmd.getInt("time"));
                              })))
          .then(literal("sprint")
                    .then(literal("stop").executes(
                        [](const Context &ctx, Source &src,
                           const CommandContext &) {
                          return stopSprinting(ctx, src);
                        }))
                    .then(argument("time", Node::ArgumentKind::Time)
                              .min(1)
                              .suggests({"60s", "1d", "3d"})
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return sprint(ctx, src, cmd.getInt("time"));
                              })))
          .then(literal("unfreeze")
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &) {
                      return setFreeze(ctx, src, false);
                    }))
          .then(literal("freeze").executes([](const Context &ctx, Source &src,
                                              const CommandContext &) {
            return setFreeze(ctx, src, true);
          })));
}

void registerTimeCommand(Dispatcher &dispatcher) {
  // Commands.hasPermission(Commands.LEVEL_GAMEMASTERS).
  LiteralBuilder time = literal("time").requiresPermission(2);
  addClockActions(time);
  time.then(literal("query").then(literal("gametime").executes(
      [](const Context &ctx, Source &src, const CommandContext &) {
        return timeQueryGameTime(ctx, src);
      })));

  ArgumentBuilder clock =
      argument("clock", Node::ArgumentKind::Resource)
          .registry("minecraft:world_clock")
          .suggests({"minecraft:overworld", "minecraft:the_end"});
  addClockActions(clock);
  time.then(literal("of").then(std::move(clock)));

  dispatcher.registerCommand(std::move(time));
}

void registerDifficultyCommand(Dispatcher &dispatcher) {
  LiteralBuilder diff =
      literal("difficulty")
          .requiresPermission(2)
          .executes([](const Context &ctx, Source &src,
                       const CommandContext &) {
            World *w = resolveWorld(ctx, src);
            if (!w) {
              src.failure("commands.difficulty.failure");
              return 0;
            }
            const Difficulty d = w->difficulty;
            src.success("commands.difficulty.query", {difficultyKey(d)});
            return static_cast<int>(d);
          });

  constexpr struct {
    const char *name;
    Difficulty value;
  } kDiffs[] = {
      {"peaceful", Difficulty::Peaceful},
      {"easy", Difficulty::Easy},
      {"normal", Difficulty::Normal},
      {"hard", Difficulty::Hard},
  };
  for (const auto &entry : kDiffs) {
    diff.then(literal(entry.name)
                  .executes([val = entry.value](const Context &ctx, Source &src,
                                                const CommandContext &) {
                    return setDifficultyCmd(ctx, src, val);
                  }));
  }

  dispatcher.registerCommand(std::move(diff));
}

void registerGameRuleCommand(Dispatcher &dispatcher) {
  LiteralBuilder rule = literal("gamerule").requiresPermission(2);

  const auto addBoolRule = [&](const char *name,
                               bool WorldGameRules::*rulesField) {
    const bool fallback = WorldGameRules{}.*rulesField;
    rule.then(
        literal(name)
            .executes([name, rulesField, fallback](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &) {
              bool cur = fallback;
              if (ctx.gameRules)
                cur = ctx.gameRules->*rulesField;
              else if (World *w = resolveWorld(ctx, src))
                cur = w->rules.*rulesField;
              src.success("commands.gamerule.query",
                          {name, cur ? "true" : "false"});
              return cur ? 1 : 0;
            })
            .then(argument("value", Node::ArgumentKind::Bool)
                      .executes([name, rulesField](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cmd) {
                        const bool bval = cmd.getBool("value");
                        if (ctx.gameRules)
                          ctx.gameRules->*rulesField = bval;
                        if (World *w = resolveWorld(ctx, src))
                          w->rules.*rulesField = bval;
                        if (ctx.gameRulesChanged)
                          ctx.gameRulesChanged();
                        src.success("commands.gamerule.set",
                                    {name, bval ? "true" : "false"}, true);
                        return bval ? 1 : 0;
                      })));
  };

  addBoolRule("spawn_mobs", &WorldGameRules::spawnMobs);
  addBoolRule("spawn_monsters", &WorldGameRules::spawnMonsters);
  addBoolRule("spawn_patrols", &WorldGameRules::spawnPatrols);
  addBoolRule("spawn_phantoms", &WorldGameRules::spawnPhantoms);
  addBoolRule("spawn_wandering_traders",
              &WorldGameRules::spawnWanderingTraders);
  addBoolRule("spawn_wardens", &WorldGameRules::spawnWardens);
  addBoolRule("advance_time", &WorldGameRules::advanceTime);
  addBoolRule("advance_weather", &WorldGameRules::advanceWeather);
  addBoolRule("tnt_explodes", &WorldGameRules::tntExplodes);
  addBoolRule("mob_griefing", &WorldGameRules::mobGriefing);
  addBoolRule("water_source_conversion",
              &WorldGameRules::waterSourceConversion);
  addBoolRule("lava_source_conversion", &WorldGameRules::lavaSourceConversion);
  addBoolRule("spread_vines", &WorldGameRules::spreadVines);
  addBoolRule("block_drops", &WorldGameRules::blockDrops);
  addBoolRule("mob_drops", &WorldGameRules::mobDrops);
  addBoolRule("entity_drops", &WorldGameRules::entityDrops);
  addBoolRule("block_explosion_drop_decay",
              &WorldGameRules::blockExplosionDropDecay);
  addBoolRule("mob_explosion_drop_decay",
              &WorldGameRules::mobExplosionDropDecay);
  addBoolRule("tnt_explosion_drop_decay",
              &WorldGameRules::tntExplosionDropDecay);
  addBoolRule("keep_inventory", &WorldGameRules::keepInventory);
  addBoolRule("global_sound_events", &WorldGameRules::globalSoundEvents);
  addBoolRule("raids", &WorldGameRules::raids);
  addBoolRule("pvp", &WorldGameRules::pvp);
  addBoolRule("natural_health_regeneration",
              &WorldGameRules::naturalHealthRegeneration);
  addBoolRule("fall_damage", &WorldGameRules::fallDamage);
  addBoolRule("fire_damage", &WorldGameRules::fireDamage);
  addBoolRule("drowning_damage", &WorldGameRules::drowningDamage);
  addBoolRule("freeze_damage", &WorldGameRules::freezeDamage);
  addBoolRule("reduced_debug_info", &WorldGameRules::reducedDebugInfo);
  addBoolRule("universal_anger", &WorldGameRules::universalAnger);
  addBoolRule("forgive_dead_players", &WorldGameRules::forgiveDeadPlayers);
  addBoolRule("command_block_output", &WorldGameRules::commandBlockOutput);
  addBoolRule("spawner_blocks_work", &WorldGameRules::spawnerBlocksWork);
  addBoolRule("command_blocks_work", &WorldGameRules::commandBlocksWork);
  addBoolRule("send_command_feedback", &WorldGameRules::sendCommandFeedback);
  addBoolRule("allow_entering_nether_using_portals",
              &WorldGameRules::allowEnteringNetherUsingPortals);
  addBoolRule("elytra_movement_check", &WorldGameRules::elytraMovementCheck);
  addBoolRule("ender_pearls_vanish_on_death",
              &WorldGameRules::enderPearlsVanishOnDeath);
  addBoolRule("immediate_respawn", &WorldGameRules::immediateRespawn);
  addBoolRule("limited_crafting", &WorldGameRules::limitedCrafting);
  addBoolRule("locator_bar", &WorldGameRules::locatorBar);
  addBoolRule("log_admin_commands", &WorldGameRules::logAdminCommands);
  addBoolRule("player_movement_check", &WorldGameRules::playerMovementCheck);
  addBoolRule("projectiles_can_break_blocks",
              &WorldGameRules::projectilesCanBreakBlocks);
  addBoolRule("show_advancement_messages",
              &WorldGameRules::showAdvancementMessages);
  addBoolRule("show_death_messages", &WorldGameRules::showDeathMessages);
  addBoolRule("spectators_generate_chunks",
              &WorldGameRules::spectatorsGenerateChunks);

  const auto addIntRule = [&](const char *name, int WorldGameRules::*rulesField,
                              int minVal, int maxVal, int fallback,
                              std::vector<std::string> sugs) {
    rule.then(
        literal(name)
            .executes([name, rulesField, fallback](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &) {
              int cur = fallback;
              if (ctx.gameRules)
                cur = ctx.gameRules->*rulesField;
              else if (World *w = resolveWorld(ctx, src))
                cur = w->rules.*rulesField;
              src.success("commands.gamerule.query",
                          {name, std::to_string(cur)});
              return cur;
            })
            .then(argument("value", Node::ArgumentKind::Integer)
                      .bounds(minVal, maxVal)
                      .suggests(std::move(sugs))
                      .executes([name, rulesField, minVal, maxVal](
                                    const Context &ctx, Source &src,
                                    const CommandContext &cmd) {
                        const int val =
                            std::clamp(cmd.getInt("value"), minVal, maxVal);
                        if (ctx.gameRules)
                          ctx.gameRules->*rulesField = val;
                        if (World *w = resolveWorld(ctx, src))
                          w->rules.*rulesField = val;
                        if (ctx.gameRulesChanged)
                          ctx.gameRulesChanged();
                        src.success("commands.gamerule.set",
                                    {name, std::to_string(val)}, true);
                        return val;
                      })));
  };

  addIntRule("random_tick_speed", &WorldGameRules::randomTickSpeed, 0, 4096, 3,
             {"3", "0"});
  addIntRule("max_snow_accumulation_height",
             &WorldGameRules::maxSnowAccumulationHeight, 0, 8, 1,
             {"1", "0", "8"});
  addIntRule("fire_spread_radius_around_player",
             &WorldGameRules::fireSpreadRadiusAroundPlayer, -1,
             std::numeric_limits<int>::max(), 128, {"128", "0", "-1"});
  addIntRule("max_entity_cramming", &WorldGameRules::maxEntityCramming, 0,
             std::numeric_limits<int>::max(), 24, {"24", "0"});
  addIntRule("players_nether_portal_default_delay",
             &WorldGameRules::playersNetherPortalDefaultDelay, 0,
             std::numeric_limits<int>::max(), 80, {"80", "0"});
  addIntRule("players_nether_portal_creative_delay",
             &WorldGameRules::playersNetherPortalCreativeDelay, 0,
             std::numeric_limits<int>::max(), 0, {"0", "1"});
  addIntRule("players_sleeping_percentage",
             &WorldGameRules::playersSleepingPercentage, 0,
             std::numeric_limits<int>::max(), 100, {"100", "0", "50"});
  addIntRule("max_block_modifications", &WorldGameRules::maxBlockModifications,
             1, std::numeric_limits<int>::max(), 32768, {"32768", "1000"});
  addIntRule("max_command_forks", &WorldGameRules::maxCommandForks, 0,
             std::numeric_limits<int>::max(), 65536, {"65536", "0"});
  addIntRule("max_command_sequence_length",
             &WorldGameRules::maxCommandChainLength, 0,
             std::numeric_limits<int>::max(), 65536, {"65536", "0"});
  addIntRule("respawn_radius", &WorldGameRules::respawnRadius, 0,
             std::numeric_limits<int>::max(), 10, {"10", "0"});
  addIntRule("max_minecart_speed", &WorldGameRules::maxMinecartSpeed, 1, 1000,
             8, {"8", "20"});

  dispatcher.registerCommand(std::move(rule));
}

void registerGameModeCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("gamemode")
          .requiresPermission(2)
          .then(argument("gamemode", Node::ArgumentKind::GameMode)
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                      return setGameModeSelf(ctx, src,
                                             cmd.getGameMode("gamemode"));
                    })
                    .then(argument("target", Node::ArgumentKind::Players)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return setGameModeTargets(ctx, src, cmd);
                              }))));
}

void registerSummonCommand(Dispatcher &dispatcher) {
  std::vector<std::string> entitySuggestions;
  const auto &ids = registeredEntityFactoryIds();
  entitySuggestions.reserve(ids.size());
  for (std::string_view id : ids)
    entitySuggestions.emplace_back(id);

  dispatcher.registerCommand(
      literal("summon")
          .requiresPermission(2)
          .then(
              argument("entity", Node::ArgumentKind::Resource)
                  .registry("minecraft:entity_type")
                  .suggests(std::move(entitySuggestions))
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    return summonAt(ctx, src, cmd.getString("entity"),
                                    src.position, nullptr);
                  })
                  .then(argument("pos", Node::ArgumentKind::Vec3)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                              return summonAt(ctx, src, cmd.getString("entity"),
                                              cmd.getCoords("pos").resolve(src),
                                              nullptr);
                            })
                            .then(argument("nbt",
                                           Node::ArgumentKind::NbtCompoundTag)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cmd) {
                                        return summonAt(
                                            ctx, src, cmd.getString("entity"),
                                            cmd.getCoords("pos").resolve(src),
                                            &cmd.getNbt("nbt"));
                                      })))));
}

void registerWeatherCommand(Dispatcher &dispatcher) {
  LiteralBuilder weather = literal("weather").requiresPermission(2);

  constexpr struct {
    const char *name;
    WeatherCmdKind kind;
  } kModes[] = {
      {"clear", WeatherCmdKind::Clear},
      {"rain", WeatherCmdKind::Rain},
      {"thunder", WeatherCmdKind::Thunder},
  };
  for (const auto &entry : kModes) {
    weather.then(
        literal(entry.name)
            .executes([kind = entry.kind](const Context &ctx, Source &src,
                                          const CommandContext &) {
              return setWeatherCmd(ctx, src, kind, -1);
            })
            .then(argument("duration", Node::ArgumentKind::Time)
                      .min(1)
                      .suggests({"1t", "1s", "1d"})
                      .executes([kind = entry.kind](const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cmd) {
                        return setWeatherCmd(ctx, src, kind,
                                             cmd.getInt("duration"));
                      })));
  }

  dispatcher.registerCommand(std::move(weather));
}

void registerLootCommand(Dispatcher &dispatcher) {
  LiteralBuilder loot = literal("loot").requiresPermission(2);

  loot.then(literal("spawn").then(
      attachLootSources(argument("targetPos", Node::ArgumentKind::Vec3),
                        LootTargetKind::Spawn)));

  loot.then(literal("insert").then(
      attachLootSources(argument("targetPos", Node::ArgumentKind::BlockPos),
                        LootTargetKind::Insert)));

  loot.then(literal("give").then(
      attachLootSources(argument("players", Node::ArgumentKind::Players),
                        LootTargetKind::Give)));

  loot.then(
      literal("replace")
          .then(
              literal("block").then(
                  argument("targetPos", Node::ArgumentKind::BlockPos)
                      .then(
                          attachLootSources(
                              argument("slot", Node::ArgumentKind::StringWord),
                              LootTargetKind::ReplaceBlock)
                              .then(attachLootSources(
                                  argument("count",
                                           Node::ArgumentKind::Integer)
                                      .min(0),
                                  LootTargetKind::ReplaceBlock)))))
          .then(
              literal("entity").then(
                  argument("entities", Node::ArgumentKind::Entities)
                      .then(
                          attachLootSources(
                              argument("slot", Node::ArgumentKind::StringWord)
                                  .suggests({"weapon.mainhand",
                                             "weapon.offhand", "armor.head",
                                             "armor.chest", "armor.legs",
                                             "armor.feet", "armor.body",
                                             "saddle"}),
                              LootTargetKind::ReplaceEntity)
                              .then(attachLootSources(
                                  argument("count",
                                           Node::ArgumentKind::Integer)
                                      .min(0),
                                  LootTargetKind::ReplaceEntity))))));

  dispatcher.registerCommand(std::move(loot));
}

void registerEnchantCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("enchant")
          .requiresPermission(2)
          .then(argument("targets", Node::ArgumentKind::Entities)
                    .then(argument("enchantment", Node::ArgumentKind::Resource)
                              .registry("minecraft:enchantment",
                                        enchantmentRegistryValues())
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return runEnchant(ctx, src, cmd, 1);
                              })
                              .then(argument("level",
                                             Node::ArgumentKind::Integer)
                                        .min(0)
                                        .suggests({"1", "2", "3", "4", "5"})
                                        .executes([](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cmd) {
                                          return runEnchant(
                                              ctx, src, cmd,
                                              cmd.getInt("level"));
                                        })))));
}

void registerEffectCommand(Dispatcher &dispatcher) {
  auto effectValues = mobEffectRegistryValues();

  LiteralBuilder clearNode =
      literal("clear")
          .executes([](const Context &ctx, Source &src,
                       const CommandContext &cmd) {
            return clearAllEffectsCmd(ctx, src, cmd);
          })
          .then(argument("targets", Node::ArgumentKind::Entities)
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                      return clearAllEffectsCmd(ctx, src, cmd);
                    })
                    .then(argument("effect", Node::ArgumentKind::Resource)
                              .registry("minecraft:mob_effect", effectValues)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return clearSpecificEffectCmd(ctx, src, cmd);
                              })));

  LiteralBuilder giveNode = literal("give").then(
      argument("targets", Node::ArgumentKind::Entities)
          .then(argument("effect", Node::ArgumentKind::Resource)
                    .registry("minecraft:mob_effect", std::move(effectValues))
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                      return giveEffectCmd(ctx, src, cmd, false);
                    })
                    .then(attachEffectDurationTail(
                        argument("seconds", Node::ArgumentKind::Integer)
                            .bounds(1, 1000000)
                            .suggests({"30", "60", "120"}),
                        false))
                    .then(attachEffectDurationTail(literal("infinite"),
                                                   true))));

  dispatcher.registerCommand(literal("effect")
                                 .requiresPermission(2)
                                 .then(std::move(clearNode))
                                 .then(std::move(giveNode)));
}

void registerAttributeCommand(Dispatcher &);
void registerBossBarCommand(Dispatcher &);
void registerMeCommand(Dispatcher &);
void registerMsgCommand(Dispatcher &);
void registerTeamMsgCommand(Dispatcher &);
void registerSpawnPointCommand(Dispatcher &);
void registerStopSoundCommand(Dispatcher &);
void registerVersionCommand(Dispatcher &);

void registerVanillaCommands(Dispatcher &d) {
  // Core 10 commands
  registerTickCommand(d);
  registerTimeCommand(d);
  registerDifficultyCommand(d);
  registerGameRuleCommand(d);
  registerGameModeCommand(d);
  registerSummonCommand(d);
  registerWeatherCommand(d);
  registerLootCommand(d);
  registerEnchantCommand(d);
  registerEffectCommand(d);

  // World, block, and audio-visual commands
  registerSetBlockCommand(d);
  registerFillCommand(d);
  registerCloneCommand(d);
  registerForceLoadCommand(d);
  registerSeedCommand(d);
  registerParticleCommand(d);
  registerPlaySoundCommand(d);
  registerSetWorldSpawnCommand(d);
  registerDefaultGameModeCommand(d);
  registerHelpCommand(d);
  registerFillBiomeCommand(d);
  registerRandomCommand(d);
  registerReturnCommand(d);
  registerStopwatchCommand(d);
  registerSetIdleTimeoutCommand(d);
  registerRecipeCommand(d);

  // Entity, inventory, messaging, and /execute commands
  registerTeleportCommand(d);
  registerKillCommand(d);
  registerDamageCommand(d);
  registerGiveCommand(d);
  registerClearCommand(d);
  registerExperienceCommand(d);
  registerTagCommand(d);
  registerRideCommand(d);
  registerRotateCommand(d);
  registerSpectateCommand(d);
  registerSwingCommand(d);
  registerSayCommand(d);
  registerListCommand(d);
  registerExecuteCommand(d);

  // World border, locate, place, datapack, reload, and trigger commands
  registerWorldBorderAndPackCommands(d);
  // Item, scoreboard, team, data, function, schedule, title, tellraw,
  // spreadplayers, advancement, attribute, bossbar, messaging, spawnpoint,
  // stopsound, and version commands
  registerItemCommand(d);
  registerScoreboardCommand(d);
  registerTeamCommand(d);
  registerDataCommand(d);
  registerFunctionCommand(d);
  registerScheduleCommand(d);
  registerTitleCommand(d);
  registerTellRawCommand(d);
  registerSpreadPlayersCommand(d);
  registerAdvancementCommand(d);
  registerAttributeCommand(d);
  registerBossBarCommand(d);
  registerMeCommand(d);
  registerMsgCommand(d);
  registerTeamMsgCommand(d);
  registerSpawnPointCommand(d);
  registerStopSoundCommand(d);
  registerVersionCommand(d);
  registerTransferCommand(d);
  registerFetchProfileCommand(d);
  registerWaypointCommand(d);
  registerDialogCommand(d);
}

} // namespace tuff::command
