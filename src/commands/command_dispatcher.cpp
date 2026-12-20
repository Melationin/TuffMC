#include "tuff/commands/command.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tuff::command {

// ---------------------------------------------------------------------------
// Source
// ---------------------------------------------------------------------------

void Source::success(std::string key, std::vector<std::string> args,
                     bool broadcast) {
  if (silent)
    return;
  messages.push_back(
      Message{std::move(key), std::move(args), false, broadcast});
}

void Source::failure(std::string key, std::vector<std::string> args) {
  hadFailure = true;
  if (silent)
    return;
  messages.push_back(Message{std::move(key), std::move(args), true, false});
}

Vec3 Source::anchorPosition() const {
  if (anchorEyes && entity)
    return position + Vec3{0.0, entity->eyeHeight(), 0.0};
  return position;
}

Source Source::withWorld(World *w) const {
  if (w == world)
    return *this;
  Source copy = *this;
  if (world != nullptr && w != nullptr) {
    const double scale =
        teleportationScale(world->dimension(), w->dimension());
    copy.position.x *= scale;
    copy.position.z *= scale;
  }
  copy.world = w;
  return copy;
}

Source Source::withPosition(Vec3 pos) const {
  Source copy = *this;
  copy.position = pos;
  return copy;
}

Source Source::withRotation(float newYaw, float newPitch) const {
  Source copy = *this;
  copy.yaw = newYaw;
  copy.pitch = newPitch;
  return copy;
}

Source Source::withEntity(Entity *e) const {
  if (e == entity)
    return *this;
  Source copy = *this;
  copy.entity = e;
  copy.setGameMode = {};
  if (e != nullptr) {
    if (const auto *sp = dynamic_cast<const ServerPlayer *>(e)) {
      copy.name = sp->username;
    } else if (const auto &cn = e->customName(); cn.has_value()) {
      copy.name = *cn;
    } else {
      copy.name = std::string(e->typeName());
    }
  }
  return copy;
}

Source Source::withPermission(int level) const {
  Source copy = *this;
  copy.permissionLevel = level;
  return copy;
}

Source Source::withAnchor(bool eyes) const {
  Source copy = *this;
  copy.anchorEyes = eyes;
  return copy;
}

Source Source::withAnchor(EntityAnchor anchor) const {
  return withAnchor(anchor == EntityAnchor::Eyes);
}

Source Source::withSuppressedOutput(bool sup) const {
  Source copy = *this;
  copy.silent = sup;
  return copy;
}

Source Source::withResultCallback(std::function<void(bool, int)> cb) const {
  Source copy = *this;
  if (resultCallback && cb) {
    auto prev = resultCallback;
    copy.resultCallback = [prev = std::move(prev),
                           cb = std::move(cb)](bool ok, int val) {
      prev(ok, val);
      cb(ok, val);
    };
  } else if (cb) {
    copy.resultCallback = std::move(cb);
  }
  return copy;
}

// ---------------------------------------------------------------------------
// CommandContext
// ---------------------------------------------------------------------------

bool CommandContext::has(std::string_view name) const noexcept {
  return values_.contains(name);
}

bool CommandContext::getBool(std::string_view name) const {
  return get<bool>(name);
}

int CommandContext::getInt(std::string_view name) const {
  const auto it = values_.find(name);
  if (it == values_.end())
    throw std::out_of_range("missing command argument");
  if (const auto *i = std::get_if<int>(&it->second))
    return *i;
  if (const auto *l = std::get_if<std::int64_t>(&it->second))
    return static_cast<int>(*l);
  if (const auto *f = std::get_if<float>(&it->second))
    return static_cast<int>(*f);
  if (const auto *d = std::get_if<double>(&it->second))
    return static_cast<int>(*d);
  if (const auto *gm = std::get_if<GameMode>(&it->second))
    return static_cast<int>(*gm);
  throw std::bad_variant_access{};
}

std::int64_t CommandContext::getLong(std::string_view name) const {
  const auto it = values_.find(name);
  if (it == values_.end())
    throw std::out_of_range("missing command argument");
  if (const auto *l = std::get_if<std::int64_t>(&it->second))
    return *l;
  if (const auto *i = std::get_if<int>(&it->second))
    return static_cast<std::int64_t>(*i);
  throw std::bad_variant_access{};
}

float CommandContext::getFloat(std::string_view name) const {
  const auto it = values_.find(name);
  if (it == values_.end())
    throw std::out_of_range("missing command argument");
  if (const auto *f = std::get_if<float>(&it->second))
    return *f;
  if (const auto *d = std::get_if<double>(&it->second))
    return static_cast<float>(*d);
  if (const auto *i = std::get_if<int>(&it->second))
    return static_cast<float>(*i);
  throw std::bad_variant_access{};
}

double CommandContext::getDouble(std::string_view name) const {
  const auto it = values_.find(name);
  if (it == values_.end())
    throw std::out_of_range("missing command argument");
  if (const auto *d = std::get_if<double>(&it->second))
    return *d;
  if (const auto *f = std::get_if<float>(&it->second))
    return static_cast<double>(*f);
  if (const auto *i = std::get_if<int>(&it->second))
    return static_cast<double>(*i);
  if (const auto *l = std::get_if<std::int64_t>(&it->second))
    return static_cast<double>(*l);
  throw std::bad_variant_access{};
}

const std::string &CommandContext::getString(std::string_view name) const {
  if (const auto it = values_.find(name); it != values_.end()) {
    if (const auto *s = std::get_if<std::string>(&it->second))
      return *s;
  }
  if (const auto rit = raw_.find(name); rit != raw_.end())
    return rit->second;
  throw std::out_of_range("missing string command argument");
}

const Coordinates &CommandContext::getCoords(std::string_view name) const {
  return get<Coordinates>(name);
}

const RotationCoord &CommandContext::getRotation(std::string_view name) const {
  return get<RotationCoord>(name);
}

const RelativeCoord &CommandContext::getAngle(std::string_view name) const {
  return get<RelativeCoord>(name);
}

const EntitySelector &CommandContext::getSelector(std::string_view name) const {
  return get<EntitySelector>(name);
}

const BlockStateInput &
CommandContext::getBlockState(std::string_view name) const {
  return get<BlockStateInput>(name);
}

const BlockPredicateInput &
CommandContext::getBlockPredicate(std::string_view name) const {
  return get<BlockPredicateInput>(name);
}

const ItemInput &CommandContext::getItem(std::string_view name) const {
  return get<ItemInput>(name);
}

const ItemPredicateInput &
CommandContext::getItemPredicate(std::string_view name) const {
  return get<ItemPredicateInput>(name);
}

const ParticleInput &CommandContext::getParticle(std::string_view name) const {
  return get<ParticleInput>(name);
}

const nbt::Tag &CommandContext::getNbt(std::string_view name) const {
  return get<nbt::Tag>(name);
}

const NumberRange &CommandContext::getRange(std::string_view name) const {
  return get<NumberRange>(name);
}

SwizzleMask CommandContext::getSwizzle(std::string_view name) const {
  return get<SwizzleMask>(name);
}

EntityAnchor CommandContext::getAnchor(std::string_view name) const {
  return get<EntityAnchor>(name);
}

GameMode CommandContext::getGameMode(std::string_view name) const {
  return get<GameMode>(name);
}

TemplateRotation
CommandContext::getTemplateRotation(std::string_view name) const {
  return get<TemplateRotation>(name);
}

TemplateMirror CommandContext::getTemplateMirror(std::string_view name) const {
  return get<TemplateMirror>(name);
}

const UuidValue &CommandContext::getUuid(std::string_view name) const {
  return get<UuidValue>(name);
}

const NbtPath &CommandContext::getNbtPath(std::string_view name) const {
  return get<NbtPath>(name);
}

const ScoreHolderInput &
CommandContext::getScoreHolder(std::string_view name) const {
  return get<ScoreHolderInput>(name);
}

const ItemSlotInput &
CommandContext::getItemSlot(std::string_view name) const {
  return get<ItemSlotInput>(name);
}

ScoreOperation CommandContext::getOperation(std::string_view name) const {
  return get<ScoreOperation>(name);
}

std::string_view CommandContext::rawInput(std::string_view name) const noexcept {
  const auto it = raw_.find(name);
  return it == raw_.end() ? std::string_view{} : std::string_view(it->second);
}

void CommandContext::set(std::string name, ArgumentValue value,
                         std::string raw) {
  raw_[name] = std::move(raw);
  values_[std::move(name)] = std::move(value);
}

void CommandContext::setNumericCompat(std::string name, double value) {
  legacyValues_[std::move(name)] = value;
}

void CommandContext::setStringCompat(std::string name, std::string value) {
  legacyStrings_[std::move(name)] = std::move(value);
}

// ---------------------------------------------------------------------------
// Node & Dispatcher
// ---------------------------------------------------------------------------

Node &Node::addChild(std::unique_ptr<Node> child) {
  if (child->kind == Kind::Literal) {
    for (auto &existing : children) {
      if (existing->kind == Kind::Literal && existing->name == child->name) {
        if (!existing->requirement && child->requirement)
          existing->requirement = std::move(child->requirement);
        if (!existing->executesTyped && child->executesTyped)
          existing->executesTyped = std::move(child->executesTyped);
        if (!existing->executes && child->executes)
          existing->executes = std::move(child->executes);
        if (!existing->executesWithStrings && child->executesWithStrings)
          existing->executesWithStrings = std::move(child->executesWithStrings);
        if (!existing->redirectTarget && child->redirectTarget) {
          existing->redirectTarget = child->redirectTarget;
          existing->isFork = child->isFork;
          existing->redirectModifier = std::move(child->redirectModifier);
        }
        for (auto &grandchild : child->children)
          existing->addChild(std::move(grandchild));
        return *existing;
      }
    }
  }
  children.push_back(std::move(child));
  return *children.back();
}

Dispatcher::Dispatcher() : root_(std::make_unique<Node>()) {}
Node &Dispatcher::root() { return *root_; }
const Node &Dispatcher::root() const { return *root_; }

Node &Dispatcher::registerCommand(LiteralBuilder builder) {
  return root_->addChild(builder.build());
}

Node &Dispatcher::registerCommand(std::unique_ptr<Node> node) {
  return root_->addChild(std::move(node));
}

namespace {

bool checkMinBounds(const Node &node, double value) {
  if (node.hasMinimum)
    return value >= node.minimum;
  if (!node.hasMaximum && (node.minimum != 0.0 || node.maximum != 0.0))
    return value >= node.minimum;
  return true;
}

bool checkMaxBounds(const Node &node, double value) {
  if (node.hasMaximum)
    return value <= node.maximum;
  if (!node.hasMinimum && (node.minimum != 0.0 || node.maximum != 0.0))
    return value <= node.maximum;
  return true;
}

bool parseArgumentInto(const Node &node, StringReader &reader,
                       const Source &source, CommandContext &ctx,
                       CommandSyntaxError *outErr = nullptr) {
  const std::size_t start = reader.cursor();
  CommandSyntaxError err;
  bool isGreedy = false;
  auto setSelectorNotAllowed = [&]() {
    reader.setCursor(start);
    if (outErr) {
      outErr->key = "argument.entity.selector.not_allowed";
      outErr->args.clear();
      outErr->message = "Selector not allowed";
      outErr->cursor = start;
    }
  };

  switch (node.argumentKind) {
  case Node::ArgumentKind::Bool: {
    auto v = reader.readBoolean(&err);
    if (!v)
      return false;
    ctx.set(node.name, *v,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setNumericCompat(node.name, *v ? 1.0 : 0.0);
    break;
  }
  case Node::ArgumentKind::Float: {
    auto v = reader.readFloat(&err);
    if (!v)
      return false;
    const double d = static_cast<double>(*v);
    if (!checkMinBounds(node, static_cast<double>(*v)) ||
        !checkMaxBounds(node, static_cast<double>(*v))) {
      // Match legacy float comparison precision
      if (node.hasMinimum && *v < static_cast<float>(node.minimum)) {
        reader.setCursor(start);
        return false;
      }
      if (node.hasMaximum && *v > static_cast<float>(node.maximum)) {
        reader.setCursor(start);
        return false;
      }
      if (!node.hasMinimum && !node.hasMaximum &&
          (node.minimum != 0.0 || node.maximum != 0.0) &&
          (*v < static_cast<float>(node.minimum) ||
           *v > static_cast<float>(node.maximum))) {
        reader.setCursor(start);
        return false;
      }
    }
    ctx.set(node.name, *v,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setNumericCompat(node.name, d);
    break;
  }
  case Node::ArgumentKind::Double: {
    auto v = reader.readDouble(&err);
    if (!v || !checkMinBounds(node, *v) || !checkMaxBounds(node, *v)) {
      reader.setCursor(start);
      return false;
    }
    ctx.set(node.name, *v,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setNumericCompat(node.name, *v);
    break;
  }
  case Node::ArgumentKind::Integer: {
    auto v = reader.readInt(&err);
    if (!v || !checkMinBounds(node, static_cast<double>(*v)) ||
        !checkMaxBounds(node, static_cast<double>(*v))) {
      reader.setCursor(start);
      return false;
    }
    ctx.set(node.name, *v,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setNumericCompat(node.name, static_cast<double>(*v));
    break;
  }
  case Node::ArgumentKind::Long: {
    auto v = reader.readLong(&err);
    if (!v || !checkMinBounds(node, static_cast<double>(*v)) ||
        !checkMaxBounds(node, static_cast<double>(*v))) {
      reader.setCursor(start);
      return false;
    }
    ctx.set(node.name, *v,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setNumericCompat(node.name, static_cast<double>(*v));
    break;
  }
  case Node::ArgumentKind::StringWord: {
    std::string s = reader.readUnquotedString();
    if (s.empty()) {
      reader.setCursor(start);
      return false;
    }
    ctx.set(node.name, s, s);
    ctx.setStringCompat(node.name, s);
    break;
  }
  case Node::ArgumentKind::StringQuotable: {
    if (!reader.canRead())
      return false;
    const bool quoted = StringReader::isQuotedStringStart(reader.peek());
    auto s = reader.readString(&err);
    if (!s || (!quoted && s->empty())) {
      reader.setCursor(start);
      return false;
    }
    ctx.set(node.name, *s,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setStringCompat(node.name, *s);
    break;
  }
  case Node::ArgumentKind::StringGreedy:
  case Node::ArgumentKind::Message: {
    const std::string_view rem = reader.getRemaining();
    if (rem.empty())
      return false;
    std::string s(rem);
    reader.setCursor(reader.totalLength());
    ctx.set(node.name, s, s);
    ctx.setStringCompat(node.name, s);
    isGreedy = true;
    break;
  }
  case Node::ArgumentKind::EntitySingle: {
    if (reader.canRead() && reader.peek() == '@' &&
        source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    auto sel = parseEntitySelector(reader, true, false, &err);
    if (!sel)
      return false;
    if (sel->usesSelector && source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    const std::string raw =
        reader.string().substr(start, reader.cursor() - start);
    ctx.set(node.name, std::move(*sel), raw);
    ctx.setStringCompat(node.name, raw);
    break;
  }
  case Node::ArgumentKind::Entities: {
    if (reader.canRead() && reader.peek() == '@' &&
        source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    auto sel = parseEntitySelector(reader, false, false, &err);
    if (!sel)
      return false;
    if (sel->usesSelector && source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    const std::string raw =
        reader.string().substr(start, reader.cursor() - start);
    ctx.set(node.name, std::move(*sel), raw);
    ctx.setStringCompat(node.name, raw);
    break;
  }
  case Node::ArgumentKind::PlayerSingle: {
    if (reader.canRead() && reader.peek() == '@' &&
        source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    auto sel = parseEntitySelector(reader, true, true, &err);
    if (!sel)
      return false;
    if (sel->usesSelector && source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    const std::string raw =
        reader.string().substr(start, reader.cursor() - start);
    ctx.set(node.name, std::move(*sel), raw);
    ctx.setStringCompat(node.name, raw);
    break;
  }
  case Node::ArgumentKind::Players: {
    if (reader.canRead() && reader.peek() == '@' &&
        source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    auto sel = parseEntitySelector(reader, false, true, &err);
    if (!sel)
      return false;
    if (sel->usesSelector && source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    const std::string raw =
        reader.string().substr(start, reader.cursor() - start);
    ctx.set(node.name, std::move(*sel), raw);
    ctx.setStringCompat(node.name, raw);
    break;
  }
  case Node::ArgumentKind::BlockPos: {
    auto pos = parseBlockPos(reader, &err);
    if (!pos)
      return false;
    ctx.set(node.name, *pos,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::ColumnPos: {
    auto pos = parseColumnPos(reader, &err);
    if (!pos)
      return false;
    ctx.set(node.name, *pos,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Vec3: {
    auto pos = parseVec3(reader, true, &err);
    if (!pos)
      return false;
    ctx.set(node.name, *pos,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Vec2: {
    auto pos = parseVec2(reader, true, &err);
    if (!pos)
      return false;
    ctx.set(node.name, *pos,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::BlockState: {
    auto bs = parseBlockStateInput(reader, true, &err);
    if (!bs)
      return false;
    ctx.set(node.name, std::move(*bs),
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::BlockPredicate: {
    auto bp = parseBlockPredicateInput(reader, &err);
    if (!bp)
      return false;
    ctx.set(node.name, std::move(*bp),
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::ItemStack: {
    auto item = parseItemInput(reader, &err);
    if (!item)
      return false;
    ctx.set(node.name, std::move(*item),
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::ItemPredicate: {
    auto pred = parseItemPredicateInput(reader, &err);
    if (!pred)
      return false;
    ctx.set(node.name, std::move(*pred),
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Color: {
    auto c = parseColor(reader, &err);
    if (!c)
      return false;
    ctx.set(node.name, *c, *c);
    ctx.setStringCompat(node.name, *c);
    break;
  }
  case Node::ArgumentKind::NbtCompoundTag: {
    auto tag = parseSnbtCompound(reader, &err);
    if (!tag)
      return false;
    ctx.set(node.name, std::move(*tag),
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::NbtTag: {
    auto tag = parseSnbtTag(reader, &err);
    if (!tag)
      return false;
    ctx.set(node.name, std::move(*tag),
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Swizzle: {
    auto sw = parseSwizzle(reader, &err);
    if (!sw)
      return false;
    ctx.set(node.name, *sw,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Rotation: {
    auto rot = parseRotation(reader, &err);
    if (!rot)
      return false;
    ctx.set(node.name, *rot,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::EntityAnchor: {
    auto anc = parseEntityAnchor(reader, &err);
    if (!anc)
      return false;
    ctx.set(node.name, *anc,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::IntRange: {
    auto r = parseIntRange(reader, &err);
    if (!r)
      return false;
    ctx.set(node.name, *r,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::FloatRange: {
    auto r = parseFloatRange(reader, &err);
    if (!r)
      return false;
    ctx.set(node.name, *r,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Dimension: {
    auto id = reader.readIdentifier(&err);
    if (!id)
      return false;
    ctx.set(node.name, *id, *id);
    ctx.setStringCompat(node.name, *id);
    break;
  }
  case Node::ArgumentKind::GameMode: {
    auto gm = parseGameMode(reader, &err);
    if (!gm)
      return false;
    ctx.set(node.name, *gm,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setNumericCompat(node.name, static_cast<double>(static_cast<int>(*gm)));
    break;
  }
  case Node::ArgumentKind::Time: {
    auto ticks = parseTimeDuration(reader, static_cast<int>(node.minimum), &err);
    if (!ticks)
      return false;
    ctx.set(node.name, *ticks,
            reader.string().substr(start, reader.cursor() - start));
    ctx.setNumericCompat(node.name, static_cast<double>(*ticks));
    break;
  }
  case Node::ArgumentKind::Identifier: {
    auto id = reader.readIdentifier(&err);
    if (!id)
      return false;
    ctx.set(node.name, *id, *id);
    ctx.setStringCompat(node.name, *id);
    break;
  }
  case Node::ArgumentKind::Particle: {
    auto p = parseParticleInput(reader, &err);
    if (!p)
      return false;
    ctx.set(node.name, std::move(*p),
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Resource:
  case Node::ArgumentKind::LootTable: {
    auto id = reader.readIdentifier(&err);
    if (!id)
      return false;
    if (!node.resourceValues.empty()) {
      const auto found = node.resourceValues.find(*id);
      if (found == node.resourceValues.end()) {
        reader.setCursor(start);
        return false;
      }
      ctx.setNumericCompat(node.name, static_cast<double>(found->second));
    }
    ctx.set(node.name, *id, *id);
    ctx.setStringCompat(node.name, *id);
    break;
  }
  case Node::ArgumentKind::ResourceOrTag:
  case Node::ArgumentKind::ResourceOrTagKey: {
    bool isTag = false;
    if (reader.canRead() && reader.peek() == '#') {
      isTag = true;
      reader.skip();
    }
    auto id = reader.readIdentifier(&err);
    if (!id) {
      reader.setCursor(start);
      return false;
    }
    const std::string val = isTag ? ("#" + *id) : *id;
    if (!isTag && !node.resourceValues.empty()) {
      const auto found = node.resourceValues.find(*id);
      if (found == node.resourceValues.end()) {
        reader.setCursor(start);
        return false;
      }
      ctx.setNumericCompat(node.name, static_cast<double>(found->second));
    }
    ctx.set(node.name, val, val);
    ctx.setStringCompat(node.name, val);
    break;
  }
  case Node::ArgumentKind::ResourceKey: {
    auto id = reader.readIdentifier(&err);
    if (!id)
      return false;
    if (!node.resourceValues.empty()) {
      const auto found = node.resourceValues.find(*id);
      if (found == node.resourceValues.end()) {
        reader.setCursor(start);
        return false;
      }
      ctx.setNumericCompat(node.name, static_cast<double>(found->second));
    }
    ctx.set(node.name, *id, *id);
    ctx.setStringCompat(node.name, *id);
    break;
  }
  case Node::ArgumentKind::Uuid: {
    auto u = parseUuid(reader, &err);
    if (!u)
      return false;
    ctx.set(node.name, *u, u->canonical);
    break;
  }
  case Node::ArgumentKind::Angle: {
    auto a = parseAngle(reader, &err);
    if (!a)
      return false;
    ctx.set(node.name, *a,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::TemplateRotation: {
    auto r = parseTemplateRotation(reader, &err);
    if (!r)
      return false;
    ctx.set(node.name, *r,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::TemplateMirror: {
    auto m = parseTemplateMirror(reader, &err);
    if (!m)
      return false;
    ctx.set(node.name, *m,
            reader.string().substr(start, reader.cursor() - start));
    break;
  }
  case Node::ArgumentKind::Component:
  case Node::ArgumentKind::Style: {
    auto tag = parseSnbtTag(reader, &err);
    if (!tag)
      return false;
    if (node.argumentKind == Node::ArgumentKind::Style && !tag->isCompound()) {
      reader.setCursor(start);
      return false;
    }
    std::string raw =
        std::string(reader.string().substr(start, reader.cursor() - start));
    ctx.set(node.name, std::move(*tag), std::move(raw));
    break;
  }
  case Node::ArgumentKind::NbtPath: {
    auto path = parseNbtPath(reader, &err);
    if (!path)
      return false;
    std::string raw = path->raw;
    ctx.set(node.name, std::move(*path), std::move(raw));
    break;
  }
  case Node::ArgumentKind::Objective:
  case Node::ArgumentKind::Team: {
    const std::string val = reader.readUnquotedString();
    if (val.empty())
      return false;
    ctx.set(node.name, val, val);
    ctx.setStringCompat(node.name, val);
    break;
  }
  case Node::ArgumentKind::ObjectiveCriteria: {
    const std::size_t s = reader.cursor();
    while (reader.canRead() && reader.peek() != ' ')
      reader.skip();
    const std::string crit(reader.string().substr(s, reader.cursor() - s));
    if (!isValidObjectiveCriteria(crit)) {
      reader.setCursor(start);
      return false;
    }
    ctx.set(node.name, crit, crit);
    ctx.setStringCompat(node.name, crit);
    break;
  }
  case Node::ArgumentKind::Operation: {
    auto op = parseScoreOperation(reader, &err);
    if (!op)
      return false;
    ctx.set(node.name, *op,
            std::string(reader.string().substr(start, reader.cursor() - start)));
    break;
  }
  case Node::ArgumentKind::ScoreboardSlot: {
    const std::string slotName = reader.readUnquotedString();
    if (!parseDisplaySlot(slotName)) {
      reader.setCursor(start);
      return false;
    }
    ctx.set(node.name, slotName, slotName);
    ctx.setStringCompat(node.name, slotName);
    break;
  }
  case Node::ArgumentKind::ScoreHolderSingle:
  case Node::ArgumentKind::ScoreHolderMultiple: {
    if (reader.canRead() && reader.peek() == '@' &&
        source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    auto sh = parseScoreHolder(
        reader, node.argumentKind == Node::ArgumentKind::ScoreHolderMultiple,
        &err);
    if (!sh)
      return false;
    if (sh->selector && sh->selector->usesSelector &&
        source.permissionLevel < 2) {
      setSelectorNotAllowed();
      return false;
    }
    ctx.set(node.name, std::move(*sh),
            std::string(reader.string().substr(start, reader.cursor() - start)));
    break;
  }
  case Node::ArgumentKind::ItemSlot: {
    auto slot = parseItemSlot(reader, &err);
    if (!slot)
      return false;
    std::string raw = slot->canonical;
    ctx.set(node.name, std::move(*slot), std::move(raw));
    break;
  }
  case Node::ArgumentKind::Function: {
    bool isTag = false;
    if (reader.canRead() && reader.peek() == '#') {
      isTag = true;
      reader.skip();
    }
    auto id = reader.readIdentifier(&err);
    if (!id) {
      reader.setCursor(start);
      return false;
    }
    std::string val = isTag ? ("#" + *id) : std::move(*id);
    ctx.set(node.name, val, val);
    ctx.setStringCompat(node.name, val);
    break;
  }
  }

  if (!isGreedy && reader.canRead() && reader.peek() != ' ') {
    reader.setCursor(start);
    return false;
  }
  return true;
}

struct ParsedStage {
  const Node *node = nullptr;
  CommandContext cmdCtx;
};

struct ParseResult {
  std::vector<ParsedStage> stages;
  CommandSyntaxError error;
};

bool parseRecursive(const Node *node, StringReader &reader,
                    const Source &source, CommandContext currentCtx,
                    std::vector<ParsedStage> &stages, ParseResult &out,
                    int redirectDepth) {
  if (redirectDepth > 64)
    return false;

  // Skip spaces between tokens.
  while (reader.canRead() && reader.peek() == ' ')
    reader.skip();

  if (!reader.canRead()) {
    if (!node->executable())
      return false;
    stages.push_back({node, std::move(currentCtx)});
    out.stages = stages;
    stages.pop_back();
    return true;
  }

  // If this node redirects and we have more input (and no matching child, or
  // Brigadier follows redirect before/without local children): in Brigadier,
  // redirect nodes have no children of their own, or redirectTarget handles
  // subsequent tokens. Check children first if any, then redirectTarget.
  const std::size_t tokenPos = reader.cursor();

  // 1. Try literal children first (exact word match delimited by space or EOF).
  std::size_t wordEnd = tokenPos;
  while (wordEnd < reader.totalLength() && reader.string()[wordEnd] != ' ')
    ++wordEnd;
  const std::string_view literalWord =
      std::string_view(reader.string()).substr(tokenPos, wordEnd - tokenPos);

  for (const auto &child : node->children) {
    if (child->kind != Node::Kind::Literal || child->name != literalWord)
      continue;
    if (child->requirement && !child->requirement(source))
      continue;
    reader.setCursor(wordEnd);
    CommandContext nextCtx = currentCtx;
    if (parseRecursive(child.get(), reader, source, std::move(nextCtx), stages,
                       out, redirectDepth)) {
      return true;
    }
    reader.setCursor(tokenPos);
  }

  // 2. Try argument children in registration order.
  for (const auto &child : node->children) {
    if (child->kind != Node::Kind::Argument)
      continue;
    if (child->requirement && !child->requirement(source))
      continue;
    CommandContext nextCtx = currentCtx;
    CommandSyntaxError argErr;
    if (!parseArgumentInto(*child, reader, source, nextCtx, &argErr)) {
      if (!argErr.key.empty() &&
          (out.error.key.empty() || argErr.cursor >= out.error.cursor)) {
        out.error = std::move(argErr);
      }
      reader.setCursor(tokenPos);
      continue;
    }
    if (parseRecursive(child.get(), reader, source, std::move(nextCtx), stages,
                       out, redirectDepth)) {
      return true;
    }
    reader.setCursor(tokenPos);
  }

  // 3. Follow redirect/fork if present and node has no matching child.
  if (node->redirectTarget != nullptr) {
    const Node *target = node->redirectTarget;
    if (target->requirement && !target->requirement(source))
      return false;
    stages.push_back({node, std::move(currentCtx)});
    CommandContext freshCtx;
    const bool ok = parseRecursive(target, reader, source, std::move(freshCtx),
                                   stages, out, redirectDepth + 1);
    stages.pop_back();
    if (ok)
      return true;
    reader.setCursor(tokenPos);
  }

  return false;
}

int invokeExecutable(const Node &node, const Context &context, Source &source,
                     const CommandContext &cmdCtx) {
  if (node.executesTyped)
    return node.executesTyped(context, source, cmdCtx);
  if (node.executesWithStrings) {
    return node.executesWithStrings(context, source, cmdCtx.legacyValues(),
                                    cmdCtx.legacyStrings());
  }
  if (node.executes)
    return node.executes(context, source, cmdCtx.legacyValues());
  return -1;
}

std::vector<std::string> defaultSuggestionsForArgument(const Node &node,
                                                       const Source &source) {
  switch (node.argumentKind) {
  case Node::ArgumentKind::Bool:
    return {"true", "false"};
  case Node::ArgumentKind::GameMode:
    return {"survival", "creative", "adventure", "spectator"};
  case Node::ArgumentKind::EntityAnchor:
    return {"feet", "eyes"};
  case Node::ArgumentKind::TemplateRotation:
    return {"none", "clockwise_90", "180", "counterclockwise_90"};
  case Node::ArgumentKind::TemplateMirror:
    return {"none", "left_right", "front_back"};
  case Node::ArgumentKind::Color:
    return vanillaColorNames();
  case Node::ArgumentKind::Dimension:
    return {"minecraft:overworld", "minecraft:the_nether",
            "minecraft:the_end"};
  case Node::ArgumentKind::EntitySingle:
  case Node::ArgumentKind::Entities:
  case Node::ArgumentKind::PlayerSingle:
  case Node::ArgumentKind::Players:
    if (source.permissionLevel < 2)
      return {};
    return {"@p", "@a", "@r", "@e", "@s", "@n"};
  case Node::ArgumentKind::Swizzle:
    return {"x", "y", "z", "xy", "xz", "yz", "xyz"};
  case Node::ArgumentKind::ObjectiveCriteria: {
    std::vector<std::string> out;
    for (std::string_view c : builtinObjectiveCriteriaNames())
      out.emplace_back(c);
    return out;
  }
  case Node::ArgumentKind::Operation:
    return {"=", "+=", "-=", "*=", "/=", "%=", "<", ">", "><"};
  case Node::ArgumentKind::ScoreboardSlot: {
    std::vector<std::string> out;
    for (std::string_view s : allDisplaySlotNames())
      out.emplace_back(s);
    return out;
  }
  case Node::ArgumentKind::ScoreHolderSingle:
    if (source.permissionLevel < 2)
      return {};
    return {"@p", "@s", "@r", "@n"};
  case Node::ArgumentKind::ScoreHolderMultiple:
    if (source.permissionLevel < 2)
      return {"*"};
    return {"*", "@a", "@e", "@p", "@s"};
  case Node::ArgumentKind::Resource:
  case Node::ArgumentKind::ResourceOrTag:
  case Node::ArgumentKind::ResourceOrTagKey:
  case Node::ArgumentKind::ResourceKey:
  case Node::ArgumentKind::LootTable: {
    std::vector<std::string> out;
    out.reserve(node.resourceValues.size());
    for (const auto &[k, _] : node.resourceValues)
      out.push_back(k);
    return out;
  }
  default:
    return {};
  }
}

bool matchSuggestionPrefix(std::string_view candidate,
                           std::string_view prefix) {
  if (candidate.starts_with(prefix))
    return true;
  if (prefix.find(':') == std::string_view::npos &&
      candidate.starts_with("minecraft:")) {
    return candidate.substr(10).starts_with(prefix);
  }
  return false;
}

const WorldGameRules *resolveGameRules(const Context &ctx,
                                       const Source &src) noexcept {
  if (ctx.gameRules)
    return ctx.gameRules;
  if (src.world)
    return &src.world->rules;
  if (ctx.world)
    return &ctx.world->rules;
  return nullptr;
}

int resolveMaxCommandSequenceLength(const Context &ctx,
                                    const Source &src) noexcept {
  const WorldGameRules *rules = resolveGameRules(ctx, src);
  const int raw = rules ? rules->maxCommandChainLength : 65536;
  return std::max(1, raw);
}

int resolveMaxCommandForks(const Context &ctx, const Source &src) noexcept {
  const WorldGameRules *rules = resolveGameRules(ctx, src);
  const int raw = rules ? rules->maxCommandForks : 65536;
  return std::max(0, raw);
}

} // namespace

int Dispatcher::run(std::string_view line, Source &source,
                    const Context &context) const {
  source.hadFailure = false;
  if (root_->requirement && !root_->requirement(source))
    return -1;

  Context runCtx = context;
  runCtx.dispatcher = this;

  StringReader reader(line);
  while (reader.canRead() && reader.peek() == ' ')
    reader.skip();
  if (!reader.canRead())
    return -1;

  std::vector<ParsedStage> scratch;
  ParseResult parsed;
  if (!parseRecursive(root_.get(), reader, source, CommandContext{}, scratch,
                      parsed, 0)) {
    if (parsed.error.key == "argument.entity.selector.not_allowed") {
      source.failure(parsed.error.key, parsed.error.args);
    }
    return -1;
  }
  if (parsed.stages.empty())
    return -1;

  // Match Vanilla Commands.executeCommandInContext (Commands.java:394-410):
  // top-level invocation captures both max_command_sequence_length and
  // max_command_forks once into a shared ExecutionBudget and releases it on
  // exit so mid-function gamerule edits do not take effect until the next
  // top-level command execution.
  const bool ownBudget = (source.executionBudget == nullptr);
  if (ownBudget) {
    source.executionBudget = std::make_shared<Source::ExecutionBudget>();
    source.executionBudget->remainingCommands =
        resolveMaxCommandSequenceLength(runCtx, source);
    source.executionBudget->forkLimit = resolveMaxCommandForks(runCtx, source);
    source.executionBudget->exhausted = false;
  }
  struct BudgetResetGuard {
    Source &src;
    bool active = false;
    ~BudgetResetGuard() {
      if (active)
        src.executionBudget.reset();
    }
  } budgetGuard{source, ownBudget};

  if (source.executionBudget->exhausted ||
      source.executionBudget->remainingCommands <= 0) {
    source.executionBudget->exhausted = true;
    return 0;
  }

  // Single-stage direct execution without redirect/fork avoids copying Source.
  if (parsed.stages.size() == 1) {
    --source.executionBudget->remainingCommands;
    const ParsedStage &finalStage = parsed.stages.front();
    const int res =
        invokeExecutable(*finalStage.node, runCtx, source, finalStage.cmdCtx);
    if (source.resultCallback)
      source.resultCallback(!source.hadFailure, res);
    return res;
  }

  // Execute redirect/fork chain across stages (matching BuildContexts.java).
  const int maxForks = source.executionBudget->forkLimit;
  bool forked = false;
  std::vector<Source> activeSources;
  Source seed = source;
  seed.messages.clear();
  seed.hadFailure = false;
  bool inReturnChain = seed.isReturnChain;
  std::shared_ptr<Source::ReturnFrame> activeReturnFrame = seed.returnFrame;
  activeSources.push_back(std::move(seed));

  for (std::size_t i = 0; i + 1 < parsed.stages.size(); ++i) {
    const ParsedStage &stage = parsed.stages[i];
    if (stage.node->isFork)
      forked = true;
    if (!stage.node->redirectModifier)
      continue;
    // Match BuildContexts.java:58-61 + ReturnCommand.java:25,38-53:
    // `/return run` is a CustomModifierExecutor, so it runs before and bypasses
    // the regular RedirectModifier forkLimit check.
    const bool isReturnRunStage =
        (stage.node->name == "run" && stage.node->redirectTarget == root_.get() &&
         !stage.node->isFork);
    std::vector<Source> nextSources;
    for (const Source &src : activeSources) {
      auto produced = stage.node->redirectModifier(runCtx, src, stage.cmdCtx);
      // Match BuildContexts.java:71-74: abort entire chain when combined forks
      // reach max_command_forks without running past the limit.
      if (!isReturnRunStage &&
          nextSources.size() + produced.size() >=
              static_cast<std::size_t>(maxForks)) {
        source.failure("command.forkLimit", {std::to_string(maxForks)});
        return 0;
      }
      for (auto &ps : produced) {
        if (!inReturnChain && ps.isReturnChain) {
          inReturnChain = true;
          activeReturnFrame = ps.returnFrame;
        }
        nextSources.push_back(std::move(ps));
      }
    }
    activeSources = std::move(nextSources);
    if (activeSources.empty()) {
      // Match BuildContexts.java:93-96 + FallthroughTask.java:16-19 +
      // Commands.java:325-335: dropped non-return conditional/fork branches do
      // NOT invoke resultCallback. Under `/return run`, FallthroughTask calls
      // `frame.returnFailure()` (which terminates an enclosing function frame
      // with failure, or is CommandResultCallback.EMPTY at top level) and NEVER
      // invokes a dropped source's pre-`return run` `/execute store` callback.
      if (inReturnChain) {
        source.hadFailure = true;
        if (activeReturnFrame) {
          activeReturnFrame->returned = true;
          activeReturnFrame->success = false;
          activeReturnFrame->value = 0;
        }
      }
      return 0;
    }
  }

  // Match BuildContexts.java:106-110 + ReturnFromCommandCustomModifier:
  // Inside `/return run`, execute the leaf command ONLY for the first surviving
  // source and propagate its result to the return frame / callback.
  if (inReturnChain && activeSources.size() > 1) {
    activeSources.resize(1);
  }

  const ParsedStage &finalStage = parsed.stages.back();
  int totalResult = 0;
  for (Source &branchSrc : activeSources) {
    if (source.executionBudget->exhausted ||
        source.executionBudget->remainingCommands <= 0) {
      source.executionBudget->exhausted = true;
      break;
    }
    --source.executionBudget->remainingCommands;

    branchSrc.messages.clear();
    branchSrc.hadFailure = false;
    // Preserve ChainModifiers.isReturn on the leaf command invocation so
    // `/return run function ...` sees `src.isReturnChain == true` (enabling
    // `returnParentFrame` short-circuiting on function tags and FallthroughTask
    // on void functions). `executePreparedFunctionLines` clears `isReturnChain`
    // for inner lines executed inside the function body.
    branchSrc.isReturnChain = inReturnChain;

    const int res = invokeExecutable(*finalStage.node, runCtx, branchSrc,
                                     finalStage.cmdCtx);
    const bool ok = !branchSrc.hadFailure;
    if (branchSrc.resultCallback)
      branchSrc.resultCallback(ok, res);
    if (inReturnChain) {
      if (branchSrc.hadFailure)
        source.hadFailure = true;
      if (activeReturnFrame) {
        activeReturnFrame->returned = true;
        activeReturnFrame->success = ok;
        activeReturnFrame->value = res;
      }
    }
    if (inReturnChain || res > 0 || !forked)
      totalResult += res;
    if (!branchSrc.silent) {
      for (auto &msg : branchSrc.messages) {
        if (forked && msg.failure)
          continue;
        source.messages.push_back(std::move(msg));
      }
    }
    // Match BuildContexts.java:98-104 + ReturnCommand.java:55-61:
    // Only `/return run` (`inReturnChain`) stops after the first source.
    // Forked leaf `/return <val>` or `/return fail` runs for EVERY surviving
    // source so each branch's `resultCallback` / `/execute store` executes
    // before the enclosing function frame stops after this command line.
    if (inReturnChain)
      break;
  }
  return totalResult;
}

Completion Dispatcher::suggestions(std::string_view line,
                                   const Source &source) const {
  Completion completion;
  if (root_->requirement && !root_->requirement(source))
    return completion;

  StringReader reader(line);
  const Node *node = root_.get();
  CommandContext cmdCtx;
  int redirectDepth = 0;

  // Walk as many complete space-terminated tokens/arguments as possible.
  while (reader.canRead() && redirectDepth <= 64) {
    while (reader.canRead() && reader.peek() == ' ')
      reader.skip();
    if (!reader.canRead())
      break;

    const std::size_t tokenPos = reader.cursor();
    const Node *next = nullptr;
    CommandContext nextCtx = cmdCtx;

    // Complete literal only if followed by at least one space (otherwise we
    // are still typing/completing this token at parent `node`).
    std::size_t wordEnd = tokenPos;
    while (wordEnd < line.size() && line[wordEnd] != ' ')
      ++wordEnd;
    if (wordEnd < line.size() && line[wordEnd] == ' ') {
      const std::string_view literalWord =
          line.substr(tokenPos, wordEnd - tokenPos);
      for (const auto &child : node->children) {
        if (child->kind != Node::Kind::Literal || child->name != literalWord)
          continue;
        if (child->requirement && !child->requirement(source))
          continue;
        next = child.get();
        reader.setCursor(wordEnd);
        break;
      }
      if (!next) {
        for (const auto &child : node->children) {
          if (child->kind != Node::Kind::Argument)
            continue;
          if (child->requirement && !child->requirement(source))
            continue;
          CommandContext probeCtx = cmdCtx;
          reader.setCursor(tokenPos);
          if (!parseArgumentInto(*child, reader, source, probeCtx))
            continue;
          if (reader.canRead() && reader.peek() == ' ') {
            next = child.get();
            nextCtx = std::move(probeCtx);
            break;
          }
        }
      }
    }

    if (!next) {
      // Check if we can redirect from `node` before stopping!
      if (node->redirectTarget != nullptr) {
        const Node *target = node->redirectTarget;
        if (!target->requirement || target->requirement(source)) {
          node = target;
          cmdCtx = CommandContext{};
          reader.setCursor(tokenPos);
          ++redirectDepth;
          continue;
        }
      }
      reader.setCursor(tokenPos);
      break;
    }

    node = next;
    cmdCtx = std::move(nextCtx);

    // If `node` redirects and there is text (even just a trailing space) after
    // it, advance into `redirectTarget` when there's a trailing space.
    if (node->redirectTarget != nullptr && reader.canRead() &&
        reader.peek() == ' ') {
      const std::size_t afterToken = reader.cursor();
      reader.skipWhitespace();
      // Always move to redirectTarget so suggestions after `/execute ... `
      // or `/tp ` come from the target node!
      const Node *target = node->redirectTarget;
      if (!target->requirement || target->requirement(source)) {
        node = target;
        cmdCtx = CommandContext{};
        ++redirectDepth;
        (void)afterToken;
      }
    }
  }

  // Determine the partial word being completed from `reader.cursor()`.
  const std::size_t wordStart = reader.cursor();
  const std::string_view word = line.substr(wordStart);
  completion.start = static_cast<int>(wordStart);
  completion.length = static_cast<int>(word.size());

  // If `word` contains spaces (unfinished multi-word argument like `~ ~1`),
  // move completion range to the last space-delimited subword for cleaner UX,
  // unless node has custom suggestions matching full `word`.
  const std::size_t innerSpace = word.find_last_of(' ');
  const bool hasInnerSpace = (innerSpace != std::string_view::npos);
  const std::string_view subWord =
      hasInnerSpace ? word.substr(innerSpace + 1) : word;
  if (hasInnerSpace) {
    completion.start = static_cast<int>(wordStart + innerSpace + 1);
    completion.length = static_cast<int>(subWord.size());
  }

  for (const auto &child : node->children) {
    if (child->requirement && !child->requirement(source))
      continue;
    if (child->kind == Node::Kind::Literal) {
      if (!hasInnerSpace && child->name.starts_with(word))
        completion.texts.push_back(child->name);
      continue;
    }
    std::vector<std::string> candidates;
    if (child->suggestsCallback) {
      candidates = child->suggestsCallback(nullptr, source, cmdCtx);
    } else if (child->dynamicSuggestions) {
      candidates = child->dynamicSuggestions(cmdCtx.legacyValues());
    } else if (!child->suggestions.empty()) {
      candidates = child->suggestions;
    } else {
      candidates = defaultSuggestionsForArgument(*child, source);
    }

    const std::string_view prefix = hasInnerSpace ? subWord : word;
    for (const auto &candidate : candidates) {
      if (matchSuggestionPrefix(candidate, prefix))
        completion.texts.push_back(candidate);
    }
  }
  return completion;
}

} // namespace tuff::command
