#include "tuff/world/level/advancement_system.hpp"

#include "tuff/core/json.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/storage/world_layout.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace tuff::adv {
namespace {

std::string normalizeId(std::string_view raw) {
  if (raw.empty())
    return {};
  if (raw.find(':') != std::string_view::npos)
    return std::string(raw);
  std::string out;
  out.reserve(10 + raw.size());
  out.append("minecraft:");
  out.append(raw);
  return out;
}

std::string stripNamespaceOrNormalizeTag(std::string_view raw) {
  if (raw.empty())
    return {};
  if (raw.front() == '#')
    raw.remove_prefix(1);
  return normalizeId(raw);
}

std::int64_t currentEpochMillis() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// Proleptic Gregorian signed civil-days conversions (Howard Hinnant algorithm),
// matching java.time.LocalDate.toEpochDay() / Instant for both pre-1970 and
// post-1970 dates identically across POSIX and Windows.
std::int64_t daysFromCivil(std::int64_t y, unsigned m, unsigned d) noexcept {
  y -= (m <= 2u) ? 1LL : 0LL;
  const std::int64_t era = (y >= 0 ? y : y - 399LL) / 400LL;
  const unsigned yoe = static_cast<unsigned>(y - era * 400LL);
  const unsigned doy =
      (153u * (m + (m > 2u ? static_cast<unsigned>(-3) : 9u)) + 2u) / 5u + d -
      1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  return era * 146097LL + static_cast<std::int64_t>(doe) - 719468LL;
}

void civilFromDays(std::int64_t z, int &year, int &mon, int &day) noexcept {
  z += 719468LL;
  const std::int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
  const unsigned doe = static_cast<unsigned>(z - era * 146097LL);
  const unsigned yoe =
      (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
  std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400LL;
  const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
  const unsigned mp = (5u * doy + 2u) / 153u;
  const unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
  const unsigned m = mp + (mp < 10u ? 3u : static_cast<unsigned>(-9));
  y += (m <= 2u) ? 1LL : 0LL;
  year = static_cast<int>(y);
  mon = static_cast<int>(m);
  day = static_cast<int>(d);
}

void splitUtcSeconds(std::int64_t sec, int &year, int &mon, int &day, int &hour,
                     int &min, int &second) noexcept {
  std::int64_t days = sec / 86400LL;
  std::int64_t rem = sec % 86400LL;
  if (rem < 0) {
    rem += 86400LL;
    --days;
  }
  civilFromDays(days, year, mon, day);
  hour = static_cast<int>(rem / 3600LL);
  min = static_cast<int>((rem % 3600LL) / 60LL);
  second = static_cast<int>(rem % 60LL);
}

// ---------------------------------------------------------------------------
// Atomic file write helpers (same-directory exclusive temp + rename)
// ---------------------------------------------------------------------------

std::uint64_t processRandomPrefix() {
  static const std::uint64_t prefix = [] {
    try {
      std::random_device device;
      return (static_cast<std::uint64_t>(device()) << 32) ^
             static_cast<std::uint64_t>(device());
    } catch (const std::exception &) {
      return static_cast<std::uint64_t>(
          std::chrono::steady_clock::now().time_since_epoch().count());
    }
  }();
  return prefix;
}

std::string tempFileSuffix() {
  static std::atomic<std::uint64_t> serial{0};
  const std::uint64_t seq = serial.fetch_add(1, std::memory_order_relaxed);
  const std::uint64_t mixed =
      (seq * 0x9e3779b97f4a7c15ull) ^ processRandomPrefix();
  return std::to_string(seq) + "." + std::to_string(mixed);
}

void writeUtf8Atomic(const std::filesystem::path &path,
                     std::string_view content) {
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      throw std::runtime_error("cannot create directory " + parent.string() +
                               ": " + ec.message());
    }
  }
  const std::string base = path.filename().string();
  std::filesystem::path tmpPath;
  for (int attempt = 0; attempt < 100; ++attempt) {
    tmpPath = parent / (base + ".tmp." + tempFileSuffix());
    std::FILE *out = std::fopen(tmpPath.string().c_str(), "wbx");
    if (!out) {
      if (errno == EEXIST)
        continue;
      throw std::runtime_error("cannot create temporary file for " +
                               path.string());
    }
    const std::size_t written =
        content.empty() ? 0 : std::fwrite(content.data(), 1, content.size(), out);
    const bool flushed = std::fflush(out) == 0;
    const bool closed = std::fclose(out) == 0;
    if (written != content.size() || !flushed || !closed) {
      std::error_code ignored;
      std::filesystem::remove(tmpPath, ignored);
      throw std::runtime_error("failed writing temporary file " +
                               tmpPath.string());
    }
    std::error_code renameEc;
    std::filesystem::rename(tmpPath, path, renameEc);
    if (renameEc) {
      std::error_code ignored;
      std::filesystem::remove(tmpPath, ignored);
      throw std::runtime_error("failed renaming " + tmpPath.string() + " to " +
                               path.string() + ": " + renameEc.message());
    }
    return;
  }
  throw std::runtime_error("exhausted temporary filenames for " +
                           path.string());
}

// ---------------------------------------------------------------------------
// JSON <-> NBT / Predicate parsing helpers
// ---------------------------------------------------------------------------

nbt::Tag jsonToNbtTag(JsonVal v) {
  if (v.isString())
    return nbt::Tag::makeString(v.asString());
  if (v.isBool())
    return nbt::Tag::makeByte(static_cast<std::int8_t>(v.asBool() ? 1 : 0));
  if (v.isNumber()) {
    if (const auto iv = v.tryInt32())
      return nbt::Tag::makeInt(*iv);
    return nbt::Tag::makeDouble(v.asDouble());
  }
  if (v.isArray()) {
    std::vector<nbt::Tag> list;
    std::uint8_t elemType = 0;
    for (JsonVal el : v.items()) {
      nbt::Tag converted = jsonToNbtTag(el);
      if (elemType == 0)
        elemType = converted.type();
      list.push_back(std::move(converted));
    }
    return nbt::Tag::makeList(elemType, std::move(list));
  }
  if (v.isObject()) {
    nbt::Tag comp = nbt::Tag::makeCompound();
    for (auto [k, val] : v.entries())
      comp.put(std::string(k), jsonToNbtTag(val));
    return comp;
  }
  return nbt::Tag();
}

void parseTextComponentJson(JsonVal v, std::string &outText,
                            bool &outIsTranslation, nbt::Tag &outNbt) {
  outNbt = jsonToNbtTag(v);
  if (v.isString()) {
    outText = v.asString();
    outIsTranslation = false;
    return;
  }
  if (v.isObject()) {
    if (JsonVal tr = v["translate"]; tr.isString()) {
      outText = tr.asString();
      outIsTranslation = true;
      return;
    }
    if (JsonVal tx = v["text"]; tx.isString()) {
      outText = tx.asString();
      outIsTranslation = false;
      return;
    }
  }
}

IntBounds parseIntBounds(JsonVal v) {
  IntBounds b;
  if (v.isNumber()) {
    const int exact = v.asInt();
    b.min = exact;
    b.max = exact;
  } else if (v.isObject()) {
    if (JsonVal mn = v["min"]; mn.isNumber())
      b.min = mn.asInt();
    if (JsonVal mx = v["max"]; mx.isNumber())
      b.max = mx.asInt();
  }
  return b;
}

DoubleBounds parseDoubleBounds(JsonVal v) {
  DoubleBounds b;
  if (v.isNumber()) {
    const double exact = v.asDouble();
    b.min = exact;
    b.max = exact;
  } else if (v.isObject()) {
    if (JsonVal mn = v["min"]; mn.isNumber())
      b.min = mn.asDouble();
    if (JsonVal mx = v["max"]; mx.isNumber())
      b.max = mx.asDouble();
  }
  return b;
}

void parseStringOrListIds(JsonVal v,
                          std::vector<std::string> &outItems,
                          std::optional<std::string> *outTag = nullptr) {
  if (v.isString()) {
    const std::string_view s = v.asStringView();
    if (!s.empty() && s.front() == '#' && outTag != nullptr)
      *outTag = stripNamespaceOrNormalizeTag(s);
    else
      outItems.push_back(normalizeId(s));
  } else if (v.isArray()) {
    for (JsonVal el : v.items()) {
      if (el.isString())
        outItems.push_back(normalizeId(el.asStringView()));
    }
  }
}

AdvItemPredicate parseItemPredicate(JsonVal v) {
  AdvItemPredicate p;
  if (!v.isObject())
    return p;
  if (JsonVal items = v["items"]; items)
    parseStringOrListIds(items, p.items, &p.tag);
  if (JsonVal tag = v["tag"]; tag.isString())
    p.tag = stripNamespaceOrNormalizeTag(tag.asStringView());
  if (JsonVal count = v["count"]; count)
    p.count = parseIntBounds(count);
  if (JsonVal potion = v["potion"]; potion.isString())
    p.potion = normalizeId(potion.asStringView());
  return p;
}

AdvBlockPredicate parseBlockPredicate(JsonVal v) {
  AdvBlockPredicate p;
  if (v.isString()) {
    p.blocks.push_back(normalizeId(v.asStringView()));
    return p;
  }
  if (!v.isObject())
    return p;
  if (JsonVal blocks = v["blocks"]; blocks)
    parseStringOrListIds(blocks, p.blocks, &p.tag);
  if (JsonVal tag = v["tag"]; tag.isString())
    p.tag = stripNamespaceOrNormalizeTag(tag.asStringView());
  if (JsonVal state = v["state"]; state.isObject()) {
    for (auto [k, val] : state.entries()) {
      if (val.isString())
        p.stateProperties.emplace(std::string(k), val.asString());
      else if (val.isBool())
        p.stateProperties.emplace(std::string(k), val.asBool() ? "true" : "false");
      else if (val.isNumber())
        p.stateProperties.emplace(std::string(k), std::to_string(val.asInt()));
    }
  }
  return p;
}

AdvEntityPredicate parseEntityPredicateDirect(JsonVal v) {
  AdvEntityPredicate p;
  if (!v.isObject())
    return p;
  if (JsonVal type = v["type"]; type)
    parseStringOrListIds(type, p.types, &p.typeTag);
  if (JsonVal flags = v["flags"]; flags.isObject()) {
    if (JsonVal baby = flags["is_baby"]; baby.isBool())
      p.isBaby = baby.asBool();
  }
  if (JsonVal specific = v["type_specific"]; specific.isObject()) {
    const JsonVal type = specific["type"];
    if (type.isString() && normalizeId(type.asStringView()) == "minecraft:fishing_hook") {
      if (JsonVal open = specific["in_open_water"]; open.isBool())
        p.inOpenWater = open.asBool();
    }
  }
  return p;
}

std::optional<AdvEntityPredicate>
parseContextAwareEntity(JsonVal v) {
  if (v.isObject())
    return parseEntityPredicateDirect(v);
  if (v.isArray()) {
    for (JsonVal entry : v.items()) {
      if (!entry.isObject())
        continue;
      if (JsonVal pred = entry["predicate"]; pred)
        return parseEntityPredicateDirect(pred);
    }
    return AdvEntityPredicate{};
  }
  return std::nullopt;
}

AdvLocationPredicate parseLocationPredicateObj(JsonVal v) {
  AdvLocationPredicate p;
  if (!v.isObject())
    return p;
  if (JsonVal dim = v["dimension"]; dim.isString())
    p.dimension = normalizeId(dim.asStringView());
  if (JsonVal biomes = v["biomes"]; biomes)
    parseStringOrListIds(biomes, p.biomes);
  if (JsonVal structures = v["structures"]; structures)
    parseStringOrListIds(structures, p.structures);
  if (JsonVal posObj = v["position"]; posObj.isObject()) {
    if (JsonVal xi = posObj["x"]; xi)
      p.x = parseDoubleBounds(xi);
    if (JsonVal yi = posObj["y"]; yi)
      p.y = parseDoubleBounds(yi);
    if (JsonVal zi = posObj["z"]; zi)
      p.z = parseDoubleBounds(zi);
  }
  if (JsonVal block = v["block"]; block)
    p.block = parseBlockPredicate(block);
  return p;
}

std::optional<AdvLocationPredicate>
parseContextAwareLocation(JsonVal v) {
  if (v.isObject()) {
    if (JsonVal loc = v["location"]; loc)
      return parseLocationPredicateObj(loc);
    return parseLocationPredicateObj(v);
  }
  if (v.isArray()) {
    AdvLocationPredicate merged;
    bool hasAny = false;
    for (JsonVal entry : v.items()) {
      if (!entry.isObject())
        continue;
      if (JsonVal pred = entry["predicate"]; pred) {
        merged = parseLocationPredicateObj(pred);
        hasAny = true;
      } else if (JsonVal blk = entry["block"]; blk) {
        merged.block = parseBlockPredicate(blk);
        hasAny = true;
      }
    }
    if (hasAny)
      return merged;
  }
  return std::nullopt;
}

AdvDamageSourcePredicate parseDamageSourcePredicate(JsonVal v) {
  AdvDamageSourcePredicate p;
  if (!v.isObject())
    return p;
  if (JsonVal tags = v["tags"]; tags.isArray()) {
    for (JsonVal entry : tags.items()) {
      if (!entry.isObject())
        continue;
      JsonVal idVal = entry["id"];
      JsonVal expVal = entry["expected"];
      const bool expected = expVal.isBool() ? expVal.asBool() : true;
      if (expected && idVal.isString())
        p.tags.push_back(stripNamespaceOrNormalizeTag(idVal.asStringView()));
    }
  }
  if (JsonVal de = v["direct_entity"]; de)
    p.directEntity = parseEntityPredicateDirect(de);
  if (JsonVal se = v["source_entity"]; se)
    p.sourceEntity = parseEntityPredicateDirect(se);
  return p;
}

AdvDistancePredicate parseDistancePredicate(JsonVal v) {
  AdvDistancePredicate p;
  if (!v.isObject())
    return p;
  if (JsonVal h = v["horizontal"]; h)
    p.horizontal = parseDoubleBounds(h);
  if (JsonVal ve = v["vertical"]; ve)
    p.vertical = parseDoubleBounds(ve);
  if (JsonVal a = v["absolute"]; a)
    p.absolute = parseDoubleBounds(a);
  return p;
}

CriterionConditions parseConditions(CriteriaTriggerId trigger, JsonVal v) {
  CriterionConditions c;
  if (!v.isObject())
    return c;

  if (JsonVal items = v["items"]; items.isArray()) {
    for (JsonVal el : items.items())
      c.items.push_back(parseItemPredicate(el));
  }
  if (JsonVal slots = v["slots"]; slots.isObject()) {
    if (JsonVal ei = slots["empty"]; ei)
      c.emptySlots = parseIntBounds(ei);
    if (JsonVal fi = slots["full"]; fi)
      c.fullSlots = parseIntBounds(fi);
    if (JsonVal oi = slots["occupied"]; oi)
      c.occupiedSlots = parseIntBounds(oi);
  }
  if (JsonVal rod = v["rod"]; rod)
    c.rod = parseItemPredicate(rod);
  if (JsonVal item = v["item"]; item)
    c.item = parseItemPredicate(item);
  if (JsonVal levels = v["levels"]; levels)
    c.levels = parseIntBounds(levels);
  if (JsonVal entity = v["entity"]; entity)
    c.entity = parseContextAwareEntity(entity);
  if (JsonVal kb = v["killing_blow"]; kb)
    c.killingBlow = parseDamageSourcePredicate(kb);
  if (JsonVal parent = v["parent"]; parent)
    c.parent = parseContextAwareEntity(parent);
  if (JsonVal partner = v["partner"]; partner)
    c.partner = parseContextAwareEntity(partner);
  if (JsonVal child = v["child"]; child)
    c.child = parseContextAwareEntity(child);
  if (JsonVal zombie = v["zombie"]; zombie)
    c.zombie = parseContextAwareEntity(zombie);
  if (JsonVal villager = v["villager"]; villager)
    c.villager = parseContextAwareEntity(villager);
  if (JsonVal block = v["block"]; block)
    c.block = parseBlockPredicate(block);
  if (JsonVal location = v["location"]; location)
    c.location = parseContextAwareLocation(location);
  auto parsePlayerPredicateObj = [](JsonVal predObj,
                                    AdvPlayerPredicate &out) -> bool {
    bool parsedAny = false;
    if (!predObj.isObject())
      return false;
    if (JsonVal locVal = predObj["location"]; locVal) {
      out.location = parseLocationPredicateObj(locVal);
      parsedAny = true;
    }
    if (JsonVal effVal = predObj["effects"]; effVal.isObject()) {
      for (auto [k, val] : effVal.entries()) {
        (void)val;
        out.effectIds.push_back(normalizeId(k));
        parsedAny = true;
      }
    }
    return parsedAny;
  };
  if (JsonVal player = v["player"]; player.isArray()) {
    AdvPlayerPredicate pp;
    bool hasAny = false;
    for (JsonVal entry : player.items()) {
      if (!entry.isObject())
        continue;
      if (JsonVal cond = entry["condition"]; cond.isString()) {
        const std::string condName = normalizeId(cond.asStringView());
        if (condName == "minecraft:entity_properties") {
          if (JsonVal pred = entry["predicate"]; pred.isObject()) {
            if (parsePlayerPredicateObj(pred, pp))
              hasAny = true;
          }
        } else if (condName == "minecraft:location_check") {
          if (JsonVal pred = entry["predicate"]; pred) {
            pp.location = parseLocationPredicateObj(pred);
            hasAny = true;
          }
        }
      }
    }
    if (hasAny)
      c.player = std::move(pp);
  } else if (player.isObject()) {
    AdvPlayerPredicate pp;
    if (parsePlayerPredicateObj(player, pp))
      c.player = std::move(pp);
  }
  if (JsonVal sp = v["start_position"]; sp)
    c.startPosition = parseLocationPredicateObj(sp);
  if (JsonVal dist = v["distance"]; dist)
    c.distance = parseDistancePredicate(dist);
  if (JsonVal from = v["from"]; from.isString())
    c.fromDimension = normalizeId(from.asStringView());
  if (JsonVal to = v["to"]; to.isString())
    c.toDimension = normalizeId(to.asStringView());
  if (JsonVal recipe = v["recipe"]; recipe.isString())
    c.recipeId = normalizeId(recipe.asStringView());
  if (JsonVal potion = v["potion"]; potion.isString())
    c.potionId = normalizeId(potion.asStringView());
  if (JsonVal effects = v["effects"]; effects.isObject()) {
    for (auto [k, val] : effects.entries()) {
      (void)val;
      c.effectIds.push_back(normalizeId(k));
    }
  }
  if (trigger == CriteriaTriggerId::EntityKilledPlayer ||
      trigger == CriteriaTriggerId::PlayerKilledEntity) {
    // Also check "damage" -> "blocked" if present on EntityHurtPlayer-style rules.
    if (JsonVal dmg = v["damage"]; dmg.isObject()) {
      if (JsonVal blk = dmg["blocked"]; blk.isBool()) {
        if (!c.killingBlow)
          c.killingBlow = AdvDamageSourcePredicate{};
        c.killingBlow->blocked = blk.asBool();
      }
    }
  }
  return c;
}

// ---------------------------------------------------------------------------
// TreeNodePosition layout (ported 1:1 from net.minecraft.advancements.TreeNodePosition)
// ---------------------------------------------------------------------------

struct LayoutNode {
  std::string id;
  LayoutNode *parent = nullptr;
  LayoutNode *previousSibling = nullptr;
  int childIndex = 0;
  std::vector<std::unique_ptr<LayoutNode>> children;
  LayoutNode *ancestor = nullptr;
  LayoutNode *thread = nullptr;
  int x = 0;
  float y = -1.0f;
  float mod = 0.0f;
  float change = 0.0f;
  float shift = 0.0f;

  LayoutNode(std::string id_, LayoutNode *parent_, LayoutNode *prevSibling_,
             int childIndex_, int depth_)
      : id(std::move(id_)), parent(parent_), previousSibling(prevSibling_),
        childIndex(childIndex_), ancestor(this), x(depth_) {}

  LayoutNode *previousOrThread() const noexcept {
    if (thread)
      return thread;
    return children.empty() ? nullptr : children.front().get();
  }

  LayoutNode *nextOrThread() const noexcept {
    if (thread)
      return thread;
    return children.empty() ? nullptr : children.back().get();
  }

  LayoutNode *getAncestor(LayoutNode *node, LayoutNode *fallback) const noexcept {
    for (const auto &c : node->parent->children) {
      if (c.get() == ancestor)
        return ancestor;
    }
    return fallback;
  }

  void moveSubtree(LayoutNode *node, float s) noexcept {
    const float subtrees = static_cast<float>(node->childIndex - childIndex);
    if (subtrees <= 0.0f)
      return;
    node->change -= s / subtrees;
    node->shift += s;
    change += s / subtrees;
    node->y += s;
    node->mod += s;
  }

  void executeShifts() noexcept {
    float s = 0.0f;
    float c = 0.0f;
    for (int i = static_cast<int>(children.size()) - 1; i >= 0; --i) {
      LayoutNode *child = children[static_cast<std::size_t>(i)].get();
      child->y += s;
      child->mod += s;
      c += child->change;
      s += child->shift + c;
    }
  }

  LayoutNode *apportion(LayoutNode *defaultAncestor) noexcept {
    if (!previousSibling)
      return defaultAncestor;
    LayoutNode *vir = this;
    LayoutNode *vor = this;
    LayoutNode *vil = previousSibling;
    LayoutNode *vol = parent->children.front().get();
    float sir = mod;
    float sor = mod;
    float sil = vil->mod;
    float sol = vol->mod;
    while (vil->nextOrThread() && vir->previousOrThread()) {
      vil = vil->nextOrThread();
      vir = vir->previousOrThread();
      vol = vol->previousOrThread();
      vor = vor->nextOrThread();
      vor->ancestor = this;
      const float diff = (vil->y + sil) - (vir->y + sir) + 1.0f;
      if (diff > 0.0f) {
        vil->getAncestor(this, defaultAncestor)->moveSubtree(this, diff);
        sir += diff;
        sor += diff;
      }
      sil += vil->mod;
      sir += vir->mod;
      sol += vol->mod;
      sor += vor->mod;
    }
    if (vil->nextOrThread() && !vor->nextOrThread()) {
      vor->thread = vil->nextOrThread();
      vor->mod += sil - sor;
    } else {
      if (vir->previousOrThread() && !vol->previousOrThread()) {
        vol->thread = vir->previousOrThread();
        vol->mod += sir - sol;
      }
      defaultAncestor = this;
    }
    return defaultAncestor;
  }

  void firstWalk() noexcept {
    if (children.empty()) {
      y = previousSibling ? (previousSibling->y + 1.0f) : 0.0f;
      return;
    }
    LayoutNode *defaultAncestor = nullptr;
    for (auto &child : children) {
      child->firstWalk();
      defaultAncestor =
          child->apportion(defaultAncestor ? defaultAncestor : child.get());
    }
    executeShifts();
    const float midpoint =
        (children.front()->y + children.back()->y) * 0.5f;
    if (previousSibling) {
      y = previousSibling->y + 1.0f;
      mod = y - midpoint;
    } else {
      y = midpoint;
    }
  }

  float secondWalk(float modSum, int depth, float minY) noexcept {
    y += modSum;
    x = depth;
    if (y < minY)
      minY = y;
    for (auto &child : children)
      minY = child->secondWalk(modSum + mod, depth + 1, minY);
    return minY;
  }

  void thirdWalk(float offset) noexcept {
    y += offset;
    for (auto &child : children)
      child->thirdWalk(offset);
  }
};

void buildLayoutChildren(const AdvancementRegistry &registry,
                         std::string_view parentId, LayoutNode *attachTo,
                         LayoutNode *&prevSibling, int depth) {
  for (const std::string &childId : registry.childrenOf(parentId)) {
    const AdvancementDefinition *def = registry.get(childId);
    if (!def)
      continue;
    if (def->display.has_value()) {
      auto node = std::make_unique<LayoutNode>(
          childId, attachTo, prevSibling,
          static_cast<int>(attachTo->children.size()) + 1, depth);
      LayoutNode *raw = node.get();
      attachTo->children.push_back(std::move(node));
      prevSibling = raw;
      LayoutNode *subPrev = nullptr;
      buildLayoutChildren(registry, childId, raw, subPrev, depth + 1);
    } else {
      buildLayoutChildren(registry, childId, attachTo, prevSibling, depth);
    }
  }
}

void applyLayoutPositions(const LayoutNode &node,
                          std::map<std::string, AdvancementDefinition> &defs) {
  if (auto it = defs.find(node.id); it != defs.end() && it->second.display) {
    it->second.display->x = static_cast<float>(node.x);
    it->second.display->y = node.y;
  }
  for (const auto &child : node.children)
    applyLayoutPositions(*child, defs);
}

// ---------------------------------------------------------------------------
// Predicate matching helpers
// ---------------------------------------------------------------------------

bool matchesItemPredicate(const AdvItemPredicate &pred, const ItemStack &stack,
                          const WorldTagBundle *tags) {
  if (stack.empty())
    return false;
  if (!pred.count.matches(stack.count))
    return false;
  const std::string id = normalizeId(stack.id());
  bool idMatched = pred.items.empty() && !pred.tag.has_value();
  if (!pred.items.empty()) {
    for (const auto &candidate : pred.items) {
      if (id == candidate) {
        idMatched = true;
        break;
      }
    }
  }
  if (!idMatched && pred.tag) {
    if (tags != nullptr) {
      if (const auto has = tags->items.containsByName(*pred.tag, id);
          has.has_value() && *has) {
        idMatched = true;
      }
    } else {
      if (const auto has = itemHasTag(id, *pred.tag);
          has.has_value() && *has) {
        idMatched = true;
      }
    }
  }
  if (!idMatched)
    return false;
  if (pred.potion) {
    const auto *pc = stack.components
                         ? stack.components->get<ComponentId::PotionContents>()
                         : nullptr;
    const std::string stackPotion =
        pc ? normalizeId(pc->potionId) : std::string{};
    if (stackPotion != *pred.potion)
      return false;
  }
  return true;
}

bool matchesEntityPredicate(const AdvEntityPredicate &pred,
                            std::string_view entityType,
                            const WorldTagBundle *tags) {
  if (pred.types.empty() && !pred.typeTag.has_value())
    return true;
  if (entityType.empty())
    return false;
  const std::string normalized = normalizeId(entityType);
  for (const auto &t : pred.types) {
    if (normalized == t)
      return true;
  }
  if (pred.typeTag) {
    if (tags != nullptr) {
      if (const auto has = tags->entityTypes.containsByName(*pred.typeTag, normalized);
          has.has_value() && *has) {
        return true;
      }
    }
  }
  return false;
}

bool matchesBlockPredicate(
    const AdvBlockPredicate &pred, std::string_view blockId,
    const std::map<std::string, std::string> &stateProperties,
    const WorldTagBundle *tags) {
  const bool anyBlock = pred.blocks.empty() && !pred.tag.has_value();
  bool matchedBlock = anyBlock;
  if (!anyBlock && !blockId.empty()) {
    const std::string normalized = normalizeId(blockId);
    for (const auto &b : pred.blocks) {
      if (normalized == b) {
        matchedBlock = true;
        break;
      }
    }
    if (!matchedBlock && pred.tag) {
      if (tags != nullptr) {
        if (const auto has = tags->blocks.containsByName(*pred.tag, normalized);
            has.has_value() && *has) {
          matchedBlock = true;
        }
      } else if (const Block *blk = findBlockByName(normalized); blk != nullptr) {
        if (const auto has = blockHasTag(*blk, *pred.tag);
            has.has_value() && *has) {
          matchedBlock = true;
        }
      }
    }
  }
  if (!matchedBlock)
    return false;
  for (const auto &[k, expected] : pred.stateProperties) {
    auto it = stateProperties.find(k);
    if (it == stateProperties.end() || it->second != expected)
      return false;
  }
  return true;
}

bool matchesLocationPredicate(const AdvLocationPredicate &pred,
                              const TriggerContext &ctx,
                              const WorldTagBundle *tags) {
  if (pred.dimension && normalizeId(ctx.dimension) != *pred.dimension)
    return false;
  if (!pred.biomes.empty()) {
    const std::string b = normalizeId(ctx.biome);
    if (std::find(pred.biomes.begin(), pred.biomes.end(), b) == pred.biomes.end())
      return false;
  }
  if (!pred.structures.empty()) {
    const std::string s = normalizeId(ctx.structure);
    if (std::find(pred.structures.begin(), pred.structures.end(), s) ==
        pred.structures.end())
      return false;
  }
  if (!pred.x.matches(ctx.x) || !pred.y.matches(ctx.y) ||
      !pred.z.matches(ctx.z))
    return false;
  if (pred.block &&
      !matchesBlockPredicate(*pred.block, ctx.blockId, ctx.blockStateProperties,
                             tags)) {
    return false;
  }
  return true;
}

bool matchesPlayerPredicate(const AdvPlayerPredicate &pred,
                            const TriggerContext &ctx,
                            const WorldTagBundle *tags) {
  if (pred.location && !matchesLocationPredicate(*pred.location, ctx, tags))
    return false;
  for (const auto &reqEff : pred.effectIds) {
    bool has = false;
    for (const auto &active : ctx.activeEffects) {
      if (normalizeId(active) == reqEff) {
        has = true;
        break;
      }
    }
    if (!has)
      return false;
  }
  return true;
}

bool matchesDamageSourcePredicate(const AdvDamageSourcePredicate &pred,
                                  const TriggerContext &ctx,
                                  const WorldTagBundle *tags) {
  if (pred.blocked) {
    if (!ctx.damageBlocked || *ctx.damageBlocked != *pred.blocked)
      return false;
  }
  for (const auto &requiredTag : pred.tags) {
    bool found = false;
    for (const auto &actual : ctx.damageTags) {
      if (stripNamespaceOrNormalizeTag(actual) == requiredTag) {
        found = true;
        break;
      }
    }
    if (!found)
      return false;
  }
  if (pred.directEntity &&
      !matchesEntityPredicate(*pred.directEntity, ctx.directDamageEntityType,
                              tags)) {
    return false;
  }
  if (pred.sourceEntity &&
      !matchesEntityPredicate(*pred.sourceEntity, ctx.sourceDamageEntityType,
                              tags)) {
    return false;
  }
  return true;
}

bool matchesDistancePredicate(const AdvDistancePredicate &pred,
                              const TriggerContext &ctx) {
  if (pred.horizontal.empty() && pred.vertical.empty() && pred.absolute.empty())
    return true;
  if (!ctx.hasStartPosition)
    return false;
  const double dx = ctx.x - ctx.startX;
  const double dy = ctx.y - ctx.startY;
  const double dz = ctx.z - ctx.startZ;
  const double horiz = std::sqrt(dx * dx + dz * dz);
  const double vert = std::abs(dy);
  const double absDist = std::sqrt(dx * dx + dy * dy + dz * dz);
  return pred.horizontal.matches(horiz) && pred.vertical.matches(vert) &&
         pred.absolute.matches(absDist);
}

// ---------------------------------------------------------------------------
// Builtin vanilla advancement construction helpers
// ---------------------------------------------------------------------------

AdvancementDefinition makeAdv(
    std::string id, std::optional<std::string> parent, std::string iconItem,
    std::string titleKey, std::string descKey,
    std::optional<std::string> background, AdvancementFrame frame,
    bool showToast, bool announceToChat, bool hidden,
    std::vector<AdvancementCriterion> criteriaList,
    bool requirementsOr = false, int rewardXp = 0) {
  AdvancementDefinition def;
  def.id = std::move(id);
  def.parent = std::move(parent);

  AdvancementDisplay disp;
  disp.iconItem = std::move(iconItem);
  disp.title = std::move(titleKey);
  disp.description = std::move(descKey);
  disp.titleIsTranslation = true;
  disp.descriptionIsTranslation = true;
  disp.background = std::move(background);
  disp.frame = frame;
  disp.showToast = showToast;
  disp.announceToChat = announceToChat;
  disp.hidden = hidden;
  def.display = std::move(disp);

  def.rewards.experience = rewardXp;
  def.sendsTelemetry = true;

  std::vector<std::string> names;
  for (auto &crit : criteriaList) {
    names.push_back(crit.name);
    def.criteria.emplace(crit.name, std::move(crit));
  }
  if (requirementsOr && !names.empty()) {
    def.requirements.push_back(std::move(names));
  } else {
    for (const auto &n : names)
      def.requirements.push_back({n});
  }
  return def;
}

AdvancementCriterion critHasItem(std::string name, std::string itemOrTag,
                                  bool isTag = false) {
  AdvancementCriterion c;
  c.name = std::move(name);
  c.trigger = CriteriaTriggerId::InventoryChanged;
  AdvItemPredicate p;
  if (isTag)
    p.tag = std::move(itemOrTag);
  else
    p.items.push_back(std::move(itemOrTag));
  c.conditions.items.push_back(std::move(p));
  return c;
}

AdvancementCriterion critChangedDim(std::string name, std::string toDim) {
  AdvancementCriterion c;
  c.name = std::move(name);
  c.trigger = CriteriaTriggerId::ChangedDimension;
  c.conditions.toDimension = std::move(toDim);
  return c;
}

AdvancementCriterion critKilledEntity(std::string name,
                                      std::optional<std::string> entityType) {
  AdvancementCriterion c;
  c.name = std::move(name);
  c.trigger = CriteriaTriggerId::PlayerKilledEntity;
  if (entityType) {
    AdvEntityPredicate ep;
    ep.types.push_back(std::move(*entityType));
    c.conditions.entity = std::move(ep);
  }
  return c;
}

AdvancementCriterion critSimple(std::string name, CriteriaTriggerId trigger) {
  AdvancementCriterion c;
  c.name = std::move(name);
  c.trigger = trigger;
  return c;
}

} // namespace

// ---------------------------------------------------------------------------
// CriteriaTriggerId helpers
// ---------------------------------------------------------------------------

std::string_view criteriaTriggerName(CriteriaTriggerId id) noexcept {
  switch (id) {
  case CriteriaTriggerId::InventoryChanged:
    return "minecraft:inventory_changed";
  case CriteriaTriggerId::PlayerKilledEntity:
    return "minecraft:player_killed_entity";
  case CriteriaTriggerId::EntityKilledPlayer:
    return "minecraft:entity_killed_player";
  case CriteriaTriggerId::FishingRodHooked:
    return "minecraft:fishing_rod_hooked";
  case CriteriaTriggerId::ConsumeItem:
    return "minecraft:consume_item";
  case CriteriaTriggerId::PlacedBlock:
    return "minecraft:placed_block";
  case CriteriaTriggerId::ChangedDimension:
    return "minecraft:changed_dimension";
  case CriteriaTriggerId::Location:
    return "minecraft:location";
  case CriteriaTriggerId::Tick:
    return "minecraft:tick";
  case CriteriaTriggerId::RecipeUnlocked:
    return "minecraft:recipe_unlocked";
  case CriteriaTriggerId::EnterBlock:
    return "minecraft:enter_block";
  case CriteriaTriggerId::Impossible:
    return "minecraft:impossible";
  case CriteriaTriggerId::BredAnimals:
    return "minecraft:bred_animals";
  case CriteriaTriggerId::TameAnimal:
    return "minecraft:tame_animal";
  case CriteriaTriggerId::EffectsChanged:
    return "minecraft:effects_changed";
  case CriteriaTriggerId::UsedTotem:
    return "minecraft:used_totem";
  case CriteriaTriggerId::NetherTravel:
    return "minecraft:nether_travel";
  case CriteriaTriggerId::EnchantedItem:
    return "minecraft:enchanted_item";
  case CriteriaTriggerId::BrewedPotion:
    return "minecraft:brewed_potion";
  case CriteriaTriggerId::SummonedEntity:
    return "minecraft:summoned_entity";
  case CriteriaTriggerId::HeroOfTheVillage:
    return "minecraft:hero_of_the_village";
  case CriteriaTriggerId::CuredZombieVillager:
    return "minecraft:cured_zombie_villager";
  case CriteriaTriggerId::ThrownItemPickedUpByEntity:
    return "minecraft:thrown_item_picked_up_by_entity";
  case CriteriaTriggerId::ThrownItemPickedUpByPlayer:
    return "minecraft:thrown_item_picked_up_by_player";
  case CriteriaTriggerId::Unknown:
    return "minecraft:unknown";
  }
  return "minecraft:unknown";
}

CriteriaTriggerId criteriaTriggerIdFromString(std::string_view name) noexcept {
  if (name.starts_with("minecraft:"))
    name.remove_prefix(10);
  if (name == "inventory_changed")
    return CriteriaTriggerId::InventoryChanged;
  if (name == "player_killed_entity")
    return CriteriaTriggerId::PlayerKilledEntity;
  if (name == "entity_killed_player")
    return CriteriaTriggerId::EntityKilledPlayer;
  if (name == "fishing_rod_hooked")
    return CriteriaTriggerId::FishingRodHooked;
  if (name == "consume_item")
    return CriteriaTriggerId::ConsumeItem;
  if (name == "placed_block")
    return CriteriaTriggerId::PlacedBlock;
  if (name == "changed_dimension")
    return CriteriaTriggerId::ChangedDimension;
  if (name == "location")
    return CriteriaTriggerId::Location;
  if (name == "tick")
    return CriteriaTriggerId::Tick;
  if (name == "recipe_unlocked")
    return CriteriaTriggerId::RecipeUnlocked;
  if (name == "enter_block")
    return CriteriaTriggerId::EnterBlock;
  if (name == "impossible")
    return CriteriaTriggerId::Impossible;
  if (name == "bred_animals")
    return CriteriaTriggerId::BredAnimals;
  if (name == "tame_animal")
    return CriteriaTriggerId::TameAnimal;
  if (name == "effects_changed")
    return CriteriaTriggerId::EffectsChanged;
  if (name == "used_totem")
    return CriteriaTriggerId::UsedTotem;
  if (name == "nether_travel")
    return CriteriaTriggerId::NetherTravel;
  if (name == "enchanted_item")
    return CriteriaTriggerId::EnchantedItem;
  if (name == "brewed_potion")
    return CriteriaTriggerId::BrewedPotion;
  if (name == "summoned_entity")
    return CriteriaTriggerId::SummonedEntity;
  if (name == "hero_of_the_village")
    return CriteriaTriggerId::HeroOfTheVillage;
  if (name == "thrown_item_picked_up_by_entity")
    return CriteriaTriggerId::ThrownItemPickedUpByEntity;
  if (name == "thrown_item_picked_up_by_player")
    return CriteriaTriggerId::ThrownItemPickedUpByPlayer;
  if (name == "cured_zombie_villager")
    return CriteriaTriggerId::CuredZombieVillager;
  return CriteriaTriggerId::Unknown;
}

// ---------------------------------------------------------------------------
// AdvancementDefinition
// ---------------------------------------------------------------------------

std::vector<std::vector<std::string>>
AdvancementDefinition::effectiveRequirements() const {
  if (!requirements.empty())
    return requirements;
  std::vector<std::vector<std::string>> out;
  out.reserve(criteria.size());
  for (const auto &[k, _] : criteria)
    out.push_back({k});
  return out;
}

bool AdvancementDefinition::validate(std::string *outError) const {
  if (id.empty()) {
    if (outError)
      *outError = "advancement id cannot be empty";
    return false;
  }
  if (criteria.empty()) {
    if (outError)
      *outError = "advancement criteria cannot be empty";
    return false;
  }
  const auto reqs = effectiveRequirements();
  std::set<std::string> referenced;
  for (const auto &clause : reqs) {
    if (clause.empty()) {
      if (outError)
        *outError = "requirement entry cannot be empty";
      return false;
    }
    for (const auto &name : clause) {
      if (!criteria.contains(name)) {
        if (outError)
          *outError = "unknown criterion in requirements: " + name;
        return false;
      }
      referenced.insert(name);
    }
  }
  if (referenced.size() != criteria.size()) {
    if (outError)
      *outError = "requirements do not cover all declared criteria";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// AdvancementRegistry
// ---------------------------------------------------------------------------

void AdvancementRegistry::clear() { definitions_.clear(); }

bool AdvancementRegistry::add(AdvancementDefinition def, std::string *outError) {
  def.id = normalizeId(def.id);
  if (def.parent)
    def.parent = normalizeId(*def.parent);
  if (def.requirements.empty() && !def.criteria.empty())
    def.requirements = def.effectiveRequirements();
  if (!def.validate(outError))
    return false;
  definitions_[def.id] = std::move(def);
  return true;
}

bool AdvancementRegistry::loadSingleJson(std::string_view advancementId,
                                         std::string_view jsonText,
                                         std::string *outError) {
  std::string err;
  JsonDoc doc = JsonDoc::parse(jsonText, &err);
  if (!doc || !doc.root().isObject()) {
    if (outError)
      *outError = err.empty() ? "advancement JSON must be an object" : err;
    return false;
  }
  JsonVal obj = doc.root();

  AdvancementDefinition def;
  def.id = normalizeId(advancementId);

  if (JsonVal parent = obj["parent"]; parent.isString())
    def.parent = normalizeId(parent.asStringView());

  if (JsonVal dobj = obj["display"]; dobj.isObject()) {
    AdvancementDisplay disp;
    if (JsonVal iconVal = dobj["icon"]; iconVal) {
      if (iconVal.isString()) {
        disp.iconItem = normalizeId(iconVal.asStringView());
      } else if (iconVal.isObject()) {
        if (JsonVal idVal = iconVal["id"]; idVal.isString()) {
          disp.iconItem = normalizeId(idVal.asStringView());
        }
        if (JsonVal cntVal = iconVal["count"]; cntVal.isNumber()) {
          disp.iconCount = std::max(1, cntVal.asInt());
        }
        if (JsonVal compVal = iconVal["components"]; compVal.isObject()) {
          for (auto [ck, cv] : compVal.entries())
            disp.iconComponents.emplace(normalizeId(ck), jsonToNbtTag(cv));
        }
      }
    }
    if (JsonVal tVal = dobj["title"]; tVal) {
      parseTextComponentJson(tVal, disp.title, disp.titleIsTranslation,
                             disp.titleComponent);
    }
    if (JsonVal descVal = dobj["description"]; descVal) {
      parseTextComponentJson(descVal, disp.description,
                             disp.descriptionIsTranslation,
                             disp.descriptionComponent);
    }
    if (JsonVal bgVal = dobj["background"]; bgVal.isString()) {
      disp.background = normalizeId(bgVal.asStringView());
    }
    if (JsonVal frameVal = dobj["frame"]; frameVal.isString()) {
      const std::string_view f = frameVal.asStringView();
      if (f == "challenge")
        disp.frame = AdvancementFrame::Challenge;
      else if (f == "goal")
        disp.frame = AdvancementFrame::Goal;
      else
        disp.frame = AdvancementFrame::Task;
    }
    if (JsonVal stVal = dobj["show_toast"]; stVal.isBool()) {
      disp.showToast = stVal.asBool();
    }
    if (JsonVal acVal = dobj["announce_to_chat"]; acVal.isBool()) {
      disp.announceToChat = acVal.asBool();
    }
    if (JsonVal hidVal = dobj["hidden"]; hidVal.isBool()) {
      disp.hidden = hidVal.asBool();
    }
    def.display = std::move(disp);
  }

  if (JsonVal robj = obj["rewards"]; robj.isObject()) {
    if (JsonVal xpVal = robj["experience"]; xpVal.isNumber()) {
      def.rewards.experience = xpVal.asInt();
    }
    if (JsonVal recVal = robj["recipes"]; recVal.isArray()) {
      for (JsonVal el : recVal.items()) {
        if (el.isString())
          def.rewards.recipes.push_back(normalizeId(el.asStringView()));
      }
    }
    if (JsonVal lootVal = robj["loot"]; lootVal.isArray()) {
      for (JsonVal el : lootVal.items()) {
        if (el.isString())
          def.rewards.loot.push_back(normalizeId(el.asStringView()));
      }
    }
    if (JsonVal fnVal = robj["function"]; fnVal.isString()) {
      def.rewards.function = normalizeId(fnVal.asStringView());
    }
  }

  if (JsonVal critObj = obj["criteria"]; critObj.isObject()) {
    for (auto [cname, cval] : critObj.entries()) {
      if (!cval.isObject())
        continue;
      std::string cnameStr(cname);
      AdvancementCriterion crit;
      crit.name = cnameStr;
      if (JsonVal trigVal = cval["trigger"]; trigVal.isString()) {
        crit.trigger = criteriaTriggerIdFromString(trigVal.asStringView());
      }
      if (JsonVal condVal = cval["conditions"]; condVal) {
        crit.conditions = parseConditions(crit.trigger, condVal);
      }
      def.criteria.emplace(std::move(cnameStr), std::move(crit));
    }
  }

  if (JsonVal reqsVal = obj["requirements"]; reqsVal.isArray()) {
    for (JsonVal clauseVal : reqsVal.items()) {
      if (!clauseVal.isArray())
        continue;
      std::vector<std::string> clause;
      for (JsonVal nameVal : clauseVal.items()) {
        if (nameVal.isString())
          clause.push_back(nameVal.asString());
      }
      def.requirements.push_back(std::move(clause));
    }
  }

  if (JsonVal telVal = obj["sends_telemetry_event"]; telVal.isBool()) {
    def.sendsTelemetry = telVal.asBool();
  }

  return add(std::move(def), outError);
}

AdvancementRegistry::LoadStats
AdvancementRegistry::loadDatapackDirectory(const std::filesystem::path &root) {
  LoadStats stats;
  std::error_code statEc;
  std::filesystem::path dataDir = root;
  if (std::filesystem::is_directory(root / "data", statEc))
    dataDir = root / "data";
  if (!std::filesystem::is_directory(dataDir, statEc))
    return stats;

  std::error_code dirEc;
  for (const auto &nsEntry :
       std::filesystem::directory_iterator(dataDir, dirEc)) {
    if (dirEc)
      break;
    if (!nsEntry.is_directory())
      continue;
    const std::string ns = nsEntry.path().filename().string();
    for (std::string_view folderName : {"advancement", "advancements"}) {
      const auto advDir = nsEntry.path() / folderName;
      if (!std::filesystem::is_directory(advDir, statEc))
        continue;
      std::error_code recEc;
      for (const auto &fileEntry :
           std::filesystem::recursive_directory_iterator(advDir, recEc)) {
        if (recEc)
          break;
        if (!fileEntry.is_regular_file() ||
            fileEntry.path().extension() != ".json") {
          continue;
        }
        std::error_code relEc;
        std::filesystem::path rel =
            std::filesystem::relative(fileEntry.path(), advDir, relEc);
        if (relEc)
          continue;
        rel.replace_extension();
        std::string relStr = rel.generic_string();
        const std::string id = ns + ":" + relStr;

        std::ifstream in(fileEntry.path(), std::ios::binary);
        if (!in) {
          ++stats.parseErrors;
          stats.errors.push_back("cannot open " + fileEntry.path().string());
          continue;
        }
        std::ostringstream oss;
        oss << in.rdbuf();
        std::string err;
        if (loadSingleJson(id, oss.str(), &err)) {
          ++stats.loadedCount;
        } else {
          ++stats.parseErrors;
          stats.errors.push_back(id + ": " + err);
        }
      }
    }
  }
  computeLayout();
  return stats;
}

void AdvancementRegistry::computeLayout() {
  for (const std::string &rootId : roots()) {
    const AdvancementDefinition *rootDef = get(rootId);
    if (!rootDef || !rootDef->display.has_value())
      continue;
    auto rootNode = std::make_unique<LayoutNode>(rootId, nullptr, nullptr, 1, 0);
    LayoutNode *prev = nullptr;
    buildLayoutChildren(*this, rootId, rootNode.get(), prev, 1);
    rootNode->firstWalk();
    const float minY = rootNode->secondWalk(0.0f, 0, rootNode->y);
    if (minY < 0.0f)
      rootNode->thirdWalk(-minY);
    applyLayoutPositions(*rootNode, definitions_);
  }
}

bool AdvancementRegistry::contains(std::string_view id) const {
  return definitions_.contains(normalizeId(id));
}

const AdvancementDefinition *AdvancementRegistry::get(std::string_view id) const {
  const auto it = definitions_.find(normalizeId(id));
  return it == definitions_.end() ? nullptr : &it->second;
}

std::vector<std::string> AdvancementRegistry::roots() const {
  std::vector<std::string> out;
  for (const auto &[id, def] : definitions_) {
    if (!def.parent.has_value() || !definitions_.contains(*def.parent))
      out.push_back(id);
  }
  return out;
}

std::vector<std::string>
AdvancementRegistry::childrenOf(std::string_view parentId) const {
  const std::string norm = normalizeId(parentId);
  std::vector<std::string> out;
  for (const auto &[id, def] : definitions_) {
    if (def.parent && *def.parent == norm)
      out.push_back(id);
  }
  return out;
}

std::string AdvancementRegistry::rootOf(std::string_view id) const {
  std::string cur = normalizeId(id);
  std::set<std::string> visited;
  while (true) {
    if (!visited.insert(cur).second)
      return cur;
    const auto it = definitions_.find(cur);
    if (it == definitions_.end() || !it->second.parent)
      return cur;
    if (!definitions_.contains(*it->second.parent))
      return cur;
    cur = *it->second.parent;
  }
}

AdvancementRegistry AdvancementRegistry::createBuiltinVanilla() {
  AdvancementRegistry reg;
  reg.registerBuiltinVanilla();
  return reg;
}

void AdvancementRegistry::registerBuiltinVanilla() {
  auto addDef = [&](AdvancementDefinition def) {
    (void)add(std::move(def), nullptr);
  };

  // ---- Story tab ----
  addDef(makeAdv(
      "minecraft:story/root", std::nullopt, "minecraft:grass_block",
      "advancements.story.root.title", "advancements.story.root.description",
      "minecraft:gui/advancements/backgrounds/stone", AdvancementFrame::Task,
      false, false, false,
      {critHasItem("crafting_table", "minecraft:crafting_table")}));
  addDef(makeAdv(
      "minecraft:story/mine_stone", "minecraft:story/root",
      "minecraft:wooden_pickaxe", "advancements.story.mine_stone.title",
      "advancements.story.mine_stone.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("get_stone", "minecraft:stone_tool_materials", true)}));
  addDef(makeAdv(
      "minecraft:story/upgrade_tools", "minecraft:story/mine_stone",
      "minecraft:stone_pickaxe", "advancements.story.upgrade_tools.title",
      "advancements.story.upgrade_tools.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("stone_pickaxe", "minecraft:stone_pickaxe")}));
  addDef(makeAdv(
      "minecraft:story/smelt_iron", "minecraft:story/upgrade_tools",
      "minecraft:iron_ingot", "advancements.story.smelt_iron.title",
      "advancements.story.smelt_iron.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("iron", "minecraft:iron_ingot")}));
  addDef(makeAdv(
      "minecraft:story/iron_tools", "minecraft:story/smelt_iron",
      "minecraft:iron_pickaxe", "advancements.story.iron_tools.title",
      "advancements.story.iron_tools.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("iron_pickaxe", "minecraft:iron_pickaxe")}));
  addDef(makeAdv(
      "minecraft:story/mine_diamond", "minecraft:story/iron_tools",
      "minecraft:diamond", "advancements.story.mine_diamond.title",
      "advancements.story.mine_diamond.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("diamond", "minecraft:diamond")}));
  addDef(makeAdv(
      "minecraft:story/lava_bucket", "minecraft:story/smelt_iron",
      "minecraft:lava_bucket", "advancements.story.lava_bucket.title",
      "advancements.story.lava_bucket.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("lava_bucket", "minecraft:lava_bucket")}));
  addDef(makeAdv(
      "minecraft:story/obtain_armor", "minecraft:story/smelt_iron",
      "minecraft:iron_chestplate", "advancements.story.obtain_armor.title",
      "advancements.story.obtain_armor.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("iron_helmet", "minecraft:iron_helmet"),
       critHasItem("iron_chestplate", "minecraft:iron_chestplate"),
       critHasItem("iron_leggings", "minecraft:iron_leggings"),
       critHasItem("iron_boots", "minecraft:iron_boots")},
      true));
  addDef(makeAdv(
      "minecraft:story/enchant_item", "minecraft:story/mine_diamond",
      "minecraft:enchanted_book", "advancements.story.enchant_item.title",
      "advancements.story.enchant_item.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critSimple("enchanted_item", CriteriaTriggerId::EnchantedItem)}));
  addDef(makeAdv(
      "minecraft:story/form_obsidian", "minecraft:story/lava_bucket",
      "minecraft:obsidian", "advancements.story.form_obsidian.title",
      "advancements.story.form_obsidian.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("obsidian", "minecraft:obsidian")}));
  addDef(makeAdv(
      "minecraft:story/shiny_gear", "minecraft:story/mine_diamond",
      "minecraft:diamond_chestplate", "advancements.story.shiny_gear.title",
      "advancements.story.shiny_gear.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("diamond_helmet", "minecraft:diamond_helmet"),
       critHasItem("diamond_chestplate", "minecraft:diamond_chestplate"),
       critHasItem("diamond_leggings", "minecraft:diamond_leggings"),
       critHasItem("diamond_boots", "minecraft:diamond_boots")},
      true));
  addDef(makeAdv(
      "minecraft:story/enter_the_nether", "minecraft:story/form_obsidian",
      "minecraft:flint_and_steel", "advancements.story.enter_the_nether.title",
      "advancements.story.enter_the_nether.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critChangedDim("entered_nether", "minecraft:the_nether")}));
  addDef(makeAdv(
      "minecraft:story/cure_zombie_villager",
      "minecraft:story/enter_the_nether", "minecraft:golden_apple",
      "advancements.story.cure_zombie_villager.title",
      "advancements.story.cure_zombie_villager.description", std::nullopt,
      AdvancementFrame::Goal, true, true, false,
      {critSimple("cured_zombie", CriteriaTriggerId::CuredZombieVillager)}));
  {
    AdvancementCriterion c;
    c.name = "in_stronghold";
    c.trigger = CriteriaTriggerId::Location;
    AdvLocationPredicate lp;
    lp.structures.push_back("minecraft:stronghold");
    c.conditions.location = std::move(lp);
    addDef(makeAdv(
        "minecraft:story/follow_ender_eye", "minecraft:story/enter_the_nether",
        "minecraft:ender_eye", "advancements.story.follow_ender_eye.title",
        "advancements.story.follow_ender_eye.description", std::nullopt,
        AdvancementFrame::Task, true, true, false, {std::move(c)}));
  }
  addDef(makeAdv(
      "minecraft:story/enter_the_end", "minecraft:story/follow_ender_eye",
      "minecraft:end_stone", "advancements.story.enter_the_end.title",
      "advancements.story.enter_the_end.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critChangedDim("entered_end", "minecraft:the_end")}));

  // ---- Nether tab ----
  addDef(makeAdv(
      "minecraft:nether/root", std::nullopt, "minecraft:red_nether_bricks",
      "advancements.nether.root.title", "advancements.nether.root.description",
      "minecraft:gui/advancements/backgrounds/nether", AdvancementFrame::Task,
      false, false, false,
      {critChangedDim("entered_nether", "minecraft:the_nether")}));
  {
    auto c = critSimple("distract_piglin", CriteriaTriggerId::ThrownItemPickedUpByEntity);
    c.conditions.item.emplace().tag = "minecraft:piglin_loved";
    auto &piglin = c.conditions.entity.emplace();
    piglin.types.emplace_back("minecraft:piglin");
    piglin.isBaby = false;
    c.conditions.excludePiglinSafeArmor = true;
    // TODO: the alternate item_used_on_entity criterion belongs to direct barter.
    addDef(makeAdv(
        "minecraft:nether/distract_piglin", "minecraft:nether/root",
        "minecraft:gold_ingot", "advancements.nether.distract_piglin.title",
        "advancements.nether.distract_piglin.description", std::nullopt,
        AdvancementFrame::Task, true, true, false, {std::move(c)}));
  }
  {
    AdvancementCriterion c = critKilledEntity("killed_ghast", "minecraft:ghast");
    AdvDamageSourcePredicate ds;
    ds.tags.push_back("minecraft:is_projectile");
    AdvEntityPredicate dir;
    dir.types.push_back("minecraft:fireball");
    ds.directEntity = std::move(dir);
    c.conditions.killingBlow = std::move(ds);
    addDef(makeAdv(
        "minecraft:nether/return_to_sender", "minecraft:nether/root",
        "minecraft:fire_charge", "advancements.nether.return_to_sender.title",
        "advancements.nether.return_to_sender.description", std::nullopt,
        AdvancementFrame::Challenge, true, true, false, {std::move(c)}, false,
        50));
  }
  {
    AdvancementCriterion c;
    c.name = "fortress";
    c.trigger = CriteriaTriggerId::Location;
    AdvLocationPredicate lp;
    lp.structures.push_back("minecraft:fortress");
    c.conditions.location = std::move(lp);
    addDef(makeAdv(
        "minecraft:nether/find_fortress", "minecraft:nether/root",
        "minecraft:nether_bricks", "advancements.nether.find_fortress.title",
        "advancements.nether.find_fortress.description", std::nullopt,
        AdvancementFrame::Task, true, true, false, {std::move(c)}));
  }
  addDef(makeAdv(
      "minecraft:nether/obtain_blaze_rod", "minecraft:nether/find_fortress",
      "minecraft:blaze_rod", "advancements.nether.obtain_blaze_rod.title",
      "advancements.nether.obtain_blaze_rod.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("blaze_rod", "minecraft:blaze_rod")}));
  addDef(makeAdv(
      "minecraft:nether/brew_potion", "minecraft:nether/obtain_blaze_rod",
      "minecraft:potion", "advancements.nether.brew_potion.title",
      "advancements.nether.brew_potion.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critSimple("potion", CriteriaTriggerId::BrewedPotion)}));
  addDef(makeAdv(
      "minecraft:nether/get_wither_skull", "minecraft:nether/find_fortress",
      "minecraft:wither_skeleton_skull",
      "advancements.nether.get_wither_skull.title",
      "advancements.nether.get_wither_skull.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("wither_skull", "minecraft:wither_skeleton_skull")}));
  {
    AdvancementCriterion c;
    c.name = "summoned";
    c.trigger = CriteriaTriggerId::SummonedEntity;
    AdvEntityPredicate ep;
    ep.types.push_back("minecraft:wither");
    c.conditions.entity = std::move(ep);
    addDef(makeAdv(
        "minecraft:nether/summon_wither", "minecraft:nether/get_wither_skull",
        "minecraft:nether_star", "advancements.nether.summon_wither.title",
        "advancements.nether.summon_wither.description", std::nullopt,
        AdvancementFrame::Task, true, true, false, {std::move(c)}));
  }
  addDef(makeAdv(
      "minecraft:nether/obtain_ancient_debris", "minecraft:nether/root",
      "minecraft:ancient_debris",
      "advancements.nether.obtain_ancient_debris.title",
      "advancements.nether.obtain_ancient_debris.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critHasItem("ancient_debris", "minecraft:ancient_debris")}));
  addDef(makeAdv(
      "minecraft:nether/netherite_armor",
      "minecraft:nether/obtain_ancient_debris", "minecraft:netherite_chestplate",
      "advancements.nether.netherite_armor.title",
      "advancements.nether.netherite_armor.description", std::nullopt,
      AdvancementFrame::Challenge, true, true, false,
      {critHasItem("netherite_helmet", "minecraft:netherite_helmet"),
       critHasItem("netherite_chestplate", "minecraft:netherite_chestplate"),
       critHasItem("netherite_leggings", "minecraft:netherite_leggings"),
       critHasItem("netherite_boots", "minecraft:netherite_boots")},
      false, 100));

  // ---- End tab ----
  addDef(makeAdv(
      "minecraft:end/root", std::nullopt, "minecraft:end_stone",
      "advancements.end.root.title", "advancements.end.root.description",
      "minecraft:gui/advancements/backgrounds/end", AdvancementFrame::Task,
      false, false, false,
      {critChangedDim("entered_end", "minecraft:the_end")}));
  addDef(makeAdv(
      "minecraft:end/kill_dragon", "minecraft:end/root",
      "minecraft:dragon_head", "advancements.end.kill_dragon.title",
      "advancements.end.kill_dragon.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critKilledEntity("killed_dragon", "minecraft:ender_dragon")}));
  {
    AdvancementCriterion c;
    c.name = "entered_end_gateway";
    c.trigger = CriteriaTriggerId::EnterBlock;
    AdvBlockPredicate bp;
    bp.blocks.push_back("minecraft:end_gateway");
    c.conditions.block = std::move(bp);
    addDef(makeAdv(
        "minecraft:end/enter_end_gateway", "minecraft:end/kill_dragon",
        "minecraft:ender_pearl", "advancements.end.enter_end_gateway.title",
        "advancements.end.enter_end_gateway.description", std::nullopt,
        AdvancementFrame::Task, true, true, false, {std::move(c)}));
  }
  {
    AdvancementCriterion c;
    c.name = "summoned_dragon";
    c.trigger = CriteriaTriggerId::SummonedEntity;
    AdvEntityPredicate ep;
    ep.types.push_back("minecraft:ender_dragon");
    c.conditions.entity = std::move(ep);
    addDef(makeAdv(
        "minecraft:end/respawn_dragon", "minecraft:end/kill_dragon",
        "minecraft:end_crystal", "advancements.end.respawn_dragon.title",
        "advancements.end.respawn_dragon.description", std::nullopt,
        AdvancementFrame::Goal, true, true, false, {std::move(c)}));
  }
  {
    AdvancementCriterion c;
    c.name = "in_city";
    c.trigger = CriteriaTriggerId::Location;
    AdvLocationPredicate lp;
    lp.structures.push_back("minecraft:end_city");
    c.conditions.location = std::move(lp);
    addDef(makeAdv(
        "minecraft:end/find_end_city", "minecraft:end/enter_end_gateway",
        "minecraft:purpur_block", "advancements.end.find_end_city.title",
        "advancements.end.find_end_city.description", std::nullopt,
        AdvancementFrame::Task, true, true, false, {std::move(c)}));
  }
  addDef(makeAdv(
      "minecraft:end/elytra", "minecraft:end/find_end_city",
      "minecraft:elytra", "advancements.end.elytra.title",
      "advancements.end.elytra.description", std::nullopt,
      AdvancementFrame::Goal, true, true, false,
      {critHasItem("elytra", "minecraft:elytra")}));
  addDef(makeAdv(
      "minecraft:end/dragon_egg", "minecraft:end/kill_dragon",
      "minecraft:dragon_egg", "advancements.end.dragon_egg.title",
      "advancements.end.dragon_egg.description", std::nullopt,
      AdvancementFrame::Goal, true, true, false,
      {critHasItem("dragon_egg", "minecraft:dragon_egg")}));

  // ---- Adventure tab ----
  addDef(makeAdv(
      "minecraft:adventure/root", std::nullopt, "minecraft:map",
      "advancements.adventure.root.title",
      "advancements.adventure.root.description",
      "minecraft:gui/advancements/backgrounds/adventure",
      AdvancementFrame::Task, false, false, false,
      {critKilledEntity("killed_something", std::nullopt),
       critSimple("killed_by_something", CriteriaTriggerId::EntityKilledPlayer)},
      true));
  addDef(makeAdv(
      "minecraft:adventure/kill_a_mob", "minecraft:adventure/root",
      "minecraft:iron_sword", "advancements.adventure.kill_a_mob.title",
      "advancements.adventure.kill_a_mob.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critKilledEntity("zombie", "minecraft:zombie"),
       critKilledEntity("skeleton", "minecraft:skeleton"),
       critKilledEntity("creeper", "minecraft:creeper"),
       critKilledEntity("spider", "minecraft:spider"),
       critKilledEntity("enderman", "minecraft:enderman")},
      true));
  addDef(makeAdv(
      "minecraft:adventure/totem_of_undying", "minecraft:adventure/kill_a_mob",
      "minecraft:totem_of_undying",
      "advancements.adventure.totem_of_undying.title",
      "advancements.adventure.totem_of_undying.description", std::nullopt,
      AdvancementFrame::Goal, true, true, false,
      {critSimple("used_totem", CriteriaTriggerId::UsedTotem)}));
  {
    AdvancementCriterion c;
    c.name = "summoned_golem";
    c.trigger = CriteriaTriggerId::SummonedEntity;
    AdvEntityPredicate ep;
    ep.types.push_back("minecraft:iron_golem");
    c.conditions.entity = std::move(ep);
    addDef(makeAdv(
        "minecraft:adventure/summon_iron_golem", "minecraft:adventure/root",
        "minecraft:carved_pumpkin",
        "advancements.adventure.summon_iron_golem.title",
        "advancements.adventure.summon_iron_golem.description", std::nullopt,
        AdvancementFrame::Goal, true, true, false, {std::move(c)}));
  }
  addDef(makeAdv(
      "minecraft:adventure/hero_of_the_village", "minecraft:adventure/root",
      "minecraft:white_banner",
      "advancements.adventure.hero_of_the_village.title",
      "advancements.adventure.hero_of_the_village.description", std::nullopt,
      AdvancementFrame::Challenge, true, true, true,
      {critSimple("hero_of_the_village", CriteriaTriggerId::HeroOfTheVillage)},
      false, 100));

  // ---- Husbandry tab ----
  {
    AdvancementCriterion c = critSimple("consumed_item", CriteriaTriggerId::ConsumeItem);
    addDef(makeAdv(
        "minecraft:husbandry/root", std::nullopt, "minecraft:hay_block",
        "advancements.husbandry.root.title",
        "advancements.husbandry.root.description",
        "minecraft:gui/advancements/backgrounds/husbandry",
        AdvancementFrame::Task, false, false, false, {std::move(c)}));
  }
  {
    auto c = critSimple("allay_deliver_item_to_player",
                        CriteriaTriggerId::ThrownItemPickedUpByPlayer);
    c.conditions.entity.emplace().types.emplace_back("minecraft:allay");
    addDef(makeAdv(
        "minecraft:husbandry/allay_deliver_item_to_player", "minecraft:husbandry/root",
        "minecraft:cookie", "advancements.husbandry.allay_deliver_item_to_player.title",
        "advancements.husbandry.allay_deliver_item_to_player.description",
        std::nullopt, AdvancementFrame::Task, true, true, true, {std::move(c)}));
  }
  {
    // VanillaHusbandryAdvancements.addFish uses a fixed OR list, independent
    // of the reloadable #fishes tag used by the catch statistic.
    std::vector<AdvancementCriterion> fish;
    for (const char *id : {"cod", "tropical_fish", "pufferfish", "salmon"}) {
      auto criterion = critSimple(id, CriteriaTriggerId::FishingRodHooked);
      criterion.conditions.item.emplace().items.push_back(normalizeId(id));
      fish.push_back(std::move(criterion));
    }
    addDef(makeAdv(
        "minecraft:husbandry/fishy_business", "minecraft:husbandry/root",
        "minecraft:fishing_rod", "advancements.husbandry.fishy_business.title",
        "advancements.husbandry.fishy_business.description", std::nullopt,
        AdvancementFrame::Task, true, true, false, std::move(fish), true));
  }
  addDef(makeAdv(
      "minecraft:husbandry/breed_an_animal", "minecraft:husbandry/root",
      "minecraft:wheat", "advancements.husbandry.breed_an_animal.title",
      "advancements.husbandry.breed_an_animal.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critSimple("bred", CriteriaTriggerId::BredAnimals)}));
  addDef(makeAdv(
      "minecraft:husbandry/tame_an_animal", "minecraft:husbandry/root",
      "minecraft:lead", "advancements.husbandry.tame_an_animal.title",
      "advancements.husbandry.tame_an_animal.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {critSimple("tamed_animal", CriteriaTriggerId::TameAnimal)}));
  addDef(makeAdv(
      "minecraft:husbandry/plant_seed", "minecraft:husbandry/root",
      "minecraft:wheat", "advancements.husbandry.plant_seed.title",
      "advancements.husbandry.plant_seed.description", std::nullopt,
      AdvancementFrame::Task, true, true, false,
      {[&]() {
        AdvancementCriterion c;
        c.name = "wheat";
        c.trigger = CriteriaTriggerId::PlacedBlock;
        AdvBlockPredicate bp;
        bp.blocks.push_back("minecraft:wheat");
        c.conditions.block = std::move(bp);
        return c;
      }()}));

  computeLayout();
}

// ---------------------------------------------------------------------------
// AdvancementProgress
// ---------------------------------------------------------------------------

bool AdvancementProgress::hasProgress() const noexcept {
  for (const auto &[_, crit] : criteria) {
    if (crit.granted)
      return true;
  }
  return false;
}

void AdvancementProgress::recomputeDone(const AdvancementDefinition &def) {
  const auto reqs = def.effectiveRequirements();
  if (reqs.empty()) {
    done = false;
    return;
  }
  for (const auto &clause : reqs) {
    bool clauseOk = false;
    for (const auto &name : clause) {
      const auto it = criteria.find(name);
      if (it != criteria.end() && it->second.granted) {
        clauseOk = true;
        break;
      }
    }
    if (!clauseOk) {
      done = false;
      return;
    }
  }
  done = true;
}

// ---------------------------------------------------------------------------
// PlayerAdvancements
// ---------------------------------------------------------------------------

std::string
PlayerAdvancements::formatObtainedTimestamp(std::int64_t epochMillis) {
  std::int64_t sec = epochMillis / 1000;
  if (epochMillis < 0 && (epochMillis % 1000) != 0)
    --sec;
  int year = 0, mon = 0, day = 0, hour = 0, min = 0, second = 0;
  splitUtcSeconds(sec, year, mon, day, hour, min, second);
  char buf[40]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d +0000", year,
                mon, day, hour, min, second);
  return std::string(buf);
}

std::string PlayerAdvancements::formatIso8601Utc(std::int64_t epochMillis) {
  std::int64_t sec = epochMillis / 1000;
  if (epochMillis < 0 && (epochMillis % 1000) != 0)
    --sec;
  int year = 0, mon = 0, day = 0, hour = 0, min = 0, second = 0;
  splitUtcSeconds(sec, year, mon, day, hour, min, second);
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", year, mon,
                day, hour, min, second);
  return std::string(buf);
}

std::optional<std::int64_t>
PlayerAdvancements::parseTimestampToEpochMillis(std::string_view text) {
  auto parseDigits = [](std::string_view sv, std::size_t pos, std::size_t len,
                        int &out) -> bool {
    if (pos + len > sv.size())
      return false;
    int val = 0;
    for (std::size_t i = 0; i < len; ++i) {
      const char ch = sv[pos + i];
      if (ch < '0' || ch > '9')
        return false;
      val = val * 10 + (ch - '0');
    }
    out = val;
    return true;
  };
  auto isLeapYear = [](int y) -> bool {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
  };
  auto daysInMonth = [&](int y, int m) -> int {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30,
                                      31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12)
      return 0;
    return (m == 2 && isLeapYear(y)) ? 29 : kDays[m - 1];
  };
  auto validateDateTime = [&](int year, int mon, int day, int hour, int min,
                              int sec) -> bool {
    if (year < 0 || year > 9999 || mon < 1 || mon > 12)
      return false;
    if (day < 1 || day > daysInMonth(year, mon))
      return false;
    if (hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 59)
      return false;
    return true;
  };
  auto utcSecondsFromDateTime = [](int year, int mon, int day, int hour,
                                   int min, int sec) noexcept -> std::int64_t {
    const std::int64_t days = daysFromCivil(
        static_cast<std::int64_t>(year), static_cast<unsigned>(mon),
        static_cast<unsigned>(day));
    return days * 86400LL + static_cast<std::int64_t>(hour) * 3600LL +
           static_cast<std::int64_t>(min) * 60LL +
           static_cast<std::int64_t>(sec);
  };

  int year = 0, mon = 0, day = 0, hour = 0, min = 0, sec = 0;
  // Format 1: Vanilla Java AdvancementProgress ("yyyy-MM-dd HH:mm:ss Z")
  if (text.size() == 25 && text[4] == '-' && text[7] == '-' &&
      text[10] == ' ' && text[13] == ':' && text[16] == ':' &&
      text[19] == ' ' && (text[20] == '+' || text[20] == '-')) {
    int tzHour = 0, tzMin = 0;
    if (!parseDigits(text, 0, 4, year) || !parseDigits(text, 5, 2, mon) ||
        !parseDigits(text, 8, 2, day) || !parseDigits(text, 11, 2, hour) ||
        !parseDigits(text, 14, 2, min) || !parseDigits(text, 17, 2, sec) ||
        !parseDigits(text, 21, 2, tzHour) || !parseDigits(text, 23, 2, tzMin)) {
      return std::nullopt;
    }
    // Java ZoneOffset allows -18:00..+18:00 inclusive (max 64800 seconds).
    const bool validOffset =
        tzMin <= 59 && (tzHour < 18 || (tzHour == 18 && tzMin == 0));
    if (!validateDateTime(year, mon, day, hour, min, sec) || !validOffset) {
      return std::nullopt;
    }
    std::int64_t epochSec =
        utcSecondsFromDateTime(year, mon, day, hour, min, sec);
    const std::int64_t offsetSec =
        (static_cast<std::int64_t>(tzHour) * 3600LL +
         static_cast<std::int64_t>(tzMin) * 60LL) *
        (text[20] == '-' ? -1LL : 1LL);
    epochSec -= offsetSec;
    return epochSec * 1000LL;
  }

  // Format 2: Legacy TuffMC ISO-8601 UTC ("YYYY-MM-DDTHH:MM:SSZ", optional ".sss")
  if (text.size() >= 20 && text[4] == '-' && text[7] == '-' &&
      text[10] == 'T' && text[13] == ':' && text[16] == ':') {
    if (!parseDigits(text, 0, 4, year) || !parseDigits(text, 5, 2, mon) ||
        !parseDigits(text, 8, 2, day) || !parseDigits(text, 11, 2, hour) ||
        !parseDigits(text, 14, 2, min) || !parseDigits(text, 17, 2, sec)) {
      return std::nullopt;
    }
    if (!validateDateTime(year, mon, day, hour, min, sec))
      return std::nullopt;
    int fracMs = 0;
    std::size_t pos = 19;
    if (pos < text.size() && text[pos] == '.') {
      ++pos;
      const std::size_t fracStart = pos;
      int scale = 100;
      while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
        if (scale > 0) {
          fracMs += (text[pos] - '0') * scale;
          scale /= 10;
        }
        ++pos;
      }
      if (pos == fracStart)
        return std::nullopt;
    }
    if (pos + 1 != text.size() || text[pos] != 'Z')
      return std::nullopt;
    return utcSecondsFromDateTime(year, mon, day, hour, min, sec) * 1000LL +
           static_cast<std::int64_t>(fracMs);
  }

  return std::nullopt;
}

void PlayerAdvancements::ensureInitialized(const AdvancementRegistry &registry,
                                           const AdvancementDefinition &def) {
  (void)registry;
  auto &prog = progress_[def.id];
  for (const auto &[cname, _] : def.criteria) {
    prog.criteria.try_emplace(cname, CriterionProgress{});
  }
  for (auto it = prog.criteria.begin(); it != prog.criteria.end();) {
    if (!def.criteria.contains(it->first))
      it = prog.criteria.erase(it);
    else
      ++it;
  }
  prog.recomputeDone(def);
}

void PlayerAdvancements::markTreeRootDirty(const AdvancementRegistry &registry,
                                           std::string_view advancementId) {
  const std::string root = registry.rootOf(advancementId);
  if (!root.empty())
    rootsToUpdate_.insert(root);
}

bool PlayerAdvancements::grantCriterion(
    const AdvancementRegistry &registry, std::string_view advancementId,
    std::string_view criterionName, std::optional<std::int64_t> epochMillis) {
  const AdvancementDefinition *def = registry.get(advancementId);
  if (!def)
    return false;
  if (!def->criteria.contains(std::string(criterionName)))
    return false;

  ensureInitialized(registry, *def);
  auto &prog = progress_[def->id];
  const bool wasDone = prog.isDone();
  auto &crit = prog.criteria[std::string(criterionName)];
  if (crit.granted)
    return false;

  const std::int64_t ts = epochMillis.value_or(currentEpochMillis());
  crit.granted = true;
  crit.obtainedEpochMillis = ts;
  crit.obtainedIsoUtc = formatObtainedTimestamp(ts);

  prog.recomputeDone(*def);
  progressChanged_.insert(def->id);

  if (!wasDone && prog.isDone()) {
    markTreeRootDirty(registry, def->id);
    if (rewardCallback_)
      rewardCallback_(*def);
    if (announceCallback_ && def->display && def->display->announceToChat)
      announceCallback_(*def);
  } else {
    markTreeRootDirty(registry, def->id);
  }
  return true;
}

bool PlayerAdvancements::revokeCriterion(const AdvancementRegistry &registry,
                                         std::string_view advancementId,
                                         std::string_view criterionName) {
  const AdvancementDefinition *def = registry.get(advancementId);
  if (!def)
    return false;
  if (!def->criteria.contains(std::string(criterionName)))
    return false;

  ensureInitialized(registry, *def);
  auto &prog = progress_[def->id];
  const bool wasDone = prog.isDone();
  auto &crit = prog.criteria[std::string(criterionName)];
  if (!crit.granted)
    return false;

  crit.granted = false;
  crit.obtainedEpochMillis = 0;
  crit.obtainedIsoUtc.clear();

  prog.recomputeDone(*def);
  progressChanged_.insert(def->id);
  if (wasDone && !prog.isDone())
    markTreeRootDirty(registry, def->id);
  else
    markTreeRootDirty(registry, def->id);
  return true;
}

bool PlayerAdvancements::grantAdvancement(
    const AdvancementRegistry &registry, std::string_view advancementId,
    std::optional<std::int64_t> epochMillis) {
  const AdvancementDefinition *def = registry.get(advancementId);
  if (!def)
    return false;
  bool anyChanged = false;
  const std::int64_t ts = epochMillis.value_or(currentEpochMillis());
  for (const auto &[cname, _] : def->criteria) {
    if (grantCriterion(registry, def->id, cname, ts))
      anyChanged = true;
  }
  return anyChanged;
}

bool PlayerAdvancements::revokeAdvancement(const AdvancementRegistry &registry,
                                           std::string_view advancementId) {
  const AdvancementDefinition *def = registry.get(advancementId);
  if (!def)
    return false;
  bool anyChanged = false;
  for (const auto &[cname, _] : def->criteria) {
    if (revokeCriterion(registry, def->id, cname))
      anyChanged = true;
  }
  return anyChanged;
}

bool PlayerAdvancements::isDone(std::string_view advancementId) const {
  const auto it = progress_.find(normalizeId(advancementId));
  return it != progress_.end() && it->second.isDone();
}

bool PlayerAdvancements::hasProgress(std::string_view advancementId) const {
  const auto it = progress_.find(normalizeId(advancementId));
  return it != progress_.end() && it->second.hasProgress();
}

const AdvancementProgress *
PlayerAdvancements::progressOf(std::string_view advancementId) const {
  const auto it = progress_.find(normalizeId(advancementId));
  return it == progress_.end() ? nullptr : &it->second;
}

namespace {
enum class VisRule : std::uint8_t { Show = 0, Hide = 1, NoChange = 2 };

VisRule evalVisibilityRule(const AdvancementDefinition &def, bool isDone) {
  if (!def.display.has_value())
    return VisRule::Hide;
  if (isDone)
    return VisRule::Show;
  return def.display->hidden ? VisRule::Hide : VisRule::NoChange;
}

bool evalUnfinishedVisibility(const std::vector<VisRule> &ascendants) {
  const std::size_t n = ascendants.size();
  for (std::size_t offset = 0; offset <= 2 && offset < n; ++offset) {
    const VisRule r = ascendants[n - 1 - offset];
    if (r == VisRule::Show)
      return true;
    if (r == VisRule::Hide)
      return false;
  }
  return false;
}

bool evaluateVisibilityRecursive(
    const AdvancementRegistry &registry, std::string_view id,
    std::vector<VisRule> &ascendants,
    const std::function<bool(std::string_view)> &isDoneFn,
    std::map<std::string, bool> &outVisibility) {
  const AdvancementDefinition *def = registry.get(id);
  if (!def)
    return false;
  const bool selfDone = isDoneFn(id);
  const VisRule rule = evalVisibilityRule(*def, selfDone);
  bool selfOrDescendantDone = selfDone;
  ascendants.push_back(rule);
  for (const auto &childId : registry.childrenOf(id)) {
    if (evaluateVisibilityRecursive(registry, childId, ascendants, isDoneFn,
                                    outVisibility)) {
      selfOrDescendantDone = true;
    }
  }
  const bool vis =
      selfOrDescendantDone || evalUnfinishedVisibility(ascendants);
  ascendants.pop_back();
  outVisibility[def->id] = vis;
  return selfOrDescendantDone;
}
} // namespace

void PlayerAdvancements::evaluateVisibilityForRoot(
    const AdvancementRegistry &registry, std::string_view rootId,
    const std::function<bool(std::string_view)> &isDoneFn,
    std::map<std::string, bool> &outVisibility) {
  std::vector<VisRule> stack{VisRule::NoChange, VisRule::NoChange,
                             VisRule::NoChange};
  (void)evaluateVisibilityRecursive(registry, rootId, stack, isDoneFn,
                                    outVisibility);
}

AdvancementSyncUpdate
PlayerAdvancements::consumeDirtyUpdate(const AdvancementRegistry &registry) {
  AdvancementSyncUpdate update;
  update.reset = isFirstSync_;

  if (isFirstSync_) {
    for (const auto &rootId : registry.roots())
      rootsToUpdate_.insert(rootId);
  }

  for (const auto &rootId : rootsToUpdate_) {
    std::map<std::string, bool> visMap;
    evaluateVisibilityForRoot(
        registry, rootId,
        [this](std::string_view id) { return this->isDone(id); }, visMap);
    for (const auto &[id, shouldBeVisible] : visMap) {
      if (shouldBeVisible) {
        if (visible_.insert(id).second) {
          update.added.push_back(id);
          if (progress_.contains(id))
            progressChanged_.insert(id);
        }
      } else {
        if (visible_.erase(id) > 0)
          update.removed.push_back(id);
      }
    }
  }
  rootsToUpdate_.clear();

  for (const auto &id : progressChanged_) {
    if (visible_.contains(id)) {
      if (const auto it = progress_.find(id); it != progress_.end())
        update.progress.emplace(id, it->second);
    }
  }
  progressChanged_.clear();
  isFirstSync_ = false;
  return update;
}

AdvancementSyncUpdate
PlayerAdvancements::buildSyncSnapshot(const AdvancementRegistry &registry,
                                      bool reset) const {
  AdvancementSyncUpdate update;
  update.reset = reset;

  if (reset) {
    for (const auto &rootId : registry.roots()) {
      std::map<std::string, bool> visMap;
      evaluateVisibilityForRoot(
          registry, rootId,
          [this](std::string_view id) { return this->isDone(id); }, visMap);
      for (const auto &[id, shouldBeVisible] : visMap) {
        if (shouldBeVisible) {
          update.added.push_back(id);
          if (const auto it = progress_.find(id);
              it != progress_.end() && it->second.hasProgress()) {
            update.progress.emplace(id, it->second);
          }
        }
      }
    }
    return update;
  }

  // Non-reset const preview of currently visible/dirty advancements.
  std::set<std::string> simulatedVisible = visible_;
  std::set<std::string> simulatedProgress = progressChanged_;
  for (const auto &rootId : rootsToUpdate_) {
    std::map<std::string, bool> visMap;
    evaluateVisibilityForRoot(
        registry, rootId,
        [this](std::string_view id) { return this->isDone(id); }, visMap);
    for (const auto &[id, shouldBeVisible] : visMap) {
      if (shouldBeVisible) {
        if (simulatedVisible.insert(id).second) {
          update.added.push_back(id);
          if (progress_.contains(id))
            simulatedProgress.insert(id);
        }
      } else {
        if (simulatedVisible.erase(id) > 0)
          update.removed.push_back(id);
      }
    }
  }
  for (const auto &id : simulatedProgress) {
    if (simulatedVisible.contains(id)) {
      if (const auto it = progress_.find(id); it != progress_.end())
        update.progress.emplace(id, it->second);
    }
  }
  return update;
}

void PlayerAdvancements::markAllDirty(const AdvancementRegistry &registry) {
  isFirstSync_ = true;
  visible_.clear();
  for (const auto &rootId : registry.roots())
    rootsToUpdate_.insert(rootId);
  for (const auto &[id, prog] : progress_) {
    if (prog.hasProgress())
      progressChanged_.insert(id);
  }
}

void PlayerAdvancements::reset() {
  progress_.clear();
  visible_.clear();
  progressChanged_.clear();
  rootsToUpdate_.clear();
  isFirstSync_ = true;
}

std::filesystem::path
PlayerAdvancements::advancementFilePath(const std::filesystem::path &worldDir,
                                        std::string_view dashedUuid) {
  return storage::WorldLayout(worldDir).playerAdvancements(dashedUuid);
}

std::string PlayerAdvancements::saveJson() const {
  JsonMutDoc doc;
  JsonMutVal rootObj = doc.makeObject();
  for (const auto &[advId, prog] : progress_) {
    if (!prog.hasProgress())
      continue;
    JsonMutVal critObj = doc.makeObject();
    for (const auto &[cname, crit] : prog.criteria) {
      if (crit.granted) {
        critObj.putString(cname,
                          formatObtainedTimestamp(crit.obtainedEpochMillis));
      }
    }
    JsonMutVal advObj = doc.makeObject();
    advObj.put("criteria", critObj);
    advObj.putBool("done", prog.done);
    rootObj.put(advId, advObj);
  }
  rootObj.putInt("DataVersion", kDataVersion);
  doc.setRoot(rootObj);
  return doc.serialize(true);
}

bool PlayerAdvancements::loadJson(std::string_view jsonText,
                                  const AdvancementRegistry &registry,
                                  std::string *outError) {
  std::string err;
  JsonDoc doc = JsonDoc::parse(jsonText, &err);
  if (!doc || !doc.root().isObject()) {
    if (outError)
      *outError = err.empty() ? "player advancements JSON must be an object" : err;
    return false;
  }

  reset();
  for (auto [key, val] : doc.root().entries()) {
    if (key == "DataVersion")
      continue;
    if (!val.isObject())
      continue;
    const AdvancementDefinition *def = registry.get(key);
    if (!def)
      continue;
    ensureInitialized(registry, *def);
    auto &prog = progress_[def->id];
    if (JsonVal critObj = val["criteria"]; critObj.isObject()) {
      for (auto [cname, tsVal] : critObj.entries()) {
        std::string cnameStr(cname);
        if (!tsVal.isString() || !def->criteria.contains(cnameStr))
          continue;
        auto parsedMs = parseTimestampToEpochMillis(tsVal.asStringView());
        if (!parsedMs.has_value())
          continue;
        auto &cp = prog.criteria[cnameStr];
        cp.granted = true;
        cp.obtainedEpochMillis = *parsedMs;
        cp.obtainedIsoUtc = formatObtainedTimestamp(*parsedMs);
      }
    }
    prog.recomputeDone(*def);
    progressChanged_.insert(def->id);
    markTreeRootDirty(registry, def->id);
  }
  return true;
}

void PlayerAdvancements::saveToFile(const std::filesystem::path &path) const {
  writeUtf8Atomic(path, saveJson());
}

bool PlayerAdvancements::loadFromFile(const std::filesystem::path &path,
                                      const AdvancementRegistry &registry,
                                      std::string *outError) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    reset();
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (outError)
      *outError = "cannot open " + path.string();
    return false;
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  return loadJson(oss.str(), registry, outError);
}

// ---------------------------------------------------------------------------
// CriteriaTriggerEngine
// ---------------------------------------------------------------------------

bool CriteriaTriggerEngine::matchesCriterion(const AdvancementCriterion &crit,
                                             const TriggerContext &ctx,
                                             const WorldTagBundle *tags) {
  const auto &c = crit.conditions;
  if (crit.trigger == CriteriaTriggerId::Impossible ||
      crit.trigger == CriteriaTriggerId::Unknown) {
    return false;
  }
  // 对齐 SimpleCriterionTrigger.trigger：所有支持的触发器均先校验通用 player 谓词。
  if (c.player && !matchesPlayerPredicate(*c.player, ctx, tags))
    return false;
  switch (crit.trigger) {
  case CriteriaTriggerId::Impossible:
  case CriteriaTriggerId::Unknown:
    return false;

  case CriteriaTriggerId::InventoryChanged: {
    if (!c.emptySlots.matches(ctx.emptySlots) ||
        !c.fullSlots.matches(ctx.fullSlots) ||
        !c.occupiedSlots.matches(ctx.occupiedSlots)) {
      return false;
    }
    if (c.items.empty())
      return true;
    // 对齐 InventoryChangeTrigger.java:86-104：
    // 恰好 1 条物品谓词且存在变更物品上下文时仅检验变更物品；多条谓词时全背包匹配。
    if (c.items.size() == 1) {
      if (ctx.changedStack.has_value()) {
        return !ctx.changedStack->empty() &&
               matchesItemPredicate(c.items[0], *ctx.changedStack, tags);
      }
      for (const auto &stack : ctx.inventoryItems) {
        if (!stack.empty() && matchesItemPredicate(c.items[0], stack, tags))
          return true;
      }
      return false;
    }
    for (const auto &reqItem : c.items) {
      bool matchedAny = false;
      for (const auto &stack : ctx.inventoryItems) {
        if (!stack.empty() && matchesItemPredicate(reqItem, stack, tags)) {
          matchedAny = true;
          break;
        }
      }
      if (!matchedAny)
        return false;
    }
    return true;
  }

  case CriteriaTriggerId::PlayerKilledEntity:
  case CriteriaTriggerId::EntityKilledPlayer: {
    if (c.entity && !matchesEntityPredicate(*c.entity, ctx.entityType, tags))
      return false;
    if (c.killingBlow &&
        !matchesDamageSourcePredicate(*c.killingBlow, ctx, tags))
      return false;
    return true;
  }

  case CriteriaTriggerId::FishingRodHooked:
    if (c.rod && !matchesItemPredicate(*c.rod, ctx.item, tags))
      return false;
    if (c.entity) {
      if (!matchesEntityPredicate(*c.entity, ctx.entityType, tags))
        return false;
      if (c.entity->isBaby && ctx.pickupEntityBaby &&
          c.entity->isBaby != ctx.pickupEntityBaby)
        return false;
      if (c.entity->inOpenWater && c.entity->inOpenWater != ctx.fishingOpenWater)
        return false;
    }
    return !c.item ||
           std::any_of(ctx.fishingItems.begin(), ctx.fishingItems.end(),
                       [&](const ItemStack &stack) {
                         return matchesItemPredicate(*c.item, stack, tags);
                       });

  case CriteriaTriggerId::ThrownItemPickedUpByEntity:
  case CriteriaTriggerId::ThrownItemPickedUpByPlayer:
    if (c.excludePiglinSafeArmor && ctx.wearingPiglinSafeArmor != false)
      return false;
    if (c.entity && c.entity->isBaby && c.entity->isBaby != ctx.pickupEntityBaby)
      return false;
    return (!c.item || matchesItemPredicate(*c.item, ctx.item, tags)) &&
           (!c.entity || matchesEntityPredicate(*c.entity, ctx.entityType, tags));

  case CriteriaTriggerId::ConsumeItem:
  case CriteriaTriggerId::UsedTotem: {
    if (c.item && !matchesItemPredicate(*c.item, ctx.item, tags))
      return false;
    return true;
  }

  case CriteriaTriggerId::EnchantedItem: {
    if (c.item && !matchesItemPredicate(*c.item, ctx.item, tags))
      return false;
    if (!c.levels.matches(ctx.enchantLevels))
      return false;
    return true;
  }

  case CriteriaTriggerId::PlacedBlock: {
    if (c.block &&
        !matchesBlockPredicate(*c.block, ctx.blockId, ctx.blockStateProperties,
                               tags)) {
      return false;
    }
    if (c.location && !matchesLocationPredicate(*c.location, ctx, tags))
      return false;
    return true;
  }

  case CriteriaTriggerId::EnterBlock: {
    if (c.block &&
        !matchesBlockPredicate(*c.block, ctx.blockId, ctx.blockStateProperties,
                               tags)) {
      return false;
    }
    return true;
  }

  case CriteriaTriggerId::ChangedDimension: {
    if (c.fromDimension &&
        normalizeId(ctx.fromDimension) != *c.fromDimension) {
      return false;
    }
    if (c.toDimension && normalizeId(ctx.toDimension) != *c.toDimension)
      return false;
    return true;
  }

  case CriteriaTriggerId::Location:
  case CriteriaTriggerId::Tick:
  case CriteriaTriggerId::HeroOfTheVillage: {
    if (c.location && !matchesLocationPredicate(*c.location, ctx, tags))
      return false;
    return true;
  }

  case CriteriaTriggerId::RecipeUnlocked: {
    if (c.recipeId && normalizeId(ctx.recipeId) != *c.recipeId)
      return false;
    return true;
  }

  case CriteriaTriggerId::BredAnimals: {
    if (c.parent &&
        !matchesEntityPredicate(*c.parent, ctx.parentEntityType, tags)) {
      return false;
    }
    if (c.partner &&
        !matchesEntityPredicate(*c.partner, ctx.partnerEntityType, tags)) {
      return false;
    }
    if (c.child &&
        !matchesEntityPredicate(*c.child, ctx.childEntityType, tags)) {
      return false;
    }
    return true;
  }

  case CriteriaTriggerId::TameAnimal:
  case CriteriaTriggerId::SummonedEntity: {
    if (c.entity && !matchesEntityPredicate(*c.entity, ctx.entityType, tags))
      return false;
    return true;
  }

  case CriteriaTriggerId::EffectsChanged: {
    for (const auto &reqEff : c.effectIds) {
      bool has = false;
      for (const auto &active : ctx.activeEffects) {
        if (normalizeId(active) == reqEff) {
          has = true;
          break;
        }
      }
      if (!has)
        return false;
    }
    return true;
  }

  case CriteriaTriggerId::NetherTravel: {
    if (c.startPosition) {
      TriggerContext startCtx = ctx;
      startCtx.x = ctx.startX;
      startCtx.y = ctx.startY;
      startCtx.z = ctx.startZ;
      if (!matchesLocationPredicate(*c.startPosition, startCtx, tags))
        return false;
    }
    if (c.distance && !matchesDistancePredicate(*c.distance, ctx))
      return false;
    return true;
  }

  case CriteriaTriggerId::BrewedPotion: {
    if (c.potionId && normalizeId(ctx.potionId) != *c.potionId)
      return false;
    return true;
  }

  case CriteriaTriggerId::CuredZombieVillager: {
    const std::string_view zType =
        ctx.zombieEntityType.empty()
            ? std::string_view("minecraft:zombie_villager")
            : std::string_view(ctx.zombieEntityType);
    const std::string_view vType =
        ctx.villagerEntityType.empty()
            ? std::string_view("minecraft:villager")
            : std::string_view(ctx.villagerEntityType);
    if (c.zombie && !matchesEntityPredicate(*c.zombie, zType, tags))
      return false;
    if (c.villager && !matchesEntityPredicate(*c.villager, vType, tags))
      return false;
    return true;
  }
  }
  return false;
}

std::size_t CriteriaTriggerEngine::dispatch(CriteriaTriggerId trigger,
                                            const AdvancementRegistry &registry,
                                            PlayerAdvancements &advancements,
                                            const TriggerContext &ctx,
                                            const WorldTagBundle *tags) {
  if (trigger == CriteriaTriggerId::Impossible ||
      trigger == CriteriaTriggerId::Unknown) {
    return 0;
  }
  std::size_t grantedCount = 0;
  for (const auto &[advId, def] : registry.all()) {
    if (advancements.isDone(advId))
      continue;
    const auto *existingProg = advancements.progressOf(advId);
    for (const auto &[cname, crit] : def.criteria) {
      if (crit.trigger != trigger)
        continue;
      if (existingProg) {
        if (auto it = existingProg->criteria.find(cname);
            it != existingProg->criteria.end() && it->second.granted) {
          continue;
        }
      }
      if (matchesCriterion(crit, ctx, tags)) {
        if (advancements.grantCriterion(registry, advId, cname,
                                        ctx.timestampEpochMillis)) {
          ++grantedCount;
          existingProg = advancements.progressOf(advId);
        }
      }
    }
  }
  return grantedCount;
}

} // namespace tuff::adv
