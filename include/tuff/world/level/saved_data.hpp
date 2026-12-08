#pragma once
/// @file saved_data.hpp
/// @brief 对齐原版 `net.minecraft.world.level.saveddata.SavedData` 的统一持久化接口类
///        与原子 gzip NBT 文件读写工具。
///
/// 源码对照：`net/minecraft/world/level/saveddata/SavedData.java` 与
/// `net/minecraft/world/level/storage/SavedDataStorage.java`（同一份 gzip NBT
/// `data/<ns>/<name>.dat` 封包、`DataVersion` 校验与非破坏性原子替换）。
///
/// 只依赖 `tuff/core/nbt.hpp` 与标准库：本文件位于 `include/tuff/world/level/`，
/// 严禁引入任何网络/协议层头文件。

#include "tuff/core/nbt.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace tuff {

/// 所有磁盘 `data/<ns>/<name>.dat` 持久化对象的统一抽象基类。
/// 负责维护脏标记（`dirty_`）与原始 NBT 根文档模板（`document_`，用于保留未知扩展字段）。
class SavedData {
public:
  static constexpr std::int32_t kDefaultDataVersion = 4786;
  /// Java 26.1 `SavedDataStorage.readTagFromDisk`: missing `DataVersion`
  /// defaults to `1343` (`NbtUtils.getDataVersion(tag, 1343)`).
  static constexpr std::int32_t kDefaultMissingDataVersion = 1343;

  virtual ~SavedData() = default;

  bool dirty() const noexcept { return dirty_; }
  void setDirty(bool value = true) noexcept { dirty_ = value; }
  void clearDirty() noexcept { dirty_ = false; }

  /// 期望的存档 DataVersion（默认 26.1 = 4786）。
  virtual std::int32_t expectedDataVersion() const noexcept {
    return kDefaultDataVersion;
  }

  /// 子类将解析后的根 NBT 文档解码到运行时状态（可保留 `document_` 供无损回写）。
  virtual void loadFromDocument(const nbt::RootTag &root) = 0;

  /// 子类将运行时状态写回 `document`（不得丢弃未知的顶层或嵌套扩展字段）。
  virtual void saveToDocument(nbt::RootTag &document) const = 0;

  /// 从磁盘读取 gzip NBT 并填充当前对象；文件不存在时返回 false（保持默认状态，不抛异常）。
  ///
  /// 对齐 Java 26.1 `SavedDataStorage.readTagFromDisk`：
  /// - 文件不存在：返回 false，对象保持构造后的默认状态；
  /// - gzip 与未压缩 NBT 均可读（`SavedDataStorage` 兼容两种封包，新写入一律 gzip）；
  /// - 缺失或非数值 `DataVersion` 时按 `CompoundTag.getIntOr` 语义默认按 `1343` 经 DataFixer 升级至 `expectedDataVersion()`；
  /// - 任意数值型 `DataVersion`（Byte/Short/Int/Long/Float/Double）均按 `NumericTag.intValue()` 读取；
  /// - 负数、非有限浮点或大于 `expectedDataVersion()` 的 `DataVersion` 抛 `nbt::Error`；
  /// - I/O 或 NBT 解析失败抛 `nbt::Error`。
  /// 成功读取时 `document_` 保留磁盘原始根文档（含未知顶层字段），并清除 `dirty_`。
  bool loadFile(const std::filesystem::path &path);

  /// 对齐 Java 26.1 `SavedDataStorage.readSavedData` / `computeIfAbsent`：
  /// 读取成功返回 true；文件不存在或损坏/解析失败时记录错误日志、清除脏标记并返回 false，
  /// 不中断世界加载且不覆写磁盘上的原文件。
  bool loadFileOrDefault(const std::filesystem::path &path,
                         std::string *outError = nullptr);

  /// 仅当 `dirty()` 为真时，更新 `document_` 并原子写盘；成功写入后清除 `dirty_` 并返回 true。
  /// 写入失败抛 `nbt::Error` 并保持 `dirty_` 不变，磁盘上的原文件不会被破坏。
  bool saveIfDirty(const std::filesystem::path &path);

protected:
  SavedData() = default;
  explicit SavedData(nbt::RootTag initialDoc) : document_(std::move(initialDoc)) {}

  nbt::RootTag document_{};
  bool dirty_ = false;
};

namespace saved_data {

/// 读取 gzip 压缩的 NBT 根文档；文件不存在返回 `std::nullopt`，I/O 或格式错误抛 `nbt::Error`。
/// 与 `SavedDataStorage` 一致，未压缩的裸 NBT 流同样可读。
std::optional<nbt::RootTag> readGzipNbt(const std::filesystem::path &path);

/// 将 `nbt::RootTag` gzip 压缩后以“同目录临时文件 + 原子重命名”写盘。
/// 若 `keepOldBackup == true` 且目标已存在，则保留旧文件为 `<filename>_old`（用于 `level.dat`）。
///
/// 并发/崩溃安全性（与迁移前 `storage.cpp` 的 `replaceWithGzip` 等价或更强）：
/// 1. 临时文件与目标同目录（保证 rename 不跨文件系统），名字带进程内单调序号与随机数；
/// 2. 以独占方式创建（`O_CREAT | O_EXCL` / `fopen("wbx")`），绝不截断或跟随已存在的路径，
///    因此不会覆盖他人文件，也不会经由符号链接写到别处；
/// 3. 写入 / flush / close 任一失败即删除该临时文件再抛异常；
/// 4. 目标只在临时文件写完之后才通过 `rename` 替换，异常路径不会触碰原文件；
/// 5. `keepOldBackup` 先用同样方式写一份 `<filename>_old` 再 rename，两个文件各自原子。
void writeGzipNbtAtomic(const std::filesystem::path &path,
                        const nbt::RootTag &root,
                        bool keepOldBackup = false);

} // namespace saved_data
} // namespace tuff
