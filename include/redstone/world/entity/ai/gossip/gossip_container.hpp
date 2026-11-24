#pragma once
/// @file gossip_container.hpp
/// @brief 对齐 Minecraft Java Edition 26.1 的村民八卦声誉容器（`GossipType` 与 `GossipContainer`）。

#include "redstone/core/flat_hash_map.hpp"
#include "redstone/core/nbt.hpp"
#include "redstone/world/entity/entity_data.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

namespace redstone {

class Random;

/// 对齐 26.1 `net.minecraft.world.entity.ai.gossip.GossipType`。
enum class GossipType : std::uint8_t {
  MajorNegative = 0,
  MinorNegative = 1,
  MinorPositive = 2,
  MajorPositive = 3,
  Trading = 4,
};

inline constexpr std::size_t kGossipTypeCount = 5;

/// 八卦类型静态元数据（对齐 `GossipType` 枚举字段）。
struct GossipTypeSpec {
  GossipType type = GossipType::MajorNegative;
  std::string_view id;
  int weight = 0;
  int max = 0;
  int decayPerDay = 0;
  int decayPerTransfer = 0;
};

inline constexpr int kGossipReputationChangePerEvent = 25;
inline constexpr int kGossipReputationChangePerEverlastingMemory = 20;
inline constexpr int kGossipReputationChangePerTrade = 2;

const GossipTypeSpec &gossipTypeSpec(GossipType type) noexcept;
std::string_view gossipTypeName(GossipType type) noexcept;
std::optional<GossipType> gossipTypeFromName(std::string_view name) noexcept;

/// 对 `EntityUuid`（`std::array<std::int32_t, 4>`）提供的扁平哈希函数（避免与 `entity_section_manager.hpp` 的 `EntityUuidHash` 重定义）。
struct GossipUuidHash {
  std::uint64_t operator()(const EntityUuid &uuid) const noexcept {
    std::uint64_t h = 0x9E3779B97F4A7C15ULL;
    for (std::int32_t word : uuid) {
      const std::uint64_t v = static_cast<std::uint32_t>(word);
      h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    }
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return h ^ (h >> 31);
  }
};

/// 村民八卦声誉容器，对齐 26.1 `net.minecraft.world.entity.ai.gossip.GossipContainer`。
class GossipContainer {
public:
  static constexpr int kDiscardThreshold = 2;

  void add(const EntityUuid &target, GossipType type, int amount);
  void remove(const EntityUuid &target, GossipType type, int amount);
  void remove(const EntityUuid &target, GossipType type);
  void remove(GossipType type);

  void decay();

  int getReputation(const EntityUuid &target,
                    const std::function<bool(GossipType)> &filter = {}) const;
  int getCountForType(GossipType type,
                      const std::function<bool(double)> &predicate) const;

  void transferFrom(const GossipContainer &source, Random &random,
                    int maxCount);
  void putAll(const GossipContainer &other);

  nbt::Tag save() const;
  void load(const nbt::Tag &listTag);

  bool empty() const noexcept { return gossips_.empty(); }
  void clear() noexcept { gossips_.clear(); }

private:
  struct EntityGossips {
    std::array<int, kGossipTypeCount> values{};

    bool isEmpty() const noexcept;
    int weightedValue(const std::function<bool(GossipType)> &filter) const;
    void decay();
    void makeSureValueIsntTooLowOrTooHigh(GossipType type);
  };

  FlatHashMap<EntityUuid, EntityGossips, GossipUuidHash> gossips_;
};

} // namespace redstone
