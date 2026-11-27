#include "redstone/world/loot/number_provider.hpp"

#include "redstone/world/loot/loot_context.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace redstone {
namespace {

int javaMathRound(float value) noexcept {
  if (std::isnan(value))
    return 0;
  const double floored = std::floor(static_cast<double>(value) + 0.5);
  if (floored >= static_cast<double>(std::numeric_limits<int>::max()))
    return std::numeric_limits<int>::max();
  if (floored <= static_cast<double>(std::numeric_limits<int>::min()))
    return std::numeric_limits<int>::min();
  return static_cast<int>(floored);
}

} // namespace

NumberProvider NumberProvider::constant(float value) noexcept {
  NumberProvider p;
  p.kind_ = Kind::Constant;
  p.constantValue_ = value;
  return p;
}

NumberProvider NumberProvider::uniform(NumberProvider min, NumberProvider max) {
  NumberProvider p;
  p.kind_ = Kind::Uniform;
  p.first_ = std::make_shared<NumberProvider>(std::move(min));
  p.second_ = std::make_shared<NumberProvider>(std::move(max));
  return p;
}

NumberProvider NumberProvider::binomial(NumberProvider n, NumberProvider pProb) {
  NumberProvider p;
  p.kind_ = Kind::Binomial;
  p.first_ = std::make_shared<NumberProvider>(std::move(n));
  p.second_ = std::make_shared<NumberProvider>(std::move(pProb));
  return p;
}

NumberProvider NumberProvider::unsupported(std::string typeId,
                                           std::string rawJson) {
  NumberProvider p;
  p.kind_ = Kind::Unsupported;
  p.unsupportedType_ = std::move(typeId);
  p.rawJson_ = std::move(rawJson);
  return p;
}

float NumberProvider::getFloat(LootContext &context) const {
  switch (kind_) {
  case Kind::Constant:
    return constantValue_;
  case Kind::Uniform: {
    const float minV = first_ ? first_->getFloat(context) : 0.0f;
    const float maxV = second_ ? second_->getFloat(context) : 0.0f;
    return context.random().nextFloatBetween(minV, maxV);
  }
  case Kind::Binomial:
    return static_cast<float>(getInt(context));
  case Kind::Unsupported:
    // TODO(LT-2/LT-5): support score/storage/sum/enchantment_level/environment_attribute providers.
    return 0.0f;
  }
  return 0.0f;
}

int NumberProvider::getInt(LootContext &context) const {
  switch (kind_) {
  case Kind::Constant:
    return javaMathRound(constantValue_);
  case Kind::Uniform: {
    const int minV = first_ ? first_->getInt(context) : 0;
    const int maxV = second_ ? second_->getInt(context) : 0;
    return context.random().nextIntBetweenInclusive(minV, maxV);
  }
  case Kind::Binomial: {
    const int n = first_ ? first_->getInt(context) : 0;
    const float p = second_ ? second_->getFloat(context) : 0.0f;
    int result = 0;
    for (int i = 0; i < n; ++i) {
      if (context.random().nextFloat() < p)
        ++result;
    }
    return result;
  }
  case Kind::Unsupported:
    // TODO(LT-2/LT-5): support score/storage/sum/enchantment_level/environment_attribute providers.
    return 0;
  }
  return 0;
}

int IntRange::clamp(LootContext &context, int value) const {
  if (!min_.has_value()) {
    if (!max_.has_value())
      return value;
    return std::min(max_->getInt(context), value);
  }
  if (!max_.has_value())
    return std::max(min_->getInt(context), value);
  const int lo = min_->getInt(context);
  const int hi = max_->getInt(context);
  return std::clamp(value, lo, hi);
}

bool IntRange::test(LootContext &context, int value) const {
  if (!min_.has_value()) {
    if (!max_.has_value())
      return true;
    return value <= max_->getInt(context);
  }
  if (!max_.has_value())
    return value >= min_->getInt(context);
  return value >= min_->getInt(context) && value <= max_->getInt(context);
}

} // namespace redstone
