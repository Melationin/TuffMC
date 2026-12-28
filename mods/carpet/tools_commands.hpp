#pragma once

#include "common.hpp"
#include "tools.hpp"
#include "rules.hpp"
#include <tuff/world/block/entity/containers.hpp>
#include <tuff/world/level/spawning/spawn_placement.hpp>
#include <tuff/world/level/world.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace tuff::carpet {
namespace tools {

inline std::string number(double n, int digits = 2) {
  std::ostringstream out;
  out << std::fixed << std::setprecision(digits) << n;
  return out.str();
}

inline std::string point(Vec3 p) {
  return "[" + number(p.x) + ", " + number(p.y) + ", " + number(p.z) + "]";
}

inline int measure(Source &src, Vec3 a, Vec3 b) {
  // DistanceCalculator casts each endpoint before subtracting, even far from spawn.
  const double x = std::abs(float(a.x) - float(b.x));
  const double y = std::abs(float(a.y) - float(b.y));
  const double z = std::abs(float(a.z) - float(b.z));
  src.success("Distance between " + point(a) + " and " + point(b) + ":");
  src.success(" - Spherical: " + number(std::sqrt(x*x + y*y + z*z)));
  src.success(" - Cylindrical: " + number(std::sqrt(x*x + z*z)));
  src.success(" - Manhattan: " + number(x + y + z, 1));
  return 1;
}

inline void distance(Dispatcher &d) {
  auto starts = std::make_shared<std::map<std::string, Vec3>>();
  auto start = [starts](const Context &, Source &src, const Args &a) {
    Vec3 p = a.has("from") ? a.getCoords("from").resolve(src) : src.position;
    (*starts)[src.name] = p;
    src.success("Initial point set to: " + point(p));
    return 1;
  };
  auto finish = [starts](const Context &, Source &src, const Args &a) {
    Vec3 p = a.has("to") ? a.getCoords("to").resolve(src) : src.position;
    if (a.has("from"))
      return measure(src, a.getCoords("from").resolve(src), p);
    auto [it, inserted] = starts->try_emplace(src.name, p);
    if (!inserted)
      return measure(src, it->second, p);
    src.success("There was no initial point for " + src.name);
    src.success("Initial point set to: " + point(p));
    return 0;
  };
  auto to = [&] {
    return literal("to").executes(finish)
        .then(argument("to", Kind::Vec3).executes(finish));
  };
  d.registerCommand(literal("distance")
      .require([](const Source &src) { return enabled(commandDistance, src); })
      .then(literal("from").executes(start)
          .then(argument("from", Kind::Vec3).executes(start).then(to())))
      .then(to()));
}

inline std::optional<Pos> position(World &world, const Source &src, const Args &a) {
  Vec3 p = a.has("pos") ? a.getCoords("pos").resolve(src) : src.position;
  if (!(p.x >= -30000000 && p.x < 30000000 && p.z >= -30000000 &&
        p.z < 30000000 && p.y >= world.minY() && p.y < world.maxY()))
    return {};
  return Pos{int(std::floor(p.x)), int(std::floor(p.y)), int(std::floor(p.z))};
}

// Public command: keep std::regex out of nested/repeated backtracking patterns.
// Allow simple alternatives, classes, anchors and one quantifier per branch.
inline bool simplePattern(const std::string &s) {
  if (s.empty() || s.size() > 128)
    return false;
  bool repeated = false;
  for (size_t i = 0; i < s.size(); ++i) {
    switch (s[i]) {
    case '\\':
      if (++i == s.size() || (s[i] >= '0' && s[i] <= '9'))
        return false;
      break;
    case '(': case ')': case '{': case '}': return false;
    case '|': repeated = false; break;
    case '+': case '*': case '?':
      if (repeated)
        return false;
      repeated = true;
      break;
    }
  }
  return true;
}

inline int info(const Context &ctx, Source &src, const Args &a) {
  auto *w = src.world ? src.world : ctx.world;
  if (!w)
    return fail(src, "World unavailable");
  auto pos = position(*w, src, a);
  if (!pos)
    return fail(src, "Position is outside of world bounds");
  if (!w->isLoaded(*pos))
    return fail(src, "Chunk is not loaded");
  std::optional<std::regex> filter;
  if (a.has("grep")) {
    const auto &pattern = a.getString("grep");
    if (!simplePattern(pattern))
      return fail(src, "Unsupported grep expression");
    try {
      filter.emplace(pattern);
    } catch (const std::regex_error &) {
      return fail(src, "Invalid grep expression");
    }
  }
  const auto state = w->getBlock(*pos);
  const auto &block = state.block();
  const auto &meta = block.metadata();
  std::string desc = state.name();
  bool first = true;
  for (auto &[key, value] : state.properties()) {
    desc += (first ? "[" : ",") + key + "=" + value;
    first = false;
  }
  if (!first)
    desc += "]";
  src.success("Block info for " + desc + " (TUFF id " + std::to_string(block.index()) + "):");
  auto line = [&](std::string s) {
    s = " - " + s;
    if (!filter || std::regex_search(s, *filter))
      src.success(std::move(s));
  };
  auto flag = [&](std::string key, bool value) {
    line(key + (value ? ": true" : ": false"));
  };
  flag("Full block", isCollisionShapeFullBlock(*w, *pos, state));
  flag("Normal cube", isRedstoneConductor(state));
  flag("Is liquid", block.isLiquid());
  auto light = [&](Pos p) {
    auto v = w->rawBrightness(p);
    return v ? std::to_string(*v) : std::string("N/A");
  };
  line("Light in: " + light(*pos) + ", above: " + light({pos->x, pos->y + 1, pos->z}));
  flag("Can burn", meta.ignitedByLava);
  line("Hardness: " + number(meta.hardness));
  line("Blast resistance: " + number(meta.explosionResistance));
  flag("Ticks randomly", stateIsRandomlyTicking(state));
  flag("Can provide power", block.isSignalSource(*w, state));
  line("Strong power level: " + std::to_string(w->getDirectSignalTo(*pos)));
  line("Redstone power level: " + std::to_string(w->getBestNeighborSignal(*pos)));
  return 1;
}

inline int perimeter(const Context &ctx, Source &src, const Args &a) {
  auto *w = src.world ? src.world : ctx.world;
  if (!w)
    return fail(src, "World unavailable");
  auto center = position(*w, src, a);
  if (!center)
    return fail(src, "Position is outside of world bounds");
  const auto *type = entityType("minecraft:zombie");
  if (!type)
    return fail(src, "Missing zombie spawn metadata");
  int liquid = 0, ground = 0, skipped = 0, scanned = 0;
  const Pos c = *center;
  // Java getMaxY() is inclusive and Carpet uses y < getMaxY().
  const int lo = std::max(w->minY(), c.y - 128);
  const int hi = std::min(w->maxY() - 2, c.y + 128);
  for (int dx = -128; dx <= 128; ++dx)
    for (int dz = -128; dz <= 128; ++dz) {
      const int r2 = dx*dx + dz*dz;
      if (r2 > 128*128)
        continue;
      const int x = c.x + dx, z = c.z + dz;
      if (!w->isLoaded({x, c.y, z})) {
        ++skipped;
        continue;
      }
      ++scanned;
      for (int y = lo; y <= hi; ++y) {
        Pos p{x, y, z};
        // First air in an empty section may still have a floor below it.
        const int localY = (y - w->minY()) & 15;
        if (localY == 1) {
          auto *section = w->loadedSectionAt(p);
          if (section && section->hasOnlyAir()) {
            y += 14;
            continue;
          }
        }
        const int d2 = r2 + (c.y-y)*(c.y-y);
        if (d2 < 24*24 || d2 > 128*128)
          continue;
        const auto state = w->getBlock(p);
        const auto below = w->getBlock({x, y-1, z});
        if (state.isAir() && below.isAir())
          continue;
        const Pos up{x, y+1, z};
        const auto fluid = spawnFluidStateAt(*w, p);
        if (fluidHasTag(fluid.getType(), FluidTag::Water) &&
            !isRedstoneConductor(w->getBlock(up))) {
          ++liquid;
        } else if (isRedstoneConductor(below) && below.shortName() != "bedrock" &&
                   below.shortName() != "barrier" &&
                   isValidEmptySpawnBlock(*w, p, state, fluid, *type) &&
                   isValidEmptySpawnBlock(*w, up, w->getBlock(up), spawnFluidStateAt(*w, up), *type)) {
          ++ground;
        }
      }
    }
  if (!scanned)
    return fail(src, "No loaded columns within range");
  src.success("Spawning spaces around [" + std::to_string(c.x) + ", " +
              std::to_string(c.y) + ", " + std::to_string(c.z) + "]:");
  if (skipped)
    src.success("Partial scan: loaded columns only, skipped " + std::to_string(skipped));
  src.success("  potential in-liquid: " + std::to_string(liquid));
  src.success("  potential on-ground: " + std::to_string(ground));
  return 1;
}

inline void install(Dispatcher &d) {
  distance(d);
  auto pos = argument("pos", Kind::BlockPos);
  pos.executes(info).then(literal("grep").then(argument("grep", Kind::StringGreedy).executes(info)));
  d.registerCommand(literal("info")
      .require([](const Source &s) { return enabled(commandInfo, s); })
      .then(literal("block").executes(info).then(std::move(pos))));
  d.registerCommand(literal("perimeterinfo")
      .require([](const Source &s) { return enabled(commandPerimeterInfo, s); })
      .executes(perimeter).then(argument("pos", Kind::BlockPos).executes(perimeter)));
}
} // namespace tools
} // namespace tuff::carpet
