#pragma once
/// @file map_data.hpp
/// @brief 地图物品持久化数据（对齐 26.1 `MapItemSavedData` 与 `MapColor` 采样映射）。

#include "tuff/core/nbt.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tuff {

class World;

/// 对齐 26.1 `net.minecraft.world.level.saveddata.maps.MapItemSavedData`：
/// 存储 128x128 地图像素颜色字节（`colorId * 4 + brightness`）、缩放倍率、中心坐标与装饰标记。
struct MapItemSavedData {
  struct MapDecoration {
    std::uint8_t type = 0;
    std::int8_t x = 0;
    std::int8_t y = 0;
    std::int8_t rot = 0;
    std::optional<std::string> name;
    bool operator==(const MapDecoration &) const = default;
  };

  int centerX = 0;
  int centerZ = 0;
  std::string dimension = "minecraft:overworld";
  std::uint8_t scale = 0;
  bool trackingPosition = true;
  bool unlimitedTracking = false;
  bool locked = false;
  std::array<std::uint8_t, 128 * 128> colors{};
  std::vector<MapDecoration> decorations;

  static MapItemSavedData createFresh(double originX, double originZ,
                                      std::uint8_t scale,
                                      bool trackingPosition,
                                      bool unlimitedTracking,
                                      std::string dimension = "minecraft:overworld");

  /// 按 `MapItem::update` 语义采样以 `playerPos` 为中心的半径 `radius` 像素内的地表颜色。
  void sampleWorldColors(const World &world, Pos playerPos, int radius);

  MapItemSavedData scaled() const;
  MapItemSavedData lockedCopy() const;

  // SavedData NBT 编解码与单文件持久化（`data/minecraft/maps/map_<id>.dat`）
  nbt::Tag saveNbt() const;
  static MapItemSavedData loadNbt(const nbt::Tag &tag);
  nbt::RootTag saveDocument() const;
  static MapItemSavedData loadDocument(const nbt::RootTag &root);
  static bool loadFile(const std::filesystem::path &path,
                       MapItemSavedData &out);
  void saveFile(const std::filesystem::path &path) const;
};

/// 26.1 `MapIndex`（`data/minecraft/maps/last_id.dat`）与 `map_<id>.dat` 路径及读写辅助函数。
std::filesystem::path mapIndexPath(const std::filesystem::path &worldDir);
std::filesystem::path mapDataPath(const std::filesystem::path &worldDir,
                                  int mapId);
std::optional<int> loadMapIndexFile(const std::filesystem::path &path);
void saveMapIndexFile(const std::filesystem::path &path, int lastMapId);

/// 从 `<worldDir>/data/minecraft/maps/` 加载 `last_id.dat` 及全部 `map_<id>.dat` 到 `world`。
int loadWorldMaps(World &world, const std::filesystem::path &worldDir);

/// 将 `world` 中全部地图数据写入 `<worldDir>/data/minecraft/maps/map_<id>.dat` 并更新 `last_id.dat`。
int saveWorldMaps(const World &world, const std::filesystem::path &worldDir);

/// 将方块状态映射到 26.1 `MapColor` 基础色号（0..61）。
std::uint8_t blockMapColorId(const BlockState &state);

/// 对应 26.1 `MapItem.onCraftedPostProcess`：消耗 `minecraft:map_post_processing`（0=LOCK, 1=SCALE），
/// 分配新的 `MapItemSavedData` 并写入新的 `minecraft:map_id`。
void applyMapPostProcessing(World &world, struct ItemStack &stack);

} // namespace tuff
