#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <string_view>

namespace tuff {
namespace {

nbt::RootTag emptyWorldBorderDocument() {
  nbt::RootTag root;
  root.name.clear();
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", nbt::Tag::makeInt(SavedData::kDefaultDataVersion));
  root.value.put("data", nbt::Tag::makeCompound());
  return root;
}

double readDoubleOr(const nbt::Tag &compound, const char *key,
                    double fallback) noexcept {
  const nbt::Tag *tag = compound.get(key);
  if (!tag)
    return fallback;
  if (tag->isDouble() || tag->isFloat())
    return tag->asReal();
  if (tag->isInteger())
    return static_cast<double>(tag->asNumber());
  return fallback;
}

std::int64_t readLongOr(const nbt::Tag &compound, const char *key,
                        std::int64_t fallback) noexcept {
  const nbt::Tag *tag = compound.get(key);
  if (!tag)
    return fallback;
  if (tag->isInteger())
    return tag->asNumber();
  if (tag->isFloat() || tag->isDouble())
    return static_cast<std::int64_t>(tag->asReal());
  return fallback;
}

int readIntOr(const nbt::Tag &compound, const char *key,
              int fallback) noexcept {
  const nbt::Tag *tag = compound.get(key);
  if (!tag)
    return fallback;
  if (tag->isInteger())
    return static_cast<int>(tag->asNumber());
  if (tag->isFloat() || tag->isDouble())
    return static_cast<int>(tag->asReal());
  return fallback;
}

} // namespace

WorldBorder::WorldBorder() : SavedData(emptyWorldBorderDocument()) {
  applySettings(Settings{}, 0);
  clearDirty();
}

WorldBorder::WorldBorder(const Settings &settings)
    : SavedData(emptyWorldBorderDocument()) {
  applySettings(settings, 0);
  clearDirty();
}

WorldBorder WorldBorder::load(const std::filesystem::path &path) {
  WorldBorder border;
  try {
    (void)border.loadFile(path);
  } catch (const nbt::Error &ex) {
    // Keep explicit rejection for future DataVersion files; recover to default
    // border on corrupt/unreadable nonessential world_border.dat (Java 26.1
    // SavedDataStorage.readSavedData logs and returns null -> default border).
    const std::string_view msg = ex.what();
    if (msg.find("unsupported SavedData DataVersion") !=
        std::string_view::npos) {
      throw;
    }
    std::cerr << "Error loading saved data " << path << ": " << ex.what()
              << '\n';
    return WorldBorder{};
  } catch (const std::exception &ex) {
    std::cerr << "Error loading saved data " << path << ": " << ex.what()
              << '\n';
    return WorldBorder{};
  }
  return border;
}

void WorldBorder::notifyObserver() const noexcept {
  if (!suppressObserver_ && observers_ && observers_->worldBorderObserver)
    observers_->worldBorderObserver(*this);
}

void WorldBorder::setCenter(double x, double z) noexcept {
  centerX_ = x;
  centerZ_ = z;
  if (!moving_)
    updateStaticBounds();
  setDirty();
  notifyObserver();
}

void WorldBorder::setSize(double size) noexcept {
  moving_ = false;
  size_ = size;
  previousSize_ = size;
  lerpFrom_ = size;
  lerpTo_ = size;
  lerpBegin_ = 0;
  lerpEnd_ = 0;
  lerpDuration_ = 0;
  lerpProgress_ = 0;
  updateStaticBounds();
  setDirty();
  notifyObserver();
}

void WorldBorder::lerpSizeBetween(double from, double to, std::int64_t ticks,
                                  std::int64_t gameTime) noexcept {
  if (from == to || ticks <= 0) {
    setSize(to);
    return;
  }
  moving_ = true;
  lerpFrom_ = from;
  lerpTo_ = to;
  lerpDuration_ = ticks;
  lerpProgress_ = ticks;
  lerpBegin_ = gameTime;
  lerpEnd_ = gameTime + ticks;
  size_ = calculateMovingSize();
  previousSize_ = size_;
  setDirty();
  notifyObserver();
}

double WorldBorder::lerpSpeed() const noexcept {
  if (!moving_ || lerpEnd_ == lerpBegin_)
    return 0.0;
  return std::abs(lerpFrom_ - lerpTo_) /
         static_cast<double>(lerpEnd_ - lerpBegin_);
}

BorderStatus WorldBorder::status() const noexcept {
  if (!moving_)
    return BorderStatus::Stationary;
  return lerpTo_ < lerpFrom_ ? BorderStatus::Shrinking : BorderStatus::Growing;
}

void WorldBorder::setDamagePerBlock(double value) noexcept {
  damagePerBlock_ = value;
  setDirty();
  notifyObserver();
}

void WorldBorder::setSafeZone(double value) noexcept {
  safeZone_ = value;
  setDirty();
}

void WorldBorder::setWarningBlocks(int value) noexcept {
  warningBlocks_ = value;
  setDirty();
  notifyObserver();
}

void WorldBorder::setWarningTime(int ticks) noexcept {
  warningTime_ = ticks;
  setDirty();
  notifyObserver();
}

void WorldBorder::setAbsoluteMaxSize(int value) noexcept {
  absoluteMaxSize_ = value;
  if (!moving_)
    updateStaticBounds();
}

double WorldBorder::interpolatedSize(float deltaPartialTick) const noexcept {
  if (!moving_)
    return size_;
  return previousSize_ +
         static_cast<double>(deltaPartialTick) * (size_ - previousSize_);
}

double WorldBorder::calculateMovingSize() const noexcept {
  if (lerpDuration_ <= 0)
    return lerpTo_;
  const double progress =
      static_cast<double>(lerpDuration_ - lerpProgress_) /
      static_cast<double>(lerpDuration_);
  return progress < 1.0 ? (lerpFrom_ + progress * (lerpTo_ - lerpFrom_))
                        : lerpTo_;
}

void WorldBorder::updateStaticBounds() noexcept {
  const double maxLimit = static_cast<double>(absoluteMaxSize_);
  const double minLimit = -maxLimit;
  const double half = size_ / 2.0;
  staticMinX_ = std::clamp(centerX_ - half, minLimit, maxLimit);
  staticMinZ_ = std::clamp(centerZ_ - half, minLimit, maxLimit);
  staticMaxX_ = std::clamp(centerX_ + half, minLimit, maxLimit);
  staticMaxZ_ = std::clamp(centerZ_ + half, minLimit, maxLimit);
}

double WorldBorder::minX(float deltaPartialTick) const noexcept {
  if (!moving_)
    return staticMinX_;
  const double maxLimit = static_cast<double>(absoluteMaxSize_);
  return std::clamp(centerX_ - interpolatedSize(deltaPartialTick) / 2.0,
                    -maxLimit, maxLimit);
}

double WorldBorder::maxX(float deltaPartialTick) const noexcept {
  if (!moving_)
    return staticMaxX_;
  const double maxLimit = static_cast<double>(absoluteMaxSize_);
  return std::clamp(centerX_ + interpolatedSize(deltaPartialTick) / 2.0,
                    -maxLimit, maxLimit);
}

double WorldBorder::minZ(float deltaPartialTick) const noexcept {
  if (!moving_)
    return staticMinZ_;
  const double maxLimit = static_cast<double>(absoluteMaxSize_);
  return std::clamp(centerZ_ - interpolatedSize(deltaPartialTick) / 2.0,
                    -maxLimit, maxLimit);
}

double WorldBorder::maxZ(float deltaPartialTick) const noexcept {
  if (!moving_)
    return staticMaxZ_;
  const double maxLimit = static_cast<double>(absoluteMaxSize_);
  return std::clamp(centerZ_ + interpolatedSize(deltaPartialTick) / 2.0,
                    -maxLimit, maxLimit);
}

bool WorldBorder::isWithinBounds(Pos pos) const noexcept {
  return isWithinBounds(static_cast<double>(pos.x),
                        static_cast<double>(pos.z));
}

bool WorldBorder::isWithinBounds(Vec3 pos) const noexcept {
  return isWithinBounds(pos.x, pos.z);
}

bool WorldBorder::isWithinBounds(const Aabb &box) const noexcept {
  constexpr double kEps = static_cast<double>(1.0e-5f);
  return isWithinBounds(box.minX, box.minZ) &&
         isWithinBounds(box.maxX - kEps, box.maxZ - kEps);
}

bool WorldBorder::isWithinBounds(double x, double z,
                                 double margin) const noexcept {
  return x >= minX() - margin && x < maxX() + margin &&
         z >= minZ() - margin && z < maxZ() + margin;
}

Pos WorldBorder::clampToBounds(Pos pos) const noexcept {
  const Vec3 clamped =
      clampVec3ToBound(Vec3{static_cast<double>(pos.x),
                            static_cast<double>(pos.y),
                            static_cast<double>(pos.z)});
  return Pos{static_cast<int>(std::floor(clamped.x)),
             static_cast<int>(std::floor(clamped.y)),
             static_cast<int>(std::floor(clamped.z))};
}

Vec3 WorldBorder::clampVec3ToBound(Vec3 pos) const noexcept {
  constexpr double kEps = static_cast<double>(1.0e-5f);
  const double loX = minX();
  const double hiX = std::max(loX, maxX() - kEps);
  const double loZ = minZ();
  const double hiZ = std::max(loZ, maxZ() - kEps);
  const double clampedX = std::clamp(pos.x, loX, hiX);
  const double clampedZ = std::clamp(pos.z, loZ, hiZ);
  return Vec3{clampedX, pos.y, clampedZ};
}

double WorldBorder::getDistanceToBorder(double x, double z) const noexcept {
  const double fromNorth = z - minZ();
  const double fromSouth = maxZ() - z;
  const double fromWest = x - minX();
  const double fromEast = maxX() - x;
  return std::min({fromWest, fromEast, fromNorth, fromSouth});
}

double WorldBorder::getDistanceToBorder(Vec3 pos) const noexcept {
  return getDistanceToBorder(pos.x, pos.z);
}

void WorldBorder::tick() noexcept {
  if (!moving_)
    return;
  --lerpProgress_;
  previousSize_ = size_;
  size_ = calculateMovingSize();
  if (lerpProgress_ <= 0) {
    moving_ = false;
    size_ = lerpTo_;
    previousSize_ = lerpTo_;
    lerpFrom_ = lerpTo_;
    lerpBegin_ = 0;
    lerpEnd_ = 0;
    lerpDuration_ = 0;
    lerpProgress_ = 0;
    updateStaticBounds();
    setDirty();
  }
}

WorldBorder::Settings WorldBorder::settings() const noexcept {
  return Settings{
      .centerX = centerX_,
      .centerZ = centerZ_,
      .damagePerBlock = damagePerBlock_,
      .safeZone = safeZone_,
      .warningBlocks = warningBlocks_,
      .warningTime = warningTime_,
      .size = size_,
      .lerpTime = lerpTime(),
      .lerpTarget = lerpTarget(),
  };
}

void WorldBorder::applySettings(const Settings &s,
                                std::int64_t gameTime) noexcept {
  centerX_ = std::clamp(s.centerX, -kMaxCenterCoordinate, kMaxCenterCoordinate);
  centerZ_ = std::clamp(s.centerZ, -kMaxCenterCoordinate, kMaxCenterCoordinate);
  damagePerBlock_ = s.damagePerBlock;
  safeZone_ = s.safeZone;
  warningBlocks_ = s.warningBlocks;
  warningTime_ = s.warningTime;
  if (s.lerpTime > 0) {
    lerpSizeBetween(s.size, s.lerpTarget, s.lerpTime, gameTime);
  } else {
    setSize(s.size);
  }
}

nbt::Tag WorldBorder::saveNbt() const {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("center_x", nbt::Tag::makeDouble(centerX_));
  tag.put("center_z", nbt::Tag::makeDouble(centerZ_));
  tag.put("damage_per_block", nbt::Tag::makeDouble(damagePerBlock_));
  tag.put("safe_zone", nbt::Tag::makeDouble(safeZone_));
  tag.put("warning_blocks", nbt::Tag::makeInt(warningBlocks_));
  tag.put("warning_time", nbt::Tag::makeInt(warningTime_));
  tag.put("size", nbt::Tag::makeDouble(size_));
  tag.put("lerp_time", nbt::Tag::makeLong(lerpTime()));
  tag.put("lerp_target", nbt::Tag::makeDouble(lerpTarget()));
  return tag;
}

void WorldBorder::loadNbt(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return;
  Settings s;
  if (tag.get("center_x") || tag.get("center_z") || tag.get("size") ||
      tag.get("damage_per_block") || tag.get("safe_zone") ||
      tag.get("warning_blocks") || tag.get("warning_time") ||
      tag.get("lerp_time") || tag.get("lerp_target")) {
    s.centerX = readDoubleOr(tag, "center_x", 0.0);
    s.centerZ = readDoubleOr(tag, "center_z", 0.0);
    s.damagePerBlock =
        readDoubleOr(tag, "damage_per_block", kDefaultDamagePerBlock);
    s.safeZone = readDoubleOr(tag, "safe_zone", kDefaultSafeZone);
    s.warningBlocks =
        readIntOr(tag, "warning_blocks", kDefaultWarningBlocks);
    s.warningTime = readIntOr(tag, "warning_time", kDefaultWarningTime);
    s.size = readDoubleOr(tag, "size", kMaxSize);
    s.lerpTime = readLongOr(tag, "lerp_time", 0);
    s.lerpTarget = readDoubleOr(tag, "lerp_target", s.size);
  } else {
    s.centerX = readDoubleOr(tag, "BorderCenterX", 0.0);
    s.centerZ = readDoubleOr(tag, "BorderCenterZ", 0.0);
    s.damagePerBlock =
        readDoubleOr(tag, "BorderDamagePerBlock", kDefaultDamagePerBlock);
    s.safeZone = readDoubleOr(tag, "BorderSafeZone", kDefaultSafeZone);
    s.warningBlocks =
        readIntOr(tag, "BorderWarningBlocks", kDefaultWarningBlocks);
    s.warningTime = readIntOr(tag, "BorderWarningTime", kDefaultWarningTime);
    s.size = readDoubleOr(tag, "BorderSize", kMaxSize);
    s.lerpTime = readLongOr(tag, "BorderSizeLerpTime", 0);
    s.lerpTarget = readDoubleOr(tag, "BorderSizeLerpTarget", s.size);
  }
  suppressObserver_ = true;
  applySettings(s, 0);
  suppressObserver_ = false;
  clearDirty();
}

void WorldBorder::saveToLevelData(nbt::Tag &dataTag) const {
  if (!dataTag.isCompound())
    dataTag = nbt::Tag::makeCompound();
  dataTag.put("BorderCenterX", nbt::Tag::makeDouble(centerX_));
  dataTag.put("BorderCenterZ", nbt::Tag::makeDouble(centerZ_));
  dataTag.put("BorderSize", nbt::Tag::makeDouble(size_));
  dataTag.put("BorderSizeLerpTarget", nbt::Tag::makeDouble(lerpTarget()));
  dataTag.put("BorderSizeLerpTime", nbt::Tag::makeLong(lerpTime()));
  dataTag.put("BorderDamagePerBlock", nbt::Tag::makeDouble(damagePerBlock_));
  dataTag.put("BorderSafeZone", nbt::Tag::makeDouble(safeZone_));
  dataTag.put("BorderWarningBlocks", nbt::Tag::makeInt(warningBlocks_));
  dataTag.put("BorderWarningTime", nbt::Tag::makeInt(warningTime_));
}

void WorldBorder::loadFromLevelData(const nbt::Tag &dataTag) {
  if (!dataTag.isCompound())
    return;
  if (const nbt::Tag *wb = dataTag.get("world_border");
      wb && wb->isCompound()) {
    loadNbt(*wb);
    return;
  }
  const bool hasAnyBorderField =
      dataTag.get("BorderCenterX") || dataTag.get("BorderCenterZ") ||
      dataTag.get("BorderSize") || dataTag.get("BorderSizeLerpTarget") ||
      dataTag.get("BorderSizeLerpTime") ||
      dataTag.get("BorderDamagePerBlock") || dataTag.get("BorderSafeZone") ||
      dataTag.get("BorderWarningBlocks") || dataTag.get("BorderWarningTime");
  if (hasAnyBorderField)
    loadNbt(dataTag);
}

void WorldBorder::loadFromDocument(const nbt::RootTag &root) {
  const nbt::Tag *data = root.value.get("data");
  if (!data || !data->isCompound()) {
    std::cerr << "Error loading saved data world_border: missing or invalid "
                 "'data' compound; using default world border\n";
    suppressObserver_ = true;
    applySettings(Settings{}, 0);
    suppressObserver_ = false;
    clearDirty();
    return;
  }
  loadNbt(*data);
}

void WorldBorder::saveToDocument(nbt::RootTag &document) const {
  if (!document.value.isCompound())
    document = emptyWorldBorderDocument();
  document.value.put("DataVersion",
                     nbt::Tag::makeInt(expectedDataVersion()));
  nbt::Tag *data = document.value.get("data");
  if (!data || !data->isCompound()) {
    document.value.put("data", nbt::Tag::makeCompound());
    data = document.value.get("data");
  }
  const nbt::Tag encoded = saveNbt();
  for (const auto &[k, v] : encoded.asCompound())
    data->put(k, v);
}

} // namespace tuff
