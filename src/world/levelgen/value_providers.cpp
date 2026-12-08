#include "tuff/world/levelgen/value_providers.hpp"

#include "tuff/core/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace tuff::worldgen {
namespace {

std::string normalizeProviderId(std::string_view id) {
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

JsonVal asObj(JsonVal v, std::string_view ctx) {
  if (!v.isObject())
    throw std::runtime_error("Expected JSON object in " + std::string(ctx));
  return v;
}

JsonVal reqField(JsonVal obj, const char *key, std::string_view ctx) {
  JsonVal val = obj[key];
  if (!val)
    throw std::runtime_error("Missing field '" + std::string(key) + "' in " +
                             std::string(ctx));
  return val;
}

double asNum(JsonVal v, std::string_view ctx) {
  if (!v.isNumber())
    throw std::runtime_error("Expected number in " + std::string(ctx));
  return v.asDouble();
}

int asInteger(JsonVal v, std::string_view ctx) {
  return static_cast<int>(asNum(v, ctx));
}

std::string asStr(JsonVal v, std::string_view ctx) {
  if (!v.isString())
    throw std::runtime_error("Expected string in " + std::string(ctx));
  return v.asString();
}

const std::array<float, 65536> &sinTable() {
  static const std::array<float, 65536> kSin = []() {
    std::array<float, 65536> tbl{};
    for (int i = 0; i < 65536; ++i) {
      tbl[static_cast<std::size_t>(i)] = static_cast<float>(
          std::sin(static_cast<double>(i) / 10430.378350470453));
    }
    return tbl;
  }();
  return kSin;
}

} // namespace

namespace worldgen_math {

float minecraftSin(double radians) noexcept {
  const auto idx = static_cast<std::size_t>(
      static_cast<std::int64_t>(radians * 10430.378350470453) & 65535LL);
  return sinTable()[idx];
}

float minecraftCos(double radians) noexcept {
  const auto idx = static_cast<std::size_t>(
      static_cast<std::int64_t>(radians * 10430.378350470453 + 16384.0) &
      65535LL);
  return sinTable()[idx];
}

int randomBetweenInclusive(RandomSource &rng, int minInclusive,
                           int maxInclusive) {
  if (minInclusive > maxInclusive)
    return minInclusive;
  return rng.nextInt(maxInclusive - minInclusive + 1) + minInclusive;
}

float randomBetween(RandomSource &rng, float minInclusive,
                    float maxExclusive) {
  if (minInclusive >= maxExclusive)
    return minInclusive;
  return rng.nextFloat() * (maxExclusive - minInclusive) + minInclusive;
}

} // namespace worldgen_math

float FloatProvider::sample(RandomSource &rng) const {
  switch (kind) {
  case FloatProviderKind::Constant:
    return min;
  case FloatProviderKind::Uniform:
    return worldgen_math::randomBetween(rng, min, max);
  case FloatProviderKind::Trapezoid: {
    const float range = max - min;
    const float plateauStart = (range - plateau) / 2.0f;
    const float plateauEnd = range - plateauStart;
    const float f1 = rng.nextFloat();
    const float f2 = rng.nextFloat();
    return min + f1 * plateauEnd + f2 * plateauStart;
  }
  case FloatProviderKind::ClampedNormal: {
    const float val = mean + static_cast<float>(rng.nextGaussian()) * deviation;
    return std::clamp(val, min, max);
  }
  }
  return min;
}

FloatProvider parseFloatProviderJson(JsonVal v, std::string_view ctx) {
  if (v.isNumber())
    return FloatProvider::constant(static_cast<float>(v.asDouble()));
  const JsonVal obj = asObj(v, ctx);
  if (JsonVal val = obj["value"]; val && val.isNumber()) {
    return FloatProvider::constant(static_cast<float>(val.asDouble()));
  }
  const std::string type =
      normalizeProviderId(asStr(reqField(obj, "type", ctx), ctx));
  JsonVal body = obj;
  if (JsonVal val = obj["value"]; val && val.isObject()) {
    body = val;
  }
  if (type == "minecraft:constant") {
    return FloatProvider::constant(
        static_cast<float>(asNum(reqField(body, "value", ctx), ctx)));
  }
  if (type == "minecraft:uniform") {
    FloatProvider p;
    p.kind = FloatProviderKind::Uniform;
    p.min =
        static_cast<float>(asNum(reqField(body, "min_inclusive", ctx), ctx));
    p.max =
        static_cast<float>(asNum(reqField(body, "max_exclusive", ctx), ctx));
    return p;
  }
  if (type == "minecraft:trapezoid") {
    FloatProvider p;
    p.kind = FloatProviderKind::Trapezoid;
    p.min = static_cast<float>(asNum(reqField(body, "min", ctx), ctx));
    p.max = static_cast<float>(asNum(reqField(body, "max", ctx), ctx));
    p.plateau =
        static_cast<float>(asNum(reqField(body, "plateau", ctx), ctx));
    return p;
  }
  if (type == "minecraft:clamped_normal") {
    FloatProvider p;
    p.kind = FloatProviderKind::ClampedNormal;
    p.mean = static_cast<float>(asNum(reqField(body, "mean", ctx), ctx));
    p.deviation =
        static_cast<float>(asNum(reqField(body, "deviation", ctx), ctx));
    p.min = static_cast<float>(asNum(reqField(body, "min", ctx), ctx));
    p.max = static_cast<float>(asNum(reqField(body, "max", ctx), ctx));
    return p;
  }
  throw std::runtime_error("Unsupported FloatProvider '" + type + "' in " +
                           std::string(ctx));
}

int IntProvider::sample(RandomSource &rng) const {
  switch (kind) {
  case IntProviderKind::Constant:
    return minInclusive;
  case IntProviderKind::Uniform:
    return worldgen_math::randomBetweenInclusive(rng, minInclusive,
                                                 maxInclusive);
  case IntProviderKind::BiasedToBottom: {
    const int span = maxInclusive - minInclusive + 1;
    if (span <= 0)
      return minInclusive;
    const int inner = rng.nextInt(span);
    return minInclusive + rng.nextInt(inner + 1);
  }
  case IntProviderKind::Clamped:
    if (child.empty())
      return minInclusive;
    return std::clamp(child[0].sample(rng), minInclusive, maxInclusive);
  case IntProviderKind::ClampedNormal: {
    const float v = mean + static_cast<float>(rng.nextGaussian()) * deviation;
    const float clamped =
        std::clamp(v, static_cast<float>(minInclusive),
                   static_cast<float>(maxInclusive));
    return static_cast<int>(clamped);
  }
  case IntProviderKind::WeightedList: {
    if (weighted.empty())
      return 0;
    int totalWeight = 0;
    for (const auto &e : weighted)
      totalWeight += e.weight;
    if (totalWeight <= 0)
      return weighted[0].provider[0].sample(rng);
    int r = rng.nextInt(totalWeight);
    for (const auto &e : weighted) {
      r -= e.weight;
      if (r < 0)
        return e.provider[0].sample(rng);
    }
    return weighted.back().provider[0].sample(rng);
  }
  case IntProviderKind::Trapezoid: {
    if (plateau == 0 && maxInclusive == -minInclusive) {
      const int a = rng.nextInt(maxInclusive + 1);
      const int b = rng.nextInt(maxInclusive + 1);
      return a - b;
    }
    const int range = maxInclusive - minInclusive;
    if (plateau == range) {
      return worldgen_math::randomBetweenInclusive(rng, minInclusive,
                                                   maxInclusive);
    }
    const int plateauStart = (range - plateau) / 2;
    const int plateauEnd = range - plateauStart;
    const int r1 =
        worldgen_math::randomBetweenInclusive(rng, 0, plateauEnd);
    const int r2 =
        worldgen_math::randomBetweenInclusive(rng, 0, plateauStart);
    return minInclusive + r1 + r2;
  }
  }
  return minInclusive;
}

IntProvider parseIntProviderJson(JsonVal v, std::string_view ctx) {
  if (v.isNumber())
    return IntProvider::constant(asInteger(v, ctx));
  const JsonVal obj = asObj(v, ctx);
  const std::string type =
      normalizeProviderId(asStr(reqField(obj, "type", ctx), ctx));
  JsonVal body = obj;
  if (JsonVal val = obj["value"]; val && val.isObject()) {
    body = val;
  }
  if (type == "minecraft:constant") {
    return IntProvider::constant(asInteger(reqField(body, "value", ctx), ctx));
  }
  if (type == "minecraft:uniform") {
    IntProvider p;
    p.kind = IntProviderKind::Uniform;
    p.minInclusive = asInteger(reqField(body, "min_inclusive", ctx), ctx);
    p.maxInclusive = asInteger(reqField(body, "max_inclusive", ctx), ctx);
    return p;
  }
  if (type == "minecraft:biased_to_bottom") {
    IntProvider p;
    p.kind = IntProviderKind::BiasedToBottom;
    p.minInclusive = asInteger(reqField(body, "min_inclusive", ctx), ctx);
    p.maxInclusive = asInteger(reqField(body, "max_inclusive", ctx), ctx);
    return p;
  }
  if (type == "minecraft:clamped") {
    IntProvider p;
    p.kind = IntProviderKind::Clamped;
    p.minInclusive = asInteger(reqField(body, "min_inclusive", ctx), ctx);
    p.maxInclusive = asInteger(reqField(body, "max_inclusive", ctx), ctx);
    p.child.push_back(parseIntProviderJson(reqField(body, "source", ctx), ctx));
    return p;
  }
  if (type == "minecraft:clamped_normal") {
    IntProvider p;
    p.kind = IntProviderKind::ClampedNormal;
    p.mean = static_cast<float>(asNum(reqField(body, "mean", ctx), ctx));
    p.deviation =
        static_cast<float>(asNum(reqField(body, "deviation", ctx), ctx));
    p.minInclusive = asInteger(reqField(body, "min_inclusive", ctx), ctx);
    p.maxInclusive = asInteger(reqField(body, "max_inclusive", ctx), ctx);
    return p;
  }
  if (type == "minecraft:weighted_list") {
    IntProvider p;
    p.kind = IntProviderKind::WeightedList;
    const JsonVal dist = reqField(body, "distribution", ctx);
    if (!dist.isArray())
      throw std::runtime_error("Expected distribution array in " +
                               std::string(ctx));
    for (JsonVal el : dist.items()) {
      const JsonVal eo = asObj(el, ctx);
      WeightedIntEntry we;
      we.weight = asInteger(reqField(eo, "weight", ctx), ctx);
      we.provider.push_back(
          parseIntProviderJson(reqField(eo, "data", ctx), ctx));
      p.weighted.push_back(std::move(we));
    }
    return p;
  }
  if (type == "minecraft:trapezoid") {
    IntProvider p;
    p.kind = IntProviderKind::Trapezoid;
    p.minInclusive = asInteger(reqField(body, "min", ctx), ctx);
    p.maxInclusive = asInteger(reqField(body, "max", ctx), ctx);
    if (JsonVal pv = body["plateau"]) {
      p.plateau = asInteger(pv, ctx);
    }
    return p;
  }
  throw std::runtime_error("Unsupported IntProvider '" + type + "' in " +
                           std::string(ctx));
}

VerticalAnchor parseVerticalAnchorJson(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  if (JsonVal x = obj["absolute"])
    return VerticalAnchor::absolute(asInteger(x, ctx));
  if (JsonVal x = obj["above_bottom"])
    return VerticalAnchor::aboveBottom(asInteger(x, ctx));
  if (JsonVal x = obj["below_top"])
    return VerticalAnchor::belowTop(asInteger(x, ctx));
  throw std::runtime_error("Unknown VerticalAnchor in " + std::string(ctx));
}

int HeightProvider::sample(RandomSource &rng,
                           const WorldGenerationContext &ctx) const {
  const int min = minInclusive.resolveY(ctx.minGenY, ctx.genDepth);
  const int max = maxInclusive.resolveY(ctx.minGenY, ctx.genDepth);
  switch (kind) {
  case HeightProviderKind::Constant:
    return min;
  case HeightProviderKind::Uniform:
    if (min > max)
      return min;
    return worldgen_math::randomBetweenInclusive(rng, min, max);
  case HeightProviderKind::BiasedToBottom: {
    if (max - min - inner + 1 <= 0)
      return min;
    const int limit = rng.nextInt(max - min - inner + 1);
    return rng.nextInt(limit + inner) + min;
  }
  case HeightProviderKind::VeryBiasedToBottom: {
    if (max - min - inner + 1 <= 0)
      return min;
    // Matches Java 26.1 VeryBiasedToBottomHeight which uses Mth.nextInt
    // (short-circuiting on min >= max), unlike Mth.randomBetweenInclusive.
    auto mthNextInt = [&](int lo, int hi) {
      return lo >= hi ? lo : rng.nextInt(hi - lo + 1) + lo;
    };
    const int upperInclusive = mthNextInt(min + inner, max);
    const int biasedUpper = mthNextInt(min, upperInclusive - 1);
    return mthNextInt(min, biasedUpper - 1 + inner);
  }
  case HeightProviderKind::Trapezoid: {
    if (min > max)
      return min;
    const int range = max - min;
    if (plateau >= range)
      return worldgen_math::randomBetweenInclusive(rng, min, max);
    const int plateauStart = (range - plateau) / 2;
    const int plateauEnd = range - plateauStart;
    const int a = worldgen_math::randomBetweenInclusive(rng, 0, plateauEnd);
    const int b = worldgen_math::randomBetweenInclusive(rng, 0, plateauStart);
    return min + a + b;
  }
  case HeightProviderKind::WeightedList: {
    if (weighted.empty())
      return 0;
    int totalWeight = 0;
    for (const auto &e : weighted)
      totalWeight += e.weight;
    if (totalWeight <= 0)
      return weighted[0].provider[0].sample(rng, ctx);
    int r = rng.nextInt(totalWeight);
    for (const auto &e : weighted) {
      r -= e.weight;
      if (r < 0)
        return e.provider[0].sample(rng, ctx);
    }
    return weighted.back().provider[0].sample(rng, ctx);
  }
  }
  return min;
}

HeightProvider parseHeightProviderJson(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  if (!obj["type"]) {
    // Implicit ConstantHeight shorthand as VerticalAnchor object.
    HeightProvider p;
    p.kind = HeightProviderKind::Constant;
    p.minInclusive = parseVerticalAnchorJson(v, ctx);
    p.maxInclusive = p.minInclusive;
    return p;
  }
  const std::string type =
      normalizeProviderId(asStr(reqField(obj, "type", ctx), ctx));
  if (type == "minecraft:constant") {
    HeightProvider p;
    p.kind = HeightProviderKind::Constant;
    p.minInclusive =
        parseVerticalAnchorJson(reqField(obj, "value", ctx), ctx);
    p.maxInclusive = p.minInclusive;
    return p;
  }
  if (type == "minecraft:uniform") {
    return HeightProvider::uniform(
        parseVerticalAnchorJson(reqField(obj, "min_inclusive", ctx), ctx),
        parseVerticalAnchorJson(reqField(obj, "max_inclusive", ctx), ctx));
  }
  if (type == "minecraft:biased_to_bottom") {
    HeightProvider p;
    p.kind = HeightProviderKind::BiasedToBottom;
    p.minInclusive =
        parseVerticalAnchorJson(reqField(obj, "min_inclusive", ctx), ctx);
    p.maxInclusive =
        parseVerticalAnchorJson(reqField(obj, "max_inclusive", ctx), ctx);
    if (JsonVal x = obj["inner"])
      p.inner = asInteger(x, ctx);
    return p;
  }
  if (type == "minecraft:very_biased_to_bottom") {
    HeightProvider p;
    p.kind = HeightProviderKind::VeryBiasedToBottom;
    p.minInclusive =
        parseVerticalAnchorJson(reqField(obj, "min_inclusive", ctx), ctx);
    p.maxInclusive =
        parseVerticalAnchorJson(reqField(obj, "max_inclusive", ctx), ctx);
    if (JsonVal x = obj["inner"])
      p.inner = asInteger(x, ctx);
    return p;
  }
  if (type == "minecraft:trapezoid") {
    HeightProvider p;
    p.kind = HeightProviderKind::Trapezoid;
    p.minInclusive =
        parseVerticalAnchorJson(reqField(obj, "min_inclusive", ctx), ctx);
    p.maxInclusive =
        parseVerticalAnchorJson(reqField(obj, "max_inclusive", ctx), ctx);
    if (JsonVal x = obj["plateau"])
      p.plateau = asInteger(x, ctx);
    return p;
  }
  if (type == "minecraft:weighted_list") {
    HeightProvider p;
    p.kind = HeightProviderKind::WeightedList;
    const JsonVal dist = reqField(obj, "distribution", ctx);
    if (!dist.isArray())
      throw std::runtime_error("Expected distribution array in " +
                               std::string(ctx));
    for (JsonVal el : dist.items()) {
      const JsonVal eo = asObj(el, ctx);
      WeightedHeightEntry we;
      we.weight = asInteger(reqField(eo, "weight", ctx), ctx);
      we.provider.push_back(
          parseHeightProviderJson(reqField(eo, "data", ctx), ctx));
      p.weighted.push_back(std::move(we));
    }
    return p;
  }
  throw std::runtime_error("Unsupported HeightProvider '" + type + "' in " +
                           std::string(ctx));
}

} // namespace tuff::worldgen
