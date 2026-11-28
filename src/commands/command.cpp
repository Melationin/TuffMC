#include "redstone/commands/command.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/level/engine.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/item/enchantment.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/loot/loot_table.hpp"
#include "redstone/world/loot/loot_table_registry.hpp"
#include "redstone/world/chunk/storage.hpp"
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace redstone::command {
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
// Brigadier's StringReader.readFloat consumes only digits, '-', and '.'. It
// does not accept exponents, hexadecimal floats, signs like '+', NaN or
// Infinity. Parse the same lexical prefix, then require a finite float.
bool parseNumberPrefix(std::string_view token, float &out,
                       std::size_t &consumed) {
  consumed = 0;
  while (consumed < token.size()) {
    const char c = token[consumed];
    if ((c < '0' || c > '9') && c != '-' && c != '.')
      break;
    ++consumed;
  }
  if (consumed == 0)
    return false;
  const std::string text(token.substr(0, consumed));
  char *end = nullptr;
  const float value = std::strtof(text.c_str(), &end);
  if (end == text.c_str() || *end != '\0' || !std::isfinite(value))
    return false;
  out = value;
  return true;
}
bool parseFloat(std::string_view token, float &out) {
  std::size_t consumed = 0;
  return parseNumberPrefix(token, out, consumed) && consumed == token.size();
}
bool normalizeIdentifier(std::string_view token, std::string &out) {
  if (token.empty())
    return false;
  const auto colon = token.find(':');
  if (colon != std::string_view::npos &&
      token.find(':', colon + 1) != std::string_view::npos)
    return false;
  const auto valid = [](char c, bool path) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-' || c == '.' || (path && c == '/');
  };
  std::string_view ns, path;
  if (colon == std::string_view::npos) {
    ns = "minecraft";
    path = token;
  } else {
    ns = token.substr(0, colon);
    path = token.substr(colon + 1);
  }
  if (ns.empty() || path.empty() ||
      !std::all_of(ns.begin(), ns.end(), [&](char c) { return valid(c, false); }) ||
      !std::all_of(path.begin(), path.end(), [&](char c) { return valid(c, true); }))
    return false;
  out.assign(ns);
  out.push_back(':');
  out.append(path);
  return true;
}
int javaRoundFloat(float value) {
  if (std::isnan(value))
    return 0;
  const double rounded = std::floor(static_cast<double>(value) + 0.5);
  if (rounded <= std::numeric_limits<int>::min())
    return std::numeric_limits<int>::min();
  if (rounded >= std::numeric_limits<int>::max())
    return std::numeric_limits<int>::max();
  return static_cast<int>(rounded);
}
// TimeArgument: a float followed by "d", "s", "t" or nothing. The multiply
// remains float and Math.round(float) uses floor(value + 0.5), including its
// tie direction for negative values and int saturation.
bool parseTime(std::string_view token, int &out) {
  float value = 0;
  std::size_t consumed = 0;
  if (!parseNumberPrefix(token, value, consumed))
    return false;
  const std::string unit(token.substr(consumed));
  const int factor = unit == "d" ? 24000
                     : unit == "s" ? 20
                     : unit == "t" ? 1
                     : unit.empty() ? 1
                                    : 0;
  if (factor == 0)
    return false;
  out = javaRoundFloat(value * static_cast<float>(factor));
  return true;
}
bool resourceValue(const Node &node, std::string_view token, int &out) {
  std::string key(token);
  auto found = node.resourceValues.find(key);
  if (found == node.resourceValues.end() && key.find(':') == std::string::npos)
    found = node.resourceValues.find("minecraft:" + key);
  if (found == node.resourceValues.end())
    return false;
  out = found->second;
  return true;
}
Node &literal(Node &parent, std::string name) {
  parent.children.push_back(std::make_unique<Node>());
  Node &node = *parent.children.back();
  node.kind = Node::Kind::Literal;
  node.name = std::move(name);
  return node;
}
Node &argument(Node &parent, std::string name, Node::ArgumentKind kind,
               double minimum, double maximum = 0) {
  parent.children.push_back(std::make_unique<Node>());
  Node &node = *parent.children.back();
  node.kind = Node::Kind::Argument;
  node.name = std::move(name);
  node.argumentKind = kind;
  node.minimum = minimum;
  node.maximum = maximum;
  return node;
}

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
    source.success("commands.tick.query.rate.running",
                   {tickRateString, busyTime,
                    nanosToMilis(manager.nanosecondsPerTick())});
  }
  auto samples = context.tickTimes;
  std::sort(samples.begin(), samples.end());
  source.success("commands.tick.query.percentiles",
                 {nanosToMilis(samples[samples.size() / 2]),
                  nanosToMilis(samples[static_cast<std::size_t>(
                      samples.size() * 0.95)]),
                  nanosToMilis(samples[static_cast<std::size_t>(
                      samples.size() * 0.99)]),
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
BuiltinWorldClock clockFrom(const std::map<std::string, double> &values) {
  const auto found = values.find("clock");
  const int index = found == values.end() ? 0 : static_cast<int>(found->second);
  return index == 1 ? BuiltinWorldClock::TheEnd : BuiltinWorldClock::Overworld;
}
const char *clockName(BuiltinWorldClock clock) {
  return clock == BuiltinWorldClock::TheEnd ? "minecraft:the_end"
                                             : "minecraft:overworld";
}
void clockChanged(const Context &context, BuiltinWorldClock clock) {
  if (context.worldClockChanged)
    context.worldClockChanged(clock);
}
int wrapTime(std::int64_t value) {
  return static_cast<int>(value % 2147483647LL);
}
const TimelineDefinition &timelineFrom(
    const std::map<std::string, double> &values) {
  return kTimelines.at(static_cast<std::size_t>(values.at("timeline")));
}
const MarkerDefinition *markerById(std::string_view id,
                                   BuiltinWorldClock clock) {
  for (const MarkerDefinition &marker : kTimeMarkers)
    if (marker.clock == clock && marker.id == id)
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
  return static_cast<std::int64_t>(
      static_cast<std::uint64_t>(totalTicks) +
      static_cast<std::uint64_t>(offset));
}
std::vector<std::string> visibleMarkerSuggestions(
    const std::map<std::string, double> &values) {
  const BuiltinWorldClock clock = clockFrom(values);
  std::vector<std::string> result;
  for (const MarkerDefinition &marker : kTimeMarkers)
    if (marker.clock == clock && marker.showInCommands)
      result.emplace_back(marker.id);
  return result;
}
std::vector<std::string> timelineSuggestions(
    const std::map<std::string, double> &values) {
  const BuiltinWorldClock clock = clockFrom(values);
  std::vector<std::string> result;
  for (const TimelineDefinition &timeline : kTimelines)
    if (timeline.clock == clock)
      result.emplace_back(timeline.id);
  return result;
}
int timeSetMarker(const Context &context, Source &source,
                  const std::map<std::string, double> &values,
                  const std::map<std::string, std::string> &strings) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  const std::string &id = strings.at("timemarker");
  const MarkerDefinition *marker = markerById(id, clock);
  if (!marker) {
    source.failure("commands.time.no_time_marker_found",
                   {"ResourceKey[minecraft:clock_time_marker / " + id + "]",
                    clockName(clock)});
    return 0;
  }
  WorldClockState state = context.worldClocks->state(clock);
  state.totalTicks = moveToMarker(state.totalTicks, *marker);
  state.partialTick = 0.0f;
  (void)context.worldClocks->setClock(clock, state);
  clockChanged(context, clock);
  source.success("commands.time.set.time_marker",
                 {clockName(clock), id}, true);
  return wrapTime(state.totalTicks);
}
int timeQueryTimeline(const Context &context, Source &source,
                      const std::map<std::string, double> &values) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  const TimelineDefinition &timeline = timelineFrom(values);
  if (timeline.clock != clock) {
    source.failure("commands.time.wrong_timeline_for_clock",
                   {timeline.id, clockName(clock)});
    return 0;
  }
  const std::int64_t total = context.worldClocks->state(clock).totalTicks;
  const std::int64_t current =
      timeline.periodTicks ? total % timeline.periodTicks : total;
  source.success("commands.time.query.timeline",
                 {timeline.id, std::to_string(current)});
  return wrapTime(current);
}
int timeQueryTimelineRepetitions(
    const Context &context, Source &source,
    const std::map<std::string, double> &values) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  const TimelineDefinition &timeline = timelineFrom(values);
  if (timeline.clock != clock) {
    source.failure("commands.time.wrong_timeline_for_clock",
                   {timeline.id, clockName(clock)});
    return 0;
  }
  std::int64_t repetitions = 0;
  if (timeline.periodTicks) {
    const std::int64_t quotient =
        context.worldClocks->state(clock).totalTicks / timeline.periodTicks;
    // Timeline.getPeriodCount returns an int narrowed from the long quotient;
    // queryTimelineRepetitions then sign-extends that int back to long.
    const auto bits = static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(quotient));
    repetitions = static_cast<std::int64_t>(std::bit_cast<std::int32_t>(bits));
  }
  source.success("commands.time.query.timeline.repetitions",
                 {timeline.id, std::to_string(repetitions)});
  return wrapTime(repetitions);
}
int timeQueryGameTime(const Context &context, Source &source) {
  if (!context.world)
    return 0;
  const std::int64_t time = context.world->gameTime();
  source.success("commands.time.query.gametime", {std::to_string(time)});
  return wrapTime(time);
}
int timeQuery(const Context &context, Source &source,
              const std::map<std::string, double> &values) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  const std::int64_t total = context.worldClocks->state(clock).totalTicks;
  source.success("commands.time.query.absolute",
                 {clockName(clock), std::to_string(total)});
  return wrapTime(total);
}
int timeSet(const Context &context, Source &source,
            const std::map<std::string, double> &values) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  WorldClockState state = context.worldClocks->state(clock);
  const int ticks = static_cast<int>(values.at("time"));
  state.totalTicks = ticks;
  state.partialTick = 0.0f;
  (void)context.worldClocks->setClock(clock, state);
  clockChanged(context, clock);
  source.success("commands.time.set.absolute",
                 {clockName(clock), std::to_string(ticks)}, true);
  return ticks;
}
int timeAdd(const Context &context, Source &source,
            const std::map<std::string, double> &values) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  WorldClockState state = context.worldClocks->state(clock);
  const int delta = static_cast<int>(values.at("time"));
  state.totalTicks = static_cast<std::int64_t>(
      static_cast<std::uint64_t>(state.totalTicks) +
      static_cast<std::uint64_t>(static_cast<std::int64_t>(delta)));
  if (state.totalTicks < 0)
    state.totalTicks = 0;
  (void)context.worldClocks->setClock(clock, state);
  clockChanged(context, clock);
  source.success("commands.time.set.absolute",
                 {clockName(clock), std::to_string(state.totalTicks)}, true);
  return wrapTime(state.totalTicks);
}
int timePause(const Context &context, Source &source,
              const std::map<std::string, double> &values, bool paused) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  WorldClockState state = context.worldClocks->state(clock);
  state.paused = paused;
  (void)context.worldClocks->setClock(clock, state);
  clockChanged(context, clock);
  source.success(paused ? "commands.time.pause" : "commands.time.resume",
                 {clockName(clock)}, true);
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
             const std::map<std::string, double> &values) {
  if (!context.worldClocks)
    return 0;
  const BuiltinWorldClock clock = clockFrom(values);
  WorldClockState state = context.worldClocks->state(clock);
  state.rate = static_cast<float>(values.at("rate"));
  (void)context.worldClocks->setClock(clock, state);
  clockChanged(context, clock);
  source.success("commands.time.rate",
                 {clockName(clock), floatText(state.rate)}, true);
  return 1;
}
Node &ensureLiteral(Node &parent, const std::string &name) {
  for (auto &child : parent.children)
    if (child->kind == Node::Kind::Literal && child->name == name)
      return *child;
  return literal(parent, name);
}
void addClockActions(Node &parent) {
  Node &set = ensureLiteral(parent, "set");
  Node &setTime = argument(set, "time", Node::ArgumentKind::Time, 0);
  setTime.suggestions = {"0d", "0s", "0t", "0"};
  setTime.executes = [](const Context &context, Source &source,
                        const auto &values) {
    return timeSet(context, source, values);
  };
  Node &marker = argument(set, "timemarker",
                          Node::ArgumentKind::Identifier, 0);
  marker.dynamicSuggestions = visibleMarkerSuggestions;
  marker.executesWithStrings =
      [](const Context &context, Source &source, const auto &values,
         const auto &strings) {
        return timeSetMarker(context, source, values, strings);
      };

  Node &add = ensureLiteral(parent, "add");
  Node &addTime =
      argument(add, "time", Node::ArgumentKind::Time,
               static_cast<double>(std::numeric_limits<int>::min()));
  addTime.suggestions = {"0d", "0s", "0t", "0"};
  addTime.executes = [](const Context &context, Source &source,
                        const auto &values) {
    return timeAdd(context, source, values);
  };

  ensureLiteral(parent, "pause").executes =
      [](const Context &context, Source &source, const auto &values) {
        return timePause(context, source, values, true);
      };
  ensureLiteral(parent, "resume").executes =
      [](const Context &context, Source &source, const auto &values) {
        return timePause(context, source, values, false);
      };

  Node &rate = ensureLiteral(parent, "rate");
  Node &rateValue =
      argument(rate, "rate", Node::ArgumentKind::Float, 1.0e-5, 1000.0);
  rateValue.suggestions = {"1.0"};
  rateValue.executes = [](const Context &context, Source &source,
                          const auto &values) {
    return timeRate(context, source, values);
  };

  Node &query = ensureLiteral(parent, "query");
  ensureLiteral(query, "time").executes =
      [](const Context &context, Source &source, const auto &values) {
        return timeQuery(context, source, values);
      };
  Node &timeline =
      argument(query, "timeline", Node::ArgumentKind::Resource, 0);
  timeline.resourceRegistry = "minecraft:timeline";
  timeline.resourceValues = {
      {"minecraft:day", 0},
      {"minecraft:early_game", 1},
      {"minecraft:moon", 2},
      {"minecraft:villager_schedule", 3},
  };
  timeline.dynamicSuggestions = timelineSuggestions;
  timeline.executes = [](const Context &context, Source &source,
                         const auto &values) {
    return timeQueryTimeline(context, source, values);
  };
  ensureLiteral(timeline, "repetition").executes =
      [](const Context &context, Source &source, const auto &values) {
        return timeQueryTimelineRepetitions(context, source, values);
      };
}
} // namespace

void Source::success(std::string key, std::vector<std::string> args,
                     bool broadcast) {
  messages.push_back(
      Message{std::move(key), std::move(args), false, broadcast});
}
void Source::failure(std::string key, std::vector<std::string> args) {
  messages.push_back(Message{std::move(key), std::move(args), true, false});
}

Dispatcher::Dispatcher() : root_(std::make_unique<Node>()) {}
Node &Dispatcher::root() { return *root_; }
const Node &Dispatcher::root() const { return *root_; }

int Dispatcher::run(std::string_view line, Source &source,
                    const Context &context) const {
  std::vector<std::string_view> tokens;
  for (std::size_t i = 0; i < line.size();) {
    while (i < line.size() && line[i] == ' ')
      ++i;
    const std::size_t start = i;
    while (i < line.size() && line[i] != ' ')
      ++i;
    if (i > start)
      tokens.push_back(line.substr(start, i - start));
  }
  if (tokens.empty())
    return -1;
  std::map<std::string, double> values;
  std::map<std::string, std::string> strings;
  const Node *node = root_.get();
  for (const auto &token : tokens) {
    const Node *next = nullptr;
    for (const auto &child : node->children) {
      if (child->kind == Node::Kind::Literal && child->name == token) {
        next = child.get();
        break;
      }
    }
    if (!next) {
      for (const auto &child : node->children) {
        if (child->kind != Node::Kind::Argument)
          continue;
        if (child->requirement && !child->requirement(source))
          continue;
        double value = 0;
        if (child->argumentKind == Node::ArgumentKind::Float) {
          float parsed = 0;
          if (!parseFloat(token, parsed) ||
              parsed < static_cast<float>(child->minimum) ||
              parsed > static_cast<float>(child->maximum))
            continue;
          value = parsed;
        } else if (child->argumentKind == Node::ArgumentKind::Time) {
          int ticks = 0;
          if (!parseTime(token, ticks) || ticks < child->minimum)
            continue;
          value = ticks;
        } else if (child->argumentKind == Node::ArgumentKind::Resource) {
          int resource = 0;
          if (!resourceValue(*child, token, resource))
            continue;
          value = resource;
        } else if (child->argumentKind == Node::ArgumentKind::Players) {
          if (token.empty())
            continue;
          strings[child->name] = std::string(token);
        } else {
          std::string identifier;
          if (!normalizeIdentifier(token, identifier))
            continue;
          strings[child->name] = std::move(identifier);
        }
        values[child->name] = value;
        next = child.get();
        break;
      }
    }
    if (!next)
      return -1;
    // Brigadier prunes children whose requirement fails, so an unreachable node
    // answers exactly like an unknown command.
    if (next->requirement && !next->requirement(source))
      return -1;
    node = next;
  }
  if (node->executesWithStrings)
    return node->executesWithStrings(context, source, values, strings);
  if (!node->executes)
    return -1;
  return node->executes(context, source, values);
}

Completion Dispatcher::suggestions(std::string_view line,
                                   const Source &source) const {
  // Brigadier parses the whole input, stops at the first error, and offers the
  // children of the deepest reachable node. The builder then keeps the entries
  // that start with the unfinished word.
  Completion completion;
  const std::size_t lastSpace = line.find_last_of(' ');
  const std::size_t wordStart =
      lastSpace == std::string_view::npos ? 0 : lastSpace + 1;
  const std::string_view word = line.substr(wordStart);
  completion.start = static_cast<int>(wordStart);
  completion.length = static_cast<int>(word.size());
  const std::string_view completed = line.substr(0, wordStart);

  std::vector<std::string_view> tokens;
  for (std::size_t i = 0; i < completed.size();) {
    while (i < completed.size() && completed[i] == ' ')
      ++i;
    const std::size_t start = i;
    while (i < completed.size() && completed[i] != ' ')
      ++i;
    if (i > start)
      tokens.push_back(completed.substr(start, i - start));
  }
  const Node *node = root_.get();
  std::map<std::string, double> values;
  if (node->requirement && !node->requirement(source))
    return completion;
  for (const auto &token : tokens) {
    const Node *next = nullptr;
    for (const auto &child : node->children) {
      if (child->kind != Node::Kind::Literal || child->name != token)
        continue;
      if (child->requirement && !child->requirement(source))
        continue;
      next = child.get();
      break;
    }
    if (!next) {
      for (const auto &child : node->children) {
        if (child->kind != Node::Kind::Argument)
          continue;
        if (child->requirement && !child->requirement(source))
          continue;
        bool accepted = false;
        if (child->argumentKind == Node::ArgumentKind::Float) {
          float value = 0;
          accepted = parseFloat(token, value) &&
                     value >= static_cast<float>(child->minimum) &&
                     value <= static_cast<float>(child->maximum);
        } else if (child->argumentKind == Node::ArgumentKind::Time) {
          int ticks = 0;
          accepted = parseTime(token, ticks) && ticks >= child->minimum;
        } else if (child->argumentKind == Node::ArgumentKind::Resource) {
          int resource = 0;
          accepted = resourceValue(*child, token, resource);
        } else {
          std::string identifier;
          accepted = normalizeIdentifier(token, identifier);
        }
        if (!accepted)
          continue;
        if (child->argumentKind == Node::ArgumentKind::Float ||
            child->argumentKind == Node::ArgumentKind::Time) {
          // The executed command reparses the completed word; suggestions only
          // need it to select the node path.
        } else if (child->argumentKind == Node::ArgumentKind::Resource) {
          int resource = 0;
          (void)resourceValue(*child, token, resource);
          values[child->name] = resource;
        }
        next = child.get();
        break;
      }
    }
    // An unterminated last word is not parsed here: the suggestion range covers
    // it, and brigadier stops at the first error anyway.
    if (!next)
      return completion;
    node = next;
  }
  for (const auto &child : node->children) {
    if (child->requirement && !child->requirement(source))
      continue;
    if (child->kind == Node::Kind::Literal) {
      if (child->name.starts_with(word))
        completion.texts.push_back(child->name);
      continue;
    }
    // Resource-dependent and fixed suggestions are filtered against the
    // unfinished word. Marker/timeline lists depend on the already selected
    // clock.
    const auto candidates = child->dynamicSuggestions
                                ? child->dynamicSuggestions(values)
                                : child->suggestions;
    for (const auto &suggestion : candidates)
      if (suggestion.starts_with(word))
        completion.texts.push_back(suggestion);
  }
  return completion;
}

void registerTickCommand(Dispatcher &dispatcher) {
  Node &tick = literal(dispatcher.root(), "tick");
  // Commands.hasPermission(Commands.LEVEL_ADMINS).
  tick.requirement = [](const Source &source) { return source.permissionLevel >= 3; };

  literal(tick, "query").executes =
      [](const Context &context, Source &source, const auto &) {
        return tickQuery(context, source);
      };

  Node &rate = literal(tick, "rate");
  Node &rateArg =
      argument(rate, "rate", Node::ArgumentKind::Float, 1.0, 10000.0);
  rateArg.suggestions = {"20"};
  rateArg.executes =
      [](const Context &context, Source &source, const auto &values) {
        return setTickingRate(context, source,
                              static_cast<float>(values.at("rate")));
      };

  Node &stepNode = literal(tick, "step");
  stepNode.executes = [](const Context &context, Source &source, const auto &) {
    return step(context, source, 1);
  };
  literal(stepNode, "stop").executes =
      [](const Context &context, Source &source, const auto &) {
        return stopStepping(context, source);
      };
  Node &stepTime = argument(stepNode, "time", Node::ArgumentKind::Time, 1);
  stepTime.suggestions = {"1t", "1s"};
  stepTime.executes =
      [](const Context &context, Source &source, const auto &values) {
        return step(context, source, static_cast<int>(values.at("time")));
      };

  Node &sprintNode = literal(tick, "sprint");
  literal(sprintNode, "stop").executes =
      [](const Context &context, Source &source, const auto &) {
        return stopSprinting(context, source);
      };
  Node &sprintTime =
      argument(sprintNode, "time", Node::ArgumentKind::Time, 1);
  sprintTime.suggestions = {"60s", "1d", "3d"};
  sprintTime.executes =
      [](const Context &context, Source &source, const auto &values) {
        return sprint(context, source, static_cast<int>(values.at("time")));
      };

  literal(tick, "unfreeze").executes =
      [](const Context &context, Source &source, const auto &) {
        return setFreeze(context, source, false);
      };
  literal(tick, "freeze").executes =
      [](const Context &context, Source &source, const auto &) {
        return setFreeze(context, source, true);
      };
}

void registerTimeCommand(Dispatcher &dispatcher) {
  Node &time = literal(dispatcher.root(), "time");
  // Commands.hasPermission(Commands.LEVEL_GAMEMASTERS).
  time.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  addClockActions(time);

  Node &query = ensureLiteral(time, "query");
  ensureLiteral(query, "gametime").executes =
      [](const Context &context, Source &source, const auto &) {
        return timeQueryGameTime(context, source);
      };

  Node &of = literal(time, "of");
  Node &clock = argument(of, "clock", Node::ArgumentKind::Resource, 0);
  clock.resourceRegistry = "minecraft:world_clock";
  clock.resourceValues = {{"minecraft:overworld", 0},
                          {"minecraft:the_end", 1}};
  clock.suggestions = {"minecraft:overworld", "minecraft:the_end"};
  addClockActions(clock);
}

namespace {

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
  } else if (context.world) {
    context.world->setDifficulty(d);
  } else {
    source.failure("commands.difficulty.failure");
    return 0;
  }
  source.success("commands.difficulty.success", {difficultyKey(d)}, true);
  return static_cast<int>(d);
}

int summonAt(const Context &context, Source &source, const std::string &entityId,
             Vec3 pos) {
  World *targetWorld = source.world ? source.world : context.world;
  if (!targetWorld) {
    source.failure("commands.summon.failed");
    return 0;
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
  targetWorld->addEntity(entity);
  source.success("commands.summon.success", {entityId}, true);
  return 1;
}

} // namespace

void registerDifficultyCommand(Dispatcher &dispatcher) {
  Node &diff = literal(dispatcher.root(), "difficulty");
  diff.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  diff.executes = [](const Context &context, Source &source, const auto &) {
    if (!context.world) {
      source.failure("commands.difficulty.failure");
      return 0;
    }
    const Difficulty d = context.world->difficulty;
    source.success("commands.difficulty.query", {difficultyKey(d)});
    return static_cast<int>(d);
  };
  const struct {
    const char *name;
    Difficulty value;
  } kDiffs[] = {
      {"peaceful", Difficulty::Peaceful},
      {"easy", Difficulty::Easy},
      {"normal", Difficulty::Normal},
      {"hard", Difficulty::Hard},
  };
  for (const auto &entry : kDiffs) {
    literal(diff, entry.name).executes =
        [val = entry.value](const Context &context, Source &source,
                            const auto &) {
          return setDifficultyCmd(context, source, val);
        };
  }
}

void registerGameRuleCommand(Dispatcher &dispatcher) {
  Node &rule = literal(dispatcher.root(), "gamerule");
  rule.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  const auto addBoolRule =
      [&](const char *name, bool WorldGameRules::*rulesField,
          bool World::*worldField) {
        Node &node = literal(rule, name);
        node.executes = [name, rulesField, worldField](
                            const Context &context, Source &source,
                            const auto &) {
          bool cur = true;
          if (context.gameRules)
            cur = context.gameRules->*rulesField;
          else if (context.world && worldField != nullptr)
            cur = context.world->*worldField;
          source.success("commands.gamerule.query",
                         {name, cur ? "true" : "false"});
          return cur ? 1 : 0;
        };
        for (const bool bval : {true, false}) {
          literal(node, bval ? "true" : "false").executes =
              [name, rulesField, worldField, bval](
                  const Context &context, Source &source, const auto &) {
                if (context.gameRules)
                  context.gameRules->*rulesField = bval;
                if (context.world && worldField != nullptr)
                  context.world->*worldField = bval;
                if (context.gameRulesChanged)
                  context.gameRulesChanged();
                source.success("commands.gamerule.set",
                               {name, bval ? "true" : "false"}, true);
                return bval ? 1 : 0;
              };
        }
      };

  addBoolRule("spawn_mobs", &WorldGameRules::spawnMobs, &World::spawnMobs);
  addBoolRule("spawn_monsters", &WorldGameRules::spawnMonsters,
              &World::spawnMonsters);
  addBoolRule("spawn_patrols", &WorldGameRules::spawnPatrols,
              &World::spawnPatrols);
  addBoolRule("spawn_phantoms", &WorldGameRules::spawnPhantoms,
              &World::spawnPhantoms);
  addBoolRule("spawn_wandering_traders",
              &WorldGameRules::spawnWanderingTraders,
              &World::spawnWanderingTraders);
  addBoolRule("advance_time", &WorldGameRules::advanceTime, nullptr);
  addBoolRule("advance_weather", &WorldGameRules::advanceWeather,
              &World::advanceWeather);
  addBoolRule("tnt_explodes", &WorldGameRules::tntExplodes,
              &World::tntExplodes);
  addBoolRule("water_source_conversion",
              &WorldGameRules::waterSourceConversion,
              &World::waterSourceConversion);
  addBoolRule("lava_source_conversion", &WorldGameRules::lavaSourceConversion,
              &World::lavaSourceConversion);
  addBoolRule("block_drops", &WorldGameRules::blockDrops,
              &World::blockDropsEnabled);
  addBoolRule("mob_drops", &WorldGameRules::mobDrops,
              &World::mobDropsEnabled);
  addBoolRule("block_explosion_drop_decay",
              &WorldGameRules::blockExplosionDropDecay,
              &World::blockExplosionDropDecay);
  addBoolRule("keep_inventory", &WorldGameRules::keepInventory,
              &World::keepInventoryEnabled);

  const auto addIntRule = [&](const char *name, int WorldGameRules::*rulesField,
                              int World::*worldField, int minVal, int maxVal,
                              int fallback,
                              std::initializer_list<const char *> sugs) {
    Node &node = literal(rule, name);
    node.executes = [name, rulesField, worldField, fallback](
                        const Context &context, Source &source, const auto &) {
      int cur = fallback;
      if (context.gameRules)
        cur = context.gameRules->*rulesField;
      else if (context.world && worldField != nullptr)
        cur = context.world->*worldField;
      source.success("commands.gamerule.query", {name, std::to_string(cur)});
      return cur;
    };
    Node &valNode =
        argument(node, "value", Node::ArgumentKind::Float, minVal, maxVal);
    for (const char *s : sugs)
      valNode.suggestions.emplace_back(s);
    valNode.executes = [name, rulesField, worldField, minVal, maxVal](
                           const Context &context, Source &source,
                           const auto &values) {
      const int val =
          std::clamp(static_cast<int>(values.at("value")), minVal, maxVal);
      if (context.gameRules)
        context.gameRules->*rulesField = val;
      if (context.world && worldField != nullptr)
        context.world->*worldField = val;
      if (context.gameRulesChanged)
        context.gameRulesChanged();
      source.success("commands.gamerule.set", {name, std::to_string(val)}, true);
      return val;
    };
  };

  addIntRule("random_tick_speed", &WorldGameRules::randomTickSpeed,
             &World::randomTickSpeed, 0, 4096, 3, {"3", "0"});
  addIntRule("max_snow_accumulation_height",
             &WorldGameRules::maxSnowAccumulationHeight,
             &World::maxSnowAccumulationHeight, 0, 8, 1, {"1", "0", "8"});
  addIntRule("players_nether_portal_default_delay",
             &WorldGameRules::playersNetherPortalDefaultDelay,
             &World::playersNetherPortalDefaultDelay, 0,
             std::numeric_limits<int>::max(), 80, {"80", "0"});
  addIntRule("players_nether_portal_creative_delay",
             &WorldGameRules::playersNetherPortalCreativeDelay,
             &World::playersNetherPortalCreativeDelay, 0,
             std::numeric_limits<int>::max(), 0, {"0", "1"});
}

void registerGameModeCommand(Dispatcher &dispatcher) {
  Node &gm = literal(dispatcher.root(), "gamemode");
  gm.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  const struct {
    const char *name;
    int mode;
  } kModes[] = {
      {"survival", 0},
      {"creative", 1},
      {"adventure", 2},
      {"spectator", 3},
  };
  for (const auto &entry : kModes) {
    Node &modeNode = literal(gm, entry.name);
    modeNode.executes = [name = entry.name, mode = entry.mode](
                            const Context &, Source &source, const auto &) {
      if (!source.setGameMode) {
        source.failure("commands.gamemode.failed");
        return 0;
      }
      source.setGameMode(mode);
      source.success("commands.gamemode.success.self",
                     {std::string("gameMode.") + name}, true);
      return 1;
    };
    Node &targetNode =
        argument(modeNode, "target", Node::ArgumentKind::Players, 0);
    targetNode.suggestions = {"@s", "@p", "@a"};
    targetNode.executesWithStrings =
        [name = entry.name, mode = entry.mode](const Context &context,
                                               Source &source, const auto &,
                                               const auto &strings) {
          const std::string &target = strings.at("target");
          if (target == "@s" ||
              (!source.name.empty() && target == source.name)) {
            if (source.setGameMode) {
              source.setGameMode(mode);
              source.success("commands.gamemode.success.self",
                             {std::string("gameMode.") + name}, true);
              return 1;
            }
          }
          if (context.setPlayerGameMode) {
            const int updated = context.setPlayerGameMode(target, mode);
            if (updated > 0) {
              source.success("commands.gamemode.success.other",
                             {target, std::string("gameMode.") + name}, true);
              return updated;
            }
          }
          source.failure("argument.entity.notfound.player");
          return 0;
        };
  }
}

void registerSummonCommand(Dispatcher &dispatcher) {
  Node &summon = literal(dispatcher.root(), "summon");
  summon.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  Node &entity =
      argument(summon, "entity", Node::ArgumentKind::Identifier, 0);
  for (std::string_view entityId : registeredEntityFactoryIds())
    entity.suggestions.emplace_back(entityId);
  entity.executesWithStrings =
      [](const Context &context, Source &source, const auto &,
         const auto &strings) {
        return summonAt(context, source, strings.at("entity"), source.position);
      };
  constexpr double kMinCoord = -30000000.0;
  constexpr double kMaxCoord = 30000000.0;
  Node &x = argument(entity, "x", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
  Node &y = argument(x, "y", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
  Node &z = argument(y, "z", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
  z.executesWithStrings =
      [](const Context &context, Source &source, const auto &values,
         const auto &strings) {
        return summonAt(context, source, strings.at("entity"),
                        Vec3{values.at("x"), values.at("y"), values.at("z")});
      };
}

namespace {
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
      return minInclusive + target->random.nextInt(maxInclusive - minInclusive + 1);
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
  return resolved;
}
} // namespace

void registerWeatherCommand(Dispatcher &dispatcher) {
  Node &weather = literal(dispatcher.root(), "weather");
  weather.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  const struct {
    const char *name;
    WeatherCmdKind kind;
  } kModes[] = {
      {"clear", WeatherCmdKind::Clear},
      {"rain", WeatherCmdKind::Rain},
      {"thunder", WeatherCmdKind::Thunder},
  };
  for (const auto &entry : kModes) {
    Node &modeNode = literal(weather, entry.name);
    modeNode.executes = [kind = entry.kind](const Context &context,
                                            Source &source, const auto &) {
      return setWeatherCmd(context, source, kind, -1);
    };
    Node &durNode = argument(modeNode, "duration", Node::ArgumentKind::Time, 1);
    durNode.suggestions = {"1t", "1s", "1d"};
    durNode.executes = [kind = entry.kind](const Context &context,
                                           Source &source,
                                           const auto &values) {
      return setWeatherCmd(context, source, kind,
                           static_cast<int>(values.at("duration")));
    };
  }
}

namespace {

std::vector<ItemStack> evaluateCommandLootTable(World &world,
                                                std::string_view tableId,
                                                Vec3 origin,
                                                Entity *sourceEntity = nullptr) {
  const LootTable *table = world.lootTables().find(tableId);
  if (!table)
    return {};
  LootParams params;
  params.world = &world;
  params.origin = origin;
  params.thisEntity = sourceEntity;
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

int lootDropReport(Source &source, int droppedStacks) {
  if (droppedStacks == 1)
    source.success("commands.drop.success.single", {"1", "1"}, true);
  else
    source.success("commands.drop.success.multiple",
                   {std::to_string(droppedStacks)}, true);
  return droppedStacks;
}

} // namespace

void registerLootCommand(Dispatcher &dispatcher) {
  // 源码对照 `net.minecraft.server.commands.LootCommand`：
  // 支持 `/loot spawn <x> <y> <z> loot <table>`、
  // `/loot spawn <x> <y> <z> mine <bx> <by> <bz> [<tool>]`、
  // `/loot insert <x> <y> <z> loot <table>` 与 `/loot give <player> loot <table>`。
  // TODO(LT-5): `/loot fish`、`/loot replace ...`、实体选择器 `@e/@p/@s` 与 `kill <target>`
  // 暂未完整接入（命令解析器当前尚未支持 EntitySelectorArgument）。
  Node &loot = literal(dispatcher.root(), "loot");
  loot.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  constexpr double kMinCoord = -30000000.0;
  constexpr double kMaxCoord = 30000000.0;

  // /loot spawn <x> <y> <z> (loot <table> | mine <bx> <by> <bz> [<tool>])
  {
    Node &spawn = literal(loot, "spawn");
    Node &sx = argument(spawn, "x", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    Node &sy = argument(sx, "y", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    Node &sz = argument(sy, "z", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);

    Node &spawnLoot = literal(sz, "loot");
    Node &tableArg =
        argument(spawnLoot, "loot_table", Node::ArgumentKind::Identifier, 0);
    tableArg.executesWithStrings =
        [](const Context &context, Source &source, const auto &values,
           const auto &strings) {
          World *target = context.world ? context.world : source.world;
          if (!target) {
            source.failure("commands.loot.failed");
            return 0;
          }
          const Vec3 pos{values.at("x"), values.at("y"), values.at("z")};
          const auto drops = evaluateCommandLootTable(
              *target, strings.at("loot_table"), pos);
          int count = 0;
          for (const auto &drop : drops) {
            if (!drop.empty()) {
              target->spawnItemAt(pos, drop);
              ++count;
            }
          }
          return lootDropReport(source, count);
        };

    Node &spawnMine = literal(sz, "mine");
    Node &bx = argument(spawnMine, "bx", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    Node &by = argument(bx, "by", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    Node &bz = argument(by, "bz", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    auto runMine = [](const Context &context, Source &source, const auto &values,
                      std::optional<std::string_view> toolId) {
      World *target = context.world ? context.world : source.world;
      if (!target) {
        source.failure("commands.loot.failed");
        return 0;
      }
      const Vec3 dropPos{values.at("x"), values.at("y"), values.at("z")};
      const Pos blockPos{static_cast<int>(std::floor(values.at("bx"))),
                         static_cast<int>(std::floor(values.at("by"))),
                         static_cast<int>(std::floor(values.at("bz")))};
      const BlockState state = target->getBlock(blockPos);
      if (state.isAir())
        return lootDropReport(source, 0);
      ItemStack tool = toolId ? itemStack(std::string(*toolId), 1) : ItemStack{};
      BlockLootOptions opts;
      opts.tool = &tool;
      const auto drops = target->evaluateBlockLoot(blockPos, state, opts);
      int count = 0;
      for (const auto &drop : drops) {
        if (!drop.empty()) {
          target->spawnItemAt(dropPos, drop);
          ++count;
        }
      }
      return lootDropReport(source, count);
    };
    bz.executesWithStrings =
        [runMine](const Context &context, Source &source, const auto &values,
                  const auto &) {
          return runMine(context, source, values, std::nullopt);
        };
    Node &toolArg =
        argument(bz, "tool", Node::ArgumentKind::Identifier, 0);
    toolArg.executesWithStrings =
        [runMine](const Context &context, Source &source, const auto &values,
                  const auto &strings) {
          return runMine(context, source, values, strings.at("tool"));
        };
  }

  // /loot insert <x> <y> <z> loot <table>
  {
    Node &insert = literal(loot, "insert");
    Node &ix = argument(insert, "x", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    Node &iy = argument(ix, "y", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    Node &iz = argument(iy, "z", Node::ArgumentKind::Float, kMinCoord, kMaxCoord);
    Node &insertLoot = literal(iz, "loot");
    Node &tableArg =
        argument(insertLoot, "loot_table", Node::ArgumentKind::Identifier, 0);
    tableArg.executesWithStrings =
        [](const Context &context, Source &source, const auto &values,
           const auto &strings) {
          World *target = context.world ? context.world : source.world;
          if (!target) {
            source.failure("commands.loot.failed");
            return 0;
          }
          const Pos blockPos{static_cast<int>(std::floor(values.at("x"))),
                             static_cast<int>(std::floor(values.at("y"))),
                             static_cast<int>(std::floor(values.at("z")))};
          ResolvedContainerView view =
              resolveContainerView(*target, blockPos, true, true, nullptr);
          if (!view.valid()) {
            source.failure("commands.item.target.not_a_container");
            return 0;
          }
          const Vec3 origin{static_cast<double>(blockPos.x) + 0.5,
                            static_cast<double>(blockPos.y) + 0.5,
                            static_cast<double>(blockPos.z) + 0.5};
          const auto drops = evaluateCommandLootTable(
              *target, strings.at("loot_table"), origin);
          int inserted = 0;
          for (const auto &drop : drops) {
            if (distributeToContainerView(*target, view, drop))
              ++inserted;
          }
          return lootDropReport(source, inserted);
        };
  }

  // /loot give <player> loot <table>
  {
    Node &give = literal(loot, "give");
    Node &playerArg =
        argument(give, "player", Node::ArgumentKind::Identifier, 0);
    Node &giveLoot = literal(playerArg, "loot");
    Node &tableArg =
        argument(giveLoot, "loot_table", Node::ArgumentKind::Identifier, 0);
    tableArg.executesWithStrings =
        [](const Context &context, Source &source, const auto &,
           const auto &strings) {
          World *target = context.world ? context.world : source.world;
          if (!target) {
            source.failure("commands.loot.failed");
            return 0;
          }
          const std::string_view wanted =
              stripMinecraftPrefix(strings.at("player"));
          ServerPlayer *matched = nullptr;
          for (Entity *e : target->players()) {
            auto *sp = dynamic_cast<ServerPlayer *>(e);
            if (sp && iequalsAscii(sp->username, wanted)) {
              matched = sp;
              break;
            }
          }
          if (!matched) {
            source.failure("argument.entity.notfound.player");
            return 0;
          }
          const auto drops = evaluateCommandLootTable(
              *target, strings.at("loot_table"), matched->position, matched);
          int count = 0;
          for (const auto &drop : drops) {
            if (drop.empty())
              continue;
            int picked = 0;
            if (matched->onItemPickup)
              picked = matched->onItemPickup(drop);
            if (picked < drop.count) {
              ItemStack rem = drop;
              rem.count -= picked;
              target->spawnItemAt(matched->position, rem);
            }
            ++count;
          }
          return lootDropReport(source, count);
        };
  }
}

void registerEnchantCommand(Dispatcher &dispatcher) {
  // 源码对照 `net.minecraft.server.commands.EnchantCommand`：
  // `/enchant <player> <enchantment> [<level>]`。
  Node &enchant = literal(dispatcher.root(), "enchant");
  enchant.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };
  Node &playerArg =
      argument(enchant, "player", Node::ArgumentKind::Identifier, 0);
  Node &enchArg =
      argument(playerArg, "enchantment", Node::ArgumentKind::Resource, 0);
  enchArg.resourceRegistry = "minecraft:enchantment";
  for (const auto &spec : allEnchantments()) {
    enchArg.resourceValues.emplace(std::string(spec.id), spec.registryId);
  }

  auto runEnchant = [](const Context &context, Source &source,
                       const std::map<std::string, double> &values,
                       const std::map<std::string, std::string> &strings,
                       std::optional<double> explicitLevel) -> int {
    World *targetWorld = context.world ? context.world : source.world;
    if (!targetWorld) {
      source.failure("commands.enchant.failed");
      return 0;
    }
    const int regId = static_cast<int>(values.at("enchantment"));
    const auto specs = allEnchantments();
    const EnchantmentSpec *spec = nullptr;
    for (const auto &candidate : specs) {
      if (candidate.registryId == regId) {
        spec = &candidate;
        break;
      }
    }
    if (!spec) {
      source.failure("commands.enchant.failed");
      return 0;
    }
    int level = 1;
    if (explicitLevel) {
      const double raw = *explicitLevel;
      const double floored = std::floor(raw);
      if (!std::isfinite(raw) || raw != floored || raw < 0.0 ||
          raw > 2147483647.0) {
        source.failure("commands.enchant.failed");
        return 0;
      }
      level = static_cast<int>(floored);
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

    const std::string_view wanted = stripMinecraftPrefix(strings.at("player"));
    ServerPlayer *matched = nullptr;
    for (Entity *e : targetWorld->players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (sp && iequalsAscii(sp->username, wanted)) {
        matched = sp;
        break;
      }
    }
    if (!matched) {
      source.failure("argument.entity.notfound.player");
      return 0;
    }

    ItemStack held = matched->getItemBySlot(EquipmentSlot::MainHand);
    if (held.empty()) {
      source.failure("commands.enchant.failed.itemless", {matched->username});
      return 0;
    }
    if (!enchantmentCanApplyToItem(*spec, held, false) ||
        !enchantmentCompatibleWithExisting(held, spec->id)) {
      source.failure("commands.enchant.failed.incompatible", {held.id});
      return 0;
    }
    ItemComponentData data =
        held.components ? *held.components : ItemComponentData{};
    data.enchantments[std::string(spec->id)] = level;
    held = withItemComponents(std::move(held), std::move(data));
    matched->setItemSlot(EquipmentSlot::MainHand, std::move(held));

    source.success("commands.enchant.success.single",
                   {std::string(spec->id), matched->username}, true);
    return 1;
  };

  enchArg.executesWithStrings =
      [runEnchant](const Context &context, Source &source,
                   const auto &values, const auto &strings) {
        return runEnchant(context, source, values, strings, std::nullopt);
      };

  Node &levelArg =
      argument(enchArg, "level", Node::ArgumentKind::Float, 0.0, 255.0);
  levelArg.suggestions = {"1", "2", "3", "4", "5"};
  levelArg.executesWithStrings =
      [runEnchant](const Context &context, Source &source,
                   const auto &values, const auto &strings) {
        return runEnchant(context, source, values, strings, values.at("level"));
      };
}

void registerEffectCommand(Dispatcher &dispatcher) {
  // 源码对照 `net.minecraft.server.commands.EffectCommands`：
  // `/effect give <player> <effect> [<seconds>|infinite] [<amplifier>] [<hideParticles>]`
  // `/effect clear [<player>] [<effect>]`
  Node &effectRoot = literal(dispatcher.root(), "effect");
  effectRoot.requirement = [](const Source &source) {
    return source.permissionLevel >= 2;
  };

  auto resolvePlayer = [](const Context &context, Source &source,
                          std::string_view nameToken) -> ServerPlayer * {
    World *targetWorld = context.world ? context.world : source.world;
    if (!targetWorld || nameToken.empty())
      return nullptr;
    const std::string_view wanted = stripMinecraftPrefix(nameToken);
    for (Entity *e : targetWorld->players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (sp && iequalsAscii(sp->username, wanted))
        return sp;
    }
    return nullptr;
  };

  auto addEffectArg = [](Node &parent) -> Node & {
    Node &effArg =
        argument(parent, "effect", Node::ArgumentKind::Resource, 0);
    effArg.resourceRegistry = "minecraft:mob_effect";
    for (int i = 0; i < 40; ++i) {
      if (const auto id = mobEffectByRegistryId(i))
        effArg.resourceValues.emplace(std::string(mobEffectDef(*id).name), i);
    }
    return effArg;
  };

  // ---- /effect clear ----
  Node &clearNode = literal(effectRoot, "clear");
  clearNode.executes = [resolvePlayer](const Context &context, Source &source,
                                       const auto &) -> int {
    ServerPlayer *matched = resolvePlayer(context, source, source.name);
    if (!matched) {
      source.failure("argument.entity.notfound.player");
      return 0;
    }
    if (!matched->removeAllEffects()) {
      source.failure("commands.effect.clear.everything.failed");
      return 0;
    }
    source.success("commands.effect.clear.everything.success.single",
                   {matched->username}, true);
    return 1;
  };

  Node &clearPlayer =
      argument(clearNode, "player", Node::ArgumentKind::Identifier, 0);
  clearPlayer.executesWithStrings =
      [resolvePlayer](const Context &context, Source &source, const auto &,
                      const auto &strings) -> int {
    ServerPlayer *matched =
        resolvePlayer(context, source, strings.at("player"));
    if (!matched) {
      source.failure("argument.entity.notfound.player");
      return 0;
    }
    if (!matched->removeAllEffects()) {
      source.failure("commands.effect.clear.everything.failed");
      return 0;
    }
    source.success("commands.effect.clear.everything.success.single",
                   {matched->username}, true);
    return 1;
  };

  Node &clearEffect = addEffectArg(clearPlayer);
  clearEffect.executesWithStrings =
      [resolvePlayer](const Context &context, Source &source,
                      const auto &values, const auto &strings) -> int {
    ServerPlayer *matched =
        resolvePlayer(context, source, strings.at("player"));
    if (!matched) {
      source.failure("argument.entity.notfound.player");
      return 0;
    }
    const auto id =
        mobEffectByRegistryId(static_cast<int>(values.at("effect")));
    if (!id || !matched->removeEffect(*id)) {
      source.failure("commands.effect.clear.specific.failed");
      return 0;
    }
    source.success("commands.effect.clear.specific.success.single",
                   {std::string(mobEffectDef(*id).name), matched->username},
                   true);
    return 1;
  };

  // ---- /effect give ----
  Node &giveNode = literal(effectRoot, "give");
  Node &givePlayer =
      argument(giveNode, "player", Node::ArgumentKind::Identifier, 0);
  Node &giveEffect = addEffectArg(givePlayer);

  auto runGive = [resolvePlayer](const Context &context, Source &source,
                                 const std::map<std::string, double> &values,
                                 const std::map<std::string, std::string> &strings,
                                 bool infinite, std::optional<double> rawSec,
                                 std::optional<double> rawAmp,
                                 std::optional<std::string> hideOpt) -> int {
    ServerPlayer *matched =
        resolvePlayer(context, source, strings.at("player"));
    if (!matched) {
      source.failure("argument.entity.notfound.player");
      return 0;
    }
    const auto id =
        mobEffectByRegistryId(static_cast<int>(values.at("effect")));
    if (!id) {
      source.failure("commands.effect.give.failed");
      return 0;
    }
    int duration = 0;
    if (infinite) {
      duration = MobEffectInstance::kInfiniteDuration;
    } else if (rawSec) {
      const double floored = std::floor(*rawSec);
      if (!std::isfinite(*rawSec) || *rawSec != floored || *rawSec < 1.0 ||
          *rawSec > 1000000.0) {
        source.failure("commands.effect.give.failed");
        return 0;
      }
      const int sec = static_cast<int>(floored);
      duration = mobEffectDef(*id).instantaneous ? sec : sec * 20;
    } else {
      duration = mobEffectDef(*id).instantaneous ? 1 : 600;
    }

    int amplifier = 0;
    if (rawAmp) {
      const double floored = std::floor(*rawAmp);
      if (!std::isfinite(*rawAmp) || *rawAmp != floored || *rawAmp < 0.0 ||
          *rawAmp > 255.0) {
        source.failure("commands.effect.give.failed");
        return 0;
      }
      amplifier = static_cast<int>(floored);
    }

    bool visible = true;
    if (hideOpt) {
      const std::string_view token = stripMinecraftPrefix(*hideOpt);
      if (iequalsAscii(token, "true")) {
        visible = false;
      } else if (iequalsAscii(token, "false")) {
        visible = true;
      } else {
        source.failure("commands.effect.give.failed");
        return 0;
      }
    }

    MobEffectInstance inst{*id, duration, amplifier, false, visible, true};
    if (!matched->addEffect(std::move(inst))) {
      source.failure("commands.effect.give.failed");
      return 0;
    }
    source.success(
        "commands.effect.give.success.single",
        {std::string(mobEffectDef(*id).name), matched->username,
         std::to_string(duration == MobEffectInstance::kInfiniteDuration
                            ? -1
                            : duration / 20)},
        true);
    return 1;
  };

  giveEffect.executesWithStrings =
      [runGive](const Context &context, Source &source, const auto &values,
                const auto &strings) {
        return runGive(context, source, values, strings, false, std::nullopt,
                       std::nullopt, std::nullopt);
      };

  auto attachAmpAndHide = [runGive](Node &durationParent, bool isInfinite) {
    Node &ampArg =
        argument(durationParent, "amplifier", Node::ArgumentKind::Float, 0.0, 255.0);
    ampArg.suggestions = {"0", "1", "2"};
    ampArg.executesWithStrings =
        [runGive, isInfinite](const Context &context, Source &source,
                              const auto &values, const auto &strings) {
          const auto sec = isInfinite ? std::nullopt
                                      : std::optional<double>(values.at("seconds"));
          return runGive(context, source, values, strings, isInfinite, sec,
                         values.at("amplifier"), std::nullopt);
        };

    Node &hideArg =
        argument(ampArg, "hideParticles", Node::ArgumentKind::Identifier, 0);
    hideArg.suggestions = {"true", "false"};
    hideArg.executesWithStrings =
        [runGive, isInfinite](const Context &context, Source &source,
                              const auto &values, const auto &strings) {
          const auto sec = isInfinite ? std::nullopt
                                      : std::optional<double>(values.at("seconds"));
          return runGive(context, source, values, strings, isInfinite, sec,
                         values.at("amplifier"), strings.at("hideParticles"));
        };
  };

  Node &secondsArg =
      argument(giveEffect, "seconds", Node::ArgumentKind::Float, 1.0, 1000000.0);
  secondsArg.suggestions = {"30", "60", "120"};
  secondsArg.executesWithStrings =
      [runGive](const Context &context, Source &source, const auto &values,
                const auto &strings) {
        return runGive(context, source, values, strings, false,
                       values.at("seconds"), std::nullopt, std::nullopt);
      };
  attachAmpAndHide(secondsArg, false);

  Node &infiniteArg = literal(giveEffect, "infinite");
  infiniteArg.executesWithStrings =
      [runGive](const Context &context, Source &source, const auto &values,
                const auto &strings) {
        return runGive(context, source, values, strings, true, std::nullopt,
                       std::nullopt, std::nullopt);
      };
  attachAmpAndHide(infiniteArg, true);
}
} // namespace redstone::command
