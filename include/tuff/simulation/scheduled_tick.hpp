#pragma once
// 计划刻基础值类型与排序比较器（零 World/Entity 依赖）：
// 定义 `ScheduledTick`、`ScheduledTickDrainOrder`、`ScheduledTickIntraOrder`，
// 以及 2^64 回绕子刻计数 `nextSubTick` 与 64 位压缩坐标打包 `packTickPos`/`unpackTickPos`。
#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"

#include <bit>
#include <cstdint>

namespace tuff {

// Java 的 long 算术按 2^64 模回绕（包括 subTickCount++）；
// 通过无符号加法 + bit_cast 复现该语义并规避 C++ 有符号溢出未定义行为。
inline std::int64_t nextSubTick(std::int64_t value) noexcept {
  auto bits = std::bit_cast<std::uint64_t>(value);
  return std::bit_cast<std::int64_t>(bits + std::uint64_t{1});
}

// 将三维坐标压缩打包为原版 BlockPos.asLong() 的 64 位位域（X:26位, Z:26位, Y:12位），
// 使 TickKey 保持 16 字节紧凑布局并快速判重。
constexpr std::uint64_t packTickPos(Pos pos) noexcept {
  return ((static_cast<std::uint64_t>(pos.x) & 0x3FFFFFFull) << 38) |
         ((static_cast<std::uint64_t>(pos.z) & 0x3FFFFFFull) << 12) |
         (static_cast<std::uint64_t>(pos.y) & 0xFFFull);
}

constexpr Pos unpackTickPos(std::uint64_t packed) noexcept {
  return Pos{
      static_cast<int>(static_cast<std::int64_t>(packed) >> 38),
      static_cast<int>(static_cast<std::int64_t>(packed << 52) >> 52),
      static_cast<int>(static_cast<std::int64_t>(packed << 26) >> 38),
  };
}

// 计划刻条目（对应原版 `ScheduledTick`）：按目标刻 `trigger`、优先级 `priority` 与全局单调序号 `order` 排序。
struct ScheduledTick {
  Pos pos;
  BlockRef block;
  std::int64_t trigger = 0;
  int priority = 0;
  std::int64_t order = 0;
  bool operator==(const ScheduledTick &) const = default;
};

// 对应原版 `ScheduledTick.DRAIN_ORDER` 与 `ScheduledTick.INTRA_TICK_DRAIN_ORDER`：
// 两者均实现为最小堆反向比较器（因为 `std::priority_queue` 将“较大元素”置于堆顶）。
// `DrainOrder` 在跨刻队列中按 `(trigger, priority, order)` 排出到期刻；
// `IntraOrder` 则在已归入当前刻的同刻容器内仅按 `(priority, order)` 排出。
struct ScheduledTickDrainOrder {
  bool operator()(const ScheduledTick &a, const ScheduledTick &b) const;
};

struct ScheduledTickIntraOrder {
  bool operator()(const ScheduledTick &a, const ScheduledTick &b) const;
};

} // namespace tuff
