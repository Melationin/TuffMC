// /tick and its command skeleton. The dispatcher, the tick rate manager and the
// clientbound command tree are checked against the vanilla TickCommand /
// ServerTickRateManager behaviour this simulator mirrors.
#include "tuff/commands/command.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/chunk/storage.hpp"
#include <cassert>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace tuff;
using namespace tuff::command;

namespace {
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}
bool has(const Source &source, const std::string &key) {
  for (const auto &message : source.messages)
    if (message.key == key)
      return true;
  return false;
}
const Message &find(const Source &source, const std::string &key) {
  for (const auto &message : source.messages)
    if (message.key == key)
      return message;
  throw std::runtime_error("missing message " + key);
}
Source admin() {
  Source source;
  source.permissionLevel = 4;
  source.name = "tester";
  return source;
}
struct Fixture {
  Dispatcher dispatcher;
  TickRateManager ticks;
  Context context;
  Fixture() {
    registerTickCommand(dispatcher);
    context.ticks = &ticks;
  }
  int run(Source &source, const std::string &line) {
    source.messages.clear();
    return dispatcher.run(line, source, context);
  }
};

void tickRateManager() {
  TickRateManager ticks;
  require(ticks.tickrate() == 20.0f, "default tick rate is 20");
  require(ticks.nanosecondsPerTick() == 50000000,
          "20 tps is 50 ms per tick");
  ticks.setTickRate(0.5f);
  require(ticks.tickrate() == 1.0f, "TickRateManager clamps to 1 tps");
  require(ticks.nanosecondsPerTick() == 1000000000,
          "1 tps is one second per tick");
  ticks.setTickRate(40.0f);
  require(ticks.nanosecondsPerTick() == 25000000, "40 tps is 25 ms per tick");
  require(std::abs(ticks.millisecondsPerTick() - 25.0f) < 1e-4f,
          "millisecondsPerTick matches nanosecondsPerTick");

  // Freeze: no tick runs until /tick step hands out a budget.
  ticks.setFrozen(true);
  ticks.tick();
  require(!ticks.runsNormally(), "a frozen server does not run game elements");
  require(ticks.stepGameIfPaused(2), "step is accepted while frozen");
  require(ticks.isSteppingForward(), "stepping state is visible");
  ticks.tick();
  require(ticks.runsNormally(), "the first stepped tick runs");
  require(ticks.frozenTicksToRun() == 1, "step budget counts down");
  ticks.tick();
  require(ticks.runsNormally(), "the second stepped tick runs");
  ticks.tick();
  require(!ticks.runsNormally(), "stepping ends after the budget");
  require(ticks.stepGameIfPaused(1), "step works while frozen");
  require(ticks.stopStepping(), "stop clears a pending step");
  require(!ticks.stopStepping(), "stopping twice reports failure");
  ticks.setFrozen(false);
  ticks.tick();
  require(ticks.runsNormally(), "unfreezing resumes normal ticks");
  require(!ticks.stepGameIfPaused(1), "step is rejected while running");
}

void tickRateCommands() {
  Fixture fixture;
  Source source = admin();

  require(fixture.run(source, "tick") == -1, "bare /tick is incomplete");
  require(fixture.run(source, "tick query") >= 0, "/tick query runs");
  require(has(source, "commands.tick.status.running"),
          "query reports the running state");
  require(has(source, "commands.tick.query.rate.running"),
          "query reports the rate line");
  const Message &percentiles =
      find(source, "commands.tick.query.percentiles");
  require(percentiles.args.size() == 4 && percentiles.args[3] == "100",
          "percentiles report the 100-sample window");
  require(!percentiles.broadcast, "query output is not broadcast");

  require(fixture.run(source, "tick rate 20.5") == 20,
          "rate returns the integer tick rate");
  require(std::abs(fixture.ticks.tickrate() - 20.5f) < 1e-4f,
          "rate sets the tick rate");
  const Message &rate = find(source, "commands.tick.rate.success");
  require(rate.args.size() == 1 && rate.args[0] == "20.5",
          "rate message carries one decimal");
  require(rate.broadcast, "rate success is broadcast like vanilla");
  require(fixture.run(source, "tick rate 0") == -1,
          "rate below 1 is rejected");
  require(fixture.run(source, "tick rate 10001") == -1,
          "rate above 10000 is rejected");
  require(fixture.run(source, "tick rate abc") == -1,
          "rate rejects non-numbers");

  // step needs a frozen server.
  require(fixture.run(source, "tick step") == 1, "step always returns 1");
  require(find(source, "commands.tick.step.fail").failure,
          "step fails while the server runs");
  require(fixture.run(source, "tick freeze") == 1, "freeze returns 1");
  require(fixture.ticks.isFrozen(), "freeze freezes the manager");
  require(has(source, "commands.tick.status.frozen"),
          "freeze reports the frozen state");

  require(fixture.run(source, "tick step 5s") == 1, "step accepts a time");
  require(fixture.ticks.frozenTicksToRun() == 100,
          "5s is 100 ticks");
  require(find(source, "commands.tick.step.success").args[0] == "100",
          "step message reports the tick count");
  require(fixture.run(source, "tick step 1.5t") == 1,
          "a fractional tick count rounds");
  require(fixture.ticks.frozenTicksToRun() == 2, "1.5t rounds to 2 ticks");
  require(fixture.run(source, "tick step 0") == -1,
          "step rejects zero ticks");
  require(fixture.run(source, "tick step 0d") == -1,
          "step rejects a zero day");
  require(fixture.run(source, "tick step stop") == 1, "step stop works");
  require(fixture.ticks.frozenTicksToRun() == 0, "step stop clears the budget");
  require(fixture.run(source, "tick step stop") == 0,
          "step stop reports failure when nothing is pending");
  require(find(source, "commands.tick.step.stop.fail").failure,
          "the failure is a failure message");

  require(fixture.run(source, "tick unfreeze") == 0, "unfreeze returns 0");
  require(!fixture.ticks.isFrozen(), "unfreeze resumes");
  require(has(source, "commands.tick.status.running"),
          "unfreeze reports running");

  // sprint runs ticks as fast as possible for a budget.
  require(fixture.run(source, "tick sprint 60s") == 1, "sprint starts");
  require(fixture.ticks.isSprinting(), "sprint is visible");
  require(fixture.ticks.scheduledSprintTicks() == 1200, "60s is 1200 ticks");
  require(has(source, "commands.tick.status.sprinting"),
          "sprint reports the sprinting state");
  fixture.ticks.tick();
  require(fixture.ticks.checkShouldSprintThisTick(), "sprint ticks run");
  require(fixture.ticks.remainingSprintTicks() == 1199,
          "the sprint budget counts down");
  require(fixture.run(source, "tick query") >= 0, "query during a sprint");
  require(has(source, "commands.tick.query.rate.sprinting"),
          "query reports the sprinting rate line");
  require(fixture.run(source, "tick sprint stop") == 1, "sprint stop works");
  require(!fixture.ticks.isSprinting(), "sprint stop ends the sprint");
  const auto report = fixture.ticks.takeSprintReport();
  require(report.has_value(), "finishing a sprint produces a report");
  require(report->ticksPerSecond >= 0, "the report carries a tick rate");
  require(fixture.run(source, "tick sprint stop") == 0,
          "stopping a finished sprint fails");
  require(!fixture.ticks.takeSprintReport().has_value(),
          "the report is only handed out once");

  // Freezing cancels a sprint and a pending step, like TickCommand.setFreeze.
  fixture.ticks.setFrozen(false);
  require(fixture.run(source, "tick sprint 1s") == 1, "sprint restarts");
  require(fixture.run(source, "tick freeze") == 1, "freeze cancels a sprint");
  require(!fixture.ticks.isSprinting(), "freeze stopped the sprint");

  // S4D-P1-12: Starting a sprint from an already-frozen tick loop matches
  // Java 26.1 ServerTickRateManager + MinecraftServer: one normal-rate game
  // tick runs before checkShouldSprintThisTick() starts counting down the
  // requested sprint ticks, then restores the prior frozen state.
  (void)fixture.ticks.takeSprintReport();
  fixture.ticks.tick();
  require(!fixture.ticks.runsNormally(), "frozen tick sets runGameElements=false");
  require(fixture.run(source, "tick sprint 1s") == 1,
          "sprint from frozen succeeds");
  require(fixture.ticks.isSprinting(), "sprint is active");
  require(!fixture.ticks.checkShouldSprintThisTick(),
          "first resumed tick runs at normal rate before sprint countdown");
  fixture.ticks.tick();
  require(fixture.ticks.runsNormally(),
          "first resumed tick updates runGameElements=true");
  fixture.ticks.endTickWork();
  int sprintTicksExecuted = 0;
  for (int i = 0; i < 25; ++i) {
    if (!fixture.ticks.isSprinting() ||
        !fixture.ticks.checkShouldSprintThisTick())
      break;
    fixture.ticks.tick();
    require(fixture.ticks.runsNormally(),
            "sprint tick runs game elements normally");
    fixture.ticks.endTickWork();
    ++sprintTicksExecuted;
  }
  require(sprintTicksExecuted == 20,
          "sprint from frozen runs exact scheduled sprint tick count");
  require(!fixture.ticks.isSprinting(), "sprint finishes after 20 sprint ticks");
  require(fixture.ticks.isFrozen(), "sprint restores prior frozen state");
  require(fixture.ticks.takeSprintReport().has_value(),
          "completed sprint from frozen emits report");
}

void suggestions() {
  Fixture fixture;
  Source source = admin();
  const auto texts = [&](std::string_view line) {
    Source local = source;
    return fixture.dispatcher.suggestions(line, local);
  };

  // Top level: only /tick, and only for a source that may use it.
  auto empty = texts("");
  require(empty.start == 0 && empty.length == 0,
          "an empty line replaces nothing");
  require(empty.texts.size() == 1 && empty.texts[0] == "tick",
          "the only command is tick");
  auto partial = texts("ti");
  require(partial.start == 0 && partial.length == 2,
          "the range covers the typed word");
  require(partial.texts.size() == 1 && partial.texts[0] == "tick",
          "a prefix narrows to tick");
  Source low;
  low.permissionLevel = 0;
  require(fixture.dispatcher.suggestions("", low).texts.empty(),
          "an unprivileged source gets no suggestions");

  // Subcommands of /tick, including the ones a partial word filters out.
  auto subs = texts("tick ");
  require(subs.start == 5 && subs.length == 0,
          "the range starts after the space");
  require(subs.texts.size() == 6, "tick has six subcommands");
  require(std::find(subs.texts.begin(), subs.texts.end(), "query") !=
              subs.texts.end(),
          "query is suggested");
  auto narrowed = texts("tick f");
  require(narrowed.start == 5 && narrowed.length == 1,
          "the range covers the partial subcommand");
  require(narrowed.texts.size() == 1 && narrowed.texts[0] == "freeze",
          "a prefix narrows the subcommands");

  // Argument nodes offer the vanilla example values.
  auto rate = texts("tick rate ");
  require(rate.texts.size() == 1 && rate.texts[0] == "20",
          "/tick rate suggests 20");
  auto stepTime = texts("tick step ");
  // Literals are listed before the argument example values.
  require(stepTime.texts.size() == 3 && stepTime.texts[0] == "stop" &&
              stepTime.texts[1] == "1t" && stepTime.texts[2] == "1s",
          "/tick step suggests stop plus the 1t/1s examples");
  auto sprintTime = texts("tick sprint ");
  require(sprintTime.texts.size() == 4 && sprintTime.texts[0] == "stop" &&
              sprintTime.texts[1] == "60s" && sprintTime.texts[2] == "1d" &&
              sprintTime.texts[3] == "3d",
          "/tick sprint suggests stop plus 60s, 1d and 3d");
  // "stop" is a literal sibling, so it is offered next to the time examples.
  require(std::find(stepTime.texts.begin(), stepTime.texts.end(), "stop") !=
              stepTime.texts.end(),
          "a literal sibling is suggested beside the argument examples");
  require(texts("tick step st").texts.size() == 1 &&
              texts("tick step st").texts[0] == "stop",
          "a prefix narrows to stop");
  // A partially typed example still matches itself, like brigadier's prefix
  // filter over the argument's own suggestions.
  auto typed = texts("tick rate 2");
  require(typed.texts.size() == 1 && typed.texts[0] == "20",
          "a typed prefix narrows the argument example");
  // A complete literal command has nothing after it.
  require(texts("tick freeze ").texts.empty(),
          "nothing follows a leaf command");

  // Unknown prefixes and unparsable text produce no candidates.
  require(texts("bogus ").texts.empty(), "unknown commands suggest nothing");
  require(texts("tick bogus ").texts.empty(),
          "an unknown subcommand stops the walk");
}

struct TimeFixture {
  Dispatcher dispatcher;
  World world;
  WorldClocks clocks;
  Context context;
  std::vector<BuiltinWorldClock> changed;
  TimeFixture() {
    registerTimeCommand(dispatcher);
    world.setGameTime(1234);
    context.world = &world;
    context.worldClocks = &clocks;
    context.worldClockChanged = [this](BuiltinWorldClock clock) {
      changed.push_back(clock);
    };
  }
  int run(Source &source, const std::string &line) {
    source.messages.clear();
    changed.clear();
    return dispatcher.run(line, source, context);
  }
};

void timeCommands() {
  TimeFixture fixture;
  Source player;
  player.permissionLevel = 1;
  require(fixture.run(player, "time query gametime") == -1,
          "/time requires gamemaster permission");
  require(fixture.changed.empty(), "denied command changes no clock");

  Source source = admin();
  require(fixture.run(source, "time query gametime") == 1234,
          "timestamp return is gameTime modulo int max");
  require(find(source, "commands.time.query.gametime").args ==
              std::vector<std::string>{"1234"},
          "gameTime uses its own query message");
  require(fixture.changed.empty(), "query does not broadcast a clock update");

  WorldClockState overworld;
  overworld.totalTicks = 100;
  overworld.partialTick = 0.75f;
  overworld.rate = 2.0f;
  fixture.clocks.setClock(BuiltinWorldClock::Overworld, overworld);
  require(fixture.run(source, "time query time") >= 0,
          "default time query succeeds");
  require(find(source, "commands.time.query.absolute").args ==
              std::vector<std::string>{"minecraft:overworld", "100"},
          "default query resolves the overworld clock");
  require(fixture.changed.empty(), "clock query has no side effect");

  require(fixture.run(source, "time set 0.5t") == 1,
          "0.5t uses Java Math.round rounding");
  require(fixture.clocks.state(BuiltinWorldClock::Overworld).totalTicks == 1 &&
              fixture.clocks.state(BuiltinWorldClock::Overworld).partialTick ==
                  0.0f,
          "set replaces total and clears partial");
  require(fixture.changed ==
              std::vector<BuiltinWorldClock>{BuiltinWorldClock::Overworld},
          "set broadcasts exactly the changed clock");
  require(find(source, "commands.time.set.absolute").args ==
              std::vector<std::string>{"minecraft:overworld", "1"},
          "set reports the new total");

  overworld = fixture.clocks.state(BuiltinWorldClock::Overworld);
  overworld.partialTick = 0.25f;
  fixture.clocks.setClock(BuiltinWorldClock::Overworld, overworld);
  require(fixture.run(source, "time add -0.5t") >= 0,
          "negative half tick rounds to zero");
  require(fixture.clocks.state(BuiltinWorldClock::Overworld).totalTicks == 1 &&
              fixture.clocks.state(BuiltinWorldClock::Overworld).partialTick ==
                  0.25f,
          "add preserves partial and applies Java negative-half rounding");
  require(fixture.run(source, "time add -100000t") >= 0,
          "large negative add is accepted by the parser");
  require(fixture.clocks.state(BuiltinWorldClock::Overworld).totalTicks == 0 &&
              fixture.clocks.state(BuiltinWorldClock::Overworld).partialTick ==
                  0.25f,
          "add clamps total to zero and keeps partial");

  require(fixture.run(source, "time rate 0.00001") == 1,
          "minimum rate is accepted");
  require(find(source, "commands.time.rate").args[1] == "1.0E-5",
          "rate message uses Java float text");
  require(fixture.clocks.state(BuiltinWorldClock::Overworld).rate == 0.00001f,
          "minimum rate is stored as f32");
  require(fixture.run(source, "time rate 0.000009") == -1,
          "rate below the minimum is rejected");
  require(fixture.run(source, "time rate 1000") == 1,
          "maximum rate is accepted");
  require(find(source, "commands.time.rate").args[1] == "1000.0",
          "integral rate retains Java .0 suffix");
  require(fixture.run(source, "time rate 1000.1") == -1,
          "rate above the maximum is rejected");
  require(fixture.run(source, "time pause") == 1 &&
              fixture.clocks.state(BuiltinWorldClock::Overworld).paused,
          "pause affects the default clock");
  require(fixture.run(source, "time resume") == 1 &&
              !fixture.clocks.state(BuiltinWorldClock::Overworld).paused,
          "resume clears pause");

  require(fixture.run(source, "time of minecraft:the_end set 2d") == 48000,
          "namespace-qualified explicit clock set");
  require(fixture.run(source, "time of the_end add -1s") >= 0,
          "resource shorthand resolves the_end");
  require(fixture.clocks.state(BuiltinWorldClock::TheEnd).totalTicks == 47980,
          "explicit add updates only the_end");
  require(fixture.run(source, "time of minecraft:the_end query time") >= 0 &&
              find(source, "commands.time.query.absolute").args ==
                  std::vector<std::string>{"minecraft:the_end", "47980"},
          "explicit clock query reports the_end");
  require(fixture.run(source, "time of minecraft:overworld query time") >= 0 &&
              find(source, "commands.time.query.absolute").args ==
                  std::vector<std::string>{"minecraft:overworld", "0"},
          "explicit overworld query remains separate");

  require(fixture.run(source, "time set -1") == 0 &&
              has(source, "commands.time.no_time_marker_found"),
          "a negative duration can only fall through to the marker identifier");
  require(fixture.run(source, "time add 1m") == -1,
          "unknown duration unit is rejected");
  require(fixture.run(source, "time of minecraft:bad set 1") == -1,
          "unknown world clock is rejected");
}

void timeMarkersAndTimelines() {
  TimeFixture fixture;
  Source source = admin();
  WorldClockState overworld;
  overworld.totalTicks = 12000;
  overworld.partialTick = 0.75f;
  overworld.rate = 1.0f;
  fixture.clocks.setClock(BuiltinWorldClock::Overworld, overworld);

  require(fixture.dispatcher.suggestions("time set ", source).texts ==
              (std::vector<std::string>{
                  "0d", "0s", "0t", "0", "minecraft:day", "minecraft:noon",
                  "minecraft:night", "minecraft:midnight"}),
          "marker suggestions expose only the four visible built-ins");
  const auto endSuggestions = fixture.dispatcher.suggestions(
      "time of minecraft:the_end set ", source).texts;
  require(std::find(endSuggestions.begin(), endSuggestions.end(),
                    "minecraft:noon") == endSuggestions.end(),
          "the End exposes no Overworld marker suggestions");

  require(fixture.run(source, "time query minecraft:day") == 12000,
          "timeline query returns current ticks");
  require(find(source, "commands.time.query.timeline").args ==
              std::vector<std::string>{"minecraft:day", "12000"},
          "timeline query message args");
  require(fixture.run(source, "time query day repetition") == 0,
          "day timeline repetition count");
  require(find(source, "commands.time.query.timeline.repetitions").args ==
              std::vector<std::string>{"minecraft:day", "0"},
          "timeline repetition message args");

  require(fixture.run(source, "time set noon") == 30000,
          "visible marker moves to its next occurrence");
  require(fixture.clocks.state(BuiltinWorldClock::Overworld).partialTick == 0.0f,
          "marker move clears partial");
  require(fixture.run(source, "time set noon") == 54000,
          "same marker at its position advances one full period");
  require(fixture.run(source, "time set wake_up_from_sleep") == 72000,
          "hidden marker remains directly usable");
  require(fixture.run(source, "time set roll_village_siege") == 90000,
          "hidden village marker remains directly usable");
  require(fixture.run(source, "time set nope") == 0 &&
              has(source, "commands.time.no_time_marker_found"),
          "unknown marker returns the official no-marker failure");

  overworld = fixture.clocks.state(BuiltinWorldClock::Overworld);
  overworld.totalTicks = 192001;
  overworld.partialTick = 0.5f;
  fixture.clocks.setClock(BuiltinWorldClock::Overworld, overworld);
  require(fixture.run(source, "time query moon") == 1,
          "moon timeline current ticks use its 192000 period");
  require(fixture.run(source, "time query moon repetition") == 1,
          "moon timeline repetition count");
  require(fixture.run(source, "time query early_game") == 192001,
          "periodless timeline reports total ticks");
  require(fixture.run(source, "time query early_game repetition") == 0,
          "periodless timeline has zero repetitions");
  require(fixture.run(source, "time of minecraft:overworld query moon") == 1,
          "explicit overworld can query matching timeline");
  require(fixture.run(source, "time query day repetition") == 8,
          "day timeline counts completed periods");

  require(fixture.run(source, "time of minecraft:the_end query day") == 0 &&
              has(source, "commands.time.wrong_timeline_for_clock"),
          "End rejects an Overworld timeline");
  require(find(source, "commands.time.wrong_timeline_for_clock").args ==
              std::vector<std::string>{"minecraft:day", "minecraft:the_end"},
          "wrong timeline error names both values");
  require(fixture.run(source, "time of minecraft:the_end set noon") == 0 &&
              has(source, "commands.time.no_time_marker_found"),
          "End has no Overworld time markers");
  require(find(source, "commands.time.no_time_marker_found").args ==
              (std::vector<std::string>{
                  "ResourceKey[minecraft:clock_time_marker / minecraft:noon]",
                  "minecraft:the_end"}),
          "no-marker error preserves the vanilla ResourceKey text");

  const auto defaultTimelines =
      fixture.dispatcher.suggestions("time query ", source).texts;
  for (const char *timeline :
       {"minecraft:day", "minecraft:early_game", "minecraft:moon",
        "minecraft:villager_schedule"})
    require(std::find(defaultTimelines.begin(), defaultTimelines.end(),
                      timeline) != defaultTimelines.end(),
            "default Overworld timeline suggestions");
  const auto endTimelines =
      fixture.dispatcher.suggestions("time of minecraft:the_end query ", source)
          .texts;
  require(std::find(endTimelines.begin(), endTimelines.end(), "minecraft:day") ==
              endTimelines.end(),
          "End exposes no Overworld timeline suggestions");

  overworld = fixture.clocks.state(BuiltinWorldClock::Overworld);
  overworld.totalTicks = std::numeric_limits<std::int64_t>::max();
  overworld.partialTick = 0.5f;
  fixture.clocks.setClock(BuiltinWorldClock::Overworld, overworld);
  require(fixture.run(source, "time set noon") == -2147461457,
          "marker jump follows Java long wrap at INT64_MAX");
  require(fixture.clocks.state(BuiltinWorldClock::Overworld).totalTicks ==
              -9223372036854753616LL,
          "wrapped marker target matches Java long bits");
  require(fixture.clocks.state(BuiltinWorldClock::Overworld).partialTick ==
              0.0f,
          "wrapped marker jump still clears partial");

  overworld = fixture.clocks.state(BuiltinWorldClock::Overworld);
  overworld.totalTicks = 24000LL * 2147483648LL;
  fixture.clocks.setClock(BuiltinWorldClock::Overworld, overworld);
  require(fixture.run(source, "time query day repetition") == -1,
          "timeline repetition follows Java long-to-int narrowing");
  require(find(source, "commands.time.query.timeline.repetitions").args[1] ==
              "-2147483648",
          "narrowed repetition keeps the signed int value");
}

void numericGrammar() {
  TimeFixture time;
  Source adminSource = admin();
  require(time.run(adminSource, "time rate 1e0") == -1,
          "scientific notation is not Brigadier readFloat grammar");
  require(time.run(adminSource, "time rate 0x1p0") == -1,
          "hexadecimal float is not Brigadier readFloat grammar");
  require(time.run(adminSource, "time rate +1") == -1,
          "plus sign is not Brigadier readFloat grammar");
  require(time.run(adminSource, "time rate 1") >= 0,
          "plain decimal is accepted");
  require(time.run(adminSource, "time set .5s") >= 0,
          "leading decimal point is accepted");
  require(time.run(adminSource, "time set 1.d") >= 0,
          "trailing decimal point is accepted");

  Fixture fixture;
  require(time.run(adminSource, "time add 1e2t") == -1,
          "time argument rejects exponent notation");
  require(time.run(adminSource, "time add 0x1p2t") == -1,
          "time argument rejects hexadecimal floats");
  require(time.run(adminSource, "time add +1t") == -1,
          "time argument rejects plus signs");
  require(time.run(adminSource, "time add 1-2t") == -1,
          "time argument rejects embedded signs");
  require(time.run(adminSource, "time add .5t") >= 0,
          "time argument accepts leading decimal point");
  require(time.run(adminSource, "time add 1.t") >= 0,
          "time argument accepts trailing decimal point");
  require(fixture.run(adminSource, "tick step 1e2t") == -1,
          "/tick step shares the tightened numeric grammar");
}

void permissionAndSyntax() {
  Fixture fixture;
  Source player;
  player.permissionLevel = 2; // gamemasters, not admins
  require(fixture.run(player, "tick freeze") == -1,
          "/tick requires the admin permission level");
  player.permissionLevel = 3;
  require(fixture.run(player, "tick query") >= 0,
          "level 3 is enough for /tick");
  require(fixture.run(player, "bogus") == -1, "unknown command");
  require(fixture.run(player, "tick nonsense") == -1,
          "unknown subcommand");
  require(fixture.run(player, "") == -1, "an empty line is unknown");
  Source low;
  low.permissionLevel = 0;
  require(fixture.run(low, "tick query") == -1,
          "level 0 cannot run /tick");
}

#if TUFF_HAVE_PROTOCOL
void commandTreeEncoding() {
  Dispatcher dispatcher;
  registerTickCommand(dispatcher);
  const auto body = net::encodeCommandTree(dispatcher.root());
  net::Reader reader(body);
  const int count = reader.varInt();
  // root, tick, six subcommands, rate/time/step-time/sprint-time/step-stop and
  // sprint-stop depend on the tree, so only the important shape is pinned.
  require(count == 13, "the exported tree has the expected node count");
  struct Entry {
    std::uint8_t flags = 0;
    std::vector<int> children;
    std::string name;
    int parser = -1;
    std::string parserData;
    std::string suggestionId;
  };
  std::vector<Entry> entries;
  for (int i = 0; i < count; ++i) {
    Entry entry;
    entry.flags = reader.u8();
    const int childCount = reader.varInt();
    for (int c = 0; c < childCount; ++c)
      entry.children.push_back(reader.varInt());
    if ((entry.flags & 3) == 1) {
      entry.name = reader.string();
    } else if ((entry.flags & 3) == 2) {
      entry.name = reader.string();
      entry.parser = reader.varInt();
      const std::size_t before = reader.pos;
      if (entry.parser == 1) {
        (void)reader.u8();
        (void)reader.f32();
        (void)reader.f32();
      } else {
        (void)reader.i32();
      }
      entry.parserData.assign(body.begin() + before, body.begin() + reader.pos);
      if ((entry.flags & 16) != 0)
        entry.suggestionId = reader.string();
    }
    entries.push_back(std::move(entry));
  }
  require(reader.varInt() == 0, "the root is node 0");
  require(reader.empty(), "the command packet body is fully consumed");

  require(entries[0].flags == 0, "the root has no type or executable flag");
  require(entries[0].children.size() == 1 && entries[0].children[0] == 1,
          "the root only exposes /tick");
  require(entries[1].name == "tick", "the command is named tick");
  require((entries[1].flags & 0x20) != 0,
          "an admin-only node is marked restricted");
  require((entries[1].flags & 4) == 0, "bare /tick is not executable");
  require(entries[1].children.size() == 6,
          "tick has query/rate/step/sprint/unfreeze/freeze");
  bool sawFloat = false, sawTime = false;
  for (const auto &entry : entries) {
    if (entry.parser == 1) {
      sawFloat = true;
      require(entry.name == "rate", "the float argument is rate");
      require(entry.suggestionId == "minecraft:ask_server",
              "rate argument advertises minecraft:ask_server");
    } else if (entry.parser == 43) {
      sawTime = true;
      require(entry.name == "time", "the time argument is time");
      require(entry.suggestionId == "minecraft:ask_server",
              "time argument advertises minecraft:ask_server");
    }
  }
  require(sawFloat, "brigadier:float is exported for rate");
  require(sawTime, "minecraft:time is exported for step/sprint");
}
#endif

#if TUFF_HAVE_PROTOCOL
void timeCommandTreeEncoding() {
  Dispatcher dispatcher;
  registerTickCommand(dispatcher);
  registerTimeCommand(dispatcher);
  const auto body = net::encodeCommandTree(dispatcher.root());
  net::Reader reader(body);
  const int count = reader.varInt();
  struct Entry {
    std::uint8_t flags = 0;
    std::vector<int> children;
    std::string name;
    int parser = -1;
    std::string registry;
    std::string suggestionId;
  };
  std::vector<Entry> entries;
  for (int i = 0; i < count; ++i) {
    Entry entry;
    entry.flags = reader.u8();
    const int childCount = reader.varInt();
    for (int c = 0; c < childCount; ++c)
      entry.children.push_back(reader.varInt());
    if ((entry.flags & 3) == 1) {
      entry.name = reader.string();
    } else if ((entry.flags & 3) == 2) {
      entry.name = reader.string();
      entry.parser = reader.varInt();
      if (entry.parser == 1) {
        (void)reader.u8();
        (void)reader.f32();
        (void)reader.f32();
      } else if (entry.parser == 43) {
        (void)reader.i32();
      } else if (entry.parser == 46) {
        entry.registry = reader.string();
      } else if (entry.parser == 36) {
        // IdentifierArgument's singleton serializer has no payload.
      } else {
        throw std::runtime_error("unexpected command parser id");
      }
      if ((entry.flags & 16) != 0)
        entry.suggestionId = reader.string();
    }
    entries.push_back(std::move(entry));
  }
  require(reader.varInt() == 0 && reader.empty(),
          "time command tree is fully encoded");
  require(entries[0].children.size() == 2,
          "root exposes tick and time");
  int timeIndex = -1;
  for (int child : entries[0].children)
    if (entries[child].name == "time")
      timeIndex = child;
  require(timeIndex >= 0, "time command node exists");
  require((entries[timeIndex].flags & 0x20) != 0,
          "time is restricted to gamemasters");
  bool clockResource = false, timelineResource = false, markerIdentifier = false;
  for (const auto &entry : entries) {
    if (entry.parser == 46 && entry.name == "clock") {
      require(entry.registry == "minecraft:world_clock",
              "clock resource names the world_clock registry");
      clockResource = true;
    } else if (entry.parser == 46 && entry.name == "timeline") {
      require(entry.registry == "minecraft:timeline",
              "timeline resource names the timeline registry");
      timelineResource = true;
    } else if (entry.parser == 36 && entry.name == "timemarker") {
      markerIdentifier = true;
    }
  }
  require(clockResource, "minecraft:resource=46 is exported for clocks");
  require(timelineResource, "minecraft:resource=46 is exported for timelines");
  require(markerIdentifier, "minecraft:resource_location=36 is used for markers");
}
#endif

void messagesCarryTranslateKeys() {
  Fixture fixture;
  Source source = admin();
  fixture.run(source, "tick freeze");
  require(source.messages.size() == 1, "freeze produces one line");
  require(source.messages[0].key == "commands.tick.status.frozen",
          "the line is a translation key the client resolves");
  require(source.messages[0].args.empty(), "the line has no arguments");
  require(!source.messages[0].failure, "it is a success message");
}

void difficultyGameRuleGameModeSummonCommands() {
  Dispatcher dispatcher;
  registerDifficultyCommand(dispatcher);
  registerGameRuleCommand(dispatcher);
  registerGameModeCommand(dispatcher);
  registerSummonCommand(dispatcher);

  World world(-64, 320);
  world.loadChunk(0, 0);
  WorldGameRules rules;
  Context ctx;
  ctx.world = &world;
  ctx.gameRules = &rules;

  Source adminSrc;
  adminSrc.permissionLevel = 2;
  adminSrc.name = "Admin";
  adminSrc.world = &world;
  adminSrc.position = {4.5, 64.0, 4.5};
  int observedMode = -1;
  adminSrc.setGameMode = [&](int mode) { observedMode = mode; };

  require(dispatcher.run("difficulty hard", adminSrc, ctx) ==
              static_cast<int>(Difficulty::Hard),
          "difficulty hard executes");
  require(world.difficulty == Difficulty::Hard, "world difficulty updated");
  require(dispatcher.run("difficulty", adminSrc, ctx) ==
              static_cast<int>(Difficulty::Hard),
          "difficulty query returns hard");

  require(dispatcher.run("gamerule spawn_mobs false", adminSrc, ctx) == 0,
          "gamerule spawn_mobs false executes");
  require(!rules.spawnMobs && !world.rules.spawnMobs, "spawn_mobs disabled");
  require(dispatcher.run("gamerule spawn_mobs", adminSrc, ctx) == 0,
          "gamerule spawn_mobs query returns 0");
  require(dispatcher.run("gamerule spawn_mobs true", adminSrc, ctx) == 1,
          "gamerule spawn_mobs true executes");
  require(rules.spawnMobs && world.rules.spawnMobs, "spawn_mobs enabled");
  require(dispatcher.run("gamerule players_nether_portal_default_delay", adminSrc,
                         ctx) == 80,
          "default portal delay queries 80");
  require(dispatcher.run("gamerule players_nether_portal_default_delay 15",
                         adminSrc, ctx) == 15,
          "gamerule sets players_nether_portal_default_delay");
  require(rules.playersNetherPortalDefaultDelay == 15 &&
              world.rules.playersNetherPortalDefaultDelay == 15,
          "players_nether_portal_default_delay propagated");
  require(dispatcher.run("gamerule players_nether_portal_creative_delay",
                         adminSrc, ctx) == 0,
          "default creative portal delay queries 0");
  require(dispatcher.run("gamerule players_nether_portal_creative_delay 4",
                         adminSrc, ctx) == 4,
          "gamerule sets players_nether_portal_creative_delay");
  require(rules.playersNetherPortalCreativeDelay == 4 &&
              world.rules.playersNetherPortalCreativeDelay == 4,
          "players_nether_portal_creative_delay propagated");
  require(dispatcher.run("gamerule keep_inventory", adminSrc, ctx) == 0,
          "keep_inventory defaults to false");
  require(dispatcher.run("gamerule keep_inventory true", adminSrc, ctx) == 1,
          "gamerule keep_inventory true executes");
  require(rules.keepInventory && world.rules.keepInventory,
          "keep_inventory true propagated");
  require(dispatcher.run("gamerule keep_inventory false", adminSrc, ctx) == 0,
          "gamerule keep_inventory false executes");
  require(!rules.keepInventory && !world.rules.keepInventory,
          "keep_inventory false propagated");

  require(dispatcher.run("gamemode spectator", adminSrc, ctx) == 1,
          "gamemode spectator executes");
  require(observedMode == 3, "gamemode spectator sets mode 3");
  require(dispatcher.run("gamemode adventure", adminSrc, ctx) == 1,
          "gamemode adventure executes");
  require(observedMode == 2, "gamemode adventure sets mode 2");
  require(dispatcher.run("gamemode survival", adminSrc, ctx) == 1,
          "gamemode survival executes");
  require(observedMode == 0, "gamemode survival sets mode 0");
  std::string targetedPlayer;
  int targetedMode = -1;
  ctx.setPlayerGameMode = [&](std::string_view target, int mode) -> int {
    if (target == "Steve" || target == "@a") {
      targetedPlayer = std::string(target);
      targetedMode = mode;
      return 1;
    }
    return 0;
  };
  require(dispatcher.run("gamemode creative @s", adminSrc, ctx) == 1 &&
              observedMode == 1,
          "gamemode creative @s updates self");
  require(dispatcher.run("gamemode survival Steve", adminSrc, ctx) == 1 &&
              targetedPlayer == "Steve" && targetedMode == 0,
          "gamemode survival <player> updates target player");
  require(dispatcher.run("gamemode adventure Nobody", adminSrc, ctx) == 0,
          "gamemode adventure unknown player fails");

  require(dispatcher.run("summon minecraft:cow 5 64 5", adminSrc, ctx) == 1,
          "summon cow with coords executes");
  require(dispatcher.run("summon zombie", adminSrc, ctx) == 1,
          "summon zombie at source position executes");
  require(world.entities.size() == 2, "both summoned mobs added to world");
  require(dispatcher.run("summon minecraft:chest_minecart 6 64 6", adminSrc,
                         ctx) == 1,
          "summon chest_minecart via centralized factory");
  require(dispatcher.run("summon bamboo_raft 7 64 7", adminSrc, ctx) == 1,
          "summon bamboo_raft short ID via centralized factory");
  require(dispatcher.run("summon minecraft:spectral_arrow 8 64 8", adminSrc,
                         ctx) == 1,
          "summon spectral_arrow via centralized factory");
  require(dispatcher.run("summon minecraft:player 9 64 9", adminSrc, ctx) == 0,
          "summon player rejected");
  require(dispatcher.run("summon minecraft:unknown_entity 9 64 9", adminSrc, ctx) == 0,
          "summon unmodeled entity rejected");
  require(world.entities.size() == 5, "all valid summoned entities added");
}

void lootCommands() {
  Dispatcher dispatcher;
  registerLootCommand(dispatcher);

  World world;
  world.setSeed(26105);
  world.loadChunk(0, 0);
  Context ctx;
  ctx.world = &world;

  Source userSrc;
  userSrc.permissionLevel = 0;
  require(dispatcher.run("loot spawn 4 64 4 loot minecraft:chests/simple_dungeon",
                         userSrc, ctx) == -1,
          "non-admin cannot run /loot");

  Source adminSrc;
  adminSrc.permissionLevel = 2;

  const int spawned = dispatcher.run(
      "loot spawn 4 64 4 loot minecraft:chests/spawn_bonus_chest", adminSrc,
      ctx);
  require(spawned > 0, "/loot spawn drops items");
  require(!world.entities.empty(), "/loot spawn creates ItemEntity");

  const Pos chestPos{6, 64, 6};
  world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  const int inserted = dispatcher.run(
      "loot insert 6 64 6 loot chests/spawn_bonus_chest", adminSrc, ctx);
  require(inserted > 0, "/loot insert populates chest");
  auto chest = chestEntityAt(world, chestPos);
  require(chest != nullptr && !chest->isEmpty(), "chest holds inserted loot");

  world.setBlock({8, 64, 8}, Blocks::DIAMOND_ORE.defaultState(), 3);
  const std::size_t beforeMine = world.entities.size();
  const int mined = dispatcher.run(
      "loot spawn 8 64 8 mine 8 64 8 minecraft:diamond_pickaxe", adminSrc,
      ctx);
  require(mined == 1, "/loot spawn mine diamond_ore with pickaxe");
  require(world.entities.size() == beforeMine + 1, "diamond entity spawned");
  auto *diamondEnt =
      dynamic_cast<const ItemEntity *>(world.entities.back().get());
  require(diamondEnt && diamondEnt->item.id() == "minecraft:diamond",
          "/loot mine evaluated diamond_ore table");

  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{2.0, 64.0, 2.0}, "steve");
  int pickedUp = 0;
  player->onItemPickup = [&](const ItemStack &s) {
    pickedUp += s.count;
    return s.count;
  };
  world.addEntity(player);
  const int given = dispatcher.run(
      "loot give steve loot minecraft:chests/spawn_bonus_chest", adminSrc, ctx);
  require(given > 0 && pickedUp > 0, "/loot give delivers items to player");
}

void enchantCommands() {
  Dispatcher dispatcher;
  registerEnchantCommand(dispatcher);
  World world;
  world.loadChunk(0, 0);
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "steve");
  bool syncedCallback = false;
  player->onEquipmentChanged = [&](EquipmentSlot slot, const ItemStack &st) {
    if (slot == EquipmentSlot::MainHand &&
        st.enchantmentLevel("minecraft:sharpness") == 5) {
      syncedCallback = true;
    }
  };
  world.addEntity(player);

  Context ctx;
  ctx.world = &world;
  Source admin{2, "server", &world, {}, {}, {}};

  // Itemless fails cleanly.
  require(dispatcher.run("enchant steve minecraft:sharpness 1", admin, ctx) == 0 &&
              has(admin, "commands.enchant.failed.itemless"),
          "/enchant fails when target has empty main hand");

  // Hold sword -> /enchant steve minecraft:sharpness 5 succeeds and syncs.
  admin.messages.clear();
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:diamond_sword", 1));
  require(dispatcher.run("enchant steve minecraft:sharpness 5", admin, ctx) == 1 &&
              has(admin, "commands.enchant.success.single"),
          "/enchant applies sharpness 5");
  require(player->getItemBySlot(EquipmentSlot::MainHand)
                  .enchantmentLevel("minecraft:sharpness") == 5 &&
              syncedCallback,
          "/enchant persisted sharpness 5 and notified equipment sync");

  // Conflicting enchantment (smite) rejected on sharpness sword.
  admin.messages.clear();
  require(dispatcher.run("enchant steve smite", admin, ctx) == 0 &&
              has(admin, "commands.enchant.failed.incompatible"),
          "/enchant rejects incompatible enchantment");

  // Level > maxLevel rejected cleanly.
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:diamond_sword", 1));
  admin.messages.clear();
  require(dispatcher.run("enchant steve minecraft:sharpness 6", admin, ctx) == 0 &&
              has(admin, "commands.enchant.failed.level"),
          "/enchant rejects level above maxLevel");

  // Default omitted level applies level 1.
  admin.messages.clear();
  require(dispatcher.run("enchant steve unbreaking", admin, ctx) == 1 &&
              player->getItemBySlot(EquipmentSlot::MainHand)
                      .enchantmentLevel("minecraft:unbreaking") == 1,
          "/enchant defaults to level 1");
}

void effectCommands() {
  Dispatcher dispatcher;
  registerEffectCommand(dispatcher);
  World world;
  world.loadChunk(0, 0);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "steve");
  world.addEntity(player);
  Context ctx{};
  ctx.world = &world;
  Source admin{2, "steve", &world, {}, {}, {}};

  // /effect give defaults (30s = 600 ticks, amplifier 0, visible=true)
  require(dispatcher.run("effect give steve minecraft:speed", admin, ctx) == 1 &&
              has(admin, "commands.effect.give.success.single"),
          "/effect give speed succeeds");
  const auto *spd = player->getEffect(MobEffectId::Speed);
  require(spd != nullptr && spd->duration == 600 && spd->amplifier == 0 &&
              spd->visible,
          "/effect give default duration/amp/visible");

  // /effect give infinite + amplifier + hideParticles=true
  admin.messages.clear();
  require(dispatcher.run("effect give steve glowing infinite 2 true", admin,
                         ctx) == 1 &&
              has(admin, "commands.effect.give.success.single"),
          "/effect give infinite glowing succeeds");
  const auto *glow = player->getEffect(MobEffectId::Glowing);
  require(glow != nullptr && glow->isInfiniteDuration() && glow->amplifier == 2 &&
              !glow->visible,
          "/effect give infinite + amp + hideParticles");

  // /effect give instantaneous saturation ticks for given seconds (ticks)
  player->foodData.foodLevel = 10;
  player->foodData.saturationLevel = 0.0f;
  admin.messages.clear();
  require(dispatcher.run("effect give steve saturation 3 0 false", admin, ctx) == 1,
          "/effect give saturation 3 succeeds");
  world.tick();
  require(player->foodData.foodLevel >= 11,
          "/effect give saturation feeds player during ticks");

  // /effect clear specific
  admin.messages.clear();
  require(dispatcher.run("effect clear steve minecraft:speed", admin, ctx) == 1 &&
              has(admin, "commands.effect.clear.specific.success.single") &&
              !player->hasEffect(MobEffectId::Speed),
          "/effect clear specific removes speed");

  // /effect clear (no target -> executor "steve") removes remaining effects
  admin.messages.clear();
  require(dispatcher.run("effect clear", admin, ctx) == 1 &&
              has(admin, "commands.effect.clear.everything.success.single") &&
              player->activeEffects().empty(),
          "/effect clear removes all effects from executor");

  // /effect clear again fails cleanly
  admin.messages.clear();
  require(dispatcher.run("effect clear steve", admin, ctx) == 0 &&
              has(admin, "commands.effect.clear.everything.failed"),
          "/effect clear fails when no effects active");

  // Low permission rejected.
  Source low{0, "steve", &world, {}, {}, {}};
  require(dispatcher.run("effect give steve speed", low, ctx) == -1,
          "low permission cannot run /effect");
}

void testStringReader() {
  {
    StringReader r("42 -17 1.5 -2.25 true false \"hello \\\"world\\\"\" 'a\\'b' unquoted_1+2");
    require(r.readInt() == 42, "readInt 42");
    r.skipWhitespace();
    require(r.readInt() == -17, "readInt -17");
    r.skipWhitespace();
    require(std::abs(*r.readFloat() - 1.5f) < 1e-5f, "readFloat 1.5");
    r.skipWhitespace();
    require(std::abs(*r.readDouble() - (-2.25)) < 1e-9, "readDouble -2.25");
    r.skipWhitespace();
    require(r.readBoolean() == true, "readBoolean true");
    r.skipWhitespace();
    require(r.readBoolean() == false, "readBoolean false");
    r.skipWhitespace();
    require(r.readQuotedString() == "hello \"world\"", "readQuotedString double");
    r.skipWhitespace();
    require(r.readString() == "a'b", "readString single quoted");
    r.skipWhitespace();
    require(r.readUnquotedString() == "unquoted_1+2", "readUnquotedString");
    require(!r.canRead(), "all consumed");
  }
  {
    StringReader badInt("1.5");
    require(!badInt.readInt().has_value() && badInt.cursor() == 0,
            "readInt rejects float and restores cursor");
    StringReader badPlus("+5");
    require(!badPlus.readDouble().has_value() && badPlus.cursor() == 0,
            "readDouble rejects '+'");
    StringReader badExp("1e2");
    require(badExp.readDouble() == 1.0 && badExp.getRemaining() == "e2",
            "readDouble stops before 'e'");
    StringReader unclosed("\"abc");
    require(!unclosed.readQuotedString().has_value(),
            "readQuotedString rejects unclosed quote");
    StringReader until("hello|rest");
    require(until.readStringUntil('|') == "hello" &&
                until.getRemaining() == "rest",
            "readStringUntil stops after terminator");
    StringReader id("oak_planks");
    require(id.readIdentifier() == "minecraft:oak_planks",
            "readIdentifier normalizes namespace");
  }
}

void testCoordinatesAndRanges() {
  World world;
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{10.0, 64.0, 20.0}, "coord");
  Source src;
  src.world = &world;
  src.entity = player.get();
  src.position = {10.0, 64.0, 20.0};
  src.yaw = 0.0f;   // facing +Z (South)
  src.pitch = 0.0f;

  // Vec3 integer centering vs BlockPos non-centering
  {
    StringReader r("5 64 -3");
    auto v = parseVec3(r, true);
    require(v.has_value(), "parseVec3 absolute");
    Vec3 resolved = v->resolve(src);
    require(std::abs(resolved.x - 5.5) < 1e-6 &&
                std::abs(resolved.y - 64.0) < 1e-6 &&
                std::abs(resolved.z - (-2.5)) < 1e-6,
            "Vec3 centers X/Z integer coords by +0.5");

    StringReader rb("5 64 -3");
    auto bp = parseBlockPos(rb);
    require(bp.has_value(), "parseBlockPos absolute");
    Pos p = bp->resolveBlockPos(src);
    require(p == (Pos{5, 64, -3}), "BlockPos does not center");
  }

  // Relative ~ coordinates
  {
    StringReader r("~1 ~-2 ~");
    auto v = parseVec3(r, true);
    require(v.has_value(), "parseVec3 relative");
    Vec3 resolved = v->resolve(src);
    require(std::abs(resolved.x - 11.0) < 1e-6 &&
                std::abs(resolved.y - 62.0) < 1e-6 &&
                std::abs(resolved.z - 20.0) < 1e-6,
            "relative ~ coords add to source.position");
  }

  // Local ^ caret coordinates (yaw=0 -> +Z forwards, +X left, +Y up)
  {
    StringReader r("^1 ^2 ^3");
    auto v = parseVec3(r, true);
    require(v.has_value() && v->local, "parseVec3 local caret");
    Vec3 resolved = v->resolve(src);
    require(std::abs(resolved.x - 11.0) < 1e-4 &&
                std::abs(resolved.y - 66.0) < 1e-4 &&
                std::abs(resolved.z - 23.0) < 1e-4,
            "local ^ coords at yaw=0 pitch=0");

    // Eye anchor adds eyeHeight
    Source eyesSrc = src.withAnchor(EntityAnchor::Eyes);
    Vec3 eyeResolved = v->resolve(eyesSrc);
    require(std::abs(eyeResolved.y - (66.0 + player->eyeHeight())) < 1e-4,
            "anchored eyes adds entity eyeHeight");
  }

  // RotationCoord
  {
    Source rotSrc = src.withRotation(90.0f, 15.0f);
    StringReader rr("~-45 30");
    auto rot = parseRotation(rr);
    require(rot.has_value(), "parseRotation");
    auto [yaw, pitch] = rot->resolve(rotSrc);
    require(std::abs(yaw - 45.0f) < 1e-4f && std::abs(pitch - 30.0f) < 1e-4f,
            "RotationCoord resolves yRot xRot");
  }

  // NumberRange
  {
    StringReader r1("5");
    auto exact = parseIntRange(r1);
    require(exact && exact->matches(5) && !exact->matches(4) && !exact->matches(6),
            "exact range 5");
    StringReader r2("5..");
    auto atLeast = parseFloatRange(r2);
    require(atLeast && atLeast->matches(5.0) && atLeast->matches(100.0) &&
                !atLeast->matches(4.9),
            "open max range 5..");
    StringReader r3("..5");
    auto atMost = parseIntRange(r3);
    require(atMost && atMost->matches(5) && atMost->matches(-10) &&
                !atMost->matches(6),
            "open min range ..5");
    StringReader r4("1.5..3.5");
    auto between = parseFloatRange(r4);
    require(between && between->matches(2.0) && !between->matches(1.0) &&
                !between->matches(4.0),
            "between range 1.5..3.5");
    StringReader r5("5..1");
    require(!parseIntRange(r5).has_value(), "swapped bounds rejected");
  }
}

void testEntitySelectorsAndNbt() {
  World world;
  world.loadChunk(0, 0);

  auto p1 = std::make_shared<ServerPlayer>(world, Vec3{2.0, 64.0, 0.0}, "Alice");
  p1->creative = true;
  p1->experienceLevel = 10;
  p1->commandTags.insert("vip");
  world.addEntity(p1);

  auto p2 = std::make_shared<ServerPlayer>(world, Vec3{15.0, 64.0, 0.0}, "Bob");
  p2->creative = false;
  p2->spectator = false;
  p2->experienceLevel = 3;
  world.addEntity(p2);

  auto zombie = createEntityById(world, "minecraft:zombie", Vec3{4.0, 64.0, 0.0});
  require(zombie != nullptr, "zombie created");
  zombie->setCustomName("Grumpy");
  zombie->commandTags.insert("boss");
  zombie->yaw = 90.0f;
  zombie->pitch = 10.0f;
  world.addEntity(zombie);

  auto skeleton = createEntityById(world, "minecraft:skeleton", Vec3{8.0, 64.0, 0.0});
  require(skeleton != nullptr, "skeleton created");
  world.addEntity(skeleton);

  Source src;
  src.world = &world;
  src.entity = p1.get();
  src.position = {0.0, 64.0, 0.0};
  src.permissionLevel = 2;
  Context ctx;
  ctx.world = &world;

  // @s, @p, @a, @e, @n, @r, player name, UUID
  {
    StringReader rs("@s");
    auto selS = parseEntitySelector(rs, true, true);
    require(selS && selS->findSinglePlayer(ctx, src) == p1.get(),
            "@s resolves self player");

    StringReader rp("@p");
    auto selP = parseEntitySelector(rp, true, true);
    require(selP && selP->findSinglePlayer(ctx, src) == p1.get(),
            "@p resolves nearest player");

    StringReader rn("@n[type=!minecraft:player]");
    auto selN = parseEntitySelector(rn, true, false);
    require(selN && selN->findSingleEntity(ctx, src) == zombie.get(),
            "@n[type=!player] resolves nearest zombie");

    StringReader rName("Bob");
    auto selName = parseEntitySelector(rName, true, true);
    require(selName && selName->findSinglePlayer(ctx, src) == p2.get(),
            "player name lookup");

    StringReader rTag("@e[type=#minecraft:undead,tag=boss,name=\"Grumpy\",nbt={CustomName:\"Grumpy\"}]");
    auto selTag = parseEntitySelector(rTag, false, false);
    require(selTag.has_value(), "complex selector parsed");
    auto hits = selTag->findEntities(ctx, src);
    require(hits.size() == 1 && hits[0] == zombie.get(),
            "complex selector matched zombie via #undead + tag + name + nbt");

    StringReader rGm("@a[gamemode=!creative,level=1..5]");
    auto selGm = parseEntitySelector(rGm, false, true);
    require(selGm.has_value(), "gamemode+level selector parsed");
    auto players = selGm->findPlayers(ctx, src);
    require(players.size() == 1 && players[0] == p2.get(),
            "@a[gamemode=!creative,level=1..5] matched Bob");

    StringReader rBox("@e[x=7,y=63,z=-1,dx=2,dy=2,dz=2,distance=..5,sort=furthest,limit=1]");
    auto selBox = parseEntitySelector(rBox, true, false);
    require(selBox.has_value(), "box+distance+sort+limit selector parsed");
    require(selBox->findSingleEntity(ctx, src) == skeleton.get(),
            "box selector matched skeleton");

    StringReader rRot("@e[y_rotation=80..100,x_rotation=0..20]");
    auto selRot = parseEntitySelector(rRot, false, false);
    require(selRot.has_value(), "rotation selector parsed");
    auto rotHits = selRot->findEntities(ctx, src);
    require(rotHits.size() == 1 && rotHits[0] == zombie.get(),
            "rotation selector matched zombie");

    // Validation checks: @a rejected for singleOnly, @e rejected for playersOnly
    StringReader badSingle("@a");
    require(!parseEntitySelector(badSingle, true, true).has_value(),
            "@a rejected for singleOnly");
    StringReader badPlayers("@e");
    require(!parseEntitySelector(badPlayers, false, true).has_value(),
            "@e rejected for playersOnly");
  }

  // SNBT round-trip check
  {
    StringReader sr("{a:1b, b:2s, c:3, d:4L, e:1.5f, f:2.25d, flag:true, arr:[I;10,20], nested:{k:\"v\"}}");
    auto tag = parseSnbtCompound(sr);
    require(tag && tag->isCompound(), "SNBT compound parsed");
    require(tag->get("a")->type() == 1 && tag->get("a")->asNumber() == 1, "byte");
    require(tag->get("b")->type() == 2 && tag->get("b")->asNumber() == 2, "short");
    require(tag->get("c")->type() == 3 && tag->get("c")->asNumber() == 3, "int");
    require(tag->get("d")->type() == 4 && tag->get("d")->asNumber() == 4, "long");
    require(tag->get("e")->type() == 5 &&
                std::abs(tag->get("e")->asReal() - 1.5) < 1e-6,
            "float");
    require(tag->get("f")->type() == 6 &&
                std::abs(tag->get("f")->asReal() - 2.25) < 1e-9,
            "double");
    require(tag->get("flag")->type() == 1 && tag->get("flag")->asNumber() == 1,
            "bool true");
    require(tag->get("arr")->type() == 11 &&
                tag->get("arr")->asInts() == std::vector<int>({10, 20}),
            "int array");
    require(tag->get("nested")->get("k")->asStringView() == "v", "nested string");
  }
}

void testBlockItemParticleAndEnumInputs() {
  World world;
  world.loadChunk(0, 0);

  // BlockStateInput + place + BlockPredicateInput
  {
    StringReader r("oak_stairs[facing=north,half=top]");
    auto bs = parseBlockStateInput(r);
    require(bs.has_value(), "parseBlockStateInput oak_stairs");
    require(bs->state.is(Blocks::OAK_STAIRS) &&
                bs->state.getView("facing") == "north" &&
                bs->state.getView("half") == "top",
            "parsed exact oak_stairs state");
    require(bs->place(world, {1, 64, 1}, 3), "placed oak_stairs");

    StringReader rp1("oak_stairs[facing=north]");
    auto bp1 = parseBlockPredicateInput(rp1);
    require(bp1 && bp1->matches(world, {1, 64, 1}),
            "BlockPredicateInput partial properties match");

    StringReader rp2("#minecraft:stairs[half=top]");
    auto bp2 = parseBlockPredicateInput(rp2);
    require(bp2 && bp2->matches(world, {1, 64, 1}),
            "BlockPredicateInput #tag + property matches");
    require(!bp2->matches(world, {0, 64, 0}),
            "BlockPredicateInput does not match air");

    StringReader rBad("oak_stairs[facing=invalid_dir]");
    require(!parseBlockStateInput(rBad).has_value(),
            "invalid block property value rejected");
  }

  // Chest with NBT
  {
    StringReader r("chest[facing=east]{CustomName:\"Treasure\"}");
    auto bs = parseBlockStateInput(r);
    require(bs && bs->nbt.has_value(), "chest with SNBT parsed");
    require(bs->place(world, {2, 64, 2}, 3), "placed chest with NBT");

    StringReader rp("chest{CustomName:\"Treasure\"}");
    auto bp = parseBlockPredicateInput(rp);
    require(bp && bp->matches(world, {2, 64, 2}),
            "BlockPredicateInput matches chest NBT");
  }

  // ItemInput & ItemPredicateInput
  {
    StringReader ri("diamond_sword[damage=10,enchantments={sharpness:5}]");
    auto itemIn = parseItemInput(ri);
    require(itemIn.has_value(), "parseItemInput with components");
    ItemStack sword = itemIn->createStack(1);
    require(sword.is("minecraft:diamond_sword") && sword.damageValue() == 10 &&
                sword.enchantmentLevel("minecraft:sharpness") == 5,
            "ItemInput created stack with damage + enchantment");

    StringReader rAny("*");
    auto predAny = parseItemPredicateInput(rAny);
    require(predAny && predAny->matches(sword) && !predAny->matches(ItemStack{}),
            "* matches non-empty stack");

    StringReader rTag("#minecraft:swords");
    auto predTag = parseItemPredicateInput(rTag);
    require(predTag && predTag->matches(sword) &&
                !predTag->matches(itemStack("minecraft:stone", 1)),
            "#minecraft:swords matches diamond_sword");
  }

  // ParticleInput
  {
    StringReader p1("smoke");
    auto r1 = parseParticleInput(p1);
    require(r1 && r1->particleId == "minecraft:smoke" &&
                std::holds_alternative<SimpleParticlePayload>(r1->payload),
            "simple particle");

    StringReader p2("block{block_state:\"stone\"}");
    auto r2 = parseParticleInput(p2);
    require(r2 && std::holds_alternative<BlockParticlePayload>(r2->payload) &&
                std::get<BlockParticlePayload>(r2->payload).state.is(Blocks::STONE),
            "block particle");

    StringReader p3("dust{color:[1.0,0.0,0.0],scale:1.5f}");
    auto r3 = parseParticleInput(p3);
    require(r3 && std::holds_alternative<DustParticlePayload>(r3->payload),
            "dust particle");
    const auto &dp = std::get<DustParticlePayload>(r3->payload);
    require(dp.rgb == 0xFF0000 && std::abs(dp.scale - 1.5f) < 1e-5f,
            "dust particle rgb & scale");

    StringReader p4("trail{target:[1.0,2.0,3.0],color:65280,duration:10}");
    auto r4 = parseParticleInput(p4);
    require(r4 && std::holds_alternative<TrailParticlePayload>(r4->payload),
            "trail particle");
  }

  // Swizzle, Anchor, GameMode, TemplateRotation, TemplateMirror, UUID
  {
    StringReader sw("xz");
    auto swRes = parseSwizzle(sw);
    require(swRes && swRes->hasX() && !swRes->hasY() && swRes->hasZ(),
            "swizzle xz");
    StringReader swBad("xx");
    require(!parseSwizzle(swBad).has_value(), "duplicate swizzle rejected");

    StringReader anc("eyes");
    require(parseEntityAnchor(anc) == EntityAnchor::Eyes, "anchor eyes");

    StringReader gm("adventure");
    require(parseGameMode(gm) == GameMode::Adventure, "gamemode adventure");

    StringReader tr("clockwise_90");
    require(parseTemplateRotation(tr) == TemplateRotation::Clockwise90,
            "template rotation");

    StringReader tm("left_right");
    require(parseTemplateMirror(tm) == TemplateMirror::LeftRight,
            "template mirror");

    StringReader uu("dd12be42-52a9-4a91-a8a1-11c01849e498");
    auto uRes = parseUuid(uu);
    require(uRes && uRes->canonical == "dd12be42-52a9-4a91-a8a1-11c01849e498",
            "uuid parsed");
  }
}

void testFluentBuilderRedirectForkAndSuggestions() {
  Dispatcher dispatcher;
  World world;
  world.loadChunk(0, 0);

  auto p1 = std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "Hero");
  world.addEntity(p1);
  auto cow = createEntityById(world, "minecraft:cow", Vec3{5.0, 64.0, 0.0});
  world.addEntity(cow);
  auto pig = createEntityById(world, "minecraft:pig", Vec3{10.0, 64.0, 0.0});
  world.addEntity(pig);

  // Build /ping <pos> <msg> and /exec (redirect/fork demo) and /alias -> /ping
  command::Node &pingNode = dispatcher.registerCommand(
      literal("ping")
          .requiresPermission(2)
          .then(argument("pos", command::Node::ArgumentKind::BlockPos)
                    .then(argument("msg", command::Node::ArgumentKind::Message)
                              .executes([](const Context &, Source &s,
                                           const CommandContext &cmd) {
                                Pos p = cmd.getCoords("pos").resolveBlockPos(s);
                                s.success("ping.ok",
                                          {std::to_string(p.x),
                                           std::to_string(p.y),
                                           std::to_string(p.z),
                                           cmd.getString("msg")});
                                return 1;
                              }))));

  dispatcher.registerCommand(literal("p_alias").redirect(pingNode));

  command::Node &execNode = dispatcher.registerCommand(
      literal("exec").requiresPermission(2));
  execNode.addChild(
      literal("as")
          .then(argument("targets", command::Node::ArgumentKind::Entities)
                    .fork(execNode,
                          [](const Context &c, const Source &s,
                             const CommandContext &cmd) {
                            std::vector<Source> out;
                            for (Entity *e :
                                 cmd.getSelector("targets").findEntities(c, s)) {
                              out.push_back(s.withEntity(e));
                            }
                            return out;
                          }))
          .build());
  execNode.addChild(
      literal("positioned")
          .then(argument("pos", command::Node::ArgumentKind::Vec3)
                    .redirect(execNode,
                              [](const Context &, const Source &s,
                                 const CommandContext &cmd) {
                                return std::vector<Source>{
                                    s.withPosition(cmd.getCoords("pos").resolve(s))};
                              }))
          .build());
  execNode.addChild(literal("run").redirect(dispatcher.root()).build());

  Source src;
  src.permissionLevel = 2;
  src.world = &world;
  src.entity = p1.get();
  src.position = {1.0, 64.0, 1.0};
  Context ctx;
  ctx.world = &world;

  // Redirect alias /p_alias -> /ping
  require(dispatcher.run("p_alias ~2 ~1 ~-1 hello world", src, ctx) == 1,
          "redirect alias runs multi-word BlockPos + greedy Message");
  require(src.messages.back().key == "ping.ok" &&
              src.messages.back().args ==
                  (std::vector<std::string>{"3", "65", "0", "hello world"}),
          "redirect alias resolved relative pos + greedy message");

  // Chained fork + redirect: /exec as @e[type=!player] positioned ~ ~5 ~ run ping ~ ~ ~ hi
  src.messages.clear();
  const int forks = dispatcher.run(
      "exec as @e[type=!minecraft:player] positioned ~ ~5 ~ run ping ~ ~ ~ hi",
      src, ctx);
  require(forks == 2, "fork executed once per non-player entity (cow + pig)");
  require(src.messages.size() == 2 &&
              src.messages[0].args ==
                  (std::vector<std::string>{"1", "69", "1", "hi"}),
          "forked sources propagated position offset and messages");

  // Tab completion across redirect
  auto comp = dispatcher.suggestions("p_alias ", src);
  require(comp.texts.empty() && comp.start == 8,
          "redirect suggestion walks into pingNode");
  auto execSug = dispatcher.suggestions("exec as @e[type=!minecraft:player] ", src);
  require(std::find(execSug.texts.begin(), execSug.texts.end(), "run") !=
              execSug.texts.end(),
          "fork target suggestions include 'run'");
}

struct NullChunkStore final : RawChunkStore {
  StoreReadResult readChunk(const ChunkTicketPos &) override {
    StoreReadResult res;
    res.status = StoreReadStatus::Missing;
    return res;
  }
  StoreWriteResult writeChunk(const ChunkTicketPos &,
                              std::span<const std::uint8_t>, int) override {
    return {true, false, {}};
  }
};

void testDataMergeComparator() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);
  for (const char *block : {"chest", "barrel", "hopper", "command_block"}) {
    World world;
    world.loadChunk(0, 0);
    Source src;
    src.permissionLevel = 4;
    src.world = &world;
    Context ctx;
    ctx.world = &world;
    auto run = [&](const std::string &line) {
      require(dispatcher.run(line, src, ctx) == 1, "data comparator setup");
    };
    run("setblock 8 63 7 stone");
    run(std::string("setblock 7 64 7 ") + block);
    run("setblock 8 64 7 comparator[facing=west]");
    for (int i = 0; i < 6; ++i)
      world.tick();
    const bool command = std::string_view(block) == "command_block";
    run(command ? "data merge block 7 64 7 {SuccessCount:3}"
                : R"(data merge block 7 64 7 {Items:[{Slot:0b,id:"minecraft:stone",count:64}]})");
    world.tick();
    require(world.comparatorOutput({8, 64, 7}) == 0, "retain comparator delay");
    world.tick();
    const int expected = command || std::string_view(block) == "hopper" ? 3 : 1;
    require(world.comparatorOutput({8, 64, 7}) == expected,
            "data merge must notify the comparator without a neighbor change");
    run(command ? "data merge block 7 64 7 {SuccessCount:0}"
                : "data merge block 7 64 7 {Items:[]}");
    world.tick();
    world.tick();
    require(world.comparatorOutput({8, 64, 7}) == 0, "data merge clears output");
  }
}

void testWorldBlockAndAudioVisualCommands() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  World world;
  world.setSeed(987654321ULL);
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.loadChunk(0, 1);
  world.loadChunk(1, 1);

  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{4.0, 64.0, 4.0}, "Builder");
  world.addEntity(player);

  Context ctx;
  ctx.world = &world;
  ctx.worldSeed = 1234567890123LL;

  Source adminSrc;
  adminSrc.permissionLevel = 2;
  adminSrc.name = "Builder";
  adminSrc.world = &world;
  adminSrc.entity = player.get();
  adminSrc.position = {4.0, 64.0, 4.0};

  auto runAs = [&](Source &src, const std::string &line) {
    src.messages.clear();
    return dispatcher.run(line, src, ctx);
  };
  auto run = [&](const std::string &line) { return runAs(adminSrc, line); };

  // --- 1. /setblock ---
  require(run("setblock ~1 ~ ~ minecraft:oak_stairs[facing=east,half=top]") == 1,
          "/setblock relative coords with block state properties");
  {
    const BlockState st = world.getBlock({5, 64, 4});
    require(st.is(Blocks::OAK_STAIRS) && st.getView("facing") == "east" &&
                st.getView("half") == "top",
            "/setblock placed oak_stairs[facing=east,half=top]");
  }
  // Unchanged failure when same block
  require(run("setblock 5 64 4 minecraft:oak_stairs[facing=east,half=top]") == 0 &&
              has(adminSrc, "commands.setblock.failed"),
          "/setblock fails when placing identical block state");
  // keep mode fails on occupied, succeeds on air
  require(run("setblock 5 64 4 minecraft:stone keep") == 0 &&
              has(adminSrc, "commands.setblock.failed"),
          "/setblock keep rejects non-air");
  require(run("setblock 6 64 4 minecraft:stone keep") == 1 &&
              world.getBlock({6, 64, 4}).is(Blocks::STONE),
          "/setblock keep places on air");
  // replace mode overwrites
  require(run("setblock 6 64 4 minecraft:dirt replace") == 1 &&
              world.getBlock({6, 64, 4}).is(Blocks::DIRT),
          "/setblock replace overwrites existing block");
  // destroy mode destroys existing block (emitting block-destroy event/drops)
  std::vector<LevelEventBroadcast> levelEvents;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };
  const std::size_t entitiesBeforeDestroy = world.entities.size();
  require(run("setblock 6 64 4 minecraft:cobblestone destroy") == 1 &&
              world.getBlock({6, 64, 4}).is(Blocks::COBBLESTONE),
          "/setblock destroy replaces block");
  require(world.entities.size() > entitiesBeforeDestroy && !levelEvents.empty() &&
              levelEvents.back().type == LevelEvents::PARTICLES_DESTROY_BLOCK,
          "/setblock destroy drops loot and emits destroy particle level event");
  world.observers().levelEventObserver = {};
  // strict mode places without triggering neighbor updates
  int neighborUpdatesObserved = 0;
  int blockEventsObserved = 0;
  world.observers().blockUpdateObserver = [&](Pos, const BlockState &, int flags) {
    // Track update calls; strict uses flags 2|816 (suppresses neighbor notifications)
    if ((flags & 1) != 0)
      ++neighborUpdatesObserved;
  };
  world.observers().blockEventObserver = [&](const BlockEvent &) {
    ++blockEventsObserved;
  };
  require(run("setblock 8 64 4 minecraft:piston[facing=up] replace") == 1,
          "place piston for strict check");
  require(run("setblock 9 64 4 minecraft:redstone_block strict") == 1 &&
              world.getBlock({9, 64, 4}).is(Blocks::REDSTONE_BLOCK),
          "/setblock strict placed redstone_block");
  require(world.getBlock({8, 64, 4}).getView("extended") != "true" &&
              blockEventsObserved == 0,
          "/setblock strict suppressed neighbor update to adjacent piston");
  require(neighborUpdatesObserved == 0,
          "/setblock strict did not fire neighbor-update flag");
  world.observers().blockUpdateObserver = {};
  world.observers().blockEventObserver = {};

  // BlockInput.place parity (BlockInput.java:68-119):
  // 1) non-strict /setblock runs Block.updateFromNeighbourShapes (oak_fence auto-connects)
  require(run("setblock 12 64 4 minecraft:stone") == 1,
          "place anchor stone for fence shape check");
  require(run("setblock 11 64 4 minecraft:oak_fence") == 1 &&
              world.getBlock({11, 64, 4}).is(Blocks::OAK_FENCE) &&
              world.getBlock({11, 64, 4}).getView("east") == "true",
          "/setblock runs updateFromNeighbourShapes so oak_fence connects east");
  // 2) overwriteWithDefinedProperties restores explicitly written properties
  require(run("setblock 11 64 4 minecraft:oak_fence[east=false]") == 1 &&
              world.getBlock({11, 64, 4}).getView("east") == "false",
          "/setblock overwrites shape-updated properties with explicitly specified ones");
  // 3) air fallback: mid-air torch shape update yields air, so /setblock keeps torch
  require(run("setblock 11 68 4 minecraft:torch") == 1 &&
              world.getBlock({11, 68, 4}).is(Blocks::TORCH),
          "/setblock falls back to original state when updateFromNeighbourShapes returns air");
  // 4) strict sets UPDATE_KNOWN_SHAPE (16), skipping updateFromNeighbourShapes
  require(run("setblock 11 66 4 minecraft:observer[facing=east,powered=false] strict") == 1 &&
              !world.hasScheduledTick({11, 66, 4}, Blocks::OBSERVER),
          "/setblock strict skips updateFromNeighbourShapes on observer");
  // 5) non-strict /setblock facing observer pair matches Vanilla 26.1 10-tick waveform
  require(run("setblock 12 66 6 minecraft:observer[facing=east,powered=false]") == 1 &&
              run("setblock 13 66 6 minecraft:observer[facing=west,powered=false]") == 1,
          "/setblock places two facing observers");
  require(world.hasScheduledTick({12, 66, 6}, Blocks::OBSERVER) &&
              world.hasScheduledTick({13, 66, 6}, Blocks::OBSERVER),
          "/setblock triggers updateFromNeighbourShapes tick on both observers");
  const std::array<std::pair<int, int>, 10> expectedFacingTicks{{
      {0, 0}, {1, 1}, {1, 1}, {0, 0}, {0, 0},
      {0, 1}, {0, 1}, {1, 0}, {1, 0}, {0, 0},
  }};
  for (std::size_t i = 0; i < expectedFacingTicks.size(); ++i) {
    world.tick();
    const int a =
        world.getBlock({12, 66, 6}).getView("powered") == "true" ? 1 : 0;
    const int b =
        world.getBlock({13, 66, 6}).getView("powered") == "true" ? 1 : 0;
    const std::string msg =
        "/setblock facing observers match Vanilla 26.1 at t=" +
        std::to_string(i + 1) + " (got a=" + std::to_string(a) +
        " b=" + std::to_string(b) + ")";
    require(a == expectedFacingTicks[i].first &&
                b == expectedFacingTicks[i].second,
            msg.c_str());
  }

  // --- 2. /fill ---
  // Clear a 3x3x3 region to air first, then test outline, hollow, filter, keep, destroy, >32768 cap
  require(run("fill 0 70 0 2 72 2 minecraft:stone replace") == 27,
          "/fill replace 3x3x3 stone");
  // Place distinctive core block (1,71,1) = gold_block, then fill outline with glass
  require(run("setblock 1 71 1 minecraft:gold_block") == 1,
          "set interior block before outline");
  require(run("fill 0 70 0 2 72 2 minecraft:glass outline") == 26,
          "/fill outline modifies only 26 outer shell blocks");
  require(world.getBlock({1, 71, 1}).is(Blocks::GOLD_BLOCK),
          "/fill outline preserves interior block");
  require(world.getBlock({0, 70, 0}).is(Blocks::GLASS) &&
              world.getBlock({2, 72, 2}).is(Blocks::GLASS),
          "/fill outline sets shell blocks");

  // hollow sets interior to air
  require(run("fill 0 70 0 2 72 2 minecraft:oak_planks hollow") == 27,
          "/fill hollow modifies all 27 blocks (26 shell + 1 air core)");
  require(world.getBlock({1, 71, 1}).isAir() &&
              world.getBlock({0, 70, 0}).is(Blocks::OAK_PLANKS),
          "/fill hollow clears interior to air and sets shell");

  // keep only fills air blocks (only 1 air block at 1,71,1)
  require(run("fill 0 70 0 2 72 2 minecraft:emerald_block keep") == 1,
          "/fill keep only fills air blocks");
  require(world.getBlock({1, 71, 1}).is(Blocks::EMERALD_BLOCK) &&
              world.getBlock({0, 70, 0}).is(Blocks::OAK_PLANKS),
          "/fill keep left non-air blocks untouched");

  // replace <filter>
  require(run("fill 0 70 0 2 72 2 minecraft:iron_block replace minecraft:oak_planks") == 26,
          "/fill replace <filter> replaces matching oak_planks only");
  require(world.getBlock({1, 71, 1}).is(Blocks::EMERALD_BLOCK) &&
              world.getBlock({0, 70, 0}).is(Blocks::IRON_BLOCK),
          "/fill replace <filter> kept emerald_block interior");

  // destroy mode
  const std::size_t beforeFillDestroy = world.entities.size();
  require(run("fill 0 70 0 0 70 1 minecraft:air destroy") == 2 &&
              world.getBlock({0, 70, 0}).isAir() &&
              world.getBlock({0, 70, 1}).isAir(),
          "/fill destroy clears target blocks");
  require(world.entities.size() > beforeFillDestroy,
          "/fill destroy dropped block items");

  // volume cap > 32768 rejection (inside single loaded chunk 0,0: 16 * 151 * 16 = 38656)
  require(run("fill 0 0 0 15 150 15 minecraft:stone") == 0 &&
              has(adminSrc, "commands.fill.toobig"),
          "/fill rejects volume > 32768");

  // --- 3. /clone ---
  require(run("fill 0 80 0 2 81 2 minecraft:air") >= 0, "clear clone src");
  require(run("fill 10 80 10 12 81 12 minecraft:air") >= 0, "clear clone dst");
  require(run("setblock 0 80 0 minecraft:stone") == 1, "src stone");
  require(run("setblock 1 80 0 minecraft:granite") == 1, "src granite");
  require(run("setblock 2 81 2 minecraft:gold_block") == 1, "src gold");
  // Pre-populate destination with glass to test masked vs replace
  require(run("setblock 10 80 11 minecraft:glass") == 1, "dst glass");

  // masked skips air in source, preserving dst glass at (10,80,11)
  require(run("clone 0 80 0 2 81 2 10 80 10 masked") == 3,
          "/clone masked copies only 3 non-air blocks");
  require(world.getBlock({10, 80, 10}).is(Blocks::STONE) &&
              world.getBlock({11, 80, 10}).is(Blocks::GRANITE) &&
              world.getBlock({12, 81, 12}).is(Blocks::GOLD_BLOCK) &&
              world.getBlock({10, 80, 11}).is(Blocks::GLASS),
          "/clone masked copied non-air and preserved dst glass");

  // filtered <filter>
  require(run("fill 20 80 20 22 81 22 minecraft:air") >= 0, "clear filtered dst");
  require(run("clone 0 80 0 2 81 2 20 80 20 filtered minecraft:granite") == 1,
          "/clone filtered copies only matching granite");
  require(world.getBlock({21, 80, 20}).is(Blocks::GRANITE) &&
              world.getBlock({20, 80, 20}).isAir(),
          "/clone filtered copied only granite");

  // overlap rejection without force
  require(run("clone 0 80 0 2 81 2 1 80 0") == 0 &&
              has(adminSrc, "commands.clone.overlap"),
          "/clone rejects overlapping boxes without force/move");
  // overlap allowed with replace force (note: vanilla grammar requires replace|masked|filtered before force/move)
  require(run("clone 0 80 0 2 81 2 1 80 0 force") == -1,
          "/clone rejects bare force without filter mode");
  require(run("clone 0 80 0 2 81 2 1 80 0 replace force") > 0,
          "/clone replace force allows overlapping clone");
  require(world.getBlock({1, 80, 0}).is(Blocks::STONE) &&
              world.getBlock({2, 80, 0}).is(Blocks::GRANITE),
          "/clone force shifted blocks cleanly");

  // move mode clears source
  require(run("fill 20 80 20 23 81 22 minecraft:air") >= 0, "clear move dst");
  require(run("clone 0 80 0 2 81 2 20 80 20 replace move") > 0,
          "/clone move succeeds");
  require(world.getBlock({1, 80, 0}).isAir() &&
              world.getBlock({2, 80, 0}).isAir() &&
              world.getBlock({21, 80, 20}).is(Blocks::STONE) &&
              world.getBlock({22, 80, 20}).is(Blocks::GRANITE),
          "/clone move cleared source and placed at destination");

  // --- 4. /forceload ---
  // Without chunkManagerForWorld: clean failure
  require(run("forceload add 0 0") == 0 &&
              has(adminSrc, "commands.forceload.added.failure"),
          "/forceload add fails cleanly without chunkManager");
  require(run("forceload query") == 0 &&
              has(adminSrc, "commands.forceload.added.none"),
          "/forceload query fails cleanly without chunkManager");
  require(run("forceload remove 0 0") == 0 &&
              has(adminSrc, "commands.forceload.removed.failure"),
          "/forceload remove fails cleanly without chunkManager");
  require(run("forceload remove all") == 0 &&
              has(adminSrc, "commands.forceload.removed.failure"),
          "/forceload remove all fails cleanly without chunkManager");

  // With real WorldChunkManager backed by NullChunkStore
  {
    World managedWorld;
    auto store = std::make_shared<NullChunkStore>();
    WorldChunkManager wcm(managedWorld, store, 2, 4);
    Context managedCtx = ctx;
    managedCtx.world = &managedWorld;
    managedCtx.chunkManagerForWorld = [&](World *w) -> WorldChunkManager * {
      return w == &managedWorld ? &wcm : nullptr;
    };
    Source mSrc = adminSrc;
    mSrc.world = &managedWorld;
    auto runManaged = [&](const std::string &line) {
      mSrc.messages.clear();
      return dispatcher.run(line, mSrc, managedCtx);
    };

    require(runManaged("forceload add 0 0") == 1 &&
                has(mSrc, "commands.forceload.added.single"),
            "/forceload add single chunk");
    require(runManaged("forceload add 0 0 32 32") == 8 &&
                has(mSrc, "commands.forceload.added.multiple"),
            "/forceload add 3x3 chunk range adds remaining 8 chunks");
    require(runManaged("forceload query") == 9 &&
                has(mSrc, "commands.forceload.list.multiple"),
            "/forceload query reports 9 forced chunks");
    require(runManaged("forceload query 16 16") == 1 &&
                has(mSrc, "commands.forceload.query.success"),
            "/forceload query specific forced chunk succeeds");
    require(runManaged("forceload remove 16 16") == 1 &&
                has(mSrc, "commands.forceload.removed.single"),
            "/forceload remove single chunk");
    require(runManaged("forceload query 16 16") == 0 &&
                has(mSrc, "commands.forceload.query.failure"),
            "/forceload query removed chunk fails");
    require(runManaged("forceload remove all") == 0 &&
                has(mSrc, "commands.forceload.removed.all"),
            "/forceload remove all succeeds");
    require(runManaged("forceload query") == 0 &&
                has(mSrc, "commands.forceload.added.none"),
            "/forceload query after remove all reports none");
    wcm.close();
  }

  // --- 5. /seed ---
  {
    Source lowSrc;
    lowSrc.permissionLevel = 0;
    lowSrc.world = &world;
    require(runAs(lowSrc, "seed") == -1,
            "/seed is rejected at permission 0 on dedicated server");
    require(run("seed") == static_cast<int>(ctx.worldSeed) &&
                has(adminSrc, "commands.seed.success") &&
                find(adminSrc, "commands.seed.success").args[0] ==
                    "1234567890123",
            "/seed works at permission 2 and reports ctx.worldSeed");
  }

  // --- 6. /particle ---
  std::vector<ParticleBroadcast> particles;
  world.observers().particleObserver = [&](const ParticleBroadcast &ev) {
    particles.push_back(ev);
  };
  // Normal within 32 blocks of Builder(4,64,4)
  require(run("particle minecraft:smoke 5 65 5 0.1 0.2 0.3 0.5 10 normal") == 1,
          "/particle smoke normal within range");
  require(particles.size() == 1 &&
              particles.back().particleId == "minecraft:smoke" &&
              std::abs(particles.back().pos.x - 5.5) < 1e-6 &&
              std::abs(particles.back().pos.y - 65.0) < 1e-6 &&
              std::abs(particles.back().pos.z - 5.5) < 1e-6 &&
              std::abs(particles.back().dist.x - 0.1) < 1e-6 &&
              std::abs(particles.back().dist.y - 0.2) < 1e-6 &&
              std::abs(particles.back().dist.z - 0.3) < 1e-6 &&
              std::abs(particles.back().maxSpeed - 0.5f) < 1e-5f &&
              particles.back().count == 10 &&
              !particles.back().overrideLimiter,
          "/particle normal forwarded exact parameters");
  // Out of 32-block range fails with normal, succeeds with force
  particles.clear();
  require(run("particle minecraft:flame 100.0 64.0 100.0 0 0 0 0.1 5 normal") == 0 &&
              particles.empty(),
          "/particle normal filters out players > 32 blocks away");
  require(run("particle minecraft:dust{color:[1.0,0.0,0.0],scale:2.0f} 100.0 64.0 100.0 0.25 0.5 0.75 0.1 3 force @a") == 1 &&
              particles.size() == 1,
          "/particle dust force succeeds up to 512 blocks");
  {
    const auto &p = particles.back();
    require(p.particleId == "minecraft:dust" && p.overrideLimiter &&
                p.count == 3 && std::abs(p.maxSpeed - 0.1f) < 1e-5f &&
                std::abs(p.pos.x - 100.0) < 1e-6 &&
                std::holds_alternative<DustParticlePayload>(p.payload),
            "/particle dust force preserved overrideLimiter and DustParticlePayload");
    const auto &dust = std::get<DustParticlePayload>(p.payload);
    require(dust.rgb == 0xFF0000 && std::abs(dust.scale - 2.0f) < 1e-5f,
            "/particle dust payload rgb and scale");
  }
  world.observers().particleObserver = {};

  // --- 7. /playsound ---
  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };
  require(run("playsound minecraft:block.stone.break block @a 4.0 65.0 4.0 0.8 1.25") == 1 &&
              sounds.size() == 1,
          "/playsound emits sound");
  {
    const auto &s = sounds.back();
    require(s.soundId == "minecraft:block.stone.break" &&
                s.source == SoundSource::Blocks &&
                std::abs(s.pos.x - 4.0) < 1e-6 &&
                std::abs(s.pos.y - 65.0) < 1e-6 &&
                std::abs(s.pos.z - 4.0) < 1e-6 &&
                std::abs(s.volume - 0.8f) < 1e-5f &&
                std::abs(s.pitch - 1.25f) < 1e-5f,
            "/playsound observer received exact sound, category, pos, volume, pitch");
  }
  world.observers().soundObserver = {};

  // --- 8. /setworldspawn ---
  Pos spawnPos{};
  float spawnAngle = -1.0f;
  ctx.setWorldSpawn = [&](Pos p, float angle) {
    spawnPos = p;
    spawnAngle = angle;
  };
  require(run("setworldspawn 12 70 -8 45.0") == 1 &&
              has(adminSrc, "commands.setworldspawn.success"),
          "/setworldspawn with pos and angle");
  require(spawnPos == (Pos{12, 70, -8}) && std::abs(spawnAngle - 45.0f) < 1e-4f &&
              world.worldSpawn == (Pos{12, 70, -8}),
          "/setworldspawn updated worldSpawn and invoked ctx.setWorldSpawn");

  // --- 9. /defaultgamemode ---
  int defaultGm = -1;
  ctx.setDefaultGameMode = [&](int m) { defaultGm = m; };
  require(run("defaultgamemode adventure") == 1 &&
              defaultGm == static_cast<int>(GameMode::Adventure) &&
              has(adminSrc, "commands.defaultgamemode.success"),
          "/defaultgamemode invoked ctx.setDefaultGameMode");

  // --- 10. /help ---
  {
    const int listed = run("help");
    require(listed >= 30, "/help lists all registered vanilla commands");
    auto hasHelpPrefix = [&](const std::string &prefix) {
      for (const auto &m : adminSrc.messages) {
        if (m.key.rfind(prefix, 0) == 0)
          return true;
      }
      return false;
    };
    require(hasHelpPrefix("/setblock ") && hasHelpPrefix("/execute ") &&
                hasHelpPrefix("/teleport "),
            "/help output includes setblock, execute, and teleport");
    require(run("help setblock") >= 1 && hasHelpPrefix("/setblock "),
            "/help setblock shows setblock usage");
    require(run("help nonexistent_command_xyz") == 0 &&
                has(adminSrc, "commands.help.failed"),
            "/help unknown command fails");
  }
}

void testEntityInventoryMessagingAndExecuteCommands() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  ServerWorldSet worldSet;
  auto owLevel = std::make_unique<DimensionLevel>();
  owLevel->stem.id = "minecraft:overworld";
  owLevel->world = std::make_unique<World>(overworldDimensionType(), 1000000,
                                           "minecraft:overworld");
  auto netherLevel = std::make_unique<DimensionLevel>();
  netherLevel->stem.id = "minecraft:the_nether";
  netherLevel->world = std::make_unique<World>(netherDimensionType(), 1000000,
                                               "minecraft:the_nether");

  World &world = *owLevel->world;
  World &nether = *netherLevel->world;
  worldSet.levels().push_back(std::move(owLevel));
  worldSet.levels().push_back(std::move(netherLevel));

  for (int cx = -1; cx <= 2; ++cx) {
    for (int cz = -1; cz <= 2; ++cz) {
      world.loadChunk(cx, cz);
      nether.loadChunk(cx, cz);
    }
  }

  auto p1 = std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "Alice");
  auto p2 = std::make_shared<ServerPlayer>(world, Vec3{8.0, 64.0, 0.0}, "Bob");
  world.addEntity(p1);
  world.addEntity(p2);

  auto cow1 = createEntityById(world, "minecraft:cow", Vec3{3.0, 64.0, 0.0});
  auto cow2 = createEntityById(world, "minecraft:cow", Vec3{6.0, 64.0, 0.0});
  auto pig1 = createEntityById(world, "minecraft:pig", Vec3{4.0, 65.0, 2.0});
  auto pig2 = createEntityById(world, "minecraft:pig", Vec3{12.0, 66.0, -3.0});
  auto sheep = createEntityById(world, "minecraft:sheep", Vec3{2.0, 64.0, 5.0});
  world.addEntity(cow1);
  world.addEntity(cow2);
  world.addEntity(pig1);
  world.addEntity(pig2);
  world.addEntity(sheep);

  Context ctx;
  ctx.world = &world;
  ctx.worlds = &worldSet;

  Source src;
  src.permissionLevel = 2;
  src.name = "Alice";
  src.world = &world;
  src.entity = p1.get();
  src.position = p1->position;

  auto run = [&](const std::string &line) {
    src.messages.clear();
    return dispatcher.run(line, src, ctx);
  };

  // --- 1. /teleport & /tp ---
  require(run("teleport 2.5 70.0 -1.5") == 1 &&
              std::abs(p1->position.x - 2.5) < 1e-6 &&
              std::abs(p1->position.y - 70.0) < 1e-6 &&
              std::abs(p1->position.z - (-1.5)) < 1e-6,
          "/teleport self to absolute coords");
  src.position = p1->position;
  require(run("tp ~1 ~-6 ~0.5") == 1 &&
              std::abs(p1->position.x - 3.5) < 1e-6 &&
              std::abs(p1->position.y - 64.0) < 1e-6 &&
              std::abs(p1->position.z - (-1.0)) < 1e-6,
          "/tp redirect self with relative ~ coords");
  src.position = p1->position;
  src.yaw = 0.0f;
  src.pitch = 0.0f;
  require(run("tp ^ ^1 ^2") == 1 &&
              std::abs(p1->position.x - 3.5) < 1e-4 &&
              std::abs(p1->position.y - 65.0) < 1e-4 &&
              std::abs(p1->position.z - 1.0) < 1e-4,
          "/tp self with local ^ coords");
  require(run("teleport @e[type=minecraft:sheep] 5.0 64.0 5.0 90.0 15.0") == 1 &&
              std::abs(sheep->position.x - 5.0) < 1e-6 &&
              std::abs(sheep->yaw - 90.0f) < 1e-4f &&
              std::abs(sheep->pitch - 15.0f) < 1e-4f,
          "/teleport entity selector with explicit yaw/pitch");
  // entity to entity
  require(run("tp @e[type=minecraft:sheep] Bob") == 1 &&
              std::abs(sheep->position.x - p2->position.x) < 1e-6 &&
              std::abs(sheep->position.z - p2->position.z) < 1e-6,
          "/tp entity to entity");
  // facing <pos>
  require(run("teleport @e[type=minecraft:sheep] 0.0 64.0 0.0 facing 10.0 64.0 0.0") == 1 &&
              std::abs(sheep->yaw - (-90.0f)) < 1e-3f &&
              std::abs(sheep->pitch) < 1e-3f,
          "/teleport facing <pos> computes yaw/pitch toward +X");
  // facing entity <target> eyes
  p2->setPos({0.0, 64.0, 10.0});
  require(run("teleport @e[type=minecraft:sheep] 0.0 64.0 0.0 facing entity Bob eyes") == 1 &&
              std::abs(sheep->yaw) < 1e-3f && sheep->pitch < -1.0f,
          "/teleport facing entity <target> eyes aims upward toward Bob's eyes");
  // Relative coordinates keep velocity per axis, independently of rotation.
  sheep->setDeltaMovement(0.25, 0.1, 0.5);
  require(run("tp @e[type=sheep] ~1 ~3 8.5") == 1 &&
              sheep->deltaMovement.x == 0.25 && sheep->deltaMovement.y == 0.0 &&
              sheep->deltaMovement.z == 0.0,
          "/tp mixed coordinates preserve only relative X after landing");
  sheep->setDeltaMovement(0.25, 0.1, 0.5);
  require(run("tp @e[type=sheep] ^ ^1 ^2") == 1 &&
              sheep->deltaMovement.x == 0.25 && sheep->deltaMovement.y == 0.0 &&
              sheep->deltaMovement.z == 0.5,
          "/tp local coordinates keep horizontal velocity");
  require(run("tp @e[type=sheep] Bob") == 1 &&
              sheep->deltaMovement.lengthSqr() == 0.0,
          "/tp entity destination resets velocity");

  sheep->setSharedFlag(Entity::kFlagFallFlying, true);
  sheep->setDeltaMovement(0.25, 0.1, 0.5);
  require(run("tp @e[type=sheep] 1.0 ~ 2.0") == 1 &&
              sheep->deltaMovement.x == 0.0 && sheep->deltaMovement.y == 0.1 &&
              sheep->deltaMovement.z == 0.0,
          "/tp gliding keeps relative vertical motion only");
  sheep->setSharedFlag(Entity::kFlagFallFlying, false);

  // ctx.teleportEntity hook invocation
  int hookCalls = 0;
  Vec3 hookPos{};
  float hookYaw = 0.0f;
  SwizzleMask hookDelta;
  ctx.teleportEntity = [&](Entity &ent, World &, Vec3 pos, float yaw, float pitch,
                           SwizzleMask relativeDelta) {
    hookDelta = relativeDelta;
    ++hookCalls;
    hookPos = pos;
    hookYaw = yaw;
    ent.setPos(pos);
    ent.yaw = yaw;
    ent.pitch = pitch;
  };
  require(run("tp @e[type=minecraft:sheep] 1.0 64.0 1.0 45.0 0.0") == 1 &&
              hookCalls == 1 && std::abs(hookPos.x - 1.0) < 1e-6 &&
              std::abs(hookYaw - 45.0f) < 1e-4f,
          "/tp invokes ctx.teleportEntity hook");
  sheep->setDeltaMovement(0.25, 0.1, 0.5);
  require(run("tp @e[type=sheep] 1.0 64.0 ~1") == 1 &&
              hookDelta.mask == SwizzleMask::kZ && sheep->deltaMovement.x == 0.0 &&
              sheep->deltaMovement.z == 0.5,
          "/tp passes relative Z to the server");
  ctx.teleportEntity = {};

  auto thrown = std::make_shared<ItemEntity>(
      world, Vec3{3.0, 67.0, 1.0}, itemStack("minecraft:cod", 1), Vec3{});
  thrown->setTarget(p2->uuid);
  world.addEntity(thrown);
  const char *origin = "execute as @e[type=item] on origin run tag @s add origin_test";
  require(run(origin) == 0, "pickup target alone is not the item origin");
  thrown->setThrower(p1.get());
  require(run(origin) == 1 && run("execute if entity @a[name=Alice,tag=origin_test]") == 1,
          "item origin follows Thrower even when Owner differs");
  auto remote = createEntityById(nether, "minecraft:cow", Vec3{3.0, 64.0, 0.0});
  nether.addEntity(remote);
  thrown->setThrower(remote.get());
  require(run(origin) == 1, "item origin can be in another dimension");
  remote->discard();
  require(run(origin) == 0, "removed item thrower is not an origin");
  thrown->discard();

  // --- 2. /damage ---
  auto *cowLiving = dynamic_cast<LivingEntity *>(cow1.get());
  require(cowLiving != nullptr, "cow1 is LivingEntity");
  const float initialCowHp = cowLiving->health();
  require(run("damage @n[type=minecraft:cow] 3.5 minecraft:player_attack by Alice") == 1 &&
              has(src, "commands.damage.success") &&
              cowLiving->health() < initialCowHp &&
              std::abs(cowLiving->health() - (initialCowHp - 3.5f)) < 1e-4f,
          "/damage with type and by attacker reduces mob health");
  // /damage at <pos> (on cow2)
  auto *cow2Living = dynamic_cast<LivingEntity *>(cow2.get());
  const float cow2Hp = cow2Living->health();
  require(run("damage @n[type=minecraft:cow,sort=furthest] 2.0 minecraft:generic at 0 64 0") == 1 &&
              std::abs(cow2Living->health() - (cow2Hp - 2.0f)) < 1e-4f,
          "/damage at <pos> reduces target health");

  // --- 3. /kill ---
  require(run("kill @e[type=minecraft:cow]") == 2 &&
              !cow1->isAlive() && !cow2->isAlive() &&
              !cow1->isRemoved() && !cow2->isRemoved() &&
              pig1->isAlive() && sheep->isAlive(),
          "/kill starts the normal death sequence only for selected cows");
  for (int gt = 1; gt <= 20; ++gt) {
    cowLiving->tick(world);
    cow2Living->tick(world);
    require(cow1->isRemoved() == (gt == 20) && cow2->isRemoved() == (gt == 20),
            "/kill removes living targets on death tick 20");
  }
  auto stand = createEntityById(world, "minecraft:armor_stand", Vec3{0, 64, 0});
  world.addEntity(stand);
  require(run("kill @e[type=minecraft:armor_stand]") == 1 && stand->isRemoved(),
          "/kill removes armor stands immediately");
  // Default /kill kills self
  auto tempVictim = createEntityById(world, "minecraft:sheep", Vec3{0.0, 64.0, 0.0});
  world.addEntity(tempVictim);
  {
    Source victimSrc = src.withEntity(tempVictim.get());
    require(dispatcher.run("kill", victimSrc, ctx) == 1 &&
                !tempVictim->isAlive() && !tempVictim->isRemoved(),
            "/kill with no args kills source entity");
  }

  // --- 4. /give ---
  std::vector<ItemStack> pickedItems;
  p2->onItemPickup = [&](const ItemStack &st) {
    pickedItems.push_back(st);
    return st.count;
  };
  require(run("give Bob minecraft:diamond 5") == 1 &&
              pickedItems.size() == 1 &&
              pickedItems.front().is("minecraft:diamond") &&
              pickedItems.front().count == 5,
          "/give delivers stack to player via onItemPickup");
  // Overflow / no-pickup drops ItemEntity into world
  p2->onItemPickup = {};
  const std::size_t beforeGiveDrop = world.entities.size();
  require(run("give @a[name=Bob] minecraft:emerald 3") == 1 &&
              world.entities.size() == beforeGiveDrop + 1,
          "/give drops ItemEntity when onItemPickup does not absorb");
  auto *dropped = dynamic_cast<ItemEntity *>(world.entities.back().get());
  require(dropped != nullptr && dropped->item.is("minecraft:emerald") &&
              dropped->item.count == 3,
          "/give spawned ItemEntity with exact item and count");

  // --- 5. /clear ---
  p1->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:iron_ingot", 10));
  p1->setItemSlot(EquipmentSlot::OffHand, itemStack("minecraft:gold_ingot", 4));
  // dry run maxCount=0 counts without removing
  require(run("clear Alice minecraft:iron_ingot 0") == 10 &&
              has(src, "commands.clear.test.single") &&
              p1->getItemBySlot(EquipmentSlot::MainHand).count == 10,
          "/clear maxCount=0 dry-runs and preserves stack");
  // maxCount>0 removes partial count
  require(run("clear Alice minecraft:iron_ingot 4") == 4 &&
              has(src, "commands.clear.success.single") &&
              p1->getItemBySlot(EquipmentSlot::MainHand).count == 6,
          "/clear maxCount=4 removes exact count");
  // wildcard * clears all remaining slots
  require(run("clear Alice *") == 10 &&
              p1->getItemBySlot(EquipmentSlot::MainHand).empty() &&
              p1->getItemBySlot(EquipmentSlot::OffHand).empty(),
          "/clear * removes all remaining items");

  // --- 6. /experience & /xp ---
  require(run("experience set Bob 0 levels") == 1, "reset Bob levels");
  require(run("experience set Bob 0 points") == 1, "reset Bob points");
  require(run("experience add Bob 10 points") == 1,
          "/experience add points");
  require(run("xp query Bob levels") == 1 &&
              has(src, "commands.experience.query.levels"),
          "/xp query levels after adding 10 points (level 1, 3 pts)");
  require(run("xp query Bob points") == 3 &&
              has(src, "commands.experience.query.points"),
          "/xp query points returns 3");
  require(run("xp add Bob 4 levels") == 1 && p2->experienceLevel == 5,
          "/xp add levels");
  require(run("experience set Bob 2 levels") == 1 && p2->experienceLevel == 2,
          "/experience set levels");
  require(run("experience set Bob 5 points") == 1 &&
              run("xp query Bob points") == 5,
          "/experience set points");
  require(run("experience set Bob 99999 points") == 0 &&
              has(src, "commands.experience.set.points.invalid"),
          "/experience set points >= needed fails");

  // --- 7. /tag ---
  require(run("tag @e[type=minecraft:sheep] add boss") == 1 &&
              has(src, "commands.tag.add.success.single"),
          "/tag add boss");
  require(run("tag @e[tag=boss] list") == 1 &&
              has(src, "commands.tag.list.single.success"),
          "@e[tag=boss] matches after /tag add");
  require(run("tag @e[tag=boss] remove boss") == 1 &&
              has(src, "commands.tag.remove.success.single"),
          "/tag remove boss");
  require(run("tag @e[tag=boss] list") == 0 &&
              has(src, "argument.entity.notfound.entity"),
          "@e[tag=boss] stops matching after /tag remove");

  // --- 8. /ride ---
  require(run("ride @n[type=minecraft:sheep] mount @n[type=minecraft:pig]") == 1 &&
              has(src, "commands.ride.mount.success") &&
              sheep->getVehicle().get() == pig1.get(),
          "/ride mount attaches passenger to vehicle");
  require(run("ride @n[type=minecraft:sheep] dismount") == 1 &&
              has(src, "commands.ride.dismount.success") &&
              sheep->getVehicle() == nullptr,
          "/ride dismount detaches passenger");
  // Reject self-mount and player-as-vehicle
  require(run("ride @n[type=minecraft:sheep] mount @n[type=minecraft:sheep]") == 0 &&
              has(src, "commands.ride.mount.failure.loop"),
          "/ride rejects self-mount");
  require(run("ride @n[type=minecraft:sheep] mount Bob") == 0 &&
              has(src, "commands.ride.mount.failure.cant_ride_players"),
          "/ride rejects player-as-vehicle");

  // --- 9. /say ---
  std::string chatOut;
  ctx.broadcastChat = [&](std::string_view msg) { chatOut = std::string(msg); };
  require(run("say hello world 123") == 1 && chatOut == "[Alice] hello world 123" &&
              has(src, "chat.type.announcement"),
          "/say broadcasts [SenderName] message");
  ctx.broadcastChat = {};

  // --- 10. /list & /list uuids ---
  require(run("list") == 2 && has(src, "commands.list.players") &&
              find(src, "commands.list.players").args[0] == "2" &&
              find(src, "commands.list.players").args[2].find("Alice") !=
                  std::string::npos &&
              find(src, "commands.list.players").args[2].find("Bob") !=
                  std::string::npos,
          "/list reports online players");
  require(run("list uuids") == 2 &&
              find(src, "commands.list.players").args[2].find('(') !=
                  std::string::npos,
          "/list uuids includes player UUIDs");

  // --- 11. /execute ---
  // 11a. as @e[type=pig] at @s run setblock ~ ~-1 ~ gold_block
  require(run("execute as @e[type=minecraft:pig] at @s run setblock ~ ~-1 ~ minecraft:gold_block") == 2,
          "/execute as @e[type=pig] at @s forks for both pigs");
  require(world.getBlock({4, 64, 2}).is(Blocks::GOLD_BLOCK) &&
              world.getBlock({12, 65, -3}).is(Blocks::GOLD_BLOCK),
          "each pig placed gold_block under its own position");

  // 11b. positioned + align xyz
  require(run("execute positioned 10.75 70.9 10.25 align xyz run setblock ~ ~ ~ minecraft:diamond_block") == 1 &&
              world.getBlock({10, 70, 10}).is(Blocks::DIAMOND_BLOCK),
          "/execute positioned + align xyz floors to (10, 70, 10)");

  // 11c. anchored eyes positioned ^ ^ ^2 (yaw=0 -> +Z, y = pos.y + eyeHeight)
  p1->setPos({0.0, 64.0, 0.0});
  p1->yaw = 0.0f;
  p1->pitch = 0.0f;
  src.position = p1->position;
  src.yaw = 0.0f;
  src.pitch = 0.0f;
  const int expectedEyeY = static_cast<int>(std::floor(64.0 + p1->eyeHeight()));
  require(run("execute anchored eyes positioned ^ ^ ^2 run setblock ~ ~ ~ minecraft:emerald_block") == 1 &&
              world.getBlock({0, expectedEyeY, 2}).is(Blocks::EMERALD_BLOCK),
          "/execute anchored eyes positioned ^ ^ ^2 uses eye height");

  // 11d. rotated 90 0 positioned ^ ^ ^3 (yaw=90 -> -X)
  require(run("execute positioned 5.0 68.0 5.0 rotated 90 0 positioned ^ ^ ^3 run setblock ~ ~ ~ minecraft:iron_block") == 1 &&
              world.getBlock({2, 68, 5}).is(Blocks::IRON_BLOCK),
          "/execute rotated 90 0 positioned ^ ^ ^3 moves -3 along X");

  // 11e. facing 10 64 0 positioned ^ ^ ^2 (from 0,64,0 toward 10,64,0 -> +X)
  require(run("execute positioned 0.0 64.0 0.0 facing 10.0 64.0 0.0 positioned ^ ^ ^2 run setblock ~ ~ ~ minecraft:lapis_block") == 1 &&
              world.getBlock({2, 64, 0}).is(Blocks::LAPIS_BLOCK),
          "/execute facing <pos> positioned ^ ^ ^2 moves +2 along X");

  // 11f. if block / unless block + bare conditional
  require(run("execute if block 10 70 10 minecraft:diamond_block run setblock 10 71 10 minecraft:torch") == 1 &&
              world.getBlock({10, 71, 10}).is(Blocks::TORCH),
          "/execute if block succeeds when matched");
  require(run("execute unless block 10 70 10 minecraft:diamond_block run setblock 10 72 10 minecraft:stone") == 0 &&
              world.getBlock({10, 72, 10}).isAir(),
          "/execute unless block skips when matched");
  require(run("execute if block 10 70 10 minecraft:diamond_block") == 1 &&
              has(src, "commands.execute.conditional.pass"),
          "bare /execute if block returns 1 on pass");
  require(run("execute if block 10 70 10 minecraft:dirt") == 0 &&
              has(src, "commands.execute.conditional.fail"),
          "bare /execute if block returns 0 on fail");

  // 11g. if blocks all / masked
  require(run("setblock 1 75 1 minecraft:stone") == 1 &&
              run("setblock 1 75 2 minecraft:air") >= 0 &&
              run("setblock 5 75 1 minecraft:stone") == 1 &&
              run("setblock 5 75 2 minecraft:cobblestone") == 1,
          "setup blocks for if blocks");
  require(run("execute if blocks 1 75 1 1 75 2 5 75 1 all") == 0,
          "/execute if blocks all fails when air vs cobblestone differs");
  require(run("execute if blocks 1 75 1 1 75 2 5 75 1 masked run setblock 5 76 1 minecraft:gold_block") == 1 &&
              world.getBlock({5, 76, 1}).is(Blocks::GOLD_BLOCK),
          "/execute if blocks masked ignores source air and runs");

  // 11h. if entity / unless entity
  pig1->commandTags.insert("boss");
  require(run("execute if entity @e[tag=boss] run setblock 4 68 2 minecraft:redstone_block") == 1 &&
              world.getBlock({4, 68, 2}).is(Blocks::REDSTONE_BLOCK),
          "/execute if entity matches @e[tag=boss]");
  require(run("execute unless entity @e[tag=boss] run setblock 4 69 2 minecraft:redstone_block") == 0 &&
              world.getBlock({4, 69, 2}).isAir(),
          "/execute unless entity skips when @e[tag=boss] exists");

  // 11i. if loaded
  require(run("execute if loaded 0 64 0") == 1,
          "/execute if loaded passes on loaded chunk");
  require(run("execute if loaded 1000 64 1000") == 0,
          "/execute if loaded fails on unloaded chunk");

  // 11j. if dimension & in <dim>
  require(run("execute if dimension minecraft:overworld") == 1 &&
              run("execute unless dimension minecraft:the_nether") == 1,
          "/execute if/unless dimension");
  require(run("execute in minecraft:the_nether run setblock 3 64 3 minecraft:netherrack") == 1 &&
              nether.getBlock({3, 64, 3}).is(Blocks::NETHERRACK) &&
              world.getBlock({3, 64, 3}).isAir(),
          "/execute in minecraft:the_nether executes in nether world");
}

void testMigratedCommandsWithRealSelectors() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  World world;
  world.loadChunk(0, 0);

  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "Alice");
  alice->creative = true;
  world.addEntity(alice);

  auto cow = createEntityById(world, "minecraft:cow", Vec3{3.0, 64.0, 0.0});
  world.addEntity(cow);

  Context ctx;
  ctx.world = &world;
  Source src;
  src.permissionLevel = 2;
  src.name = "Console";
  src.world = &world;
  src.position = {4.0, 64.0, 4.0};

  // /gamemode survival @a[name=Alice]
  require(dispatcher.run("gamemode survival @a[name=Alice]", src, ctx) == 1 &&
              !alice->creative && !alice->isSpectator() && !alice->adventure &&
              alice->mayBuild,
          "/gamemode survival @a[name=Alice] resolved selector cleanly");

  // /summon minecraft:pig ~1 ~ ~ {NoAI:1b}
  src.messages.clear();
  require(dispatcher.run("summon minecraft:pig ~1 ~ ~ {NoAI:1b}", src, ctx) == 1 &&
              has(src, "commands.summon.success"),
          "/summon minecraft:pig ~1 ~ ~ {NoAI:1b} succeeded");
  Mob *summonedPig = nullptr;
  for (const auto &ent : world.entities) {
    if (ent && ent->typeName() == "minecraft:pig") {
      summonedPig = dynamic_cast<Mob *>(ent.get());
      break;
    }
  }
  require(summonedPig != nullptr &&
              std::abs(summonedPig->position.x - 5.0) < 1e-6 &&
              std::abs(summonedPig->position.y - 64.0) < 1e-6 &&
              std::abs(summonedPig->position.z - 4.0) < 1e-6 &&
              summonedPig->isNoAi(),
          "/summon placed pig at ~1 ~ ~ with NoAI=true");

  // /effect give @e[type=minecraft:cow] minecraft:speed 10 1 true
  src.messages.clear();
  require(dispatcher.run("effect give @e[type=minecraft:cow] minecraft:speed 10 1 true",
                         src, ctx) == 1 &&
              has(src, "commands.effect.give.success.single"),
          "/effect give on @e[type=minecraft:cow]");
  auto *cowLiving = dynamic_cast<LivingEntity *>(cow.get());
  require(cowLiving != nullptr, "cow is LivingEntity");
  const auto *eff = cowLiving->getEffect(MobEffectId::Speed);
  require(eff != nullptr && eff->duration == 200 && eff->amplifier == 1 &&
              !eff->visible,
          "/effect give applied speed for 200 ticks, amp 1, hideParticles=true");
}

void testTrack5cP0Fixes() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  // --- S5C-P0-1: /execute in <dimension> coordinate scaling ---
  {
    ServerWorldSet worldSet;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem.id = "minecraft:overworld";
    owLevel->world = std::make_unique<World>(overworldDimensionType(), 1000000,
                                             "minecraft:overworld");
    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem.id = "minecraft:the_nether";
    netherLevel->world = std::make_unique<World>(netherDimensionType(), 1000000,
                                                 "minecraft:the_nether");
    auto endLevel = std::make_unique<DimensionLevel>();
    endLevel->stem.id = "minecraft:the_end";
    endLevel->world = std::make_unique<World>(endDimensionType(), 1000000,
                                              "minecraft:the_end");

    World &overworld = *owLevel->world;
    World &nether = *netherLevel->world;
    World &theEnd = *endLevel->world;
    worldSet.levels().push_back(std::move(owLevel));
    worldSet.levels().push_back(std::move(netherLevel));
    worldSet.levels().push_back(std::move(endLevel));

    for (int cx = -1; cx <= 8; ++cx) {
      for (int cz = -1; cz <= 8; ++cz) {
        overworld.loadChunk(cx, cz);
        nether.loadChunk(cx, cz);
        theEnd.loadChunk(cx, cz);
      }
    }

    Context ctx;
    ctx.world = &overworld;
    ctx.worlds = &worldSet;

    Source src;
    src.permissionLevel = 2;
    src.name = "Tester";
    src.world = &overworld;
    src.position = {80.0, 70.0, 16.0};

    // Overworld (1.0) -> Nether (8.0): divides X/Z by 8, leaves Y unchanged (10, 70, 2)
    require(dispatcher.run(
                "execute in minecraft:the_nether run setblock ~ ~ ~ minecraft:netherrack",
                src, ctx) == 1,
            "S5C-P0-1: /execute in nether executes");
    require(nether.getBlock({10, 70, 2}).is(Blocks::NETHERRACK) &&
                nether.getBlock({80, 70, 16}).isAir(),
            "S5C-P0-1: Overworld->Nether scales X/Z by 1/8 and preserves Y");

    // Nether (8.0) -> Overworld (1.0): multiplies X/Z by 8, leaves Y unchanged (24, 65, 32)
    Source netherSrc = src;
    netherSrc.world = &nether;
    netherSrc.position = {3.0, 65.0, 4.0};
    require(dispatcher.run(
                "execute in minecraft:overworld run setblock ~ ~ ~ minecraft:gold_block",
                netherSrc, ctx) == 1,
            "S5C-P0-1: /execute in overworld from nether executes");
    require(overworld.getBlock({24, 65, 32}).is(Blocks::GOLD_BLOCK) &&
                overworld.getBlock({3, 65, 4}).isAir(),
            "S5C-P0-1: Nether->Overworld scales X/Z by 8 and preserves Y");

    // Same dimension (Overworld -> Overworld): NO scaling
    Source sameSrc = src;
    sameSrc.world = &overworld;
    sameSrc.position = {16.0, 64.0, 16.0};
    require(dispatcher.run(
                "execute in minecraft:overworld run setblock ~ ~ ~ minecraft:diamond_block",
                sameSrc, ctx) == 1,
            "S5C-P0-1: same dimension executes");
    require(overworld.getBlock({16, 64, 16}).is(Blocks::DIAMOND_BLOCK),
            "S5C-P0-1: same dimension does not scale position");

    // Overworld (1.0) -> End (1.0): scale is 1.0, X/Z unchanged
    require(dispatcher.run(
                "execute in minecraft:the_end run setblock ~ ~ ~ minecraft:end_stone",
                sameSrc, ctx) == 1 &&
                theEnd.getBlock({16, 64, 16}).is(Blocks::END_STONE),
            "S5C-P0-1: Overworld->End (scale 1.0) keeps X/Z");

    // Null old world: withWorld does NOT scale
    Source nullWorldSrc;
    nullWorldSrc.world = nullptr;
    nullWorldSrc.position = {80.0, 70.0, 16.0};
    Source switched = nullWorldSrc.withWorld(&nether);
    require(switched.world == &nether &&
                std::abs(switched.position.x - 80.0) < 1e-9 &&
                std::abs(switched.position.y - 70.0) < 1e-9 &&
                std::abs(switched.position.z - 16.0) < 1e-9,
            "S5C-P0-1: withWorld with null old world does not scale");
  }

  // --- S5C-P0-2: /execute as gamemode target leakage ---
  {
    World world;
    world.loadChunk(0, 0);

    auto alice =
        std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "Alice");
    auto bob =
        std::make_shared<ServerPlayer>(world, Vec3{4.0, 64.0, 0.0}, "Bob");
    auto pig = createEntityById(world, "minecraft:pig", Vec3{2.0, 64.0, 0.0});
    alice->creative = false;
    bob->creative = false;
    world.addEntity(alice);
    world.addEntity(bob);
    world.addEntity(pig);

    int aliceCallbackCalls = 0;
    std::vector<std::pair<std::string, int>> playerHookCalls;

    Context ctx;
    ctx.world = &world;
    ctx.setPlayerGameMode = [&](std::string_view target, int mode) -> int {
      playerHookCalls.emplace_back(std::string(target), mode);
      return 1;
    };

    Source aliceSrc;
    aliceSrc.permissionLevel = 2;
    aliceSrc.name = "Alice";
    aliceSrc.world = &world;
    aliceSrc.entity = alice.get();
    aliceSrc.setGameMode = [&](int) { ++aliceCallbackCalls; };

    // Source::withEntity updates name and clears issuer's setGameMode closure
    Source bobSrc = aliceSrc.withEntity(bob.get());
    require(bobSrc.entity == bob.get() && bobSrc.name == "Bob" &&
                !bobSrc.setGameMode,
            "S5C-P0-2: withEntity updates name to Bob and clears setGameMode");

    // /execute as Bob run gamemode creative must update Bob, NOT Alice!
    require(dispatcher.run("execute as Bob run gamemode creative", aliceSrc,
                           ctx) == 1,
            "S5C-P0-2: /execute as Bob run gamemode creative succeeds");
    require(bob->creative && !alice->creative,
            "S5C-P0-2: Bob is creative while Alice stays survival");
    require(aliceCallbackCalls == 0,
            "S5C-P0-2: Alice's setGameMode closure was NOT invoked");
    require(playerHookCalls.size() == 1 && playerHookCalls[0].first == "Bob" &&
                playerHookCalls[0].second == 1,
            "S5C-P0-2: ctx.setPlayerGameMode routed to Bob");

    // Without ctx.setPlayerGameMode: still must NOT leak to Alice's setGameMode
    bob->creative = false;
    Context noHookCtx;
    noHookCtx.world = &world;
    require(dispatcher.run("execute as Bob run gamemode creative", aliceSrc,
                           noHookCtx) == 1,
            "S5C-P0-2: /execute as Bob without hook updates Bob directly");
    require(bob->creative && !alice->creative && aliceCallbackCalls == 0,
            "S5C-P0-2: Alice untouched when ctx.setPlayerGameMode is unset");

    // /execute as <non-player> run gamemode creative must fail and NOT touch Alice
    require(dispatcher.run("execute as @e[type=minecraft:pig,limit=1] run gamemode creative",
                           aliceSrc, noHookCtx) == 0,
            "S5C-P0-2: /execute as pig run gamemode creative fails");
    require(!alice->creative && aliceCallbackCalls == 0,
            "S5C-P0-2: pig execution does not leak gamemode to Alice");

    // /execute as @s run gamemode creative preserves self entity
    require(dispatcher.run("execute as @s run gamemode creative", aliceSrc,
                           noHookCtx) == 1,
            "S5C-P0-2: /execute as @s run gamemode creative updates self");
    require(alice->creative && aliceCallbackCalls == 1,
            "S5C-P0-2: same-entity withEntity preserves self setGameMode");
  }

  // --- S5C-P0-3: Global max_command_forks & max_command_sequence_length ---
  {
    World world;
    world.loadChunk(0, 0);
    for (int i = 0; i < 6; ++i) {
      auto pig = createEntityById(world, "minecraft:pig",
                                  Vec3{static_cast<double>(i), 64.0, 0.0});
      world.addEntity(pig);
    }

    WorldGameRules rules;
    Context ctx;
    ctx.world = &world;
    ctx.gameRules = &rules;

    Source src;
    src.permissionLevel = 2;
    src.name = "Admin";
    src.world = &world;

    require(dispatcher.run("scoreboard objectives add cnt dummy", src, ctx) == 1,
            "S5C-P0-3: create cnt objective");

    // Single-stage fork exceeding max_command_forks aborts with command.forkLimit
    // (must NOT silently truncate to 4 and run 4 leaves!)
    rules.maxCommandForks = 4;
    rules.maxCommandChainLength = 65536;
    dispatcher.run("scoreboard players set #f cnt 0", src, ctx);
    src.messages.clear();
    require(dispatcher.run(
                "execute as @e[type=minecraft:pig] run scoreboard players add #f cnt 1",
                src, ctx) == 0,
            "S5C-P0-3: 6 forks with max_command_forks=4 aborts");
    require(has(src, "command.forkLimit") &&
                world.scoreboard().getPlayerScoreInfo("#f", "cnt")->value == 0,
            "S5C-P0-3: reports command.forkLimit and executes 0 leaf commands");

    // Multi-stage combined forks: 3 * 3 = 9 >= 8 aborts even though each stage is 3
    rules.maxCommandForks = 8;
    src.messages.clear();
    require(dispatcher.run(
                "execute as @e[type=minecraft:pig,limit=3] as @e[type=minecraft:pig,limit=3] run scoreboard players add #f cnt 1",
                src, ctx) == 0,
            "S5C-P0-3: combined 3x3=9 forks with max_command_forks=8 aborts");
    require(has(src, "command.forkLimit") &&
                world.scoreboard().getPlayerScoreInfo("#f", "cnt")->value == 0,
            "S5C-P0-3: combined fork overflow reports command.forkLimit and runs 0 leaves");

    // Below fork limit (3 < 8): executes all 3 (add returns new score 1+2+3=6)
    src.messages.clear();
    require(dispatcher.run(
                "execute as @e[type=minecraft:pig,limit=3] run scoreboard players add #f cnt 1",
                src, ctx) == 6 &&
                world.scoreboard().getPlayerScoreInfo("#f", "cnt")->value == 3,
            "S5C-P0-3: 3 forks under limit 8 all run");

    // max_command_sequence_length caps leaf executions across forks cleanly
    rules.maxCommandForks = 64;
    rules.maxCommandChainLength = 3;
    dispatcher.run("scoreboard players set #seq cnt 0", src, ctx);
    dispatcher.run(
        "execute as @e[type=minecraft:pig] run scoreboard players add #seq cnt 1",
        src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#seq", "cnt")->value == 3,
            "S5C-P0-3: max_command_sequence_length=3 stops after 3 forked leaves");

    // Subsequent top-level call on the same Source gets a fresh budget
    require(dispatcher.run("scoreboard players add #seq cnt 10", src, ctx) == 13,
            "S5C-P0-3: fresh top-level command resets ExecutionBudget");

    // max_command_sequence_length caps lines inside /function (1 for /function + 3 lines)
    world.registerFunction("test:budget_ten", {
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                                  "scoreboard players add #fn cnt 1",
                                              });
    rules.maxCommandChainLength = 4;
    dispatcher.run("scoreboard players set #fn cnt 0", src, ctx);
    dispatcher.run("function test:budget_ten", src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#fn", "cnt")->value == 3,
            "S5C-P0-3: function stops once shared ExecutionBudget hits 0");

    // B2-R2: Plain `/return run` is a CustomModifierExecutor and must NOT be
    // blocked by low max_command_forks=1, while regular `/execute as` still is.
    rules.maxCommandChainLength = 65536;
    rules.maxCommandForks = 1;
    dispatcher.run("scoreboard players set #rr cnt 0", src, ctx);
    src.messages.clear();
    require(dispatcher.run("return run scoreboard players add #rr cnt 7", src,
                           ctx) == 7 &&
                !has(src, "command.forkLimit") &&
                world.scoreboard().getPlayerScoreInfo("#rr", "cnt")->value == 7,
            "B2-R2: plain /return run succeeds even when max_command_forks=1");
    src.messages.clear();
    require(dispatcher.run(
                "execute as @e[type=minecraft:pig,limit=1] run scoreboard players add #rr cnt 1",
                src, ctx) == 0 &&
                has(src, "command.forkLimit") &&
                world.scoreboard().getPlayerScoreInfo("#rr", "cnt")->value == 7,
            "B2-R2: regular /execute modifier still hits max_command_forks=1");

    // B2-R3 + S5C-P0-3: Mid-function `gamerule max_command_forks 1` must NOT
    // apply until the next top-level command execution (Commands.java:394-410).
    rules.maxCommandForks = 64;
    world.registerFunction(
        "test:mid_change_forks",
        {"gamerule max_command_forks 1",
         "execute as @e[type=minecraft:pig,limit=3] run scoreboard players add #mf cnt 1"});
    dispatcher.run("scoreboard players set #mf cnt 0", src, ctx);
    src.messages.clear();
    dispatcher.run("function test:mid_change_forks", src, ctx);
    require(rules.maxCommandForks == 1 &&
                world.scoreboard().getPlayerScoreInfo("#mf", "cnt")->value == 3,
            "B2-R3: mid-function max_command_forks change does not affect current invocation");
    src.messages.clear();
    require(dispatcher.run(
                "execute as @e[type=minecraft:pig,limit=3] run scoreboard players add #mf cnt 1",
                src, ctx) == 0 &&
                has(src, "command.forkLimit") &&
                world.scoreboard().getPlayerScoreInfo("#mf", "cnt")->value == 3,
            "B2-R3: new max_command_forks=1 takes effect on next top-level command");
  }

  // --- S5C-P0-4: Skipped /execute conditional branches must NOT overwrite store ---
  {
    World world;
    world.loadChunk(0, 0);
    auto pig1 = createEntityById(world, "minecraft:pig", Vec3{1.0, 64.0, 0.0});
    auto pig2 = createEntityById(world, "minecraft:pig", Vec3{2.0, 64.0, 0.0});
    pig1->commandTags.insert("yes");
    world.addEntity(pig1);
    world.addEntity(pig2);

    Context ctx;
    ctx.world = &world;
    Source src;
    src.permissionLevel = 2;
    src.name = "Admin";
    src.world = &world;

    dispatcher.run("scoreboard objectives add st dummy", src, ctx);
    dispatcher.run("scoreboard players set #val st 55", src, ctx);
    dispatcher.run("scoreboard players set #const st 9", src, ctx);

    // Filtered-out `if entity ... run ...` must NOT overwrite #val!
    require(dispatcher.run(
                "execute store result score #val st if entity @e[tag=none] run scoreboard players set #other st 1",
                src, ctx) == 0,
            "S5C-P0-4: skipped conditional returns 0");
    require(world.scoreboard().getPlayerScoreInfo("#val", "st")->value == 55,
            "S5C-P0-4: skipped `if ... run` must NOT overwrite store result");

    // Filtered-out `unless entity ... run ...` must NOT overwrite #val!
    require(dispatcher.run(
                "execute store success score #val st unless entity @e[type=minecraft:pig] run scoreboard players set #other st 1",
                src, ctx) == 0,
            "S5C-P0-4: skipped unless returns 0");
    require(world.scoreboard().getPlayerScoreInfo("#val", "st")->value == 55,
            "S5C-P0-4: skipped `unless ... run` must NOT overwrite store success");

    // Per-branch filtering: pig1 (tagged yes) updated to 9; pig2 (untagged) keeps 44
    dispatcher.run("scoreboard players set @e[type=minecraft:pig] st 44", src,
                   ctx);
    require(dispatcher.run(
                "execute as @e[type=minecraft:pig] store result score @s st if entity @s[tag=yes] run scoreboard players get #const st",
                src, ctx) == 9,
            "S5C-P0-4: per-branch filtered store updates matching pig");
    require(dispatcher.run(
                "scoreboard players get @e[type=minecraft:pig,tag=yes,limit=1] st",
                src, ctx) == 9 &&
                dispatcher.run(
                    "scoreboard players get @e[type=minecraft:pig,tag=!yes,limit=1] st",
                    src, ctx) == 44,
            "S5C-P0-4: untagged pig score stayed 44 while tagged pig updated to 9");

    // Bare leaf conditional (no `run`) still invokes leaf failure -> stores 0
    dispatcher.run(
        "execute store result score #val st if entity @e[tag=none]", src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#val", "st")->value == 0,
            "S5C-P0-4: bare leaf conditional (no run) still stores 0 on failure");
  }

  // --- S5C-P0-8: /return run executes only first surviving source ---
  {
    World world;
    world.loadChunk(0, 0);
    auto pig1 = createEntityById(world, "minecraft:pig", Vec3{1.0, 64.0, 0.0});
    auto pig2 = createEntityById(world, "minecraft:pig", Vec3{2.0, 64.0, 0.0});
    auto pig3 = createEntityById(world, "minecraft:pig", Vec3{3.0, 64.0, 0.0});
    world.addEntity(pig1);
    world.addEntity(pig2);
    world.addEntity(pig3);

    Context ctx;
    ctx.world = &world;
    Source src;
    src.permissionLevel = 2;
    src.name = "Admin";
    src.world = &world;

    dispatcher.run("scoreboard objectives add ret dummy", src, ctx);
    dispatcher.run("scoreboard players set #cnt ret 0", src, ctx);
    dispatcher.run("scoreboard players set #out ret 77", src, ctx);

    // /return run over 3 forked sources must run leaf ONLY ONCE (first source)
    require(dispatcher.run(
                "execute store result score #out ret run return run execute as @e[type=minecraft:pig] run scoreboard players add #cnt ret 1",
                src, ctx) == 1,
            "S5C-P0-8: /return run over 3 pigs returns first source result (1)");
    require(world.scoreboard().getPlayerScoreInfo("#cnt", "ret")->value == 1 &&
                world.scoreboard().getPlayerScoreInfo("#out", "ret")->value == 1,
            "S5C-P0-8: leaf ran ONLY once and stored 1");

    // S5C-P0-4: All branches dropped inside top-level `/return run` must NOT
    // invoke an outer pre-`return run` `/execute store` callback (top frame's
    // ReturnValueConsumer is CommandResultCallback.EMPTY, Commands.java:334).
    dispatcher.run("scoreboard players set #out ret 77", src, ctx);
    dispatcher.run(
        "execute store result score #out ret run return run execute if entity @e[tag=none] run scoreboard players set #other ret 1",
        src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#out", "ret")->value == 77,
            "S5C-P0-4: top-level dropped /return run does not overwrite pre-return store");

    // Inside a function: dropped /return run terminates function with failure
    world.registerFunction(
        "test:ret_dropped",
        {"return run execute if entity @e[tag=none] run scoreboard players set #after ret 1",
         "scoreboard players set #after ret 99"});
    dispatcher.run("scoreboard players set #after ret 5", src, ctx);
    dispatcher.run("scoreboard players set #ok ret 5", src, ctx);
    dispatcher.run(
        "execute store success score #ok ret run function test:ret_dropped",
        src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#ok", "ret")->value == 0 &&
                world.scoreboard().getPlayerScoreInfo("#after", "ret")->value == 5,
            "S5C-P0-8: dropped /return run aborts function with failure and skips later lines");

    // B2-R4: Forked leaf `/return <val>` (NOT `/return run`) executes for EVERY
    // surviving branch so all per-entity `/execute store` callbacks fire before
    // the enclosing function stops after the current command line.
    world.registerFunction(
        "test:forked_return",
        {"execute as @e[type=minecraft:pig] store result score @s ret run return 9",
         "scoreboard players set #fork_after ret 1"});
    dispatcher.run("scoreboard players set @e[type=minecraft:pig] ret 0", src,
                   ctx);
    dispatcher.run("scoreboard players set #fork_after ret 0", src, ctx);
    require(dispatcher.run("function test:forked_return", src, ctx) == 9,
            "B2-R4: forked leaf /return 9 returns 9 from enclosing function");
    require(world.scoreboard()
                    .getPlayerScoreInfo(entityScoreboardName(*pig1), "ret")
                    ->value == 9 &&
                world.scoreboard()
                    .getPlayerScoreInfo(entityScoreboardName(*pig2), "ret")
                    ->value == 9 &&
                world.scoreboard()
                    .getPlayerScoreInfo(entityScoreboardName(*pig3), "ret")
                    ->value == 9,
            "B2-R4: forked /return 9 stores 9 for ALL 3 pigs");
    require(world.scoreboard().getPlayerScoreInfo("#fork_after", "ret")->value ==
                0,
            "B2-R4: lines after forked /return 9 in enclosing function are skipped");

    // S5C-P0-7: `/return run function #tag` sees `isReturnChain == true`,
    // enabling returnParentFrame short-circuiting on tags and FallthroughTask
    // failure on void functions.
    world.registerFunction("test:tag_ret_first", {"return 17"});
    world.registerFunction("test:tag_ret_second",
                           {"scoreboard players set #tag_second ret 1"});
    world.registerFunctionTag("test:ret_short_tag",
                              {"test:tag_ret_first", "test:tag_ret_second"});
    world.registerFunction("test:void_leaf",
                           {"scoreboard players add #void_ran ret 1"});
    world.registerFunction("test:outer_void_ret",
                           {"return run function test:void_leaf",
                            "scoreboard players set #outer_void_after ret 1"});
    dispatcher.run("scoreboard players set #tag_second ret 0", src, ctx);
    dispatcher.run("scoreboard players set #void_ran ret 0", src, ctx);
    dispatcher.run("scoreboard players set #outer_void_after ret 0", src, ctx);
    require(dispatcher.run("return run function #test:ret_short_tag", src,
                           ctx) == 17 &&
                world.scoreboard()
                        .getPlayerScoreInfo("#tag_second", "ret")
                        ->value == 0,
            "S5C-P0-7: /return run function #tag short-circuits after first returning function");
    dispatcher.run("scoreboard players set #void_ok ret 5", src, ctx);
    dispatcher.run(
        "execute store success score #void_ok ret run function test:outer_void_ret",
        src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#void_ran", "ret")->value ==
                    1 &&
                world.scoreboard()
                        .getPlayerScoreInfo("#outer_void_after", "ret")
                        ->value == 0 &&
                world.scoreboard().getPlayerScoreInfo("#void_ok", "ret")->value ==
                    0,
            "S5C-P0-7: /return run function <void> triggers FallthroughTask failure in enclosing function");
    dispatcher.run("scoreboard players set #out ret 77", src, ctx);
    dispatcher.run(
        "execute store result score #out ret run return run function test:void_leaf",
        src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#out", "ret")->value == 77,
            "S5C-P0-7: top-level /return run function <void> FallthroughTask does not overwrite pre-return store");

    // Nested /return run function: inner function's normal forked command runs
    // ALL 3 pigs (must NOT inherit outer isReturnChain), then inner /return run
    // stops inner function, and outer /return run stops outer function!
    world.registerFunction(
        "test:ret_inner",
        {"execute as @e[type=minecraft:pig] run scoreboard players add #inner_all ret 1",
         "return run execute as @e[type=minecraft:pig] run scoreboard players add #inner_ret ret 10",
         "scoreboard players set #inner_after ret 88"});
    world.registerFunction(
        "test:ret_outer",
        {"return run function test:ret_inner",
         "scoreboard players set #outer_after ret 99"});
    dispatcher.run("scoreboard players set #inner_all ret 0", src, ctx);
    dispatcher.run("scoreboard players set #inner_ret ret 0", src, ctx);
    dispatcher.run("scoreboard players set #inner_after ret 0", src, ctx);
    dispatcher.run("scoreboard players set #outer_after ret 0", src, ctx);
    require(dispatcher.run("function test:ret_outer", src, ctx) == 10,
            "S5C-P0-8: nested /return run function propagates inner return value 10");
    require(world.scoreboard().getPlayerScoreInfo("#inner_all", "ret")->value == 3,
            "S5C-P0-8: inner normal /execute as still ran all 3 pigs");
    require(world.scoreboard().getPlayerScoreInfo("#inner_ret", "ret")->value == 10,
            "S5C-P0-8: inner /return run ran only first pig");
    require(world.scoreboard().getPlayerScoreInfo("#inner_after", "ret")->value == 0 &&
                world.scoreboard().getPlayerScoreInfo("#outer_after", "ret")->value == 0,
            "S5C-P0-8: lines after inner and outer /return run did not execute");
  }

  // --- S5C-P0-10: Enforce selector permission (< level 2 denied) ---
  {
    World world;
    world.loadChunk(0, 0);
    auto alice =
        std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "Alice");
    auto bob =
        std::make_shared<ServerPlayer>(world, Vec3{4.0, 64.0, 0.0}, "Bob");
    world.addEntity(alice);
    world.addEntity(bob);

    int deliveredChats = 0;
    world.observers().systemChatObserver = [&](const SystemChatBroadcast &) {
      ++deliveredChats;
    };

    // Register a public test command with ScoreHolder arguments too
    dispatcher.registerCommand(
        literal("pubscore").then(
            argument("holder", command::Node::ArgumentKind::ScoreHolderMultiple)
                .executes([](const Context &, Source &,
                             const CommandContext &) -> int { return 1; })));

    Context ctx;
    ctx.world = &world;

    // Level 0 non-op: selectors in /msg, /tell, /w, and score holder must fail
    Source playerSrc;
    playerSrc.permissionLevel = 0;
    playerSrc.name = "Alice";
    playerSrc.world = &world;
    playerSrc.entity = alice.get();

    for (const char *cmd :
         {"msg @a hello", "tell @p hi", "w @r hey", "msg @s self",
          "msg @e everyone", "msg @n nearest", "pubscore @a"}) {
      playerSrc.messages.clear();
      require(dispatcher.run(cmd, playerSrc, ctx) < 0,
              "S5C-P0-10: non-op selector command must be rejected");
      require(has(playerSrc, "argument.entity.selector.not_allowed"),
              "S5C-P0-10: rejected selector reports argument.entity.selector.not_allowed");
    }
    require(deliveredChats == 0,
            "S5C-P0-10: rejected /msg selector delivered 0 chats");

    // Level 1 moderator (< 2): still denied (Vanilla requires GAMEMASTERS = 2)
    playerSrc.permissionLevel = 1;
    playerSrc.messages.clear();
    require(dispatcher.run("msg @a hello", playerSrc, ctx) < 0 &&
                has(playerSrc, "argument.entity.selector.not_allowed"),
            "S5C-P0-10: permission level 1 is also denied selectors");

    // Non-op with literal player name or wildcard `*` still works
    playerSrc.permissionLevel = 0;
    playerSrc.messages.clear();
    require(dispatcher.run("msg Bob hello", playerSrc, ctx) == 1 &&
                deliveredChats == 1,
            "S5C-P0-10: non-op /msg Bob with literal player name succeeds");
    require(dispatcher.run("pubscore *", playerSrc, ctx) == 1 &&
                dispatcher.run("pubscore Bob", playerSrc, ctx) == 1,
            "S5C-P0-10: non-op ScoreHolder allows literal names and wildcard *");

    // Non-op suggestions for /msg do NOT expose @ selectors
    auto lowSug = dispatcher.suggestions("msg ", playerSrc);
    for (const auto &s : lowSug.texts) {
      require(s.empty() || s[0] != '@',
              "S5C-P0-10: non-op suggestions must not include @ selectors");
    }

    // Level 2 gamemaster: selectors allowed
    playerSrc.permissionLevel = 2;
    playerSrc.messages.clear();
    require(dispatcher.run("msg @a hello", playerSrc, ctx) == 2,
            "S5C-P0-10: permission level 2 allows /msg @a");
  }
}

void testTrack5cP1WorldAndExecuteFixes() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  // S5C-P1-2: /execute if loaded checks chunk loaded + entityTickPositionReady + chunkEntitiesLoaded
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    ctx.dispatcher = &dispatcher;
    Source src = admin();
    src.world = &world;

    require(dispatcher.run("execute if loaded 4 64 4", src, ctx) == 1,
            "S5C-P1-2: loaded chunk passes without managed observers");

    bool entityTicking = false;
    bool entitiesLoaded = true;
    world.observers().entityTickPositionReady = [&](Pos) {
      return entityTicking;
    };
    world.observers().chunkEntitiesLoaded = [&](int, int) {
      return entitiesLoaded;
    };
    require(dispatcher.run("execute if loaded 4 64 4", src, ctx) == 0,
            "S5C-P1-2: non-entity-ticking chunk fails /execute if loaded");

    entityTicking = true;
    entitiesLoaded = false;
    require(dispatcher.run("execute if loaded 4 64 4", src, ctx) == 0,
            "S5C-P1-2: unloaded entities chunk fails /execute if loaded");

    entitiesLoaded = true;
    require(dispatcher.run("execute if loaded 4 64 4", src, ctx) == 1,
            "S5C-P1-2: entity-ticking + entities-loaded chunk passes");
  }

  // S5C-P1-3: /execute if items expanded SlotRanges (horse.*, horse.chest, villager.*, mob.inventory.*, player.cursor, player.crafting.*, armor.body, saddle, contents)
  {
    World world;
    world.loadChunk(0, 0);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Alex");
    world.addEntity(player);
    auto donkey = std::make_shared<Donkey>("minecraft:donkey");
    donkey->setPos({1.5, 64.0, 0.5});
    donkey->setChest(true);
    if (const Item *apple = itemByName("minecraft:apple")) {
      if (!donkey->chestInventory().empty())
        donkey->chestInventory()[0] = ItemStack(apple, 3);
    }
    if (const Item *saddle = itemByName("minecraft:saddle")) {
      donkey->setItemSlot(EquipmentSlot::Saddle, ItemStack(saddle, 1));
    }
    world.addEntity(donkey);

    auto villager = std::make_shared<Villager>("minecraft:villager");
    villager->setPos({2.5, 64.0, 0.5});
    if (const Item *wheat = itemByName("minecraft:wheat")) {
      villager->addToInventory(ItemStack(wheat, 5));
    }
    world.addEntity(villager);

    Context ctx;
    ctx.world = &world;
    ctx.dispatcher = &dispatcher;
    Source src = admin();
    src.world = &world;

    require(dispatcher.run(
                "execute if items entity @e[type=minecraft:donkey,limit=1] horse.chest minecraft:chest",
                src, ctx) == 1,
            "S5C-P1-3: horse.chest detects chest on chested donkey");
    require(dispatcher.run(
                "execute if items entity @e[type=minecraft:donkey,limit=1] horse.* minecraft:apple",
                src, ctx) == 3,
            "S5C-P1-3: horse.* counts items in donkey chest inventory");
    require(dispatcher.run(
                "execute if items entity @e[type=minecraft:donkey,limit=1] saddle minecraft:saddle",
                src, ctx) == 1,
            "S5C-P1-3: saddle slot matches equipped saddle");
    require(dispatcher.run(
                "execute if items entity @e[type=minecraft:villager,limit=1] villager.* minecraft:wheat",
                src, ctx) == 5,
            "S5C-P1-3: villager.* counts items in villager inventory");
    require(dispatcher.run(
                "execute if items entity @e[type=minecraft:villager,limit=1] mob.inventory.* minecraft:wheat",
                src, ctx) == 5,
            "S5C-P1-3: mob.inventory.* counts items in villager inventory");
    require(dispatcher.run(
                "execute unless items entity @p player.cursor *", src, ctx) == 1,
            "S5C-P1-3: player.cursor parses and passes unless when empty");
    require(dispatcher.run(
                "execute unless items entity @p player.crafting.* *", src, ctx) == 1,
            "S5C-P1-3: player.crafting.* parses and passes unless when empty");
  }

  // S5C-P1-6: /gamemode counts and reports ONLY players whose mode actually changed
  {
    World world;
    world.loadChunk(0, 0);
    auto alice = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Alice");
    alice->creative = true;
    auto bob = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 0.5}, "Bob");
    bob->creative = false;
    bob->adventure = false;
    bob->setSpectator(false);
    world.addEntity(alice);
    world.addEntity(bob);

    Context ctx;
    ctx.world = &world;
    ctx.dispatcher = &dispatcher;
    Source src = admin();
    src.world = &world;
    src.entity = alice.get();
    src.name = "Alice";

    src.messages.clear();
    require(dispatcher.run("gamemode creative @a", src, ctx) == 1,
            "S5C-P1-6: only Bob changed from survival to creative");
    require(src.messages.size() == 1 &&
                src.messages[0].key == "commands.gamemode.success.other" &&
                src.messages[0].args[0] == "Bob",
            "S5C-P1-6: only Bob reported in feedback");

    src.messages.clear();
    require(dispatcher.run("gamemode creative @a", src, ctx) == 0 &&
                src.messages.empty(),
            "S5C-P1-6: no players changed returns 0 with no success feedback");

    src.messages.clear();
    require(dispatcher.run("gamemode creative", src, ctx) == 0 &&
                src.messages.empty(),
            "S5C-P1-6: self gamemode unchanged returns 0 with no feedback");

    src.messages.clear();
    require(dispatcher.run("gamemode survival", src, ctx) == 1 &&
                has(src, "commands.gamemode.success.self"),
            "S5C-P1-6: self gamemode changed returns 1 with self feedback");
  }

  // S5C-P1-9: /weather without explicit duration returns -1 while sampling random timer
  {
    World world;
    Context ctx;
    ctx.world = &world;
    Source src = admin();
    src.world = &world;

    require(dispatcher.run("weather rain", src, ctx) == -1 &&
                world.weather().raining && world.weather().rainTime >= 12000,
            "S5C-P1-9: /weather rain without duration returns -1 and samples timer");
    require(dispatcher.run("weather thunder", src, ctx) == -1 &&
                world.weather().thundering && world.weather().rainTime >= 3600,
            "S5C-P1-9: /weather thunder without duration returns -1");
    require(dispatcher.run("weather clear", src, ctx) == -1 &&
                !world.weather().raining &&
                world.weather().clearWeatherTime >= 12000,
            "S5C-P1-9: /weather clear without duration returns -1");
    require(dispatcher.run("weather rain 150", src, ctx) == 150 &&
                world.weather().rainTime == 150,
            "S5C-P1-9: /weather rain with explicit duration returns duration");
  }

  // S5C-P1-11: /setworldspawn preserves dimension, pos, yaw, and pitch
  {
    World nether(netherDimensionType(), 1000000, "minecraft:the_nether");
    nether.loadChunk(0, 0);
    Context ctx;
    ctx.world = &nether;
    Pos cbPos{};
    std::string cbDim;
    float cbYaw = 0.0f;
    float cbPitch = 0.0f;
    ctx.setWorldSpawnEx = [&](Pos p, std::string_view dim, float y, float pi) {
      cbPos = p;
      cbDim = std::string(dim);
      cbYaw = y;
      cbPitch = pi;
    };
    Source src = admin();
    src.world = &nether;

    require(dispatcher.run("setworldspawn 10 70 -5 135 -25", src, ctx) == 1,
            "S5C-P1-11: /setworldspawn with yaw and pitch succeeds");
    require(nether.worldSpawn == (Pos{10, 70, -5}) &&
                nether.worldSpawnDimension() == "minecraft:the_nether" &&
                std::abs(nether.worldSpawnYaw - 135.0f) < 1e-4f &&
                std::abs(nether.worldSpawnPitch - (-25.0f)) < 1e-4f,
            "S5C-P1-11: World spawn pos/dim/yaw/pitch updated");
    require(cbPos == (Pos{10, 70, -5}) && cbDim == "minecraft:the_nether" &&
                std::abs(cbYaw - 135.0f) < 1e-4f &&
                std::abs(cbPitch - (-25.0f)) < 1e-4f,
            "S5C-P1-11: setWorldSpawnEx received full dim/pos/yaw/pitch");
  }

  // S5C-P1-13: /damage ... minecraft:sonic_boom bypasses Protection enchantment
  {
    World world;
    world.loadChunk(0, 0);
    auto zombie = createMob("minecraft:zombie");
    zombie->setPos({0.5, 64.0, 0.5});
    zombie->setHealth(20.0f);
    {
      StringReader ri("diamond_chestplate[enchantments={protection:4}]");
      auto chestInput = parseItemInput(ri);
      require(chestInput.has_value(), "S5C-P1-13: parse protection IV chestplate");
      zombie->setItemSlot(EquipmentSlot::Chest, chestInput->createStack(1));
    }
    world.addEntity(zombie);

    Context ctx;
    ctx.world = &world;
    Source src = admin();
    src.world = &world;

    require(dispatcher.run("damage @e[type=minecraft:zombie,limit=1] 10 minecraft:magic",
                           src, ctx) == 1,
            "S5C-P1-13: magic damage succeeds");
    const float hpAfterMagic = zombie->health();
    require(hpAfterMagic > 10.5f && hpAfterMagic < 12.5f,
            "S5C-P1-13: Protection IV reduces minecraft:magic damage");

    zombie->setHealth(20.0f);
    zombie->invulnerableTime = 0;
    require(dispatcher.run("damage @e[type=minecraft:zombie,limit=1] 10 minecraft:sonic_boom",
                           src, ctx) == 1,
            "S5C-P1-13: sonic_boom damage succeeds");
    require(std::abs(zombie->health() - 10.0f) < 1e-4f,
            "S5C-P1-13: minecraft:sonic_boom bypasses Protection IV reduction");
  }

  // S5C-P1-15: /setblock and /fill compare BE NBT before vs after merging on matching state
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    Source src = admin();
    src.world = &world;

    require(dispatcher.run("setblock 1 64 1 minecraft:chest{CustomName:'\"Loot\"'}",
                           src, ctx) == 1,
            "S5C-P1-15: initial setblock chest with NBT succeeds");
    src.messages.clear();
    require(dispatcher.run("setblock 1 64 1 minecraft:chest{CustomName:'\"Loot\"'}",
                           src, ctx) == 0 &&
                has(src, "commands.setblock.failed"),
            "S5C-P1-15: identical state + BE NBT fails as unchanged");
    src.messages.clear();
    require(dispatcher.run("setblock 1 64 1 minecraft:chest{CustomName:'\"Gold\"'}",
                           src, ctx) == 1 &&
                has(src, "commands.setblock.success"),
            "S5C-P1-15: same state with changed BE NBT succeeds");

    src.messages.clear();
    require(dispatcher.run("fill 1 64 1 1 64 1 minecraft:chest{CustomName:'\"Gold\"'}",
                           src, ctx) == 0 &&
                has(src, "commands.fill.failed"),
            "S5C-P1-15: /fill with identical state + BE NBT fails as unchanged");
    src.messages.clear();
    require(dispatcher.run("fill 1 64 1 1 64 1 minecraft:chest{CustomName:'\"Silver\"'}",
                           src, ctx) == 1 &&
                has(src, "commands.fill.success"),
            "S5C-P1-15: /fill with changed BE NBT succeeds");
  }

  // S5C-P1-16: /clone allows destination extending past maxBuildHeight and skips out-of-bounds blocks
  {
    World world;
    world.loadChunk(0, 0);
    world.setBlock({0, 64, 0}, Blocks::STONE.defaultState(), 3);
    world.setBlock({0, 65, 0}, Blocks::STONE.defaultState(), 3);
    world.setBlock({0, 66, 0}, Blocks::STONE.defaultState(), 3);

    Context ctx;
    ctx.world = &world;
    Source src = admin();
    src.world = &world;

    require(dispatcher.run("clone 0 64 0 0 66 0 0 318 1", src, ctx) == 2,
            "S5C-P1-16: /clone places 2 in-bounds blocks (318,319) and skips 320");
    require(world.getBlock({0, 318, 1}).is(Blocks::STONE) &&
                world.getBlock({0, 319, 1}).is(Blocks::STONE),
            "S5C-P1-16: cloned in-bounds blocks placed at 318 and 319");
  }

  // S5C-P2-3: /recipe give|take feedback displays selected recipe count, not total across players
  {
    World world;
    world.loadChunk(0, 0);
    auto alice = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Alice");
    auto bob = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 0.5}, "Bob");
    world.addEntity(alice);
    world.addEntity(bob);

    Context ctx;
    ctx.world = &world;
    ctx.modifyRecipes = [](ServerPlayer &, std::string_view, bool) { return 1; };
    Source src = admin();
    src.world = &world;

    src.messages.clear();
    require(dispatcher.run("recipe give @a minecraft:stick", src, ctx) == 2,
            "S5C-P2-3: /recipe give returns total changes across players (2)");
    const Message &msg = find(src, "commands.recipe.give.success.multiple");
    require(msg.args.size() == 2 && msg.args[0] == "1" && msg.args[1] == "2",
            "S5C-P2-3: feedback shows selected recipe count (1) and player count (2)");

    // F2-R5: /recipe give|take <targets> * reports active catalog count
    // including datapack recipes (never truncated below modifyRecipes catalog).
    const std::size_t baseCount =
        std::max(world.recipes().diagnostics().loadedCount,
                 world.recipes().craftingRecipeCount() +
                     world.recipes().cookingRecipeCount() +
                     world.recipes().stonecutterRecipeCount() +
                     world.recipes().smithingRecipeCount() +
                     (world.recipes().hasRepairItemRecipe() ? std::size_t{1}
                                                            : std::size_t{0}));
    const int datapackCatalogCount = static_cast<int>(baseCount) + 5;
    ctx.modifyRecipes = [datapackCatalogCount](ServerPlayer &,
                                               std::string_view key, bool) {
      return key == "*" ? datapackCatalogCount : 1;
    };
    src.messages.clear();
    require(dispatcher.run("recipe give @a *", src, ctx) ==
                datapackCatalogCount * 2,
            "F2-R5: /recipe give @a * returns total changes across players");
    const Message wildMsg = find(src, "commands.recipe.give.success.multiple");
    require(wildMsg.args.size() == 2 &&
                wildMsg.args[0] == std::to_string(datapackCatalogCount) &&
                wildMsg.args[1] == "2",
            "F2-R5: /recipe give @a * feedback includes datapack recipe count");
  }

  // F2-R3: /setblock and /fill with chest{} clear items on matching chest
  // and report unchanged (0) on an already-empty chest.
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    Source src = admin();
    src.world = &world;

    require(dispatcher.run(
                "setblock 4 64 4 minecraft:chest{Items:[{Slot:0b,id:\"minecraft:diamond\",count:3}]}",
                src, ctx) == 1,
            "F2-R3: place chest with items");
    auto chestBe = world.getBlockEntity({4, 64, 4});
    require(chestBe != nullptr, "F2-R3: chest BE must exist");
    const nbt::Tag beforeTag = saveBlockEntityWithId(*chestBe);
    require(beforeTag.get("Items") && beforeTag.get("Items")->isList() &&
                beforeTag.get("Items")->asList().size() == 1,
            "F2-R3: chest initially holds 1 item");

    // Replacing matching chest with chest{} MUST clear items and return 1.
    require(dispatcher.run("setblock 4 64 4 minecraft:chest{}", src, ctx) == 1,
            "F2-R3: /setblock chest{} on populated chest must clear and return 1");
    chestBe = world.getBlockEntity({4, 64, 4});
    require(chestBe != nullptr, "F2-R3: chest BE must remain after clear");
    const nbt::Tag clearedTag = saveBlockEntityWithId(*chestBe);
    require(!clearedTag.get("Items") || clearedTag.get("Items")->asList().empty(),
            "F2-R3: /setblock chest{} must clear old Items");

    // Running chest{} again on the now-empty chest MUST return 0 (unchanged).
    src.messages.clear();
    require(dispatcher.run("setblock 4 64 4 minecraft:chest{}", src, ctx) == 0 &&
                has(src, "commands.setblock.failed"),
            "F2-R3: /setblock chest{} on already-empty chest must return 0");

    // /fill chest{} across 1 populated chest + 1 empty chest clears only the
    // populated one and returns 1.
    require(dispatcher.run(
                "setblock 5 64 4 minecraft:chest{Items:[{Slot:0b,id:\"minecraft:emerald\",count:1}]}",
                src, ctx) == 1,
            "F2-R3: place second chest with items for /fill");
    require(dispatcher.run("fill 4 64 4 5 64 4 minecraft:chest{}", src, ctx) == 1,
            "F2-R3: /fill chest{} modifies only the 1 populated chest");
    auto chestBe2 = world.getBlockEntity({5, 64, 4});
    require(chestBe2 != nullptr, "F2-R3: second chest BE must exist");
    const nbt::Tag clearedTag2 = saveBlockEntityWithId(*chestBe2);
    require(!clearedTag2.get("Items") || clearedTag2.get("Items")->asList().empty(),
            "F2-R3: /fill chest{} must clear items in matching chest");
    src.messages.clear();
    require(dispatcher.run("fill 4 64 4 5 64 4 minecraft:chest{}", src, ctx) == 0 &&
                has(src, "commands.fill.failed"),
            "F2-R3: /fill chest{} on already-empty chests must return 0");
  }

  // F2-R5: SNBT bool() uses Java Number.byteValue() != 0 and uuid() accepts
  // lenient Java UUID.fromString hex group lengths (<= 16 hex digits per group).
  {
    auto parseTag = [](std::string_view snbt) -> nbt::Tag {
      StringReader reader(snbt);
      CommandSyntaxError err;
      auto tag = parseSnbtTag(reader, &err);
      require(tag.has_value() && !reader.canRead(),
              ("expected valid SNBT tag: " + std::string(snbt)).c_str());
      return *tag;
    };
    const nbt::Tag b256 = parseTag("bool(256)");
    require(b256.isByte() && b256.asNumber() == 0,
            "F2-R5: bool(256) must produce 0b matching Number.byteValue()");
    const nbt::Tag b257 = parseTag("bool(257)");
    require(b257.isByte() && b257.asNumber() == 1,
            "F2-R5: bool(257) must produce 1b");
    const nbt::Tag bHalf = parseTag("bool(0.5d)");
    require(bHalf.isByte() && bHalf.asNumber() == 0,
            "F2-R5: bool(0.5d) must produce 0b matching Double.byteValue()");
    const nbt::Tag bOneHalf = parseTag("bool(1.5d)");
    require(bOneHalf.isByte() && bOneHalf.asNumber() == 1,
            "F2-R5: bool(1.5d) must produce 1b");
    const nbt::Tag b256d = parseTag("bool(256.0d)");
    require(b256d.isByte() && b256d.asNumber() == 0,
            "F2-R5: bool(256.0d) must produce 0b");

    const nbt::Tag lenientUuid = parseTag("uuid(\"000000001-1-1-1-1\")");
    require(lenientUuid.isIntArray() && lenientUuid.asInts().size() == 4 &&
                lenientUuid.asInts()[0] == 1 &&
                lenientUuid.asInts()[1] == 0x00010001 &&
                lenientUuid.asInts()[2] == 0x00010000 &&
                lenientUuid.asInts()[3] == 1,
            "F2-R5: uuid(\"000000001-1-1-1-1\") must match Java UUID.fromString");
  }
}
} // namespace

int main() {
  try {
    tickRateManager();
    tickRateCommands();
    suggestions();
    timeCommands();
    timeMarkersAndTimelines();
    numericGrammar();
    permissionAndSyntax();
#if TUFF_HAVE_PROTOCOL
    commandTreeEncoding();
    timeCommandTreeEncoding();
#endif
    messagesCarryTranslateKeys();
    difficultyGameRuleGameModeSummonCommands();
    lootCommands();
    enchantCommands();
    effectCommands();
    testStringReader();
    testCoordinatesAndRanges();
    testEntitySelectorsAndNbt();
    testBlockItemParticleAndEnumInputs();
    testFluentBuilderRedirectForkAndSuggestions();
    testDataMergeComparator();
    testWorldBlockAndAudioVisualCommands();
    testEntityInventoryMessagingAndExecuteCommands();
    testMigratedCommandsWithRealSelectors();
    testTrack5cP0Fixes();
    testTrack5cP1WorldAndExecuteFixes();
    std::cout << "command tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "command test failed: " << e.what() << '\n';
    return 1;
  }
}
