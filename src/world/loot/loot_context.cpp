#include "tuff/world/loot/loot_context.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace tuff {

namespace loot_detail {
std::int32_t javaFloorInt(double value) noexcept {
  constexpr auto min = std::numeric_limits<std::int32_t>::min();
  constexpr auto max = std::numeric_limits<std::int32_t>::max();
  if (std::isnan(value))
    return 0;
  if (value <= min)
    return min;
  if (value >= max)
    return max;
  return static_cast<std::int32_t>(std::floor(value));
}

Pos containingBlockPos(const Vec3 &position) noexcept {
  return {javaFloorInt(position.x), javaFloorInt(position.y),
          javaFloorInt(position.z)};
}

nbt::Tag makeNbtList(std::vector<nbt::Tag> entries) {
  if (entries.empty())
    return nbt::Tag::makeList();
  const auto type = entries.front().type();
  if (std::ranges::all_of(entries, [type](const auto &tag) {
        return tag.type() == type;
      }))
    return nbt::Tag::makeList(type, std::move(entries));

  // NbtOps encodes a mixed list as compounds, wrapping values at the empty key.
  for (auto &entry : entries) {
    if (!entry.isCompound() || entry.get("")) {
      auto wrapped = nbt::Tag::makeCompound();
      wrapped.put("", std::move(entry));
      entry = std::move(wrapped);
    }
  }
  return nbt::Tag::makeList(10, std::move(entries));
}
} // namespace loot_detail

std::optional<LootContextTarget>
decodeLootTarget(std::string_view name) noexcept {
  using Target = LootContextTarget;
  if (name == "this")
    return Target::This;
  if (name == "attacker" || name == "attacking_entity")
    return Target::Attacker;
  if (name == "direct_attacker" || name == "direct_attacking_entity")
    return Target::DirectAttacker;
  if (name == "attacking_player" || name == "last_damage_player")
    return Target::AttackingPlayer;
  if (name == "target_entity")
    return Target::TargetEntity;
  if (name == "interacting_entity")
    return Target::InteractingEntity;
  if (name == "block_entity")
    return Target::BlockEntity;
  if (name == "tool")
    return Target::Tool;
  return std::nullopt;
}

const Entity *LootParams::entity(LootContextTarget target) const noexcept {
  switch (target) {
  case LootContextTarget::This:
    return thisEntity;
  case LootContextTarget::Attacker:
    return attackingEntity;
  case LootContextTarget::DirectAttacker:
    return directAttackingEntity;
  case LootContextTarget::AttackingPlayer:
    return lastDamagePlayer;
  case LootContextTarget::TargetEntity:
    return targetEntity;
  case LootContextTarget::InteractingEntity:
    return interactingEntity;
  default:
    return nullptr;
  }
}

std::int32_t LootRng::nextInt() {
  if (auto *p = std::get_if<worldgen::RandomSource *>(&storage_))
    return (*p)->nextInt();
  if (auto *p = std::get_if<Random *>(&storage_))
    return (*p)->nextInt();
  if (auto *p =
          std::get_if<RandomSequences::DirtyMarkingRandomSource>(&storage_))
    return p->nextInt();
  if (auto *p = std::get_if<worldgen::LegacyRandomSource>(&storage_))
    return p->nextInt();
  if (auto *p = std::get_if<worldgen::XoroshiroRandomSource>(&storage_))
    return p->nextInt();
  throw std::logic_error("LootRng has no active random source");
}

std::int32_t LootRng::nextInt(std::int32_t bound) {
  if (auto *p = std::get_if<worldgen::RandomSource *>(&storage_))
    return (*p)->nextInt(bound);
  if (auto *p = std::get_if<Random *>(&storage_))
    return (*p)->nextInt(bound);
  if (auto *p =
          std::get_if<RandomSequences::DirtyMarkingRandomSource>(&storage_))
    return p->nextInt(bound);
  if (auto *p = std::get_if<worldgen::LegacyRandomSource>(&storage_))
    return p->nextInt(bound);
  if (auto *p = std::get_if<worldgen::XoroshiroRandomSource>(&storage_))
    return p->nextInt(bound);
  throw std::logic_error("LootRng has no active random source");
}

std::int64_t LootRng::nextLong() {
  if (auto *p = std::get_if<worldgen::RandomSource *>(&storage_))
    return (*p)->nextLong();
  if (auto *p = std::get_if<Random *>(&storage_))
    return (*p)->nextLong();
  if (auto *p =
          std::get_if<RandomSequences::DirtyMarkingRandomSource>(&storage_))
    return p->nextLong();
  if (auto *p = std::get_if<worldgen::LegacyRandomSource>(&storage_))
    return p->nextLong();
  if (auto *p = std::get_if<worldgen::XoroshiroRandomSource>(&storage_))
    return p->nextLong();
  throw std::logic_error("LootRng has no active random source");
}

bool LootRng::nextBoolean() {
  if (auto *p = std::get_if<worldgen::RandomSource *>(&storage_))
    return (*p)->nextBoolean();
  // The sign bit is the same high LCG bit as BitRandomSource.next(1).
  if (auto *p = std::get_if<Random *>(&storage_))
    return (*p)->nextInt() < 0;
  if (auto *p =
          std::get_if<RandomSequences::DirtyMarkingRandomSource>(&storage_))
    return p->nextBoolean();
  if (auto *p = std::get_if<worldgen::LegacyRandomSource>(&storage_))
    return p->nextBoolean();
  if (auto *p = std::get_if<worldgen::XoroshiroRandomSource>(&storage_))
    return p->nextBoolean();
  throw std::logic_error("LootRng has no active random source");
}

float LootRng::nextFloat() {
  if (auto *p = std::get_if<worldgen::RandomSource *>(&storage_))
    return (*p)->nextFloat();
  if (auto *p = std::get_if<Random *>(&storage_))
    return (*p)->nextFloat();
  if (auto *p =
          std::get_if<RandomSequences::DirtyMarkingRandomSource>(&storage_))
    return p->nextFloat();
  if (auto *p = std::get_if<worldgen::LegacyRandomSource>(&storage_))
    return p->nextFloat();
  if (auto *p = std::get_if<worldgen::XoroshiroRandomSource>(&storage_))
    return p->nextFloat();
  throw std::logic_error("LootRng has no active random source");
}

double LootRng::nextDouble() {
  if (auto *p = std::get_if<worldgen::RandomSource *>(&storage_))
    return (*p)->nextDouble();
  if (auto *p = std::get_if<Random *>(&storage_))
    return (*p)->nextDouble();
  if (auto *p =
          std::get_if<RandomSequences::DirtyMarkingRandomSource>(&storage_))
    return p->nextDouble();
  if (auto *p = std::get_if<worldgen::LegacyRandomSource>(&storage_))
    return p->nextDouble();
  if (auto *p = std::get_if<worldgen::XoroshiroRandomSource>(&storage_))
    return p->nextDouble();
  throw std::logic_error("LootRng has no active random source");
}

std::int32_t LootRng::nextIntBetweenInclusive(std::int32_t minInclusive,
                                              std::int32_t maxInclusive) {
  // 26.1 Mth.nextInt(RandomSource, int minInclusive, int maxInclusive)
  if (minInclusive >= maxInclusive)
    return minInclusive;
  const auto bound = static_cast<std::int32_t>(
      static_cast<std::uint32_t>(maxInclusive) -
      static_cast<std::uint32_t>(minInclusive) + 1u);
  return loot_detail::wrapAdd32(nextInt(bound), minInclusive);
}

float LootRng::nextFloatBetween(float min, float max) {
  // 26.1 Mth.nextFloat(RandomSource, float min, float max)
  if (min >= max)
    return min;
  return nextFloat() * (max - min) + min;
}

LootContext LootContext::Builder::create(
    std::optional<std::string_view> randomSequenceKey) const {
  const LootTableRegistry *registry = registryOverride_;
  if (!registry) {
    registry = params_.world ? &params_.world->lootTables()
                             : &defaultLootTableRegistry();
  }

  LootRng rng;
  if (randomSourceOverride_) {
    rng = LootRng(randomSourceOverride_);
  } else if (legacyRandomOverride_) {
    rng = LootRng(legacyRandomOverride_);
  } else if (seedOverride_.has_value()) {
    rng = LootRng(worldgen::LegacyRandomSource(*seedOverride_));
  } else if (params_.randomSource) {
    rng = LootRng(params_.randomSource);
  } else if (params_.legacyRandom) {
    rng = LootRng(params_.legacyRandom);
  } else if (params_.world) {
    if (randomSequenceKey.has_value() && !randomSequenceKey->empty()) {
      rng = LootRng(params_.world->randomSequences().get(
          *randomSequenceKey, params_.world->randomSequenceSeed()));
    } else {
      rng = LootRng(&params_.world->random);
    }
  } else if (randomSequenceKey.has_value() && !randomSequenceKey->empty()) {
    // 无 World 时回退为基于序列名的确定性零种子序列。
    rng = LootRng(RandomSequence::createSequence(0, randomSequenceKey));
  } else {
    rng = LootRng(worldgen::LegacyRandomSource(0));
  }

  return LootContext(params_, std::move(rng), registry);
}

bool LootContext::hasVisitedTable(const LootTable *table) const noexcept {
  for (std::size_t i = 0; i < inlineVisitedCount_; ++i) {
    if (inlineVisited_[i] == table)
      return true;
  }
  return std::find(overflowVisited_.begin(), overflowVisited_.end(), table) !=
         overflowVisited_.end();
}

bool LootContext::pushVisitedTable(const LootTable *table) {
  if (!table || hasVisitedTable(table))
    return false;
  if (inlineVisitedCount_ + overflowVisited_.size() >= kMaxLootTableNestingDepth) {
    std::clog << "Loot table nesting limit (" << kMaxLootTableNestingDepth
              << ") reached while evaluating '" << table->id << "'\n";
    return false;
  }
  if (inlineVisitedCount_ < kInlineVisitedCapacity) {
    inlineVisited_[inlineVisitedCount_++] = table;
  } else {
    overflowVisited_.push_back(table);
  }
  return true;
}

void LootContext::popVisitedTable(const LootTable *table) {
  for (std::size_t i = inlineVisitedCount_; i > 0; --i) {
    if (inlineVisited_[i - 1] == table) {
      for (std::size_t j = i; j < inlineVisitedCount_; ++j)
        inlineVisited_[j - 1] = inlineVisited_[j];
      --inlineVisitedCount_;
      return;
    }
  }
  auto it = std::find(overflowVisited_.begin(), overflowVisited_.end(), table);
  if (it != overflowVisited_.end())
    overflowVisited_.erase(it);
}

} // namespace tuff
