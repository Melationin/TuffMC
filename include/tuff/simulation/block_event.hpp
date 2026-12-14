#pragma once
// 方块事件值类型与哈希器（零 World/Entity 依赖）：
// 对应原版 `BlockEventData`（如活塞伸/缩、音符盒发声、末影箱开合等）。
#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"

#include <cstddef>

namespace tuff {

// 方块事件队列条目（对应原版 `BlockEventData`，如活塞伸/缩、音符盒发声）。
struct BlockEvent {
  Pos pos;
  BlockRef block;
  int type = 0, data = 0;
  bool operator==(const BlockEvent &) const = default;
};

struct BlockEventHash {
  std::size_t operator()(const BlockEvent &event) const;
};

} // namespace tuff
