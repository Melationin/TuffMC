#pragma once
/// @file loot_context.hpp
/// @brief 26.1 `LootParams`、`LootContext` 与零堆分配战利品随机源适配器。
///
/// 源码对照：`net.minecraft.world.level.storage.loot.LootParams` 与
/// `net.minecraft.world.level.storage.loot.LootContext`。

#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/entity_data.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/loot/random_sequences.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace tuff {

namespace loot_detail {
std::int32_t javaFloorInt(double value) noexcept;
Pos containingBlockPos(const Vec3 &position) noexcept;
nbt::Tag makeNbtList(std::vector<nbt::Tag> entries);

inline std::int32_t javaMathRound(float value) noexcept {
  return javaFloorInt(static_cast<double>(value) + 0.5);
}

constexpr std::int32_t wrapAdd32(std::int32_t a, std::int32_t b) noexcept {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) +
                                   static_cast<std::uint32_t>(b));
}

constexpr std::int32_t wrapMul32(std::int32_t a, std::int32_t b) noexcept {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) *
                                   static_cast<std::uint32_t>(b));
}
} // namespace loot_detail

class BlockEntity;
class Entity;
class LootTable;
class LootTableRegistry;
class World;
struct DamageSource;

enum class LootContextTarget : std::uint8_t {
  // Keep the existing LootEntityTarget values for the first four entries.
  This = 0,
  Attacker = 1,
  DirectAttacker = 2,
  AttackingPlayer = 3,
  TargetEntity,
  InteractingEntity,
  BlockEntity,
  Tool,
  None,
};

std::optional<LootContextTarget>
decodeLootTarget(std::string_view name) noexcept;

/// 零堆分配的 `ItemStack` 输出接收器（对应 Java `Consumer<ItemStack>`）。
struct LootStackSink {
  void *ctx = nullptr;
  void (*emitFn)(void *ctx, ItemStack stack) = nullptr;

  void operator()(ItemStack stack) const {
    if (emitFn)
      emitFn(ctx, std::move(stack));
  }
};

/// 零堆分配的战利品随机源适配器：统一包装 26.1 `worldgen::RandomSource`、
/// `RandomSequences::DirtyMarkingRandomSource`、显式种子 `LegacyRandomSource`
/// 以及引擎既有的 `Random`（48-bit LCG）。
class LootRng {
public:
  LootRng() noexcept = default;
  explicit LootRng(worldgen::RandomSource *source) noexcept
      : storage_(source) {}
  explicit LootRng(Random *legacy) noexcept : storage_(legacy) {}
  explicit LootRng(RandomSequences::DirtyMarkingRandomSource ownedSeq) noexcept
      : storage_(std::move(ownedSeq)) {}
  explicit LootRng(worldgen::LegacyRandomSource ownedLegacy) noexcept
      : storage_(ownedLegacy) {}
  explicit LootRng(worldgen::XoroshiroRandomSource ownedXoro) noexcept
      : storage_(ownedXoro) {}

  bool valid() const noexcept {
    return !std::holds_alternative<std::monostate>(storage_);
  }

  std::int32_t nextInt();
  std::int32_t nextInt(std::int32_t bound);
  std::int64_t nextLong();
  bool nextBoolean();
  float nextFloat();
  double nextDouble();

  /// 对应 `Mth.nextInt(RandomSource, int minInclusive, int maxInclusive)`。
  std::int32_t nextIntBetweenInclusive(std::int32_t minInclusive,
                                       std::int32_t maxInclusive);
  /// 对应 `Mth.nextFloat(RandomSource, float min, float max)`。
  float nextFloatBetween(float min, float max);

private:
  std::variant<std::monostate, worldgen::RandomSource *, Random *,
               RandomSequences::DirtyMarkingRandomSource,
               worldgen::LegacyRandomSource, worldgen::XoroshiroRandomSource>
      storage_;
};

/// 紧凑零堆分配的战利品参数集（对应 `net.minecraft.world.level.storage.loot.LootParams`）。
struct LootParams {
  using DynamicDropCallback = void (*)(void *userData,
                                       std::string_view location,
                                       LootStackSink &sink);

  World *world = nullptr;
  std::optional<Vec3> origin;
  Entity *thisEntity = nullptr;
  Entity *attackingEntity = nullptr;
  Entity *directAttackingEntity = nullptr;
  Entity *lastDamagePlayer = nullptr;
  const Entity *targetEntity = nullptr;
  const Entity *interactingEntity = nullptr;
  const DamageSource *damageSource = nullptr;
  std::optional<BlockState> blockState;
  const BlockEntity *blockEntity = nullptr;
  const ItemStack *tool = nullptr;
  std::optional<float> explosionRadius;
  float luck = 0.0f;
  int enchantmentLevel = 0;
  bool enchantmentActive = false;

  DynamicDropCallback dynamicDropCallback = nullptr;
  void *dynamicDropUserData = nullptr;

  /// 可选显式 RNG 覆盖；为空时由 `LootTable` 根据 `random_sequence` 从
  /// `World::randomSequences()` 或 `World::random` 自动派生。
  Random *legacyRandom = nullptr;
  worldgen::RandomSource *randomSource = nullptr;
  bool additionalCostComponentAllowed = false;

  const Entity *entity(LootContextTarget target) const noexcept;

  void addDynamicDrops(std::string_view location, LootStackSink &sink) const {
    if (dynamicDropCallback)
      dynamicDropCallback(dynamicDropUserData, location, sink);
  }
};

/// 战利品表求值上下文（对应 `net.minecraft.world.level.storage.loot.LootContext`）。
/// 使用内联固定深度栈追踪已访问表以防止循环引用，常规深度下零堆分配。
class LootContext {
public:
  static constexpr std::size_t kInlineVisitedCapacity = 32;
  static constexpr std::size_t kMaxLootTableNestingDepth = 64;

  class Builder {
  public:
    explicit Builder(const LootParams &params) noexcept : params_(params) {}

    /// 对应 `LootContext.Builder.withOptionalRandomSeed(long)`：
    /// 非零种子构造独立 `LegacyRandomSource(seed)`（匹配 `RandomSource.create(seed)`）。
    Builder &withOptionalRandomSeed(std::int64_t seed) noexcept {
      if (seed != 0)
        seedOverride_ = seed;
      return *this;
    }

    Builder &withOptionalRandomSource(worldgen::RandomSource *source) noexcept {
      randomSourceOverride_ = source;
      return *this;
    }

    Builder &withOptionalLegacyRandom(Random *legacy) noexcept {
      legacyRandomOverride_ = legacy;
      return *this;
    }

    Builder &withRegistry(const LootTableRegistry *registry) noexcept {
      registryOverride_ = registry;
      return *this;
    }

    LootContext create(std::optional<std::string_view> randomSequenceKey = {}) const;

  private:
    LootParams params_;
    std::optional<std::int64_t> seedOverride_;
    worldgen::RandomSource *randomSourceOverride_ = nullptr;
    Random *legacyRandomOverride_ = nullptr;
    const LootTableRegistry *registryOverride_ = nullptr;
  };

  LootContext(const LootParams &params, LootRng rng,
              const LootTableRegistry *registry = nullptr) noexcept
      : params_(params), rng_(std::move(rng)), registry_(registry) {}

  const LootParams &params() const noexcept { return params_; }
  World *world() const noexcept { return params_.world; }
  float luck() const noexcept { return params_.luck; }
  const LootTableRegistry *registry() const noexcept { return registry_; }
  LootRng &random() noexcept { return rng_; }

  void addDynamicDrops(std::string_view location, LootStackSink &sink) const {
    params_.addDynamicDrops(location, sink);
  }

  /// 对应 `LootContext.pushVisitedElement` / `popVisitedElement`。
  bool pushVisitedTable(const LootTable *table);
  void popVisitedTable(const LootTable *table);
  bool hasVisitedTable(const LootTable *table) const noexcept;

  /// 记录求值期间遇到的尚未实现节点或循环引用次数（仅诊断用，不影响模拟）。
  void recordCycleDetected() noexcept { ++cycleCount_; }
  void recordUnsupportedCondition() noexcept { ++unsupportedConditionCount_; }
  void recordUnsupportedFunction() noexcept { ++unsupportedFunctionCount_; }

  std::size_t cycleCount() const noexcept { return cycleCount_; }
  std::size_t unsupportedConditionCount() const noexcept {
    return unsupportedConditionCount_;
  }
  std::size_t unsupportedFunctionCount() const noexcept {
    return unsupportedFunctionCount_;
  }

private:
  LootParams params_;
  LootRng rng_;
  const LootTableRegistry *registry_ = nullptr;
  std::array<const LootTable *, kInlineVisitedCapacity> inlineVisited_{};
  std::size_t inlineVisitedCount_ = 0;
  std::vector<const LootTable *> overflowVisited_;
  std::size_t cycleCount_ = 0;
  std::size_t unsupportedConditionCount_ = 0;
  std::size_t unsupportedFunctionCount_ = 0;
};

// Standalone worlds use their local day time. A server with no matching clock
// returns nullopt.
std::optional<std::int64_t> lootClockTicks(const World &world,
                                           std::string_view clockId);

} // namespace tuff
