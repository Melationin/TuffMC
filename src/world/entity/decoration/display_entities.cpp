#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace tuff {
namespace {

nbt::Tag makeVector3FloatList(const Vector3f &v) {
  return entity_nbt::makeFloatList({v.x, v.y, v.z});
}

nbt::Tag makeQuaternionFloatList(const Quaternionf &q) {
  return entity_nbt::makeFloatList({q.x, q.y, q.z, q.w});
}

bool readVector3List(const nbt::Tag *tag, Vector3f &out) {
  if (!tag || !tag->isList() || tag->asList().size() != 3)
    return false;
  const auto &list = tag->asList();
  for (const nbt::Tag &elem : list) {
    if ((!elem.isFloat() && !elem.isDouble()) || !std::isfinite(elem.asReal()))
      return false;
  }
  out = Vector3f{static_cast<float>(list[0].asReal()),
                 static_cast<float>(list[1].asReal()),
                 static_cast<float>(list[2].asReal())};
  return true;
}

bool readQuaternionTag(const nbt::Tag *tag, Quaternionf &out) {
  if (!tag)
    return false;
  if (tag->isList() && tag->asList().size() == 4) {
    const auto &list = tag->asList();
    for (const nbt::Tag &elem : list) {
      if ((!elem.isFloat() && !elem.isDouble()) || !std::isfinite(elem.asReal()))
        return false;
    }
    out = Quaternionf{static_cast<float>(list[0].asReal()),
                      static_cast<float>(list[1].asReal()),
                      static_cast<float>(list[2].asReal()),
                      static_cast<float>(list[3].asReal())};
    return true;
  }
  if (tag->isCompound()) {
    Vector3f axis{};
    const auto angle = entity_nbt::realField(*tag, "angle");
    if (readVector3List(entity_nbt::field(*tag, "axis"), axis) && angle &&
        std::isfinite(*angle)) {
      const double len = std::sqrt(static_cast<double>(axis.x) * axis.x +
                                   static_cast<double>(axis.y) * axis.y +
                                   static_cast<double>(axis.z) * axis.z);
      if (len > 1.0e-7) {
        const double half = *angle * 0.5;
        const double s = std::sin(half) / len;
        out = Quaternionf{static_cast<float>(axis.x * s),
                          static_cast<float>(axis.y * s),
                          static_cast<float>(axis.z * s),
                          static_cast<float>(std::cos(half))};
        return true;
      }
    }
  }
  return false;
}

using MatrixColumns = std::array<Vec3, 3>;

double dot(Vec3 a, Vec3 b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(Vec3 a, Vec3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
          a.x * b.y - a.y * b.x};
}

Quaternionf rotationQuaternion(const MatrixColumns &columns) {
  const auto &[x, y, z] = columns;
  const double trace = x.x + y.y + z.z;
  if (trace > 0.0) {
    const double s = 2.0 * std::sqrt(1.0 + trace);
    return {float((y.z - z.y) / s), float((z.x - x.z) / s),
            float((x.y - y.x) / s), float(s * 0.25)};
  }
  if (x.x >= y.y && x.x >= z.z) {
    const double s = 2.0 * std::sqrt(1.0 + x.x - y.y - z.z);
    return {float(s * 0.25), float((y.x + x.y) / s),
            float((z.x + x.z) / s), float((y.z - z.y) / s)};
  }
  if (y.y >= z.z) {
    const double s = 2.0 * std::sqrt(1.0 + y.y - x.x - z.z);
    return {float((y.x + x.y) / s), float(s * 0.25),
            float((z.y + y.z) / s), float((z.x - x.z) / s)};
  }
  const double s = 2.0 * std::sqrt(1.0 + z.z - x.x - y.y);
  return {float((z.x + x.z) / s), float((z.y + y.z) / s),
          float(s * 0.25), float((x.y - y.x) / s)};
}

bool fitsFloat(double value) {
  return std::abs(value) <= std::numeric_limits<float>::max();
}

bool decomposeAffineMatrix(const nbt::Tag &tag, DisplayTransformation &out) {
  std::array<double, 16> matrix{};
  const auto &list = tag.asList();
  for (std::size_t i = 0; i < matrix.size(); ++i) {
    const nbt::Tag &element = list[i];
    if (!element.isFloat() && !element.isDouble() && !element.isInteger())
      return false;
    matrix[i] = element.isInteger() ? static_cast<double>(element.asNumber())
                                    : element.asReal();
    if (!fitsFloat(matrix[i]))
      return false;
  }
  if (matrix[12] != 0.0 || matrix[13] != 0.0 || matrix[14] != 0.0 ||
      matrix[15] == 0.0)
    return false;

  const double homogeneousScale = matrix[15];
  for (double &value : matrix) {
    value /= homogeneousScale;
    if (!fitsFloat(value))
      return false;
  }
  MatrixColumns leftScaled{{
      {matrix[0], matrix[4], matrix[8]},
      {matrix[1], matrix[5], matrix[9]},
      {matrix[2], matrix[6], matrix[10]},
  }};
  MatrixColumns right{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
  constexpr std::array<std::array<int, 2>, 3> pairs{{{0, 1}, {0, 2}, {1, 2}}};
  constexpr double tolerance = 8.0 * std::numeric_limits<double>::epsilon();

  // One-sided Jacobi SVD. Apply the same rotations to A and I so that
  // leftScaled = A * right and the columns of leftScaled become orthogonal.
  for (int sweep = 0; sweep < 24; ++sweep) {
    bool rotated = false;
    for (const auto &[p, q] : pairs) {
      const Vec3 a = leftScaled[p];
      const Vec3 b = leftScaled[q];
      const double alpha = dot(a, a);
      const double beta = dot(b, b);
      const double gamma = dot(a, b);
      if (std::abs(gamma) <= tolerance * std::sqrt(alpha) * std::sqrt(beta))
        continue;
      const double delta = beta - alpha;
      const double divisor = delta + std::copysign(std::hypot(delta, 2.0 * gamma), delta);
      const double t = 2.0 * gamma / divisor;
      const double c = 1.0 / std::sqrt(1.0 + t * t);
      const double s = t * c;
      leftScaled[p] = a * c - b * s;
      leftScaled[q] = a * s + b * c;
      const Vec3 oldRight = right[p];
      right[p] = oldRight * c - right[q] * s;
      right[q] = oldRight * s + right[q] * c;
      rotated = true;
    }
    if (!rotated)
      break;
  }

  // Pivot near deficient rank. Swapping and negating one column preserves the
  // right basis orientation.
  const double len0 = leftScaled[0].length();
  const double len1 = leftScaled[1].length();
  const double len2 = leftScaled[2].length();
  if (std::min(len0, len1) <= tolerance * std::max({len0, len1, len2})) {
    for (const auto &[p, q] : pairs) {
      if (dot(leftScaled[p], leftScaled[p]) < dot(leftScaled[q], leftScaled[q])) {
        std::swap(leftScaled[p], leftScaled[q]);
        std::swap(right[p], right[q]);
        leftScaled[q] = leftScaled[q] * -1.0;
        right[q] = right[q] * -1.0;
      }
    }
  }
  const double firstLength = leftScaled[0].length();
  const Vec3 x = firstLength > 0.0 ? leftScaled[0] * (1.0 / firstLength)
                                   : Vec3{1, 0, 0};
  Vec3 y = leftScaled[1] - x * dot(x, leftScaled[1]);
  if (y.length() <= tolerance * leftScaled[1].length()) {
    const Vec3 axis = std::abs(x.x) < 0.75 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    y = axis - x * dot(x, axis);
  }
  y = y * (1.0 / y.length());
  const Vec3 z = cross(x, y);
  const double secondScale = dot(y, leftScaled[1]);
  // Both quaternions describe proper rotations, so the last scale carries
  // the determinant sign.
  const double lastScale = dot(z, leftScaled[2]);
  if (!fitsFloat(firstLength) || !fitsFloat(secondScale) || !fitsFloat(lastScale))
    return false;

  out.translation = {float(matrix[3]), float(matrix[7]), float(matrix[11])};
  out.leftRotation = rotationQuaternion({x, y, z});
  out.scale = {float(firstLength), float(secondScale), float(lastScale)};
  out.rightRotation = rotationQuaternion({{
      {right[0].x, right[1].x, right[2].x},
      {right[0].y, right[1].y, right[2].y},
      {right[0].z, right[1].z, right[2].z},
  }});
  return true;
}

bool readTransformationTag(const nbt::Tag *tag, DisplayTransformation &out) {
  if (!tag)
    return false;
  if (tag->isCompound()) {
    DisplayTransformation parsed{};
    if (const nbt::Tag *t = entity_nbt::field(*tag, "translation")) {
      if (!readVector3List(t, parsed.translation))
        return false;
    }
    if (const nbt::Tag *lr = entity_nbt::field(*tag, "left_rotation")) {
      if (!readQuaternionTag(lr, parsed.leftRotation))
        return false;
    }
    if (const nbt::Tag *s = entity_nbt::field(*tag, "scale")) {
      if (!readVector3List(s, parsed.scale))
        return false;
    }
    if (const nbt::Tag *rr = entity_nbt::field(*tag, "right_rotation")) {
      if (!readQuaternionTag(rr, parsed.rightRotation))
        return false;
    }
    out = parsed;
    return true;
  }
  return tag->isList() && tag->asList().size() == 16 &&
         decomposeAffineMatrix(*tag, out);
}

bool componentNeedsResolution(const nbt::Tag &tag) {
  if (tag.isCompound()) {
    if (tag.get("selector") || tag.get("score") || tag.get("nbt"))
      return true;
    for (const auto &[name, child] : tag.asCompound()) {
      if (componentNeedsResolution(child))
        return true;
    }
  } else if (tag.isList()) {
    return std::ranges::any_of(tag.asList(), componentNeedsResolution);
  }
  return false;
}

constexpr std::array<std::string_view, 7> kPlayerModelPartNames = {
    "cape",
    "jacket",
    "left_sleeve",
    "right_sleeve",
    "left_pants_leg",
    "right_pants_leg",
    "hat",
};

int playerModelPartBit(std::string_view name) noexcept {
  for (int i = 0; i < static_cast<int>(kPlayerModelPartNames.size()); ++i) {
    if (kPlayerModelPartNames[static_cast<std::size_t>(i)] == name)
      return i;
  }
  return -1;
}

std::string_view mannequinPoseName(Pose pose) noexcept {
  switch (pose) {
  case Pose::Crouching:
    return "crouching";
  case Pose::Swimming:
    return "swimming";
  case Pose::FallFlying:
    return "fall_flying";
  case Pose::Sleeping:
    return "sleeping";
  case Pose::Standing:
  default:
    return "standing";
  }
}

Pose mannequinPoseFromName(std::string_view name) noexcept {
  if (name == "crouching")
    return Pose::Crouching;
  if (name == "swimming")
    return Pose::Swimming;
  if (name == "fall_flying")
    return Pose::FallFlying;
  if (name == "sleeping")
    return Pose::Sleeping;
  return Pose::Standing;
}

nbt::Tag encodePlayerAction(const InteractionEntity::PlayerAction &action) {
  nbt::Tag compound = nbt::Tag::makeCompound();
  entity_nbt::addTag(
      compound, "player",
      entity_nbt::makeIntArray({action.player[0], action.player[1],
                                action.player[2], action.player[3]}));
  entity_nbt::addTag(compound, "timestamp",
                     entity_nbt::intTag(4, action.timestamp));
  return compound;
}

std::optional<InteractionEntity::PlayerAction>
decodePlayerAction(const nbt::Tag *tag) {
  if (!tag || !tag->isCompound())
    return std::nullopt;
  const nbt::Tag *playerTag = entity_nbt::field(*tag, "player");
  const auto ts = entity_nbt::integerField(*tag, "timestamp");
  if (!playerTag || !playerTag->isIntArray() ||
      playerTag->asInts().size() != 4 || !ts) {
    return std::nullopt;
  }
  const auto &ints = playerTag->asInts();
  return InteractionEntity::PlayerAction{
      EntityUuid{ints[0], ints[1], ints[2], ints[3]}, *ts};
}

} // namespace

// ===========================================================================
// DisplayEntity
// ===========================================================================

DisplayEntity::DisplayEntity(std::string typeName)
    : Entity(std::move(typeName)) {
  noPhysics = true;
  entityData_.define(kDataInterpolationStartDeltaTicksId,
                     EntityDataSerializer::Int, 0);
  entityData_.define(kDataInterpolationDurationId, EntityDataSerializer::Int,
                     0);
  entityData_.define(kDataPosRotInterpolationDurationId,
                     EntityDataSerializer::Int, 0);
  entityData_.define(kDataTranslationId, EntityDataSerializer::Vector3,
                     Vector3f{0.0f, 0.0f, 0.0f});
  entityData_.define(kDataScaleId, EntityDataSerializer::Vector3,
                     Vector3f{1.0f, 1.0f, 1.0f});
  entityData_.define(kDataLeftRotationId, EntityDataSerializer::Quaternion,
                     Quaternionf{0.0f, 0.0f, 0.0f, 1.0f});
  entityData_.define(kDataRightRotationId, EntityDataSerializer::Quaternion,
                     Quaternionf{0.0f, 0.0f, 0.0f, 1.0f});
  entityData_.define(kDataBillboardConstraintsId, EntityDataSerializer::Byte,
                     static_cast<std::int8_t>(BillboardConstraints::Fixed));
  entityData_.define(kDataBrightnessOverrideId, EntityDataSerializer::Int, -1);
  entityData_.define(kDataViewRangeId, EntityDataSerializer::Float, 1.0f);
  entityData_.define(kDataShadowRadiusId, EntityDataSerializer::Float, 0.0f);
  entityData_.define(kDataShadowStrengthId, EntityDataSerializer::Float, 1.0f);
  entityData_.define(kDataWidthId, EntityDataSerializer::Float, 0.0f);
  entityData_.define(kDataHeightId, EntityDataSerializer::Float, 0.0f);
  entityData_.define(kDataGlowColorOverrideId, EntityDataSerializer::Int, -1);
}

void DisplayEntity::tick(World &world) {
  (void)world;
  if (auto vehicle = getVehicle(); vehicle && vehicle->isRemoved()) {
    stopRiding();
  }
}

void DisplayEntity::syncDataFields() {}

DisplayTransformation DisplayEntity::transformation() const {
  return DisplayTransformation{
      entityData_.get<Vector3f>(kDataTranslationId),
      entityData_.get<Quaternionf>(kDataLeftRotationId),
      entityData_.get<Vector3f>(kDataScaleId),
      entityData_.get<Quaternionf>(kDataRightRotationId),
  };
}

void DisplayEntity::setTransformation(const DisplayTransformation &transform) {
  entityData_.set(kDataTranslationId, transform.translation);
  entityData_.set(kDataLeftRotationId, transform.leftRotation);
  entityData_.set(kDataScaleId, transform.scale);
  entityData_.set(kDataRightRotationId, transform.rightRotation);
}

int DisplayEntity::interpolationDuration() const {
  return entityData_.get<int>(kDataInterpolationDurationId);
}

void DisplayEntity::setInterpolationDuration(int duration) {
  entityData_.set(kDataInterpolationDurationId, duration);
}

int DisplayEntity::startInterpolation() const {
  return entityData_.get<int>(kDataInterpolationStartDeltaTicksId);
}

void DisplayEntity::setStartInterpolation(int ticks) {
  entityData_.set(kDataInterpolationStartDeltaTicksId, ticks, true);
}

int DisplayEntity::teleportDuration() const {
  return entityData_.get<int>(kDataPosRotInterpolationDurationId);
}

void DisplayEntity::setTeleportDuration(int duration) {
  entityData_.set(kDataPosRotInterpolationDurationId,
                  std::clamp(duration, 0, 59));
}

BillboardConstraints DisplayEntity::billboard() const {
  const auto id = static_cast<int>(
      entityData_.get<std::int8_t>(kDataBillboardConstraintsId));
  if (id >= 0 && id <= 3)
    return static_cast<BillboardConstraints>(id);
  return BillboardConstraints::Fixed;
}

void DisplayEntity::setBillboard(BillboardConstraints constraints) {
  entityData_.set(kDataBillboardConstraintsId,
                  static_cast<std::int8_t>(constraints));
}

std::optional<DisplayBrightness> DisplayEntity::brightness() const {
  const int packed = entityData_.get<int>(kDataBrightnessOverrideId);
  if (packed == -1)
    return std::nullopt;
  return DisplayBrightness::unpack(packed);
}

void DisplayEntity::setBrightness(std::optional<DisplayBrightness> value) {
  if (!value.has_value()) {
    entityData_.set(kDataBrightnessOverrideId, -1);
    return;
  }
  DisplayBrightness clamped{std::clamp(value->block, 0, 15),
                            std::clamp(value->sky, 0, 15)};
  entityData_.set(kDataBrightnessOverrideId, clamped.pack());
}

float DisplayEntity::viewRange() const {
  return entityData_.get<float>(kDataViewRangeId);
}

void DisplayEntity::setViewRange(float range) {
  entityData_.set(kDataViewRangeId, range);
}

float DisplayEntity::shadowRadius() const {
  return entityData_.get<float>(kDataShadowRadiusId);
}

void DisplayEntity::setShadowRadius(float radius) {
  entityData_.set(kDataShadowRadiusId, radius);
}

float DisplayEntity::shadowStrength() const {
  return entityData_.get<float>(kDataShadowStrengthId);
}

void DisplayEntity::setShadowStrength(float strength) {
  entityData_.set(kDataShadowStrengthId, strength);
}

float DisplayEntity::width() const {
  return entityData_.get<float>(kDataWidthId);
}

void DisplayEntity::setWidth(float value) {
  entityData_.set(kDataWidthId, value);
}

float DisplayEntity::height() const {
  return entityData_.get<float>(kDataHeightId);
}

void DisplayEntity::setHeight(float value) {
  entityData_.set(kDataHeightId, value);
}

int DisplayEntity::glowColorOverride() const {
  return entityData_.get<int>(kDataGlowColorOverrideId);
}

void DisplayEntity::setGlowColorOverride(int color) {
  entityData_.set(kDataGlowColorOverrideId, color);
}

std::string_view DisplayEntity::billboardName(BillboardConstraints c) noexcept {
  switch (c) {
  case BillboardConstraints::Vertical:
    return "vertical";
  case BillboardConstraints::Horizontal:
    return "horizontal";
  case BillboardConstraints::Center:
    return "center";
  case BillboardConstraints::Fixed:
  default:
    return "fixed";
  }
}

BillboardConstraints
DisplayEntity::billboardFromName(std::string_view name) noexcept {
  if (name == "vertical")
    return BillboardConstraints::Vertical;
  if (name == "horizontal")
    return BillboardConstraints::Horizontal;
  if (name == "center")
    return BillboardConstraints::Center;
  return BillboardConstraints::Fixed;
}

void DisplayEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  const DisplayTransformation t = transformation();
  nbt::Tag transformTag = nbt::Tag::makeCompound();
  addTag(transformTag, "translation", makeVector3FloatList(t.translation));
  addTag(transformTag, "left_rotation",
         makeQuaternionFloatList(t.leftRotation));
  addTag(transformTag, "scale", makeVector3FloatList(t.scale));
  addTag(transformTag, "right_rotation",
         makeQuaternionFloatList(t.rightRotation));
  addTag(compound, "transformation", std::move(transformTag));

  addTag(compound, "billboard", strTag(billboardName(billboard())));
  addTag(compound, "interpolation_duration",
         intTag(3, interpolationDuration()));
  addTag(compound, "teleport_duration", intTag(3, teleportDuration()));
  addTag(compound, "view_range", realTag(5, viewRange()));
  addTag(compound, "shadow_radius", realTag(5, shadowRadius()));
  addTag(compound, "shadow_strength", realTag(5, shadowStrength()));
  addTag(compound, "width", realTag(5, width()));
  addTag(compound, "height", realTag(5, height()));
  addTag(compound, "glow_color_override", intTag(3, glowColorOverride()));
  if (const auto br = brightness(); br.has_value()) {
    nbt::Tag bTag = nbt::Tag::makeCompound();
    addTag(bTag, "block", intTag(3, br->block));
    addTag(bTag, "sky", intTag(3, br->sky));
    addTag(compound, "brightness", std::move(bTag));
  }
}

void DisplayEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  DisplayTransformation t{};
  if (readTransformationTag(field(compound, "transformation"), t))
    setTransformation(t);
  else
    setTransformation(DisplayTransformation{});

  setInterpolationDuration(
      static_cast<int>(integerField(compound, "interpolation_duration").value_or(0)));
  setStartInterpolation(
      static_cast<int>(integerField(compound, "start_interpolation").value_or(0)));
  setTeleportDuration(
      static_cast<int>(integerField(compound, "teleport_duration").value_or(0)));

  if (const nbt::Tag *bb = field(compound, "billboard");
      bb && bb->isString()) {
    setBillboard(billboardFromName(bb->asStringView()));
  } else {
    setBillboard(BillboardConstraints::Fixed);
  }

  setViewRange(static_cast<float>(realField(compound, "view_range").value_or(1.0)));
  setShadowRadius(
      static_cast<float>(realField(compound, "shadow_radius").value_or(0.0)));
  setShadowStrength(
      static_cast<float>(realField(compound, "shadow_strength").value_or(1.0)));
  setWidth(static_cast<float>(realField(compound, "width").value_or(0.0)));
  setHeight(static_cast<float>(realField(compound, "height").value_or(0.0)));
  setGlowColorOverride(
      static_cast<int>(integerField(compound, "glow_color_override").value_or(-1)));

  if (const nbt::Tag *br = field(compound, "brightness");
      br && br->isCompound()) {
    const auto blk = integerField(*br, "block");
    const auto sky = integerField(*br, "sky");
    if (blk && sky && *blk >= 0 && *blk <= 15 && *sky >= 0 && *sky <= 15) {
      setBrightness(DisplayBrightness{static_cast<int>(*blk),
                                      static_cast<int>(*sky)});
    } else {
      setBrightness(std::nullopt);
    }
  } else {
    setBrightness(std::nullopt);
  }
}

// ===========================================================================
// BlockDisplayEntity
// ===========================================================================

BlockDisplayEntity::BlockDisplayEntity()
    : DisplayEntity("minecraft:block_display") {
  entityData_.define(kDataBlockStateId, EntityDataSerializer::BlockState,
                     airState());
}

BlockState BlockDisplayEntity::blockState() const {
  return entityData_.get<BlockState>(kDataBlockStateId);
}

void BlockDisplayEntity::setBlockState(const BlockState &state) {
  entityData_.set(kDataBlockStateId, state);
}

void BlockDisplayEntity::syncDataFields() { DisplayEntity::syncDataFields(); }

void BlockDisplayEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  DisplayEntity::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "block_state",
                     entity_nbt::encodeBlockStateTag(blockState()));
}

void BlockDisplayEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  DisplayEntity::readAdditionalSaveData(compound);
  BlockState state = airState();
  if (const nbt::Tag *bs = entity_nbt::field(compound, "block_state")) {
    (void)entity_nbt::decodeBlockStateTag(*bs, state);
  }
  setBlockState(state);
}

// ===========================================================================
// ItemDisplayEntity
// ===========================================================================

ItemDisplayEntity::ItemDisplayEntity()
    : DisplayEntity("minecraft:item_display") {
  entityData_.define(kDataItemStackId, EntityDataSerializer::ItemStack,
                     ItemStack{});
  entityData_.define(kDataItemDisplayId, EntityDataSerializer::Byte,
                     static_cast<std::int8_t>(ItemDisplayContext::None));
}

ItemStack ItemDisplayEntity::item() const {
  return entityData_.get<ItemStack>(kDataItemStackId);
}

void ItemDisplayEntity::setItem(const ItemStack &stack) {
  entityData_.set(kDataItemStackId, stack);
}

ItemDisplayContext ItemDisplayEntity::itemDisplay() const {
  const auto id = static_cast<int>(entityData_.get<std::int8_t>(kDataItemDisplayId));
  if (id >= 0 && id <= static_cast<int>(ItemDisplayContext::OnShelf))
    return static_cast<ItemDisplayContext>(id);
  return ItemDisplayContext::None;
}

void ItemDisplayEntity::setItemDisplay(ItemDisplayContext context) {
  entityData_.set(kDataItemDisplayId, static_cast<std::int8_t>(context));
}

void ItemDisplayEntity::syncDataFields() { DisplayEntity::syncDataFields(); }

std::string_view
ItemDisplayEntity::displayContextName(ItemDisplayContext ctx) noexcept {
  switch (ctx) {
  case ItemDisplayContext::ThirdPersonLeftHand:
    return "thirdperson_lefthand";
  case ItemDisplayContext::ThirdPersonRightHand:
    return "thirdperson_righthand";
  case ItemDisplayContext::FirstPersonLeftHand:
    return "firstperson_lefthand";
  case ItemDisplayContext::FirstPersonRightHand:
    return "firstperson_righthand";
  case ItemDisplayContext::Head:
    return "head";
  case ItemDisplayContext::Gui:
    return "gui";
  case ItemDisplayContext::Ground:
    return "ground";
  case ItemDisplayContext::Fixed:
    return "fixed";
  case ItemDisplayContext::OnShelf:
    return "on_shelf";
  case ItemDisplayContext::None:
  default:
    return "none";
  }
}

ItemDisplayContext
ItemDisplayEntity::displayContextFromName(std::string_view name) noexcept {
  if (name == "thirdperson_lefthand")
    return ItemDisplayContext::ThirdPersonLeftHand;
  if (name == "thirdperson_righthand")
    return ItemDisplayContext::ThirdPersonRightHand;
  if (name == "firstperson_lefthand")
    return ItemDisplayContext::FirstPersonLeftHand;
  if (name == "firstperson_righthand")
    return ItemDisplayContext::FirstPersonRightHand;
  if (name == "head")
    return ItemDisplayContext::Head;
  if (name == "gui")
    return ItemDisplayContext::Gui;
  if (name == "ground")
    return ItemDisplayContext::Ground;
  if (name == "fixed")
    return ItemDisplayContext::Fixed;
  if (name == "on_shelf")
    return ItemDisplayContext::OnShelf;
  return ItemDisplayContext::None;
}

void ItemDisplayEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  DisplayEntity::addAdditionalSaveData(compound);
  const ItemStack stack = item();
  if (!stack.empty()) {
    entity_nbt::addTag(compound, "item",
                       entity_nbt::encodeItemStackTag(stack));
  }
  entity_nbt::addTag(compound, "item_display",
                     entity_nbt::strTag(displayContextName(itemDisplay())));
}

void ItemDisplayEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  DisplayEntity::readAdditionalSaveData(compound);
  ItemStack stack;
  if (const nbt::Tag *it = entity_nbt::field(compound, "item")) {
    (void)entity_nbt::decodeItemStackTag(*it, stack);
  }
  setItem(stack);
  if (const nbt::Tag *ctx = entity_nbt::field(compound, "item_display");
      ctx && ctx->isString()) {
    setItemDisplay(displayContextFromName(ctx->asStringView()));
  } else {
    setItemDisplay(ItemDisplayContext::None);
  }
}

// ===========================================================================
// TextDisplayEntity
// ===========================================================================

TextDisplayEntity::TextDisplayEntity()
    : DisplayEntity("minecraft:text_display") {
  entityData_.define(kDataTextId, EntityDataSerializer::Component,
                     std::string{});
  entityData_.define(kDataLineWidthId, EntityDataSerializer::Int,
                     kDefaultLineWidth);
  entityData_.define(kDataBackgroundColorId, EntityDataSerializer::Int,
                     kDefaultBackground);
  entityData_.define(kDataTextOpacityId, EntityDataSerializer::Byte,
                     kDefaultTextOpacity);
  entityData_.define(kDataStyleFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
}

std::string TextDisplayEntity::text() const {
  return entityData_.get<std::string>(kDataTextId);
}

void TextDisplayEntity::setText(std::string value) {
  textComponent_.reset();
  needsTextResolution_ = false;
  entityData_.set(kDataTextId, std::move(value));
}

int TextDisplayEntity::lineWidth() const {
  return entityData_.get<int>(kDataLineWidthId);
}

void TextDisplayEntity::setLineWidth(int value) {
  entityData_.set(kDataLineWidthId, value);
}

int TextDisplayEntity::background() const {
  return entityData_.get<int>(kDataBackgroundColorId);
}

void TextDisplayEntity::setBackground(int color) {
  entityData_.set(kDataBackgroundColorId, color);
}

std::int8_t TextDisplayEntity::textOpacity() const {
  return entityData_.get<std::int8_t>(kDataTextOpacityId);
}

void TextDisplayEntity::setTextOpacity(std::int8_t opacity) {
  entityData_.set(kDataTextOpacityId, opacity);
}

std::int8_t TextDisplayEntity::styleFlags() const {
  return entityData_.get<std::int8_t>(kDataStyleFlagsId);
}

void TextDisplayEntity::setStyleFlags(std::int8_t flags) {
  entityData_.set(kDataStyleFlagsId, flags);
}

bool TextDisplayEntity::shadow() const {
  return (styleFlags() & kFlagShadow) != 0;
}

void TextDisplayEntity::setShadow(bool value) {
  const std::int8_t cur = styleFlags();
  setStyleFlags(value ? static_cast<std::int8_t>(cur | kFlagShadow)
                      : static_cast<std::int8_t>(cur & ~kFlagShadow));
}

bool TextDisplayEntity::seeThrough() const {
  return (styleFlags() & kFlagSeeThrough) != 0;
}

void TextDisplayEntity::setSeeThrough(bool value) {
  const std::int8_t cur = styleFlags();
  setStyleFlags(value ? static_cast<std::int8_t>(cur | kFlagSeeThrough)
                      : static_cast<std::int8_t>(cur & ~kFlagSeeThrough));
}

bool TextDisplayEntity::defaultBackground() const {
  return (styleFlags() & kFlagDefaultBackground) != 0;
}

void TextDisplayEntity::setDefaultBackground(bool value) {
  const std::int8_t cur = styleFlags();
  setStyleFlags(value
                    ? static_cast<std::int8_t>(cur | kFlagDefaultBackground)
                    : static_cast<std::int8_t>(cur & ~kFlagDefaultBackground));
}

TextDisplayAlign TextDisplayEntity::alignment() const {
  const std::int8_t flags = styleFlags();
  if ((flags & kFlagAlignLeft) != 0)
    return TextDisplayAlign::Left;
  if ((flags & kFlagAlignRight) != 0)
    return TextDisplayAlign::Right;
  return TextDisplayAlign::Center;
}

void TextDisplayEntity::setAlignment(TextDisplayAlign align) {
  std::int8_t flags = static_cast<std::int8_t>(
      styleFlags() & ~(kFlagAlignLeft | kFlagAlignRight));
  if (align == TextDisplayAlign::Left)
    flags = static_cast<std::int8_t>(flags | kFlagAlignLeft);
  else if (align == TextDisplayAlign::Right)
    flags = static_cast<std::int8_t>(flags | kFlagAlignRight);
  setStyleFlags(flags);
}

std::string_view
TextDisplayEntity::alignmentName(TextDisplayAlign align) noexcept {
  switch (align) {
  case TextDisplayAlign::Left:
    return "left";
  case TextDisplayAlign::Right:
    return "right";
  case TextDisplayAlign::Center:
  default:
    return "center";
  }
}

TextDisplayAlign
TextDisplayEntity::alignmentFromName(std::string_view name) noexcept {
  if (name == "left")
    return TextDisplayAlign::Left;
  if (name == "right")
    return TextDisplayAlign::Right;
  return TextDisplayAlign::Center;
}

void TextDisplayEntity::syncDataFields() { DisplayEntity::syncDataFields(); }

void TextDisplayEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  DisplayEntity::addAdditionalSaveData(compound);
  addTag(compound, "text", textComponent_ ? *textComponent_ : strTag(text()));
  addTag(compound, "line_width", intTag(3, lineWidth()));
  addTag(compound, "background", intTag(3, background()));
  addTag(compound, "text_opacity", intTag(1, textOpacity()));
  addTag(compound, "shadow", intTag(1, shadow() ? 1 : 0));
  addTag(compound, "see_through", intTag(1, seeThrough() ? 1 : 0));
  addTag(compound, "default_background",
         intTag(1, defaultBackground() ? 1 : 0));
  addTag(compound, "alignment", strTag(alignmentName(alignment())));
}

void TextDisplayEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  DisplayEntity::readAdditionalSaveData(compound);
  setLineWidth(static_cast<int>(
      integerField(compound, "line_width").value_or(kDefaultLineWidth)));
  setTextOpacity(static_cast<std::int8_t>(
      integerField(compound, "text_opacity").value_or(kDefaultTextOpacity)));
  setBackground(static_cast<int>(
      integerField(compound, "background").value_or(kDefaultBackground)));

  std::int8_t flags = 0;
  if (integerField(compound, "shadow").value_or(0) != 0)
    flags = static_cast<std::int8_t>(flags | kFlagShadow);
  if (integerField(compound, "see_through").value_or(0) != 0)
    flags = static_cast<std::int8_t>(flags | kFlagSeeThrough);
  if (integerField(compound, "default_background").value_or(0) != 0)
    flags = static_cast<std::int8_t>(flags | kFlagDefaultBackground);
  if (const nbt::Tag *align = field(compound, "alignment");
      align && align->isString()) {
    const TextDisplayAlign a = alignmentFromName(align->asStringView());
    if (a == TextDisplayAlign::Left)
      flags = static_cast<std::int8_t>(flags | kFlagAlignLeft);
    else if (a == TextDisplayAlign::Right)
      flags = static_cast<std::int8_t>(flags | kFlagAlignRight);
  }
  setStyleFlags(flags);

  if (const nbt::Tag *tag = field(compound, "text")) {
    if (auto serialized = DataFixer::textComponentTagToString(*tag)) {
      // The entity load hook has no command source for resolving dynamic text.
      textComponent_ = *tag;
      needsTextResolution_ = componentNeedsResolution(*tag);
      entityData_.set(kDataTextId, std::move(*serialized));
      return;
    }
  }
  setText("");
}

// ===========================================================================
// InteractionEntity
// ===========================================================================

InteractionEntity::InteractionEntity() : Entity("minecraft:interaction") {
  noPhysics = true;
  entityData_.define(kDataWidthId, EntityDataSerializer::Float, 1.0f);
  entityData_.define(kDataHeightId, EntityDataSerializer::Float, 1.0f);
  entityData_.define(kDataResponseId, EntityDataSerializer::Boolean, false);
  refreshDimensions();
}

EntityDimensions InteractionEntity::getDimensions(Pose) const {
  const float w = width();
  const float h = height();
  return EntityDimensions{w, h, h * 0.85f, false};
}

float InteractionEntity::width() const {
  return entityData_.get<float>(kDataWidthId);
}

void InteractionEntity::setWidth(float value) {
  entityData_.set(kDataWidthId, value);
  refreshDimensions();
}

float InteractionEntity::height() const {
  return entityData_.get<float>(kDataHeightId);
}

void InteractionEntity::setHeight(float value) {
  entityData_.set(kDataHeightId, value);
  refreshDimensions();
}

bool InteractionEntity::response() const {
  return entityData_.get<bool>(kDataResponseId);
}

void InteractionEntity::setResponse(bool value) {
  entityData_.set(kDataResponseId, value);
}

void InteractionEntity::recordAttack(World &world, const Entity &attacker) {
  if (attacker.isPlayer())
    attack_ = PlayerAction{attacker.uuid, world.gameTime()};
}

bool InteractionEntity::attackByPlayer(World &world, Entity &attacker) {
  if (isRemoved() || !attacker.isPlayer())
    return false;
  recordAttack(world, attacker);
  return response();
}

bool InteractionEntity::hurtServer(World &, const DamageSource &, float) {
  return false;
}

bool InteractionEntity::interact(World &world, ServerPlayer &player) {
  interaction_ = PlayerAction{player.uuid, world.gameTime()};
  return true;
}

void InteractionEntity::syncDataFields() { refreshDimensions(); }

void InteractionEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "width", realTag(5, width()));
  addTag(compound, "height", realTag(5, height()));
  if (attack_.has_value())
    addTag(compound, "attack", encodePlayerAction(*attack_));
  if (interaction_.has_value())
    addTag(compound, "interaction", encodePlayerAction(*interaction_));
  addTag(compound, "response", intTag(1, response() ? 1 : 0));
}

void InteractionEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  setWidth(static_cast<float>(realField(compound, "width").value_or(1.0)));
  setHeight(static_cast<float>(realField(compound, "height").value_or(1.0)));
  attack_ = decodePlayerAction(field(compound, "attack"));
  interaction_ = decodePlayerAction(field(compound, "interaction"));
  setResponse(integerField(compound, "response").value_or(0) != 0);
}

// ===========================================================================
// MarkerEntity
// ===========================================================================

MarkerEntity::MarkerEntity() : Entity("minecraft:marker") { noPhysics = true; }

void MarkerEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  if (data.isCompound() && !data.asCompound().empty()) {
    entity_nbt::addTag(compound, "data", data);
  }
}

void MarkerEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *d = entity_nbt::field(compound, "data");
      d && d->isCompound()) {
    data = *d;
  } else {
    data = nbt::Tag::makeCompound();
  }
}

// ===========================================================================
// MannequinEntity
// ===========================================================================

MannequinEntity::MannequinEntity() : LivingEntity("minecraft:mannequin") {
  entityData_.define(kDataPlayerMainHandId, EntityDataSerializer::HumanoidArm,
                     kMainHandRight);
  entityData_.define(kDataPlayerModeCustomisationId, EntityDataSerializer::Byte,
                     kAllModelLayers);
  entityData_.define(kDataProfileId, EntityDataSerializer::ResolvableProfile,
                     ProfileValue{});
  entityData_.define(kDataImmovableId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataDescriptionId,
                     EntityDataSerializer::OptionalComponent,
                     std::optional<std::string>{std::string{kDefaultDescription}});
  refreshDimensions();
}

void MannequinEntity::travel(World &world, Vec3 input) {
  if (immovable())
    return;
  LivingEntity::travel(world, input);
}

EntityDimensions MannequinEntity::getDimensions(Pose p) const {
  switch (p) {
  case Pose::Crouching:
    return EntityDimensions{0.6f, 1.5f, 1.27f, false};
  case Pose::Swimming:
  case Pose::FallFlying:
    return EntityDimensions{0.6f, 0.6f, 0.4f, false};
  case Pose::Sleeping:
    return EntityDimensions{0.2f, 0.2f, 0.2f, true};
  case Pose::Dying:
    return EntityDimensions{0.2f, 0.2f, 1.62f, true};
  case Pose::Standing:
  default:
    return EntityDimensions{0.6f, 1.8f, 1.62f, false};
  }
}

const ProfileValue &MannequinEntity::profile() const {
  return entityData_.get<ProfileValue>(kDataProfileId);
}

void MannequinEntity::setProfile(ProfileValue value) {
  entityData_.set(kDataProfileId, std::move(value));
}

int MannequinEntity::mainHand() const {
  return entityData_.get<int>(kDataPlayerMainHandId);
}

void MannequinEntity::setMainHand(int hand) {
  entityData_.set(kDataPlayerMainHandId,
                  hand == kMainHandLeft ? kMainHandLeft : kMainHandRight);
}

std::int8_t MannequinEntity::modelCustomization() const {
  return entityData_.get<std::int8_t>(kDataPlayerModeCustomisationId);
}

void MannequinEntity::setModelCustomization(std::int8_t mask) {
  entityData_.set(kDataPlayerModeCustomisationId, mask);
}

bool MannequinEntity::immovable() const {
  return entityData_.get<bool>(kDataImmovableId);
}

void MannequinEntity::setImmovable(bool value) {
  entityData_.set(kDataImmovableId, value);
}

std::optional<std::string> MannequinEntity::description() const {
  return entityData_.get<std::optional<std::string>>(kDataDescriptionId);
}

void MannequinEntity::setDescription(std::string value) {
  description_ = std::move(value);
  updateDescriptionData();
}

void MannequinEntity::setHideDescription(bool hide) {
  hideDescription_ = hide;
  updateDescriptionData();
}

void MannequinEntity::updateDescriptionData() {
  if (hideDescription_) {
    entityData_.set(kDataDescriptionId, std::optional<std::string>{});
  } else {
    entityData_.set(kDataDescriptionId,
                    std::optional<std::string>{description_});
  }
}

void MannequinEntity::syncDataFields() { LivingEntity::syncDataFields(); }

void MannequinEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  LivingEntity::addAdditionalSaveData(compound);

  const ProfileValue &prof = profile();
  nbt::Tag profTag = nbt::Tag::makeCompound();
  if (prof.name.has_value())
    addTag(profTag, "name", strTag(*prof.name));
  if (prof.id.has_value()) {
    addTag(profTag, "id",
           makeIntArray({(*prof.id)[0], (*prof.id)[1], (*prof.id)[2],
                         (*prof.id)[3]}));
  }
  addTag(compound, "profile", std::move(profTag));

  const std::int8_t mask = modelCustomization();
  nbt::Tag hiddenList = nbt::Tag::makeList(8);
  for (int bit = 0; bit < static_cast<int>(kPlayerModelPartNames.size());
       ++bit) {
    if ((mask & (1 << bit)) == 0) {
      hiddenList.asList().push_back(
          strTag(kPlayerModelPartNames[static_cast<std::size_t>(bit)]));
    }
  }
  addTag(compound, "hidden_layers", std::move(hiddenList));

  addTag(compound, "main_hand",
         strTag(mainHand() == kMainHandLeft ? "left" : "right"));
  addTag(compound, "pose", strTag(mannequinPoseName(pose())));
  addTag(compound, "immovable", intTag(1, immovable() ? 1 : 0));

  if (hideDescription_) {
    addTag(compound, "hide_description", intTag(1, 1));
  } else if (description_ != kDefaultDescription) {
    addTag(compound, "description", strTag(description_));
  }
}

void MannequinEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  LivingEntity::readAdditionalSaveData(compound);

  ProfileValue prof{};
  if (const nbt::Tag *pt = field(compound, "profile")) {
    if (pt->isString()) {
      prof.name = pt->asString();
    } else if (pt->isCompound()) {
      if (const nbt::Tag *nm = field(*pt, "name"); nm && nm->isString())
        prof.name = nm->asString();
      if (const nbt::Tag *id = field(*pt, "id");
          id && id->isIntArray() && id->asInts().size() == 4) {
        const auto &ints = id->asInts();
        prof.id = EntityUuid{ints[0], ints[1], ints[2], ints[3]};
      }
    }
  }
  setProfile(std::move(prof));

  std::int8_t layers = kAllModelLayers;
  if (const nbt::Tag *hl = field(compound, "hidden_layers");
      hl && hl->isList()) {
    for (const nbt::Tag &entry : hl->asList()) {
      if (!entry.isString())
        continue;
      const int bit = playerModelPartBit(entry.asStringView());
      if (bit >= 0)
        layers = static_cast<std::int8_t>(layers & ~(1 << bit));
    }
  }
  setModelCustomization(layers);

  if (const nbt::Tag *mh = field(compound, "main_hand"); mh && mh->isString()) {
    setMainHand(mh->asStringView() == "left" ? kMainHandLeft : kMainHandRight);
  } else {
    setMainHand(kMainHandRight);
  }

  if (const nbt::Tag *p = field(compound, "pose"); p && p->isString()) {
    setPose(mannequinPoseFromName(p->asStringView()));
  } else {
    setPose(Pose::Standing);
  }

  setImmovable(integerField(compound, "immovable").value_or(0) != 0);
  hideDescription_ =
      integerField(compound, "hide_description").value_or(0) != 0;
  if (const nbt::Tag *desc = field(compound, "description")) {
    if (auto text = DataFixer::textComponentTagToString(*desc))
      description_ = std::move(*text);
    else if (desc->isString())
      description_ = desc->asString();
    else
      description_ = std::string{kDefaultDescription};
  } else {
    description_ = std::string{kDefaultDescription};
  }
  updateDescriptionData();
}

// ===========================================================================
// OminousItemSpawnerEntity
// ===========================================================================

OminousItemSpawnerEntity::OminousItemSpawnerEntity()
    : Entity("minecraft:ominous_item_spawner") {
  noPhysics = true;
  entityData_.define(kDataItemId, EntityDataSerializer::ItemStack, ItemStack{});
}

std::shared_ptr<OminousItemSpawnerEntity>
OminousItemSpawnerEntity::create(World &world, ItemStack stack) {
  auto spawner = std::make_shared<OminousItemSpawnerEntity>();
  spawner->spawnItemAfterTicks =
      kSpawnItemDelayMin +
      world.random.nextInt(kSpawnItemDelayMax - kSpawnItemDelayMin + 1);
  spawner->setItem(stack);
  return spawner;
}

ItemStack OminousItemSpawnerEntity::item() const {
  return entityData_.get<ItemStack>(kDataItemId);
}

void OminousItemSpawnerEntity::setItem(const ItemStack &stack) {
  entityData_.set(kDataItemId, stack);
}

void OminousItemSpawnerEntity::tick(World &world) {
  baseTick(world);
  if (static_cast<std::int64_t>(tickCount) ==
      spawnItemAfterTicks - kTicksBeforeAboutToSpawnSound) {
    world.playSound("minecraft:block.trial_spawner.about_to_spawn_item",
                    SoundSource::Neutral, position, 1.0f, 1.0f);
  }
  if (static_cast<std::int64_t>(tickCount) >= spawnItemAfterTicks) {
    spawnItem(world);
    discard();
  }
}

void OminousItemSpawnerEntity::spawnItem(World &world) {
  const ItemStack stack = item();
  if (stack.empty())
    return;

  std::shared_ptr<Entity> spawned;
  if (stack.item() != nullptr) {
    std::shared_ptr<Projectile> proj;
    switch (stack.item()->behavior()) {
    case ItemBehaviorKind::Arrow:
    case ItemBehaviorKind::TippedArrow:
      proj = std::make_shared<Arrow>();
      break;
    case ItemBehaviorKind::SpectralArrow:
      proj = std::make_shared<SpectralArrow>();
      break;
    case ItemBehaviorKind::Trident:
      proj = std::make_shared<ThrownTrident>();
      break;
    case ItemBehaviorKind::Snowball:
      proj = std::make_shared<Snowball>();
      break;
    case ItemBehaviorKind::Egg:
      proj = std::make_shared<ThrownEgg>();
      break;
    case ItemBehaviorKind::EnderPearl:
      proj = std::make_shared<ThrownEnderpearl>();
      break;
    case ItemBehaviorKind::ExperienceBottle:
      proj = std::make_shared<ThrownExperienceBottle>();
      break;
    case ItemBehaviorKind::WindCharge:
      proj = std::make_shared<WindCharge>();
      break;
    case ItemBehaviorKind::SplashPotion:
      proj = std::make_shared<ThrownPotion>();
      break;
    case ItemBehaviorKind::LingeringPotion:
      proj = std::make_shared<ThrownLingeringPotion>();
      break;
    case ItemBehaviorKind::FireworkRocket:
      proj = std::make_shared<FireworkRocketEntity>(world, position, stack,
                                                    this);
      break;
    case ItemBehaviorKind::FireCharge:
      proj = std::make_shared<SmallFireball>();
      break;
    default:
      break;
    }
    if (proj) {
      proj->setPos(position);
      proj->oldPosition = position;
      proj->setOwner(this);
      proj->shoot(world, 0.0, -1.0, 0.0, 0.7f, 3.0f);
      world.addEntity(proj);
      spawned = proj;
    }
  }

  if (!spawned) {
    auto itemEnt = std::make_shared<ItemEntity>(world, position, stack);
    world.addEntity(itemEnt);
    spawned = itemEnt;
  }

  world.levelEvent(3021, blockPosition(), 1);
  world.gameEvent(GameEventId::EntityPlace, position,
                  GameEventContext::of(spawned.get()));
  setItem(ItemStack{});
}

void OminousItemSpawnerEntity::syncDataFields() {}

void OminousItemSpawnerEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  const ItemStack stack = item();
  if (!stack.empty()) {
    addTag(compound, "item", encodeItemStackTag(stack));
  }
  addTag(compound, "spawn_item_after_ticks", intTag(4, spawnItemAfterTicks));
}

void OminousItemSpawnerEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  ItemStack stack;
  if (const nbt::Tag *it = field(compound, "item")) {
    (void)decodeItemStackTag(*it, stack);
  }
  setItem(stack);
  spawnItemAfterTicks =
      integerField(compound, "spawn_item_after_ticks").value_or(0);
}

} // namespace tuff
