#include "tuff/world/scores/boss_bar.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace tuff {
namespace {

std::mutex &bossBarStoreMutex() {
  static std::mutex m;
  return m;
}

std::unordered_map<const World *, BossBarManager> &bossBarStoreMap() {
  static std::unordered_map<const World *, BossBarManager> map;
  return map;
}

} // namespace

float CustomBossBar::progress() const noexcept {
  if (max <= 0)
    return 0.0f;
  const float raw = static_cast<float>(value) / static_cast<float>(max);
  return std::clamp(raw, 0.0f, 1.0f);
}

void BossBarManager::notifyObserver(const CustomBossBar &bar,
                                    std::uint8_t op) const {
  if (observers_ && observers_->bossBarObserver)
    observers_->bossBarObserver(bar, op);
}

void BossBarManager::notifyUpdated(std::string_view id,
                                   std::uint8_t op) const {
  if (const CustomBossBar *bar = get(id))
    notifyObserver(*bar, op);
}

CustomBossBar *BossBarManager::create(std::string id, nbt::Tag nameComponent,
                                      std::string displayText) {
  if (id.empty() || bars_.find(id) != bars_.end())
    return nullptr;
  CustomBossBar bar;
  bar.id = id;
  const std::uint64_t seq = nextUuidCounter_++;
  bar.uuidWords = {
      static_cast<std::int32_t>(0x424f5353), // 'BOSS'
      static_cast<std::int32_t>((seq >> 32) & 0xffffffffu),
      static_cast<std::int32_t>(0x40000000 | ((seq >> 16) & 0xffffu)),
      static_cast<std::int32_t>(seq & 0xffffffffu),
  };
  bar.name = std::move(nameComponent);
  bar.displayText = std::move(displayText);
  auto [it, _] = bars_.emplace(std::move(id), std::move(bar));
  notifyObserver(it->second, 0);
  return &it->second;
}

bool BossBarManager::remove(std::string_view id) {
  auto it = bars_.find(id);
  if (it == bars_.end())
    return false;
  CustomBossBar removed = std::move(it->second);
  bars_.erase(it);
  notifyObserver(removed, 1);
  return true;
}

CustomBossBar *BossBarManager::get(std::string_view id) {
  auto it = bars_.find(id);
  return it == bars_.end() ? nullptr : &it->second;
}

const CustomBossBar *BossBarManager::get(std::string_view id) const {
  auto it = bars_.find(id);
  return it == bars_.end() ? nullptr : &it->second;
}

std::vector<const CustomBossBar *> BossBarManager::list() const {
  std::vector<const CustomBossBar *> out;
  out.reserve(bars_.size());
  for (const auto &[_, bar] : bars_)
    out.push_back(&bar);
  return out;
}

BossBarManager &BossBarManager::forWorld(const World &world) {
  std::lock_guard<std::mutex> lock(bossBarStoreMutex());
  auto &mgr = bossBarStoreMap()[&world];
  mgr.setObservers(&world.observers());
  return mgr;
}

void BossBarManager::clearWorld(const World &world) {
  std::lock_guard<std::mutex> lock(bossBarStoreMutex());
  bossBarStoreMap().erase(&world);
}

std::optional<BossBarColor> parseBossBarColor(std::string_view name) {
  if (name == "pink")
    return BossBarColor::Pink;
  if (name == "blue")
    return BossBarColor::Blue;
  if (name == "red")
    return BossBarColor::Red;
  if (name == "green")
    return BossBarColor::Green;
  if (name == "yellow")
    return BossBarColor::Yellow;
  if (name == "purple")
    return BossBarColor::Purple;
  if (name == "white")
    return BossBarColor::White;
  return std::nullopt;
}

std::string_view bossBarColorName(BossBarColor color) {
  switch (color) {
  case BossBarColor::Pink:
    return "pink";
  case BossBarColor::Blue:
    return "blue";
  case BossBarColor::Red:
    return "red";
  case BossBarColor::Green:
    return "green";
  case BossBarColor::Yellow:
    return "yellow";
  case BossBarColor::Purple:
    return "purple";
  case BossBarColor::White:
    return "white";
  }
  return "white";
}

std::optional<BossBarOverlay> parseBossBarOverlay(std::string_view name) {
  if (name == "progress")
    return BossBarOverlay::Progress;
  if (name == "notched_6")
    return BossBarOverlay::Notched6;
  if (name == "notched_10")
    return BossBarOverlay::Notched10;
  if (name == "notched_12")
    return BossBarOverlay::Notched12;
  if (name == "notched_20")
    return BossBarOverlay::Notched20;
  return std::nullopt;
}

std::string_view bossBarOverlayName(BossBarOverlay overlay) {
  switch (overlay) {
  case BossBarOverlay::Progress:
    return "progress";
  case BossBarOverlay::Notched6:
    return "notched_6";
  case BossBarOverlay::Notched10:
    return "notched_10";
  case BossBarOverlay::Notched12:
    return "notched_12";
  case BossBarOverlay::Notched20:
    return "notched_20";
  }
  return "progress";
}

} // namespace tuff
