#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/feature.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/levelgen/surface_rules.hpp"

#include "tuff/core/json.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace tuff::worldgen {
namespace {

std::string normalizeId(std::string_view raw) {
  if (raw.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(raw);
  return std::string(raw);
}

std::string normalizeTagOrId(std::string_view raw) {
  if (!raw.empty() && raw.front() == '#')
    return "#" + normalizeId(raw.substr(1));
  return normalizeId(raw);
}

template <class Map, class Fn>
auto lookupWithNormalizedView(const Map &map, std::string_view raw, Fn &&fn) {
  if (raw.find(':') != std::string_view::npos)
    return fn(map, raw);
  constexpr std::string_view kPrefix = "minecraft:";
  if (kPrefix.size() + raw.size() <= 128) {
    char buf[128];
    std::memcpy(buf, kPrefix.data(), kPrefix.size());
    if (!raw.empty())
      std::memcpy(buf + kPrefix.size(), raw.data(), raw.size());
    return fn(map, std::string_view(buf, kPrefix.size() + raw.size()));
  }
  std::string norm;
  norm.reserve(kPrefix.size() + raw.size());
  norm.append(kPrefix);
  norm.append(raw);
  return fn(map, std::string_view(norm));
}

template <class Ptr>
Ptr findPtrInHash(
    const FlatHashMap<std::string_view, Ptr, TransparentStringHash,
                      std::equal_to<>> &idx,
    std::string_view id) {
  return lookupWithNormalizedView(idx, id,
                                  [](const auto &m, std::string_view key) -> Ptr {
                                    auto it = m.find(key);
                                    return it == m.end() ? nullptr : it->second;
                                  });
}

std::string readFileText(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("Failed to open worldgen JSON: " + path.string());
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

JsonDoc parseJsonFile(const std::filesystem::path &path) {
  const std::string text = readFileText(path);
  std::string err;
  JsonDoc doc = JsonDoc::parse(text, &err);
  if (!doc) {
    throw std::runtime_error("JSON parse error in " + path.string() + ": " +
                             err);
  }
  return doc;
}

JsonVal requireField(JsonVal obj, const char *key, std::string_view ctx) {
  JsonVal val = obj[key];
  if (!val)
    throw std::runtime_error("Missing field '" + std::string(key) + "' in " +
                             std::string(ctx));
  return val;
}

double asNumber(JsonVal v, std::string_view ctx) {
  if (!v.isNumber())
    throw std::runtime_error("Expected number in " + std::string(ctx));
  return v.asDouble();
}

int asInt(JsonVal v, std::string_view ctx) {
  return static_cast<int>(asNumber(v, ctx));
}

bool asBool(JsonVal v, std::string_view ctx) {
  if (!v.isBool())
    throw std::runtime_error("Expected bool in " + std::string(ctx));
  return v.asBool();
}

std::string asString(JsonVal v, std::string_view ctx) {
  if (!v.isString())
    throw std::runtime_error("Expected string in " + std::string(ctx));
  return v.asString();
}

JsonVal asObject(JsonVal v, std::string_view ctx) {
  if (!v.isObject())
    throw std::runtime_error("Expected object in " + std::string(ctx));
  return v;
}

NoiseParameters parseNoiseParameters(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  NoiseParameters params;
  params.firstOctave = asInt(requireField(obj, "firstOctave", ctx), ctx);
  const JsonVal ampsVal = requireField(obj, "amplitudes", ctx);
  if (!ampsVal.isArray())
    throw std::runtime_error("Expected amplitudes array in " +
                             std::string(ctx));
  for (JsonVal el : ampsVal.items())
    params.amplitudes.push_back(asNumber(el, ctx));
  return params;
}

ClimateParameter parseClimateParameter(JsonVal v, std::string_view ctx) {
  if (v.isNumber()) {
    return ClimateParameter::point(static_cast<float>(v.asDouble()));
  }
  if (v.isArray()) {
    if (v.size() != 2)
      throw std::runtime_error("Expected 2-element climate interval in " +
                               std::string(ctx));
    return ClimateParameter::span(
        static_cast<float>(asNumber(v.at(0), ctx)),
        static_cast<float>(asNumber(v.at(1), ctx)));
  }
  const JsonVal obj = asObject(v, ctx);
  return ClimateParameter::span(
      static_cast<float>(asNumber(requireField(obj, "min", ctx), ctx)),
      static_cast<float>(asNumber(requireField(obj, "max", ctx), ctx)));
}

ClimateParameterPoint parseClimateParameterPoint(JsonVal v,
                                                 std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  return ClimateParameterPoint::make(
      parseClimateParameter(requireField(obj, "temperature", ctx), ctx),
      parseClimateParameter(requireField(obj, "humidity", ctx), ctx),
      parseClimateParameter(requireField(obj, "continentalness", ctx), ctx),
      parseClimateParameter(requireField(obj, "erosion", ctx), ctx),
      parseClimateParameter(requireField(obj, "depth", ctx), ctx),
      parseClimateParameter(requireField(obj, "weirdness", ctx), ctx),
      static_cast<float>(asNumber(requireField(obj, "offset", ctx), ctx)));
}

BlockState parseBlockStateJsonImpl(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  const std::string name =
      normalizeId(asString(requireField(obj, "Name", ctx), ctx));
  BlockState st(name);
  if (JsonVal props = obj["Properties"]; props && props.isObject()) {
    for (const auto &[k, val] : props.entries()) {
      if (k == "falling" && st.block().isLiquid() && !st.hasProperty(k))
        continue;
      st = st.with(k, asString(val, ctx));
    }
  }
  return st;
}

VerticalAnchor parseVerticalAnchor(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  if (JsonVal x = obj["absolute"])
    return VerticalAnchor::absolute(asInt(x, ctx));
  if (JsonVal x = obj["above_bottom"])
    return VerticalAnchor::aboveBottom(asInt(x, ctx));
  if (JsonVal x = obj["below_top"])
    return VerticalAnchor::belowTop(asInt(x, ctx));
  throw std::runtime_error("Unknown VerticalAnchor in " + std::string(ctx));
}

SurfaceConditionSourcePtr parseSurfaceCondition(JsonVal v,
                                                std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  const std::string type =
      normalizeId(asString(requireField(obj, "type", ctx), ctx));
  if (type == "minecraft:biome") {
    const JsonVal arrVal = requireField(obj, "biome_is", ctx);
    if (!arrVal.isArray())
      throw std::runtime_error("Expected biome_is array in " + std::string(ctx));
    std::vector<std::string> biomes;
    for (JsonVal el : arrVal.items())
      biomes.push_back(normalizeId(asString(el, ctx)));
    return surface_rules::biome(std::move(biomes));
  }
  if (type == "minecraft:noise_threshold") {
    return surface_rules::noiseThreshold(
        normalizeId(asString(requireField(obj, "noise", ctx), ctx)),
        asNumber(requireField(obj, "min_threshold", ctx), ctx),
        asNumber(requireField(obj, "max_threshold", ctx), ctx));
  }
  if (type == "minecraft:vertical_gradient") {
    return surface_rules::verticalGradient(
        normalizeId(asString(requireField(obj, "random_name", ctx), ctx)),
        parseVerticalAnchor(requireField(obj, "true_at_and_below", ctx), ctx),
        parseVerticalAnchor(requireField(obj, "false_at_and_above", ctx), ctx));
  }
  if (type == "minecraft:y_above") {
    return surface_rules::yAbove(
        parseVerticalAnchor(requireField(obj, "anchor", ctx), ctx),
        asInt(requireField(obj, "surface_depth_multiplier", ctx), ctx),
        asBool(requireField(obj, "add_stone_depth", ctx), ctx));
  }
  if (type == "minecraft:water") {
    return surface_rules::water(
        asInt(requireField(obj, "offset", ctx), ctx),
        asInt(requireField(obj, "surface_depth_multiplier", ctx), ctx),
        asBool(requireField(obj, "add_stone_depth", ctx), ctx));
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
        asString(requireField(obj, "surface_type", ctx), ctx);
    return surface_rules::stoneDepth(
        asInt(requireField(obj, "offset", ctx), ctx),
        asBool(requireField(obj, "add_surface_depth", ctx), ctx),
        asInt(requireField(obj, "secondary_depth_range", ctx), ctx),
        surfaceType == "ceiling");
  }
  if (type == "minecraft:not") {
    return surface_rules::invert(
        parseSurfaceCondition(requireField(obj, "invert", ctx), ctx));
  }
  throw std::runtime_error("Unsupported surface condition type '" + type +
                           "' in " + std::string(ctx));
}

SurfaceRuleSourcePtr parseSurfaceRule(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  const std::string type =
      normalizeId(asString(requireField(obj, "type", ctx), ctx));
  if (type == "minecraft:bandlands")
    return surface_rules::bandlands();
  if (type == "minecraft:block")
    return surface_rules::block(
        parseBlockStateJsonImpl(requireField(obj, "result_state", ctx), ctx));
  if (type == "minecraft:sequence") {
    const JsonVal arrVal = requireField(obj, "sequence", ctx);
    if (!arrVal.isArray())
      throw std::runtime_error("Expected sequence array in " + std::string(ctx));
    std::vector<SurfaceRuleSourcePtr> rules;
    for (JsonVal el : arrVal.items())
      rules.push_back(parseSurfaceRule(el, ctx));
    return surface_rules::sequence(std::move(rules));
  }
  if (type == "minecraft:condition") {
    return surface_rules::condition(
        parseSurfaceCondition(requireField(obj, "if_true", ctx), ctx),
        parseSurfaceRule(requireField(obj, "then_run", ctx), ctx));
  }
  throw std::runtime_error("Unsupported surface rule type '" + type + "' in " +
                           std::string(ctx));
}

MobSpawnerData parseMobSpawnerData(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  MobSpawnerData data;
  data.entityType = normalizeId(asString(requireField(obj, "type", ctx), ctx));
  data.minCount = asInt(requireField(obj, "minCount", ctx), ctx);
  data.maxCount = asInt(requireField(obj, "maxCount", ctx), ctx);
  data.weight = asInt(requireField(obj, "weight", ctx), ctx);
  if (data.weight < 0)
    throw std::runtime_error("Negative spawner weight in " + std::string(ctx));
  if (data.minCount < 1)
    data.minCount = 1;
  if (data.maxCount < data.minCount)
    data.maxCount = data.minCount;
  // 26.1 MobSpawnSettings.SpawnerData 构造器：
  //   type = type.getCategory() == MobCategory.MISC ? EntityType.PIG : type;
  // 放在解析处与 Java 在 record 构造器里完成替换的时机一致（S-0 遗留 TODO）。
  if (const EntityType *resolved = entityType(data.entityType);
      resolved != nullptr && resolved->category == MobCategory::Misc)
    data.entityType = "minecraft:pig";
  return data;
}

std::vector<MobSpawnerData>
parseWeightedSpawnerList(JsonVal v, std::string_view ctx) {
  if (!v.isArray())
    throw std::runtime_error("Expected spawner array in " + std::string(ctx));
  std::vector<MobSpawnerData> out;
  for (JsonVal el : v.items())
    out.push_back(parseMobSpawnerData(el, ctx));
  return out;
}

// 26.1 `MobSpawnSettings.CODEC`：`spawners` 是 `Codec.simpleMap(MobCategory.CODEC, ...)`，
// 因此键只接受 8 个类别的序列化名；未知类别在原版会直接解码失败，这里同样抛错而不是静默丢弃。
BiomeSpawnSettings parseBiomeSpawnSettings(JsonVal v, std::string_view ctx) {
  BiomeSpawnSettings settings;
  const JsonVal obj = asObject(v, ctx);
  // `creature_spawn_probability` 是 `optionalFieldOf`（默认 0.1F）；
  // `spawners` / `spawn_costs` 是 `fieldOf`，缺失即解码失败，这里同样报错。
  if (JsonVal x = obj["creature_spawn_probability"]) {
    settings.creatureSpawnProbability = static_cast<float>(asNumber(x, ctx));
  }
  const JsonVal spawnersObj =
      asObject(requireField(obj, "spawners", ctx), std::string(ctx) + ".spawners");
  for (const auto &[rawCategory, list] : spawnersObj.entries()) {
    const auto category = mobCategoryFromName(rawCategory);
    if (!category) {
      throw std::runtime_error("Unknown mob category '" +
                               std::string(rawCategory) + "' in " +
                               std::string(ctx));
    }
    settings.spawners[mobCategoryIndex(*category)] = parseWeightedSpawnerList(
        list, std::string(ctx) + ".spawners." + std::string(rawCategory));
  }
  const JsonVal spawnCostsObj = asObject(requireField(obj, "spawn_costs", ctx),
                                         std::string(ctx) + ".spawn_costs");
  for (const auto &[rawType, costValue] : spawnCostsObj.entries()) {
    const JsonVal costObj = asObject(costValue, ctx);
    MobSpawnCost cost;
    cost.energyBudget =
        asNumber(requireField(costObj, "energy_budget", ctx), ctx);
    cost.charge = asNumber(requireField(costObj, "charge", ctx), ctx);
    settings.spawnCosts.emplace(normalizeId(rawType), cost);
  }
  return settings;
}

// 26.1 `StructureSpawnOverride.CODEC`：`bounding_box` 只接受 `piece` / `full`。
StructureSpawnSettings parseStructureSpawnSettings(JsonVal v,
                                                   std::string_view ctx) {
  StructureSpawnSettings settings;
  const JsonVal obj = asObject(v, ctx);
  // `Structure.StructureSettings.CODEC` 用 `fieldOf("spawn_overrides")`，缺失即解码失败；
  // 空对象 `{}` 表示「所有类别都无覆盖 -> 回退群系表」。
  const JsonVal overridesObj = asObject(
      requireField(obj, "spawn_overrides", ctx),
      std::string(ctx) + ".spawn_overrides");
  for (const auto &[rawCategory, overrideValue] : overridesObj.entries()) {
    const auto category = mobCategoryFromName(rawCategory);
    if (!category) {
      throw std::runtime_error("Unknown mob category '" +
                               std::string(rawCategory) + "' in " +
                               std::string(ctx) + ".spawn_overrides");
    }
    const std::string sub =
        std::string(ctx) + ".spawn_overrides." + std::string(rawCategory);
    const JsonVal overrideObj = asObject(overrideValue, sub);
    StructureSpawnOverride override;
    const std::string box =
        asString(requireField(overrideObj, "bounding_box", sub), sub);
    if (box == "piece") {
      override.boundingBox = StructureSpawnBoundingBox::Piece;
    } else if (box == "full") {
      override.boundingBox = StructureSpawnBoundingBox::Structure;
    } else {
      throw std::runtime_error("Unknown structure spawn bounding_box '" + box +
                               "' in " + sub);
    }
    override.spawns =
        parseWeightedSpawnerList(requireField(overrideObj, "spawns", sub), sub);
    settings.overrides[mobCategoryIndex(*category)] = std::move(override);
  }
  return settings;
}

BiomeClimateProperties parseBiomeClimate(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObject(v, ctx);
  BiomeClimateProperties props;
  if (JsonVal x = obj["has_precipitation"])
    props.hasPrecipitation = asBool(x, ctx);
  if (JsonVal x = obj["temperature"])
    props.temperature = static_cast<float>(asNumber(x, ctx));
  if (JsonVal x = obj["downfall"])
    props.downfall = static_cast<float>(asNumber(x, ctx));
  if (JsonVal x = obj["temperature_modifier"]) {
    const std::string mod = asString(x, ctx);
    if (mod == "frozen")
      props.temperatureModifier = BiomeTemperatureModifier::Frozen;
    else
      props.temperatureModifier = BiomeTemperatureModifier::None;
  }
  return props;
}

class DensityParser {
public:
  DensityParser(
      const std::map<std::string, JsonDoc, std::less<>> &rawDensityJson,
      std::map<std::string, DensityNodePtr, std::less<>> &parsedDensity)
      : rawDensityJson_(rawDensityJson), parsedDensity_(parsedDensity) {}

  DensityNodePtr resolveRef(std::string_view rawId) {
    const std::string id = normalizeId(rawId);
    if (auto it = parsedDensity_.find(id); it != parsedDensity_.end())
      return it->second;
    auto rawIt = rawDensityJson_.find(id);
    if (rawIt == rawDensityJson_.end())
      throw std::runtime_error("Unknown density_function reference: " + id);
    if (!inStack_.emplace(id, true).second)
      throw std::runtime_error("Cycle in density_function reference: " + id);
    DensityNodePtr node = parse(rawIt->second.root(), id);
    inStack_.erase(id);
    parsedDensity_.emplace(id, node);
    return node;
  }

  DensityNodePtr parse(JsonVal v, const std::string &ctx) {
    if (v.isNumber())
      return density_functions::constant(v.asDouble());
    if (v.isString())
      return resolveRef(v.asStringView());
    const JsonVal obj = asObject(v, ctx);
    const std::string type =
        normalizeId(asString(requireField(obj, "type", ctx), ctx));

    if (type == "minecraft:constant") {
      return density_functions::constant(
          asNumber(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:abs") {
      return density_functions::mapped(
          MappedOp::Abs, parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:square") {
      return density_functions::mapped(
          MappedOp::Square, parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:cube") {
      return density_functions::mapped(
          MappedOp::Cube, parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:half_negative") {
      return density_functions::mapped(
          MappedOp::HalfNegative,
          parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:quarter_negative") {
      return density_functions::mapped(
          MappedOp::QuarterNegative,
          parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:invert") {
      return density_functions::mapped(
          MappedOp::Invert, parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:squeeze") {
      return density_functions::mapped(
          MappedOp::Squeeze, parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:clamp") {
      return density_functions::clamp(
          parse(requireField(obj, "input", ctx), ctx),
          asNumber(requireField(obj, "min", ctx), ctx),
          asNumber(requireField(obj, "max", ctx), ctx));
    }
    if (type == "minecraft:add") {
      return density_functions::twoArg(
          TwoArgOp::Add, parse(requireField(obj, "argument1", ctx), ctx),
          parse(requireField(obj, "argument2", ctx), ctx));
    }
    if (type == "minecraft:mul") {
      return density_functions::twoArg(
          TwoArgOp::Mul, parse(requireField(obj, "argument1", ctx), ctx),
          parse(requireField(obj, "argument2", ctx), ctx));
    }
    if (type == "minecraft:min") {
      return density_functions::twoArg(
          TwoArgOp::Min, parse(requireField(obj, "argument1", ctx), ctx),
          parse(requireField(obj, "argument2", ctx), ctx));
    }
    if (type == "minecraft:max") {
      return density_functions::twoArg(
          TwoArgOp::Max, parse(requireField(obj, "argument1", ctx), ctx),
          parse(requireField(obj, "argument2", ctx), ctx));
    }
    if (type == "minecraft:y_clamped_gradient") {
      return density_functions::yClampedGradient(
          asInt(requireField(obj, "from_y", ctx), ctx),
          asInt(requireField(obj, "to_y", ctx), ctx),
          asNumber(requireField(obj, "from_value", ctx), ctx),
          asNumber(requireField(obj, "to_value", ctx), ctx));
    }
    if (type == "minecraft:range_choice") {
      return density_functions::rangeChoice(
          parse(requireField(obj, "input", ctx), ctx),
          asNumber(requireField(obj, "min_inclusive", ctx), ctx),
          asNumber(requireField(obj, "max_exclusive", ctx), ctx),
          parse(requireField(obj, "when_in_range", ctx), ctx),
          parse(requireField(obj, "when_out_of_range", ctx), ctx));
    }
    if (type == "minecraft:noise") {
      return density_functions::noise(
          normalizeId(asString(requireField(obj, "noise", ctx), ctx)),
          asNumber(requireField(obj, "xz_scale", ctx), ctx),
          asNumber(requireField(obj, "y_scale", ctx), ctx));
    }
    if (type == "minecraft:shifted_noise") {
      return density_functions::shiftedNoise(
          parse(requireField(obj, "shift_x", ctx), ctx),
          parse(requireField(obj, "shift_y", ctx), ctx),
          parse(requireField(obj, "shift_z", ctx), ctx),
          asNumber(requireField(obj, "xz_scale", ctx), ctx),
          asNumber(requireField(obj, "y_scale", ctx), ctx),
          normalizeId(asString(requireField(obj, "noise", ctx), ctx)));
    }
    if (type == "minecraft:shift_a") {
      return density_functions::shiftA(
          normalizeId(asString(requireField(obj, "argument", ctx), ctx)));
    }
    if (type == "minecraft:shift_b") {
      return density_functions::shiftB(
          normalizeId(asString(requireField(obj, "argument", ctx), ctx)));
    }
    if (type == "minecraft:shift") {
      return density_functions::shift(
          normalizeId(asString(requireField(obj, "argument", ctx), ctx)));
    }
    if (type == "minecraft:weird_scaled_sampler") {
      const std::string &mapperName =
          asString(requireField(obj, "rarity_value_mapper", ctx), ctx);
      RarityMapperKind kind = RarityMapperKind::Type1;
      if (mapperName == "type_1")
        kind = RarityMapperKind::Type1;
      else if (mapperName == "type_2")
        kind = RarityMapperKind::Type2;
      else
        throw std::runtime_error("Unknown rarity_value_mapper: " + mapperName);
      return density_functions::weirdScaledSampler(
          parse(requireField(obj, "input", ctx), ctx),
          normalizeId(asString(requireField(obj, "noise", ctx), ctx)), kind);
    }
    if (type == "minecraft:old_blended_noise") {
      return density_functions::oldBlendedNoise(
          asNumber(requireField(obj, "xz_scale", ctx), ctx),
          asNumber(requireField(obj, "y_scale", ctx), ctx),
          asNumber(requireField(obj, "xz_factor", ctx), ctx),
          asNumber(requireField(obj, "y_factor", ctx), ctx),
          asNumber(requireField(obj, "smear_scale_multiplier", ctx), ctx));
    }
    if (type == "minecraft:spline") {
      return density_functions::spline(
          parseSpline(requireField(obj, "spline", ctx), ctx));
    }
    if (type == "minecraft:end_islands") {
      return density_functions::endIslands(0);
    }
    if (type == "minecraft:find_top_surface") {
      return density_functions::findTopSurface(
          parse(requireField(obj, "density", ctx), ctx),
          parse(requireField(obj, "upper_bound", ctx), ctx),
          asInt(requireField(obj, "lower_bound", ctx), ctx),
          asInt(requireField(obj, "cell_height", ctx), ctx));
    }
    if (type == "minecraft:blend_alpha")
      return density_functions::blendAlpha();
    if (type == "minecraft:blend_offset")
      return density_functions::blendOffset();
    if (type == "minecraft:blend_density") {
      return density_functions::blendDensity(
          parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:beardifier")
      return density_functions::beardifier();
    if (type == "minecraft:interpolated") {
      return density_functions::marker(
          MarkerKind::Interpolated,
          parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:flat_cache") {
      return density_functions::marker(
          MarkerKind::FlatCache,
          parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:cache_2d") {
      return density_functions::marker(
          MarkerKind::Cache2D, parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:cache_once") {
      return density_functions::marker(
          MarkerKind::CacheOnce,
          parse(requireField(obj, "argument", ctx), ctx));
    }
    if (type == "minecraft:cache_all_in_cell") {
      return density_functions::marker(
          MarkerKind::CacheAllInCell,
          parse(requireField(obj, "argument", ctx), ctx));
    }
    throw std::runtime_error("Unsupported DensityFunction type '" + type +
                             "' in " + ctx);
  }

  CubicSplinePtr parseSpline(JsonVal v, const std::string &ctx) {
    if (v.isNumber())
      return CubicSpline::constant(static_cast<float>(v.asDouble()));
    const JsonVal obj = asObject(v, ctx);
    DensityNodePtr coord =
        parse(requireField(obj, "coordinate", ctx), ctx + ".coordinate");
    const JsonVal ptsVal = requireField(obj, "points", ctx);
    if (!ptsVal.isArray())
      throw std::runtime_error("Expected points array in spline " + ctx);
    std::vector<float> locations;
    std::vector<CubicSplinePtr> values;
    std::vector<float> derivatives;
    locations.reserve(ptsVal.size());
    values.reserve(ptsVal.size());
    derivatives.reserve(ptsVal.size());
    for (JsonVal ptVal : ptsVal.items()) {
      const JsonVal ptObj = asObject(ptVal, ctx + ".point");
      locations.push_back(static_cast<float>(
          asNumber(requireField(ptObj, "location", ctx), ctx)));
      values.push_back(
          parseSpline(requireField(ptObj, "value", ctx), ctx + ".point.value"));
      derivatives.push_back(static_cast<float>(
          asNumber(requireField(ptObj, "derivative", ctx), ctx)));
    }
    return CubicSpline::multipoint(std::move(coord), std::move(locations),
                                   std::move(values), std::move(derivatives));
  }

private:
  const std::map<std::string, JsonDoc, std::less<>> &rawDensityJson_;
  std::map<std::string, DensityNodePtr, std::less<>> &parsedDensity_;
  std::map<std::string, bool, std::less<>> inStack_;
};

std::string jsonStemId(const std::filesystem::path &baseDir,
                       const std::filesystem::path &filePath,
                       std::string_view ns = "minecraft") {
  std::filesystem::path rel = std::filesystem::relative(filePath, baseDir);
  rel.replace_extension();
  return std::string(ns) + ":" + rel.generic_string();
}

std::string defaultNamespaceForWorldgenDir(
    const std::filesystem::path &worldgenDir) {
  if (worldgenDir.filename() == "worldgen") {
    const auto nsDir = worldgenDir.parent_path();
    const auto dataDir = nsDir.parent_path();
    if (dataDir.filename() == "data" && !nsDir.filename().empty()) {
      return nsDir.filename().string();
    }
  }
  return "minecraft";
}

std::vector<std::filesystem::path>
sortedSubdirectories(const std::filesystem::path &dir) {
  std::vector<std::filesystem::path> out;
  if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir))
    return out;
  for (const auto &entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_directory())
      out.push_back(entry.path());
  }
  std::sort(out.begin(), out.end(),
            [](const std::filesystem::path &a, const std::filesystem::path &b) {
              return a.filename().generic_string() <
                     b.filename().generic_string();
            });
  return out;
}

std::vector<std::filesystem::path>
sortedJsonFilesRecursive(const std::filesystem::path &dir) {
  std::vector<std::filesystem::path> out;
  if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir))
    return out;
  for (const auto &entry : std::filesystem::recursive_directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".json")
      out.push_back(entry.path());
  }
  std::sort(out.begin(), out.end(),
            [](const std::filesystem::path &a, const std::filesystem::path &b) {
              return a.generic_string() < b.generic_string();
            });
  return out;
}

std::string canonicalOrNormalizedPathKey(const std::filesystem::path &p) {
  std::error_code ec;
  const auto weak = std::filesystem::weakly_canonical(p, ec);
  if (!ec)
    return weak.generic_string();
  return p.lexically_normal().generic_string();
}

std::vector<std::pair<std::filesystem::path, std::string>>
collectNamespacedTagDirs(const std::filesystem::path &worldgenDir,
                         const std::filesystem::path &primarySub,
                         const std::filesystem::path &altSub) {
  std::vector<std::pair<std::filesystem::path, std::string>> dirs;
  std::set<std::string> seen;
  auto pushIfExists = [&](const std::filesystem::path &p,
                          const std::string &ns) {
    if (!std::filesystem::exists(p) || !std::filesystem::is_directory(p))
      return;
    const std::string key = canonicalOrNormalizedPathKey(p);
    if (seen.insert(key).second)
      dirs.emplace_back(p, ns);
  };

  const std::string defaultNs = defaultNamespaceForWorldgenDir(worldgenDir);
  // Base pack directories in deterministic load order.
  pushIfExists(worldgenDir / "tags" / primarySub, defaultNs);
  if (!altSub.empty())
    pushIfExists(worldgenDir / "tags" / altSub, defaultNs);
  if (worldgenDir.filename() == "worldgen") {
    pushIfExists(worldgenDir.parent_path() / "tags" / primarySub, defaultNs);
    if (!altSub.empty())
      pushIfExists(worldgenDir.parent_path() / "tags" / altSub, defaultNs);
    if (worldgenDir.parent_path().parent_path().filename() == "data") {
      for (const auto &nsDir :
           sortedSubdirectories(worldgenDir.parent_path().parent_path())) {
        const std::string ns = nsDir.filename().string();
        pushIfExists(nsDir / "tags" / primarySub, ns);
        if (!altSub.empty())
          pushIfExists(nsDir / "tags" / altSub, ns);
      }
    }
  }
  // Multi-namespace `data/<ns>/tags/...` overlay under `worldgenDir`.
  for (const auto &nsDir : sortedSubdirectories(worldgenDir / "data")) {
    const std::string ns = nsDir.filename().string();
    pushIfExists(nsDir / "tags" / primarySub, ns);
    if (!altSub.empty())
      pushIfExists(nsDir / "tags" / altSub, ns);
  }
  // Stacked datapack overlays `datapacks/<pack>/data/<ns>/tags/...` in sorted pack order.
  for (const auto &packDir : sortedSubdirectories(worldgenDir / "datapacks")) {
    for (const auto &nsDir : sortedSubdirectories(packDir / "data")) {
      const std::string ns = nsDir.filename().string();
      pushIfExists(nsDir / "tags" / primarySub, ns);
      if (!altSub.empty())
        pushIfExists(nsDir / "tags" / altSub, ns);
    }
  }
  return dirs;
}

using ResolvedTagMap =
    std::map<std::string, std::vector<std::string>, std::less<>>;

ResolvedTagMap loadAndResolveTagMap(
    const std::vector<std::pair<std::filesystem::path, std::string>> &dirs,
    bool sortEntries) {
  std::map<std::string, std::vector<std::string>, std::less<>> rawTags;
  for (const auto &[tagDir, ns] : dirs) {
    for (const auto &filePath : sortedJsonFilesRecursive(tagDir)) {
      const std::string id = jsonStemId(tagDir, filePath, ns);
      const JsonDoc doc = parseJsonFile(filePath);
      const JsonVal root = doc.root();
      if (!root.isObject())
        continue;
      auto &entries = rawTags[id];
      // 对齐 Java 26.1 `TagLoader.load` (lines 66-72)：
      // 叠加读取同名标签文件时，若后续文件声明 `"replace": true` 则先清空既有条目。
      if (JsonVal replaceVal = root["replace"];
          replaceVal && replaceVal.isBool() && replaceVal.asBool()) {
        entries.clear();
      }
      if (JsonVal values = root["values"]; values && values.isArray()) {
        for (JsonVal v : values.items()) {
          if (v.isString()) {
            entries.push_back(v.asString());
          } else if (v.isObject()) {
            if (JsonVal idVal = v["id"]; idVal && idVal.isString()) {
              entries.push_back(idVal.asString());
            }
          }
        }
      }
    }
  }

  ResolvedTagMap out;
  auto resolveTag = [&](auto &self, const std::string &tagId,
                        std::vector<std::string> &visiting)
      -> const std::vector<std::string> & {
    if (auto it = out.find(tagId); it != out.end())
      return it->second;
    std::vector<std::string> resolved;
    if (std::find(visiting.begin(), visiting.end(), tagId) != visiting.end()) {
      return out.emplace(tagId, std::move(resolved)).first->second;
    }
    visiting.push_back(tagId);
    auto appendUnique = [&](const std::string &elemId) {
      if (std::find(resolved.begin(), resolved.end(), elemId) == resolved.end())
        resolved.push_back(elemId);
    };
    if (auto rawIt = rawTags.find(tagId); rawIt != rawTags.end()) {
      for (const std::string &item : rawIt->second) {
        if (!item.empty() && item.front() == '#') {
          const std::string nested = normalizeId(item.substr(1));
          const auto &sub = self(self, nested, visiting);
          if (sortEntries) {
            resolved.insert(resolved.end(), sub.begin(), sub.end());
          } else {
            for (const std::string &elemId : sub)
              appendUnique(elemId);
          }
        } else {
          if (sortEntries) {
            resolved.push_back(normalizeId(item));
          } else {
            appendUnique(normalizeId(item));
          }
        }
      }
    }
    visiting.pop_back();
    if (sortEntries) {
      std::sort(resolved.begin(), resolved.end());
      resolved.erase(std::unique(resolved.begin(), resolved.end()),
                     resolved.end());
    }
    return out.emplace(tagId, std::move(resolved)).first->second;
  };
  std::vector<std::string> visiting;
  for (const auto &[tagId, _] : rawTags)
    (void)resolveTag(resolveTag, tagId, visiting);
  return out;
}

struct StructureSetTagStoreEntry {
  std::weak_ptr<const StructureTemplateCache> owner;
  ResolvedTagMap tags;
};

std::mutex &structureSetTagStoreMutex() {
  static std::mutex mtx;
  return mtx;
}

std::unordered_map<const StructureTemplateCache *, StructureSetTagStoreEntry> &
structureSetTagStore() {
  static std::unordered_map<const StructureTemplateCache *,
                            StructureSetTagStoreEntry>
      store;
  return store;
}

void registerStructureSetTags(
    const std::shared_ptr<const StructureTemplateCache> &cache,
    ResolvedTagMap tags) {
  if (!cache || tags.empty())
    return;
  std::lock_guard<std::mutex> lock(structureSetTagStoreMutex());
  auto &store = structureSetTagStore();
  for (auto it = store.begin(); it != store.end();) {
    if (it->second.owner.expired())
      it = store.erase(it);
    else
      ++it;
  }
  store[cache.get()] = StructureSetTagStoreEntry{cache, std::move(tags)};
}

} // namespace

BlockState parseBlockStateJson(JsonVal v, std::string_view ctx) {
  return parseBlockStateJsonImpl(v, ctx);
}

NoiseRouter NoiseRouter::mapAll(
    const density_functions::NodeTransform &nodeVisitor,
    const std::function<NoiseHolder(const NoiseHolder &)> &noiseVisitor) const {
  auto wrap = [&](const DensityNodePtr &fn) {
    return density_functions::mapAll(fn, nodeVisitor, noiseVisitor);
  };
  return NoiseRouter{
      .barrierNoise = wrap(barrierNoise),
      .fluidLevelFloodednessNoise = wrap(fluidLevelFloodednessNoise),
      .fluidLevelSpreadNoise = wrap(fluidLevelSpreadNoise),
      .lavaNoise = wrap(lavaNoise),
      .temperature = wrap(temperature),
      .vegetation = wrap(vegetation),
      .continents = wrap(continents),
      .erosion = wrap(erosion),
      .depth = wrap(depth),
      .ridges = wrap(ridges),
      .preliminarySurfaceLevel = wrap(preliminarySurfaceLevel),
      .finalDensity = wrap(finalDensity),
      .veinToggle = wrap(veinToggle),
      .veinRidged = wrap(veinRidged),
      .veinGap = wrap(veinGap),
  };
}

void ClimateSampler::computeYDependentMask() noexcept {
  std::uint8_t mask = 0;
  if (density_functions::dependsOnY(temperature.get()))
    mask |= 1u << 0u;
  if (density_functions::dependsOnY(humidity.get()))
    mask |= 1u << 1u;
  if (density_functions::dependsOnY(continentalness.get()))
    mask |= 1u << 2u;
  if (density_functions::dependsOnY(erosion.get()))
    mask |= 1u << 3u;
  if (density_functions::dependsOnY(depth.get()))
    mask |= 1u << 4u;
  if (density_functions::dependsOnY(weirdness.get()))
    mask |= 1u << 5u;
  yDependentMask = mask;
}

ClimateTargetPoint ClimateSampler::sample(int quartX, int quartY,
                                          int quartZ) const {
  const int blockX = quartX * 4;
  const int blockY = quartY * 4;
  const int blockZ = quartZ * 4;
  if (flat) {
    double values[6];
    flat->evaluate(
        DensityFunctionContext{blockX, blockY, blockZ, nullptr, nullptr},
        values);
    return ClimateTargetPoint::make(
        static_cast<float>(values[0]), static_cast<float>(values[1]),
        static_cast<float>(values[2]), static_cast<float>(values[3]),
        static_cast<float>(values[4]), static_cast<float>(values[5]));
  }
  DensityEvalCache cache;
  const DensityFunctionContext ctx{blockX, blockY, blockZ, nullptr, &cache};
  return ClimateTargetPoint::make(
      temperature ? static_cast<float>(temperature->compute(ctx)) : 0.0f,
      humidity ? static_cast<float>(humidity->compute(ctx)) : 0.0f,
      continentalness
          ? static_cast<float>(continentalness->compute(ctx))
          : 0.0f,
      erosion ? static_cast<float>(erosion->compute(ctx)) : 0.0f,
      depth ? static_cast<float>(depth->compute(ctx)) : 0.0f,
      weirdness ? static_cast<float>(weirdness->compute(ctx)) : 0.0f);
}

Pos ClimateSampler::findSpawnPosition() const {
  return ClimateSpawnFinder::findSpawnPosition(spawnTarget, *this);
}

WorldgenRegistries WorldgenRegistries::loadFromDirectory(
    const std::filesystem::path &worldgenDir) {
  WorldgenRegistries reg;

  const auto noiseDir = worldgenDir / "noise";
  if (std::filesystem::exists(noiseDir)) {
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(noiseDir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".json")
        continue;
      const std::string id = jsonStemId(noiseDir, entry.path());
      const JsonDoc doc = parseJsonFile(entry.path());
      reg.noises_.emplace(id, parseNoiseParameters(doc.root(), id));
    }
  }

  std::map<std::string, JsonDoc, std::less<>> rawDensity;
  const auto dfDir = worldgenDir / "density_function";
  if (std::filesystem::exists(dfDir)) {
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(dfDir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".json")
        continue;
      const std::string id = jsonStemId(dfDir, entry.path());
      rawDensity.emplace(id, parseJsonFile(entry.path()));
    }
  }

  DensityParser parser(rawDensity, reg.densityFunctions_);
  for (const auto &[id, _] : rawDensity)
    (void)parser.resolveRef(id);

  {
    const std::string defaultNs = defaultNamespaceForWorldgenDir(worldgenDir);
    std::set<std::string> seenCarverDirs;
    auto loadCarverDir = [&](const std::filesystem::path &dir,
                             const std::string &ns) {
      if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir))
        return;
      if (!seenCarverDirs.insert(canonicalOrNormalizedPathKey(dir)).second)
        return;
      for (const auto &filePath : sortedJsonFilesRecursive(dir)) {
        const std::string id = jsonStemId(dir, filePath, ns);
        const JsonDoc doc = parseJsonFile(filePath);
        reg.carvers_.insert_or_assign(id,
                                      parseConfiguredCarverJson(doc.root(), id));
      }
    };
    loadCarverDir(worldgenDir / "configured_carver", defaultNs);
    if (worldgenDir.filename() == "worldgen" &&
        worldgenDir.parent_path().parent_path().filename() == "data") {
      for (const auto &nsDir :
           sortedSubdirectories(worldgenDir.parent_path().parent_path())) {
        loadCarverDir(nsDir / "worldgen" / "configured_carver",
                      nsDir.filename().string());
      }
    }
    for (const auto &nsDir : sortedSubdirectories(worldgenDir / "data")) {
      loadCarverDir(nsDir / "worldgen" / "configured_carver",
                    nsDir.filename().string());
    }
    for (const auto &packDir : sortedSubdirectories(worldgenDir / "datapacks")) {
      for (const auto &nsDir : sortedSubdirectories(packDir / "data")) {
        loadCarverDir(nsDir / "worldgen" / "configured_carver",
                      nsDir.filename().string());
      }
    }
  }

  const auto biomeDir = worldgenDir / "biome";
  if (std::filesystem::exists(biomeDir)) {
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(biomeDir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".json")
        continue;
      const std::string id = jsonStemId(biomeDir, entry.path());
      const JsonDoc doc = parseJsonFile(entry.path());
      const JsonVal root = doc.root();
      reg.biomeClimates_.emplace(id, parseBiomeClimate(root, id));
      reg.biomeSpawns_.emplace(id, parseBiomeSpawnSettings(root, id));

      BiomeGenerationSettings bgi;
      if (root.isObject()) {
        if (JsonVal carversVal = root["carvers"]) {
          if (carversVal.isString()) {
            bgi.carvers.push_back(normalizeTagOrId(carversVal.asStringView()));
          } else if (carversVal.isArray()) {
            for (JsonVal el : carversVal.items()) {
              bgi.carvers.push_back(
                  normalizeTagOrId(asString(el, id + ".carvers")));
            }
          }
        }
        if (JsonVal steps = root["features"]; steps && steps.isArray()) {
          for (std::size_t s = 0;
               s < std::min<std::size_t>(steps.size(), bgi.features.size());
               ++s) {
            const JsonVal stepArr = steps.at(s);
            if (!stepArr.isArray())
              continue;
            for (JsonVal f : stepArr.items()) {
              bgi.features[s].push_back(
                  normalizeId(asString(f, id + ".features")));
            }
          }
        }
      }
      reg.biomeGenerations_.emplace(id, std::move(bgi));
    }
  }

  {
    const auto biomeTagDirs = collectNamespacedTagDirs(
        worldgenDir, std::filesystem::path("worldgen") / "biome", "biome");
    reg.biomeTags_ = loadAndResolveTagMap(biomeTagDirs, /*sortEntries=*/true);
  }

  {
    const auto carverTagDirs = collectNamespacedTagDirs(
        worldgenDir, std::filesystem::path("worldgen") / "configured_carver",
        "configured_carver");
    reg.carverTags_ = loadAndResolveTagMap(carverTagDirs, /*sortEntries=*/false);
  }

  const auto nsDir = worldgenDir / "noise_settings";
  if (std::filesystem::exists(nsDir)) {
    for (const auto &entry : std::filesystem::directory_iterator(nsDir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".json")
        continue;
      const std::string id = jsonStemId(nsDir, entry.path());
      const JsonDoc doc = parseJsonFile(entry.path());
      const JsonVal obj = asObject(doc.root(), id);

      NoiseGeneratorSettings s;
      s.id = id;
      s.aquifersEnabled =
          asBool(requireField(obj, "aquifers_enabled", id), id);
      s.oreVeinsEnabled =
          asBool(requireField(obj, "ore_veins_enabled", id), id);
      s.disableMobGeneration =
          asBool(requireField(obj, "disable_mob_generation", id), id);
      s.legacyRandomSource =
          asBool(requireField(obj, "legacy_random_source", id), id);
      s.seaLevel = asInt(requireField(obj, "sea_level", id), id);

      const JsonVal defBlock = asObject(requireField(obj, "default_block", id), id);
      s.defaultBlockName =
          normalizeId(asString(requireField(defBlock, "Name", id), id));
      s.defaultBlockState = parseBlockStateJson(requireField(obj, "default_block", id), id);
      const JsonVal defFluid = asObject(requireField(obj, "default_fluid", id), id);
      s.defaultFluidName =
          normalizeId(asString(requireField(defFluid, "Name", id), id));
      s.defaultFluidState = parseBlockStateJson(requireField(obj, "default_fluid", id), id);

      const JsonVal noiseCfg = asObject(requireField(obj, "noise", id), id);
      s.minY = asInt(requireField(noiseCfg, "min_y", id), id);
      s.height = asInt(requireField(noiseCfg, "height", id), id);
      s.sizeHorizontal =
          asInt(requireField(noiseCfg, "size_horizontal", id), id);
      s.sizeVertical = asInt(requireField(noiseCfg, "size_vertical", id), id);

      const JsonVal routerObj =
          asObject(requireField(obj, "noise_router", id), id);
      auto field = [&](const char *key) {
        return parser.parse(requireField(routerObj, key, id),
                            id + ".noise_router." + key);
      };
      s.noiseRouter = NoiseRouter{
          .barrierNoise = field("barrier"),
          .fluidLevelFloodednessNoise = field("fluid_level_floodedness"),
          .fluidLevelSpreadNoise = field("fluid_level_spread"),
          .lavaNoise = field("lava"),
          .temperature = field("temperature"),
          .vegetation = field("vegetation"),
          .continents = field("continents"),
          .erosion = field("erosion"),
          .depth = field("depth"),
          .ridges = field("ridges"),
          .preliminarySurfaceLevel = field("preliminary_surface_level"),
          .finalDensity = field("final_density"),
          .veinToggle = field("vein_toggle"),
          .veinRidged = field("vein_ridged"),
          .veinGap = field("vein_gap"),
      };
      if (JsonVal st = obj["spawn_target"]; st && st.isArray()) {
        for (JsonVal el : st.items()) {
          s.spawnTarget.push_back(
              parseClimateParameterPoint(el, id + ".spawn_target"));
        }
      }
      if (JsonVal sr = obj["surface_rule"]) {
        s.surfaceRule = parseSurfaceRule(sr, id + ".surface_rule");
      }
      reg.noiseSettings_.emplace(id, std::move(s));
    }
  }

  auto loadJsonDir = [&](const char *sub, auto &&onEntry) {
    const auto dir = worldgenDir / sub;
    if (!std::filesystem::exists(dir))
      return;
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(dir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".json")
        continue;
      const std::string id = jsonStemId(dir, entry.path());
      const JsonDoc doc = parseJsonFile(entry.path());
      onEntry(id, doc.root());
    }
  };
  loadJsonDir("processor_list", [&](const std::string &id, JsonVal v) {
    reg.processorLists_.emplace(id, parseProcessorListJson(v, id));
  });
  loadJsonDir("template_pool", [&](const std::string &id, JsonVal v) {
    reg.templatePools_.emplace(id, parseTemplatePoolJson(v, id));
  });
  loadJsonDir("structure", [&](const std::string &id, JsonVal v) {
    reg.structures_.emplace(id, parseStructureDefinitionJson(v, id));
    reg.structureSpawns_.emplace(id, parseStructureSpawnSettings(v, id));
  });
  loadJsonDir("structure_set", [&](const std::string &id, JsonVal v) {
    reg.structureSets_.emplace(id, parseStructureSetJson(v, id));
  });
  loadJsonDir("configured_feature", [&](const std::string &id, JsonVal v) {
    reg.configuredFeatures_.emplace(id, parseConfiguredFeatureJson(v, id));
  });
  loadJsonDir("placed_feature", [&](const std::string &id, JsonVal v) {
    reg.placedFeatures_.emplace(id, parsePlacedFeatureJson(v, id));
  });
  reg.templateCache_ = std::make_shared<StructureTemplateCache>(
      worldgenDir / "structure_nbt");
  {
    const auto structureSetTagDirs = collectNamespacedTagDirs(
        worldgenDir, std::filesystem::path("worldgen") / "structure_set",
        "structure_set");
    registerStructureSetTags(
        reg.templateCache_,
        loadAndResolveTagMap(structureSetTagDirs, /*sortEntries=*/false));
  }
  reg.rebuildLookupIndices();
  return reg;
}

namespace detail {

std::optional<std::vector<std::string>>
findStructureSetTag(const WorldgenRegistries &registries,
                    std::string_view tagId) {
  const StructureTemplateCache *key = registries.templateCache();
  if (!key)
    return std::nullopt;
  if (!tagId.empty() && tagId.front() == '#')
    tagId.remove_prefix(1);
  if (tagId.empty())
    return std::nullopt;
  const std::string norm = normalizeId(tagId);
  std::lock_guard<std::mutex> lock(structureSetTagStoreMutex());
  auto &store = structureSetTagStore();
  auto it = store.find(key);
  if (it == store.end())
    return std::nullopt;
  if (it->second.owner.expired()) {
    store.erase(it);
    return std::nullopt;
  }
  auto tagIt = it->second.tags.find(norm);
  if (tagIt == it->second.tags.end())
    return std::nullopt;
  return tagIt->second;
}

} // namespace detail

WorldgenRegistries::WorldgenRegistries(const WorldgenRegistries &other)
    : noises_(other.noises_), densityFunctions_(other.densityFunctions_),
      noiseSettings_(other.noiseSettings_), biomeClimates_(other.biomeClimates_),
      biomeGenerations_(other.biomeGenerations_), carvers_(other.carvers_),
      carverTags_(other.carverTags_), biomeTags_(other.biomeTags_),
      structures_(other.structures_),
      structureSets_(other.structureSets_),
      processorLists_(other.processorLists_),
      templatePools_(other.templatePools_),
      templateCache_(other.templateCache_),
      placedFeatures_(other.placedFeatures_),
      configuredFeatures_(other.configuredFeatures_),
      biomeSpawns_(other.biomeSpawns_),
      structureSpawns_(other.structureSpawns_) {
  rebuildLookupIndices();
}

WorldgenRegistries &
WorldgenRegistries::operator=(const WorldgenRegistries &other) {
  if (this == &other)
    return *this;
  noises_ = other.noises_;
  densityFunctions_ = other.densityFunctions_;
  noiseSettings_ = other.noiseSettings_;
  biomeClimates_ = other.biomeClimates_;
  biomeGenerations_ = other.biomeGenerations_;
  carvers_ = other.carvers_;
  carverTags_ = other.carverTags_;
  biomeTags_ = other.biomeTags_;
  structures_ = other.structures_;
  structureSets_ = other.structureSets_;
  processorLists_ = other.processorLists_;
  templatePools_ = other.templatePools_;
  templateCache_ = other.templateCache_;
  placedFeatures_ = other.placedFeatures_;
  configuredFeatures_ = other.configuredFeatures_;
  biomeSpawns_ = other.biomeSpawns_;
  structureSpawns_ = other.structureSpawns_;
  rebuildLookupIndices();
  return *this;
}

void WorldgenRegistries::rebuildLookupIndices() {
  auto indexMap = [](const auto &src, auto &dst) {
    dst.clear();
    dst.reserve(src.size());
    for (const auto &[k, v] : src)
      dst[std::string_view(k)] = &v;
  };
  auto indexPtrMap = [](const auto &src, auto &dst) {
    dst.clear();
    dst.reserve(src.size());
    for (const auto &[k, v] : src)
      dst[std::string_view(k)] = v.get();
  };

  indexMap(noises_, noiseIdx_);
  indexMap(densityFunctions_, densityFunctionIdx_);
  indexMap(noiseSettings_, noiseSettingsIdx_);
  indexMap(biomeClimates_, biomeClimateIdx_);
  indexMap(biomeGenerations_, biomeGenerationIdx_);
  indexMap(carvers_, carverIdx_);
  indexMap(carverTags_, carverTagIdx_);
  indexMap(biomeTags_, biomeTagIdx_);
  indexMap(structures_, structureIdx_);
  indexMap(structureSets_, structureSetIdx_);
  indexMap(processorLists_, processorListIdx_);
  indexMap(templatePools_, templatePoolIdx_);
  indexPtrMap(placedFeatures_, placedFeatureIdx_);
  indexPtrMap(configuredFeatures_, configuredFeatureIdx_);
  indexMap(biomeSpawns_, biomeSpawnIdx_);
  indexMap(structureSpawns_, structureSpawnIdx_);

  // 预解析所有 BiomeGenerationSettings 中的 carver 指针与 feature 集合，消除热路径字符串线性查找
  // 支持 `#tag`（包括单字符串 `"#..."` 与列表条目 `"#..."`）按声明顺序展开后再分配 carver 种子索引。
  for (auto &[biomeKey, gen] : biomeGenerations_) {
    (void)biomeKey;
    gen.resolvedCarvers.clear();
    gen.resolvedCarvers.reserve(gen.carvers.size());
    for (const std::string &carverEntry : gen.carvers) {
      if (!carverEntry.empty() && carverEntry.front() == '#') {
        if (const auto *tagEntries =
                findCarverTag(std::string_view(carverEntry).substr(1))) {
          for (const std::string &cid : *tagEntries) {
            if (const ConfiguredCarver *c = findCarver(cid))
              gen.resolvedCarvers.push_back(c);
          }
        }
      } else {
        if (const ConfiguredCarver *c = findCarver(carverEntry))
          gen.resolvedCarvers.push_back(c);
      }
    }
    gen.allFeatureSet.clear();
    for (const auto &stepVec : gen.features) {
      for (const std::string &fid : stepVec)
        gen.allFeatureSet.insert(fid);
    }
  }

  // 与全局 `BiomeRegistry` 对齐稠密整数 BiomeId（0..N-1）：
  // 0..64 严格匹配 26.1 原版 `biomes.tsv`，额外数据包群系经 `intern()` 追加，
  // 使 `SectionBiomes::palette` 中的 `BiomeId` 与 `WorldgenRegistries` 的查表下标 1:1 一致。
  auto &globalBiomes = BiomeRegistry::instance();
  for (const auto &[k, _] : biomeClimates_)
    (void)globalBiomes.intern(k);
  for (const auto &[k, _] : biomeGenerations_)
    (void)globalBiomes.intern(k);
  for (const auto &[k, _] : biomeSpawns_)
    (void)globalBiomes.intern(k);
  for (const auto &[tagKey, list] : biomeTags_) {
    (void)tagKey;
    for (const std::string &b : list)
      (void)globalBiomes.intern(b);
  }

  const std::size_t totalBiomes = globalBiomes.count();
  biomeNames_.clear();
  biomeNames_.resize(totalBiomes);
  biomeIdByName_.clear();
  biomeIdByName_.reserve(totalBiomes);
  for (std::size_t i = 0; i < totalBiomes; ++i) {
    const std::string_view canonical =
        globalBiomes.name(static_cast<BiomeId>(i));
    biomeNames_[i] = canonical;
    biomeIdByName_[canonical] = static_cast<std::uint16_t>(i);
  }

  biomeClimatesById_.assign(biomeNames_.size(), nullptr);
  biomeGenerationsById_.assign(biomeNames_.size(), nullptr);
  biomeSpawnsById_.assign(biomeNames_.size(), nullptr);
  for (std::size_t i = 0; i < biomeNames_.size(); ++i) {
    biomeClimatesById_[i] = findPtrInHash(biomeClimateIdx_, biomeNames_[i]);
    biomeGenerationsById_[i] = findPtrInHash(biomeGenerationIdx_, biomeNames_[i]);
    biomeSpawnsById_[i] = findPtrInHash(biomeSpawnIdx_, biomeNames_[i]);
  }

  biomeTagStrideWords_ = (biomeNames_.size() + 63u) / 64u;
  biomeTagMasks_.clear();
  biomeTagMasks_.reserve(biomeTags_.size());
  for (const auto &[tagKey, list] : biomeTags_) {
    std::vector<std::uint64_t> mask(biomeTagStrideWords_, 0ULL);
    for (const std::string &b : list) {
      const std::uint16_t bid = findBiomeId(b);
      if (bid != kInvalidBiomeId)
        mask[static_cast<std::size_t>(bid) >> 6u] |= (1ULL << (bid & 63u));
    }
    biomeTagMasks_[std::string_view(tagKey)] = std::move(mask);
  }
}

const NoiseParameters *
WorldgenRegistries::findNoise(std::string_view id) const {
  return findPtrInHash(noiseIdx_, id);
}

const DensityNodePtr *
WorldgenRegistries::findDensityFunction(std::string_view id) const {
  return findPtrInHash(densityFunctionIdx_, id);
}

const NoiseGeneratorSettings *
WorldgenRegistries::findNoiseSettings(std::string_view id) const {
  return findPtrInHash(noiseSettingsIdx_, id);
}

const BiomeClimateProperties *
WorldgenRegistries::findBiomeClimate(std::string_view id) const {
  return findPtrInHash(biomeClimateIdx_, id);
}

const BiomeGenerationSettings *
WorldgenRegistries::findBiomeGeneration(std::string_view id) const {
  return findPtrInHash(biomeGenerationIdx_, id);
}

const ConfiguredCarver *
WorldgenRegistries::findCarver(std::string_view id) const {
  return findPtrInHash(carverIdx_, id);
}

const std::vector<std::string> *
WorldgenRegistries::findCarverTag(std::string_view tagId) const {
  if (!tagId.empty() && tagId.front() == '#')
    tagId.remove_prefix(1);
  return findPtrInHash(carverTagIdx_, tagId);
}

const std::vector<std::string> *
WorldgenRegistries::findBiomeTag(std::string_view tagId) const {
  if (!tagId.empty() && tagId.front() == '#')
    tagId.remove_prefix(1);
  return findPtrInHash(biomeTagIdx_, tagId);
}

const StructureDefinition *
WorldgenRegistries::findStructure(std::string_view id) const {
  return findPtrInHash(structureIdx_, id);
}

const StructureSetDefinition *
WorldgenRegistries::findStructureSet(std::string_view id) const {
  return findPtrInHash(structureSetIdx_, id);
}

const StructureProcessorList *
WorldgenRegistries::findProcessorList(std::string_view id) const {
  return findPtrInHash(processorListIdx_, id);
}

const StructureTemplatePool *
WorldgenRegistries::findTemplatePool(std::string_view id) const {
  return findPtrInHash(templatePoolIdx_, id);
}

const PlacedFeature *
WorldgenRegistries::findPlacedFeature(std::string_view id) const {
  return findPtrInHash(placedFeatureIdx_, id);
}

const ConfiguredFeature *
WorldgenRegistries::findConfiguredFeature(std::string_view id) const {
  return findPtrInHash(configuredFeatureIdx_, id);
}

const BiomeSpawnSettings *
WorldgenRegistries::findBiomeSpawnSettings(std::string_view id) const {
  return findPtrInHash(biomeSpawnIdx_, id);
}

const StructureSpawnSettings *
WorldgenRegistries::findStructureSpawnSettings(std::string_view id) const {
  return findPtrInHash(structureSpawnIdx_, id);
}

std::uint16_t
WorldgenRegistries::findBiomeId(std::string_view id) const noexcept {
  return lookupWithNormalizedView(
      biomeIdByName_, id,
      [](const auto &m, std::string_view key) -> std::uint16_t {
        auto it = m.find(key);
        return it == m.end() ? kInvalidBiomeId : it->second;
      });
}

const std::vector<std::uint64_t> *
WorldgenRegistries::findBiomeTagMask(std::string_view tagId) const {
  if (!tagId.empty() && tagId.front() == '#')
    tagId.remove_prefix(1);
  return lookupWithNormalizedView(
      biomeTagMasks_, tagId,
      [](const auto &m,
         std::string_view key) -> const std::vector<std::uint64_t> * {
        auto it = m.find(key);
        return it == m.end() ? nullptr : &it->second;
      });
}

bool WorldgenRegistries::buildBiomeSelectorMask(
    std::span<const std::string> selectors,
    std::vector<std::uint64_t> &outWords) const {
  outWords.assign(biomeTagStrideWords_, 0ULL);
  bool anyMatched = false;
  for (const std::string &sel : selectors) {
    if (!sel.empty() && sel.front() == '#') {
      if (const auto *mask = findBiomeTagMask(sel)) {
        for (std::size_t w = 0; w < outWords.size() && w < mask->size(); ++w) {
          outWords[w] |= (*mask)[w];
          if ((*mask)[w] != 0ULL)
            anyMatched = true;
        }
      }
    } else {
      const std::uint16_t bid = findBiomeId(sel);
      if (bid != kInvalidBiomeId) {
        const std::size_t w = static_cast<std::size_t>(bid) >> 6u;
        if (w < outWords.size()) {
          outWords[w] |= (1ULL << (bid & 63u));
          anyMatched = true;
        }
      }
    }
  }
  return anyMatched;
}

bool WorldgenRegistries::biomeMatches(
    std::string_view biomeId, std::string_view biomeOrTagSelector) const {
  const std::uint16_t bid = findBiomeId(biomeId);
  if (!biomeOrTagSelector.empty() && biomeOrTagSelector.front() == '#') {
    if (bid == kInvalidBiomeId)
      return false;
    const auto *mask = findBiomeTagMask(biomeOrTagSelector);
    return mask && biomeMatchesMask(bid, *mask);
  }
  if (bid != kInvalidBiomeId) {
    const std::uint16_t targetId = findBiomeId(biomeOrTagSelector);
    if (targetId != kInvalidBiomeId)
      return bid == targetId;
  }
  return lookupWithNormalizedView(
      biomeIdByName_, biomeId,
      [&](const auto &, std::string_view lhsNorm) {
        return lookupWithNormalizedView(
            biomeIdByName_, biomeOrTagSelector,
            [&](const auto &, std::string_view rhsNorm) {
              return lhsNorm == rhsNorm;
            });
      });
}

RandomState::~RandomState() = default;
RandomState::RandomState(RandomState &&) noexcept = default;
RandomState &RandomState::operator=(RandomState &&) noexcept = default;

RandomState RandomState::create(const NoiseGeneratorSettings &settings,
                                const WorldgenRegistries &registries,
                                std::int64_t seed) {
  return RandomState(settings, registries, seed);
}

struct RandomState::CacheMutexes {
  static constexpr unsigned kPrelimAxisBits = 9u;
  static constexpr std::size_t kPrelimSlotCount =
      std::size_t{1} << (2u * kPrelimAxisBits);
  static constexpr int kPrelimAxisMask = (1 << kPrelimAxisBits) - 1;
  static constexpr unsigned kPrelimCoordBits = 24u;
  static constexpr unsigned kPrelimLevelBits = 15u;
  static constexpr std::uint64_t kPrelimCoordMask =
      (1ULL << kPrelimCoordBits) - 1ULL;
  static constexpr std::uint64_t kPrelimLevelMask =
      (1ULL << kPrelimLevelBits) - 1ULL;
  static constexpr std::uint64_t kPrelimValidBit = 1ULL << 63u;
  static constexpr int kPrelimCoordMin = -(1 << (kPrelimCoordBits - 1));
  static constexpr int kPrelimCoordMax = (1 << (kPrelimCoordBits - 1)) - 1;
  static constexpr int kPrelimLevelMin = -(1 << (kPrelimLevelBits - 1));
  static constexpr int kPrelimLevelMax = (1 << (kPrelimLevelBits - 1)) - 1;

  static constexpr std::size_t kCornerShardCount = 64;
  static constexpr std::size_t kCornerMaxValuesPerShard =
      (4u * 1024u * 1024u) / kCornerShardCount;

  struct CornerKeyHash {
    std::uint64_t operator()(const RandomState::CornerColumnKey &k) const noexcept {
      std::uint64_t h =
          (static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.cellX)) << 32) |
          static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.cellZ));
      h ^= static_cast<std::uint64_t>(static_cast<std::uint16_t>(k.cellNoiseMinY)) *
           0x9e3779b97f4a7c15ULL;
      h ^= (static_cast<std::uint64_t>(k.cellCountY) << 32) |
           (static_cast<std::uint64_t>(k.interpCount) << 16) |
           (static_cast<std::uint64_t>(k.cellWidth) << 8) |
           static_cast<std::uint64_t>(k.cellHeight);
      h ^= h >> 33;
      h *= 0xff51afd7ed558ccdULL;
      h ^= h >> 33;
      return h;
    }
  };

  struct StoredCornerColumn {
    std::vector<double> values;
    std::uint8_t remaining = 0;
  };

  struct alignas(64) CornerShard {
    std::mutex mutex;
    FlatHashMap<RandomState::CornerColumnKey, StoredCornerColumn, CornerKeyHash>
        columns;
    std::size_t storedValues = 0;
  };

  std::mutex surfaceMutex;
  std::mutex noiseMutex;
  std::mutex randomMutex;
  std::once_flag prelimInitFlag;
  std::unique_ptr<std::atomic<std::uint64_t>[]> prelimSlots;
  std::array<CornerShard, kCornerShardCount> cornerShards;

  std::atomic<std::uint64_t> *ensurePrelimSlots() {
    std::call_once(prelimInitFlag, [this]() {
      prelimSlots =
          std::make_unique<std::atomic<std::uint64_t>[]>(kPrelimSlotCount);
      for (std::size_t i = 0; i < kPrelimSlotCount; ++i)
        prelimSlots[i].store(0ULL, std::memory_order_relaxed);
    });
    return prelimSlots.get();
  }
};

namespace {

bool isPreliminarySurfaceNodePure(const DensityNode *node,
                                  std::vector<const DensityNode *> &visited) {
  if (!node)
    return true;
  for (const DensityNode *seen : visited) {
    if (seen == node)
      return true;
  }
  visited.push_back(node);
  switch (node->kind) {
  case DensityNodeKind::Beardifier:
  case DensityNodeKind::BlendAlpha:
  case DensityNodeKind::BlendOffset:
  case DensityNodeKind::BlendDensity:
  case DensityNodeKind::Custom:
    return false;
  case DensityNodeKind::Marker:
    if (node->markerKind == MarkerKind::Interpolated ||
        node->markerKind == MarkerKind::CacheAllInCell) {
      return false;
    }
    return isPreliminarySurfaceNodePure(node->arg1.get(), visited);
  case DensityNodeKind::Spline: {
    bool ok = true;
    auto checkSpline = [&](auto &self, const CubicSpline *sp) -> void {
      if (!sp || !ok)
        return;
      if (!sp->isConstant()) {
        if (!isPreliminarySurfaceNodePure(sp->coordinate().get(), visited)) {
          ok = false;
          return;
        }
        for (const auto &v : sp->values())
          self(self, v.get());
      }
    };
    checkSpline(checkSpline, node->spline.get());
    return ok;
  }
  default:
    return isPreliminarySurfaceNodePure(node->arg1.get(), visited) &&
           isPreliminarySurfaceNodePure(node->arg2.get(), visited) &&
           isPreliminarySurfaceNodePure(node->arg3.get(), visited);
  }
}

bool isInterpolatedInnerPure(const DensityNode *node,
                             std::vector<const DensityNode *> &visited) {
  if (!node)
    return true;
  for (const DensityNode *seen : visited) {
    if (seen == node)
      return true;
  }
  visited.push_back(node);
  switch (node->kind) {
  case DensityNodeKind::Beardifier:
  case DensityNodeKind::Custom:
    return false;
  case DensityNodeKind::Marker:
    if (node->markerKind == MarkerKind::Interpolated ||
        node->markerKind == MarkerKind::CacheAllInCell) {
      return false;
    }
    return isInterpolatedInnerPure(node->arg1.get(), visited);
  case DensityNodeKind::Spline: {
    bool ok = true;
    auto checkSpline = [&](auto &self, const CubicSpline *sp) -> void {
      if (!sp || !ok)
        return;
      if (!sp->isConstant()) {
        if (!isInterpolatedInnerPure(sp->coordinate().get(), visited)) {
          ok = false;
          return;
        }
        for (const auto &v : sp->values())
          self(self, v.get());
      }
    };
    checkSpline(checkSpline, node->spline.get());
    return ok;
  }
  default:
    return isInterpolatedInnerPure(node->arg1.get(), visited) &&
           isInterpolatedInnerPure(node->arg2.get(), visited) &&
           isInterpolatedInnerPure(node->arg3.get(), visited);
  }
}

bool checkRouterInterpolatorsPure(const DensityNode *node,
                                  std::vector<const DensityNode *> &visited) {
  if (!node)
    return true;
  for (const DensityNode *seen : visited) {
    if (seen == node)
      return true;
  }
  visited.push_back(node);
  if (node->kind == DensityNodeKind::Marker &&
      node->markerKind == MarkerKind::Interpolated) {
    std::vector<const DensityNode *> innerVisited;
    innerVisited.reserve(64);
    return isInterpolatedInnerPure(node->arg1.get(), innerVisited);
  }
  if (node->kind == DensityNodeKind::Spline && node->spline) {
    bool ok = true;
    auto checkSpline = [&](auto &self, const CubicSpline *sp) -> void {
      if (!sp || !ok)
        return;
      if (!sp->isConstant()) {
        if (!checkRouterInterpolatorsPure(sp->coordinate().get(), visited)) {
          ok = false;
          return;
        }
        for (const auto &v : sp->values())
          self(self, v.get());
      }
    };
    checkSpline(checkSpline, node->spline.get());
    return ok;
  }
  return checkRouterInterpolatorsPure(node->arg1.get(), visited) &&
         checkRouterInterpolatorsPure(node->arg2.get(), visited) &&
         checkRouterInterpolatorsPure(node->arg3.get(), visited);
}

} // namespace

bool RandomState::tryGetPreliminarySurface(int quartX, int quartZ,
                                           int &outLevel) const noexcept {
  if (!preliminarySurfacePure_ || !cacheMutexes_)
    return false;
  if (quartX < CacheMutexes::kPrelimCoordMin ||
      quartX > CacheMutexes::kPrelimCoordMax ||
      quartZ < CacheMutexes::kPrelimCoordMin ||
      quartZ > CacheMutexes::kPrelimCoordMax) {
    return false;
  }
  const std::atomic<std::uint64_t> *slots = cacheMutexes_->ensurePrelimSlots();
  const std::uint64_t tag =
      CacheMutexes::kPrelimValidBit |
      ((static_cast<std::uint64_t>(quartX) & CacheMutexes::kPrelimCoordMask)
       << (CacheMutexes::kPrelimCoordBits + CacheMutexes::kPrelimLevelBits)) |
      ((static_cast<std::uint64_t>(quartZ) & CacheMutexes::kPrelimCoordMask)
       << CacheMutexes::kPrelimLevelBits);
  const std::size_t idx = static_cast<std::size_t>(
      ((quartX & CacheMutexes::kPrelimAxisMask)
       << CacheMutexes::kPrelimAxisBits) |
      (quartZ & CacheMutexes::kPrelimAxisMask));
  const std::uint64_t packed = slots[idx].load(std::memory_order_relaxed);
  if ((packed & ~CacheMutexes::kPrelimLevelMask) != tag)
    return false;
  const std::uint32_t raw =
      static_cast<std::uint32_t>(packed & CacheMutexes::kPrelimLevelMask);
  outLevel = static_cast<std::int32_t>(raw << (32u - CacheMutexes::kPrelimLevelBits)) >>
             (32u - CacheMutexes::kPrelimLevelBits);
  return true;
}

void RandomState::putPreliminarySurface(int quartX, int quartZ,
                                        int level) const noexcept {
  if (!preliminarySurfacePure_ || !cacheMutexes_)
    return;
  if (quartX < CacheMutexes::kPrelimCoordMin ||
      quartX > CacheMutexes::kPrelimCoordMax ||
      quartZ < CacheMutexes::kPrelimCoordMin ||
      quartZ > CacheMutexes::kPrelimCoordMax ||
      level < CacheMutexes::kPrelimLevelMin ||
      level > CacheMutexes::kPrelimLevelMax) {
    return;
  }
  std::atomic<std::uint64_t> *slots = cacheMutexes_->ensurePrelimSlots();
  const std::uint64_t tag =
      CacheMutexes::kPrelimValidBit |
      ((static_cast<std::uint64_t>(quartX) & CacheMutexes::kPrelimCoordMask)
       << (CacheMutexes::kPrelimCoordBits + CacheMutexes::kPrelimLevelBits)) |
      ((static_cast<std::uint64_t>(quartZ) & CacheMutexes::kPrelimCoordMask)
       << CacheMutexes::kPrelimLevelBits);
  const std::size_t idx = static_cast<std::size_t>(
      ((quartX & CacheMutexes::kPrelimAxisMask)
       << CacheMutexes::kPrelimAxisBits) |
      (quartZ & CacheMutexes::kPrelimAxisMask));
  slots[idx].store(
      tag | (static_cast<std::uint64_t>(level) & CacheMutexes::kPrelimLevelMask),
      std::memory_order_relaxed);
}

bool RandomState::tryConsumeCornerColumn(const CornerColumnKey &key,
                                         std::span<double> outValues) const {
  if (!interpolatedSubtreesPure_ || !cacheMutexes_)
    return false;
  const std::size_t shardIdx =
      static_cast<std::size_t>(CacheMutexes::CornerKeyHash{}(key)) &
      (CacheMutexes::kCornerShardCount - 1u);
  auto &shard = cacheMutexes_->cornerShards[shardIdx];
  std::lock_guard<std::mutex> lock(shard.mutex);
  auto it = shard.columns.find(key);
  if (it == shard.columns.end() || it->second.values.size() != outValues.size())
    return false;
  std::copy_n(it->second.values.data(), outValues.size(), outValues.data());
  if (it->second.remaining <= 1) {
    shard.storedValues -= it->second.values.size();
    shard.columns.erase(it);
  } else {
    --it->second.remaining;
  }
  return true;
}

void RandomState::produceCornerColumn(const CornerColumnKey &key,
                                      std::uint8_t users,
                                      std::span<const double> values) const {
  if (!interpolatedSubtreesPure_ || !cacheMutexes_ || users <= 1)
    return;
  const std::size_t shardIdx =
      static_cast<std::size_t>(CacheMutexes::CornerKeyHash{}(key)) &
      (CacheMutexes::kCornerShardCount - 1u);
  auto &shard = cacheMutexes_->cornerShards[shardIdx];
  std::lock_guard<std::mutex> lock(shard.mutex);
  if (auto it = shard.columns.find(key); it != shard.columns.end()) {
    if (it->second.remaining <= 1) {
      shard.storedValues -= it->second.values.size();
      shard.columns.erase(it);
    } else {
      --it->second.remaining;
    }
    return;
  }
  if (shard.storedValues + values.size() >
      CacheMutexes::kCornerMaxValuesPerShard) {
    shard.columns.clear();
    shard.storedValues = 0;
  }
  CacheMutexes::StoredCornerColumn col;
  col.values.assign(values.begin(), values.end());
  col.remaining = static_cast<std::uint8_t>(users - 1);
  shard.storedValues += col.values.size();
  shard.columns.emplace(key, std::move(col));
}

SurfaceSystem &
RandomState::surfaceSystem(const NoiseGeneratorSettings &settings) {
  std::lock_guard<std::mutex> lock(cacheMutexes_->surfaceMutex);
  if (!surfaceSystem_) {
    const BlockState defBlock =
        settings.defaultBlockState.id() != 0 ||
                settings.defaultBlockName == "minecraft:air"
            ? settings.defaultBlockState
            : Blocks::STONE.defaultState();
    surfaceSystem_ = std::make_unique<SurfaceSystem>(
        *this, defBlock, settings.seaLevel, random_);
  }
  return *surfaceSystem_;
}

RandomState::RandomState(const NoiseGeneratorSettings &settings,
                         const WorldgenRegistries &registries,
                         std::int64_t seed)
    : seed_(seed), registries_(&registries),
      cacheMutexes_(std::make_unique<CacheMutexes>()) {
  if (settings.legacyRandomSource) {
    LegacyRandomSource base(seed);
    random_ = base.forkPositional();
  } else {
    XoroshiroRandomSource base(seed);
    random_ = base.forkPositional();
  }
  aquiferRandom_ = random_.fromHashOf("minecraft:aquifer").forkPositional();
  oreRandom_ = random_.fromHashOf("minecraft:ore").forkPositional();

  const bool useLegacyInit = settings.legacyRandomSource;

  auto wireNoise = [&](const NoiseHolder &nh) -> NoiseHolder {
    if (nh.noiseId == "minecraft:nether/temperature") {
      const NoiseParameters *p = registries_->findNoise(nh.noiseId);
      if (!p)
        throw std::runtime_error("Missing NoiseParameters: " + nh.noiseId);
      LegacyRandomSource lr(seed_);
      return NoiseHolder{nh.noiseId, std::make_shared<NormalNoise>(
                                         NormalNoise::createLegacyNetherBiome(
                                             lr, *p))};
    }
    if (nh.noiseId == "minecraft:nether/vegetation") {
      const NoiseParameters *p = registries_->findNoise(nh.noiseId);
      if (!p)
        throw std::runtime_error("Missing NoiseParameters: " + nh.noiseId);
      LegacyRandomSource lr(seed_ + 1);
      return NoiseHolder{nh.noiseId, std::make_shared<NormalNoise>(
                                         NormalNoise::createLegacyNetherBiome(
                                             lr, *p))};
    }
    return NoiseHolder{nh.noiseId, getOrCreateNoise(nh.noiseId)};
  };

  auto wireNode = [&](const DensityNodePtr &node) -> DensityNodePtr {
    if (!node)
      return nullptr;
    if (node->kind == DensityNodeKind::OldBlendedNoise) {
      AnyRandomSource terrainRng =
          useLegacyInit ? AnyRandomSource::legacy(seed_)
                        : random_.fromHashOf("minecraft:terrain");
      auto bn = std::make_shared<BlendedNoise>(
          terrainRng, node->xzScale, node->yScale, node->xzFactor,
          node->yFactor, node->smearScaleMultiplier);
      return density_functions::oldBlendedNoise(
          node->xzScale, node->yScale, node->xzFactor, node->yFactor,
          node->smearScaleMultiplier, std::move(bn));
    }
    if (node->kind == DensityNodeKind::EndIslands) {
      return density_functions::endIslands(seed_);
    }
    return node;
  };

  router_ = settings.noiseRouter.mapAll(wireNode, wireNoise);
  {
    std::vector<const DensityNode *> visited;
    visited.reserve(64);
    preliminarySurfacePure_ = isPreliminarySurfaceNodePure(
        router_.preliminarySurfaceLevel.get(), visited);

    visited.clear();
    interpolatedSubtreesPure_ =
        checkRouterInterpolatorsPure(router_.finalDensity.get(), visited) &&
        checkRouterInterpolatorsPure(router_.barrierNoise.get(), visited) &&
        checkRouterInterpolatorsPure(
            router_.fluidLevelFloodednessNoise.get(), visited) &&
        checkRouterInterpolatorsPure(router_.fluidLevelSpreadNoise.get(),
                                     visited) &&
        checkRouterInterpolatorsPure(router_.lavaNoise.get(), visited) &&
        checkRouterInterpolatorsPure(router_.erosion.get(), visited) &&
        checkRouterInterpolatorsPure(router_.depth.get(), visited) &&
        checkRouterInterpolatorsPure(router_.preliminarySurfaceLevel.get(),
                                     visited) &&
        checkRouterInterpolatorsPure(router_.veinToggle.get(), visited) &&
        checkRouterInterpolatorsPure(router_.veinRidged.get(), visited) &&
        checkRouterInterpolatorsPure(router_.veinGap.get(), visited);
  }

  auto stripMarkers = [](const DensityNodePtr &node) -> DensityNodePtr {
    if (node && node->kind == DensityNodeKind::Marker)
      return node->arg1;
    return node;
  };
  sampler_ = ClimateSampler{
      .temperature = density_functions::mapAll(router_.temperature, stripMarkers),
      .humidity = density_functions::mapAll(router_.vegetation, stripMarkers),
      .continentalness =
          density_functions::mapAll(router_.continents, stripMarkers),
      .erosion = density_functions::mapAll(router_.erosion, stripMarkers),
      .depth = density_functions::mapAll(router_.depth, stripMarkers),
      .weirdness = density_functions::mapAll(router_.ridges, stripMarkers),
      .spawnTarget = settings.spawnTarget,
  };
  sampler_.computeYDependentMask();
  const std::array<DensityNodePtr, 6> climateRoots{
      sampler_.temperature,     sampler_.humidity, sampler_.continentalness,
      sampler_.erosion,         sampler_.depth,    sampler_.weirdness};
  sampler_.flat = FlatDensityFunction::compile(climateRoots);
}

std::shared_ptr<const NormalNoise>
RandomState::getOrCreateNoise(std::string_view noiseId) {
  std::lock_guard<std::mutex> lock(cacheMutexes_->noiseMutex);
  std::shared_ptr<const NormalNoise> hit;
  std::string normKey;
  lookupWithNormalizedView(noiseInstances_, noiseId,
                           [&](const auto &m, std::string_view key) {
                             if (auto it = m.find(key); it != m.end()) {
                               hit = it->second;
                             } else {
                               normKey = std::string(key);
                             }
                             return 0;
                           });
  if (hit)
    return hit;
  const NoiseParameters *params = registries_->findNoise(normKey);
  if (!params)
    throw std::runtime_error("Missing NoiseParameters: " + normKey);
  AnyRandomSource rng = random_.fromHashOf(normKey);
  auto instance =
      std::make_shared<NormalNoise>(NormalNoise::create(rng, *params));
  noiseInstances_[normKey] = instance;
  return instance;
}

PositionalRandomFactory
RandomState::getOrCreateRandomFactory(std::string_view name) {
  std::lock_guard<std::mutex> lock(cacheMutexes_->randomMutex);
  std::optional<PositionalRandomFactory> hit;
  std::string normKey;
  lookupWithNormalizedView(positionalRandoms_, name,
                           [&](const auto &m, std::string_view key) {
                             if (auto it = m.find(key); it != m.end()) {
                               hit = it->second;
                             } else {
                               normKey = std::string(key);
                             }
                             return 0;
                           });
  if (hit)
    return *hit;
  PositionalRandomFactory factory =
      random_.fromHashOf(normKey).forkPositional();
  positionalRandoms_[normKey] = factory;
  return factory;
}

} // namespace tuff::worldgen
