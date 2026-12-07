#pragma once
/// @file random_sequences.hpp
/// @brief 26.1 `RandomSequence` 与 `RandomSequences` 确定性命名随机序列及其持久化。
///
/// 源码对照：`net.minecraft.world.RandomSequence`、
/// `net.minecraft.world.RandomSequences`、
/// `net.minecraft.world.level.levelgen.RandomSupport` 与
/// `net.minecraft.world.level.levelgen.XoroshiroRandomSource`。

#include "tuff/core/nbt.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace tuff {

/// 单个命名随机序列（对应 `net.minecraft.world.RandomSequence`）。
class RandomSequence {
public:
  explicit RandomSequence(worldgen::XoroshiroRandomSource source)
      : source_(std::make_shared<worldgen::XoroshiroRandomSource>(
            std::move(source))) {}

  RandomSequence(std::int64_t seed, std::string_view key)
      : RandomSequence(seed, std::optional<std::string_view>(key)) {}

  RandomSequence(std::int64_t seed, std::optional<std::string_view> key)
      : RandomSequence(createSequence(seed, key)) {}

  RandomSequence(const RandomSequence &other) : RandomSequence(other.random()) {}
  RandomSequence &operator=(const RandomSequence &other) {
    if (this != &other)
      *this = RandomSequence(other);
    return *this;
  }
  RandomSequence(RandomSequence &&) noexcept = default;
  RandomSequence &operator=(RandomSequence &&) noexcept = default;

  /// 对应 `RandomSequence.seedForKey(Identifier)`：
  /// 计算规范化 Identifier 字符串的 UTF-8 MD5（大端高低 64 位）。
  static worldgen::Seed128bit seedForKey(std::string_view key) noexcept;

  /// 对应 `RandomSequence.createSequence(long, Optional<Identifier>)`。
  static worldgen::XoroshiroRandomSource
  createSequence(std::int64_t seed, std::optional<std::string_view> key) noexcept;

  worldgen::XoroshiroRandomSource &random() noexcept { return *source_; }
  const worldgen::XoroshiroRandomSource &random() const noexcept {
    return *source_;
  }

private:
  friend class RandomSequences;
  std::shared_ptr<worldgen::XoroshiroRandomSource> source_;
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
    DirtyMarkingRandomSource(
        std::shared_ptr<worldgen::XoroshiroRandomSource> random,
        std::weak_ptr<bool> dirtyFlag) noexcept
        : random_(std::move(random)), dirtyFlag_(std::move(dirtyFlag)) {}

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

    worldgen::XoroshiroRandomSource *inner() noexcept { return random_.get(); }
    const worldgen::XoroshiroRandomSource *inner() const noexcept {
      return random_.get();
    }

  private:
    void markDirty() noexcept {
      if (const auto dirty = dirtyFlag_.lock())
        *dirty = true;
    }

    std::shared_ptr<worldgen::XoroshiroRandomSource> random_;
    std::weak_ptr<bool> dirtyFlag_;
  };

  RandomSequences();
  RandomSequences(std::int32_t salt, bool includeWorldSeed,
                  bool includeSequenceId);
  RandomSequences(const RandomSequences &other);
  RandomSequences &operator=(const RandomSequences &other);
  RandomSequences(RandomSequences &&) = default;
  RandomSequences &operator=(RandomSequences &&) = default;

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

  bool dirty() const noexcept;
  void setDirty(bool value = true) noexcept;
  void clearDirty() noexcept { setDirty(false); }
  bool saveIfDirty(const std::filesystem::path &path);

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
                                bool includeSequenceId) const;

  std::int32_t salt_ = 0;
  bool includeWorldSeed_ = true;
  bool includeSequenceId_ = true;
  std::shared_ptr<bool> dirtyFlag_ = std::make_shared<bool>(false);
  std::map<std::string, RandomSequence, std::less<>> sequences_;
};

} // namespace tuff
