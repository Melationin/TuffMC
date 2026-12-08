#include "tuff/world/levelgen/generator_factory.hpp"

#include "tuff/core/hash.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/levelgen/feature.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/surface_rules.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace tuff::worldgen {

namespace detail {
std::optional<std::vector<std::string>>
findStructureSetTag(const WorldgenRegistries &registries,
                    std::string_view tagId);
} // namespace detail

namespace {

constexpr int kMaxFlatTotalHeight = 4064;
constexpr std::size_t kStepLakes = 1;
constexpr std::size_t kStepUndergroundStructures = 2;
constexpr std::size_t kStepSurfaceStructures = 3;

std::string normalizeTagOrResourceId(std::string_view raw) {
  if (!raw.empty() && raw.front() == '#')
    return "#" + normalizeDimensionId(raw.substr(1));
  return normalizeDimensionId(raw);
}

std::vector<std::string> resolveStructureOverrideSetIds(
    const std::vector<std::string> &overrides,
    const WorldgenRegistries *registries) {
  std::vector<std::string> resolved;
  auto appendUnique = [&](const std::string &id) {
    if (!id.empty() &&
        std::find(resolved.begin(), resolved.end(), id) == resolved.end()) {
      resolved.push_back(id);
    }
  };
  for (const std::string &entry : overrides) {
    if (entry.empty())
      continue;
    if (entry.front() == '#') {
      if (registries != nullptr) {
        if (auto expanded = detail::findStructureSetTag(*registries, entry)) {
          for (const std::string &setId : *expanded)
            appendUnique(normalizeDimensionId(setId));
        }
      }
      continue;
    }
    appendUnique(normalizeDimensionId(entry));
  }
  return resolved;
}

std::shared_ptr<const BiomeSource>
createBiomeSourceWithRegistries(const BiomeSourceSpec &spec,
                                const WorldgenRegistries *registries) {
  const std::string type = normalizeDimensionId(spec.type);
  if (type == "minecraft:checkerboard") {
    std::vector<std::string> resolvedBiomes;
    auto appendUnique = [&](const std::string &bid) {
      if (!bid.empty() && std::find(resolvedBiomes.begin(),
                                    resolvedBiomes.end(),
                                    bid) == resolvedBiomes.end()) {
        resolvedBiomes.push_back(bid);
      }
    };
    for (const std::string &entry : spec.checkerboardBiomes) {
      if (entry.empty())
        continue;
      if (entry.front() == '#') {
        if (registries != nullptr) {
          if (const auto *tagBiomes = registries->findBiomeTag(entry)) {
            for (const std::string &bid : *tagBiomes)
              appendUnique(normalizeDimensionId(bid));
          }
        }
        continue;
      }
      appendUnique(normalizeDimensionId(entry));
    }
    if (resolvedBiomes.empty())
      return nullptr;
    return std::make_shared<CheckerboardColumnBiomeSource>(
        std::move(resolvedBiomes), spec.checkerboardScale);
  }
  return createBiomeSource(spec);
}

std::uint64_t mix64(std::uint64_t x) noexcept {
  x = (x ^ (x >> 30u)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27u)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31u);
}

BlockState resolveFlatLayerBlockState(const FlatLayerInfo &layer) {
  if (!layer.state.isAir())
    return layer.state;
  const std::string normalized = normalizeDimensionId(layer.blockId);
  if (const Block *block = findBlockByName(normalized))
    return block->defaultState();
  return airState();
}

double numericTagToDouble(const nbt::Tag &v) noexcept {
  return v.isInteger() ? static_cast<double>(v.asNumber()) : v.asReal();
}

std::optional<ClimateParameter> parseClimateParameterTag(const nbt::Tag &tag) {
  auto makeValidatedSpan = [](float lo,
                              float hi) -> std::optional<ClimateParameter> {
    if (!std::isfinite(lo) || !std::isfinite(hi) || lo < -2.0f || lo > 2.0f ||
        hi < -2.0f || hi > 2.0f || lo > hi) {
      return std::nullopt;
    }
    return ClimateParameter::span(lo, hi);
  };
  if (tag.isNumeric()) {
    const float v = static_cast<float>(numericTagToDouble(tag));
    return makeValidatedSpan(v, v);
  }
  if (tag.isList() && tag.asList().size() == 2) {
    const auto &items = tag.asList();
    if (items[0].isNumeric() && items[1].isNumeric()) {
      return makeValidatedSpan(
          static_cast<float>(numericTagToDouble(items[0])),
          static_cast<float>(numericTagToDouble(items[1])));
    }
  }
  // 对齐 Java 26.1 `NbtOps.getStream` (lines 310-315) 与 `ExtraCodecs.intervalCodec`：
  // `CollectionTag` 涵盖 `ByteArrayTag` / `IntArrayTag` / `LongArrayTag`（例如 `[I;-1,1]`）。
  if (tag.isByteArray() && tag.asBytes().size() == 2) {
    const auto &items = tag.asBytes();
    return makeValidatedSpan(static_cast<float>(items[0]),
                             static_cast<float>(items[1]));
  }
  if (tag.isIntArray() && tag.asInts().size() == 2) {
    const auto &items = tag.asInts();
    return makeValidatedSpan(static_cast<float>(items[0]),
                             static_cast<float>(items[1]));
  }
  if (tag.isLongArray() && tag.asLongs().size() == 2) {
    const auto &items = tag.asLongs();
    return makeValidatedSpan(static_cast<float>(items[0]),
                             static_cast<float>(items[1]));
  }
  if (tag.isCompound()) {
    const nbt::Tag *minTag = tag.get("min");
    const nbt::Tag *maxTag = tag.get("max");
    if (minTag && maxTag && minTag->isNumeric() && maxTag->isNumeric()) {
      return makeValidatedSpan(
          static_cast<float>(numericTagToDouble(*minTag)),
          static_cast<float>(numericTagToDouble(*maxTag)));
    }
  }
  return std::nullopt;
}

const nbt::Tag &requireCompoundField(const nbt::Tag &obj, const char *key,
                                     std::string_view ctx) {
  if (!obj.isCompound())
    throw std::runtime_error("Expected compound in " + std::string(ctx));
  const nbt::Tag *v = obj.get(key);
  if (!v)
    throw std::runtime_error("Missing required field '" + std::string(key) +
                             "' in " + std::string(ctx));
  return *v;
}

std::string requireStringTag(const nbt::Tag &v, std::string_view ctx) {
  if (!v.isString())
    throw std::runtime_error("Expected string in " + std::string(ctx));
  return v.asString();
}

int requireIntTag(const nbt::Tag &v, std::string_view ctx) {
  if (!v.isInteger())
    throw std::runtime_error("Expected integer in " + std::string(ctx));
  return static_cast<int>(v.asNumber());
}

double requireNumberTag(const nbt::Tag &v, std::string_view ctx) {
  if (!v.isNumeric())
    throw std::runtime_error("Expected number in " + std::string(ctx));
  return numericTagToDouble(v);
}

bool requireBoolTag(const nbt::Tag &v, std::string_view ctx) {
  if (!v.isInteger())
    throw std::runtime_error("Expected boolean/byte in " + std::string(ctx));
  return v.asNumber() != 0;
}

BlockState parseBlockStateTag(const nbt::Tag &tag, std::string_view ctx,
                              std::string &outName) {
  if (!tag.isCompound())
    throw std::runtime_error("Expected BlockState compound in " +
                             std::string(ctx));
  outName = normalizeDimensionId(
      requireStringTag(requireCompoundField(tag, "Name", ctx), ctx));
  if (!findBlockByName(outName))
    throw std::runtime_error("Unknown block '" + outName + "' in " +
                             std::string(ctx));
  BlockState st(outName);
  if (const nbt::Tag *props = tag.get("Properties");
      props && props->isCompound()) {
    for (const auto &[k, val] : props->asCompound()) {
      if (k == "falling" && st.block().isLiquid() && !st.hasProperty(k))
        continue;
      st = st.with(k, requireStringTag(val, ctx));
    }
  }
  return st;
}

VerticalAnchor parseVerticalAnchorTag(const nbt::Tag &tag,
                                      std::string_view ctx) {
  if (!tag.isCompound())
    throw std::runtime_error("Expected VerticalAnchor compound in " +
                             std::string(ctx));
  if (const nbt::Tag *x = tag.get("absolute"))
    return VerticalAnchor::absolute(requireIntTag(*x, ctx));
  if (const nbt::Tag *x = tag.get("above_bottom"))
    return VerticalAnchor::aboveBottom(requireIntTag(*x, ctx));
  if (const nbt::Tag *x = tag.get("below_top"))
    return VerticalAnchor::belowTop(requireIntTag(*x, ctx));
  throw std::runtime_error("Unknown VerticalAnchor in " + std::string(ctx));
}

SurfaceConditionSourcePtr parseSurfaceConditionTag(const nbt::Tag &tag,
                                                   std::string_view ctx) {
  if (!tag.isCompound())
    throw std::runtime_error("Expected SurfaceCondition compound in " +
                             std::string(ctx));
  const std::string type = normalizeDimensionId(
      requireStringTag(requireCompoundField(tag, "type", ctx), ctx));
  if (type == "minecraft:biome") {
    const nbt::Tag &arr = requireCompoundField(tag, "biome_is", ctx);
    if (!arr.isList())
      throw std::runtime_error("Expected biome_is list in " + std::string(ctx));
    std::vector<std::string> biomes;
    biomes.reserve(arr.asList().size());
    for (const nbt::Tag &el : arr.asList())
      biomes.push_back(normalizeDimensionId(requireStringTag(el, ctx)));
    return surface_rules::biome(std::move(biomes));
  }
  if (type == "minecraft:noise_threshold") {
    return surface_rules::noiseThreshold(
        normalizeDimensionId(
            requireStringTag(requireCompoundField(tag, "noise", ctx), ctx)),
        requireNumberTag(requireCompoundField(tag, "min_threshold", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "max_threshold", ctx), ctx));
  }
  if (type == "minecraft:vertical_gradient") {
    return surface_rules::verticalGradient(
        normalizeDimensionId(requireStringTag(
            requireCompoundField(tag, "random_name", ctx), ctx)),
        parseVerticalAnchorTag(
            requireCompoundField(tag, "true_at_and_below", ctx), ctx),
        parseVerticalAnchorTag(
            requireCompoundField(tag, "false_at_and_above", ctx), ctx));
  }
  if (type == "minecraft:y_above") {
    return surface_rules::yAbove(
        parseVerticalAnchorTag(requireCompoundField(tag, "anchor", ctx), ctx),
        requireIntTag(
            requireCompoundField(tag, "surface_depth_multiplier", ctx), ctx),
        requireBoolTag(requireCompoundField(tag, "add_stone_depth", ctx), ctx));
  }
  if (type == "minecraft:water") {
    return surface_rules::water(
        requireIntTag(requireCompoundField(tag, "offset", ctx), ctx),
        requireIntTag(
            requireCompoundField(tag, "surface_depth_multiplier", ctx), ctx),
        requireBoolTag(requireCompoundField(tag, "add_stone_depth", ctx), ctx));
  }
  if (type == "minecraft:temperature")
    return surface_rules::temperature();
  if (type == "minecraft:steep")
    return surface_rules::steep();
  if (type == "minecraft:hole")
    return surface_rules::hole();
  if (type == "minecraft:above_preliminary_surface")
    return surface_rules::abovePreliminarySurface();
  if (type == "minecraft:stone_depth") {
    const std::string surfaceType =
        requireStringTag(requireCompoundField(tag, "surface_type", ctx), ctx);
    return surface_rules::stoneDepth(
        requireIntTag(requireCompoundField(tag, "offset", ctx), ctx),
        requireBoolTag(requireCompoundField(tag, "add_surface_depth", ctx),
                       ctx),
        requireIntTag(requireCompoundField(tag, "secondary_depth_range", ctx),
                      ctx),
        surfaceType == "ceiling");
  }
  if (type == "minecraft:not") {
    return surface_rules::invert(parseSurfaceConditionTag(
        requireCompoundField(tag, "invert", ctx), ctx));
  }
  throw std::runtime_error("Unsupported surface condition type '" + type +
                           "' in " + std::string(ctx));
}

SurfaceRuleSourcePtr parseSurfaceRuleTag(const nbt::Tag &tag,
                                         std::string_view ctx) {
  if (!tag.isCompound())
    throw std::runtime_error("Expected SurfaceRule compound in " +
                             std::string(ctx));
  const std::string type = normalizeDimensionId(
      requireStringTag(requireCompoundField(tag, "type", ctx), ctx));
  if (type == "minecraft:bandlands")
    return surface_rules::bandlands();
  if (type == "minecraft:block") {
    std::string unusedName;
    return surface_rules::block(parseBlockStateTag(
        requireCompoundField(tag, "result_state", ctx), ctx, unusedName));
  }
  if (type == "minecraft:sequence") {
    const nbt::Tag &seq = requireCompoundField(tag, "sequence", ctx);
    if (!seq.isList())
      throw std::runtime_error("Expected sequence list in " + std::string(ctx));
    std::vector<SurfaceRuleSourcePtr> rules;
    rules.reserve(seq.asList().size());
    for (const nbt::Tag &el : seq.asList())
      rules.push_back(parseSurfaceRuleTag(el, ctx));
    return surface_rules::sequence(std::move(rules));
  }
  if (type == "minecraft:condition") {
    return surface_rules::condition(
        parseSurfaceConditionTag(requireCompoundField(tag, "if_true", ctx),
                                 ctx),
        parseSurfaceRuleTag(requireCompoundField(tag, "then_run", ctx), ctx));
  }
  throw std::runtime_error("Unsupported surface rule type '" + type + "' in " +
                           std::string(ctx));
}

DensityNodePtr parseDensityFunctionTag(const nbt::Tag &tag,
                                       const WorldgenRegistries &registries,
                                       const std::string &ctx);

CubicSplinePtr parseSplineTag(const nbt::Tag &tag,
                              const WorldgenRegistries &registries,
                              const std::string &ctx) {
  if (tag.isNumeric())
    return CubicSpline::constant(static_cast<float>(numericTagToDouble(tag)));
  if (!tag.isCompound())
    throw std::runtime_error("Expected spline compound or number in " + ctx);
  DensityNodePtr coord = parseDensityFunctionTag(
      requireCompoundField(tag, "coordinate", ctx), registries,
      ctx + ".coordinate");
  const nbt::Tag &ptsTag = requireCompoundField(tag, "points", ctx);
  if (!ptsTag.isList())
    throw std::runtime_error("Expected points list in spline " + ctx);
  std::vector<float> locations;
  std::vector<CubicSplinePtr> values;
  std::vector<float> derivatives;
  locations.reserve(ptsTag.asList().size());
  values.reserve(ptsTag.asList().size());
  derivatives.reserve(ptsTag.asList().size());
  for (const nbt::Tag &pt : ptsTag.asList()) {
    if (!pt.isCompound())
      throw std::runtime_error("Expected spline point compound in " + ctx);
    locations.push_back(static_cast<float>(
        requireNumberTag(requireCompoundField(pt, "location", ctx), ctx)));
    values.push_back(parseSplineTag(requireCompoundField(pt, "value", ctx),
                                    registries, ctx + ".point.value"));
    derivatives.push_back(static_cast<float>(
        requireNumberTag(requireCompoundField(pt, "derivative", ctx), ctx)));
  }
  return CubicSpline::multipoint(std::move(coord), std::move(locations),
                                 std::move(values), std::move(derivatives));
}

DensityNodePtr parseDensityFunctionTag(const nbt::Tag &tag,
                                       const WorldgenRegistries &registries,
                                       const std::string &ctx) {
  if (tag.isNumeric())
    return density_functions::constant(numericTagToDouble(tag));
  if (tag.isString()) {
    const std::string refId = normalizeDimensionId(tag.asStringView());
    const DensityNodePtr *found = registries.findDensityFunction(refId);
    if (!found || !*found) {
      throw std::runtime_error("Unknown density_function reference '" + refId +
                               "' in " + ctx);
    }
    return *found;
  }
  if (!tag.isCompound())
    throw std::runtime_error("Expected DensityFunction tag in " + ctx);

  const std::string type = normalizeDimensionId(
      requireStringTag(requireCompoundField(tag, "type", ctx), ctx));
  auto sub = [&](const char *key) {
    return parseDensityFunctionTag(requireCompoundField(tag, key, ctx),
                                   registries, ctx + "." + key);
  };
  if (type == "minecraft:constant") {
    return density_functions::constant(
        requireNumberTag(requireCompoundField(tag, "argument", ctx), ctx));
  }
  if (type == "minecraft:abs")
    return density_functions::mapped(MappedOp::Abs, sub("argument"));
  if (type == "minecraft:square")
    return density_functions::mapped(MappedOp::Square, sub("argument"));
  if (type == "minecraft:cube")
    return density_functions::mapped(MappedOp::Cube, sub("argument"));
  if (type == "minecraft:half_negative")
    return density_functions::mapped(MappedOp::HalfNegative, sub("argument"));
  if (type == "minecraft:quarter_negative")
    return density_functions::mapped(MappedOp::QuarterNegative,
                                     sub("argument"));
  if (type == "minecraft:invert")
    return density_functions::mapped(MappedOp::Invert, sub("argument"));
  if (type == "minecraft:squeeze")
    return density_functions::mapped(MappedOp::Squeeze, sub("argument"));
  if (type == "minecraft:clamp") {
    return density_functions::clamp(
        sub("input"),
        requireNumberTag(requireCompoundField(tag, "min", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "max", ctx), ctx));
  }
  if (type == "minecraft:add") {
    return density_functions::twoArg(TwoArgOp::Add, sub("argument1"),
                                     sub("argument2"));
  }
  if (type == "minecraft:mul") {
    return density_functions::twoArg(TwoArgOp::Mul, sub("argument1"),
                                     sub("argument2"));
  }
  if (type == "minecraft:min") {
    return density_functions::twoArg(TwoArgOp::Min, sub("argument1"),
                                     sub("argument2"));
  }
  if (type == "minecraft:max") {
    return density_functions::twoArg(TwoArgOp::Max, sub("argument1"),
                                     sub("argument2"));
  }
  if (type == "minecraft:y_clamped_gradient") {
    return density_functions::yClampedGradient(
        requireIntTag(requireCompoundField(tag, "from_y", ctx), ctx),
        requireIntTag(requireCompoundField(tag, "to_y", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "from_value", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "to_value", ctx), ctx));
  }
  if (type == "minecraft:range_choice") {
    return density_functions::rangeChoice(
        sub("input"),
        requireNumberTag(requireCompoundField(tag, "min_inclusive", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "max_exclusive", ctx), ctx),
        sub("when_in_range"), sub("when_out_of_range"));
  }
  if (type == "minecraft:noise") {
    return density_functions::noise(
        normalizeDimensionId(
            requireStringTag(requireCompoundField(tag, "noise", ctx), ctx)),
        requireNumberTag(requireCompoundField(tag, "xz_scale", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "y_scale", ctx), ctx));
  }
  if (type == "minecraft:shifted_noise") {
    return density_functions::shiftedNoise(
        sub("shift_x"), sub("shift_y"), sub("shift_z"),
        requireNumberTag(requireCompoundField(tag, "xz_scale", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "y_scale", ctx), ctx),
        normalizeDimensionId(
            requireStringTag(requireCompoundField(tag, "noise", ctx), ctx)));
  }
  if (type == "minecraft:shift_a") {
    return density_functions::shiftA(normalizeDimensionId(
        requireStringTag(requireCompoundField(tag, "argument", ctx), ctx)));
  }
  if (type == "minecraft:shift_b") {
    return density_functions::shiftB(normalizeDimensionId(
        requireStringTag(requireCompoundField(tag, "argument", ctx), ctx)));
  }
  if (type == "minecraft:shift") {
    return density_functions::shift(normalizeDimensionId(
        requireStringTag(requireCompoundField(tag, "argument", ctx), ctx)));
  }
  if (type == "minecraft:weird_scaled_sampler") {
    const std::string mapperName = requireStringTag(
        requireCompoundField(tag, "rarity_value_mapper", ctx), ctx);
    RarityMapperKind kind = RarityMapperKind::Type1;
    if (mapperName == "type_1")
      kind = RarityMapperKind::Type1;
    else if (mapperName == "type_2")
      kind = RarityMapperKind::Type2;
    else
      throw std::runtime_error("Unknown rarity_value_mapper '" + mapperName +
                               "' in " + ctx);
    return density_functions::weirdScaledSampler(
        sub("input"),
        normalizeDimensionId(
            requireStringTag(requireCompoundField(tag, "noise", ctx), ctx)),
        kind);
  }
  if (type == "minecraft:old_blended_noise") {
    return density_functions::oldBlendedNoise(
        requireNumberTag(requireCompoundField(tag, "xz_scale", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "y_scale", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "xz_factor", ctx), ctx),
        requireNumberTag(requireCompoundField(tag, "y_factor", ctx), ctx),
        requireNumberTag(
            requireCompoundField(tag, "smear_scale_multiplier", ctx), ctx));
  }
  if (type == "minecraft:spline") {
    return density_functions::spline(parseSplineTag(
        requireCompoundField(tag, "spline", ctx), registries, ctx + ".spline"));
  }
  if (type == "minecraft:end_islands")
    return density_functions::endIslands(0);
  if (type == "minecraft:find_top_surface") {
    return density_functions::findTopSurface(
        sub("density"), sub("upper_bound"),
        requireIntTag(requireCompoundField(tag, "lower_bound", ctx), ctx),
        requireIntTag(requireCompoundField(tag, "cell_height", ctx), ctx));
  }
  if (type == "minecraft:blend_alpha")
    return density_functions::blendAlpha();
  if (type == "minecraft:blend_offset")
    return density_functions::blendOffset();
  if (type == "minecraft:blend_density")
    return density_functions::blendDensity(sub("argument"));
  if (type == "minecraft:beardifier")
    return density_functions::beardifier();
  if (type == "minecraft:interpolated")
    return density_functions::marker(MarkerKind::Interpolated, sub("argument"));
  if (type == "minecraft:flat_cache")
    return density_functions::marker(MarkerKind::FlatCache, sub("argument"));
  if (type == "minecraft:cache_2d")
    return density_functions::marker(MarkerKind::Cache2D, sub("argument"));
  if (type == "minecraft:cache_once")
    return density_functions::marker(MarkerKind::CacheOnce, sub("argument"));
  if (type == "minecraft:cache_all_in_cell")
    return density_functions::marker(MarkerKind::CacheAllInCell,
                                     sub("argument"));
  throw std::runtime_error("Unsupported DensityFunction type '" + type +
                           "' in " + ctx);
}

std::optional<ClimateParameterPoint>
parseClimateParameterPointTag(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const nbt::Tag *t = tag.get("temperature");
  const nbt::Tag *h = tag.get("humidity");
  const nbt::Tag *c = tag.get("continentalness");
  const nbt::Tag *e = tag.get("erosion");
  const nbt::Tag *d = tag.get("depth");
  const nbt::Tag *w = tag.get("weirdness");
  const nbt::Tag *o = tag.get("offset");
  if (!t || !h || !c || !e || !d || !w || !o || !o->isNumeric())
    return std::nullopt;
  auto tp = parseClimateParameterTag(*t);
  auto hp = parseClimateParameterTag(*h);
  auto cp = parseClimateParameterTag(*c);
  auto ep = parseClimateParameterTag(*e);
  auto dp = parseClimateParameterTag(*d);
  auto wp = parseClimateParameterTag(*w);
  if (!tp || !hp || !cp || !ep || !dp || !wp)
    return std::nullopt;
  const float offset = static_cast<float>(numericTagToDouble(*o));
  if (!std::isfinite(offset) || offset < 0.0f || offset > 1.0f)
    return std::nullopt;
  return ClimateParameterPoint::make(*tp, *hp, *cp, *ep, *dp, *wp, offset);
}

std::string normalizePathKey(const std::filesystem::path &worldDir) {
  std::error_code ec;
  const auto canon = std::filesystem::weakly_canonical(worldDir, ec);
  if (!ec && !canon.empty())
    return canon.generic_string();
  return worldDir.lexically_normal().generic_string();
}

std::mutex &worldGenSettingsMutex() {
  static std::mutex mtx;
  return mtx;
}

std::map<std::string, WorldGenSettingsSpec, std::less<>> &
worldGenSettingsRegistry() {
  static std::map<std::string, WorldGenSettingsSpec, std::less<>> registry;
  return registry;
}

std::shared_ptr<const BiomeSource>
defaultBiomeSourceForId(std::string_view idOrSettings) {
  const std::string id = normalizeDimensionId(idOrSettings);
  if (id == "minecraft:the_nether" || id == "minecraft:nether") {
    return std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createNether());
  }
  if (id == "minecraft:the_end" || id == "minecraft:end")
    return std::make_shared<TheEndBiomeSource>();
  return std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createOverworld());
}

std::string defaultNoiseSettingsId(std::string_view dimensionId) {
  const std::string id = normalizeDimensionId(dimensionId);
  if (id == "minecraft:overworld_caves")
    return "minecraft:caves";
  if (id == "minecraft:the_nether")
    return "minecraft:nether";
  if (id == "minecraft:the_end")
    return "minecraft:end";
  return id;
}

std::shared_ptr<ChunkGenerator>
makeNoiseGenerator(const WorldgenRegistries &registries,
                   std::string_view settingsId,
                   std::shared_ptr<const BiomeSource> biomeSource,
                   const DimensionTypeSpec &type,
                   std::string_view dimensionId) {
  const NoiseGeneratorSettings *settings =
      registries.findNoiseSettings(settingsId);
  if (!settings) {
    throw std::runtime_error("missing 26.1 noise settings '" +
                             std::string(settingsId) + "' for dimension " +
                             std::string(dimensionId));
  }
  auto gen = std::make_shared<NoiseBasedChunkGenerator>(
      registries, *settings, std::move(biomeSource), type.minY, type.height);
  gen->setSpawnContext(
      SpawnContext{true, type.hasCeiling, gen->seaLevel(), type.hasSkyLight});
  return gen;
}

} // namespace

std::vector<BlockState> FlatLevelGeneratorSettings::expandedLayers() const {
  std::vector<BlockState> out;
  for (const FlatLayerInfo &layer : layersInfo) {
    if (layer.height <= 0)
      continue;
    const BlockState state = resolveFlatLayerBlockState(layer);
    const int remaining = kMaxFlatTotalHeight - static_cast<int>(out.size());
    if (remaining <= 0)
      break;
    const int count = std::min(layer.height, remaining);
    out.insert(out.end(), static_cast<std::size_t>(count), state);
  }
  return out;
}

std::size_t
FlatLevelSource::StartCacheKeyHash::operator()(const StartCacheKey &k) const noexcept {
  std::uint64_t h = mix64(static_cast<std::uint64_t>(k.seed));
  h ^= mix64(static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.x)) |
             (static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.z))
              << 32u));
  return static_cast<std::size_t>(h);
}

FlatLevelSource::FlatLevelSource(FlatLevelGeneratorSettings settings,
                                 int levelMinY, int levelHeight,
                                 const WorldgenRegistries *registries)
    : settings_(std::move(settings)), levelMinY_(levelMinY),
      levelHeight_(levelHeight), registries_(registries) {
  settings_.biomeId = normalizeDimensionId(
      settings_.biomeId.empty() ? "minecraft:plains" : settings_.biomeId);
  biomeSource_ = std::make_shared<FixedBiomeSource>(settings_.biomeId);

  const std::vector<BlockState> expanded = settings_.expandedLayers();
  fillNoiseLayers_.reserve(expanded.size());
  for (std::size_t i = 0; i < expanded.size(); ++i) {
    const BlockState &state = expanded[i];
    if (heightmapMatches(HeightmapType::MotionBlocking, state)) {
      fillNoiseLayers_.push_back(state);
    } else {
      fillNoiseLayers_.push_back(std::nullopt);
      if (!state.isAir())
        fillLayerPlacements_.emplace_back(static_cast<int>(i), state);
    }
  }

  const bool structuresAllowed =
      !settings_.structureOverrides.has_value() ||
      !resolveStructureOverrideSetIds(*settings_.structureOverrides,
                                      registries_)
           .empty();
  if (registries_ != nullptr &&
      (settings_.lakes || settings_.features || structuresAllowed)) {
    NoiseGeneratorSettings helperSettings;
    if (const NoiseGeneratorSettings *overworld =
            registries_->findNoiseSettings("minecraft:overworld")) {
      helperSettings = *overworld;
    } else {
      helperSettings.defaultBlockState = defaultState("minecraft:stone");
      helperSettings.defaultFluidState = defaultState("minecraft:water");
    }
    helperSettings.minY = levelMinY_;
    helperSettings.height = levelHeight_;
    helperSettings.seaLevel = -63;
    helperGen_ = std::make_shared<NoiseBasedChunkGenerator>(
        *registries_, std::move(helperSettings), biomeSource_, levelMinY_,
        levelHeight_);
    helperGen_->setBaseHeightOverride(
        [this](int x, int z, HeightmapType type) {
          return getBaseHeight(x, z, type);
        });
    // 对齐 Java 26.1 `FlatLevelSource.getBaseColumn` (lines 108-118)：
    // 用展开后的平坦层栈（`fillNoiseLayers_` 缺失层及上方以 `minecraft:air` 补齐）
    // 覆盖列采样，供废弃传送门与下界化石等结构查询平坦地形列。
    helperGen_->setBaseColumnOverride(
        [this](int /*x*/, int /*z*/) -> std::vector<BlockState> {
          const int colHeight = std::max(0, levelHeight_);
          std::vector<BlockState> col(static_cast<std::size_t>(colHeight),
                                      Blocks::AIR.defaultState());
          const int limit = std::min(colHeight,
                                     static_cast<int>(fillNoiseLayers_.size()));
          for (int i = 0; i < limit; ++i) {
            if (fillNoiseLayers_[static_cast<std::size_t>(i)].has_value()) {
              col[static_cast<std::size_t>(i)] =
                  *fillNoiseLayers_[static_cast<std::size_t>(i)];
            }
          }
          return col;
        });
  }
}

FlatLevelSource::~FlatLevelSource() {
  if (helperGen_) {
    helperGen_->setBaseHeightOverride({});
    helperGen_->setBaseColumnOverride({});
  }
}

int FlatLevelSource::getSpawnHeight(int levelMinY,
                                    int levelHeight) const noexcept {
  return levelMinY +
         std::min(levelHeight, static_cast<int>(fillNoiseLayers_.size()));
}

int FlatLevelSource::getBaseHeight(int x, int z,
                                   HeightmapType type) const noexcept {
  (void)x;
  (void)z;
  const int maxYInclusive = levelMinY_ + levelHeight_ - 1;
  const int startIdx = std::min(static_cast<int>(fillNoiseLayers_.size()) - 1,
                                maxYInclusive);
  for (int layerIdx = startIdx; layerIdx >= 0; --layerIdx) {
    const std::optional<BlockState> &state =
        fillNoiseLayers_[static_cast<std::size_t>(layerIdx)];
    if (state.has_value() && heightmapMatches(type, *state)) {
      return levelMinY_ + layerIdx + 1;
    }
  }
  return levelMinY_;
}

ChunkGeneratorStructureState &
FlatLevelSource::structureStateForSeed(std::int64_t worldSeed) const {
  {
    std::lock_guard<std::mutex> lock(structureStateMutex_);
    if (auto it = structureStates_.find(worldSeed);
        it != structureStates_.end()) {
      return *it->second;
    }
  }
  if (!helperGen_ || !registries_) {
    throw std::runtime_error(
        "FlatLevelSource::structureStateForSeed requires WorldgenRegistries");
  }
  // 对齐 Java 26.1 `FlatLevelSource.createState` ->
  // `ChunkGeneratorStructureState.createForFlat(..., levelSeed, 0L, ...)`：
  // 要塞同心圆环使用固定种子 0，非同心圆结构仍使用 worldSeed。
  RandomState &rs = helperGen_->randomStateForSeed(worldSeed);
  std::lock_guard<std::mutex> lock(structureStateMutex_);
  if (auto it = structureStates_.find(worldSeed);
      it != structureStates_.end()) {
    return *it->second;
  }
  auto st = std::make_unique<ChunkGeneratorStructureState>(
      worldSeed, /*concentricRingsSeed=*/0LL, *registries_, *biomeSource_,
      rs.sampler(), /*includeConcentricRings=*/true);
  ChunkGeneratorStructureState &ref = *st;
  structureStates_.emplace(worldSeed, std::move(st));
  return ref;
}

std::shared_ptr<const FlatLevelSource::StructureStartsMap>
FlatLevelSource::structureStartsAt(ChunkTicketPos chunkPos,
                                   std::int64_t worldSeed) const {
  static const auto kEmptyStarts = std::make_shared<const StructureStartsMap>();
  if (!helperGen_ || !registries_)
    return kEmptyStarts;
  const std::optional<std::vector<std::string>> resolvedOverrides =
      settings_.structureOverrides.has_value()
          ? std::optional<std::vector<std::string>>(
                resolveStructureOverrideSetIds(*settings_.structureOverrides,
                                               registries_))
          : std::nullopt;
  if (resolvedOverrides.has_value() && resolvedOverrides->empty()) {
    return kEmptyStarts;
  }

  const StartCacheKey key{worldSeed, chunkPos.x, chunkPos.z};
  const std::size_t shardIdx =
      StartCacheKeyHash{}(key) % kStartCacheShards;
  StartCacheShard &shard = startShards_[shardIdx];
  {
    std::lock_guard<std::mutex> lock(shard.mutex);
    if (auto it = shard.map.find(key); it != shard.map.end())
      return it->second;
  }

  ChunkGeneratorStructureState &structState = structureStateForSeed(worldSeed);
  RandomState &rs = helperGen_->randomStateForSeed(worldSeed);

  StructureStartsMap computed;
  const auto &possibleSets = structState.possibleStructureSets();
  for (const StructureSetDefinition *set : possibleSets) {
    if (!set)
      continue;
    if (resolvedOverrides.has_value()) {
      const std::string normSetId = normalizeDimensionId(set->id);
      if (std::find(resolvedOverrides->begin(), resolvedOverrides->end(),
                    normSetId) == resolvedOverrides->end()) {
        continue;
      }
    }
    if (!structState.isStructureChunk(*set, chunkPos.x, chunkPos.z))
      continue;

    auto tryGenerate = [&](const std::string &structId) -> bool {
      const StructureDefinition *def = registries_->findStructure(structId);
      if (!def)
        return false;
      auto startOpt = generateStructureStart(
          *def, *helperGen_, rs, structState, worldSeed, chunkPos, levelMinY_,
          levelHeight_);
      if (startOpt && startOpt->isValid()) {
        computed[structId] = std::move(*startOpt);
        return true;
      }
      return false;
    };

    if (set->structures.size() == 1) {
      (void)tryGenerate(set->structures.front().structureId);
    } else if (!set->structures.empty()) {
      std::vector<StructureSelectionEntry> options = set->structures;
      LegacyRandomSource rng(0);
      worldgen_random::setLargeFeatureSeed(rng, worldSeed, chunkPos.x,
                                           chunkPos.z);
      int totalWeight = 0;
      for (const auto &opt : options)
        totalWeight += opt.weight;
      while (!options.empty() && totalWeight > 0) {
        int roll = rng.nextInt(totalWeight);
        std::size_t idx = 0;
        for (; idx < options.size(); ++idx) {
          roll -= options[idx].weight;
          if (roll < 0)
            break;
        }
        if (idx >= options.size())
          break;
        const StructureSelectionEntry selected = options[idx];
        if (tryGenerate(selected.structureId))
          break;
        options.erase(options.begin() + static_cast<std::ptrdiff_t>(idx));
        totalWeight -= selected.weight;
      }
    }
  }

  auto result = computed.empty()
                    ? kEmptyStarts
                    : std::make_shared<const StructureStartsMap>(
                          std::move(computed));
  {
    std::lock_guard<std::mutex> lock(shard.mutex);
    auto [it, inserted] = shard.map.emplace(key, result);
    if (!inserted)
      return it->second;
  }
  return result;
}

void FlatLevelSource::createStructures(ProtoChunk &chunk,
                                       std::int64_t worldSeed) {
  ChunkStructureData &chunkData = chunkStructureData(chunk);
  if (generateStructuresEnabled() && helperGen_) {
    const auto starts = structureStartsAt(chunk.pos(), worldSeed);
    for (const auto &[structId, start] : *starts) {
      if (start.isValid() && !chunkData.starts.contains(structId))
        chunkData.starts[structId] = start;
    }
  }
  chunkData.startsPopulated = true;
}

void FlatLevelSource::createReferences(WorldGenRegion &region,
                                       ProtoChunk &chunk) {
  ChunkStructureData &targetData = chunkStructureData(chunk);
  const ChunkTicketPos center = chunk.pos();
  const int bx0 = center.x << 4;
  const int bz0 = center.z << 4;
  const std::int64_t worldSeed = region.seed();

  auto collectFromStarts = [&](const StructureStartsMap &starts,
                               ChunkTicketPos srcPos) {
    for (const auto &[structId, start] : starts) {
      if (!start.isValid())
        continue;
      const BoundingBox bb = start.calculateBoundingBox();
      if (bb.intersectsXZ(bx0, bz0, bx0 + 15, bz0 + 15)) {
        auto &refs = targetData.references[structId];
        if (std::find(refs.begin(), refs.end(), srcPos) == refs.end())
          refs.push_back(srcPos);
      }
    }
  };

  for (int sx = center.x - 8; sx <= center.x + 8; ++sx) {
    for (int sz = center.z - 8; sz <= center.z + 8; ++sz) {
      const ChunkTicketPos srcPos{sx, sz};
      if (const BaseChunk *nb = region.getChunkIfAllowed(
              sx, sz, ChunkStatusId::StructureStarts)) {
        if (const ChunkStructureData *srcData = findChunkStructureData(*nb);
            srcData && !srcData->starts.empty()) {
          collectFromStarts(srcData->starts, srcPos);
        }
        continue;
      }
      if (!generateStructuresEnabled() || !helperGen_)
        continue;
      const auto srcStarts = structureStartsAt(srcPos, worldSeed);
      if (!srcStarts->empty())
        collectFromStarts(*srcStarts, srcPos);
    }
  }
  targetData.referencesPopulated = true;
}

void FlatLevelSource::createBiomes(WorldGenRegion &region, ProtoChunk &chunk,
                                   std::int64_t worldSeed) {
  (void)region;
  (void)worldSeed;
  const int sectionCount = chunk.sectionCount();
  if (!chunk.isUpgrading()) {
    for (int secIdx = 0; secIdx < sectionCount; ++secIdx)
      chunk.biomes(secIdx, chunk.defaultBiome()).fill(settings_.biomeId);
    return;
  }
  const int minSectionY = chunk.minSectionY();
  const int genMinSec = std::max(minSectionY, chunk.generationMinY() >> 4);
  const int genMaxSecExcl =
      std::min(minSectionY + sectionCount, (chunk.generationMaxY() + 15) >> 4);
  const int startSecIdx = std::max(0, genMinSec - minSectionY);
  const int endSecIdx =
      std::clamp(genMaxSecExcl - minSectionY, startSecIdx, sectionCount);
  const bool retained =
      BelowZeroRetrogen::isRetainedRetrogenBiome(settings_.biomeId);
  const BiomeId flatBiomeId = internBiomeId(settings_.biomeId);
  const int quartMinX = chunk.pos().x << 2;
  const int quartMinZ = chunk.pos().z << 2;
  for (int secIdx = startSecIdx; secIdx < endSecIdx; ++secIdx) {
    auto biomes = chunk.biomes(secIdx, chunk.defaultBiome());
    for (int qx = 0; qx < 4; ++qx) {
      for (int qz = 0; qz < 4; ++qz) {
        const BiomeId resolved =
            retained ? flatBiomeId
                     : internBiomeId(
                           chunk.getNoiseBiome(quartMinX + qx, 0,
                                               quartMinZ + qz));
        for (int qy = 0; qy < 4; ++qy)
          biomes.set(qx, qy, qz, resolved);
      }
    }
  }
}

void FlatLevelSource::fillFromNoise(WorldGenRegion &region, ProtoChunk &chunk,
                                    std::int64_t worldSeed) {
  (void)region;
  (void)worldSeed;
  static constexpr std::array<HeightmapType, 2> kFlatHeightmaps = {
      HeightmapType::OceanFloorWG, HeightmapType::WorldSurfaceWG};
  chunk.primeHeightmaps(kFlatHeightmaps);
  const int limit =
      std::min(chunk.height(), static_cast<int>(fillNoiseLayers_.size()));
  const int baseX = chunk.pos().x << 4;
  const int baseZ = chunk.pos().z << 4;
  const int genMinY = chunk.generationMinY();
  const int genMaxY = chunk.generationMaxY();
  for (int layerIdx = 0; layerIdx < limit; ++layerIdx) {
    const std::optional<BlockState> &state =
        fillNoiseLayers_[static_cast<std::size_t>(layerIdx)];
    if (!state.has_value())
      continue;
    const int y = chunk.minY() + layerIdx;
    if (y < genMinY || y >= genMaxY)
      continue;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz)
        chunk.setBlockState(baseX + lx, y, baseZ + lz, *state);
    }
  }
  chunk.flushDirtyHeightmaps();
}

void FlatLevelSource::buildSurface(WorldGenRegion &region, ProtoChunk &chunk,
                                   std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

void FlatLevelSource::applyCarvers(WorldGenRegion &region, ProtoChunk &chunk,
                                   std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

void FlatLevelSource::applyBiomeDecoration(WorldGenRegion &region,
                                           ProtoChunk &chunk,
                                           std::int64_t worldSeed) {
  const ChunkTicketPos center = chunk.pos();
  const int bx0 = center.x << 4;
  const int bz0 = center.z << 4;
  const int boundMinY = std::max(levelMinY_, chunk.minY());
  const int boundTop = std::min(levelMinY_ + levelHeight_, chunk.maxY());
  if (boundTop > boundMinY) {
    if (helperGen_ && registries_) {
      // 对齐 Java 26.1 `ChunkGenerator.applyBiomeDecoration` (lines 330-331)：
      // 必须使用 `WorldgenRandom` 包装 `XoroshiroRandomSource`，不可直接用裸 `XoroshiroRandomSource`。
      WorldgenRandom rng = WorldgenRandom::xoroshiro(0);
      const std::int64_t decorationSeed =
          worldgen_random::setDecorationSeed(rng, worldSeed, bx0, bz0);
      const BoundingBox writableArea(bx0, boundMinY, bz0, bx0 + 15,
                                     boundTop - 1, bz0 + 15);
      const ChunkStructureData *refData = findChunkStructureData(chunk);
      const auto *templates = registries_->templateCache();
      const BiomeGenerationSettings *bgi =
          settings_.features
              ? registries_->findBiomeGeneration(settings_.biomeId)
              : nullptr;

      for (std::size_t step = 0; step < kDecorationStepCount; ++step) {
        if (generateStructuresEnabled() && refData && templates) {
          int structFeatureIndex = 0;
          for (const auto &[structId, def] : registries_->structures()) {
            if (static_cast<std::size_t>(def.step) != step)
              continue;
            worldgen_random::setFeatureSeed(rng, decorationSeed,
                                            structFeatureIndex,
                                            static_cast<int>(step));
            if (auto refIt = refData->references.find(structId);
                refIt != refData->references.end()) {
              for (const ChunkTicketPos &startPos : refIt->second) {
                std::shared_ptr<const StructureStartsMap> fallbackStarts;
                const StructureStart *startPtr = nullptr;
                if (const BaseChunk *nb = region.getChunkIfAllowed(
                        startPos.x, startPos.z,
                        ChunkStatusId::StructureStarts)) {
                  if (const ChunkStructureData *srcData =
                          findChunkStructureData(*nb)) {
                    if (auto it = srcData->starts.find(structId);
                        it != srcData->starts.end() && it->second.isValid()) {
                      startPtr = &it->second;
                    }
                  }
                } else {
                  fallbackStarts = structureStartsAt(startPos, worldSeed);
                  if (auto it = fallbackStarts->find(structId);
                      it != fallbackStarts->end() && it->second.isValid()) {
                    startPtr = &it->second;
                  }
                }
                if (!startPtr)
                  continue;
                for (const StructurePiece &piece : startPtr->pieces) {
                  if (piece.kind != StructurePiece::Kind::ProceduralPiece &&
                      !piece.templateId.empty() &&
                      templates->getOrLoad(piece.templateId) == nullptr) {
                    if (const PlacedFeature *pf =
                            registries_->findPlacedFeature(piece.templateId);
                        pf && writableArea.isInside(piece.position.x,
                                                    piece.position.y,
                                                    piece.position.z)) {
                      (void)pf->place(region, *helperGen_, worldSeed, rng,
                                      piece.position, false);
                    }
                    continue;
                  }
                  placeStructurePieceBlocks(piece, *templates, *registries_,
                                            region, writableArea, rng);
                }
              }
            }
            ++structFeatureIndex;
          }
        }

        const Pos featureOrigin{bx0, boundMinY, bz0};
        if (step == kStepLakes && settings_.lakes) {
          static constexpr std::array<std::string_view, 2> kFlatLakes = {
              "minecraft:lake_lava_underground",
              "minecraft:lake_lava_surface"};
          for (int idx = 0; idx < static_cast<int>(kFlatLakes.size()); ++idx) {
            if (const PlacedFeature *pf =
                    registries_->findPlacedFeature(kFlatLakes[idx])) {
              worldgen_random::setFeatureSeed(rng, decorationSeed, idx,
                                              static_cast<int>(step));
              (void)pf->place(region, *helperGen_, worldSeed, rng,
                              featureOrigin, false);
            }
          }
          continue;
        }

        if (bgi && step < bgi->features.size() &&
            step != kStepUndergroundStructures &&
            step != kStepSurfaceStructures &&
            (!settings_.lakes || step != kStepLakes)) {
          const auto &stepList = bgi->features[step];
          for (int idx = 0; idx < static_cast<int>(stepList.size()); ++idx) {
            if (const PlacedFeature *pf =
                    registries_->findPlacedFeature(stepList[idx])) {
              worldgen_random::setFeatureSeed(rng, decorationSeed, idx,
                                              static_cast<int>(step));
              (void)pf->place(region, *helperGen_, worldSeed, rng,
                              featureOrigin, false);
            }
          }
        }
      }
    }

    for (const auto &[layerIdx, state] : fillLayerPlacements_) {
      const int y = chunk.minY() + layerIdx;
      if (y < boundMinY || y >= boundTop)
        continue;
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          if (region.getBlockState(bx0 + lx, y, bz0 + lz).isAir())
            region.setBlockState(bx0 + lx, y, bz0 + lz, state, 2);
        }
      }
    }
  }
  chunk.flushDirtyHeightmaps();
}

void FlatLevelSource::spawnOriginalMobs(WorldGenRegion &region,
                                        ProtoChunk &chunk,
                                        std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

DebugLevelSource::DebugLevelSource(int levelMinY, int levelHeight,
                                   std::string biomeId)
    : levelMinY_(levelMinY), levelHeight_(levelHeight),
      biomeId_(normalizeDimensionId(biomeId.empty() ? "minecraft:plains"
                                                    : biomeId)) {}

const std::vector<BlockState> &DebugLevelSource::allStates() {
  static const std::vector<BlockState> states = [] {
    std::vector<BlockState> out;
    out.reserve(registeredStateCount());
    for (const BlockRegistration &reg : blockRegistry()) {
      const Block *block = findBlockByName(reg.name);
      if (!block)
        continue;
      auto blockStates = block->states();
      out.insert(out.end(), blockStates.begin(), blockStates.end());
    }
    return out;
  }();
  return states;
}

int DebugLevelSource::gridWidth() noexcept {
  static const int width = static_cast<int>(
      std::ceil(std::sqrt(static_cast<double>(allStates().size()))));
  return width;
}

int DebugLevelSource::gridHeight() noexcept {
  static const int height = [] {
    const int w = gridWidth();
    if (w <= 0)
      return 0;
    return static_cast<int>(
        std::ceil(static_cast<double>(allStates().size()) /
                  static_cast<double>(w)));
  }();
  return height;
}

BlockState DebugLevelSource::getBlockStateFor(int worldX, int worldZ) {
  if (worldX > 0 && worldZ > 0 && (worldX & 1) != 0 && (worldZ & 1) != 0) {
    const int gx = worldX / 2;
    const int gz = worldZ / 2;
    const int w = gridWidth();
    const int h = gridHeight();
    if (gx <= w && gz <= h) {
      const int index = std::abs(gx * w + gz);
      const auto &states = allStates();
      if (static_cast<std::size_t>(index) < states.size())
        return states[static_cast<std::size_t>(index)];
    }
  }
  return airState();
}

void DebugLevelSource::createBiomes(WorldGenRegion &region, ProtoChunk &chunk,
                                    std::int64_t worldSeed) {
  (void)region;
  (void)worldSeed;
  const int sectionCount = chunk.sectionCount();
  for (int secIdx = 0; secIdx < sectionCount; ++secIdx)
    chunk.biomes(secIdx, chunk.defaultBiome()).fill(biomeId_);
}

void DebugLevelSource::fillFromNoise(WorldGenRegion &region, ProtoChunk &chunk,
                                     std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

void DebugLevelSource::applyBiomeDecoration(WorldGenRegion &region,
                                            ProtoChunk &chunk,
                                            std::int64_t worldSeed) {
  (void)worldSeed;
  const int chunkX = chunk.pos().x;
  const int chunkZ = chunk.pos().z;
  const int baseX = chunkX << 4;
  const int baseZ = chunkZ << 4;
  const BlockState barrier = Blocks::BARRIER.defaultState();
  const bool placeBarrier =
      kBarrierHeight >= chunk.minY() && kBarrierHeight < chunk.maxY();
  const bool placeGrid = kHeight >= chunk.minY() && kHeight < chunk.maxY();

  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz) {
      const int wx = baseX + lx;
      const int wz = baseZ + lz;
      if (placeBarrier)
        region.setBlockState(wx, kBarrierHeight, wz, barrier, 2);
      if (placeGrid)
        region.setBlockState(wx, kHeight, wz, getBlockStateFor(wx, wz), 2);
    }
  }
  chunk.flushDirtyHeightmaps();
}

std::optional<BiomeSourceSpec> parseBiomeSourceCompound(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const nbt::Tag *typeTag = tag.get("type");
  if (!typeTag || !typeTag->isString() || typeTag->asStringView().empty())
    return std::nullopt;

  BiomeSourceSpec spec;
  spec.type = normalizeDimensionId(typeTag->asStringView());
  if (spec.type == "minecraft:fixed") {
    const nbt::Tag *biomeTag = tag.get("biome");
    if (!biomeTag || !biomeTag->isString() || biomeTag->asStringView().empty())
      return std::nullopt;
    spec.fixedBiome = normalizeDimensionId(biomeTag->asStringView());
    return spec;
  }
  if (spec.type == "minecraft:checkerboard") {
    const nbt::Tag *biomesTag = tag.get("biomes");
    if (biomesTag) {
      if (biomesTag->isString() && !biomesTag->asStringView().empty()) {
        spec.checkerboardBiomes.push_back(
            normalizeTagOrResourceId(biomesTag->asStringView()));
      } else if (biomesTag->isList()) {
        for (const nbt::Tag &entry : biomesTag->asList()) {
          if (entry.isString() && !entry.asStringView().empty()) {
            spec.checkerboardBiomes.push_back(
                normalizeTagOrResourceId(entry.asStringView()));
          }
        }
      }
    }
    if (spec.checkerboardBiomes.empty())
      return std::nullopt;
    if (const nbt::Tag *scaleTag = tag.get("scale");
        scaleTag && scaleTag->isInteger()) {
      spec.checkerboardScale =
          std::clamp(static_cast<int>(scaleTag->asNumber()), 0, 62);
    }
    return spec;
  }
  if (spec.type == "minecraft:multi_noise") {
    if (const nbt::Tag *presetTag = tag.get("preset");
        presetTag && presetTag->isString() &&
        !presetTag->asStringView().empty()) {
      spec.multiNoisePreset = normalizeDimensionId(presetTag->asStringView());
      return spec;
    }
    if (const nbt::Tag *biomesTag = tag.get("biomes");
        biomesTag && biomesTag->isList()) {
      for (const nbt::Tag &entry : biomesTag->asList()) {
        if (!entry.isCompound())
          continue;
        const nbt::Tag *biomeTag = entry.get("biome");
        const nbt::Tag *paramsTag = entry.get("parameters");
        if (!biomeTag || !biomeTag->isString() || !paramsTag)
          continue;
        auto point = parseClimateParameterPointTag(*paramsTag);
        if (!point)
          continue;
        spec.multiNoiseEntries.emplace_back(
            *point, normalizeDimensionId(biomeTag->asStringView()));
      }
      if (!spec.multiNoiseEntries.empty())
        return spec;
    }
    return std::nullopt;
  }
  if (spec.type == "minecraft:the_end")
    return spec;
  return std::nullopt;
}

NoiseGeneratorSettings
parseNoiseGeneratorSettingsTag(const nbt::Tag &tag,
                               const WorldgenRegistries &registries,
                               std::string_view ctx) {
  if (!tag.isCompound())
    throw std::runtime_error("Expected NoiseGeneratorSettings compound in " +
                             std::string(ctx));
  const std::string ctxStr(ctx);
  NoiseGeneratorSettings s;
  s.id = ctxStr;

  const nbt::Tag &noiseCfg = requireCompoundField(tag, "noise", ctx);
  s.minY = requireIntTag(requireCompoundField(noiseCfg, "min_y", ctx), ctx);
  s.height = requireIntTag(requireCompoundField(noiseCfg, "height", ctx), ctx);
  s.sizeHorizontal =
      requireIntTag(requireCompoundField(noiseCfg, "size_horizontal", ctx), ctx);
  s.sizeVertical =
      requireIntTag(requireCompoundField(noiseCfg, "size_vertical", ctx), ctx);
  if ((s.minY % 16) != 0 || (s.height % 16) != 0 || s.height < 0 ||
      s.sizeHorizontal < 1 || s.sizeHorizontal > 4 || s.sizeVertical < 1 ||
      s.sizeVertical > 4) {
    throw std::runtime_error("Invalid NoiseSettings bounds in " + ctxStr);
  }

  s.defaultBlockState = parseBlockStateTag(
      requireCompoundField(tag, "default_block", ctx),
      ctxStr + ".default_block", s.defaultBlockName);
  s.defaultFluidState = parseBlockStateTag(
      requireCompoundField(tag, "default_fluid", ctx),
      ctxStr + ".default_fluid", s.defaultFluidName);

  s.seaLevel = requireIntTag(requireCompoundField(tag, "sea_level", ctx), ctx);
  s.disableMobGeneration = requireBoolTag(
      requireCompoundField(tag, "disable_mob_generation", ctx), ctx);
  s.aquifersEnabled =
      requireBoolTag(requireCompoundField(tag, "aquifers_enabled", ctx), ctx);
  s.oreVeinsEnabled =
      requireBoolTag(requireCompoundField(tag, "ore_veins_enabled", ctx), ctx);
  s.legacyRandomSource = requireBoolTag(
      requireCompoundField(tag, "legacy_random_source", ctx), ctx);

  const nbt::Tag &routerTag = requireCompoundField(tag, "noise_router", ctx);
  auto routerField = [&](const char *key) {
    return parseDensityFunctionTag(requireCompoundField(routerTag, key, ctx),
                                   registries, ctxStr + ".noise_router." + key);
  };
  s.noiseRouter = NoiseRouter{
      .barrierNoise = routerField("barrier"),
      .fluidLevelFloodednessNoise = routerField("fluid_level_floodedness"),
      .fluidLevelSpreadNoise = routerField("fluid_level_spread"),
      .lavaNoise = routerField("lava"),
      .temperature = routerField("temperature"),
      .vegetation = routerField("vegetation"),
      .continents = routerField("continents"),
      .erosion = routerField("erosion"),
      .depth = routerField("depth"),
      .ridges = routerField("ridges"),
      .preliminarySurfaceLevel = routerField("preliminary_surface_level"),
      .finalDensity = routerField("final_density"),
      .veinToggle = routerField("vein_toggle"),
      .veinRidged = routerField("vein_ridged"),
      .veinGap = routerField("vein_gap"),
  };

  s.surfaceRule = parseSurfaceRuleTag(
      requireCompoundField(tag, "surface_rule", ctx), ctxStr + ".surface_rule");

  const nbt::Tag &spawnTargetTag =
      requireCompoundField(tag, "spawn_target", ctx);
  if (!spawnTargetTag.isList())
    throw std::runtime_error("Expected spawn_target list in " + ctxStr);
  for (const nbt::Tag &el : spawnTargetTag.asList()) {
    auto pt = parseClimateParameterPointTag(el);
    if (!pt)
      throw std::runtime_error("Invalid spawn_target entry in " + ctxStr);
    s.spawnTarget.push_back(*pt);
  }
  return s;
}

std::optional<LevelStemGeneratorSpec>
parseGeneratorCompound(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const nbt::Tag *typeTag = tag.get("type");
  if (!typeTag || !typeTag->isString() || typeTag->asStringView().empty())
    return std::nullopt;

  LevelStemGeneratorSpec spec;
  spec.type = normalizeDimensionId(typeTag->asStringView());
  if (spec.type == "minecraft:noise") {
    if (const nbt::Tag *settingsTag = tag.get("settings")) {
      if (settingsTag->isString() && !settingsTag->asStringView().empty()) {
        spec.noiseSettingsId = normalizeDimensionId(settingsTag->asStringView());
      } else if (settingsTag->isCompound()) {
        spec.inlineNoiseSettingsTag = *settingsTag;
      } else {
        return std::nullopt;
      }
    }
    if (const nbt::Tag *bsTag = tag.get("biome_source"))
      spec.biomeSource = parseBiomeSourceCompound(*bsTag);
    return spec;
  }
  if (spec.type == "minecraft:flat") {
    FlatLevelGeneratorSettings flat;
    const nbt::Tag *settingsTag = tag.get("settings");
    if (!settingsTag || !settingsTag->isCompound())
      return std::nullopt;
    if (const nbt::Tag *layersTag = settingsTag->get("layers");
        layersTag && layersTag->isList()) {
      for (const nbt::Tag &layerTag : layersTag->asList()) {
        if (!layerTag.isCompound())
          continue;
        FlatLayerInfo info;
        if (const nbt::Tag *blockTag = layerTag.get("block");
            blockTag && blockTag->isString() &&
            !blockTag->asStringView().empty()) {
          info.blockId = normalizeDimensionId(blockTag->asStringView());
        }
        if (const nbt::Tag *heightTag = layerTag.get("height");
            heightTag && heightTag->isInteger()) {
          info.height = static_cast<int>(heightTag->asNumber());
        }
        if (info.height >= 0)
          flat.layersInfo.push_back(std::move(info));
      }
    }
    if (const nbt::Tag *biomeTag = settingsTag->get("biome");
        biomeTag && biomeTag->isString() && !biomeTag->asStringView().empty()) {
      flat.biomeId = normalizeDimensionId(biomeTag->asStringView());
    }
    if (const nbt::Tag *lakesTag = settingsTag->get("lakes");
        lakesTag && lakesTag->isInteger()) {
      flat.lakes = lakesTag->asNumber() != 0;
    }
    if (const nbt::Tag *featuresTag = settingsTag->get("features");
        featuresTag && featuresTag->isInteger()) {
      flat.features = featuresTag->asNumber() != 0;
    }
    if (const nbt::Tag *overridesTag = settingsTag->get("structure_overrides")) {
      std::vector<std::string> overrides;
      if (overridesTag->isString() &&
          !overridesTag->asStringView().empty()) {
        overrides.push_back(
            normalizeTagOrResourceId(overridesTag->asStringView()));
      } else if (overridesTag->isList()) {
        for (const nbt::Tag &entry : overridesTag->asList()) {
          if (entry.isString() && !entry.asStringView().empty())
            overrides.push_back(
                normalizeTagOrResourceId(entry.asStringView()));
        }
      }
      flat.structureOverrides = std::move(overrides);
    }
    spec.flatSettings = std::move(flat);
    return spec;
  }
  if (spec.type == "minecraft:debug")
    return spec;
  return std::nullopt;
}

std::shared_ptr<const BiomeSource>
createBiomeSource(const BiomeSourceSpec &spec) {
  const std::string type = normalizeDimensionId(spec.type);
  if (type == "minecraft:fixed") {
    return std::make_shared<FixedBiomeSource>(
        spec.fixedBiome.empty() ? "minecraft:plains" : spec.fixedBiome);
  }
  if (type == "minecraft:checkerboard") {
    std::vector<std::string> literalBiomes;
    for (const std::string &entry : spec.checkerboardBiomes) {
      if (!entry.empty() && entry.front() != '#')
        literalBiomes.push_back(normalizeDimensionId(entry));
    }
    if (literalBiomes.empty())
      return nullptr;
    return std::make_shared<CheckerboardColumnBiomeSource>(
        std::move(literalBiomes), spec.checkerboardScale);
  }
  if (type == "minecraft:multi_noise") {
    if (!spec.multiNoiseEntries.empty()) {
      return std::make_shared<MultiNoiseBiomeSource>(
          MultiNoiseBiomeSource::createFromList(spec.multiNoiseEntries));
    }
    const std::string preset = normalizeDimensionId(spec.multiNoisePreset);
    if (preset == "minecraft:nether") {
      return std::make_shared<MultiNoiseBiomeSource>(
          MultiNoiseBiomeSource::createNether());
    }
    return std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createOverworld());
  }
  if (type == "minecraft:the_end")
    return std::make_shared<TheEndBiomeSource>();
  return nullptr;
}

std::shared_ptr<ChunkGenerator> createChunkGenerator(
    const WorldgenRegistries *registries, std::string_view dimensionId,
    const DimensionTypeSpec &type, const LevelStemGeneratorSpec &spec,
    bool generateFeatures) {
  const std::string genType = normalizeDimensionId(spec.type);
  if (genType == "minecraft:flat") {
    FlatLevelGeneratorSettings flat =
        spec.flatSettings.value_or(FlatLevelGeneratorSettings{});
    auto gen = std::make_shared<FlatLevelSource>(
        std::move(flat), type.minY, type.height, registries);
    gen->setGenerateStructuresEnabled(generateFeatures);
    gen->setSpawnContext(
        SpawnContext{true, type.hasCeiling, gen->seaLevel(), type.hasSkyLight});
    return gen;
  }
  if (genType == "minecraft:debug") {
    auto gen = std::make_shared<DebugLevelSource>(type.minY, type.height);
    gen->setGenerateStructuresEnabled(false);
    gen->setSpawnContext(
        SpawnContext{false, type.hasCeiling, gen->seaLevel(), type.hasSkyLight});
    return gen;
  }
  if (genType == "minecraft:noise") {
    if (!registries)
      return nullptr;
    std::shared_ptr<const BiomeSource> biomeSource;
    if (spec.biomeSource.has_value()) {
      biomeSource =
          createBiomeSourceWithRegistries(*spec.biomeSource, registries);
      if (!biomeSource && normalizeDimensionId(spec.biomeSource->type) ==
                              "minecraft:checkerboard") {
        return nullptr;
      }
    }
    if (spec.inlineNoiseSettingsTag.has_value()) {
      if (!biomeSource)
        biomeSource = defaultBiomeSourceForId(dimensionId);
      NoiseGeneratorSettings parsed = parseNoiseGeneratorSettingsTag(
          *spec.inlineNoiseSettingsTag, *registries,
          std::string(dimensionId) + ".settings");
      auto gen = std::make_shared<NoiseBasedChunkGenerator>(
          *registries, std::move(parsed), std::move(biomeSource), type.minY,
          type.height);
      gen->setSpawnContext(SpawnContext{true, type.hasCeiling, gen->seaLevel(),
                                        type.hasSkyLight});
      gen->setGenerateStructuresEnabled(generateFeatures);
      return gen;
    }
    const std::string settingsId = spec.noiseSettingsId.empty()
                                       ? defaultNoiseSettingsId(dimensionId)
                                       : normalizeDimensionId(spec.noiseSettingsId);
    if (!biomeSource) {
      biomeSource = defaultBiomeSourceForId(
          spec.noiseSettingsId.empty() ? dimensionId : settingsId);
    }
    auto gen = makeNoiseGenerator(*registries, settingsId,
                                  std::move(biomeSource), type, dimensionId);
    gen->setGenerateStructuresEnabled(generateFeatures);
    return gen;
  }
  return nullptr;
}

std::shared_ptr<ChunkGenerator>
createVanillaChunkGenerator(const WorldgenRegistries &registries,
                            std::string_view dimensionId,
                            const DimensionTypeSpec &type) {
  const std::string id = normalizeDimensionId(dimensionId);
  if (id == "minecraft:overworld") {
    return makeNoiseGenerator(
        registries, "minecraft:overworld",
        std::make_shared<MultiNoiseBiomeSource>(
            MultiNoiseBiomeSource::createOverworld()),
        type, id);
  }
  if (id == "minecraft:overworld_caves") {
    return makeNoiseGenerator(
        registries, "minecraft:caves",
        std::make_shared<MultiNoiseBiomeSource>(
            MultiNoiseBiomeSource::createOverworld()),
        type, id);
  }
  if (id == "minecraft:the_nether") {
    return makeNoiseGenerator(
        registries, "minecraft:nether",
        std::make_shared<MultiNoiseBiomeSource>(
            MultiNoiseBiomeSource::createNether()),
        type, id);
  }
  if (id == "minecraft:the_end") {
    return makeNoiseGenerator(registries, "minecraft:end",
                              std::make_shared<TheEndBiomeSource>(), type, id);
  }
  return nullptr;
}

void registerParsedWorldGenSettings(const std::filesystem::path &worldDir,
                                    WorldGenSettingsSpec spec) {
  const std::string key = normalizePathKey(worldDir);
  std::lock_guard<std::mutex> lock(worldGenSettingsMutex());
  worldGenSettingsRegistry()[key] = std::move(spec);
}

std::optional<WorldGenSettingsSpec>
findParsedWorldGenSettings(const std::filesystem::path &worldDir) {
  const std::string key = normalizePathKey(worldDir);
  std::lock_guard<std::mutex> lock(worldGenSettingsMutex());
  const auto &reg = worldGenSettingsRegistry();
  if (auto it = reg.find(key); it != reg.end())
    return it->second;
  return std::nullopt;
}

} // namespace tuff::worldgen
