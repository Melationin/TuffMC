#include "tuff/world/levelgen/jigsaw.hpp"

#include "tuff/core/json.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/noise_chunk.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/structure_pieces_common.hpp"
#include "tuff/world/levelgen/structures/dungeon_structures.hpp"
#include "tuff/world/levelgen/structures/mansion_endcity_structures.hpp"
#include "tuff/world/levelgen/structures/monument_structure.hpp"
#include "tuff/world/levelgen/structures/surface_structures.hpp"
#include "tuff/world/levelgen/surface_rules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <numeric>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

namespace tuff::worldgen {
namespace {

std::string normId(std::string_view id) {
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

std::string stripNamespace(std::string_view id) {
  const auto colon = id.find(':');
  return std::string(colon == std::string_view::npos ? id
                                                     : id.substr(colon + 1));
}

JsonVal asObj(JsonVal v, std::string_view ctx) {
  if (!v.isObject())
    throw std::runtime_error("Expected object in " + std::string(ctx));
  return v;
}

JsonVal req(JsonVal obj, const char *key, std::string_view ctx) {
  JsonVal val = obj[key];
  if (!val)
    throw std::runtime_error("Missing '" + std::string(key) + "' in " +
                             std::string(ctx));
  return val;
}

std::string asStr(JsonVal v, std::string_view ctx) {
  if (!v.isString())
    throw std::runtime_error("Expected string in " + std::string(ctx));
  return v.asString();
}

double asNum(JsonVal v, std::string_view ctx) {
  if (!v.isNumber())
    throw std::runtime_error("Expected number in " + std::string(ctx));
  return v.asDouble();
}

int asInt(JsonVal v, std::string_view ctx) {
  return static_cast<int>(asNum(v, ctx));
}

namespace {

// 结构模板变换的公共实现位于 `src/world/block/block_transform.cpp`；
// 此处仅保留 jigsaw 内部使用的薄适配层，行为与原匿名命名空间实现完全一致。
BlockState rotateSingleState(BlockState state, Rotation rot) {
  return blockTransformRotate(state, rot);
}

BlockState transformBlockState(BlockState state, Mirror mirror, Rotation rot) {
  return blockTransformApply(state, mirror, rot);
}

void parseFrontAndTop(std::string_view orientation, Direction &front,
                      Direction &top) noexcept {
  const auto sep = orientation.find('_');
  if (sep == std::string_view::npos) {
    front = Direction::North;
    top = Direction::Up;
    return;
  }
  front = directionFromString(orientation.substr(0, sep));
  top = directionFromString(orientation.substr(sep + 1));
}

} // namespace

void jigsawOrientation(const BlockState &state, Direction &front,
                       Direction &top) noexcept {
  parseFrontAndTop(state.getView("orientation", "north_up"), front, top);
}

bool jigsawCanAttach(const JigsawBlockInfo &source,
                     const JigsawBlockInfo &target) noexcept {
  return source.front == opposite(target.front) &&
         (source.rollable || source.top == target.top) &&
         source.target == target.name;
}

std::array<Rotation, 4> shuffledRotations(RandomSource &rng) {
  std::array<Rotation, 4> rots = {Rotation::None, Rotation::Clockwise90,
                                  Rotation::Clockwise180,
                                  Rotation::Counterclockwise90};
  for (int i = 3; i > 0; --i) {
    const int j = rng.nextInt(i + 1);
    std::swap(rots[static_cast<std::size_t>(i)],
              rots[static_cast<std::size_t>(j)]);
  }
  return rots;
}

template <class T> void javaShuffle(std::vector<T> &vec, RandomSource &rng) {
  for (int i = static_cast<int>(vec.size()); i > 1; --i) {
    const int j = rng.nextInt(i);
    std::swap(vec[static_cast<std::size_t>(i - 1)],
              vec[static_cast<std::size_t>(j)]);
  }
}

RulePredicate parseRulePredicate(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  RulePredicate pred;
  const std::string type =
      normId(asStr(req(obj, "predicate_type", ctx), ctx));
  if (type == "minecraft:always_true") {
    pred.kind = RulePredicate::Kind::AlwaysTrue;
  } else if (type == "minecraft:block_match") {
    pred.kind = RulePredicate::Kind::BlockMatch;
    pred.blockOrTag = normId(asStr(req(obj, "block", ctx), ctx));
  } else if (type == "minecraft:blockstate_match" ||
             type == "minecraft:block_state_match") {
    pred.kind = RulePredicate::Kind::BlockStateMatch;
    pred.matchState = parseBlockStateJson(req(obj, "block_state", ctx), ctx);
  } else if (type == "minecraft:tag_match") {
    pred.kind = RulePredicate::Kind::TagMatch;
    pred.blockOrTag = normId(asStr(req(obj, "tag", ctx), ctx));
  } else if (type == "minecraft:random_block_match") {
    pred.kind = RulePredicate::Kind::RandomBlockMatch;
    pred.blockOrTag = normId(asStr(req(obj, "block", ctx), ctx));
    pred.probability = static_cast<float>(asNum(req(obj, "probability", ctx), ctx));
  } else if (type == "minecraft:random_blockstate_match" ||
             type == "minecraft:random_block_state_match") {
    pred.kind = RulePredicate::Kind::RandomBlockStateMatch;
    pred.matchState = parseBlockStateJson(req(obj, "block_state", ctx), ctx);
    pred.probability = static_cast<float>(asNum(req(obj, "probability", ctx), ctx));
  } else {
    pred.kind = RulePredicate::Kind::AlwaysTrue;
  }
  pred.prepare();
  return pred;
}

PosRulePredicate parsePosRulePredicate(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  PosRulePredicate pred;
  const std::string type =
      normId(asStr(req(obj, "predicate_type", ctx), ctx));
  auto readOptFloat = [&](const char *key, float defVal) {
    JsonVal x = obj[key];
    return (x && x.isNumber()) ? static_cast<float>(x.asDouble()) : defVal;
  };
  auto readOptInt = [&](const char *key, int defVal) {
    JsonVal x = obj[key];
    return (x && x.isNumber()) ? static_cast<int>(x.asDouble()) : defVal;
  };
  if (type == "minecraft:linear_pos") {
    pred.kind = PosRulePredicate::Kind::LinearPos;
    pred.minChance = readOptFloat("min_chance", 0.0f);
    pred.maxChance = readOptFloat("max_chance", 0.0f);
    pred.minDist = readOptInt("min_dist", 0);
    pred.maxDist = readOptInt("max_dist", 0);
  } else if (type == "minecraft:axis_aligned_linear_pos") {
    pred.kind = PosRulePredicate::Kind::AxisAlignedLinearPos;
    pred.minChance = readOptFloat("min_chance", 0.0f);
    pred.maxChance = readOptFloat("max_chance", 0.0f);
    pred.minDist = readOptInt("min_dist", 0);
    pred.maxDist = readOptInt("max_dist", 0);
    if (JsonVal axVal = obj["axis"]; axVal && axVal.isString()) {
      const std::string_view ax = axVal.asStringView();
      if (ax == "x" || ax == "X")
        pred.axis = 0;
      else if (ax == "z" || ax == "Z")
        pred.axis = 2;
      else
        pred.axis = 1;
    }
  } else {
    pred.kind = PosRulePredicate::Kind::AlwaysTrue;
  }
  return pred;
}

nbt::Tag jsonToNbtTag(JsonVal v) {
  if (v.isBool())
    return nbt::Tag::makeByte(v.asBool() ? 1 : 0);
  if (v.isNumber()) {
    const double d = v.asDouble();
    const double tr = std::trunc(d);
    if (d == tr && d >= static_cast<double>(std::numeric_limits<std::int32_t>::min()) &&
        d <= static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
      return nbt::Tag::makeInt(static_cast<std::int32_t>(d));
    }
    return nbt::Tag::makeDouble(d);
  }
  if (v.isString())
    return nbt::Tag::makeString(v.asString());
  if (v.isArray()) {
    if (v.empty())
      return nbt::Tag::makeList(0);
    std::vector<nbt::Tag> items;
    items.reserve(v.size());
    for (JsonVal e : v.items())
      items.push_back(jsonToNbtTag(e));
    const std::uint8_t elemType = items.front().type();
    return nbt::Tag::makeList(elemType, std::move(items));
  }
  if (v.isObject()) {
    nbt::Tag c = nbt::Tag::makeCompound();
    for (const auto &[k, val] : v.entries())
      c.put(std::string(k), jsonToNbtTag(val));
    return c;
  }
  return nbt::Tag::makeCompound();
}

BlockEntityModifier parseBlockEntityModifier(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  BlockEntityModifier mod;
  const std::string type = normId(asStr(req(obj, "type", ctx), ctx));
  if (type == "minecraft:clear") {
    mod.kind = BlockEntityModifier::Kind::Clear;
  } else if (type == "minecraft:append_loot") {
    mod.kind = BlockEntityModifier::Kind::AppendLoot;
    mod.lootTable = normId(asStr(req(obj, "loot_table", ctx), ctx));
  } else if (type == "minecraft:append_static") {
    mod.kind = BlockEntityModifier::Kind::AppendStatic;
    if (JsonVal dataVal = obj["data"])
      mod.staticData = jsonToNbtTag(dataVal);
  } else {
    mod.kind = BlockEntityModifier::Kind::Passthrough;
  }
  return mod;
}

StructureProcessor parseSingleProcessor(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  StructureProcessor proc;
  const std::string type =
      normId(asStr(req(obj, "processor_type", ctx), ctx));
  if (type == "minecraft:rule") {
    proc.kind = StructureProcessor::Kind::Rule;
    for (JsonVal r : req(obj, "rules", ctx).items()) {
      const JsonVal ro = asObj(r, ctx);
      ProcessorRule rule;
      rule.inputPredicate =
          parseRulePredicate(req(ro, "input_predicate", ctx), ctx);
      rule.locationPredicate =
          parseRulePredicate(req(ro, "location_predicate", ctx), ctx);
      if (JsonVal pp = ro["position_predicate"]) {
        rule.positionPredicate = parsePosRulePredicate(pp, ctx);
      }
      rule.outputState =
          parseBlockStateJson(req(ro, "output_state", ctx), ctx);
      if (JsonVal bem = ro["block_entity_modifier"]) {
        rule.blockEntityModifier = parseBlockEntityModifier(bem, ctx);
      }
      proc.rules.push_back(std::move(rule));
    }
  } else if (type == "minecraft:block_rot") {
    proc.kind = StructureProcessor::Kind::BlockRot;
    if (JsonVal x = obj["integrity"])
      proc.integrity = static_cast<float>(asNum(x, ctx));
    if (JsonVal x = obj["rottable_blocks"]; x && x.isString()) {
      proc.rotTag = x.asString();
    }
  } else if (type == "minecraft:protected_blocks") {
    proc.kind = StructureProcessor::Kind::ProtectedBlocks;
    if (JsonVal x = obj["value"]; x && x.isString()) {
      proc.protectedTag = x.asString();
    }
  } else if (type == "minecraft:capped") {
    proc.kind = StructureProcessor::Kind::Capped;
    const IntProvider lim = parseIntProviderJson(req(obj, "limit", ctx), ctx);
    proc.capLimitProvider = lim;
    proc.hasCapLimitProvider = true;
    proc.capLimit = lim.maxInclusive;
    proc.delegate.push_back(
        parseSingleProcessor(req(obj, "delegate", ctx), ctx));
  } else if (type == "minecraft:blackstone_replace") {
    proc.kind = StructureProcessor::Kind::BlackstoneReplace;
  } else if (type == "minecraft:lava_submerged_block") {
    proc.kind = StructureProcessor::Kind::LavaSubmerged;
  } else if (type == "minecraft:block_age") {
    proc.kind = StructureProcessor::Kind::BlockAge;
    if (JsonVal x = obj["mossiness"])
      proc.mossiness = static_cast<float>(asNum(x, ctx));
  } else {
    proc.kind = StructureProcessor::Kind::Nop;
  }
  return proc;
}

StructurePoolElement parsePoolElement(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  StructurePoolElement el;
  const std::string type = normId(asStr(req(obj, "element_type", ctx), ctx));
  if (JsonVal x = obj["projection"]; x && x.isString()) {
    el.projectionRigid = (x.asStringView() != "terrain_matching");
  }
  if (type == "minecraft:empty_pool_element") {
    el.kind = StructurePoolElement::Kind::Empty;
  } else if (type == "minecraft:single_pool_element" ||
             type == "minecraft:legacy_single_pool_element") {
    el.kind = (type == "minecraft:legacy_single_pool_element")
                  ? StructurePoolElement::Kind::LegacySingle
                  : StructurePoolElement::Kind::Single;
    el.location = normId(asStr(req(obj, "location", ctx), ctx));
    if (JsonVal pv = obj["processors"]) {
      if (pv.isString()) {
        el.processorListId = normId(pv.asStringView());
      } else if (pv.isObject()) {
        const auto pl = parseProcessorListJson(pv, ctx);
        el.inlineProcessors = pl.processors;
      } else if (pv.isArray()) {
        for (JsonVal p : pv.items())
          el.inlineProcessors.push_back(parseSingleProcessor(p, ctx));
      }
    }
    if (JsonVal x = obj["override_liquid_settings"]; x && x.isString()) {
      const std::string_view ls = x.asStringView();
      if (ls == "ignore_waterlogging")
        el.overrideLiquidSettings = LiquidSettings::IgnoreWaterlogging;
      else if (ls == "apply_waterlogging")
        el.overrideLiquidSettings = LiquidSettings::ApplyWaterlogging;
    }
  } else if (type == "minecraft:list_pool_element") {
    el.kind = StructurePoolElement::Kind::List;
    if (JsonVal elems = obj["elements"]; elems && elems.isArray()) {
      for (JsonVal c : elems.items()) {
        el.children.push_back(parsePoolElement(c, ctx));
      }
    }
  } else if (type == "minecraft:feature_pool_element") {
    el.kind = StructurePoolElement::Kind::Feature;
    if (JsonVal x = obj["feature"]; x && x.isString()) {
      el.location = normId(x.asStringView());
    }
  }
  return el;
}

// 解析带属性的方块状态字符串（等价于 26.1 BlockStateParser.parseForBlock(..., true)）：
// 例如 jigsaw 的 final_state 可能是
// "minecraft:oak_stairs[facing=east,half=bottom,shape=straight,waterlogged=false]"。
// 遇到未知方块、未闭合括号、未知属性名、非法属性值或非法尾随字符时返回 `std::nullopt`，
// 供 `JigsawReplacementProcessor` 对齐原版丢弃该方块而不覆盖地形。
std::optional<BlockState> tryParseBlockStateString(std::string_view text) {
  const auto trimWs = [](std::string_view value) {
    while (!value.empty() &&
           (value.front() == ' ' || value.front() == '\t' ||
            value.front() == '\r' || value.front() == '\n'))
      value.remove_prefix(1);
    while (!value.empty() &&
           (value.back() == ' ' || value.back() == '\t' ||
            value.back() == '\r' || value.back() == '\n'))
      value.remove_suffix(1);
    return value;
  };

  text = trimWs(text);
  if (text.empty())
    return std::nullopt;

  const std::size_t bracket = text.find('[');
  const std::size_t brace = text.find('{');
  const std::size_t nameEnd = std::min(bracket, brace);
  const std::string_view rawName =
      nameEnd == std::string_view::npos ? text : text.substr(0, nameEnd);
  if (rawName.empty())
    return std::nullopt;
  for (char ch : rawName) {
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ']' ||
        ch == '}') {
      return std::nullopt;
    }
  }

  const Block *block = findBlockByName(normId(rawName));
  if (!block || !block->supported())
    return std::nullopt;

  const StateDefinition &def = block->stateDefinition();
  std::uint32_t variant = def.defaultVariant();
  std::size_t cursor =
      nameEnd == std::string_view::npos ? text.size() : nameEnd;

  if (cursor < text.size() && text[cursor] == '[') {
    const std::size_t close = text.find(']', cursor + 1);
    if (close == std::string_view::npos)
      return std::nullopt;
    const std::string_view propsView =
        trimWs(text.substr(cursor + 1, close - (cursor + 1)));
    if (!propsView.empty()) {
      std::size_t pos = 0;
      while (pos < propsView.size()) {
        const std::size_t comma = propsView.find(',', pos);
        const std::size_t end =
            comma == std::string_view::npos ? propsView.size() : comma;
        const std::string_view entry = trimWs(propsView.substr(pos, end - pos));
        const std::size_t eq = entry.find('=');
        if (eq == std::string_view::npos)
          return std::nullopt;
        const std::string_view key = trimWs(entry.substr(0, eq));
        const std::string_view val = trimWs(entry.substr(eq + 1));
        if (key.empty() || val.empty())
          return std::nullopt;
        std::uint32_t nextVariant = 0;
        if (!def.with(variant, key, val, nextVariant))
          return std::nullopt;
        variant = nextVariant;
        if (comma == std::string_view::npos)
          break;
        pos = comma + 1;
        if (pos >= propsView.size())
          return std::nullopt;
      }
    }
    cursor = close + 1;
  }

  if (cursor < text.size()) {
    const std::string_view rest = trimWs(text.substr(cursor));
    if (!rest.empty()) {
      if (rest.front() != '{' || rest.back() != '}')
        return std::nullopt;
      int depth = 0;
      bool inQuote = false;
      char quoteCh = '\0';
      bool escape = false;
      for (std::size_t i = 0; i < rest.size(); ++i) {
        const char ch = rest[i];
        if (inQuote) {
          if (escape) {
            escape = false;
          } else if (ch == '\\') {
            escape = true;
          } else if (ch == quoteCh) {
            inQuote = false;
          }
          continue;
        }
        if (ch == '"' || ch == '\'') {
          inQuote = true;
          quoteCh = ch;
        } else if (ch == '{') {
          ++depth;
        } else if (ch == '}') {
          --depth;
          if (depth < 0)
            return std::nullopt;
          if (depth == 0 && i + 1 != rest.size())
            return std::nullopt;
        }
      }
      if (depth != 0 || inQuote)
        return std::nullopt;
    }
  }

  return BlockState::fromId(block->firstState() + variant);
}

BlockState readBlockStateFromNbt(const nbt::Tag &tag) {
  const nbt::Tag *nameTag = tag.get("Name");
  const std::string name =
      nameTag ? normId(nameTag->asStringView()) : std::string("minecraft:air");
  const nbt::Tag *propsTag = tag.get("Properties");
  if (!propsTag || !propsTag->isCompound() || propsTag->asCompound().empty()) {
    return defaultState(name);
  }
  std::map<std::string, std::string> props;
  for (const auto &[k, val] : propsTag->asCompound()) {
    props.emplace(k, val.asString());
  }
  return BlockState(name, std::move(props));
}

// Matches Java 26.1 `StructureTemplate.addToLists` (`StructureTemplate.java:150`):
// `!state.getBlock().hasDynamicShape() && state.isCollisionShapeFullBlock(EmptyBlockGetter.INSTANCE, BlockPos.ZERO)`.
// Includes non-conductor full cubes (glass, stained glass, ice, leaves) while
// excluding dynamic-shape blocks (moving piston, shulker boxes, scaffolding,
// powder snow, bamboo, pointed dripstone) and partial/empty shapes.
bool isFullCubeForTemplateSort(const BlockState &state) noexcept {
  if (state.isAir() || state.block().isLiquid())
    return false;
  if (state.is(Blocks::MOVING_PISTON) || state.is(Blocks::BAMBOO) ||
      state.is(Blocks::SCAFFOLDING) || state.is(Blocks::POWDER_SNOW) ||
      state.is(Blocks::POINTED_DRIPSTONE) || state.block().isShulkerBox()) {
    return false;
  }
  return stateCollisionKindId(state.id()) == BlockCollisionKind::FullCube;
}

std::string_view
resolvePoolAlias(const StructureDefinition &def, std::string_view poolId,
                 const std::map<std::string, std::string, std::less<>> &aliases) {
  (void)def;
  if (aliases.empty())
    return poolId;
  if (poolId.find(':') != std::string_view::npos) {
    if (auto it = aliases.find(poolId); it != aliases.end())
      return it->second;
    return poolId;
  }
  // 未带命名空间的 id 很少见；只有这种路径才需要构造临时 key。
  const std::string key = normId(poolId);
  if (auto it = aliases.find(key); it != aliases.end())
    return it->second;
  return poolId;
}

void resolveAliasEntry(const StructureDefinition::PoolAliasEntry &entry,
                       RandomSource &rng,
                       std::map<std::string, std::string, std::less<>> &out) {
  using Kind = StructureDefinition::PoolAliasEntry::Kind;
  if (entry.kind == Kind::Direct) {
    out[entry.alias] = entry.target;
  } else if (entry.kind == Kind::Random) {
    int total = 0;
    for (const auto &w : entry.weighted)
      total += w.weight;
    if (total <= 0)
      return;
    int roll = rng.nextInt(total);
    for (const auto &w : entry.weighted) {
      roll -= w.weight;
      if (roll < 0) {
        out[entry.alias] = w.target;
        break;
      }
    }
  } else if (entry.kind == Kind::RandomGroup) {
    int total = 0;
    for (const auto &g : entry.groups)
      total += g.weight;
    if (total <= 0)
      return;
    int roll = rng.nextInt(total);
    for (const auto &g : entry.groups) {
      roll -= g.weight;
      if (roll < 0) {
        for (const auto &sub : g.entries)
          resolveAliasEntry(sub, rng, out);
        break;
      }
    }
  }
}

void appendShuffledPoolTemplates(
    std::vector<const StructurePoolElement *> &out,
    const StructureTemplatePool &pool, RandomSource &rng) {
  const std::size_t start = out.size();
  for (const auto &we : pool.elements) {
    for (int i = 0; i < we.weight; ++i)
      out.push_back(&we.element);
  }
  const std::size_t count = out.size() - start;
  for (int i = static_cast<int>(count); i > 1; --i) {
    const int j = rng.nextInt(i);
    std::swap(out[start + static_cast<std::size_t>(i - 1)],
              out[start + static_cast<std::size_t>(j)]);
  }
}

std::optional<StructurePoolElement>
pickRandomPoolTemplate(const StructureTemplatePool &pool, RandomSource &rng) {
  int total = 0;
  for (const auto &we : pool.elements)
    total += we.weight;
  if (total <= 0)
    return std::nullopt;
  int roll = rng.nextInt(total);
  for (const auto &we : pool.elements) {
    roll -= we.weight;
    if (roll < 0)
      return we.element;
  }
  return std::nullopt;
}

const StructureTemplate *
resolveElementTemplate(const StructurePoolElement &el,
                       const StructureTemplateCache &templates) {
  if (el.kind == StructurePoolElement::Kind::Single ||
      el.kind == StructurePoolElement::Kind::LegacySingle) {
    return templates.getOrLoad(el.location);
  }
  if (el.kind == StructurePoolElement::Kind::List && !el.children.empty()) {
    return resolveElementTemplate(el.children.front(), templates);
  }
  return nullptr;
}

BoundingBox elementBoundingBox(const StructurePoolElement &el,
                               const StructureTemplateCache &templates,
                               Pos pos, Rotation rot,
                               const StructureTemplate *cachedTmpl = nullptr) {
  if (el.kind == StructurePoolElement::Kind::Single ||
      el.kind == StructurePoolElement::Kind::LegacySingle) {
    if (cachedTmpl != nullptr) {
      return cachedTmpl->boundingBox(pos, rot, Pos{0, 0, 0}, Mirror::None);
    }
    if (const auto *tmpl = templates.getOrLoad(el.location)) {
      return tmpl->boundingBox(pos, rot, Pos{0, 0, 0}, Mirror::None);
    }
  } else if (el.kind == StructurePoolElement::Kind::List &&
             !el.children.empty()) {
    bool hasBox = false;
    BoundingBox combined{};
    for (const auto &child : el.children) {
      if (child.kind == StructurePoolElement::Kind::Empty)
        continue;
      const BoundingBox cb = elementBoundingBox(child, templates, pos, rot);
      if (!hasBox) {
        combined = cb;
        hasBox = true;
      } else {
        combined.encapsulate(cb);
      }
    }
    if (hasBox)
      return combined;
  }
  return BoundingBox{pos.x, pos.y, pos.z, pos.x, pos.y, pos.z};
}

// 指向模板自有 jigsaw 数据的轻量引用（纯 POD）：洗牌与排序无堆分配、无字符串复制。
struct ShuffledJigsaw {
  const JigsawBlockInfo *borrowed = nullptr;
  Pos offset{};
  const JigsawBlockInfo &get() const noexcept { return *borrowed; }
  Pos position() const noexcept {
    const Pos &p = borrowed->info.pos;
    return Pos{p.x + offset.x, p.y + offset.y, p.z + offset.z};
  }
};

const JigsawBlockInfo &featurePoolJigsawInfo() {
  static const JigsawBlockInfo kInfo = []() {
    JigsawBlockInfo jb;
    jb.info.pos = Pos{0, 0, 0};
    jb.info.state =
        Blocks::JIGSAW.defaultState().with("orientation", "down_south");
    jb.name = "minecraft:bottom";
    jb.target = "minecraft:empty";
    jb.pool = "minecraft:empty";
    jb.finalState = "minecraft:air";
    jb.joint = "rollable";
    jb.front = Direction::Down;
    jb.top = Direction::South;
    jb.rollable = true;
    return jb;
  }();
  return kInfo;
}

void elementShuffledJigsawsInto(
    std::vector<ShuffledJigsaw> &jigsaws, const StructurePoolElement &el,
    const StructureTemplateCache &templates, Pos pos, Rotation rot,
    RandomSource &rng, const StructureTemplate *cachedTmpl = nullptr) {
  jigsaws.clear();
  bool distinctPriority = false;
  if (el.kind == StructurePoolElement::Kind::Single ||
      el.kind == StructurePoolElement::Kind::LegacySingle) {
    const StructureTemplate *tmpl =
        cachedTmpl ? cachedTmpl : templates.getOrLoad(el.location);
    if (tmpl) {
      const auto &src = tmpl->jigsawsFor(pos, rot, distinctPriority);
      jigsaws.reserve(src.size());
      for (const auto &j : src)
        jigsaws.push_back(ShuffledJigsaw{&j, pos});
    }
  } else if (el.kind == StructurePoolElement::Kind::Feature) {
    jigsaws.push_back(ShuffledJigsaw{&featurePoolJigsawInfo(), pos});
  } else if (el.kind == StructurePoolElement::Kind::List &&
             !el.children.empty()) {
    elementShuffledJigsawsInto(jigsaws, el.children.front(), templates, pos,
                               rot, rng, cachedTmpl);
    return;
  }
  if (jigsaws.size() <= 1)
    return;
  javaShuffle(jigsaws, rng);
  if (distinctPriority) {
    std::stable_sort(jigsaws.begin(), jigsaws.end(),
                     [](const ShuffledJigsaw &a, const ShuffledJigsaw &b) {
                       return a.get().selectionPriority >
                              b.get().selectionPriority;
                     });
  }
}

std::vector<ShuffledJigsaw>
elementShuffledJigsaws(const StructurePoolElement &el,
                       const StructureTemplateCache &templates, Pos pos,
                       Rotation rot, RandomSource &rng) {
  std::vector<ShuffledJigsaw> jigsaws;
  elementShuffledJigsawsInto(jigsaws, el, templates, pos, rot, rng);
  return jigsaws;
}

int elementMaxYSpan(const StructureTemplatePool &pool,
                    const StructureTemplateCache &templates,
                    FlatHashMap<const StructureTemplatePool *, int> &cache) {
  if (auto it = cache.find(&pool); it != cache.end())
    return it->second;
  int maxSpan = 0;
  for (const auto &we : pool.elements) {
    if (we.element.kind == StructurePoolElement::Kind::Empty)
      continue;
    const BoundingBox bb =
        elementBoundingBox(we.element, templates, Pos{0, 0, 0}, Rotation::None);
    maxSpan = std::max(maxSpan, bb.ySpan());
  }
  cache.emplace(&pool, maxSpan);
  return maxSpan;
}

// 精确等价 Java `VoxelShape`：`outerBox \ carvedBoxes` 的无碰撞测试。
// `targetBB`（按 0.25 收缩后的内盒）不越出 `outerBox`，也不与任一 `carvedBoxes` 重叠。
struct FreeRegion {
  BoundingBox outerBox{};
  std::vector<BoundingBox> carvedHoles;

  bool fitsWithoutCollision(const BoundingBox &target) const noexcept {
    if (target.minX < outerBox.minX || target.maxX > outerBox.maxX ||
        target.minY < outerBox.minY || target.maxY > outerBox.maxY ||
        target.minZ < outerBox.minZ || target.maxZ > outerBox.maxZ) {
      return false;
    }
    for (const BoundingBox &hole : carvedHoles) {
      if (target.intersects(hole))
        return false;
    }
    return true;
  }

  void carve(const BoundingBox &box) { carvedHoles.push_back(box); }
};

bool isShapeFullBlockState(const BlockState &state) {
  if (state.isAir() || state.block().isLiquid())
    return false;
  const VoxelShape shape = outlineShape(state);
  if (shape.empty())
    return false;
  for (const auto &b : shape) {
    if (b.x0 <= 0.0 && b.y0 <= 0.0 && b.z0 <= 0.0 && b.x1 >= 16.0 &&
        b.y1 >= 16.0 && b.z1 >= 16.0) {
      return true;
    }
  }
  return false;
}

BlockState copySharedProperties(const BlockState &src, BlockState dst) {
  static constexpr std::array<std::string_view, 10> kProps{
      "facing", "half", "shape", "type", "waterlogged",
      "up",     "north", "east", "south", "west"};
  for (std::string_view key : kProps) {
    if (src.hasProperty(key) && dst.hasProperty(key)) {
      dst = dst.with(key, src.getView(key));
    }
  }
  return dst;
}

BlockState randomFacingStairs(RandomSource &rng, const Block &stairBlock) {
  static constexpr std::array<std::string_view, 4> kFaces{"north", "east",
                                                          "south", "west"};
  static constexpr std::array<std::string_view, 2> kHalves{"top", "bottom"};
  const std::string_view face = kFaces[static_cast<std::size_t>(rng.nextInt(4))];
  const std::string_view half = kHalves[static_cast<std::size_t>(rng.nextInt(2))];
  return stairBlock.defaultState().with("facing", face).with("half", half);
}

const Block *findBlackstoneReplacement(const Block &blk) noexcept {
  struct Mapping {
    const Block *from;
    const Block *to;
  };
  static const std::array<Mapping, 23> kMap{{
      {&Blocks::COBBLESTONE, &Blocks::BLACKSTONE},
      {&Blocks::MOSSY_COBBLESTONE, &Blocks::BLACKSTONE},
      {&Blocks::STONE, &Blocks::POLISHED_BLACKSTONE},
      {&Blocks::STONE_BRICKS, &Blocks::POLISHED_BLACKSTONE_BRICKS},
      {&Blocks::MOSSY_STONE_BRICKS, &Blocks::POLISHED_BLACKSTONE_BRICKS},
      {&Blocks::COBBLESTONE_STAIRS, &Blocks::BLACKSTONE_STAIRS},
      {&Blocks::MOSSY_COBBLESTONE_STAIRS, &Blocks::BLACKSTONE_STAIRS},
      {&Blocks::STONE_STAIRS, &Blocks::POLISHED_BLACKSTONE_STAIRS},
      {&Blocks::STONE_BRICK_STAIRS, &Blocks::POLISHED_BLACKSTONE_BRICK_STAIRS},
      {&Blocks::MOSSY_STONE_BRICK_STAIRS,
       &Blocks::POLISHED_BLACKSTONE_BRICK_STAIRS},
      {&Blocks::COBBLESTONE_SLAB, &Blocks::BLACKSTONE_SLAB},
      {&Blocks::MOSSY_COBBLESTONE_SLAB, &Blocks::BLACKSTONE_SLAB},
      {&Blocks::SMOOTH_STONE_SLAB, &Blocks::POLISHED_BLACKSTONE_SLAB},
      {&Blocks::STONE_SLAB, &Blocks::POLISHED_BLACKSTONE_SLAB},
      {&Blocks::STONE_BRICK_SLAB, &Blocks::POLISHED_BLACKSTONE_BRICK_SLAB},
      {&Blocks::MOSSY_STONE_BRICK_SLAB,
       &Blocks::POLISHED_BLACKSTONE_BRICK_SLAB},
      {&Blocks::STONE_BRICK_WALL, &Blocks::POLISHED_BLACKSTONE_BRICK_WALL},
      {&Blocks::MOSSY_STONE_BRICK_WALL,
       &Blocks::POLISHED_BLACKSTONE_BRICK_WALL},
      {&Blocks::COBBLESTONE_WALL, &Blocks::BLACKSTONE_WALL},
      {&Blocks::MOSSY_COBBLESTONE_WALL, &Blocks::BLACKSTONE_WALL},
      {&Blocks::CHISELED_STONE_BRICKS, &Blocks::CHISELED_POLISHED_BLACKSTONE},
      {&Blocks::CRACKED_STONE_BRICKS,
       &Blocks::CRACKED_POLISHED_BLACKSTONE_BRICKS},
      {&Blocks::IRON_BARS, &Blocks::IRON_CHAIN},
  }};
  for (const auto &m : kMap) {
    if (m.from == &blk)
      return m.to;
  }
  return nullptr;
}

BlockState safeRegionGetBlockState(const WorldGenRegion &region, int x, int y,
                                   int z) {
  if (y < region.minY() || y >= region.maxY() ||
      region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) ==
          nullptr) {
    return Blocks::AIR.defaultState();
  }
  return region.getBlockState(x, y, z);
}

bool processSingleBlockWithProcessor(const StructureProcessor &proc,
                                     WorldGenRegion &region,
                                     const StructureBlockInfo &orig,
                                     StructureBlockInfo &info, Pos refPos,
                                     RandomSource &rng,
                                     bool useRngForBlockRot) {
  switch (proc.kind) {
  case StructureProcessor::Kind::Rule: {
    LegacyRandomSource posRng(
        positionalSeedHash(info.pos.x, info.pos.y, info.pos.z));
    const BlockState existing =
        safeRegionGetBlockState(region, info.pos.x, info.pos.y, info.pos.z);
    for (const auto &rule : proc.rules) {
      const bool inOk =
          rule.inputPredicate.test(info.state, posRng, &region.tagBundle());
      const bool locOk =
          rule.locationPredicate.test(existing, posRng, &region.tagBundle());
      const bool posOk =
          rule.positionPredicate.test(orig.pos, info.pos, refPos, posRng);
      if (inOk && locOk && posOk) {
        info.state = rule.outputState;
        rule.blockEntityModifier.apply(posRng, info.nbt);
        break;
      }
    }
    return true;
  }
  case StructureProcessor::Kind::BlockRot: {
    if (!proc.rotTag.empty() &&
        !region.hasBlockTag(orig.state, proc.rotTag).value_or(false)) {
      return true;
    }
    if (proc.integrity < 1.0f) {
      if (useRngForBlockRot) {
        if (rng.nextFloat() > proc.integrity)
          return false;
      } else {
        LegacyRandomSource posRng(
            positionalSeedHash(info.pos.x, info.pos.y, info.pos.z));
        if (posRng.nextFloat() > proc.integrity)
          return false;
      }
    }
    return true;
  }
  case StructureProcessor::Kind::ProtectedBlocks: {
    if (!proc.protectedTag.empty()) {
      const BlockState existing =
          safeRegionGetBlockState(region, info.pos.x, info.pos.y, info.pos.z);
      if (region.hasBlockTag(existing, proc.protectedTag).value_or(false))
        return false;
    }
    return true;
  }
  case StructureProcessor::Kind::BlackstoneReplace: {
    if (const Block *repl = findBlackstoneReplacement(info.state.block())) {
      const BlockState &oldState = info.state;
      BlockState newState = repl->defaultState();
      if (oldState.hasProperty("facing") && newState.hasProperty("facing"))
        newState = newState.with("facing", oldState.getView("facing"));
      if (oldState.hasProperty("half") && newState.hasProperty("half"))
        newState = newState.with("half", oldState.getView("half"));
      if (oldState.hasProperty("type") && newState.hasProperty("type"))
        newState = newState.with("type", oldState.getView("type"));
      info.state = std::move(newState);
    }
    return true;
  }
  case StructureProcessor::Kind::LavaSubmerged: {
    const BlockState existing =
        safeRegionGetBlockState(region, info.pos.x, info.pos.y, info.pos.z);
    if (existing.is(Blocks::LAVA) && !isShapeFullBlockState(info.state)) {
      info.state = Blocks::LAVA.defaultState();
    }
    return true;
  }
  case StructureProcessor::Kind::BlockAge: {
    LegacyRandomSource posRng(
        positionalSeedHash(info.pos.x, info.pos.y, info.pos.z));
    RandomSource &r = useRngForBlockRot ? rng : static_cast<RandomSource &>(posRng);
    const BlockState &state = info.state;
    const auto pickRandomBlock = [&](const BlockState &nonMossy0,
                                     const BlockState &nonMossy1,
                                     const BlockState &mossy0,
                                     const BlockState &mossy1) -> BlockState {
      // Matches Java 26.1 `BlockAgeProcessor.getRandomBlock` (`BlockAgeProcessor.java:109-115`):
      // roll mossiness first, then pick the candidate index.
      const bool isMossy = r.nextFloat() < proc.mossiness;
      const int idx = r.nextInt(2);
      if (isMossy)
        return idx == 0 ? mossy0 : mossy1;
      return idx == 0 ? nonMossy0 : nonMossy1;
    };
    if (state.is(Blocks::STONE_BRICKS) || state.is(Blocks::STONE) ||
        state.is(Blocks::CHISELED_STONE_BRICKS)) {
      if (r.nextFloat() < 0.5f) {
        // Matches Java 26.1 `BlockAgeProcessor.maybeReplaceFullStoneBlock`
        // (`BlockAgeProcessor.java:61-74, 103-115`): construct both stair
        // candidates eagerly in exact RNG order before rolling mossiness & index.
        const BlockState nonMossyStairs =
            randomFacingStairs(r, Blocks::STONE_BRICK_STAIRS);
        const BlockState mossyStairs =
            randomFacingStairs(r, Blocks::MOSSY_STONE_BRICK_STAIRS);
        info.state = pickRandomBlock(
            Blocks::CRACKED_STONE_BRICKS.defaultState(), nonMossyStairs,
            Blocks::MOSSY_STONE_BRICKS.defaultState(), mossyStairs);
      }
    } else if (region.hasTag(state, BlockTag::Stairs)) {
      if (r.nextFloat() < 0.5f) {
        info.state = pickRandomBlock(
            Blocks::STONE_SLAB.defaultState(),
            Blocks::STONE_BRICK_SLAB.defaultState(),
            copySharedProperties(state,
                                 Blocks::MOSSY_STONE_BRICK_STAIRS.defaultState()),
            Blocks::MOSSY_STONE_BRICK_SLAB.defaultState());
      }
    } else if (region.hasTag(state, BlockTag::Slabs)) {
      if (r.nextFloat() < proc.mossiness) {
        info.state = copySharedProperties(
            state, Blocks::MOSSY_STONE_BRICK_SLAB.defaultState());
      }
    } else if (region.hasTag(state, BlockTag::Walls)) {
      if (r.nextFloat() < proc.mossiness) {
        info.state = copySharedProperties(
            state, Blocks::MOSSY_STONE_BRICK_WALL.defaultState());
      }
    } else if (state.is(Blocks::OBSIDIAN)) {
      if (r.nextFloat() < 0.15f) {
        info.state = Blocks::CRYING_OBSIDIAN.defaultState();
      }
    }
    return true;
  }
  case StructureProcessor::Kind::Capped:
  case StructureProcessor::Kind::Nop:
    return true;
  }
  return true;
}

void applyCappedProcessorPass(const StructureProcessor &proc,
                              WorldGenRegion &region, Pos piecePos, Pos refPos,
                              std::vector<StructureBlockInfo> &processed,
                              const std::vector<StructureBlockInfo> &originals,
                              RandomSource &rng,
                              bool useRngForBlockRot = false) {
  if (proc.kind != StructureProcessor::Kind::Capped || proc.delegate.empty() ||
      processed.empty()) {
    return;
  }
  const int n = static_cast<int>(processed.size());
  AnyRandomSource capRng =
      LegacyRandomSource(region.seed())
          .forkPositional()
          .at(piecePos.x, piecePos.y, piecePos.z);
  const int sampledLimit =
      proc.hasCapLimitProvider ? proc.capLimitProvider.sample(capRng)
                               : proc.capLimit;
  const int maxReplace = std::min(sampledLimit, n);
  if (maxReplace < 1)
    return;
  std::vector<int> indices(static_cast<std::size_t>(n));
  std::iota(indices.begin(), indices.end(), 0);
  javaShuffle(indices, capRng);
  int replaced = 0;
  const auto &del = proc.delegate.front();
  for (int idx : indices) {
    if (replaced >= maxReplace)
      break;
    const auto ui = static_cast<std::size_t>(idx);
    StructureBlockInfo candidate = processed[ui];
    if (processSingleBlockWithProcessor(del, region, originals[ui], candidate,
                                        refPos, rng, useRngForBlockRot)) {
      if (!(candidate.state == processed[ui].state) ||
          candidate.nbt != processed[ui].nbt ||
          candidate.pos.x != processed[ui].pos.x ||
          candidate.pos.y != processed[ui].pos.y ||
          candidate.pos.z != processed[ui].pos.z) {
        processed[ui] = std::move(candidate);
        ++replaced;
      }
    }
  }
}

} // namespace

Pos StructureTemplate::rotatedSize(Rotation rotation) const noexcept {
  if (rotation == Rotation::Clockwise90 ||
      rotation == Rotation::Counterclockwise90) {
    return Pos{size.z, size.y, size.x};
  }
  return size;
}

Pos StructureTemplate::transformPos(Pos p, Mirror mirror, Rotation rotation,
                                    Pos pivot) noexcept {
  int x = p.x;
  const int y = p.y;
  int z = p.z;
  bool mirrored = true;
  if (mirror == Mirror::LeftRight) {
    z = -z;
  } else if (mirror == Mirror::FrontBack) {
    x = -x;
  } else {
    mirrored = false;
  }
  const int px = pivot.x;
  const int pz = pivot.z;
  switch (rotation) {
  case Rotation::Counterclockwise90:
    return Pos{px - pz + z, y, px + pz - x};
  case Rotation::Clockwise90:
    return Pos{px + pz - z, y, pz - px + x};
  case Rotation::Clockwise180:
    return Pos{px + px - x, y, pz + pz - z};
  case Rotation::None:
    return mirrored ? Pos{x, y, z} : p;
  }
  return p;
}

Pos StructureTemplate::getZeroPositionWithTransform(Pos zeroPos, Mirror mirror,
                                                    Rotation rotation,
                                                    int sizeX,
                                                    int sizeZ) noexcept {
  --sizeX;
  --sizeZ;
  const int mx = (mirror == Mirror::FrontBack) ? sizeX : 0;
  const int mz = (mirror == Mirror::LeftRight) ? sizeZ : 0;
  switch (rotation) {
  case Rotation::Counterclockwise90:
    return Pos{zeroPos.x + mz, zeroPos.y, zeroPos.z + (sizeX - mx)};
  case Rotation::Clockwise90:
    return Pos{zeroPos.x + (sizeZ - mz), zeroPos.y, zeroPos.z + mx};
  case Rotation::Clockwise180:
    return Pos{zeroPos.x + (sizeX - mx), zeroPos.y, zeroPos.z + (sizeZ - mz)};
  case Rotation::None:
    return Pos{zeroPos.x + mx, zeroPos.y, zeroPos.z + mz};
  }
  return zeroPos;
}

BoundingBox StructureTemplate::boundingBox(Pos anchor, Rotation rotation,
                                           Pos pivot,
                                           Mirror mirror) const noexcept {
  const Pos delta{size.x - 1, size.y - 1, size.z - 1};
  const Pos c1 = transformPos(Pos{0, 0, 0}, mirror, rotation, pivot);
  const Pos c2 = transformPos(delta, mirror, rotation, pivot);
  return BoundingBox::fromCorners(c1, c2).moved(anchor.x, anchor.y, anchor.z);
}

const std::vector<JigsawBlockInfo> &
StructureTemplate::jigsawsFor(Pos pos, Rotation rotation,
                              bool &outDistinctPriority) const {
  static const std::vector<JigsawBlockInfo> kEmpty;
  if (palettes.empty()) {
    outDistinctPriority = false;
    return kEmpty;
  }
  std::size_t palIdx = 0;
  if (palettes.size() > 1) {
    LegacyRandomSource r(positionalSeedHash(pos.x, pos.y, pos.z));
    palIdx = static_cast<std::size_t>(
        r.nextInt(static_cast<std::int32_t>(palettes.size())));
  }
  outDistinctPriority = palettes[palIdx].hasDistinctSelectionPriority;
  return palettes[palIdx].jigsawsByRotation[static_cast<std::size_t>(rotation)];
}

const std::vector<JigsawBlockInfo> &
StructureTemplate::jigsawsFor(Pos pos, Rotation rotation) const {
  bool ignored = false;
  return jigsawsFor(pos, rotation, ignored);
}

std::vector<JigsawBlockInfo> StructureTemplate::getJigsaws(Pos pos,
                                                           Rotation rotation) const {
  std::vector<JigsawBlockInfo> out = jigsawsFor(pos, rotation);
  if (pos.x == 0 && pos.y == 0 && pos.z == 0)
    return out;
  for (auto &j : out) {
    j.info.pos.x += pos.x;
    j.info.pos.y += pos.y;
    j.info.pos.z += pos.z;
  }
  return out;
}

StructureTemplate
StructureTemplate::loadFromGzipNbtFile(const std::filesystem::path &p) {
  std::ifstream in(p, std::ios::binary | std::ios::ate);
  if (!in.is_open())
    throw std::runtime_error("Cannot open structure template: " + p.string());
  const auto sz = in.tellg();
  std::vector<std::uint8_t> compressed(static_cast<std::size_t>(sz));
  in.seekg(0);
  in.read(reinterpret_cast<char *>(compressed.data()), sz);

  const auto raw = nbt::decompress(compressed, 31);
  const auto root = nbt::parseRoot(raw);

  StructureTemplate tmpl;
  if (const nbt::Tag *sizeTag = root.value.get("size");
      sizeTag && sizeTag->isList() && sizeTag->asList().size() >= 3) {
    const auto &szList = sizeTag->asList();
    tmpl.size = Pos{static_cast<int>(szList[0].asNumber()),
                    static_cast<int>(szList[1].asNumber()),
                    static_cast<int>(szList[2].asNumber())};
  }

  const nbt::Tag *blocksTag = root.value.get("blocks");
  auto loadPalette = [&](const nbt::Tag &paletteTag) {
    const auto &palList = paletteTag.asList();
    std::vector<BlockState> palStates;
    palStates.reserve(palList.size());
    for (const auto &stTag : palList)
      palStates.push_back(readBlockStateFromNbt(stTag));

    std::vector<StructureBlockInfo> fullBlocks;
    std::vector<StructureBlockInfo> entityBlocks;
    std::vector<StructureBlockInfo> otherBlocks;
    std::vector<JigsawBlockInfo> jigsaws;

    if (blocksTag && blocksTag->isList()) {
      for (const auto &bTag : blocksTag->asList()) {
        const nbt::Tag *posTag = bTag.get("pos");
        const nbt::Tag *stIdxTag = bTag.get("state");
        if (!posTag || !posTag->isList() || posTag->asList().size() < 3 ||
            !stIdxTag)
          continue;
        const auto &bPosList = posTag->asList();
        Pos bpos{static_cast<int>(bPosList[0].asNumber()),
                 static_cast<int>(bPosList[1].asNumber()),
                 static_cast<int>(bPosList[2].asNumber())};
        const auto idx = static_cast<std::size_t>(stIdxTag->asNumber());
        BlockState state =
            idx < palStates.size() ? palStates[idx] : BlockState{};
        const nbt::Tag *nbtPtr = bTag.get("nbt");
        StructureBlockInfo info{bpos, state,
                                nbtPtr ? std::optional<nbt::Tag>(*nbtPtr)
                                       : std::nullopt};
        if (state.is(Blocks::JIGSAW) && nbtPtr) {
          JigsawBlockInfo jb;
          jb.info = StructureBlockInfo{bpos, state, std::nullopt};
          if (const auto *t = nbtPtr->get("name"))
            jb.name = normId(t->asStringView());
          if (const auto *t = nbtPtr->get("target"))
            jb.target = normId(t->asStringView());
          if (const auto *t = nbtPtr->get("pool"))
            jb.pool = normId(t->asStringView());
          if (const auto *t = nbtPtr->get("final_state"))
            jb.finalState = t->asString();
          if (const auto *t = nbtPtr->get("joint"))
            jb.joint = t->asString();
          if (const auto *t = nbtPtr->get("placement_priority"))
            jb.placementPriority = static_cast<int>(t->asNumber());
          if (const auto *t = nbtPtr->get("selection_priority"))
            jb.selectionPriority = static_cast<int>(t->asNumber());
          jigsawOrientation(state, jb.front, jb.top);
          jb.rollable = (jb.joint == "rollable");
          jigsaws.push_back(std::move(jb));
        }

        if (nbtPtr) {
          entityBlocks.push_back(std::move(info));
        } else if (isFullCubeForTemplateSort(state)) {
          fullBlocks.push_back(std::move(info));
        } else {
          otherBlocks.push_back(std::move(info));
        }
      }
    }

    auto yxzOrder = [](const StructureBlockInfo &a,
                       const StructureBlockInfo &b) {
      if (a.pos.y != b.pos.y)
        return a.pos.y < b.pos.y;
      if (a.pos.x != b.pos.x)
        return a.pos.x < b.pos.x;
      return a.pos.z < b.pos.z;
    };
    std::sort(fullBlocks.begin(), fullBlocks.end(), yxzOrder);
    std::sort(otherBlocks.begin(), otherBlocks.end(), yxzOrder);
    std::sort(entityBlocks.begin(), entityBlocks.end(), yxzOrder);

    StructurePalette sp;
    sp.blocks.reserve(fullBlocks.size() + otherBlocks.size() +
                      entityBlocks.size());
    sp.blocks.insert(sp.blocks.end(),
                     std::make_move_iterator(fullBlocks.begin()),
                     std::make_move_iterator(fullBlocks.end()));
    sp.blocks.insert(sp.blocks.end(),
                     std::make_move_iterator(otherBlocks.begin()),
                     std::make_move_iterator(otherBlocks.end()));
    sp.blocks.insert(sp.blocks.end(),
                     std::make_move_iterator(entityBlocks.begin()),
                     std::make_move_iterator(entityBlocks.end()));
    sp.jigsaws = std::move(jigsaws);
    sp.hasDistinctSelectionPriority = false;
    if (sp.jigsaws.size() > 1) {
      const int p0 = sp.jigsaws[0].selectionPriority;
      for (std::size_t i = 1; i < sp.jigsaws.size(); ++i) {
        if (sp.jigsaws[i].selectionPriority != p0) {
          sp.hasDistinctSelectionPriority = true;
          break;
        }
      }
    }
    constexpr std::array<Rotation, 4> kAllRotations{
        Rotation::None, Rotation::Clockwise90, Rotation::Clockwise180,
        Rotation::Counterclockwise90};
    for (std::size_t r = 0; r < 4; ++r) {
      const Rotation rot = kAllRotations[r];
      auto &dst = sp.jigsawsByRotation[r];
      dst.reserve(sp.jigsaws.size());
      for (const auto &j : sp.jigsaws) {
        JigsawBlockInfo rj = j;
        rj.info.pos = transformPos(j.info.pos, Mirror::None, rot, Pos{0, 0, 0});
        rj.info.state = rotateSingleState(j.info.state, rot);
        jigsawOrientation(rj.info.state, rj.front, rj.top);
        dst.push_back(std::move(rj));
      }
    }
    tmpl.palettes.push_back(std::move(sp));
  };

  if (const nbt::Tag *palettesTag = root.value.get("palettes");
      palettesTag && palettesTag->isList()) {
    for (const auto &pTag : palettesTag->asList())
      loadPalette(pTag);
  } else if (const nbt::Tag *paletteTag = root.value.get("palette");
             paletteTag && paletteTag->isList()) {
    loadPalette(*paletteTag);
  }

  if (const nbt::Tag *entitiesTag = root.value.get("entities");
      entitiesTag && entitiesTag->isList()) {
    for (const auto &eTag : entitiesTag->asList()) {
      if (!eTag.isCompound())
        continue;
      const nbt::Tag *nbtPtr = eTag.get("nbt");
      if (!nbtPtr || !nbtPtr->isCompound())
        continue;
      StructureEntityInfo ei;
      if (const nbt::Tag *posTag = eTag.get("pos");
          posTag && posTag->isList() && posTag->asList().size() >= 3) {
        const auto &pl = posTag->asList();
        ei.x = pl[0].asReal();
        ei.y = pl[1].asReal();
        ei.z = pl[2].asReal();
      }
      if (const nbt::Tag *bpTag = eTag.get("blockPos");
          bpTag && bpTag->isList() && bpTag->asList().size() >= 3) {
        const auto &bpl = bpTag->asList();
        ei.blockPos = Pos{static_cast<int>(bpl[0].asNumber()),
                          static_cast<int>(bpl[1].asNumber()),
                          static_cast<int>(bpl[2].asNumber())};
      }
      ei.nbt = *nbtPtr;
      tmpl.entities.push_back(std::move(ei));
    }
  }
  return tmpl;
}

const StructureTemplate *
StructureTemplateCache::getOrLoad(std::string_view templateId) const {
  {
    std::shared_lock lock(mutex_);
    if (auto it = cache_.find(templateId); it != cache_.end())
      return it->second.get();
  }
  const std::string key = normId(templateId);
  const std::filesystem::path file =
      nbtRoot_ / (stripNamespace(key) + ".nbt");
  if (!std::filesystem::exists(file))
    return nullptr;
  auto loaded = std::make_shared<StructureTemplate>(
      StructureTemplate::loadFromGzipNbtFile(file));
  std::unique_lock lock(mutex_);
  auto [it, inserted] = cache_.emplace(key, std::move(loaded));
  return it->second.get();
}

void RulePredicate::prepare() noexcept {
  resolved = true;
  if (kind == Kind::BlockMatch || kind == Kind::RandomBlockMatch) {
    resolvedBlock = findBlockByName(blockOrTag);
  } else if (kind == Kind::TagMatch) {
    resolvedTagId = findBlockTagId(blockOrTag);
  }
}

bool RulePredicate::test(const BlockState &state, RandomSource &rng,
                         const WorldTagBundle *tags) const {
  switch (kind) {
  case Kind::AlwaysTrue:
    return true;
  case Kind::BlockMatch:
    if (resolved) [[likely]]
      return resolvedBlock != nullptr && state.blockOrNull() == resolvedBlock;
    return state.nameView() == blockOrTag;
  case Kind::BlockStateMatch:
    return state == matchState;
  case Kind::TagMatch: {
    const WorldTagBundle &bundle = tags ? *tags : *vanillaTagBundle();
    if (resolved && resolvedTagId != kInvalidBlockTagId) [[likely]]
      return bundle.blocks.contains(resolvedTagId, state.block().index());
    return bundle.blocks.contains(blockOrTag, state.block().index())
        .value_or(false);
  }
  case Kind::RandomBlockMatch: {
    const bool match =
        resolved
            ? (resolvedBlock != nullptr && state.blockOrNull() == resolvedBlock)
            : (state.nameView() == blockOrTag);
    return match && rng.nextFloat() < probability;
  }
  case Kind::RandomBlockStateMatch:
    return state == matchState && rng.nextFloat() < probability;
  }
  return false;
}

bool PosRulePredicate::test(Pos inTemplatePos, Pos worldPos, Pos worldRef,
                            RandomSource &rng) const noexcept {
  (void)inTemplatePos;
  if (kind == Kind::AlwaysTrue)
    return true;
  int dist = 0;
  if (kind == Kind::LinearPos) {
    dist = std::abs(worldPos.x - worldRef.x) +
           std::abs(worldPos.y - worldRef.y) +
           std::abs(worldPos.z - worldRef.z);
  } else if (kind == Kind::AxisAlignedLinearPos) {
    if (axis == 0)
      dist = std::abs(worldPos.x - worldRef.x);
    else if (axis == 2)
      dist = std::abs(worldPos.z - worldRef.z);
    else
      dist = std::abs(worldPos.y - worldRef.y);
  }
  const float invLerp =
      (maxDist == minDist)
          ? 0.0f
          : static_cast<float>(dist - minDist) /
                static_cast<float>(maxDist - minDist);
  const float t = std::clamp(invLerp, 0.0f, 1.0f);
  const float chance = minChance + t * (maxChance - minChance);
  return rng.nextFloat() <= chance;
}

void BlockEntityModifier::apply(RandomSource &rng,
                                std::optional<nbt::Tag> &nbt) const {
  switch (kind) {
  case Kind::Passthrough:
    return;
  case Kind::Clear:
    nbt = nbt::Tag::makeCompound();
    return;
  case Kind::AppendLoot: {
    if (!nbt.has_value() || !nbt->isCompound())
      nbt = nbt::Tag::makeCompound();
    nbt->put("LootTable", nbt::Tag::makeString(lootTable));
    nbt->put("LootTableSeed", nbt::Tag::makeLong(rng.nextLong()));
    return;
  }
  case Kind::AppendStatic: {
    if (!staticData.has_value() || !staticData->isCompound())
      return;
    if (!nbt.has_value() || !nbt->isCompound())
      nbt = nbt::Tag::makeCompound();
    for (const auto &[k, val] : staticData->asCompound())
      nbt->put(k, val);
    return;
  }
  }
}

StructureProcessorList parseProcessorListJson(JsonVal v, std::string_view id) {
  const JsonVal obj = asObj(v, id);
  StructureProcessorList out;
  out.id = std::string(id);
  if (JsonVal procs = obj["processors"]; procs && procs.isArray()) {
    for (JsonVal p : procs.items()) {
      out.processors.push_back(parseSingleProcessor(p, id));
    }
  }
  return out;
}

StructureTemplatePool parseTemplatePoolJson(JsonVal v, std::string_view id) {
  const JsonVal obj = asObj(v, id);
  StructureTemplatePool out;
  out.id = std::string(id);
  if (JsonVal fb = obj["fallback"]; fb && fb.isString()) {
    out.fallback = normId(fb.asStringView());
  }
  if (JsonVal elems = obj["elements"]; elems && elems.isArray()) {
    for (JsonVal el : elems.items()) {
      const JsonVal eo = asObj(el, id);
      StructureTemplatePool::WeightedElement we;
      we.weight = asInt(req(eo, "weight", id), id);
      we.element = parsePoolElement(req(eo, "element", id), id);
      out.elements.push_back(std::move(we));
    }
  }
  return out;
}

std::optional<StructureStart> generateJigsawStructureStart(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, const ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, int minY, int height) {
  (void)structState;
  const auto &regs = gen.registries();
  const auto *templates = regs.templateCache();
  if (!templates)
    return std::nullopt;

  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);

  const WorldGenerationContext wgCtx{minY, height};
  const int startY = def.startHeight.sample(random, wgCtx);
  const Pos startPos{chunkPos.x << 4, startY, chunkPos.z << 4};

  // PoolAliasLookup.create
  std::map<std::string, std::string, std::less<>> aliases;
  if (!def.poolAliases.empty()) {
    LegacyRandomSource base(worldSeed);
    PositionalRandomFactory posFactory = base.forkPositional();
    AnyRandomSource aliasRng = posFactory.at(startPos.x, startPos.y, startPos.z);
    for (const auto &entry : def.poolAliases)
      resolveAliasEntry(entry, aliasRng, aliases);
  }

  const Rotation centerRot =
      static_cast<Rotation>(random.nextInt(4));
  const std::string_view resolvedStartPool =
      resolvePoolAlias(def, def.startPool, aliases);
  const auto *centerPool = regs.findTemplatePool(resolvedStartPool);
  if (!centerPool)
    return std::nullopt;
  const auto centerElementOpt = pickRandomPoolTemplate(*centerPool, random);
  if (!centerElementOpt ||
      centerElementOpt->kind == StructurePoolElement::Kind::Empty) {
    return std::nullopt;
  }
  const StructurePoolElement &centerElement = *centerElementOpt;

  Pos anchoredPos = startPos;
  if (!def.startJigsawName.empty()) {
    const auto jigsaws = elementShuffledJigsaws(centerElement, *templates,
                                                startPos, centerRot, random);
    bool found = false;
    for (const auto &jb : jigsaws) {
      if (jb.get().name == def.startJigsawName) {
        anchoredPos = jb.position();
        found = true;
        break;
      }
    }
    if (!found)
      return std::nullopt;
  }

  const Pos localAnchor{anchoredPos.x - startPos.x,
                        anchoredPos.y - startPos.y,
                        anchoredPos.z - startPos.z};
  Pos adjustedPos{startPos.x - localAnchor.x, startPos.y - localAnchor.y,
                  startPos.z - localAnchor.z};

  BoundingBox box =
      elementBoundingBox(centerElement, *templates, adjustedPos, centerRot);
  const int centerX = (box.maxX + box.minX) / 2;
  const int centerZ = (box.maxZ + box.minZ) / 2;
  const int bottomY =
      def.projectStartToHeightmap.has_value()
          ? startPos.y +
                gen.getBaseHeight(centerX, centerZ,
                                  *def.projectStartToHeightmap, worldSeed)
          : adjustedPos.y;
  const int groundLevelDelta = 1;
  const int oldAbsGroundY = box.minY + groundLevelDelta;
  const int dyShift = bottomY - oldAbsGroundY;
  adjustedPos.y += dyShift;
  box = box.moved(0, dyShift, 0);

  if (def.dimensionPaddingBottom != 0 || def.dimensionPaddingTop != 0) {
    const int minWithPad = minY + def.dimensionPaddingBottom;
    const int maxWithPad = (minY + height - 1) - def.dimensionPaddingTop;
    if (box.minY < minWithPad || box.maxY > maxWithPad)
      return std::nullopt;
  }

  const int centerY = bottomY + localAnchor.y;
  // Structure.isValidBiome 检查结构起点的生物群系是否符合 `def.biomeSelectors`。
  {
    const auto biome = gen.biomeSource().getNoiseBiome(
        centerX >> 2, centerY >> 2, centerZ >> 2, rs.sampler());
    bool allowed = def.biomeSelectors.empty();
    for (const auto &sel : def.biomeSelectors) {
      if (regs.biomeMatches(biome, sel)) {
        allowed = true;
        break;
      }
    }
    if (!allowed)
      return std::nullopt;
  }

  const Pos startReferencePos{centerX, box.minY, centerZ};
  auto appendPoolChildren = [&](const auto &self,
                                const StructurePoolElement &node,
                                std::vector<StructurePiece::PoolChildElement> &out) -> void {
    if (node.kind == StructurePoolElement::Kind::Single ||
        node.kind == StructurePoolElement::Kind::LegacySingle) {
      StructurePiece::PoolChildElement ch;
      ch.isFeature = false;
      ch.overwriteAirOnly =
          (node.kind == StructurePoolElement::Kind::LegacySingle);
      ch.templateId = node.location;
      ch.processorListId = node.processorListId;
      ch.inlineProcessors = node.inlineProcessors;
      ch.overrideLiquidSettings = node.overrideLiquidSettings;
      out.push_back(std::move(ch));
    } else if (node.kind == StructurePoolElement::Kind::Feature) {
      StructurePiece::PoolChildElement ch;
      ch.isFeature = true;
      ch.templateId = node.location;
      out.push_back(std::move(ch));
    } else if (node.kind == StructurePoolElement::Kind::List) {
      for (const auto &c : node.children)
        self(self, c, out);
    }
  };

  auto makePiece = [&](const StructurePoolElement &el, Pos pos, int gDelta,
                       Rotation rot, BoundingBox bb) {
    StructurePiece piece;
    piece.kind = StructurePiece::Kind::PoolElement;
    piece.boundingBox = bb;
    piece.groundLevelDelta = gDelta;
    piece.rigidProjection = el.projectionRigid;
    piece.rotation = rot;
    piece.mirror = Mirror::None;
    piece.position = pos;
    piece.pivot = Pos{0, 0, 0};
    piece.referencePos = startReferencePos;
    piece.liquidSettings =
        el.overrideLiquidSettings.value_or(def.liquidSettings);
    if (el.kind == StructurePoolElement::Kind::Single ||
        el.kind == StructurePoolElement::Kind::LegacySingle) {
      piece.templateId = el.location;
      piece.processorListId = el.processorListId;
      piece.inlineProcessors = el.inlineProcessors;
      piece.overwriteAirOnly =
          (el.kind == StructurePoolElement::Kind::LegacySingle);
    } else if (el.kind == StructurePoolElement::Kind::Feature) {
      piece.templateId = el.location;
    } else if (el.kind == StructurePoolElement::Kind::List &&
               !el.children.empty()) {
      appendPoolChildren(appendPoolChildren, el, piece.poolChildren);
      if (!piece.poolChildren.empty()) {
        piece.templateId = piece.poolChildren.front().templateId;
        piece.processorListId = piece.poolChildren.front().processorListId;
        piece.inlineProcessors = piece.poolChildren.front().inlineProcessors;
        piece.overwriteAirOnly = piece.poolChildren.front().overwriteAirOnly;
      }
    }
    return piece;
  };

  StructureStart result;
  result.structureId = def.id;
  result.chunkPos = chunkPos;
  result.terrainAdjustment = def.terrainAdjustment;
  result.pieces.push_back(
      makePiece(centerElement, adjustedPos, groundLevelDelta, centerRot, box));

  if (def.size > 0) {
    auto outerFree = std::make_shared<FreeRegion>();
    outerFree->outerBox = BoundingBox{
        centerX - def.maxDistanceHorizontal,
        std::max(centerY - def.maxDistanceVertical,
                 minY + def.dimensionPaddingBottom),
        centerZ - def.maxDistanceHorizontal,
        centerX + def.maxDistanceHorizontal,
        std::min(centerY + def.maxDistanceVertical,
                 minY + height - 1 - def.dimensionPaddingTop),
        centerZ + def.maxDistanceHorizontal};
    outerFree->carve(box);

    struct PieceState {
      std::size_t pieceIdx = 0;
      const StructurePoolElement *element = nullptr;
      std::shared_ptr<FreeRegion> free;
      int depth = 0;
    };
    std::map<int, std::deque<PieceState>, std::greater<int>> placing;
    std::vector<ShuffledJigsaw> srcJigsaws;
    std::vector<ShuffledJigsaw> targetJigsaws;
    std::vector<const StructurePoolElement *> candidates;
    FlatHashMap<const StructureTemplatePool *, int> maxYSpanCache;

    auto tryChildren = [&](const PieceState &srcState) {
      // 只拷贝后续用到的标量：result.pieces 会在本次调用中 push_back，引用会失效，
      // 但不需要复制整条 StructurePiece（含模板 id 字符串与 junction 向量）。
      const StructurePiece &srcPiece = result.pieces[srcState.pieceIdx];
      const BoundingBox srcBB = srcPiece.boundingBox;
      const Pos srcPos = srcPiece.position;
      const Rotation srcRot = srcPiece.rotation;
      const int srcBoxY = srcBB.minY;
      const bool srcRigid = srcState.element->projectionRigid;
      std::shared_ptr<FreeRegion> insideFree;

      elementShuffledJigsawsInto(srcJigsaws, *srcState.element, *templates,
                                 srcPos, srcRot, random);
      for (const auto &srcJigsaw : srcJigsaws) {
        const JigsawBlockInfo &srcInfo = srcJigsaw.get();
        const Direction srcDir = srcInfo.front;
        const Pos srcJigPos = srcJigsaw.position();
        const Pos targetJigPos = srcJigPos.relative(srcDir);
        const int srcJigLocalY = srcJigPos.y - srcBoxY;
        int cachedBaseHeight = std::numeric_limits<int>::min();

        const std::string_view targetPoolId =
            resolvePoolAlias(def, srcInfo.pool, aliases);
        const auto *targetPool = regs.findTemplatePool(targetPoolId);
        if (!targetPool)
          continue;
        if (targetPool->elements.empty() && targetPoolId != "minecraft:empty")
          continue;
        const auto *fallbackPool = regs.findTemplatePool(targetPool->fallback);
        if (!fallbackPool && targetPool->fallback != "minecraft:empty")
          continue;

        const bool attachInside = srcBB.isInside(targetJigPos.x, targetJigPos.y,
                                                 targetJigPos.z);
        std::shared_ptr<FreeRegion> childrenFree;
        if (attachInside) {
          if (!insideFree) {
            insideFree = std::make_shared<FreeRegion>();
            insideFree->outerBox = srcBB;
          }
          childrenFree = insideFree;
        } else {
          childrenFree = srcState.free;
        }

        candidates.clear();
        if (srcState.depth != def.size) {
          appendShuffledPoolTemplates(candidates, *targetPool, random);
        }
        if (fallbackPool) {
          appendShuffledPoolTemplates(candidates, *fallbackPool, random);
        }

        bool placedThisJigsaw = false;
        for (const StructurePoolElement *targetEl : candidates) {
          if (placedThisJigsaw ||
              targetEl->kind == StructurePoolElement::Kind::Empty) {
            break;
          }
          const StructureTemplate *targetTmpl =
              resolveElementTemplate(*targetEl, *templates);
          for (Rotation targetRot : shuffledRotations(random)) {
            if (placedThisJigsaw)
              break;
            elementShuffledJigsawsInto(targetJigsaws, *targetEl, *templates,
                                       Pos{0, 0, 0}, targetRot, random,
                                       targetTmpl);
            const BoundingBox hackBox = elementBoundingBox(
                *targetEl, *templates, Pos{0, 0, 0}, targetRot, targetTmpl);
            int expandTo = 0;
            if (def.useExpansionHack && hackBox.ySpan() <= 16) {
              for (const auto &tj : targetJigsaws) {
                const Direction td = tj.get().front;
                const Pos adj = tj.position().relative(td);
                if (!hackBox.isInside(adj.x, adj.y, adj.z))
                  continue;
                const std::string_view cPoolId =
                    resolvePoolAlias(def, tj.get().pool, aliases);
                if (const auto *cp = regs.findTemplatePool(cPoolId)) {
                  expandTo = std::max(
                      expandTo,
                      elementMaxYSpan(*cp, *templates, maxYSpanCache));
                  if (const auto *cfb = regs.findTemplatePool(cp->fallback)) {
                    expandTo = std::max(
                        expandTo,
                        elementMaxYSpan(*cfb, *templates, maxYSpanCache));
                  }
                }
              }
            }

            for (const auto &targetJig : targetJigsaws) {
              if (!jigsawCanAttach(srcInfo, targetJig.get()))
                continue;
              const Pos targetJigLocal = targetJig.position();
              const Pos rawBoxPos{targetJigPos.x - targetJigLocal.x,
                                  targetJigPos.y - targetJigLocal.y,
                                  targetJigPos.z - targetJigLocal.z};
              const BoundingBox rawBB = elementBoundingBox(
                  *targetEl, *templates, rawBoxPos, targetRot, targetTmpl);
              const bool targetRigid = targetEl->projectionRigid;
              const Pos step = Pos{0, 0, 0}.relative(srcDir);
              const int deltaY =
                  srcJigLocalY - targetJigLocal.y + step.y;
              int targetBoxY = 0;
              if (srcRigid && targetRigid) {
                targetBoxY = srcBoxY + deltaY;
              } else {
                if (cachedBaseHeight == std::numeric_limits<int>::min()) {
                  cachedBaseHeight = gen.getBaseHeight(
                      srcJigPos.x, srcJigPos.z, HeightmapType::WorldSurfaceWG,
                      worldSeed);
                }
                targetBoxY = cachedBaseHeight - targetJigLocal.y;
              }

              const int yOff = targetBoxY - rawBB.minY;
              BoundingBox targetBB = rawBB.moved(0, yOff, 0);
              const Pos targetBoxPos{rawBoxPos.x, rawBoxPos.y + yOff,
                                     rawBoxPos.z};
              if (expandTo > 0) {
                const int newSize =
                    std::max(expandTo + 1, targetBB.maxY - targetBB.minY);
                targetBB.encapsulate(
                    Pos{targetBB.minX, targetBB.minY + newSize, targetBB.minZ});
              }

              if (!childrenFree->fitsWithoutCollision(targetBB))
                continue;
              childrenFree->carve(targetBB);

              const int srcGDelta =
                  result.pieces[srcState.pieceIdx].groundLevelDelta;
              const int targetGDelta =
                  targetRigid ? (srcGDelta - deltaY) : 1;
              const std::size_t newIdx = result.pieces.size();
              result.pieces.push_back(
                  makePiece(*targetEl, targetBoxPos, targetGDelta, targetRot,
                            targetBB));

              int junctionY = 0;
              if (srcRigid) {
                junctionY = srcBoxY + srcJigLocalY;
              } else if (targetRigid) {
                junctionY = targetBoxY + targetJigLocal.y;
              } else {
                if (cachedBaseHeight == std::numeric_limits<int>::min()) {
                  cachedBaseHeight = gen.getBaseHeight(
                      srcJigPos.x, srcJigPos.z, HeightmapType::WorldSurfaceWG,
                      worldSeed);
                }
                junctionY = cachedBaseHeight + deltaY / 2;
              }

              result.pieces[srcState.pieceIdx].junctions.push_back(
                  JigsawJunction{targetJigPos.x,
                                 junctionY - srcJigLocalY + srcGDelta,
                                 targetJigPos.z, deltaY, targetRigid});
              result.pieces[newIdx].junctions.push_back(
                  JigsawJunction{srcJigPos.x,
                                 junctionY - targetJigLocal.y + targetGDelta,
                                 srcJigPos.z, -deltaY, srcRigid});

              if (srcState.depth + 1 <= def.size) {
                placing[srcJigsaw.get().placementPriority].push_back(
                    PieceState{newIdx, targetEl, childrenFree,
                               srcState.depth + 1});
              }
              placedThisJigsaw = true;
              break;
            }
          }
        }
      }
    };

    tryChildren(PieceState{0, &centerElement, outerFree, 0});
    while (!placing.empty()) {
      auto topIt = placing.begin();
      auto state = std::move(topIt->second.front());
      topIt->second.pop_front();
      if (topIt->second.empty())
        placing.erase(topIt);
      tryChildren(state);
    }
  }

  return result;
}

namespace {

std::vector<BlockState>
sampleNetherFossilNoiseColumn(const NoiseBasedChunkGenerator &gen,
                              RandomState &rs, int x, int z) {
  return gen.getBaseColumn(x, z, rs);
}

} // namespace

std::optional<StructureStart> generateStructureStart(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, const ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, int minY, int height) {
  const auto &regs = gen.registries();
  const auto *templates = regs.templateCache();
  if (def.type == StructureType::Jigsaw) {
    return generateJigsawStructureStart(def, gen, rs, structState, worldSeed,
                                        chunkPos, minY, height);
  }

  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);

  auto checkBiomeAt = [&](int bx, int by, int bz) -> bool {
    const auto biome =
        gen.biomeSource().getNoiseBiome(bx >> 2, by >> 2, bz >> 2, rs.sampler());
    for (const auto &sel : def.biomeSelectors) {
      if (regs.biomeMatches(biome, sel))
        return true;
    }
    return def.biomeSelectors.empty();
  };

  if (def.type == StructureType::BuriedTreasure) {
    const int bx = (chunkPos.x << 4) + 8;
    const int bz = (chunkPos.z << 4) + 8;
    const int by =
        gen.getBaseHeight(bx, bz, HeightmapType::OceanFloorWG, worldSeed) - 1;
    if (!checkBiomeAt(bx, by, bz))
      return std::nullopt;
    StructureStart start;
    start.structureId = def.id;
    start.chunkPos = chunkPos;
    start.terrainAdjustment = def.terrainAdjustment;
    StructurePiece p;
    p.kind = StructurePiece::Kind::ProceduralPiece;
    p.proceduralType = ProceduralPieceType::BuriedTreasure;
    const Pos offset{(chunkPos.x << 4) + 9, 90, (chunkPos.z << 4) + 9};
    p.boundingBox = BoundingBox{offset.x, offset.y, offset.z,
                                offset.x, offset.y, offset.z};
    p.position = offset;
    start.pieces.push_back(std::move(p));
    return start;
  }

  if (def.type == StructureType::Igloo && templates) {
    const int bx = (chunkPos.x << 4) + 8;
    const int bz = (chunkPos.z << 4) + 8;
    const int by =
        gen.getBaseHeight(bx, bz, HeightmapType::WorldSurfaceWG, worldSeed) - 1;
    if (!checkBiomeAt(bx, by, bz))
      return std::nullopt;
    const Rotation rot = static_cast<Rotation>(random.nextInt(4));
    const Pos anchor{chunkPos.x << 4, 90, chunkPos.z << 4};
    StructureStart start;
    start.structureId = def.id;
    start.chunkPos = chunkPos;
    start.terrainAdjustment = def.terrainAdjustment;

    auto addIglooPiece = [&](std::string_view tid, Pos pivot, Pos pos) {
      if (const auto *t = templates->getOrLoad(tid)) {
        StructurePiece p;
        p.kind = StructurePiece::Kind::ProceduralPiece;
        p.proceduralType = ProceduralPieceType::Igloo;
        p.templateId = std::string(tid);
        p.rotation = rot;
        p.pivot = pivot;
        p.position = pos;
        p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
        p.boundingBox = t->boundingBox(pos, rot, pivot, Mirror::None);
        start.pieces.push_back(std::move(p));
      }
    };
    if (random.nextDouble() < 0.5) {
      const int depth = random.nextInt(8) + 4;
      addIglooPiece("minecraft:igloo/bottom", Pos{3, 6, 7},
                    Pos{anchor.x, anchor.y - 3 - depth * 3, anchor.z - 2});
      for (int i = 0; i < depth - 1; ++i) {
        addIglooPiece("minecraft:igloo/middle", Pos{1, 3, 1},
                      Pos{anchor.x + 2, anchor.y - 3 - i * 3, anchor.z + 4});
      }
    }
    addIglooPiece("minecraft:igloo/top", Pos{3, 5, 5}, anchor);
    if (!start.pieces.empty())
      return start;
  }

  if (def.type == StructureType::NetherFossil && templates) {
    const int bx = (chunkPos.x << 4) + random.nextInt(16);
    const int bz = (chunkPos.z << 4) + random.nextInt(16);
    const int seaLevel = gen.settings().seaLevel;
    const WorldGenerationContext wgCtx{minY, height};
    int y = def.fossilHeight.sample(random, wgCtx);
    const std::vector<BlockState> column =
        sampleNetherFossilNoiseColumn(gen, rs, bx, bz);
    const int colMinY = std::max(gen.settings().minY, gen.minY());
    auto colAt = [&](int py) -> BlockState {
      const int idx = py - colMinY;
      if (idx >= 0 && static_cast<std::size_t>(idx) < column.size())
        return column[static_cast<std::size_t>(idx)];
      return Blocks::AIR.defaultState();
    };
    bool foundFloor = false;
    while (y > seaLevel && y - 1 >= minY) {
      const BlockState current = colAt(y);
      const BlockState below = colAt(--y);
      if (current.isAir() &&
          (below.is(Blocks::SOUL_SAND) ||
           faceSturdy(below, Direction::Up, SupportType::Full))) {
        foundFloor = true;
        break;
      }
    }
    if (!foundFloor || y <= seaLevel || y < minY || y >= minY + height ||
        !checkBiomeAt(bx, y, bz)) {
      return std::nullopt;
    }
    const Rotation rot = static_cast<Rotation>(random.nextInt(4));
    const int idx = random.nextInt(14) + 1;
    const std::string tid = "minecraft:nether_fossils/fossil_" + std::to_string(idx);
    if (const auto *t = templates->getOrLoad(tid)) {
      StructureStart start;
      start.structureId = def.id;
      start.chunkPos = chunkPos;
      start.terrainAdjustment = def.terrainAdjustment;
      StructurePiece p;
      p.kind = StructurePiece::Kind::ProceduralPiece;
      p.proceduralType = ProceduralPieceType::NetherFossil;
      p.templateId = tid;
      p.rotation = rot;
      p.position = Pos{bx, y, bz};
      p.overwriteAirOnly = true;
      p.boundingBox = t->boundingBox(p.position, rot, Pos{0, 0, 0}, Mirror::None);
      start.pieces.push_back(std::move(p));
      return start;
    }
  }

  switch (def.type) {
  case StructureType::DesertPyramid:
  case StructureType::JungleTemple:
  case StructureType::SwampHut:
  case StructureType::Shipwreck:
  case StructureType::OceanRuin:
  case StructureType::RuinedPortal:
    return generateSurfaceStructureStart(def, gen, rs, structState, worldSeed,
                                         chunkPos, minY, height);
  case StructureType::Mineshaft:
  case StructureType::Fortress:
  case StructureType::Stronghold:
    return generateDungeonStructureStart(def, gen, rs, structState, worldSeed,
                                         chunkPos, minY, height);
  case StructureType::OceanMonument:
    return generateOceanMonumentStart(def, gen, rs, structState, worldSeed,
                                      chunkPos, minY, height);
  case StructureType::EndCity:
  case StructureType::WoodlandMansion:
    return generateMansionOrEndCityStart(def, gen, rs, structState, worldSeed,
                                         chunkPos, minY, height);
  default:
    return std::nullopt;
  }
}

namespace {

void transformEntityVec3(double x, double y, double z, Mirror mirror,
                         Rotation rotation, Pos pivot, double &outX,
                         double &outY, double &outZ) noexcept {
  switch (mirror) {
  case Mirror::LeftRight:
    z = 1.0 - z;
    break;
  case Mirror::FrontBack:
    x = 1.0 - x;
    break;
  case Mirror::None:
    break;
  }
  const double px = static_cast<double>(pivot.x);
  const double pz = static_cast<double>(pivot.z);
  outY = y;
  switch (rotation) {
  case Rotation::Counterclockwise90:
    outX = px - pz + z;
    outZ = px + pz + 1.0 - x;
    return;
  case Rotation::Clockwise90:
    outX = px + pz + 1.0 - z;
    outZ = pz - px + x;
    return;
  case Rotation::Clockwise180:
    outX = px + px + 1.0 - x;
    outZ = pz + pz + 1.0 - z;
    return;
  case Rotation::None:
    outX = x;
    outZ = z;
    return;
  }
}

float wrapDegreesFloat(float angle) noexcept {
  float f = std::fmod(angle, 360.0f);
  if (f >= 180.0f)
    f -= 360.0f;
  if (f < -180.0f)
    f += 360.0f;
  return f;
}

float rotateAndMirrorEntityYaw(float oldYaw, Mirror mirror,
                               Rotation rotation) noexcept {
  const float angle = wrapDegreesFloat(oldYaw);
  float rotated = angle;
  switch (rotation) {
  case Rotation::Clockwise180:
    rotated = angle + 180.0f;
    break;
  case Rotation::Counterclockwise90:
    rotated = angle + 270.0f;
    break;
  case Rotation::Clockwise90:
    rotated = angle + 90.0f;
    break;
  case Rotation::None:
    break;
  }
  float mirrored = angle;
  switch (mirror) {
  case Mirror::FrontBack:
    mirrored = -angle;
    break;
  case Mirror::LeftRight:
    mirrored = 180.0f - angle;
    break;
  case Mirror::None:
    break;
  }
  return rotated + (mirrored - oldYaw);
}

void sanitizeTemplateEntityNbt(nbt::Tag &tag) {
  if (!tag.isCompound())
    return;
  const nbt::Tag *idTag = tag.get("id");
  const std::string id =
      (idTag && idTag->isString()) ? std::string(idTag->asStringView())
                                   : std::string{};
  if (id == "minecraft:armor_stand")
    return;

  tag.erase("Dimension");
  tag.erase("ForcedAge");
  tag.erase("Riches");
  tag.erase("Willing");

  if (id == "minecraft:cat") {
    tag.erase("CatType");
    tag.erase("OwnerUUID");
    tag.erase("variant");
  } else if (id == "minecraft:horse") {
    tag.erase("Variant");
    tag.erase("Bred");
    tag.erase("EatingHaystack");
    tag.erase("Tame");
    tag.erase("Temper");
  } else if (id == "minecraft:piglin_brute") {
    tag.erase("CannotHunt");
  } else if (id == "minecraft:villager") {
    if (const nbt::Tag *fl = tag.get("food_level"); fl && !tag.contains("FoodLevel")) {
      nbt::Tag flCopy = *fl;
      tag.put("FoodLevel", std::move(flCopy));
    }
    tag.erase("food_level");
    if (const nbt::Tag *lr = tag.get("lastRestock");
        lr && !tag.contains("LastRestock")) {
      nbt::Tag lrCopy = *lr;
      tag.put("LastRestock", std::move(lrCopy));
    }
    tag.erase("lastRestock");
  } else if (id == "minecraft:zombie_villager") {
    tag.erase("food_level");
    tag.erase("lastRestock");
    tag.erase("Inventory");
    tag.erase("CanBreakDoors");
  }
}

bool isRandomizableContainerState(const BlockState &state) noexcept {
  return state.is(Blocks::CHEST) || state.is(Blocks::TRAPPED_CHEST) ||
         state.is(Blocks::BARREL) || state.is(Blocks::DISPENSER) ||
         state.is(Blocks::DROPPER) || state.is(Blocks::HOPPER) ||
         state.is(Blocks::DECORATED_POT);
}

bool placeTemplateCore(std::string_view templateId,
                       std::string_view processorListId,
                       std::span<const StructureProcessor> inlineProcessors,
                       Pos position, Pos refPos, Rotation rotation,
                       Mirror mirror, Pos pivot, const BoundingBox &clipBounds,
                       LiquidSettings liquidSettings, bool overwriteAirOnly,
                       bool rigidProjection, bool ignoreEntities,
                       const StructureTemplateCache &templates,
                       const WorldgenRegistries &registries,
                       WorldGenRegion &region, RandomSource &rng,
                       bool useRngForBlockRot, int flags) {
  const auto *tmpl = templates.getOrLoad(templateId);
  if (!tmpl || tmpl->palettes.empty())
    return false;

  std::size_t palIdx = 0;
  if (tmpl->palettes.size() > 1) {
    if (useRngForBlockRot) {
      palIdx = static_cast<std::size_t>(
          rng.nextInt(static_cast<std::int32_t>(tmpl->palettes.size())));
    } else {
      LegacyRandomSource palRng(
          positionalSeedHash(position.x, position.y, position.z));
      palIdx = static_cast<std::size_t>(
          palRng.nextInt(static_cast<std::int32_t>(tmpl->palettes.size())));
    }
  }

  const auto &srcBlocks = tmpl->palettes[palIdx].blocks;
  std::vector<StructureBlockInfo> originals;
  std::vector<StructureBlockInfo> processed;
  originals.reserve(srcBlocks.size());
  processed.reserve(srcBlocks.size());

  // Collect processors in Java 26.1 `SinglePoolElement.getSettings` /
  // `LegacySinglePoolElement.getSettings` order:
  // - Single (!overwriteAirOnly):
  //   1. BlockIgnoreProcessor.STRUCTURE_BLOCK (plus raw STRUCTURE_VOID)
  //   2. JigsawReplacementProcessor
  //   3. processorList + inlineProcessors (Pass 1: processBlock)
  //   4. GravityProcessor (Projection.TERRAIN_MATCHING, when !rigidProjection)
  // - Legacy (overwriteAirOnly):
  //   1. (STRUCTURE_BLOCK popped from front; raw STRUCTURE_VOID still skipped)
  //   2. JigsawReplacementProcessor
  //   3. processorList + inlineProcessors (Pass 1: processBlock)
  //   4. GravityProcessor (Projection.TERRAIN_MATCHING, when !rigidProjection)
  //   5. BlockIgnoreProcessor.STRUCTURE_AND_AIR (drops AIR / STRUCTURE_BLOCK / STRUCTURE_VOID)
  // Followed by Pass 2 (finalizeProcessing: CappedProcessor) across the full
  // unclipped piece (`StructureTemplate.processBlockInfos:430-462`), BEFORE
  // clipping block writes to `clipBounds` (`StructureTemplate.placeInWorld:283`).
  std::vector<const StructureProcessor *> allProcs;
  if (!processorListId.empty() && processorListId != "minecraft:empty") {
    if (const auto *pl = registries.findProcessorList(processorListId)) {
      allProcs.reserve(pl->processors.size() + inlineProcessors.size());
      for (const auto &proc : pl->processors)
        allProcs.push_back(&proc);
    }
  }
  for (const auto &proc : inlineProcessors)
    allProcs.push_back(&proc);

  for (const auto &b : srcBlocks) {
    if (b.state.is(Blocks::STRUCTURE_VOID) ||
        (!overwriteAirOnly && b.state.is(Blocks::STRUCTURE_BLOCK))) {
      continue;
    }
    const Pos tp =
        StructureTemplate::transformPos(b.pos, mirror, rotation, pivot);
    const Pos worldPos{tp.x + position.x, tp.y + position.y, tp.z + position.z};

    // 对齐 Java 26.1 `StructureTemplate.processBlockInfos` (lines 440-461) 与
    // `JigsawReplacementProcessor.processBlock` (lines 38-57)：
    // 模板块在经过 JigsawReplacementProcessor 与全部 StructureProcessor 时
    // 保持原始（未镜像、未旋转）方块状态，待全部处理器完成后再于放置阶段
    // 统一施加 `mirror` 与 `rotation`（`StructureTemplate.placeInWorld:285`）。
    // 若 JIGSAW 缺少 NBT，原版保留该拼图方块；若 `final_state` 解析失败或为
    // `minecraft:structure_void`，原版返回 null 丢弃该方块以保留既有地形。
    StructureBlockInfo proc = b;
    proc.pos = worldPos;
    if (proc.state.is(Blocks::JIGSAW)) {
      if (proc.nbt.has_value() && proc.nbt->isCompound()) {
        std::string finalName = "minecraft:air";
        if (const auto *fs = proc.nbt->get("final_state");
            fs && fs->isString()) {
          finalName = fs->asString();
        }
        const auto parsed = tryParseBlockStateString(finalName);
        if (!parsed.has_value() || parsed->is(Blocks::STRUCTURE_VOID)) {
          continue;
        }
        proc.state = *parsed;
        proc.nbt.reset();
      }
    }

    bool keep = true;
    for (const StructureProcessor *p : allProcs) {
      if (p->kind == StructureProcessor::Kind::Nop ||
          p->kind == StructureProcessor::Kind::Capped) {
        continue;
      }
      if (!processSingleBlockWithProcessor(*p, region, b, proc, refPos, rng,
                                           useRngForBlockRot)) {
        keep = false;
        break;
      }
    }
    if (!keep)
      continue;

    // `Projection.TERRAIN_MATCHING` adds `GravityProcessor(WORLD_SURFACE_WG, -1)`
    // AFTER `this.processors` (`SinglePoolElement.java:182-183`).
    if (!rigidProjection) {
      if (region.getChunkIfAllowed(proc.pos.x >> 4, proc.pos.z >> 4,
                                   ChunkStatusId::Empty) != nullptr) {
        const int h = region.getHeight(HeightmapType::WorldSurfaceWG,
                                       proc.pos.x, proc.pos.z);
        // `ProtoChunk::getHeight` 已是 `firstAvailable - 1`，等价于 Java `getHeight(WORLD_SURFACE_WG) - 1`。
        proc.pos.y = h + b.pos.y;
      }
    }

    // `LegacySinglePoolElement.getSettings` appends `BlockIgnoreProcessor.STRUCTURE_AND_AIR`
    // at the end of the processor chain (`LegacySinglePoolElement.java:36-39`),
    // so AIR produced by JigsawReplacementProcessor (or other processors) is dropped
    // rather than erasing existing terrain.
    if (overwriteAirOnly &&
        (proc.state.is(Blocks::AIR) || proc.state.is(Blocks::STRUCTURE_BLOCK) ||
         proc.state.is(Blocks::STRUCTURE_VOID))) {
      continue;
    }

    originals.push_back(b);
    processed.push_back(std::move(proc));
  }

  for (const StructureProcessor *p : allProcs) {
    if (p->kind == StructureProcessor::Kind::Capped) {
      applyCappedProcessorPass(*p, region, position, refPos, processed,
                               originals, rng, useRngForBlockRot);
    }
  }

  auto packTemplatePosKey = [](Pos p) noexcept -> std::uint64_t {
    constexpr std::uint64_t kHorizMask = (1ULL << 26) - 1ULL;
    constexpr std::uint64_t kYMask = (1ULL << 12) - 1ULL;
    const std::uint64_t ux =
        static_cast<std::uint64_t>(static_cast<std::int64_t>(p.x)) & kHorizMask;
    const std::uint64_t uy =
        static_cast<std::uint64_t>(static_cast<std::int64_t>(p.y)) & kYMask;
    const std::uint64_t uz =
        static_cast<std::uint64_t>(static_cast<std::int64_t>(p.z)) & kHorizMask;
    return (ux << 38) | (uz << 12) | uy;
  };
  auto isWaterloggableContainer = [](const BlockState &state) noexcept -> bool {
    if (!state.hasProperty("waterlogged"))
      return false;
    // SlabBlock.placeLiquid rejects double slabs.
    if (state.hasProperty("type") && state.getView("type") == "double")
      return false;
    return true;
  };
  // Matches Java 26.1 `SimpleWaterloggedBlock.placeLiquid` (`SimpleWaterloggedBlock.java:25-36`)
  // and `WorldGenRegion` 0-delay proto-chunk fluid tick scheduling.
  auto placeTemplateWaterFluid = [&](Pos pos, const BlockState &state,
                                     const FluidState &fluid) -> bool {
    if (!isWaterloggableContainer(state))
      return false;
    if (state.getView("waterlogged") != "false")
      return false;
    if (!fluid.isSourceOfType(Fluids::water()))
      return false;
    BlockState next = state.with("waterlogged", "true");
    if ((state.is(Blocks::CAMPFIRE) || state.is(Blocks::SOUL_CAMPFIRE) ||
         (state.hasProperty("lit") && state.hasProperty("candles"))) &&
        next.hasProperty("lit")) {
      next = next.with("lit", "false");
    }
    (void)region.setBlockState(pos.x, pos.y, pos.z, next, 3);
    if (region.ensureCanWrite(pos.x, pos.y, pos.z)) {
      if (BaseChunk *chunk = region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4,
                                                      ChunkStatusId::Empty)) {
        if (chunk->isProtoChunk()) {
          static_cast<ProtoChunk *>(chunk)->fluidTicks().push_back(
              terrain::SavedTick{std::string(Fluids::water().name()), pos.x,
                                 pos.y, pos.z, 0, 0});
        }
      }
    }
    return true;
  };

  const bool applyWaterlogging =
      (liquidSettings == LiquidSettings::ApplyWaterlogging);
  std::vector<Pos> toFill;
  std::unordered_set<std::uint64_t> lockedFluids;
  if (applyWaterlogging) {
    toFill.reserve(processed.size());
  }

  bool anyPlaced = false;
  for (std::size_t i = 0; i < processed.size(); ++i) {
    const auto &info = processed[i];
    if (!clipBounds.isInside(info.pos.x, info.pos.y, info.pos.z))
      continue;
    const FluidState previousFluidState =
        applyWaterlogging
            ? region.getFluidState(info.pos.x, info.pos.y, info.pos.z)
            : FluidState{};
    BlockState targetState = transformBlockState(info.state, mirror, rotation);
    if (region.setBlockState(info.pos.x, info.pos.y, info.pos.z, targetState,
                             flags)) {
      anyPlaced = true;
      if (info.nbt.has_value() && info.nbt->isCompound()) {
        nbt::Tag beTag = *info.nbt;
        beTag.put("x", nbt::Tag::makeInt(info.pos.x));
        beTag.put("y", nbt::Tag::makeInt(info.pos.y));
        beTag.put("z", nbt::Tag::makeInt(info.pos.z));
        if (beTag.get("LootTable") != nullptr &&
            beTag.get("LootTableSeed") == nullptr &&
            isRandomizableContainerState(targetState)) {
          beTag.put("LootTableSeed", nbt::Tag::makeLong(rng.nextLong()));
        }
        if (beTag.get("id") == nullptr) {
          std::string_view idStr = "minecraft:chest";
          if (targetState.is(Blocks::TRAPPED_CHEST))
            idStr = "minecraft:trapped_chest";
          else if (targetState.is(Blocks::BARREL))
            idStr = "minecraft:barrel";
          else if (targetState.is(Blocks::DISPENSER))
            idStr = "minecraft:dispenser";
          else if (targetState.is(Blocks::DROPPER))
            idStr = "minecraft:dropper";
          else if (targetState.is(Blocks::HOPPER))
            idStr = "minecraft:hopper";
          else if (targetState.is(Blocks::DECORATED_POT))
            idStr = "minecraft:decorated_pot";
          else if (targetState.is(Blocks::SUSPICIOUS_SAND) ||
                   targetState.is(Blocks::SUSPICIOUS_GRAVEL))
            idStr = "minecraft:brushable_block";
          beTag.put("id", nbt::Tag::makeString(idStr));
        }
        (void)region.addPendingBlockEntity(std::move(beTag));
      }

      // Matches Java 26.1 `StructureTemplate.placeInWorld` (`StructureTemplate.java:309-318`).
      if (applyWaterlogging) {
        if (fluidStateOf(targetState).isSource()) {
          lockedFluids.insert(packTemplatePosKey(info.pos));
        } else if (isWaterloggableContainer(targetState)) {
          (void)placeTemplateWaterFluid(info.pos, targetState,
                                        previousFluidState);
          if (!previousFluidState.isSource()) {
            toFill.push_back(info.pos);
          }
        }
      }
    }
  }

  // Matches Java 26.1 `StructureTemplate.placeInWorld` second waterlogging pass
  // (`StructureTemplate.java:323-352`): iteratively waterlog blocks placed into
  // non-source fluid when adjacent (UP/NORTH/EAST/SOUTH/WEST) to non-template
  // source water.
  if (applyWaterlogging && !toFill.empty()) {
    static constexpr std::array<Pos, 5> kWaterlogDirs{
        Pos{0, 1, 0}, Pos{0, 0, -1}, Pos{1, 0, 0}, Pos{0, 0, 1},
        Pos{-1, 0, 0}};
    bool filled = true;
    while (filled && !toFill.empty()) {
      filled = false;
      for (auto it = toFill.begin(); it != toFill.end();) {
        const Pos pos = *it;
        FluidState toPlace = region.getFluidState(pos.x, pos.y, pos.z);
        for (std::size_t di = 0; di < kWaterlogDirs.size() && !toPlace.isSource();
             ++di) {
          const Pos nb{pos.x + kWaterlogDirs[di].x, pos.y + kWaterlogDirs[di].y,
                       pos.z + kWaterlogDirs[di].z};
          if (nb.y < region.minY() || nb.y >= region.maxY() ||
              region.getChunkIfAllowed(nb.x >> 4, nb.z >> 4,
                                       ChunkStatusId::Empty) == nullptr) {
            continue;
          }
          const FluidState neighbor = region.getFluidState(nb.x, nb.y, nb.z);
          if (neighbor.isSource() &&
              !lockedFluids.contains(packTemplatePosKey(nb))) {
            toPlace = neighbor;
          }
        }
        if (toPlace.isSource()) {
          const BlockState curState = region.getBlockState(pos.x, pos.y, pos.z);
          if (isWaterloggableContainer(curState)) {
            (void)placeTemplateWaterFluid(pos, curState, toPlace);
            filled = true;
            it = toFill.erase(it);
            continue;
          }
        }
        ++it;
      }
    }
  }

  if (!ignoreEntities && !tmpl->entities.empty()) {
    const std::uint64_t tidHash = std::hash<std::string_view>{}(templateId);
    for (std::size_t ei = 0; ei < tmpl->entities.size(); ++ei) {
      const auto &entityInfo = tmpl->entities[ei];
      if (!entityInfo.nbt.isCompound())
        continue;
      const Pos tpBlock = StructureTemplate::transformPos(
          entityInfo.blockPos, mirror, rotation, pivot);
      const Pos worldBlock{tpBlock.x + position.x, tpBlock.y + position.y,
                           tpBlock.z + position.z};
      if (!clipBounds.isInside(worldBlock.x, worldBlock.y, worldBlock.z))
        continue;

      double rx = 0.0, ry = 0.0, rz = 0.0;
      transformEntityVec3(entityInfo.x, entityInfo.y, entityInfo.z, mirror,
                          rotation, pivot, rx, ry, rz);
      const double wx = rx + static_cast<double>(position.x);
      const double wy = ry + static_cast<double>(position.y);
      const double wz = rz + static_cast<double>(position.z);

      nbt::Tag entTag = entityInfo.nbt;
      entTag.put("Pos", nbt::Tag::makeList(
                            6, {nbt::Tag::makeDouble(wx),
                                nbt::Tag::makeDouble(wy),
                                nbt::Tag::makeDouble(wz)}));

      float oldYaw = 0.0f;
      float oldPitch = 0.0f;
      if (const nbt::Tag *rotTag = entTag.get("Rotation");
          rotTag && rotTag->isList() && rotTag->asList().size() >= 2) {
        oldYaw = static_cast<float>(rotTag->asList()[0].asReal());
        oldPitch = static_cast<float>(rotTag->asList()[1].asReal());
      }
      const float newYaw = rotateAndMirrorEntityYaw(oldYaw, mirror, rotation);
      entTag.put("Rotation", nbt::Tag::makeList(
                                 5, {nbt::Tag::makeFloat(newYaw),
                                     nbt::Tag::makeFloat(oldPitch)}));

      const std::uint64_t uuidSeed =
          static_cast<std::uint64_t>(region.seed()) ^
          positionalSeedHash(worldBlock.x, worldBlock.y, worldBlock.z) ^
          positionalSeedHash(position.x, position.y, position.z) ^
          (tidHash * 0x9e3779b97f4a7c15ULL) ^
          (static_cast<std::uint64_t>(ei + 1) * 0xbf58476d1ce4e5b9ULL);
      const Seed128bit uuidBits = random_support::upgradeSeedTo128bit(uuidSeed);
      std::int32_t u0 = static_cast<std::int32_t>(
          static_cast<std::uint64_t>(uuidBits.seedHi) >> 32);
      const std::int32_t u1 = static_cast<std::int32_t>(
          static_cast<std::uint64_t>(uuidBits.seedHi) & 0xFFFFFFFFULL);
      const std::int32_t u2 = static_cast<std::int32_t>(
          static_cast<std::uint64_t>(uuidBits.seedLo) >> 32);
      const std::int32_t u3 = static_cast<std::int32_t>(
          static_cast<std::uint64_t>(uuidBits.seedLo) & 0xFFFFFFFFULL);
      if (u0 == 0 && u1 == 0 && u2 == 0 && u3 == 0)
        u0 = 1;
      entTag.put("UUID", nbt::Tag::makeIntArray({u0, u1, u2, u3}));

      sanitizeTemplateEntityNbt(entTag);
      if (region.addFreshEntity(std::move(entTag)))
        anyPlaced = true;
    }
  }
  return anyPlaced;
}

void placeBuriedTreasurePiece(const StructurePiece &piece,
                              WorldGenRegion &region,
                              const BoundingBox &chunkBounds,
                              RandomSource &rng) {
  const int bx = piece.boundingBox.minX;
  const int bz = piece.boundingBox.minZ;
  if (region.getChunkIfAllowed(bx >> 4, bz >> 4, ChunkStatusId::Empty) ==
      nullptr) {
    return;
  }
  const int y =
      region.getHeight(HeightmapType::OceanFloorWG, bx, bz) + 1;
  Pos pos{bx, y, bz};

  auto isLiquid = [](const BlockState &st) noexcept {
    return st.is(Blocks::WATER) || st.is(Blocks::LAVA);
  };
  constexpr std::array<Direction, 6> kAllDirs{
      Direction::Down, Direction::Up,   Direction::North,
      Direction::South, Direction::West, Direction::East};

  while (pos.y > region.minY()) {
    const BlockState currentState = region.getBlockState(pos.x, pos.y, pos.z);
    const BlockState belowState = region.getBlockState(pos.x, pos.y - 1, pos.z);
    if (belowState.is(Blocks::SANDSTONE) || belowState.is(Blocks::STONE) ||
        belowState.is(Blocks::ANDESITE) || belowState.is(Blocks::GRANITE) ||
        belowState.is(Blocks::DIORITE)) {
      const BlockState softState =
          (!currentState.isAir() && !isLiquid(currentState))
              ? currentState
              : Blocks::SAND.defaultState();
      for (Direction dir : kAllDirs) {
        const Pos rel = pos.relative(dir);
        if (rel.y < region.minY() || rel.y >= region.maxY() ||
            region.getChunkIfAllowed(rel.x >> 4, rel.z >> 4,
                                     ChunkStatusId::Empty) == nullptr) {
          continue;
        }
        const BlockState relState = region.getBlockState(rel.x, rel.y, rel.z);
        if (relState.isAir() || isLiquid(relState)) {
          const Pos belowRel = rel.relative(Direction::Down);
          const BlockState belowRelState =
              (belowRel.y >= region.minY())
                  ? region.getBlockState(belowRel.x, belowRel.y, belowRel.z)
                  : Blocks::AIR.defaultState();
          const BlockState fill =
              ((belowRelState.isAir() || isLiquid(belowRelState)) &&
               dir != Direction::Up)
                  ? belowState
                  : softState;
          if (chunkBounds.isInside(rel.x, rel.y, rel.z))
            (void)region.setBlockState(rel.x, rel.y, rel.z, fill, 3);
        }
      }
      (void)createChest(region, chunkBounds, rng, pos,
                        "minecraft:chests/buried_treasure", std::nullopt);
      return;
    }
    --pos.y;
  }
}

void placeIglooPiece(const StructurePiece &piece,
                     const StructureTemplateCache &templates,
                     const WorldgenRegistries &registries,
                     WorldGenRegion &region, const BoundingBox &chunkBounds,
                     RandomSource &rng) {
  Pos offset{0, 0, 0};
  if (piece.templateId == "minecraft:igloo/middle")
    offset = Pos{2, -3, 4};
  else if (piece.templateId == "minecraft:igloo/bottom")
    offset = Pos{0, -3, -2};

  const Pos entDelta = StructureTemplate::transformPos(
      Pos{3 - offset.x, 0, -offset.z}, piece.mirror, piece.rotation,
      piece.pivot);
  const Pos entrancePos{piece.position.x + entDelta.x,
                        piece.position.y + entDelta.y,
                        piece.position.z + entDelta.z};
  int height = 90;
  if (region.getChunkIfAllowed(entrancePos.x >> 4, entrancePos.z >> 4,
                               ChunkStatusId::Empty) != nullptr) {
    height = region.getHeight(HeightmapType::WorldSurfaceWG, entrancePos.x,
                              entrancePos.z) +
             1;
  }
  const Pos placedPos{piece.position.x, piece.position.y + (height - 90 - 1),
                      piece.position.z};

  (void)placeTemplateCore(
      piece.templateId, piece.processorListId, piece.inlineProcessors,
      placedPos, placedPos, piece.rotation, piece.mirror, piece.pivot,
      chunkBounds, LiquidSettings::IgnoreWaterlogging, false, true,
      piece.ignoreEntities, templates, registries, region, rng, false, 18);

  forEachTemplateDataMarker(
      piece.templateId, placedPos, piece.rotation, piece.mirror, piece.pivot,
      chunkBounds, templates, [&](std::string_view metadata, Pos worldPos) {
        if (metadata == "chest") {
          (void)region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                                     Blocks::AIR.defaultState(), 3);
          const Pos chestPos{worldPos.x, worldPos.y - 1, worldPos.z};
          if (chunkBounds.isInside(chestPos.x, chestPos.y, chestPos.z) &&
              region.getBlockState(chestPos.x, chestPos.y, chestPos.z)
                  .is(Blocks::CHEST)) {
            nbt::Tag be = nbt::Tag::makeCompound();
            be.put("id", nbt::Tag::makeString("minecraft:chest"));
            be.put("x", nbt::Tag::makeInt(chestPos.x));
            be.put("y", nbt::Tag::makeInt(chestPos.y));
            be.put("z", nbt::Tag::makeInt(chestPos.z));
            be.put("LootTable",
                   nbt::Tag::makeString("minecraft:chests/igloo_chest"));
            be.put("LootTableSeed", nbt::Tag::makeLong(rng.nextLong()));
            (void)region.addPendingBlockEntity(std::move(be));
          }
        }
      });

  if (piece.templateId == "minecraft:igloo/top") {
    const Pos tdDelta = StructureTemplate::transformPos(
        Pos{3, 0, 5}, piece.mirror, piece.rotation, piece.pivot);
    const Pos trapDoorPos{placedPos.x + tdDelta.x, placedPos.y + tdDelta.y,
                          placedPos.z + tdDelta.z};
    if (chunkBounds.isInside(trapDoorPos.x, trapDoorPos.y, trapDoorPos.z) &&
        trapDoorPos.y - 1 >= region.minY()) {
      const BlockState belowState = region.getBlockState(
          trapDoorPos.x, trapDoorPos.y - 1, trapDoorPos.z);
      if (!belowState.isAir() && !belowState.is(Blocks::LADDER)) {
        (void)region.setBlockState(trapDoorPos.x, trapDoorPos.y, trapDoorPos.z,
                                   Blocks::SNOW_BLOCK.defaultState(), 3);
      }
    }
  }
}

void placeNetherFossilPiece(const StructurePiece &piece,
                            const StructureTemplateCache &templates,
                            const WorldgenRegistries &registries,
                            WorldGenRegion &region,
                            const BoundingBox &chunkBounds, RandomSource &rng) {
  const auto *tmpl = templates.getOrLoad(piece.templateId);
  if (!tmpl)
    return;
  (void)placeTemplateCore(
      piece.templateId, piece.processorListId, piece.inlineProcessors,
      piece.position, piece.position, piece.rotation, piece.mirror, piece.pivot,
      chunkBounds, piece.liquidSettings, /*overwriteAirOnly=*/true, true,
      piece.ignoreEntities, templates, registries, region, rng, false, 18);

  const BoundingBox fossilBB = tmpl->boundingBox(
      piece.position, piece.rotation, piece.pivot, piece.mirror);
  auto positionalRandom =
      LegacyRandomSource(region.seed())
          .forkPositional()
          .at(fossilBB.centerX(), fossilBB.centerY(), fossilBB.centerZ());
  if (positionalRandom.nextFloat() < 0.5f) {
    const int x = fossilBB.minX + positionalRandom.nextInt(fossilBB.xSpan());
    const int y = fossilBB.minY;
    const int z = fossilBB.minZ + positionalRandom.nextInt(fossilBB.zSpan());
    if (chunkBounds.isInside(x, y, z) &&
        region.getBlockState(x, y, z).isAir()) {
      const Rotation ghastRot =
          static_cast<Rotation>(positionalRandom.nextInt(4));
      const BlockState ghastState =
          rotateSingleState(Blocks::DRIED_GHAST.defaultState(), ghastRot);
      (void)region.setBlockState(x, y, z, ghastState, 2);
    }
  }
}

} // namespace

void placeStructurePieceBlocks(const StructurePiece &piece,
                               const StructureTemplateCache &templates,
                               const WorldgenRegistries &registries,
                               WorldGenRegion &region,
                               const BoundingBox &chunkBounds,
                               RandomSource &rng) {
  if (!piece.boundingBox.intersects(chunkBounds))
    return;

  if (piece.kind == StructurePiece::Kind::SimpleBoxFill) {
    if (chunkBounds.isInside(piece.position.x, piece.position.y,
                           piece.position.z)) {
      region.setBlockState(piece.position.x, piece.position.y, piece.position.z,
                           piece.fillBlock, 2);
    }
    return;
  }

  if (piece.kind == StructurePiece::Kind::ProceduralPiece) {
    switch (piece.proceduralType) {
    case ProceduralPieceType::None:
      return;
    case ProceduralPieceType::DesertPyramid:
    case ProceduralPieceType::JungleTemple:
    case ProceduralPieceType::SwampHut:
    case ProceduralPieceType::Shipwreck:
    case ProceduralPieceType::OceanRuin:
    case ProceduralPieceType::RuinedPortal:
      placeSurfaceStructurePiece(piece, templates, registries, region,
                                 chunkBounds, rng);
      return;
    case ProceduralPieceType::MineshaftRoom:
    case ProceduralPieceType::MineshaftCorridor:
    case ProceduralPieceType::MineshaftCrossing:
    case ProceduralPieceType::MineshaftStairs:
    case ProceduralPieceType::FortressBridgeCrossing:
    case ProceduralPieceType::FortressBridgeEndFiller:
    case ProceduralPieceType::FortressBridgeStraight:
    case ProceduralPieceType::FortressCastleCorridorStairs:
    case ProceduralPieceType::FortressCastleCorridorTBalcony:
    case ProceduralPieceType::FortressCastleEntrance:
    case ProceduralPieceType::FortressCastleSmallCorridor:
    case ProceduralPieceType::FortressCastleSmallCorridorCrossing:
    case ProceduralPieceType::FortressCastleSmallCorridorLeftTurn:
    case ProceduralPieceType::FortressCastleSmallCorridorRightTurn:
    case ProceduralPieceType::FortressCastleStalkRoom:
    case ProceduralPieceType::FortressMonsterThrone:
    case ProceduralPieceType::FortressRoomCrossing:
    case ProceduralPieceType::FortressStairsRoom:
    case ProceduralPieceType::FortressStart:
    case ProceduralPieceType::StrongholdChestCorridor:
    case ProceduralPieceType::StrongholdFillerCorridor:
    case ProceduralPieceType::StrongholdFiveCrossing:
    case ProceduralPieceType::StrongholdLeftTurn:
    case ProceduralPieceType::StrongholdLibrary:
    case ProceduralPieceType::StrongholdPortalRoom:
    case ProceduralPieceType::StrongholdPrisonHall:
    case ProceduralPieceType::StrongholdRightTurn:
    case ProceduralPieceType::StrongholdRoomCrossing:
    case ProceduralPieceType::StrongholdStairsDown:
    case ProceduralPieceType::StrongholdStart:
    case ProceduralPieceType::StrongholdStraight:
    case ProceduralPieceType::StrongholdStraightStairsDown:
      placeDungeonStructurePiece(piece, templates, registries, region,
                                 chunkBounds, rng);
      return;
    case ProceduralPieceType::MonumentBuilding:
    case ProceduralPieceType::MonumentCoreRoom:
    case ProceduralPieceType::MonumentDoubleXRoom:
    case ProceduralPieceType::MonumentDoubleXYRoom:
    case ProceduralPieceType::MonumentDoubleYRoom:
    case ProceduralPieceType::MonumentDoubleYZRoom:
    case ProceduralPieceType::MonumentDoubleZRoom:
    case ProceduralPieceType::MonumentEntryRoom:
    case ProceduralPieceType::MonumentPenthouse:
    case ProceduralPieceType::MonumentSimpleRoom:
    case ProceduralPieceType::MonumentSimpleTopRoom:
    case ProceduralPieceType::MonumentWingRoom:
      placeOceanMonumentPiece(piece, templates, registries, region, chunkBounds,
                              rng);
      return;
    case ProceduralPieceType::EndCity:
    case ProceduralPieceType::WoodlandMansion:
      placeMansionOrEndCityPiece(piece, templates, registries, region,
                                 chunkBounds, rng);
      return;
    case ProceduralPieceType::BuriedTreasure:
      placeBuriedTreasurePiece(piece, region, chunkBounds, rng);
      return;
    case ProceduralPieceType::Igloo:
      placeIglooPiece(piece, templates, registries, region, chunkBounds, rng);
      return;
    case ProceduralPieceType::NetherFossil:
      placeNetherFossilPiece(piece, templates, registries, region, chunkBounds,
                             rng);
      return;
    }
    return;
  }

  const Pos refPos = piece.referencePos.value_or(piece.position);
  if (piece.kind == StructurePiece::Kind::TemplatePlacement) {
    if (piece.templateId.starts_with("minecraft:igloo/")) {
      placeIglooPiece(piece, templates, registries, region, chunkBounds, rng);
      return;
    }
    if (piece.templateId.starts_with("minecraft:nether_fossils/")) {
      placeNetherFossilPiece(piece, templates, registries, region, chunkBounds,
                             rng);
      return;
    }
  }

  if (!piece.poolChildren.empty()) {
    for (const auto &child : piece.poolChildren) {
      if (child.isFeature || child.templateId.empty())
        continue;
      (void)placeTemplateCore(
          child.templateId, child.processorListId, child.inlineProcessors,
          piece.position, refPos, piece.rotation, piece.mirror, piece.pivot,
          chunkBounds, child.overrideLiquidSettings.value_or(piece.liquidSettings),
          child.overwriteAirOnly, piece.rigidProjection, piece.ignoreEntities,
          templates, registries, region, rng, false, 18);
    }
    return;
  }

  (void)placeTemplateCore(
      piece.templateId, piece.processorListId, piece.inlineProcessors,
      piece.position, refPos, piece.rotation, piece.mirror, piece.pivot,
      chunkBounds, piece.liquidSettings, piece.overwriteAirOnly,
      piece.rigidProjection, piece.ignoreEntities, templates, registries,
      region, rng, false, 18);
}

bool placeStructureTemplateWithProcessors(
    std::string_view templateId, std::string_view processorListId,
    Pos position, Rotation rotation, Mirror mirror, Pos pivot,
    const BoundingBox &clipBounds, LiquidSettings liquidSettings,
    const StructureTemplateCache &templates,
    const WorldgenRegistries &registries, WorldGenRegion &region,
    RandomSource &rng, bool useRngForBlockRot, int flags) {
  return placeTemplateCore(templateId, processorListId, {}, position, position,
                           rotation, mirror, pivot, clipBounds, liquidSettings,
                           false, true, false, templates, registries, region,
                           rng, useRngForBlockRot, flags);
}

bool placeStructureTemplateWithCustomProcessors(
    std::string_view templateId,
    std::span<const StructureProcessor> inlineProcessors, Pos position,
    Rotation rotation, Mirror mirror, Pos pivot, const BoundingBox &clipBounds,
    LiquidSettings liquidSettings, const StructureTemplateCache &templates,
    const WorldgenRegistries &registries, WorldGenRegion &region,
    RandomSource &rng, bool overwriteAirOnly, bool useRngForBlockRot,
    int flags, std::string_view processorListId) {
  return placeTemplateCore(templateId, processorListId, inlineProcessors,
                           position, position, rotation, mirror, pivot,
                           clipBounds, liquidSettings, overwriteAirOnly, true,
                           false, templates, registries, region, rng,
                           useRngForBlockRot, flags);
}

void forEachTemplateDataMarker(
    std::string_view templateId, Pos position, Rotation rotation, Mirror mirror,
    Pos pivot, const BoundingBox &clipBounds,
    const StructureTemplateCache &templates,
    const std::function<void(std::string_view metadata, Pos worldPos)>
        &callback) {
  if (!callback)
    return;
  const auto *tmpl = templates.getOrLoad(templateId);
  if (!tmpl || tmpl->palettes.empty())
    return;
  for (const auto &b : tmpl->palettes.front().blocks) {
    if (!b.state.is(Blocks::STRUCTURE_BLOCK) || !b.nbt.has_value())
      continue;
    const nbt::Tag *modeTag = b.nbt->get("mode");
    if (!modeTag || !modeTag->isString() || modeTag->asStringView() != "DATA")
      continue;
    const Pos tp =
        StructureTemplate::transformPos(b.pos, mirror, rotation, pivot);
    const Pos worldPos{tp.x + position.x, tp.y + position.y, tp.z + position.z};
    if (!clipBounds.isInside(worldPos.x, worldPos.y, worldPos.z))
      continue;
    const nbt::Tag *metaTag = b.nbt->get("metadata");
    const std::string_view metadata =
        (metaTag && metaTag->isString()) ? metaTag->asStringView()
                                         : std::string_view{};
    callback(metadata, worldPos);
  }
}

} // namespace tuff::worldgen
