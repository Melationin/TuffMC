#pragma once
/// @file display_entities.hpp
/// @brief 定义 26.1 展示实体家族（`DisplayEntity`、`BlockDisplayEntity`、`ItemDisplayEntity`、`TextDisplayEntity`）
/// 以及 `InteractionEntity`、`MarkerEntity`、`MannequinEntity`、`OminousItemSpawnerEntity`。

#include "tuff/world/entity/entity_base.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tuff {

class ServerPlayer;

/// 展示实体局部仿射变换（对应 Java `com.mojang.math.Transformation` 分解形式）。
struct DisplayTransformation {
  Vector3f translation{0.0f, 0.0f, 0.0f};
  Quaternionf leftRotation{0.0f, 0.0f, 0.0f, 1.0f};
  Vector3f scale{1.0f, 1.0f, 1.0f};
  Quaternionf rightRotation{0.0f, 0.0f, 0.0f, 1.0f};
  bool operator==(const DisplayTransformation &) const = default;
};

/// 展示实体亮度覆写（对应 `net.minecraft.util.Brightness`）。
struct DisplayBrightness {
  int block = 0; // 0..15
  int sky = 0;   // 0..15

  constexpr int pack() const noexcept { return (block << 4) | (sky << 20); }
  static constexpr DisplayBrightness unpack(int packed) noexcept {
    return DisplayBrightness{(packed >> 4) & 0xFFFF, (packed >> 20) & 0xFFFF};
  }
  bool operator==(const DisplayBrightness &) const = default;
};

/// 展示实体朝向约束（对应 `Display.BillboardConstraints`）。
enum class BillboardConstraints : std::uint8_t {
  Fixed = 0,
  Vertical = 1,
  Horizontal = 2,
  Center = 3,
};

/// 物品展示上下文（对应 `net.minecraft.world.item.ItemDisplayContext`）。
enum class ItemDisplayContext : std::uint8_t {
  None = 0,
  ThirdPersonLeftHand = 1,
  ThirdPersonRightHand = 2,
  FirstPersonLeftHand = 3,
  FirstPersonRightHand = 4,
  Head = 5,
  Gui = 6,
  Ground = 7,
  Fixed = 8,
  OnShelf = 9,
};

/// 文本展示对齐方式（对应 `Display.TextDisplay.Align`）。
enum class TextDisplayAlign : std::uint8_t {
  Center = 0,
  Left = 1,
  Right = 2,
};

/// 展示实体公共基类，对应原版 26.1 `net.minecraft.world.entity.Display`。
class DisplayEntity : public Entity {
public:
  static constexpr std::uint8_t kDataInterpolationStartDeltaTicksId = 8;
  static constexpr std::uint8_t kDataInterpolationDurationId = 9;
  static constexpr std::uint8_t kDataPosRotInterpolationDurationId = 10;
  static constexpr std::uint8_t kDataTranslationId = 11;
  static constexpr std::uint8_t kDataScaleId = 12;
  static constexpr std::uint8_t kDataLeftRotationId = 13;
  static constexpr std::uint8_t kDataRightRotationId = 14;
  static constexpr std::uint8_t kDataBillboardConstraintsId = 15;
  static constexpr std::uint8_t kDataBrightnessOverrideId = 16;
  static constexpr std::uint8_t kDataViewRangeId = 17;
  static constexpr std::uint8_t kDataShadowRadiusId = 18;
  static constexpr std::uint8_t kDataShadowStrengthId = 19;
  static constexpr std::uint8_t kDataWidthId = 20;
  static constexpr std::uint8_t kDataHeightId = 21;
  static constexpr std::uint8_t kDataGlowColorOverrideId = 22;

  explicit DisplayEntity(std::string typeName);

  void tick(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override {
    (void)world;
    (void)source;
    (void)damage;
    return false;
  }
  bool isIgnoringBlockTriggers() const override { return true; }
  bool canSerialize() const override { return true; }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  DisplayTransformation transformation() const;
  void setTransformation(const DisplayTransformation &transform);

  int interpolationDuration() const;
  void setInterpolationDuration(int duration);
  int startInterpolation() const;
  void setStartInterpolation(int ticks);
  int teleportDuration() const;
  void setTeleportDuration(int duration);

  BillboardConstraints billboard() const;
  void setBillboard(BillboardConstraints constraints);

  std::optional<DisplayBrightness> brightness() const;
  void setBrightness(std::optional<DisplayBrightness> value);

  float viewRange() const;
  void setViewRange(float range);
  float shadowRadius() const;
  void setShadowRadius(float radius);
  float shadowStrength() const;
  void setShadowStrength(float strength);
  float width() const;
  void setWidth(float value);
  float height() const;
  void setHeight(float value);
  int glowColorOverride() const;
  void setGlowColorOverride(int color);

  static std::string_view billboardName(BillboardConstraints c) noexcept;
  static BillboardConstraints billboardFromName(std::string_view name) noexcept;
};

/// 方块展示实体（`minecraft:block_display`）。
class BlockDisplayEntity final : public DisplayEntity {
public:
  static constexpr std::uint8_t kDataBlockStateId = 23;

  BlockDisplayEntity();

  BlockState blockState() const;
  void setBlockState(const BlockState &state);

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
};

/// 物品展示实体（`minecraft:item_display`）。
class ItemDisplayEntity final : public DisplayEntity {
public:
  static constexpr std::uint8_t kDataItemStackId = 23;
  static constexpr std::uint8_t kDataItemDisplayId = 24;

  ItemDisplayEntity();

  ItemStack item() const;
  void setItem(const ItemStack &stack);
  ItemDisplayContext itemDisplay() const;
  void setItemDisplay(ItemDisplayContext context);

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  static std::string_view displayContextName(ItemDisplayContext ctx) noexcept;
  static ItemDisplayContext
  displayContextFromName(std::string_view name) noexcept;
};

/// 文本展示实体（`minecraft:text_display`）。
class TextDisplayEntity final : public DisplayEntity {
public:
  static constexpr std::uint8_t kDataTextId = 23;
  static constexpr std::uint8_t kDataLineWidthId = 24;
  static constexpr std::uint8_t kDataBackgroundColorId = 25;
  static constexpr std::uint8_t kDataTextOpacityId = 26;
  static constexpr std::uint8_t kDataStyleFlagsId = 27;

  static constexpr std::int8_t kFlagShadow = 1;
  static constexpr std::int8_t kFlagSeeThrough = 2;
  static constexpr std::int8_t kFlagDefaultBackground = 4;
  static constexpr std::int8_t kFlagAlignLeft = 8;
  static constexpr std::int8_t kFlagAlignRight = 16;
  static constexpr int kDefaultLineWidth = 200;
  static constexpr int kDefaultBackground = 1073741824;
  static constexpr std::int8_t kDefaultTextOpacity = -1;

  TextDisplayEntity();

  std::string text() const;
  void setText(std::string value);
  bool needsTextResolution() const noexcept { return needsTextResolution_; }
  int lineWidth() const;
  void setLineWidth(int value);
  int background() const;
  void setBackground(int color);
  std::int8_t textOpacity() const;
  void setTextOpacity(std::int8_t opacity);
  std::int8_t styleFlags() const;
  void setStyleFlags(std::int8_t flags);

  bool shadow() const;
  void setShadow(bool value);
  bool seeThrough() const;
  void setSeeThrough(bool value);
  bool defaultBackground() const;
  void setDefaultBackground(bool value);
  TextDisplayAlign alignment() const;
  void setAlignment(TextDisplayAlign align);

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  static std::string_view alignmentName(TextDisplayAlign align) noexcept;
  static TextDisplayAlign alignmentFromName(std::string_view name) noexcept;

private:
  std::optional<nbt::Tag> textComponent_;
  bool needsTextResolution_ = false;
};

/// 交互实体（`minecraft:interaction`），对应原版 26.1 `Interaction.java`。
class InteractionEntity final : public Entity {
public:
  static constexpr std::uint8_t kDataWidthId = 8;
  static constexpr std::uint8_t kDataHeightId = 9;
  static constexpr std::uint8_t kDataResponseId = 10;

  struct PlayerAction {
    EntityUuid player{};
    std::int64_t timestamp = 0;
    bool operator==(const PlayerAction &) const = default;
  };

  InteractionEntity();

  void tick(World &world) override { (void)world; }
  bool isPickable() const override { return true; }
  bool isIgnoringBlockTriggers() const override { return true; }
  bool canSerialize() const override { return true; }
  EntityDimensions getDimensions(Pose pose) const override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool attackByPlayer(World &world, Entity &attacker);
  bool canBeHitByProjectile() const { return false; }
  void recordAttack(World &world, const Entity &attacker);

  float width() const;
  void setWidth(float value);
  float height() const;
  void setHeight(float value);
  bool response() const;
  void setResponse(bool value);

  const std::optional<PlayerAction> &attackRecord() const noexcept {
    return attack_;
  }
  const std::optional<PlayerAction> &interactionRecord() const noexcept {
    return interaction_;
  }
  void setAttackRecord(std::optional<PlayerAction> record) noexcept {
    attack_ = std::move(record);
  }
  void setInteractionRecord(std::optional<PlayerAction> record) noexcept {
    interaction_ = std::move(record);
  }

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

private:
  std::optional<PlayerAction> attack_;
  std::optional<PlayerAction> interaction_;
};

/// 标记实体（`minecraft:marker`），对应原版 26.1 `Marker.java`：不参与物理或刻推进，仅承载自定义 NBT `data`。
class MarkerEntity final : public Entity {
public:
  MarkerEntity();

  void tick(World &world) override { (void)world; }
  bool isIgnoringBlockTriggers() const override { return true; }
  bool canSerialize() const override { return true; }
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override {
    (void)world;
    (void)source;
    (void)damage;
    return false;
  }

  nbt::Tag data = nbt::Tag::makeCompound();

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
};

} // namespace tuff

#include "tuff/world/entity/living_entity.hpp"

namespace tuff {

/// 26.1 假人/人体模型实体（`minecraft:mannequin`），对应原版 26.1 `Mannequin.java`（继承 `LivingEntity` / `Avatar`）。
class MannequinEntity final : public LivingEntity {
public:
  static constexpr std::uint8_t kDataPlayerMainHandId = 15;
  static constexpr std::uint8_t kDataPlayerModeCustomisationId = 16;
  static constexpr std::uint8_t kDataProfileId = 17;
  static constexpr std::uint8_t kDataImmovableId = 18;
  static constexpr std::uint8_t kDataDescriptionId = 19;

  static constexpr std::int8_t kAllModelLayers = 0x7F;
  static constexpr int kMainHandLeft = 0;
  static constexpr int kMainHandRight = 1;
  static constexpr std::string_view kDefaultDescription =
      "entity.minecraft.mannequin.label";

  MannequinEntity();

  bool canSerialize() const override { return true; }
  bool isEffectiveAi() const override {
    return !immovable() && LivingEntity::isEffectiveAi();
  }
  void travel(World &world, Vec3 input) override;
  EntityDimensions getDimensions(Pose pose) const override;

  const ProfileValue &profile() const;
  void setProfile(ProfileValue value);

  int mainHand() const;
  void setMainHand(int hand);
  std::int8_t modelCustomization() const;
  void setModelCustomization(std::int8_t mask);

  bool immovable() const;
  void setImmovable(bool value);

  std::optional<std::string> description() const;
  void setDescription(std::string value);
  bool hideDescription() const noexcept { return hideDescription_; }
  void setHideDescription(bool hide);

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

private:
  void updateDescriptionData();

  std::string description_{kDefaultDescription};
  bool hideDescription_ = false;
};

/// 26.1 不祥物品生成器实体（`minecraft:ominous_item_spawner`），对应原版 `OminousItemSpawner.java`。
class OminousItemSpawnerEntity final : public Entity {
public:
  static constexpr std::uint8_t kDataItemId = 8;
  static constexpr int kSpawnItemDelayMin = 60;
  static constexpr int kSpawnItemDelayMax = 120;
  static constexpr std::int64_t kTicksBeforeAboutToSpawnSound = 36;

  OminousItemSpawnerEntity();
  static std::shared_ptr<OminousItemSpawnerEntity> create(World &world,
                                                          ItemStack stack);

  void tick(World &world) override;
  bool isIgnoringBlockTriggers() const override { return true; }
  bool canSerialize() const override { return true; }
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override {
    (void)world;
    (void)source;
    (void)damage;
    return false;
  }

  ItemStack item() const;
  void setItem(const ItemStack &stack);
  std::int64_t spawnItemAfterTicks = 0;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

private:
  void spawnItem(World &world);
};

} // namespace tuff
