#include "../tasks.hpp"
#include "../codec.hpp"
#include <stdexcept>
#include <tuff/world/fluid/fluid.hpp>
#include <tuff/world/level/world.hpp>

using namespace tuff;
using namespace tuff::servux;
namespace {
void require(bool ok, const std::string &what) {
  if (!ok)
    throw std::runtime_error(what);
}
Tag pos(int x, int y, int z) { return Tag::makeIntArray({x, y, z}); }
Tag state(std::string_view name) {
  Tag t = Tag::makeCompound();
  t.put("Name", Tag::makeString(name));
  return t;
}
Tag tick(int x, bool fluid, int order) {
  auto tag = Tag::makeCompound();
  tag.put("x", Tag::makeInt(x));
  tag.put("y", Tag::makeInt(0));
  tag.put("z", Tag::makeInt(0));
  tag.put("Priority", Tag::makeInt(-1));
  tag.put("Time", Tag::makeInt(20));
  tag.put("SubTick", Tag::makeLong(order));
  tag.put(fluid ? "Fluid" : "Block",
          Tag::makeString(fluid ? "minecraft:water" : "minecraft:observer"));
  return tag;
}
Tag fixture() {
  auto task = Tag::makeCompound();
  task.put("Task", Tag::makeString("LitematicaPaste"));
  task.put("ReplaceMode", Tag::makeString("all"));
  task.put("Origin", pos(-1, 64, -1));
  auto region = Tag::makeCompound();
  region.put("Position", pos(0, 0, 0));
  region.put("Size", pos(4, 1, 1));
  region.put(
      "BlockStatePalette",
      Tag::makeList(10, {state("air"), state("observer"), state("water")}));
  region.put("BlockStates", Tag::makeLongArray({1 | (1 << 2) | (2 << 4)}));
  region.put("PendingBlockTicks",
             Tag::makeList(10, {tick(0, false, 55), tick(1, false, 12)}));
  region.put("PendingFluidTicks", Tag::makeList(10, {tick(2, true, 4)}));
  auto regions = Tag::makeCompound();
  regions.put("region", region);
  auto schem = Tag::makeCompound();
  schem.put("Version", Tag::makeInt(7));
  schem.put("SubVersion", Tag::makeInt(1));
  schem.put("Regions", regions);
  task.put("Schematics", schem);
  auto sub = Tag::makeCompound();
  sub.put("Rotation", Tag::makeInt(2));
  auto subs = Tag::makeCompound();
  subs.put("region", sub);
  task.put("SubRegions", subs);
  return task;
}
ActiveJob submit(World &world, const Tag &data) {
  Writer wire, slice;
  writeTag(wire, data, true);
  slice.varInt(int(wire.data.size()));
  slice.raw(wire.data);
  Reader r(slice.data);
  ActiveJob job;
  auto result = upload(job, world, "tester", true, 13, r, 0);
  require(job && !result.finished, result.text);
  return job;
}
} // namespace

int main() {
  World world;
  world.loadChunk(-1, -1);
  world.setBlock({-4, 64, -1}, defaultState("stone"), 18);
  auto task = fixture();
  auto job = submit(world, task);
  auto status = advance(job, world, nullptr, true, true, 1);
  require(status.finished && status.text.starts_with("completed"), status.text);
  require(world.getBlock({-4, 64, -1}).isAir(), "all must write air");
  auto ticks = world.scheduledTicks();
  auto fluids = world.fluidTicks();
  require(ticks.size() == 2 && fluids.size() == 1, "wrong queue sizes");
  require(ticks[0].pos == Pos{-2, 64, -1} && ticks[0].priority == -1 &&
              ticks[0].trigger == 20 && ticks[0].order < ticks[1].order,
          "bad block tick order");
  require(fluids.front().first.trigger == 20 &&
              fluids.front().first.priority == -1 &&
              world.hasFluidTick({-3, 64, -1}, FluidRef("minecraft:water")),
          "bad fluid tick");

  for (auto mode : {"none", "with_non_air"}) {
    world.setBlock({-4, 64, -1}, defaultState("stone"), 18);
    world.setBlock({-1, 64, -1}, defaultState("stone"), 18);
    task.put("ReplaceMode", Tag::makeString(mode));
    job = submit(world, task);
    advance(job, world, nullptr, true, true, 1);
    require(world.getBlock({-4, 64, -1}) == defaultState("stone"),
            "unexpected air write");
    require((world.getBlock({-1, 64, -1}) == defaultState("stone")) ==
                (std::string_view(mode) == "none"),
            "wrong non-air replacement");
  }
  job = submit(world, task);
  require(advance(job, world, nullptr, false, true, 1).finished && !job,
          "privilege change");
  job = submit(world, task);
  require(advance(job, world, nullptr, true, false, 1).finished && !job,
          "protocol change");
  Writer start;
  start.varInt(100);
  start.u8(1);
  Reader r(start.data);
  upload(job, world, "tester", true, 13, r, 1);
  require(job && !advance(job, world, nullptr, true, true, 200).finished,
          "premature timeout");
  require(advance(job, world, nullptr, true, true, 201).finished && !job,
          "upload timeout");
}
