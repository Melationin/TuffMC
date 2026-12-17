#include "world/level/internal.hpp"
#include "tuff/world/item/item.hpp"

#include <cmath>
#include <cstdint>

namespace tuff {

std::uint32_t Random::next(int bits) {
  state_ = (state_ * 0x5deece66dULL + 0xbULL) & ((1ULL << 48) - 1);
  return static_cast<std::uint32_t>(state_ >> (48 - bits));
}
int Random::nextInt() { return static_cast<std::int32_t>(next(32)); }
int Random::nextInt(int bound) {
  if (bound <= 0)
    throw std::invalid_argument("bound must be positive");
  if ((bound & -bound) == bound)
    return static_cast<int>((static_cast<std::uint64_t>(bound) * next(31)) >>
                            31);
  int bits, value;
  do {
    bits = next(31);
    value = bits % bound;
  } while (static_cast<std::int32_t>(
               static_cast<std::uint32_t>(bits) -
               static_cast<std::uint32_t>(value) +
               static_cast<std::uint32_t>(bound - 1)) < 0);
  return value;
}
std::int64_t Random::nextLong() {
  const auto high = static_cast<std::int32_t>(next(32));
  const auto low = static_cast<std::int32_t>(next(32));
  return static_cast<std::int64_t>(
      (static_cast<std::uint64_t>(high) << 32) +
      static_cast<std::uint64_t>(static_cast<std::int64_t>(low)));
}
float Random::nextFloat() { return next(24) / static_cast<float>(1 << 24); }
double Random::nextDouble() {
  const std::uint64_t hi = next(26);
  const std::uint64_t lo = next(27);
  return ((hi << 27) + lo) / static_cast<double>(1ULL << 53);
}
double Random::nextGaussian() {
  if (haveNextNextGaussian_) {
    haveNextNextGaussian_ = false;
    return nextNextGaussian_;
  }
  double x = 0.0;
  double y = 0.0;
  double radiusSquared = 0.0;
  do {
    x = 2.0 * nextDouble() - 1.0;
    y = 2.0 * nextDouble() - 1.0;
    radiusSquared = x * x + y * y;
  } while (radiusSquared >= 1.0 || radiusSquared == 0.0);
  const double multiplier =
      std::sqrt(-2.0 * std::log(radiusSquared) / radiusSquared);
  nextNextGaussian_ = y * multiplier;
  haveNextNextGaussian_ = true;
  return x * multiplier;
}
Pose poseFromId(int id) {
  if (id < 0 || id > static_cast<int>(Pose::Inhaling))
    return Pose::Standing;
  return static_cast<Pose>(id);
}
const std::vector<ItemType> &itemRegistry() {
  static const std::vector<ItemType> entries = [] {
    std::vector<ItemType> result;
    const auto &items = allItems();
    result.reserve(items.size());
    for (const Item *item : items) {
      if (item && item->id() > 0)
        result.push_back({item->name(), item->maxStackSize()});
    }
    return result;
  }();
  return entries;
}
const ItemType *itemType(const std::string &name) {
  const Item *item = itemByName(name);
  if (!item || item->id() == 0)
    return nullptr;
  static const auto byName = [] {
    phmap::flat_hash_map<std::string, ItemType, AnkerlStringHash,
                         std::equal_to<>>
        map;
    for (const Item *it : allItems()) {
      if (it && it->id() > 0)
        map.emplace(it->name(), ItemType{it->name(), it->maxStackSize()});
    }
    return map;
  }();
  auto found = byName.find(item->name());
  return found == byName.end() ? nullptr : &found->second;
}
} // namespace tuff
