#pragma once
/// @file world_border.hpp
/// @brief 对齐 Minecraft Java Edition 26.1 `net.minecraft.world.level.border.WorldBorder`：
///        提供中心点、静态/线性插值边界、安全区与警告阈值、越界判定及
///        `data/minecraft/world_border.dat` / `level.dat` NBT 持久化。

#include "tuff/core/nbt.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/saved_data.hpp"

#include <cstdint>
#include <filesystem>

namespace tuff {

struct WorldObservers;

enum class BorderStatus : std::uint8_t {
  Growing = 0,
  Shrinking = 1,
  Stationary = 2,
};

class WorldBorder final : public SavedData {
public:
  static constexpr double kMaxSize = static_cast<double>(5.999997e7f);
  static constexpr double kMaxCenterCoordinate = 2.9999984e7;
  static constexpr int kDefaultAbsoluteMaxSize = 29999984;
  static constexpr double kDefaultDamagePerBlock = 0.2;
  static constexpr double kDefaultSafeZone = 5.0;
  static constexpr int kDefaultWarningBlocks = 5;
  static constexpr int kDefaultWarningTime = 300;

  struct Settings {
    double centerX = 0.0;
    double centerZ = 0.0;
    double damagePerBlock = kDefaultDamagePerBlock;
    double safeZone = kDefaultSafeZone;
    int warningBlocks = kDefaultWarningBlocks;
    int warningTime = kDefaultWarningTime;
    double size = kMaxSize;
    std::int64_t lerpTime = 0;
    double lerpTarget = 0.0;
  };

  WorldBorder();
  explicit WorldBorder(const Settings &settings);

  static WorldBorder load(const std::filesystem::path &path);

  double centerX() const noexcept { return centerX_; }
  double centerZ() const noexcept { return centerZ_; }
  void setCenter(double x, double z) noexcept;

  double size() const noexcept { return size_; }
  void setSize(double size) noexcept;
  void lerpSizeBetween(double from, double to, std::int64_t ticks,
                       std::int64_t gameTime = 0) noexcept;

  std::int64_t lerpTime() const noexcept { return lerpProgress_; }
  double lerpTarget() const noexcept {
    return moving_ ? lerpTo_ : size_;
  }
  double lerpSpeed() const noexcept;
  BorderStatus status() const noexcept;

  double damagePerBlock() const noexcept { return damagePerBlock_; }
  void setDamagePerBlock(double value) noexcept;

  double safeZone() const noexcept { return safeZone_; }
  void setSafeZone(double value) noexcept;

  int warningBlocks() const noexcept { return warningBlocks_; }
  void setWarningBlocks(int value) noexcept;

  int warningTime() const noexcept { return warningTime_; }
  void setWarningTime(int ticks) noexcept;

  int absoluteMaxSize() const noexcept { return absoluteMaxSize_; }
  void setAbsoluteMaxSize(int value) noexcept;

  double minX(float deltaPartialTick = 0.0f) const noexcept;
  double maxX(float deltaPartialTick = 0.0f) const noexcept;
  double minZ(float deltaPartialTick = 0.0f) const noexcept;
  double maxZ(float deltaPartialTick = 0.0f) const noexcept;

  bool isWithinBounds(Pos pos) const noexcept;
  bool isWithinBounds(Vec3 pos) const noexcept;
  bool isWithinBounds(const Aabb &box) const noexcept;
  bool isWithinBounds(double x, double z, double margin = 0.0) const noexcept;

  Pos clampToBounds(Pos pos) const noexcept;
  Vec3 clampVec3ToBound(Vec3 pos) const noexcept;

  double getDistanceToBorder(double x, double z) const noexcept;
  double getDistanceToBorder(Vec3 pos) const noexcept;

  void tick() noexcept;

  Settings settings() const noexcept;
  void applySettings(const Settings &settings,
                     std::int64_t gameTime = 0) noexcept;

  nbt::Tag saveNbt() const;
  void loadNbt(const nbt::Tag &tag);

  void saveToLevelData(nbt::Tag &dataTag) const;
  void loadFromLevelData(const nbt::Tag &dataTag);

  void loadFromDocument(const nbt::RootTag &root) override;
  void saveToDocument(nbt::RootTag &document) const override;

  void setObservers(const WorldObservers *observers) noexcept {
    observers_ = observers;
  }

private:
  void notifyObserver() const noexcept;
  double interpolatedSize(float deltaPartialTick) const noexcept;
  double calculateMovingSize() const noexcept;
  void updateStaticBounds() noexcept;

  double centerX_ = 0.0;
  double centerZ_ = 0.0;
  double damagePerBlock_ = kDefaultDamagePerBlock;
  double safeZone_ = kDefaultSafeZone;
  int warningBlocks_ = kDefaultWarningBlocks;
  int warningTime_ = kDefaultWarningTime;
  int absoluteMaxSize_ = kDefaultAbsoluteMaxSize;

  bool moving_ = false;
  double size_ = kMaxSize;
  double previousSize_ = kMaxSize;
  double lerpFrom_ = kMaxSize;
  double lerpTo_ = kMaxSize;
  std::int64_t lerpBegin_ = 0;
  std::int64_t lerpEnd_ = 0;
  std::int64_t lerpDuration_ = 0;
  std::int64_t lerpProgress_ = 0;

  double staticMinX_ = -kDefaultAbsoluteMaxSize;
  double staticMinZ_ = -kDefaultAbsoluteMaxSize;
  double staticMaxX_ = kDefaultAbsoluteMaxSize;
  double staticMaxZ_ = kDefaultAbsoluteMaxSize;
  const WorldObservers *observers_ = nullptr;
  bool suppressObserver_ = false;
};

} // namespace tuff
