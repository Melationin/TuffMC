#pragma once
/// @file number_provider.hpp
/// @brief 26.1 战利品数值提供器（`NumberProvider`）与整数范围（`IntRange`）。
///
/// 源码对照：`net.minecraft.world.level.storage.loot.providers.number.*` 与
/// `net.minecraft.world.level.storage.loot.IntRange`。

#include <memory>
#include <optional>
#include <string>

namespace redstone {

class LootContext;

/// 26.1 战利品数值提供器（值语义紧凑 IR，支持 `constant`、`uniform`、`binomial`）。
/// 其余仅用于数据包的扩展类型保留占位并在求值时显式 `// TODO` 处理。
class NumberProvider {
public:
  enum class Kind : std::uint8_t {
    Constant = 0,
    Uniform = 1,
    Binomial = 2,
    Unsupported = 3,
  };

  NumberProvider() noexcept = default;
  static NumberProvider constant(float value) noexcept;
  static NumberProvider uniform(NumberProvider min, NumberProvider max);
  static NumberProvider binomial(NumberProvider n, NumberProvider p);
  static NumberProvider unsupported(std::string typeId,
                                    std::string rawJson = {});

  Kind kind() const noexcept { return kind_; }
  bool isConstant() const noexcept { return kind_ == Kind::Constant; }
  float constantValue() const noexcept { return constantValue_; }
  const std::string &unsupportedType() const noexcept { return unsupportedType_; }

  const NumberProvider *firstChild() const noexcept { return first_.get(); }
  const NumberProvider *secondChild() const noexcept { return second_.get(); }

  float getFloat(LootContext &context) const;
  int getInt(LootContext &context) const;

private:
  Kind kind_ = Kind::Constant;
  float constantValue_ = 0.0f;
  std::shared_ptr<const NumberProvider> first_;
  std::shared_ptr<const NumberProvider> second_;
  std::string unsupportedType_;
  std::string rawJson_;
};

/// 26.1 整数区间夹紧/判定工具（对应 `net.minecraft.world.level.storage.loot.IntRange`）。
class IntRange {
public:
  IntRange() = default;
  IntRange(std::optional<NumberProvider> min,
           std::optional<NumberProvider> max) noexcept
      : min_(std::move(min)), max_(std::move(max)) {}

  static IntRange exact(int value) noexcept {
    const auto c = NumberProvider::constant(static_cast<float>(value));
    return IntRange(c, c);
  }
  static IntRange range(int minVal, int maxVal) noexcept {
    return IntRange(NumberProvider::constant(static_cast<float>(minVal)),
                    NumberProvider::constant(static_cast<float>(maxVal)));
  }
  static IntRange lowerBound(int minVal) noexcept {
    return IntRange(NumberProvider::constant(static_cast<float>(minVal)),
                    std::nullopt);
  }
  static IntRange upperBound(int maxVal) noexcept {
    return IntRange(std::nullopt,
                    NumberProvider::constant(static_cast<float>(maxVal)));
  }

  const std::optional<NumberProvider> &min() const noexcept { return min_; }
  const std::optional<NumberProvider> &max() const noexcept { return max_; }

  int clamp(LootContext &context, int value) const;
  bool test(LootContext &context, int value) const;

private:
  std::optional<NumberProvider> min_;
  std::optional<NumberProvider> max_;
};

} // namespace redstone
