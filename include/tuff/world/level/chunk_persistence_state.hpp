#pragma once
// 单个受管常驻区块的持久化状态（`ChunkPersistenceState`），由 `ChunkHolder::persistence_` 懒分配持有。
// 存在原因：将驻留区块的脏版本追踪、增量补丁、队列去重位标记与冷却调度收敛到 `ChunkHolder` 上，
// 非驻留或生成缓冲 `ProtoChunk` 仅支付 8 字节空指针开销。

#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tuff {

struct ChunkPersistenceState {

  static constexpr std::uint16_t kAutosaveQueued = 1u << 0;
  static constexpr std::uint16_t kDemandSaveQueued = 1u << 1;
  static constexpr std::uint16_t kEvictionRetryQueued = 1u << 2;
  static constexpr std::uint16_t kSavingInFlight = 1u << 3;
  static constexpr std::uint16_t kHeldDynamicQueued = 1u << 4;
  static constexpr std::uint16_t kNoDemandDynamicQueued = 1u << 5;
  static constexpr std::uint16_t kPendingLightSave = 1u << 6;
  static constexpr std::uint16_t kLightNotified = 1u << 7;
  static constexpr std::uint16_t kTickTimeSensitive = 1u << 8;
  static constexpr std::uint16_t kCooldownScheduled = 1u << 9;
  static constexpr std::uint16_t kDynamicBlocked = 1u << 10;
  static constexpr std::uint16_t kControllerDirtyPending = 1u << 11;
  static constexpr std::uint16_t kHasDemand = 1u << 12;

  std::uint64_t epoch = 0;
  std::uint64_t dirtyVersion = 0;
  std::uint64_t savedDirtyVersion = 0;
  std::uint64_t inFlightVersion = 0;
  std::uint64_t failedVersion = 0;
  std::uint64_t terrainDirtyVersion = 0;
  std::uint64_t savedTerrainVersion = 0;
  std::uint64_t inFlightTerrainVersion = 0;
  std::uint64_t poiDirtyRevision = 0;
  std::uint64_t inFlightPoiVersion = 0;
  std::uint64_t inFlightPoiRevision = 0;
  std::int64_t lastObservedGameTime = 0;
  std::int64_t transientEventRetryTime = 0;
  std::uint64_t savedBlockLightRevision = 0;
  std::uint64_t savedSkyLightRevision = 0;

  std::uint16_t flags = 0;
  bool poiSlotPresent = false;
  bool poiDirty = false;
  bool transientEventRetryScheduled = false;
  bool entityDataReady = false;
  bool entitySlotPresent = false;
  bool initialLightComplete = false;
  bool initialLightBaselineRecorded = false;
  bool needsLightSave = false;
  bool generated = false;
  bool directEncode = false;
  bool hadPostProcessing = false;

  int writableSectionBase = 0;
  std::uint64_t writableSectionMask = 0;
  std::vector<int> writableSectionOverflow;

  std::string entityDataDetail;
  // 按区段追踪待保存/在途/失败重试的方块修改掩码（O(1) 位操作，消除 std::map 红黑树）。
  std::uint64_t dirtySectionMask = 0;
  std::uint64_t inFlightSectionMask = 0;
  std::uint64_t retainedSectionMask = 0;
  std::vector<int> dirtySectionOverflow;
  std::vector<int> inFlightSectionOverflow;
  std::vector<int> retainedSectionOverflow;
  std::chrono::steady_clock::time_point nextSaveAttempt{};
  std::string blocker;

  constexpr bool hasFlag(std::uint16_t mask) const noexcept {
    return (flags & mask) != 0;
  }
  constexpr void setFlag(std::uint16_t mask) noexcept { flags |= mask; }
  constexpr void clearFlag(std::uint16_t mask) noexcept {
    flags &= static_cast<std::uint16_t>(~mask);
  }
  constexpr bool setFlagEdge(std::uint16_t mask) noexcept {
    if (hasFlag(mask))
      return false;
    setFlag(mask);
    return true;
  }
  constexpr bool clearFlagEdge(std::uint16_t mask) noexcept {
    if (!hasFlag(mask))
      return false;
    clearFlag(mask);
    return true;
  }

  constexpr bool isDirty() const noexcept {
    return dirtyVersion > savedDirtyVersion;
  }
  constexpr bool hasDemand() const noexcept {
    return hasFlag(kHasDemand);
  }
  constexpr void setHasDemand(bool value) noexcept {
    if (value)
      setFlag(kHasDemand);
    else
      clearFlag(kHasDemand);
  }

  void initWritableSections(int minSectionY) noexcept {
    writableSectionBase = minSectionY;
    writableSectionMask = 0;
    writableSectionOverflow.clear();
  }

  void markSectionWritable(int sectionY) {
    const int offset = sectionY - writableSectionBase;
    if (offset >= 0 && offset < 64) {
      writableSectionMask |= (std::uint64_t{1} << offset);
      return;
    }
    if (std::find(writableSectionOverflow.begin(),
                  writableSectionOverflow.end(),
                  sectionY) == writableSectionOverflow.end()) {
      writableSectionOverflow.push_back(sectionY);
    }
  }

  bool isSectionWritable(int sectionY) const noexcept {
    const int offset = sectionY - writableSectionBase;
    if (offset >= 0 && offset < 64)
      return (writableSectionMask & (std::uint64_t{1} << offset)) != 0;
    if (writableSectionOverflow.empty()) [[likely]]
      return false;
    return std::find(writableSectionOverflow.begin(),
                     writableSectionOverflow.end(),
                     sectionY) != writableSectionOverflow.end();
  }

  void markSectionDirty(int sectionY) {
    const int offset = sectionY - writableSectionBase;
    if (offset >= 0 && offset < 64) {
      dirtySectionMask |= (std::uint64_t{1} << offset);
      return;
    }
    if (std::find(dirtySectionOverflow.begin(), dirtySectionOverflow.end(),
                  sectionY) == dirtySectionOverflow.end()) {
      dirtySectionOverflow.push_back(sectionY);
    }
  }

  bool hasDirtySections() const noexcept {
    return dirtySectionMask != 0 || !dirtySectionOverflow.empty();
  }
  bool hasRetainedSections() const noexcept {
    return retainedSectionMask != 0 || !retainedSectionOverflow.empty();
  }
  bool hasInFlightSections() const noexcept {
    return inFlightSectionMask != 0 || !inFlightSectionOverflow.empty();
  }
  std::size_t dirtySectionCount() const noexcept {
    return static_cast<std::size_t>(std::popcount(dirtySectionMask)) +
           dirtySectionOverflow.size();
  }
  std::size_t retainedSectionCount() const noexcept {
    return static_cast<std::size_t>(std::popcount(retainedSectionMask)) +
           retainedSectionOverflow.size();
  }
  std::size_t inFlightSectionCount() const noexcept {
    return static_cast<std::size_t>(std::popcount(inFlightSectionMask)) +
           inFlightSectionOverflow.size();
  }
};

} // namespace tuff
