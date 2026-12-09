#include "tuff/world/scores/boss_bar.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace tuff {
namespace {

std::mutex &bossBarStoreMutex() {
  static std::mutex m;
  return m;
}

std::unordered_map<const World *, std::shared_ptr<BossBarManager>> &
bossBarStoreMap() {
  static std::unordered_map<const World *, std::shared_ptr<BossBarManager>> map;
  return map;
}

int hexNibble(char c) noexcept {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

} // namespace

std::string formatBossBarUuid(const std::array<std::int32_t, 4> &words) {
  const std::uint32_t w0 = static_cast<std::uint32_t>(words[0]);
  const std::uint32_t w1 = static_cast<std::uint32_t>(words[1]);
  const std::uint32_t w2 = static_cast<std::uint32_t>(words[2]);
  const std::uint32_t w3 = static_cast<std::uint32_t>(words[3]);
  char buf[40]{};
  std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%04x%08x", w0,
                (w1 >> 16) & 0xFFFFu, w1 & 0xFFFFu, (w2 >> 16) & 0xFFFFu,
                w2 & 0xFFFFu, w3);
  return std::string(buf);
}

bool parseBossBarUuid(std::string_view text,
                      std::array<std::int32_t, 4> &outWords) {
  if (text.size() != 36 || text[8] != '-' || text[13] != '-' ||
      text[18] != '-' || text[23] != '-') {
    return false;
  }
  std::uint8_t bytes[16]{};
  std::size_t bi = 0;
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '-') {
      ++i;
      continue;
    }
    if (i + 1 >= text.size() || bi >= 16)
      return false;
    const int hi = hexNibble(text[i]);
    const int lo = hexNibble(text[i + 1]);
    if (hi < 0 || lo < 0)
      return false;
    bytes[bi++] = static_cast<std::uint8_t>((hi << 4) | lo);
    i += 2;
  }
  if (bi != 16)
    return false;
  for (std::size_t w = 0; w < 4; ++w) {
    const std::uint32_t val =
        (static_cast<std::uint32_t>(bytes[w * 4 + 0]) << 24) |
        (static_cast<std::uint32_t>(bytes[w * 4 + 1]) << 16) |
        (static_cast<std::uint32_t>(bytes[w * 4 + 2]) << 8) |
        static_cast<std::uint32_t>(bytes[w * 4 + 3]);
    outWords[w] = static_cast<std::int32_t>(val);
  }
  return true;
}

float CustomBossBar::progress() const noexcept {
  // Matches Java 26.1 CustomBossEvent.java:74,80 (`Mth.clamp((float)value / max, 0.0F, 1.0F)`),
  // guarding 0 / 0 to 0.0f so NaN cannot propagate into boss bar packets.
  if (max == 0)
    return value > 0 ? 1.0f : 0.0f;
  const float raw = static_cast<float>(value) / static_cast<float>(max);
  if (!(raw > 0.0f))
    return 0.0f;
  return raw > 1.0f ? 1.0f : raw;
}

bool CustomBossBar::hasPlayerUuid(
    const std::array<std::int32_t, 4> &uuid) const {
  return players.contains(formatBossBarUuid(uuid));
}

bool CustomBossBar::addPlayerUuid(const std::array<std::int32_t, 4> &uuid) {
  return players.insert(formatBossBarUuid(uuid)).second;
}

bool CustomBossBar::removePlayerUuid(const std::array<std::int32_t, 4> &uuid) {
  return players.erase(formatBossBarUuid(uuid)) > 0;
}

void BossBarManager::addObservers(const WorldObservers *observers) {
  if (!observers)
    return;
  if (std::find(linkedObservers_.begin(), linkedObservers_.end(), observers) ==
      linkedObservers_.end()) {
    linkedObservers_.push_back(observers);
  }
}

void BossBarManager::removeObservers(const WorldObservers *observers) {
  if (observers_ == observers)
    observers_ = nullptr;
  linkedObservers_.erase(
      std::remove(linkedObservers_.begin(), linkedObservers_.end(), observers),
      linkedObservers_.end());
}

void BossBarManager::notifyObserver(const CustomBossBar &bar,
                                    std::uint8_t op) const {
  if (observers_ && observers_->bossBarObserver)
    observers_->bossBarObserver(bar, op);
  std::vector<const WorldObservers *> notified;
  notified.reserve(linkedObservers_.size() + 1);
  if (observers_)
    notified.push_back(observers_);
  for (const WorldObservers *obs : linkedObservers_) {
    if (!obs || !obs->bossBarObserver)
      continue;
    if (std::find(notified.begin(), notified.end(), obs) != notified.end())
      continue;
    notified.push_back(obs);
    obs->bossBarObserver(bar, op);
  }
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
  // Matches Java ServerBossEvent / CustomBossEvent: a newly created bar has no
  // viewers yet, so do not broadcast an Add packet while `players` is empty.
  if (!it->second.players.empty())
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
  auto &slot = bossBarStoreMap()[&world];
  if (!slot) {
    slot = std::make_shared<BossBarManager>();
    slot->setObservers(&world.observers());
  }
  slot->addObservers(&world.observers());
  return *slot;
}

void BossBarManager::shareWithPrimary(const World &secondary,
                                      const World &primary) {
  std::lock_guard<std::mutex> lock(bossBarStoreMutex());
  auto &map = bossBarStoreMap();
  auto &primarySlot = map[&primary];
  if (!primarySlot) {
    primarySlot = std::make_shared<BossBarManager>();
    primarySlot->setObservers(&primary.observers());
  }
  primarySlot->addObservers(&primary.observers());
  if (&secondary == &primary)
    return;
  auto secIt = map.find(&secondary);
  if (secIt != map.end() && secIt->second && secIt->second != primarySlot) {
    for (auto &[id, bar] : secIt->second->bars_) {
      primarySlot->bars_.try_emplace(id, std::move(bar));
    }
    secIt->second->removeObservers(&secondary.observers());
  }
  map[&secondary] = primarySlot;
  primarySlot->addObservers(&secondary.observers());
}

void BossBarManager::clearWorld(const World &world) {
  std::lock_guard<std::mutex> lock(bossBarStoreMutex());
  auto &map = bossBarStoreMap();
  auto it = map.find(&world);
  if (it != map.end()) {
    if (it->second)
      it->second->removeObservers(&world.observers());
    map.erase(it);
  }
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
