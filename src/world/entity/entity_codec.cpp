#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include <algorithm>

#include <cmath>
#include <type_traits>
#include <limits>
#include <optional>
#include <set>

namespace tuff::entity_codec {
namespace {

constexpr std::int32_t kDataVersion = 4786;
constexpr std::int32_t kMinChunkCoordinate = -1875000;
constexpr std::int32_t kMaxChunkCoordinate = 1874999;

const nbt::Tag *field(const nbt::Tag &tag, std::string_view name) {
  return tag.get(name);
}

std::optional<std::int64_t> integer(const nbt::Tag &tag,
                                    std::string_view name,
                                    std::uint8_t type = 3) {
  const nbt::Tag *value = field(tag, name);
  if (!value || value->type() != type)
    return std::nullopt;
  return value->asNumber();
}

const nbt::Tag *required(const nbt::Tag &tag, std::string_view name,
                         std::uint8_t type) {
  const nbt::Tag *value = field(tag, name);
  return value && value->type() == type ? value : nullptr;
}

bool finiteDoubleList(const nbt::Tag *tag, std::size_t size) {
  if (!tag || !tag->isList() || tag->listElementType() != 6 ||
      tag->asList().size() != size)
    return false;
  for (const nbt::Tag &value : tag->asList())
    if (!std::isfinite(value.asReal()))
      return false;
  return true;
}

} // namespace

bool isGeneralRoot(std::string_view id) {
  // These four IDs have compact, independently validated disk formats.
  // The remaining roots use the same registry and factory as restoration.
  return id != "minecraft:item" && id != "minecraft:minecart" &&
         id != "minecraft:tnt" && id != "minecraft:falling_block" &&
         id.starts_with("minecraft:") && canSerializeEntityById(id);
}

namespace {
bool hasExtendedGeneralBaseFields(const nbt::Tag &entry) {
  if (const auto *air = required(entry, "Air", 2);
      air && air->asNumber() != 300)
    return true;
  if (entry.contains("CustomName") || entry.contains("CustomNameVisible") ||
      entry.contains("NoGravity") || entry.contains("Silent") ||
      entry.contains("Glowing") || entry.contains("Invisible") ||
      entry.contains("HasVisualFire") || entry.contains("TicksFrozen") ||
      entry.contains("Tags") || entry.contains("data")) {
    return true;
  }
  if (const nbt::Tag *passengers = field(entry, "Passengers");
      passengers && passengers->isList() && !passengers->asList().empty() &&
      passengers->listElementType() == 10) {
    return true;
  }
  if (const nbt::Tag *invulnerable = field(entry, "Invulnerable");
      invulnerable && invulnerable->isByte() && invulnerable->asNumber() != 0) {
    return true;
  }
  if (const nbt::Tag *portalCooldown = field(entry, "PortalCooldown");
      portalCooldown && portalCooldown->isInt() &&
      portalCooldown->asNumber() != 0) {
    return true;
  }
  return false;
}

bool isItemGeneralRecord(const nbt::Tag &entry) {
  const nbt::Tag *id = required(entry, "id", 8);
  if (!id || id->asStringView() != "minecraft:item")
    return false;
  if (const nbt::Tag *stack = field(entry, "Item");
      stack && stack->isCompound()) {
    if (const nbt::Tag *components = field(*stack, "components");
        components && components->isCompound() &&
        !components->asCompound().empty()) {
      return true;
    }
  }
  return hasExtendedGeneralBaseFields(entry);
}

bool isMinecartGeneralRecord(const nbt::Tag &entry) {
  const nbt::Tag *id = required(entry, "id", 8);
  if (!id || id->asStringView() != "minecraft:minecart")
    return false;
  // Custom displays use the validated Minecart NBT path even without riders.
  // Reject malformed custom tags rather than silently resetting them.
  if (const auto *display = field(entry, "DisplayState"))
    return display->isCompound() && required(*display, "Name", 8);
  if (const auto *offset = required(entry, "DisplayOffset", 3);
      offset && offset->asNumber() != 6)
    return true;
  return hasExtendedGeneralBaseFields(entry);
}

bool isSpecializedTntField(std::string_view name) {
  static constexpr auto fields = std::to_array<std::string_view>({
      "id", "UUID", "Pos", "Motion", "Rotation", "OnGround", "Fire",
      "fall_distance", "Air", "PortalCooldown", "Invulnerable",
      "fuse", "block_state", "explosion_power"});
  return std::find(fields.begin(), fields.end(), name) != fields.end();
}

bool finiteFloatList(const nbt::Tag *tag, std::size_t size,
                     std::array<float, 2> *out = nullptr) {
  if (!tag || !tag->isList() || tag->listElementType() != 5 ||
      tag->asList().size() != size)
    return false;
  const auto &list = tag->asList();
  for (std::size_t i = 0; i < size; ++i) {
    if (!std::isfinite(list[i].asReal()))
      return false;
    if (out)
      (*out)[i] = static_cast<float>(list[i].asReal());
  }
  return true;
}

std::int32_t floorDiv16(double value) {
  return static_cast<std::int32_t>(std::floor(value)) >> 4;
}

template <class EntityData>
bool normalizeEntityBase(EntityData &item, std::string_view kind,
                         std::string &error) {
  constexpr double kMaxHorizontalPosition = 3.0000512E7;
  constexpr double kMaxVerticalPosition = 2.0E7;
  for (double value : item.pos)
    if (!std::isfinite(value)) {
      error = std::string(kind) + " entity position is not finite";
      return false;
    }
  for (double value : item.motion)
    if (!std::isfinite(value)) {
      error = std::string(kind) + " entity motion is not finite";
      return false;
    }
  for (float value : item.rotation)
    if (!std::isfinite(value)) {
      error = std::string(kind) + " entity rotation is not finite";
      return false;
    }
  if (!std::isfinite(item.fallDistance)) {
    error = std::string(kind) + " entity fall_distance is not finite";
    return false;
  }
  item.pos[0] = std::clamp(item.pos[0], -kMaxHorizontalPosition,
                            kMaxHorizontalPosition);
  item.pos[1] = std::clamp(item.pos[1], -kMaxVerticalPosition,
                           kMaxVerticalPosition);
  item.pos[2] = std::clamp(item.pos[2], -kMaxHorizontalPosition,
                           kMaxHorizontalPosition);
  for (double &value : item.motion)
    if (std::abs(value) > 10.0)
      value = 0.0;
  return true;
}

bool normalizeItemEntity(ItemEntityData &item, std::string &error) {
  return normalizeEntityBase(item, "item", error);
}

bool normalizeTntEntity(TntEntityData &entity, std::string &error) {
  return normalizeEntityBase(entity, "tnt", error);
}

bool validateFallingBlockState(
    const std::string &blockId,
    const std::map<std::string, std::string> &properties, std::string &error) {
  const Block *block = findBlockByName(blockId);
  if (!block) {
    error = "falling block state is not registered";
    return false;
  }
  std::uint32_t variant = 0;
  if (!block->stateDefinition().variantOf(properties, variant)) {
    error = "falling block state properties are invalid";
    return false;
  }
  return true;
}

bool normalizeFallingBlockEntity(FallingBlockEntityData &entity,
                                 std::string &error) {
  return normalizeEntityBase(entity, "falling block", error);
}

bool normalizeMinecartEntity(MinecartEntityData &entity,
                             std::string &error) {
  return normalizeEntityBase(entity, "minecart", error);
}

bool decodeItem(const nbt::Tag &entity, std::int32_t chunkX,
                std::int32_t chunkZ, ItemEntityData &out,
                std::string &error) {
  if (!entity.isCompound()) {
    error = "entity entry is not a compound";
    return false;
  }
  const nbt::Tag *id = required(entity, "id", 8);
  if (!id || id->asStringView() != "minecraft:item") {
    error = "unsupported or missing entity id";
    return false;
  }
  static const std::set<std::string> allowed{
      "id", "UUID", "Pos", "Motion", "Rotation", "Health", "Age",
      "PickupDelay", "Thrower", "Owner", "Item", "OnGround", "Fire",
      "fall_distance", "Air", "PortalCooldown", "Invulnerable"};
  for (const auto &[name, value] : entity.asCompound()) {
    (void)value;
    if (!allowed.contains(name)) {
      error = "unsupported item entity field: " + name;
      return false;
    }
  }
  const nbt::Tag *uuid = required(entity, "UUID", 11);
  const nbt::Tag *pos = required(entity, "Pos", 9);
  const nbt::Tag *motion = required(entity, "Motion", 9);
  const nbt::Tag *rotation = required(entity, "Rotation", 9);
  const nbt::Tag *health = required(entity, "Health", 2);
  const nbt::Tag *age = required(entity, "Age", 2);
  const nbt::Tag *pickup = required(entity, "PickupDelay", 2);
  const nbt::Tag *stack = required(entity, "Item", 10);
  const nbt::Tag *onGround = required(entity, "OnGround", 1);
  const nbt::Tag *fire = required(entity, "Fire", 2);
  const nbt::Tag *fall = required(entity, "fall_distance", 6);
  const nbt::Tag *air = required(entity, "Air", 2);
  const nbt::Tag *portal = required(entity, "PortalCooldown", 3);
  const nbt::Tag *invulnerable = required(entity, "Invulnerable", 1);
  if (!uuid || uuid->asInts().size() != 4 || !finiteDoubleList(pos, 3) ||
      !finiteDoubleList(motion, 3) || !finiteFloatList(rotation, 2) ||
      !health || !age || !pickup || !stack || !onGround || !fire || !fall ||
      !air || !portal || !invulnerable) {
    error = "item entity has missing or invalid base fields";
    return false;
  }
  const auto &uuidInts = uuid->asInts();
  const auto &posList = pos->asList();
  const auto &motionList = motion->asList();
  for (std::size_t i = 0; i < 4; ++i)
    out.uuid[i] = uuidInts[i];
  for (std::size_t i = 0; i < 3; ++i) {
    out.pos[i] = posList[i].asReal();
    out.motion[i] = motionList[i].asReal();
  }
  if (out.uuid == std::array<std::int32_t, 4>{}) {
    error = "item entity UUID is zero";
    return false;
  }
  finiteFloatList(rotation, 2, &out.rotation);
  if (!normalizeItemEntity(out, error))
    return false;
  if (floorDiv16(out.pos[0]) != chunkX || floorDiv16(out.pos[2]) != chunkZ) {
    error = "item entity position is outside its entity chunk";
    return false;
  }
  if (health->asNumber() < 0 ||
      health->asNumber() > std::numeric_limits<std::int16_t>::max() ||
      age->asNumber() < std::numeric_limits<std::int16_t>::min() ||
      age->asNumber() > std::numeric_limits<std::int16_t>::max() ||
      pickup->asNumber() < std::numeric_limits<std::int16_t>::min() ||
      pickup->asNumber() > std::numeric_limits<std::int16_t>::max()) {
    error = "item entity short field is out of range";
    return false;
  }
  out.health = static_cast<int>(health->asNumber());
  out.age = static_cast<int>(age->asNumber());
  out.pickupDelay = static_cast<int>(pickup->asNumber());
  if (const nbt::Tag *thrower = field(entity, "Thrower")) {
    if (!thrower->isIntArray() || thrower->asInts().size() != 4) {
      error = "item entity Thrower must be IntArray[4]";
      return false;
    }
    const auto &ints = thrower->asInts();
    out.thrower =
        std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
  }
  if (const nbt::Tag *owner = field(entity, "Owner")) {
    if (!owner->isIntArray() || owner->asInts().size() != 4) {
      error = "item entity Owner must be IntArray[4]";
      return false;
    }
    const auto &ints = owner->asInts();
    out.owner = std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
  }
  if ((onGround->asNumber() != 0 && onGround->asNumber() != 1) ||
      air->asNumber() != 300 || portal->asNumber() != 0 ||
      invulnerable->asNumber() != 0 || !std::isfinite(fall->asReal())) {
    error = "unsupported nondefault item entity base state";
    return false;
  }
  out.onGround = onGround->asNumber() != 0;
  out.fireTicks = static_cast<int>(fire->asNumber());
  out.fallDistance = fall->asReal();
  const nbt::Tag *itemId = required(*stack, "id", 8);
  const nbt::Tag *count = required(*stack, "count", 3);
  if (!itemId || itemId->asStringView().empty() || !count ||
      count->asNumber() <= 0 ||
      count->asNumber() > std::numeric_limits<int>::max()) {
    error = "item stack is unsupported";
    return false;
  }
  for (const auto &[name, value] : stack->asCompound()) {
    (void)value;
    if (name != "id" && name != "count" && name != "components") {
      error = "unsupported item stack field: " + name;
      return false;
    }
  }
  if (const nbt::Tag *components = field(*stack, "components");
      components &&
      (!components->isCompound() || !components->asCompound().empty())) {
    error = "item components are unsupported";
    return false;
  }
  out.itemId = itemId->asString();
  out.itemCount = static_cast<int>(count->asNumber());
  return true;
}

bool decodeTnt(const nbt::Tag &entity, std::int32_t chunkX,
               std::int32_t chunkZ, TntEntityData &out,
               std::string &error) {
  if (!entity.isCompound()) {
    error = "entity entry is not a compound";
    return false;
  }
  const nbt::Tag *id = required(entity, "id", 8);
  if (!id || id->asStringView() != "minecraft:tnt") {
    error = "unsupported or missing entity id";
    return false;
  }
  for (const auto &[name, value] : entity.asCompound()) {
    (void)value;
    if (!isSpecializedTntField(name)) {
      error = "unsupported primed tnt field: " + name;
      return false;
    }
  }
  const nbt::Tag *uuid = required(entity, "UUID", 11);
  const nbt::Tag *pos = required(entity, "Pos", 9);
  const nbt::Tag *motion = required(entity, "Motion", 9);
  const nbt::Tag *rotation = required(entity, "Rotation", 9);
  const nbt::Tag *onGround = required(entity, "OnGround", 1);
  const nbt::Tag *fire = required(entity, "Fire", 2);
  const nbt::Tag *fall = required(entity, "fall_distance", 6);
  const nbt::Tag *air = required(entity, "Air", 2);
  const nbt::Tag *portal = required(entity, "PortalCooldown", 3);
  const nbt::Tag *invulnerable = required(entity, "Invulnerable", 1);
  if (!uuid || uuid->asInts().size() != 4 || !finiteDoubleList(pos, 3) ||
      !finiteDoubleList(motion, 3) || !finiteFloatList(rotation, 2) ||
      !onGround || !fire || !fall || !air || !portal || !invulnerable) {
    error = "primed tnt has missing or invalid base fields";
    return false;
  }
  const auto &uuidInts = uuid->asInts();
  const auto &posList = pos->asList();
  const auto &motionList = motion->asList();
  for (std::size_t i = 0; i < 4; ++i)
    out.uuid[i] = uuidInts[i];
  if (out.uuid == std::array<std::int32_t, 4>{}) {
    error = "primed tnt UUID is zero";
    return false;
  }
  for (std::size_t i = 0; i < 3; ++i) {
    out.pos[i] = posList[i].asReal();
    out.motion[i] = motionList[i].asReal();
  }
  finiteFloatList(rotation, 2, &out.rotation);
  if (!normalizeTntEntity(out, error))
    return false;
  if (floorDiv16(out.pos[0]) != chunkX || floorDiv16(out.pos[2]) != chunkZ) {
    error = "primed tnt position is outside its entity chunk";
    return false;
  }
  if ((onGround->asNumber() != 0 && onGround->asNumber() != 1) ||
      air->asNumber() != 300 || portal->asNumber() != 0 ||
      invulnerable->asNumber() != 0 || !std::isfinite(fall->asReal())) {
    error = "unsupported nondefault primed tnt base state";
    return false;
  }
  out.onGround = onGround->asNumber() != 0;
  out.fireTicks = static_cast<int>(fire->asNumber());
  out.fallDistance = fall->asReal();

  const nbt::Tag *fuseTag = field(entity, "fuse");
  if (fuseTag) {
    if (!fuseTag->isShort() ||
        fuseTag->asNumber() < std::numeric_limits<std::int16_t>::min() ||
        fuseTag->asNumber() > std::numeric_limits<std::int16_t>::max()) {
      error = "primed tnt fuse is invalid";
      return false;
    }
    out.fuse = static_cast<int>(fuseTag->asNumber());
  }
  const nbt::Tag *state = field(entity, "block_state");
  if (state) {
    const nbt::Tag *name = required(*state, "Name", 8);
    if (!name || name->asStringView() != "minecraft:tnt" ||
        state->asCompound().size() >
            (field(*state, "Properties") ? 2u : 1u)) {
      error = "primed tnt block_state is unsupported";
      return false;
    }
    // TntBlock registers its only property unstable; vanilla serializes the
    // default value even when no state override exists. A Name-only record is
    // also accepted as the codec default.
    if (const nbt::Tag *properties = field(*state, "Properties")) {
      if (!properties->isCompound() || properties->asCompound().size() != 1) {
        error = "primed tnt block_state properties are unsupported";
        return false;
      }
      const nbt::Tag *unstable = required(*properties, "unstable", 8);
      if (!unstable || unstable->asStringView() != "false") {
        error = "nondefault primed tnt block_state is unsupported";
        return false;
      }
    }
  }
  const nbt::Tag *power = field(entity, "explosion_power");
  if (power) {
    if (!power->isFloat() || !std::isfinite(power->asReal()) ||
        power->asReal() < 0.0 || power->asReal() > 128.0) {
      error = "primed tnt explosion_power is invalid";
      return false;
    }
    out.explosionPower = static_cast<float>(power->asReal());
  }
  return true;
}

// Extended records retain all Entity fields, but still need the same
// validation of the falling block's state, position, time and damage.
bool isFallingBlockBaseField(std::string_view name, const nbt::Tag &value) {
  if (name == "Tags" || name == "Passengers")
    return value.isList() && (value.asList().empty() ||
        value.listElementType() == (name == "Tags" ? 8 : 10));
  if (name == "CustomName")
    return value.isString() || value.isCompound() || value.isList();
  if (name == "TicksFrozen")
    return value.isInt();
  if (name == "NoGravity" || name == "Silent" || name == "Invisible" ||
      name == "Glowing" || name == "HasVisualFire" || name == "CustomNameVisible")
    return value.isByte() && (value.asNumber() == 0 || value.asNumber() == 1);
  return false;
}

bool decodeFallingBlock(const nbt::Tag &entity, std::int32_t chunkX,
                         std::int32_t chunkZ, FallingBlockEntityData &out,
                         std::string &error, bool extended = false) {
  if (!entity.isCompound()) {
    error = "entity entry is not a compound";
    return false;
  }
  const nbt::Tag *id = required(entity, "id", 8);
  if (!id || id->asStringView() != "minecraft:falling_block") {
    error = "unsupported or missing falling block id";
    return false;
  }
  static const std::set<std::string> allowed{
      "id", "UUID", "Pos", "Motion", "Rotation", "OnGround", "Fire",
      "fall_distance", "Air", "PortalCooldown", "Invulnerable", "BlockState",
      "Time", "DropItem", "HurtEntities", "FallHurtAmount", "FallHurtMax",
      "CancelDrop", "TileEntityData"};
  for (const auto &[name, value] : entity.asCompound()) {
    if (!allowed.contains(name) &&
        !(extended && isFallingBlockBaseField(name, value))) {
      error = "unsupported falling block field: " + name;
      return false;
    }
  }
  if (field(entity, "TileEntityData")) {
    error = "falling block TileEntityData is unsupported";
    return false;
  }
  const nbt::Tag *uuid = required(entity, "UUID", 11);
  const nbt::Tag *pos = required(entity, "Pos", 9);
  const nbt::Tag *motion = required(entity, "Motion", 9);
  const nbt::Tag *rotation = required(entity, "Rotation", 9);
  const nbt::Tag *onGround = required(entity, "OnGround", 1);
  const nbt::Tag *fire = required(entity, "Fire", 2);
  const nbt::Tag *fall = required(entity, "fall_distance", 6);
  const nbt::Tag *air = required(entity, "Air", 2);
  const nbt::Tag *portal = required(entity, "PortalCooldown", 3);
  const nbt::Tag *invulnerable = required(entity, "Invulnerable", 1);
  if (!uuid || uuid->asInts().size() != 4 || !finiteDoubleList(pos, 3) ||
      !finiteDoubleList(motion, 3) || !finiteFloatList(rotation, 2) ||
      !onGround || !fire || !fall || !air || !portal || !invulnerable) {
    error = "falling block has missing or invalid base fields";
    return false;
  }
  const auto &uuidInts = uuid->asInts();
  const auto &posList = pos->asList();
  const auto &motionList = motion->asList();
  for (std::size_t i = 0; i < 4; ++i)
    out.uuid[i] = uuidInts[i];
  if (out.uuid == EntityUuid{}) {
    error = "falling block UUID is zero";
    return false;
  }
  for (std::size_t i = 0; i < 3; ++i) {
    out.pos[i] = posList[i].asReal();
    out.motion[i] = motionList[i].asReal();
  }
  finiteFloatList(rotation, 2, &out.rotation);
  if (!normalizeFallingBlockEntity(out, error))
    return false;
  if (floorDiv16(out.pos[0]) != chunkX || floorDiv16(out.pos[2]) != chunkZ) {
    error = "falling block position is outside its entity chunk";
    return false;
  }
  if ((onGround->asNumber() != 0 && onGround->asNumber() != 1) ||
      (!extended && (air->asNumber() != 300 || portal->asNumber() != 0)) ||
      (invulnerable->asNumber() != 0 && (!extended || invulnerable->asNumber() != 1)) ||
      !std::isfinite(fall->asReal())) {
    error = "unsupported nondefault falling block base state";
    return false;
  }
  out.onGround = onGround->asNumber() != 0;
  out.fireTicks = static_cast<int>(fire->asNumber());
  out.fallDistance = fall->asReal();

  out.blockId = "minecraft:sand";
  out.blockProperties.clear();
  const nbt::Tag *blockState = field(entity, "BlockState");
  if (blockState) {
    if (!blockState->isCompound()) {
      error = "falling block BlockState is not a compound";
      return false;
    }
    for (const auto &[key, value] : blockState->asCompound()) {
      (void)value;
      if (key != "Name" && key != "Properties") {
        error = "falling block BlockState contains unsupported field: " + key;
        return false;
      }
    }
    const nbt::Tag *name = required(*blockState, "Name", 8);
    if (!name) {
      error = "falling block BlockState is missing Name";
      return false;
    }
    out.blockId = name->asString();
    if (const nbt::Tag *props = field(*blockState, "Properties")) {
      if (!props->isCompound()) {
        error = "falling block BlockState Properties is not a compound";
        return false;
      }
      for (const auto &[k, v] : props->asCompound()) {
        if (!v.isString()) {
          error = "falling block BlockState property is not a string";
          return false;
        }
        out.blockProperties[k] = v.asString();
      }
    }
  }
  if (!validateFallingBlockState(out.blockId, out.blockProperties, error))
    return false;

  const nbt::Tag *time = field(entity, "Time");
  if (time) {
    if (!time->isInt() || time->asNumber() < 0 ||
        time->asNumber() >= std::numeric_limits<int>::max()) {
      error = "falling block Time is invalid";
      return false;
    }
    out.time = static_cast<int>(time->asNumber());
  }
  const auto boolField = [&](const char *name, bool defaultValue, bool &target) {
    const nbt::Tag *value = field(entity, name);
    if (!value) {
      target = defaultValue;
      return true;
    }
    if (!value->isByte() || (value->asNumber() != 0 && value->asNumber() != 1))
      return false;
    target = value->asNumber() != 0;
    return true;
  };
  if (!boolField("DropItem", true, out.dropItem) ||
      !boolField("CancelDrop", false, out.cancelDrop) ||
      !boolField("HurtEntities",
                 vanillaTagBundle()->hasTag(findBlockByName(out.blockId)->defaultState(),
                                             BlockTag::Anvil),
                 out.hurtEntities)) {
    error = "falling block boolean field is invalid";
    return false;
  }
  out.fallDamagePerDistance = 0.0f;
  const nbt::Tag *damagePerDistance = field(entity, "FallHurtAmount");
  if (damagePerDistance) {
    if (!damagePerDistance->isFloat() ||
        !std::isfinite(damagePerDistance->asReal()) ||
        damagePerDistance->asReal() < 0.0) {
      error = "falling block damage behaviour is unsupported";
      return false;
    }
    out.fallDamagePerDistance = static_cast<float>(damagePerDistance->asReal());
  }
  out.fallDamageMax = 40;
  const nbt::Tag *damageMax = field(entity, "FallHurtMax");
  if (damageMax) {
    if (!damageMax->isInt() || damageMax->asNumber() < 0) {
      error = "falling block damage behaviour is unsupported";
      return false;
    }
    out.fallDamageMax = static_cast<int>(damageMax->asNumber());
  }
  return true;
}

bool decodeMinecart(const nbt::Tag &entity, std::int32_t chunkX,
                    std::int32_t chunkZ, MinecartEntityData &out,
                    std::string &error) {
  if (!entity.isCompound()) {
    error = "entity entry is not a compound";
    return false;
  }
  const nbt::Tag *id = required(entity, "id", 8);
  if (!id || id->asStringView() != "minecraft:minecart") {
    error = "unsupported or missing minecart id";
    return false;
  }
  static const std::set<std::string> allowed{
      "id", "UUID", "Pos", "Motion", "Rotation", "OnGround", "Fire",
      "fall_distance", "Air", "PortalCooldown", "Invulnerable",
      "DisplayOffset", "FlippedRotation", "HasTicked"};
  for (const auto &[name, value] : entity.asCompound()) {
    (void)value;
    if (!allowed.contains(name)) {
      error = "unsupported minecart field: " + name;
      return false;
    }
  }
  if (field(entity, "DisplayState")) {
    error = "custom minecart display state is unsupported";
    return false;
  }
  const nbt::Tag *uuid = required(entity, "UUID", 11);
  const nbt::Tag *pos = required(entity, "Pos", 9);
  const nbt::Tag *motion = required(entity, "Motion", 9);
  const nbt::Tag *rotation = required(entity, "Rotation", 9);
  const nbt::Tag *onGround = required(entity, "OnGround", 1);
  const nbt::Tag *fire = required(entity, "Fire", 2);
  const nbt::Tag *fall = required(entity, "fall_distance", 6);
  const nbt::Tag *air = required(entity, "Air", 2);
  const nbt::Tag *portal = required(entity, "PortalCooldown", 3);
  const nbt::Tag *invulnerable = required(entity, "Invulnerable", 1);
  if (!uuid || uuid->asInts().size() != 4 || !finiteDoubleList(pos, 3) ||
      !finiteDoubleList(motion, 3) || !finiteFloatList(rotation, 2) ||
      !onGround || !fire || !fall || !air || !portal || !invulnerable) {
    error = "minecart has missing or invalid base fields";
    return false;
  }
  const auto &uuidInts = uuid->asInts();
  const auto &posList = pos->asList();
  const auto &motionList = motion->asList();
  for (std::size_t i = 0; i < 4; ++i)
    out.uuid[i] = uuidInts[i];
  if (out.uuid == EntityUuid{}) {
    error = "minecart UUID is zero";
    return false;
  }
  for (std::size_t i = 0; i < 3; ++i) {
    out.pos[i] = posList[i].asReal();
    out.motion[i] = motionList[i].asReal();
  }
  finiteFloatList(rotation, 2, &out.rotation);
  if (!normalizeMinecartEntity(out, error))
    return false;
  if (floorDiv16(out.pos[0]) != chunkX || floorDiv16(out.pos[2]) != chunkZ) {
    error = "minecart position is outside its entity chunk";
    return false;
  }
  if ((onGround->asNumber() != 0 && onGround->asNumber() != 1) ||
      air->asNumber() != 300 || portal->asNumber() != 0 ||
      invulnerable->asNumber() != 0 || !std::isfinite(fall->asReal())) {
    error = "unsupported nondefault minecart base state";
    return false;
  }
  out.onGround = onGround->asNumber() != 0;
  out.fireTicks = static_cast<int>(fire->asNumber());
  out.fallDistance = fall->asReal();

  const auto boolField = [&](const char *name, bool defaultValue, bool &target) {
    const nbt::Tag *value = field(entity, name);
    if (!value) {
      target = defaultValue;
      return true;
    }
    if (!value->isByte() || (value->asNumber() != 0 && value->asNumber() != 1))
      return false;
    target = value->asNumber() != 0;
    return true;
  };
  if (!boolField("FlippedRotation", false, out.flipped) ||
      !boolField("HasTicked", false, out.firstTick)) {
    error = "minecart boolean field is invalid";
    return false;
  }
  const nbt::Tag *displayOffset = field(entity, "DisplayOffset");
  if (displayOffset &&
      (!displayOffset->isInt() || displayOffset->asNumber() != 6)) {
    error = "nondefault minecart DisplayOffset is unsupported";
    return false;
  }
  return true;
}

nbt::Tag makeDoubleList(std::array<double, 3> values) {
  nbt::Tag list = nbt::Tag::makeList(6);
  auto &items = list.asList();
  items.reserve(values.size());
  for (double value : values)
    items.push_back(nbt::Tag::makeDouble(value));
  return list;
}

nbt::Tag makeFloatList(std::array<float, 2> values) {
  nbt::Tag list = nbt::Tag::makeList(5);
  auto &items = list.asList();
  items.reserve(values.size());
  for (float value : values)
    items.push_back(nbt::Tag::makeFloat(value));
  return list;
}

void add(nbt::Tag &compound, std::string name, nbt::Tag value) {
  compound.put(std::move(name), std::move(value));
}

nbt::Tag integerTag(std::uint8_t type, std::int64_t value) {
  return nbt::Tag::makeIntKind(type, value);
}

nbt::Tag stringTag(std::string_view value) {
  return nbt::Tag::makeString(value);
}

} // namespace

bool isTntGeneralRecord(const nbt::Tag &entry) {
  return hasExtendedGeneralBaseFields(entry) || entry.contains("owner");
}

DecodedEntityChunk decodeEntityChunk(std::span<const std::uint8_t> bytes) {
  DecodedEntityChunk result;
  try {
    result.root = nbt::parseRoot(bytes);
  } catch (const std::exception &error) {
    result.status = DecodeStatus::Corrupt;
    result.detail = error.what();
    return result;
  }
  if (const auto rawDv = DataFixer::extractDataVersion(result.root.value,
                                                       FixDomain::Entity);
      rawDv && *rawDv < kDataVersion) {
    (void)DataFixer::upgradeEntityChunkNbt(result.root);
  }
  const auto version = integer(result.root.value, "DataVersion");
  const nbt::Tag *position = required(result.root.value, "Position", 11);
  const nbt::Tag *entities = required(result.root.value, "Entities", 9);
  // EntityStorage's envelope is a compound root with DataVersion, Position,
  // and Entities. Reject unknown root fields instead of silently preserving a
  // template that this compact codec cannot describe.
  static const std::set<std::string> rootFields{
      "DataVersion", "Position", "Entities"};
  for (const auto &[name, value] : result.root.value.asCompound()) {
    (void)value;
    if (!rootFields.contains(name)) {
      result.status = DecodeStatus::Unsupported;
      result.detail = "unsupported entity root field: " + name;
      return result;
    }
  }
  if (!version || *version != kDataVersion) {
    result.status = DecodeStatus::Unsupported;
    result.detail = "entity DataVersion is not 4786";
    return result;
  }
  if (!position || position->asInts().size() != 2) {
    result.status = DecodeStatus::Corrupt;
    result.detail = "entity Position must be IntArray[2]";
    return result;
  }
  result.chunkX = position->asInts()[0];
  result.chunkZ = position->asInts()[1];
  if (result.chunkX < kMinChunkCoordinate ||
      result.chunkX > kMaxChunkCoordinate ||
      result.chunkZ < kMinChunkCoordinate ||
      result.chunkZ > kMaxChunkCoordinate) {
    result.status = DecodeStatus::Unsupported;
    result.detail = "entity Position is outside supported world bounds";
    return result;
  }
  if (!entities ||
      (!entities->asList().empty() && entities->listElementType() != 10)) {
    result.status = DecodeStatus::Corrupt;
    result.detail = "Entities is not a compound list";
    return result;
  }
  std::set<std::array<std::int32_t, 4>> uuids;
  for (const nbt::Tag &entry : entities->asList()) {
    const nbt::Tag *id = required(entry, "id", 8);
    std::string error;
    const bool isTnt = id && id->asStringView() == "minecraft:tnt";
    const bool tntGeneralRecord = isTnt && isTntGeneralRecord(entry);
    if (isTnt && !tntGeneralRecord) {
      TntEntityData entity;
      if (!decodeTnt(entry, result.chunkX, result.chunkZ, entity, error)) {
        result.status = DecodeStatus::Unsupported;
        result.detail = std::move(error);
        return result;
      }
      if (!uuids.insert(entity.uuid).second) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "duplicate entity UUID";
        return result;
      }
      result.records.emplace_back(std::move(entity));
      continue;
    }
    if (id && id->asStringView() == "minecraft:minecart" &&
        !isMinecartGeneralRecord(entry)) {
      MinecartEntityData entity;
      if (!decodeMinecart(entry, result.chunkX, result.chunkZ, entity,
                           error)) {
        result.status = DecodeStatus::Unsupported;
        result.detail = std::move(error);
        return result;
      }
      if (!uuids.insert(entity.uuid).second) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "duplicate entity UUID";
        return result;
      }
      result.records.emplace_back(std::move(entity));
      continue;
    }
    if (id && id->asStringView() == "minecraft:falling_block") {
      FallingBlockEntityData entity;
      const bool extended = hasExtendedGeneralBaseFields(entry);
      if (!decodeFallingBlock(entry, result.chunkX, result.chunkZ, entity,
                              error, extended)) {
        result.status = DecodeStatus::Unsupported;
        result.detail = std::move(error);
        return result;
      }
      if (!uuids.insert(entity.uuid).second) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "duplicate entity UUID";
        return result;
      }
      if (extended) {
        GeneralEntityData full;
        full.uuid = entity.uuid;
        full.pos = entity.pos;
        full.tag = entry;
        result.records.emplace_back(std::move(full));
      } else {
        result.records.emplace_back(std::move(entity));
      }
      continue;
    }
    if (id && (isGeneralRoot(id->asStringView()) ||
               isItemGeneralRecord(entry) ||
               isMinecartGeneralRecord(entry) ||
               tntGeneralRecord)) {
      // General records keep the full tag for validation on the main thread.
      // 后台线程只做「UUID/坐标/类型」这类与实体类无关的硬校验；字段白名单与真正的物化留给主线程 decodeEntityNbt，
      // 因此未知字段或非法组件会在安装阶段显式失败，而不是在后台被静默丢弃。
      GeneralEntityData entity;
      if (id->asStringView() == "minecraft:item") {
        const nbt::Tag *stack = required(entry, "Item", 10);
        const nbt::Tag *itemId = stack ? required(*stack, "id", 8) : nullptr;
        const nbt::Tag *count = stack ? field(*stack, "count") : nullptr;
        if (!count && stack)
          count = field(*stack, "Count");
        const nbt::Tag *components = stack ? field(*stack, "components") : nullptr;
        if (!stack || !itemId || itemId->asStringView().empty() || !count ||
            (!count->isInt() && !count->isByte()) || count->asNumber() <= 0 ||
            count->asNumber() > 99 ||
            (components && !components->isCompound())) {
          result.status = DecodeStatus::Unsupported;
          result.detail = "item entity Item stack is unsupported";
          return result;
        }
      }
      const nbt::Tag *uuid = required(entry, "UUID", 11);
      const nbt::Tag *pos = required(entry, "Pos", 9);
      if (!uuid || uuid->asInts().size() != 4) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "mob entity UUID must be IntArray[4]";
        return result;
      }
      if (!finiteDoubleList(pos, 3)) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "mob entity has missing or invalid Pos";
        return result;
      }
      const auto &uuidInts = uuid->asInts();
      const auto &posList = pos->asList();
      for (std::size_t i = 0; i < 4; ++i)
        entity.uuid[i] = uuidInts[i];
      for (std::size_t i = 0; i < 3; ++i)
        entity.pos[i] = posList[i].asReal();
      if (entity.uuid == EntityUuid{}) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "mob entity UUID is zero";
        return result;
      }
      if (floorDiv16(entity.pos[0]) != result.chunkX ||
          floorDiv16(entity.pos[2]) != result.chunkZ) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "entity position is outside its entity chunk";
        return result;
      }
      if (!uuids.insert(entity.uuid).second) {
        result.status = DecodeStatus::Unsupported;
        result.detail = "duplicate entity UUID";
        return result;
      }
      entity.tag = entry;
      result.records.emplace_back(std::move(entity));
      continue;
    }
    if (id && id->asStringView() != "minecraft:item") {
      result.status = DecodeStatus::Unsupported;
      result.detail = "unsupported stored entity type: " + id->asString();
      return result;
    }
    ItemEntityData item;
    if (!decodeItem(entry, result.chunkX, result.chunkZ, item, error)) {
      result.status = DecodeStatus::Unsupported;
      result.detail = std::move(error);
      return result;
    }
    if (!uuids.insert(item.uuid).second) {
      result.status = DecodeStatus::Unsupported;
      result.detail = "duplicate entity UUID";
      return result;
    }
    result.records.emplace_back(std::move(item));
  }
  result.status = DecodeStatus::Ok;
  return result;
}

std::optional<ItemEntityData> decodeItemRecord(
    const nbt::Tag &entity, std::int32_t chunkX, std::int32_t chunkZ,
    std::string &error) {
  ItemEntityData result;
  if (!decodeItem(entity, chunkX, chunkZ, result, error))
    return std::nullopt;
  return result;
}

std::optional<TntEntityData> decodeTntRecord(
    const nbt::Tag &entity, std::int32_t chunkX, std::int32_t chunkZ,
    std::string &error) {
  TntEntityData result;
  if (!decodeTnt(entity, chunkX, chunkZ, result, error))
    return std::nullopt;
  return result;
}

std::optional<FallingBlockEntityData>
decodeFallingBlockRecord(const nbt::Tag &entity, std::int32_t chunkX,
                          std::int32_t chunkZ, std::string &error) {
  FallingBlockEntityData result;
  if (!decodeFallingBlock(entity, chunkX, chunkZ, result, error))
    return std::nullopt;
  return result;
}

std::optional<MinecartEntityData>
decodeMinecartRecord(const nbt::Tag &entity, std::int32_t chunkX,
                      std::int32_t chunkZ, std::string &error) {
  MinecartEntityData result;
  if (!decodeMinecart(entity, chunkX, chunkZ, result, error))
    return std::nullopt;
  return result;
}

nbt::Tag encodeItemEntity(const ItemEntityData &item,
                          std::string &error) {
  ItemEntityData normalized = item;
  if (!normalizeItemEntity(normalized, error))
    return {};
  if (normalized.uuid == std::array<std::int32_t, 4>{} ||
      normalized.itemId.empty() || normalized.itemCount <= 0 ||
      normalized.health < 0 ||
      normalized.health > std::numeric_limits<std::int16_t>::max() ||
      normalized.age < std::numeric_limits<std::int16_t>::min() ||
      normalized.age > std::numeric_limits<std::int16_t>::max() ||
      normalized.pickupDelay < std::numeric_limits<std::int16_t>::min() ||
      normalized.pickupDelay > std::numeric_limits<std::int16_t>::max() ||
      normalized.fireTicks < std::numeric_limits<std::int16_t>::min() ||
      normalized.fireTicks > std::numeric_limits<std::int16_t>::max()) {
    error = "item entity snapshot is invalid";
    return {};
  }
  nbt::Tag entity = nbt::Tag::makeCompound();
  add(entity, "id", stringTag("minecraft:item"));
  add(entity, "UUID",
      nbt::Tag::makeIntArray(std::vector<std::int32_t>(
          normalized.uuid.begin(), normalized.uuid.end())));
  add(entity, "Pos", makeDoubleList(normalized.pos));
  add(entity, "Motion", makeDoubleList(normalized.motion));
  add(entity, "Rotation", makeFloatList(normalized.rotation));
  add(entity, "Health", integerTag(2, normalized.health));
  add(entity, "Age", integerTag(2, normalized.age));
  add(entity, "PickupDelay", integerTag(2, normalized.pickupDelay));
  if (normalized.thrower.has_value()) {
    add(entity, "Thrower",
        nbt::Tag::makeIntArray(std::vector<std::int32_t>(
            normalized.thrower->begin(), normalized.thrower->end())));
  }
  if (normalized.owner.has_value()) {
    add(entity, "Owner",
        nbt::Tag::makeIntArray(std::vector<std::int32_t>(
            normalized.owner->begin(), normalized.owner->end())));
  }
  nbt::Tag stack = nbt::Tag::makeCompound();
  add(stack, "id", stringTag(normalized.itemId));
  add(stack, "count", integerTag(3, normalized.itemCount));
  add(entity, "Item", std::move(stack));
  add(entity, "OnGround", integerTag(1, normalized.onGround ? 1 : 0));
  add(entity, "Fire", integerTag(2, normalized.fireTicks));
  add(entity, "fall_distance", nbt::Tag::makeDouble(normalized.fallDistance));
  add(entity, "Air", integerTag(2, 300));
  add(entity, "PortalCooldown", integerTag(3, 0));
  add(entity, "Invulnerable", integerTag(1, 0));
  return entity;
}

nbt::Tag encodeTntEntity(const TntEntityData &source,
                         std::string &error) {
  TntEntityData entity = source;
  if (!normalizeTntEntity(entity, error) ||
      entity.uuid == std::array<std::int32_t, 4>{} ||
      entity.fuse < std::numeric_limits<std::int16_t>::min() ||
      entity.fuse > std::numeric_limits<std::int16_t>::max() ||
      !std::isfinite(entity.explosionPower) ||
      entity.explosionPower < 0.0f || entity.explosionPower > 128.0f) {
    if (error.empty())
      error = "primed tnt snapshot is invalid";
    return {};
  }
  nbt::Tag tag = nbt::Tag::makeCompound();
  add(tag, "id", stringTag("minecraft:tnt"));
  add(tag, "UUID",
      nbt::Tag::makeIntArray(
          std::vector<std::int32_t>(entity.uuid.begin(), entity.uuid.end())));
  add(tag, "Pos", makeDoubleList(entity.pos));
  add(tag, "Motion", makeDoubleList(entity.motion));
  add(tag, "Rotation", makeFloatList(entity.rotation));
  add(tag, "OnGround", integerTag(1, entity.onGround ? 1 : 0));
  add(tag, "Fire", integerTag(2, entity.fireTicks));
  add(tag, "fall_distance", nbt::Tag::makeDouble(entity.fallDistance));
  add(tag, "Air", integerTag(2, 300));
  add(tag, "PortalCooldown", integerTag(3, 0));
  add(tag, "Invulnerable", integerTag(1, 0));
  add(tag, "fuse", integerTag(2, entity.fuse));
  nbt::Tag blockState = nbt::Tag::makeCompound();
  add(blockState, "Name", stringTag("minecraft:tnt"));
  nbt::Tag properties = nbt::Tag::makeCompound();
  add(properties, "unstable", stringTag("false"));
  add(blockState, "Properties", std::move(properties));
  add(tag, "block_state", std::move(blockState));
  if (entity.explosionPower != 4.0f) {
    add(tag, "explosion_power", nbt::Tag::makeFloat(entity.explosionPower));
  }
  return tag;
}

nbt::Tag encodeFallingBlockEntity(const FallingBlockEntityData &source,
                                    std::string &error) {
  FallingBlockEntityData entity = source;
  if (!normalizeFallingBlockEntity(entity, error) ||
      entity.uuid == EntityUuid{} ||
      !validateFallingBlockState(entity.blockId, entity.blockProperties,
                                 error) ||
      entity.time < 0 || entity.time >= std::numeric_limits<int>::max() ||
      !std::isfinite(entity.fallDamagePerDistance) ||
      entity.fallDamagePerDistance < 0.0f || entity.fallDamageMax < 0) {
    if (error.empty())
      error = "falling block snapshot is invalid";
    return {};
  }
  nbt::Tag tag = nbt::Tag::makeCompound();
  add(tag, "id", stringTag("minecraft:falling_block"));
  add(tag, "UUID",
      nbt::Tag::makeIntArray(
          std::vector<std::int32_t>(entity.uuid.begin(), entity.uuid.end())));
  add(tag, "Pos", makeDoubleList(entity.pos));
  add(tag, "Motion", makeDoubleList(entity.motion));
  add(tag, "Rotation", makeFloatList(entity.rotation));
  add(tag, "OnGround", integerTag(1, entity.onGround ? 1 : 0));
  add(tag, "Fire", integerTag(2, entity.fireTicks));
  add(tag, "fall_distance", nbt::Tag::makeDouble(entity.fallDistance));
  add(tag, "Air", integerTag(2, 300));
  add(tag, "PortalCooldown", integerTag(3, 0));
  add(tag, "Invulnerable", integerTag(1, 0));
  nbt::Tag block = nbt::Tag::makeCompound();
  add(block, "Name", stringTag(entity.blockId));
  if (!entity.blockProperties.empty()) {
    nbt::Tag props = nbt::Tag::makeCompound();
    for (const auto &[k, v] : entity.blockProperties)
      add(props, k, stringTag(v));
    add(block, "Properties", std::move(props));
  }
  add(tag, "BlockState", std::move(block));
  add(tag, "Time", integerTag(3, entity.time));
  add(tag, "DropItem", integerTag(1, entity.dropItem ? 1 : 0));
  add(tag, "HurtEntities", integerTag(1, entity.hurtEntities ? 1 : 0));
  add(tag, "FallHurtAmount", nbt::Tag::makeFloat(entity.fallDamagePerDistance));
  add(tag, "FallHurtMax", integerTag(3, entity.fallDamageMax));
  add(tag, "CancelDrop", integerTag(1, entity.cancelDrop ? 1 : 0));
  return tag;
}

nbt::Tag encodeMinecartEntity(const MinecartEntityData &source,
                                 std::string &error) {
  MinecartEntityData entity = source;
  if (!normalizeMinecartEntity(entity, error) ||
      entity.uuid == EntityUuid{}) {
    if (error.empty())
      error = "minecart snapshot is invalid";
    return {};
  }
  nbt::Tag tag = nbt::Tag::makeCompound();
  add(tag, "id", stringTag("minecraft:minecart"));
  add(tag, "UUID",
      nbt::Tag::makeIntArray(
          std::vector<std::int32_t>(entity.uuid.begin(), entity.uuid.end())));
  add(tag, "Pos", makeDoubleList(entity.pos));
  add(tag, "Motion", makeDoubleList(entity.motion));
  add(tag, "Rotation", makeFloatList(entity.rotation));
  add(tag, "OnGround", integerTag(1, entity.onGround ? 1 : 0));
  add(tag, "Fire", integerTag(2, entity.fireTicks));
  add(tag, "fall_distance", nbt::Tag::makeDouble(entity.fallDistance));
  add(tag, "Air", integerTag(2, 300));
  add(tag, "PortalCooldown", integerTag(3, 0));
  add(tag, "Invulnerable", integerTag(1, 0));
  add(tag, "FlippedRotation", integerTag(1, entity.flipped ? 1 : 0));
  add(tag, "HasTicked", integerTag(1, entity.firstTick ? 1 : 0));
  return tag;
}

EntityUuid recordUuid(const EntityRecord &record) {
  return std::visit([](const auto &value) { return value.uuid; },
                    record.payload);
}

bool patchEntityRecords(nbt::RootTag &root,
                        std::span<const ItemEntityData> items,
                        std::span<const TntEntityData> tnts,
                        std::string &error) {
  return patchEntityItems(root, items, tnts, error);
}

bool patchEntitySequence(nbt::RootTag &root,
                         std::span<const EntityRecord> records,
                         std::string &error) {
  error.clear();
  const auto version = integer(root.value, "DataVersion");
  const nbt::Tag *position = required(root.value, "Position", 11);
  if (!version || *version != kDataVersion || !position ||
      position->asInts().size() != 2) {
    error = "entity root is not a validated 4786 chunk";
    return false;
  }
  const int chunkX = position->asInts()[0];
  const int chunkZ = position->asInts()[1];
  if (chunkX < kMinChunkCoordinate || chunkX > kMaxChunkCoordinate ||
      chunkZ < kMinChunkCoordinate || chunkZ > kMaxChunkCoordinate) {
    error = "entity root Position is outside supported world bounds";
    return false;
  }
  std::set<EntityUuid> uuids;
  nbt::Tag replacement = nbt::Tag::makeList(10);
  auto &replacementList = replacement.asList();
  replacementList.reserve(records.size());
  for (const EntityRecord &record : records) {
    nbt::Tag tag;
    EntityUuid uuid{};
    std::array<double, 3> pos{};
    std::visit(
        [&](const auto &value) {
          using T = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<T, ItemEntityData>)
            tag = encodeItemEntity(value, error);
          else if constexpr (std::is_same_v<T, TntEntityData>)
            tag = encodeTntEntity(value, error);
          else if constexpr (std::is_same_v<T, FallingBlockEntityData>)
            tag = encodeFallingBlockEntity(value, error);
          else if constexpr (std::is_same_v<T, GeneralEntityData>) {
            tag = value.tag;
            const nbt::Tag *tagId = field(tag, "id");
            const nbt::Tag *tagUuid = required(tag, "UUID", 11);
            if (!tag.isCompound() || !tagId || !tagId->isString() ||
                (!isGeneralRoot(tagId->asStringView()) &&
                 tagId->asStringView() != "minecraft:item" &&
                 tagId->asStringView() != "minecraft:minecart" &&
                 tagId->asStringView() != "minecraft:tnt" &&
                 tagId->asStringView() != "minecraft:falling_block")) {
              error = "general entity record has unsupported id";
            } else if (!tagUuid || tagUuid->asInts().size() != 4 ||
                       tagUuid->asInts()[0] != value.uuid[0] ||
                       tagUuid->asInts()[1] != value.uuid[1] ||
                       tagUuid->asInts()[2] != value.uuid[2] ||
                       tagUuid->asInts()[3] != value.uuid[3]) {
              error = "general entity record UUID disagrees with its tag";
            } else if (tagId->asStringView() == "minecraft:falling_block") {
              FallingBlockEntityData checked;
              if (!decodeFallingBlock(tag, chunkX, chunkZ, checked, error, true))
                tag = nbt::Tag{};
            }
            if (!error.empty())
              tag = nbt::Tag{};
          } else
            tag = encodeMinecartEntity(value, error);
          uuid = value.uuid;
          pos = value.pos;
        },
        record.payload);
    if (tag.isEnd())
      return false;
    if (uuid == EntityUuid{} || !uuids.insert(uuid).second) {
      error = "duplicate or zero entity UUID";
      return false;
    }
    if (floorDiv16(pos[0]) != chunkX || floorDiv16(pos[2]) != chunkZ) {
      error = "entity position is outside its chunk";
      return false;
    }
    replacementList.push_back(std::move(tag));
  }
  root.value.put("Entities", std::move(replacement));
  return true;
}

bool patchEntityItems(nbt::RootTag &root,
                      std::span<const ItemEntityData> items,
                      std::span<const TntEntityData> tnts,
                      std::string &error) {
  std::vector<EntityRecord> records;
  records.reserve(items.size() + tnts.size());
  for (const auto &item : items)
    records.emplace_back(item);
  for (const auto &tnt : tnts)
    records.emplace_back(tnt);
  return patchEntitySequence(root, records, error);
}

nbt::RootTag emptyEntityRoot(std::int32_t chunkX, std::int32_t chunkZ) {
  nbt::RootTag root;
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", integerTag(3, kDataVersion));
  add(root.value, "Position", nbt::Tag::makeIntArray({chunkX, chunkZ}));
  add(root.value, "Entities", nbt::Tag::makeList(10));
  return root;
}

std::vector<std::uint8_t> encodeEntityChunk(const nbt::RootTag &root) {
  return nbt::writeRoot(root);
}

} // namespace tuff::entity_codec
