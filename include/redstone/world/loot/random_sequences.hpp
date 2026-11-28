#pragma once
/// @file random_sequences.hpp
/// @brief 26.1 `RandomSequence` 与 `RandomSequences` 确定性命名随机序列及其持久化。
///
/// 源码对照：`net.minecraft.world.RandomSequence`、
/// `net.minecraft.world.RandomSequences`、
/// `net.minecraft.world.level.levelgen.RandomSupport` 与
/// `net.minecraft.world.level.levelgen.XoroshiroRandomSource`。

#include "redstone/core/nbt.hpp"
#include "redstone/world/level/saved_data.hpp"
#include "redstone/world/levelgen/random_source.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace redstone {

/// 单个命名随机序列（对应 `net.minecraft.world.RandomSequence`）。
class RandomSequence {
public:
  explicit RandomSequence(worldgen::XoroshiroRandomSource source) noexcept
      : source_(std::move(source)) {}

  RandomSequence(std::int64_t seed, std::string_view key)
      : source_(createSequence(seed, std::optional<std::string_view>(key))) {}

  RandomSequence(std::int64_t seed, std::optional<std::string_view> key)
      : source_(createSequence(seed, key)) {}

  /// 对应 `RandomSequence.seedForKey(Identifier)`：
  /// 计算规范化 Identifier 字符串的 UTF-8 MD5（大端高低 64 位）。
  static worldgen::Seed128bit seedForKey(std::string_view key) noexcept;

  /// 对应 `RandomSequence.createSequence(long, Optional<Identifier>)`。
  static worldgen::XoroshiroRandomSource
  createSequence(std::int64_t seed, std::optional<std::string_view> key) noexcept;

  worldgen::XoroshiroRandomSource &random() noexcept { return source_; }
  const worldgen::XoroshiroRandomSource &random() const noexcept {
    return source_;
  }

private:
  worldgen::XoroshiroRandomSource source_;
};

/// 26.1 `data/minecraft/random_sequences.dat` SavedData 路径（对应
/// `RandomSequences.TYPE` 与 `DimensionStorageFileFix`）。
std::filesystem::path randomSequencesPath(const std::filesystem::path &worldDir);

/// 服务端/世界级命名随机序列管理器（对应 `net.minecraft.world.RandomSequences`）。
/// 支持世界种子 + 序列名派生、`salt` / `include_world_seed` / `include_sequence_id`
/// 配置、脏标记包装器 `DirtyMarkingRandomSource`，以及 26.1 SavedData NBT 读写。
class RandomSequences : public SavedData {
public:
  static constexpr std::int32_t kDataVersion = 4786;

  /// 对应 `RandomSequences.DirtyMarkingRandomSource`：每次消耗随机流时标记容器为脏。
  class DirtyMarkingRandomSource final : public worldgen::RandomSource {
  public:
    DirtyMarkingRandomSource(RandomSequences *owner,
                             worldgen::XoroshiroRandomSource *random) noexcept
        : owner_(owner), random_(random) {}

    worldgen::PositionalRandomFactory forkPositional() override;
    void setSeed(std::int64_t seed) override;
    std::int32_t nextInt() override;
    std::int32_t nextInt(std::int32_t bound) override;
    std::int64_t nextLong() override;
    bool nextBoolean() override;
    float nextFloat() override;
    double nextDouble() override;
    double nextGaussian() override;
    void consumeCount(int rounds) override;

    worldgen::XoroshiroRandomSource *inner() noexcept { return random_; }
    const worldgen::XoroshiroRandomSource *inner() const noexcept {
      return random_;
    }

  private:
    void markDirty() noexcept {
      if (owner_)
        owner_->setDirty();
    }

    RandomSequences *owner_ = nullptr;
    worldgen::XoroshiroRandomSource *random_ = nullptr;
  };

  RandomSequences();
  RandomSequences(std::int32_t salt, bool includeWorldSeed,
                  bool includeSequenceId);

  /// 从 `data/minecraft/random_sequences.dat` 加载；文件不存在时返回默认空容器。
  /// 若 DataVersion != 4786 或 NBT 结构畸形则抛出 `nbt::Error`。
  /// 读盘与 DataVersion 校验由 `SavedData::loadFile` 承担，NBT 结构校验仍由 `fromNbt` 负责。
  static RandomSequences load(const std::filesystem::path &path);

  /// 获取或按需创建指定 key 的随机序列，并返回会标记脏状态的随机源包装器。
  DirtyMarkingRandomSource get(std::string_view key, std::int64_t worldSeed);

  /// 直接访问底层序列对象（不存在时按当前默认参数创建，不触发脏标记）。
  RandomSequence &getOrCreateSequence(std::string_view key,
                                      std::int64_t worldSeed);
  const RandomSequence *find(std::string_view key) const;

  void setSeedDefaults(std::int32_t salt, bool includeWorldSeed,
                       bool includeSequenceId) noexcept {
    salt_ = salt;
    includeWorldSeed_ = includeWorldSeed;
    includeSequenceId_ = includeSequenceId;
  }

  std::int32_t salt() const noexcept { return salt_; }
  bool includeWorldSeed() const noexcept { return includeWorldSeed_; }
  bool includeSequenceId() const noexcept { return includeSequenceId_; }

  int clear();
  void reset(std::string_view key, std::int64_t worldSeed);
  void reset(std::string_view key, std::int64_t worldSeed, std::int32_t salt,
             bool includeWorldSeed, bool includeSequenceId);

  std::size_t size() const noexcept { return sequences_.size(); }
  bool empty() const noexcept { return sequences_.empty(); }

  template <typename Fn> void forAllSequences(Fn &&fn) const {
    for (const auto &[key, seq] : sequences_) {
      fn(std::string_view(key), seq);
    }
  }

  /// `dirty()` / `setDirty()` / `clearDirty()` 与 `saveIfDirty(path)` 均继承自
  /// `SavedData`：仅当 dirty 为真时写入 gzip NBT 文件，保留未知顶层字段并更新 `data`，
  /// 写入成功后清除 dirty 标志并返回 true。

  /// 序列化为完整 26.1 SavedData 根文档（DataVersion = 4786）。
  nbt::RootTag toNbt() const;
  static RandomSequences fromNbt(const nbt::RootTag &root);

  void loadFromDocument(const nbt::RootTag &root) override;
  void saveToDocument(nbt::RootTag &document) const override;

private:
  static std::string normalizeKey(std::string_view key);
  RandomSequence createSequence(std::string_view normalizedKey,
                                std::int64_t worldSeed, std::int32_t salt,
                                bool includeWorldSeed,
                                bool includeSequenceId) const noexcept;

  std::int32_t salt_ = 0;
  bool includeWorldSeed_ = true;
  bool includeSequenceId_ = true;
  std::map<std::string, RandomSequence, std::less<>> sequences_;
};

} // namespace redstone
