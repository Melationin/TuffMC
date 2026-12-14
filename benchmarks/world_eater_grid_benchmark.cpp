// 800x800 世吞双后端对比基准（`World` vs `FixedGridWorld<864, 864>`）：
// 使用同一份 `.litematic` 投影与相同激活事件，逐刻比对两套后端的方块/计划刻/方块事件/
// 移动活塞/实体计数指纹，并输出逐刻耗时分布（mean / median / p95 / p99 / max）。
#include "tuff/core/allocator.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/world_eater_pack.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/chunk/litematic.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace tuff;
using Clock = std::chrono::steady_clock;

namespace {

struct Hash {
  std::uint64_t value = 14695981039346656037ULL;
  void add(std::uint64_t n) noexcept {
    for (int i = 0; i < 8; ++i) {
      value = (value ^ (n & 255u)) * 1099511628211ULL;
      n >>= 8;
    }
  }
  void text(std::string_view s) noexcept {
    add(s.size());
    for (char c : s)
      add(static_cast<unsigned char>(c));
  }
  void pos(Pos p) noexcept {
    add(static_cast<std::uint64_t>(static_cast<std::int64_t>(p.x)));
    add(static_cast<std::uint64_t>(static_cast<std::int64_t>(p.y)));
    add(static_cast<std::uint64_t>(static_cast<std::int64_t>(p.z)));
  }
  void state(const BlockState &s) noexcept {
    text(s.name());
    if (s.isSchemaState()) {
      add(s.id());
      return;
    }
    const auto &props = s.properties();
    add(props.size());
    for (const auto &[k, v] : props) {
      text(k);
      text(v);
    }
  }
};

struct Checkpoint {
  int tick = 0;
  std::uint64_t blocksHash = 0;
  std::uint64_t scheduledHash = 0;
  std::uint64_t acceptedEventsHash = 0;
  std::size_t entities = 0;
  std::size_t scheduled = 0;
  std::size_t movingPistons = 0;
};

struct RunResult {
  double totalMs = 0.0;
  double meanMs = 0.0;
  double medianMs = 0.0;
  double p95Ms = 0.0;
  double p99Ms = 0.0;
  double maxMs = 0.0;
  std::size_t finalEntities = 0;
  std::size_t finalScheduled = 0;
  std::size_t finalPistons = 0;
  std::vector<Checkpoint> checkpoints;
};

std::uint64_t hashWorldBlocks(const World &world, int minCx, int minCz,
                              int maxCx, int maxCz) {
  std::vector<std::pair<Pos, BlockState::Id>> entries;
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      const auto chunk = world.snapshotChunk(cx, cz);
      for (std::size_t secIdx = 0; secIdx < chunk.sections.size(); ++secIdx) {
        const auto &sec = chunk.sections[secIdx];
        if (!sec.nonEmpty && sec.blocks.isSingle() &&
            sec.blocks.singleValue() == 0)
          continue;
        const int baseY = world.minY() + static_cast<int>(secIdx) * 16;
        for (int ly = 0; ly < 16; ++ly) {
          for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
              const BlockState::Id id =
                  sec.blocks.get(static_cast<std::size_t>((ly << 8) | (lz << 4) | lx));
              if (id == 0)
                continue;
              const BlockState s = BlockState::fromId(id);
              if (s.isAir())
                continue;
              entries.emplace_back(Pos{cx * 16 + lx, baseY + ly, cz * 16 + lz},
                                   id);
            }
          }
        }
      }
    }
  }
  std::sort(entries.begin(), entries.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  Hash h;
  h.add(entries.size());
  for (const auto &[p, id] : entries) {
    h.pos(p);
    h.state(BlockState::fromId(id));
  }
  return h.value;
}

template <std::size_t SX, std::size_t SZ>
std::uint64_t hashGridBlocks(const FixedGridWorld<SX, SZ> &grid) {
  std::vector<std::pair<Pos, BlockState>> entries;
  const int ox = grid.originX();
  const int oz = grid.originZ();
  const int minY = grid.minY();
  const int maxY = grid.maxY();
  for (int y = minY; y < maxY; ++y) {
    for (int z = oz; z < oz + static_cast<int>(SZ); ++z) {
      for (int x = ox; x < ox + static_cast<int>(SX); ++x) {
        const BlockState s = grid.getBlock({x, y, z});
        if (!s.isAir())
          entries.emplace_back(Pos{x, y, z}, s);
      }
    }
  }
  std::sort(entries.begin(), entries.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  Hash h;
  h.add(entries.size());
  for (const auto &[p, s] : entries) {
    h.pos(p);
    h.state(s);
  }
  return h.value;
}

std::uint64_t hashScheduledTicks(std::vector<ScheduledTick> ticks) {
  std::sort(ticks.begin(), ticks.end(),
            [](const ScheduledTick &a, const ScheduledTick &b) {
              return std::tie(a.pos, a.trigger, a.priority, a.order) <
                     std::tie(b.pos, b.trigger, b.priority, b.order);
            });
  Hash h;
  h.add(ticks.size());
  for (const auto &t : ticks) {
    h.pos(t.pos);
    h.text(t.block.view());
    h.add(static_cast<std::uint64_t>(t.trigger));
    h.add(static_cast<std::uint64_t>(static_cast<std::int64_t>(t.priority)));
  }
  return h.value;
}

void summarize(std::vector<double> &perTick, double totalMs, RunResult &out) {
  std::sort(perTick.begin(), perTick.end());
  out.totalMs = totalMs;
  out.meanMs = totalMs / static_cast<double>(perTick.size());
  out.medianMs = perTick[perTick.size() / 2];
  out.p95Ms = perTick[perTick.size() * 95 / 100];
  out.p99Ms = perTick[perTick.size() * 99 / 100];
  out.maxMs = perTick.back();
}

RunResult runFullWorld(const LitematicImport &imported, int ticks,
                       bool fingerprint) {
  World world;
  importWorld(imported.world, world);
  const int minCx = static_cast<int>(std::floor(imported.min.x / 16.0)) - 2;
  const int minCz = static_cast<int>(std::floor(imported.min.z / 16.0)) - 2;
  const int maxCx =
      static_cast<int>(std::floor((imported.maxExclusive.x - 1) / 16.0)) + 2;
  const int maxCz =
      static_cast<int>(std::floor((imported.maxExclusive.z - 1) / 16.0)) + 2;
  for (int x = minCx; x <= maxCx; ++x)
    for (int z = minCz; z <= maxCz; ++z)
      world.loadChunk(x, z);

  const Pos clicked{2, 101, 3};
  const auto old = world.getBlock(clicked);
  if (!old.is(Blocks::NOTE_BLOCK))
    throw std::runtime_error("World: activation (2,101,3) is not note_block");
  const auto tuned = old.with(
      "note", std::to_string((std::stoi(old.get("note", "0")) + 1) % 25));
  world.setBlock(clicked, tuned, 3);
  if (isAirState(world.getBlock(clicked.relative(Direction::Up))))
    world.blockEvent(clicked, old.name(), 0, 0);

  Hash acceptedEvents;
  if (fingerprint) {
    world.observers().blockEventObserver = [&](const BlockEvent &e) {
      acceptedEvents.add(static_cast<std::uint64_t>(world.gameTime()));
      acceptedEvents.pos(e.pos);
      acceptedEvents.text(e.block.view());
      acceptedEvents.add(static_cast<std::uint64_t>(e.type));
      acceptedEvents.add(static_cast<std::uint64_t>(e.data));
    };
  }

  RunResult result;
  std::vector<double> perTick;
  perTick.reserve(static_cast<std::size_t>(ticks));
  double total = 0.0;
  for (int t = 1; t <= ticks; ++t) {
    const auto start = Clock::now();
    world.tick();
    world.log.clear();
    const double ms =
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    total += ms;
    perTick.push_back(ms);
    if (fingerprint && (t % 250 == 0 || t == ticks)) {
      result.checkpoints.push_back(Checkpoint{
          t,
          hashWorldBlocks(world, minCx, minCz, maxCx, maxCz),
          hashScheduledTicks(world.scheduledTicks()),
          acceptedEvents.value,
          world.entities.size(),
          world.scheduledTickCount(),
          world.pistonEntityCount(),
      });
    }
  }
  result.finalEntities = world.entities.size();
  result.finalScheduled = world.scheduledTickCount();
  result.finalPistons = world.pistonEntityCount();
  summarize(perTick, total, result);
  return result;
}

RunResult runFixedGridWorld(const LitematicImport &imported, int ticks,
                            bool fingerprint) {
  constexpr std::size_t kSpan = 864;
  const int ox = imported.min.x - 32;
  const int oz = imported.min.z - 32;
  const int minY = -64;
  const int maxY = 256;

  auto gridPtr =
      std::make_unique<FixedGridWorld<kSpan, kSpan>>(minY, maxY, ox, oz);
  auto &grid = *gridPtr;
  world_eater_pack::registerWorldEaterPack(grid.behaviours());
  grid.finalizeBehaviours();

  for (const auto &[pos, state] : imported.world.blocks) {
    if (!grid.rawSetBlock(pos, state))
      throw std::runtime_error("FixedGridWorld: block out of grid bounds");
  }
  for (const auto &tag : imported.world.entities) {
    if (!tag.isCompound())
      continue;
    const auto *idTag = tag.get("id");
    const auto *posTag = tag.get("Pos");
    if (!idTag || !idTag->isString() || !posTag || !posTag->isList() ||
        posTag->asList().size() < 3)
      continue;
    const std::string &id = idTag->asString();
    const Vec3 pos{posTag->asList()[0].asReal(),
                   posTag->asList()[1].asReal(),
                   posTag->asList()[2].asReal()};
    Vec3 motion{};
    if (const auto *mTag = tag.get("Motion");
        mTag && mTag->isList() && mTag->asList().size() >= 3) {
      motion = {mTag->asList()[0].asReal(), mTag->asList()[1].asReal(),
                mTag->asList()[2].asReal()};
    }
    if (id == "minecraft:minecart" || id == "minecart") {
      auto e = GridEntity::makeMinecart(pos);
      e.deltaMovement = motion;
      if (const auto *rTag = tag.get("Rotation");
          rTag && rTag->isList() && rTag->asList().size() >= 2) {
        e.yaw = static_cast<float>(rTag->asList()[0].asReal());
        e.oldYaw = e.yaw;
        e.pitch = static_cast<float>(rTag->asList()[1].asReal());
      }
      grid.addGridEntity(std::move(e));
    } else if (id == "minecraft:tnt" || id == "tnt") {
      grid.addGridEntity(GridEntity::makePrimedTnt(pos, motion, 80));
    }
  }

  const Pos clicked{2, 101, 3};
  const auto old = grid.getBlock(clicked);
  if (!old.is(Blocks::NOTE_BLOCK))
    throw std::runtime_error(
        "FixedGridWorld: activation (2,101,3) is not note_block");
  const auto tuned = old.with(
      "note", std::to_string((std::stoi(old.get("note", "0")) + 1) % 25));
  grid.setBlock(clicked, tuned, 3);
  if (isAirState(grid.getBlock(clicked.relative(Direction::Up))))
    grid.blockEvent(clicked, old.block(), 0, 0);

  Hash acceptedEvents;
  if (fingerprint) {
    grid.blockEventAcceptedObserver = [&](const BlockEvent &e) {
      acceptedEvents.add(static_cast<std::uint64_t>(grid.gameTime()));
      acceptedEvents.pos(e.pos);
      acceptedEvents.text(e.block.view());
      acceptedEvents.add(static_cast<std::uint64_t>(e.type));
      acceptedEvents.add(static_cast<std::uint64_t>(e.data));
    };
  }

  RunResult result;
  std::vector<double> perTick;
  perTick.reserve(static_cast<std::size_t>(ticks));
  double total = 0.0;
  for (int t = 1; t <= ticks; ++t) {
    const auto start = Clock::now();
    grid.tick();
    grid.log.clear();
    const double ms =
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    total += ms;
    perTick.push_back(ms);
    if (fingerprint && (t % 250 == 0 || t == ticks)) {
      result.checkpoints.push_back(Checkpoint{
          t,
          hashGridBlocks(grid),
          hashScheduledTicks(grid.scheduledTicks()),
          acceptedEvents.value,
          grid.gridEntityCount(),
          grid.scheduledTickCount(),
          grid.pistonEntityCount(),
      });
    }
  }
  result.finalEntities = grid.gridEntityCount();
  result.finalScheduled = grid.scheduledTickCount();
  result.finalPistons = grid.pistonEntityCount();
  summarize(perTick, total, result);
  return result;
}

void printResult(const char *label, const RunResult &r, int ticks) {
  std::printf(
      "[%s] ticks=%d total_ms=%.3f mean_ms=%.3f median_ms=%.3f p95_ms=%.3f "
      "p99_ms=%.3f max_ms=%.3f final_entities=%zu final_scheduled=%zu "
      "final_pistons=%zu\n",
      label, ticks, r.totalMs, r.meanMs, r.medianMs, r.p95Ms, r.p99Ms, r.maxMs,
      r.finalEntities, r.finalScheduled, r.finalPistons);
  for (const auto &cp : r.checkpoints) {
    std::printf(
        "  [%s] tick=%d blocks=%016llx scheduled=%016llx events=%016llx "
        "entities=%zu sched_n=%zu pistons=%zu\n",
        label, cp.tick, static_cast<unsigned long long>(cp.blocksHash),
        static_cast<unsigned long long>(cp.scheduledHash),
        static_cast<unsigned long long>(cp.acceptedEventsHash), cp.entities,
        cp.scheduled, cp.movingPistons);
  }
}

} // namespace

int main(int argc, char **argv) {
  try {
    if (argc < 2) {
      std::fprintf(stderr,
                   "usage: tuff_world_eater_grid_benchmark <litematic> [ticks] "
                   "[--fingerprint] [--grid-only]\n");
      return 2;
    }
    int ticks = 1000;
    bool fingerprint = false;
    bool gridOnly = false;
    for (int i = 2; i < argc; ++i) {
      std::string_view arg(argv[i]);
      if (arg == "--fingerprint") {
        fingerprint = true;
      } else if (arg == "--grid-only") {
        gridOnly = true;
      } else {
        ticks = std::stoi(std::string(arg));
      }
    }

    LitematicOptions options;
    auto imported = loadLitematic(std::filesystem::path(argv[1]), options);
    std::printf("LITEMATIC min=(%d,%d,%d) maxExcl=(%d,%d,%d) blocks=%zu "
                "entities=%zu allocator=%s\n",
                imported.min.x, imported.min.y, imported.min.z,
                imported.maxExclusive.x, imported.maxExclusive.y,
                imported.maxExclusive.z, imported.world.blocks.size(),
                imported.world.entities.size(), memory::backend());

    const RunResult gridRes = runFixedGridWorld(imported, ticks, fingerprint);
    printResult("FixedGridWorld<864,864>", gridRes, ticks);

    if (!gridOnly) {
      const RunResult worldRes = runFullWorld(imported, ticks, fingerprint);
      printResult("World", worldRes, ticks);
      std::printf("SPEEDUP World/FixedGridWorld = %.3fx (mean %.3f ms -> %.3f ms)\n",
                  worldRes.totalMs / gridRes.totalMs, worldRes.meanMs,
                  gridRes.meanMs);
      if (fingerprint) {
        bool allMatch = (worldRes.checkpoints.size() ==
                         gridRes.checkpoints.size());
        for (std::size_t i = 0;
             i < std::min(worldRes.checkpoints.size(),
                          gridRes.checkpoints.size());
             ++i) {
          const auto &w = worldRes.checkpoints[i];
          const auto &g = gridRes.checkpoints[i];
          const bool match = (w.blocksHash == g.blocksHash &&
                              w.scheduledHash == g.scheduledHash &&
                              w.acceptedEventsHash == g.acceptedEventsHash &&
                              w.entities == g.entities &&
                              w.scheduled == g.scheduled &&
                              w.movingPistons == g.movingPistons);
          std::printf("PARITY tick=%d: %s\n", w.tick,
                      match ? "EXACT MATCH" : "DIFF");
          if (!match)
            allMatch = false;
        }
        std::printf("OVERALL_PARITY: %s\n",
                    allMatch ? "100% BIT-FOR-BIT MATCH" : "MISMATCH");
      }
    }
    return 0;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "ERROR: %s\n", e.what());
    return 1;
  }
}
