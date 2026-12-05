#include "tuff/world/loot/number_provider.hpp"

#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tuff {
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

std::string normalizeStorageId(std::string_view id) {
  if (id.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(id);
  return std::string(id);
}

const Entity *resolveScoreEntity(NumberProvider::ScoreTarget target,
                                 const LootParams &params) noexcept {
  switch (target) {
  case NumberProvider::ScoreTarget::This:
    return params.thisEntity;
  case NumberProvider::ScoreTarget::Attacker:
    return params.attackingEntity;
  case NumberProvider::ScoreTarget::DirectAttacker:
    return params.directAttackingEntity;
  case NumberProvider::ScoreTarget::AttackingPlayer:
    return params.lastDamagePlayer;
  case NumberProvider::ScoreTarget::Fixed:
    return nullptr;
  }
  return nullptr;
}

std::optional<float> evaluateScoreFloat(const LootContext &context,
                                        NumberProvider::ScoreTarget target,
                                        const std::string &targetName,
                                        const std::string &objectiveName,
                                        float scale) {
  const World *world = context.world();
  if (!world)
    return std::nullopt;
  std::string holder;
  if (target == NumberProvider::ScoreTarget::Fixed) {
    holder = targetName;
  } else {
    const Entity *ent = resolveScoreEntity(target, context.params());
    if (!ent)
      return std::nullopt;
    holder = entityScoreboardName(*ent);
  }
  if (holder.empty())
    return std::nullopt;
  const Scoreboard &sb = world->scoreboard();
  if (!sb.getObjective(objectiveName))
    return std::nullopt;
  const Score *info = sb.getPlayerScoreInfo(holder, objectiveName);
  if (!info)
    return std::nullopt;
  return static_cast<float>(info->value) * scale;
}

const nbt::Tag *evaluateStorageNumeric(const LootContext &context,
                                       const std::string &storageId,
                                       const command::NbtPath *path) {
  const World *world = context.world();
  if (!world || !path)
    return nullptr;
  const auto it = world->commandStorage.find(normalizeStorageId(storageId));
  if (it == world->commandStorage.end() || !it->second.isCompound())
    return nullptr;
  const std::vector<const nbt::Tag *> matches = path->get(it->second);
  if (matches.size() == 1 && matches[0] && matches[0]->isNumeric())
    return matches[0];
  return nullptr;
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

NumberProvider NumberProvider::score(ScoreTarget target, std::string targetName,
                                     std::string objective, float scale) {
  NumberProvider p;
  p.kind_ = Kind::Score;
  p.scoreTarget_ = target;
  p.stringA_ = std::move(targetName);
  p.stringB_ = std::move(objective);
  p.scale_ = scale;
  return p;
}

NumberProvider NumberProvider::storage(std::string storageId,
                                       std::string path) {
  NumberProvider p;
  p.kind_ = Kind::Storage;
  p.stringA_ = normalizeStorageId(storageId);
  p.stringB_ = std::move(path);
  command::StringReader reader(p.stringB_);
  if (auto parsed = command::parseNbtPath(reader); parsed && !reader.canRead()) {
    p.parsedPath_ =
        std::make_shared<const command::NbtPath>(std::move(*parsed));
  }
  return p;
}

NumberProvider NumberProvider::enchantmentLevel(
    std::shared_ptr<const LevelBasedValueIR> amount) {
  NumberProvider p;
  p.kind_ = Kind::EnchantmentLevel;
  p.levelAmount_ = std::move(amount);
  return p;
}

NumberProvider NumberProvider::sum(std::vector<NumberProvider> summands) {
  NumberProvider p;
  p.kind_ = Kind::Sum;
  p.children_ = std::move(summands);
  return p;
}

NumberProvider NumberProvider::environmentAttribute(std::string attributeId) {
  NumberProvider p;
  p.kind_ = Kind::EnvironmentAttribute;
  p.stringA_ = normalizeStorageId(attributeId);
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
  case Kind::Score:
    return evaluateScoreFloat(context, scoreTarget_, stringA_, stringB_, scale_)
        .value_or(0.0f);
  case Kind::Storage: {
    const nbt::Tag *tag =
        evaluateStorageNumeric(context, stringA_, parsedPath_.get());
    if (!tag)
      return 0.0f;
    return tag->isInteger() ? static_cast<float>(tag->asNumber())
                            : static_cast<float>(tag->asReal());
  }
  case Kind::EnchantmentLevel:
    return levelAmount_
               ? levelAmount_->calculate(context.params().enchantmentLevel)
               : 0.0f;
  case Kind::Sum: {
    float total = 0.0f;
    for (const NumberProvider &child : children_)
      total += child.getFloat(context);
    return total;
  }
  case Kind::EnvironmentAttribute: {
    const World *world = context.world();
    if (!world)
      return 0.0f;
    std::optional<Pos> pos;
    if (context.params().origin) {
      const Vec3 &o = *context.params().origin;
      pos = Pos{static_cast<int>(std::floor(o.x)),
                static_cast<int>(std::floor(o.y)),
                static_cast<int>(std::floor(o.z))};
    }
    return evaluateEnvironmentAttributeFloat(*world, pos, stringA_).value_or(0.0f);
  }
  case Kind::Unsupported:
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
  case Kind::Score:
  case Kind::EnchantmentLevel:
    return javaMathRound(getFloat(context));
  case Kind::Storage: {
    const nbt::Tag *tag =
        evaluateStorageNumeric(context, stringA_, parsedPath_.get());
    if (!tag)
      return 0;
    return tag->isInteger() ? static_cast<int>(tag->asNumber())
                            : static_cast<int>(tag->asReal());
  }
  case Kind::Sum:
    return static_cast<int>(std::floor(getFloat(context)));
  case Kind::EnvironmentAttribute:
    return javaMathRound(getFloat(context));
  case Kind::Unsupported:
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

} // namespace tuff
