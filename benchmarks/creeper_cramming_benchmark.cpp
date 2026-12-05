// 4x4 密闭房间内 N 只苦力怕相互挤压基准（关闭实体挤压伤害 maxEntityCramming=0）。
//
// 场景：
//   - 3x3 强加载区块 (cx, cz in [-1, 1])；
//   - 4x4 净空密闭石室：地板 y=63，室内净空 x in [0,3], z in [0,3], y in [64,66]，
//     四周墙壁与顶盖 y=67 均为 minecraft:stone，确保苦力怕无法逃逸且不会窒息；
//   - 规则：Difficulty::Normal，maxEntityCramming=0，关闭自然刷怪/昼夜/天气/随机刻；
//   - N 从 startN(100) 到 maxN(3000)，每 stepN(100) 一档；每档先预热（首档 100 刻，
//     后续档 40 刻）再测 100 刻完整 world.tick()；
//   - 若某档测速窗口平均 MSPT >= stopMspt(100.0 ms)，立即停止后续档位。

#include "tuff/core/allocator.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tuff;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  int startN = 100;
  int maxN = 3000;
  int stepN = 100;
  int firstWarmupTicks = 100;
  int stepWarmupTicks = 40;
  int measureTicks = 100;
  double stopMspt = 100.0;
};

Options parseArgs(int argc, char **argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto next = [&](const char *flag) -> std::string {
      if (i + 1 >= argc)
        throw std::runtime_error(std::string("missing value for ") + flag);
      return argv[++i];
    };
    if (arg == "--start") {
      opt.startN = std::stoi(next("--start"));
    } else if (arg == "--max") {
      opt.maxN = std::stoi(next("--max"));
    } else if (arg == "--step") {
      opt.stepN = std::stoi(next("--step"));
    } else if (arg == "--first-warmup") {
      opt.firstWarmupTicks = std::stoi(next("--first-warmup"));
    } else if (arg == "--warmup") {
      opt.stepWarmupTicks = std::stoi(next("--warmup"));
    } else if (arg == "--ticks") {
      opt.measureTicks = std::stoi(next("--ticks"));
    } else if (arg == "--stop-mspt") {
      opt.stopMspt = std::stod(next("--stop-mspt"));
    } else {
      throw std::runtime_error("unknown option: " + std::string(arg));
    }
  }
  if (opt.startN <= 0 || opt.stepN <= 0 || opt.maxN < opt.startN ||
      opt.measureTicks <= 0 || opt.stopMspt <= 0.0) {
    throw std::runtime_error("invalid benchmark range or threshold");
  }
  return opt;
}

void buildRoom(World &world) {
  for (int cx = -1; cx <= 1; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
  const BlockState stone = Blocks::STONE.defaultState();
  const BlockState air = airState();
  // Floor (y=63) and ceiling (y=67) covering [-1, 4] x [-1, 4].
  for (int x = -1; x <= 4; ++x) {
    for (int z = -1; z <= 4; ++z) {
      world.rawSetBlock({x, 63, z}, stone);
      world.rawSetBlock({x, 67, z}, stone);
    }
  }
  // Walls (x in {-1, 4} or z in {-1, 4}) and 4x4x3 interior air (y in [64, 66]).
  for (int y = 64; y <= 66; ++y) {
    for (int x = -1; x <= 4; ++x) {
      for (int z = -1; z <= 4; ++z) {
        const bool isWall = (x == -1 || x == 4 || z == -1 || z == 4);
        world.rawSetBlock({x, y, z}, isWall ? stone : air);
      }
    }
  }
}

void spawnCreepers(World &world, int fromIdx, int count) {
  for (int i = 0; i < count; ++i) {
    const int idx = fromIdx + i;
    const double rx =
        0.5 + static_cast<double>(idx % 4) * 0.9 +
        static_cast<double>(((idx / 16) % 5) - 2) * 0.05;
    const double rz =
        0.5 + static_cast<double>((idx / 4) % 4) * 0.9 +
        static_cast<double>(((idx / 80) % 5) - 2) * 0.05;
    auto creeper = std::make_shared<Creeper>();
    creeper->position = {rx, 64.0, rz};
    creeper->onGround = true;
    creeper->setPersistenceRequired();
    world.addEntity(std::move(creeper));
  }
}

std::size_t countAliveCreepers(const World &world) {
  std::size_t alive = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->typeName() == "minecraft:creeper") {
      ++alive;
    }
  }
  return alive;
}

double percentile(const std::vector<double> &sorted, double p) {
  if (sorted.empty())
    return 0.0;
  const double idx = p * static_cast<double>(sorted.size() - 1);
  const auto lo = static_cast<std::size_t>(std::floor(idx));
  const auto hi = static_cast<std::size_t>(std::ceil(idx));
  if (lo == hi)
    return sorted[lo];
  const double f = idx - static_cast<double>(lo);
  return sorted[lo] * (1.0 - f) + sorted[hi] * f;
}

} // namespace

int main(int argc, char **argv) {
  try {
    const Options opt = parseArgs(argc, argv);
    World world;
    world.setDifficulty(Difficulty::Normal);
    world.rules.maxEntityCramming = 0;
    world.rules.spawnMobs = false;
    world.rules.advanceTime = false;
    world.rules.advanceWeather = false;
    world.rules.randomTickSpeed = 0;
    buildRoom(world);

    std::printf(
        "CRAMMING_BENCH engine=tuffmc allocator=%s room=4x4x3 "
        "max_entity_cramming=%d start=%d max=%d step=%d first_warmup=%d "
        "warmup=%d ticks=%d stop_mspt=%.1f\n",
        memory::backend(), world.rules.maxEntityCramming, opt.startN, opt.maxN,
        opt.stepN, opt.firstWarmupTicks, opt.stepWarmupTicks, opt.measureTicks,
        opt.stopMspt);
    std::fflush(stdout);

    int spawnedTotal = 0;
    int stoppedAt = opt.maxN;
    const char *reason = "completed";

    for (int targetN = opt.startN; targetN <= opt.maxN; targetN += opt.stepN) {
      const int delta = targetN - spawnedTotal;
      if (delta > 0) {
        spawnCreepers(world, spawnedTotal, delta);
        spawnedTotal += delta;
      }
      const int warmup =
          (targetN == opt.startN) ? opt.firstWarmupTicks : opt.stepWarmupTicks;
      for (int t = 0; t < warmup; ++t) {
        world.tick();
        world.log.clear();
      }

      std::vector<double> samples;
      samples.reserve(static_cast<std::size_t>(opt.measureTicks));
      double sumMs = 0.0;
      for (int t = 0; t < opt.measureTicks; ++t) {
        const auto t0 = Clock::now();
        world.tick();
        world.log.clear();
        const double ms =
            std::chrono::duration<double, std::milli>(Clock::now() - t0)
                .count();
        sumMs += ms;
        samples.push_back(ms);
      }
      std::sort(samples.begin(), samples.end());
      const double meanMs = sumMs / static_cast<double>(opt.measureTicks);
      const double medianMs = percentile(samples, 0.50);
      const double p95Ms = percentile(samples, 0.95);
      const double maxMs = samples.back();
      const std::size_t alive = countAliveCreepers(world);

      std::printf("CRAMMING_ROW n=%d alive=%zu ticks=%d mean_ms=%.4f "
                  "median_ms=%.4f p95_ms=%.4f max_ms=%.4f\n",
                  targetN, alive, opt.measureTicks, meanMs, medianMs, p95Ms,
                  maxMs);
      std::fflush(stdout);

      if (meanMs >= opt.stopMspt) {
        stoppedAt = targetN;
        reason = "mspt_threshold";
        break;
      }
    }

    std::printf("CRAMMING_DONE stopped_at_n=%d reason=%s\n", stoppedAt, reason);
    std::fflush(stdout);
    return 0;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "creeper_cramming_benchmark: %s\n", e.what());
    return 2;
  }
}
