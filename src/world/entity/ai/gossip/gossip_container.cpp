#include "tuff/world/entity/ai/gossip/gossip_container.hpp"

#include "tuff/world/level/engine_types.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <vector>

namespace tuff {
namespace {

// 精确对齐 26.1 net.minecraft.world.entity.ai.gossip.GossipType 枚举定义。
constexpr std::array<GossipTypeSpec, kGossipTypeCount> kGossipTypeSpecs{{
    {GossipType::MajorNegative, "major_negative", -5, 100, 10, 10},
    {GossipType::MinorNegative, "minor_negative", -1, 200, 20, 20},
    {GossipType::MinorPositive, "minor_positive", 1, 25, 1, 5},
    {GossipType::MajorPositive, "major_positive", 5, 20, 0, 20},
    {GossipType::Trading, "trading", 1, 25, 2, 20},
}};

std::size_t gossipIndex(GossipType type) noexcept {
  const auto idx = static_cast<std::size_t>(type);
  return idx < kGossipTypeCount ? idx : 0u;
}

void addNbtTag(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}

struct GossipEntry {
  EntityUuid target{};
  GossipType type = GossipType::MajorNegative;
  int value = 0;
};

std::uint32_t weightedGossip(int value, int weight) noexcept {
  return static_cast<std::uint32_t>(value) * static_cast<std::uint32_t>(weight);
}

int chooseTransferSlot(Random &random, int rangesEnd) {
  const auto bound = static_cast<std::uint32_t>(rangesEnd);
  if (std::has_single_bit(bound))
    return random.nextInt(rangesEnd);

  // Request the same 31 random bits as nextInt(bound), with an unsigned
  // rejection limit so large bounds cannot overflow the signed rejection test.
  constexpr std::uint32_t sampleCount = std::uint32_t{1} << 31;
  const auto limit = sampleCount - sampleCount % bound;
  std::uint32_t bits;
  do {
    bits = static_cast<std::uint32_t>(random.nextInt()) >> 1;
  } while (bits >= limit);
  return static_cast<int>(bits % bound);
}

} // namespace

const GossipTypeSpec &gossipTypeSpec(GossipType type) noexcept {
  return kGossipTypeSpecs[gossipIndex(type)];
}

std::string_view gossipTypeName(GossipType type) noexcept {
  return gossipTypeSpec(type).id;
}

std::optional<GossipType> gossipTypeFromName(std::string_view name) noexcept {
  if (name.starts_with("minecraft:"))
    name.remove_prefix(10);
  for (const auto &spec : kGossipTypeSpecs) {
    if (spec.id == name)
      return spec.type;
  }
  return std::nullopt;
}

bool GossipContainer::EntityGossips::isEmpty() const noexcept {
  for (int v : values) {
    if (v != 0)
      return false;
  }
  return true;
}

int GossipContainer::EntityGossips::weightedValue(
    const std::function<bool(GossipType)> &filter) const {
  std::uint32_t sum = 0;
  for (std::size_t i = 0; i < kGossipTypeCount; ++i) {
    const int val = values[i];
    if (val == 0)
      continue;
    const auto type = static_cast<GossipType>(i);
    if (!filter || filter(type))
      sum += weightedGossip(val, kGossipTypeSpecs[i].weight);
  }
  return static_cast<std::int32_t>(sum);
}

void GossipContainer::EntityGossips::decay() {
  for (std::size_t i = 0; i < kGossipTypeCount; ++i) {
    if (values[i] == 0)
      continue;
    const int next = values[i] - kGossipTypeSpecs[i].decayPerDay;
    values[i] = (next < kDiscardThreshold) ? 0 : next;
  }
}

void GossipContainer::EntityGossips::makeSureValueIsntTooLowOrTooHigh(
    GossipType type) {
  const std::size_t idx = gossipIndex(type);
  int val = values[idx];
  if (val > kGossipTypeSpecs[idx].max) {
    val = kGossipTypeSpecs[idx].max;
    values[idx] = val;
  }
  if (val < kDiscardThreshold)
    values[idx] = 0;
}

void GossipContainer::add(const EntityUuid &target, GossipType type,
                          int amount) {
  const std::size_t idx = gossipIndex(type);
  auto &eg = gossips_[target];
  const int oldVal = eg.values[idx];
  if (oldVal == 0) {
    eg.values[idx] = amount;
  } else {
    const auto sum = static_cast<std::int32_t>(
        static_cast<std::uint32_t>(oldVal) + static_cast<std::uint32_t>(amount));
    const int maxVal = kGossipTypeSpecs[idx].max;
    eg.values[idx] = (sum > maxVal) ? std::max(maxVal, oldVal) : sum;
  }
  eg.makeSureValueIsntTooLowOrTooHigh(type);
  if (eg.isEmpty())
    gossips_.erase(target);
}

void GossipContainer::remove(const EntityUuid &target, GossipType type,
                             int amount) {
  add(target, type, static_cast<std::int32_t>(
                        std::uint32_t{0} - static_cast<std::uint32_t>(amount)));
}

void GossipContainer::remove(const EntityUuid &target, GossipType type) {
  auto it = gossips_.find(target);
  if (it == gossips_.end())
    return;
  it->second.values[gossipIndex(type)] = 0;
  if (it->second.isEmpty())
    gossips_.erase(it);
}

void GossipContainer::remove(GossipType type) {
  const std::size_t idx = gossipIndex(type);
  for (auto it = gossips_.begin(); it != gossips_.end();) {
    it->second.values[idx] = 0;
    if (it->second.isEmpty())
      it = gossips_.erase(it);
    else
      ++it;
  }
}

void GossipContainer::decay() {
  for (auto it = gossips_.begin(); it != gossips_.end();) {
    it->second.decay();
    if (it->second.isEmpty())
      it = gossips_.erase(it);
    else
      ++it;
  }
}

int GossipContainer::getReputation(
    const EntityUuid &target,
    const std::function<bool(GossipType)> &filter) const {
  auto it = gossips_.find(target);
  if (it == gossips_.end())
    return 0;
  return it->second.weightedValue(filter);
}

int GossipContainer::getCountForType(
    GossipType type, const std::function<bool(double)> &predicate) const {
  if (!predicate)
    return 0;
  const std::size_t idx = gossipIndex(type);
  const int weight = kGossipTypeSpecs[idx].weight;
  std::size_t count = 0;
  for (const auto &[uuid, eg] : gossips_) {
    (void)uuid;
    const auto weighted =
        static_cast<std::int32_t>(weightedGossip(eg.values[idx], weight));
    if (predicate(weighted))
      ++count;
  }
  return static_cast<int>(
      std::min(count, static_cast<std::size_t>(std::numeric_limits<int>::max())));
}

void GossipContainer::transferFrom(const GossipContainer &source, Random &random,
                                   int maxCount) {
  if (maxCount <= 0 || source.empty())
    return;

  std::vector<GossipEntry> entries;
  entries.reserve(source.gossips_.size() * 2);
  for (const auto &[target, eg] : source.gossips_) {
    for (std::size_t i = 0; i < kGossipTypeCount; ++i) {
      if (eg.values[i] != 0)
        entries.push_back(
            GossipEntry{target, static_cast<GossipType>(i), eg.values[i]});
    }
  }
  if (entries.empty())
    return;

  std::vector<int> ranges(entries.size());
  int rangesEnd = 0;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto &spec = gossipTypeSpec(entries[i].type);
    const auto weighted =
        static_cast<std::int32_t>(weightedGossip(entries[i].value, spec.weight));
    const auto magnitude = std::abs(static_cast<std::int64_t>(weighted));
    // Wrapped cumulative ranges would no longer be sorted or usable by nextInt.
    if (magnitude > std::numeric_limits<std::int32_t>::max() - rangesEnd)
      return;
    rangesEnd += static_cast<int>(magnitude);
    ranges[i] = rangesEnd - 1;
  }
  if (rangesEnd <= 0)
    return;

  std::vector<bool> selected(entries.size(), false);
  for (int i = 0; i < maxCount; ++i) {
    const int choice = chooseTransferSlot(random, rangesEnd);
    const auto it = std::lower_bound(ranges.begin(), ranges.end(), choice);
    const std::size_t idx =
        static_cast<std::size_t>(std::distance(ranges.begin(), it));
    if (idx < selected.size())
      selected[idx] = true;
  }

  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (!selected[i])
      continue;
    const auto &e = entries[i];
    const int decayedValue = e.value - gossipTypeSpec(e.type).decayPerTransfer;
    if (decayedValue >= kDiscardThreshold) {
      auto &dst = gossips_[e.target].values[gossipIndex(e.type)];
      dst = std::max(dst, decayedValue);
    }
  }
}

void GossipContainer::putAll(const GossipContainer &other) {
  for (const auto &[target, eg] : other.gossips_) {
    auto &dst = gossips_[target];
    for (std::size_t i = 0; i < kGossipTypeCount; ++i) {
      if (eg.values[i] != 0)
        dst.values[i] = eg.values[i];
    }
  }
}

nbt::Tag GossipContainer::save() const {
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &items = list.asList();
  for (const auto &[target, eg] : gossips_) {
    for (std::size_t i = 0; i < kGossipTypeCount; ++i) {
      const int val = eg.values[i];
      if (val <= 0)
        continue;
      nbt::Tag entry = nbt::Tag::makeCompound();

      addNbtTag(entry, "Target",
                nbt::Tag::makeIntArray(
                    std::vector<std::int32_t>(target.begin(), target.end())));
      addNbtTag(entry, "Type", nbt::Tag::makeString(kGossipTypeSpecs[i].id));
      addNbtTag(entry, "Value", nbt::Tag::makeInt(val));

      items.push_back(std::move(entry));
    }
  }
  return list;
}

void GossipContainer::load(const nbt::Tag &listTag) {
  clear();
  if (!listTag.isList())
    return;
  for (const nbt::Tag &entry : listTag.asList()) {
    if (!entry.isCompound())
      continue;
    const nbt::Tag *targetTag = entry.get("Target");
    const nbt::Tag *typeTag = entry.get("Type");
    const nbt::Tag *valTag = entry.get("Value");
    if (!targetTag || !targetTag->isIntArray() ||
        targetTag->asInts().size() != 4)
      continue;
    if (!typeTag || !typeTag->isString())
      continue;
    if (!valTag || !valTag->isInteger())
      continue;
    const auto value = valTag->asNumber();
    if (value <= 0 || value > std::numeric_limits<std::int32_t>::max())
      continue;
    const auto gossipType = gossipTypeFromName(typeTag->asStringView());
    if (!gossipType)
      continue;
    const auto &ints = targetTag->asInts();
    EntityUuid uuid{ints[0], ints[1], ints[2], ints[3]};
    gossips_[uuid].values[gossipIndex(*gossipType)] = static_cast<int>(value);
  }
}

} // namespace tuff
