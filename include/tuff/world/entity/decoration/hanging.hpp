#pragma once
/// @file hanging.hpp
/// @brief 定义悬挂装饰实体（`HangingEntity`、`ItemFrame`、`GlowItemFrame`）。

namespace tuff {

namespace decoration {
bool isInvulnerableToBase(const Entity &entity, const DamageSource &source);
}

/// 悬挂类实体基类（如物品展示框、画等），依附于指定方块坐标与朝向并定期校验支撑是否仍有效。
class HangingEntity : public Entity {
public:
  static constexpr std::uint8_t kDataDirectionId = 8;

  HangingEntity(std::string typeName, Pos attachPos, Direction direction);
  void setPos(double x, double y, double z);
  void setPos(const Vec3 &pos) { setPos(pos.x, pos.y, pos.z); }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  /// 检查依附方块面是否仍满足支撑条件（且自身不与其他悬挂实体重叠）。
  virtual bool survives(World &world) const;
  Aabb boundingBox() const override { return wallBox_; }
  Direction attachDirection() const noexcept { return attachDirection_; }
  Pos attachPos() const noexcept { return attachPos_; }
  void tick(World &world) override;

protected:
  virtual Aabb calculateBoundingBox(Pos pos, Direction direction) const;
  virtual void dropItem(World &world);
  bool canCoexist(World &world, const Aabb &box, bool allowSameType) const;
  void setDirection(Direction direction);
  void recalculateBoundingBox();

  Pos attachPos_{};
  Direction attachDirection_ = Direction::South;
  /// 支撑性检查间隔计数器（原版每 100 刻校验一次 `survives`），避免每刻对所有悬挂装饰物做方块查询。
  int checkInterval_ = 0;

private:
  Aabb wallBox_{};
};

/// 物品展示框（`minecraft:item_frame`），
/// 支持 8 向旋转（`rotation_`）并向后方比较器提供 0~8 级模拟红石信号。
class ItemFrame : public HangingEntity {
public:
  static constexpr std::uint8_t kDataItemId = 9;
  static constexpr std::uint8_t kDataRotationId = 10;

  ItemFrame(Pos attachPos, Direction direction);
  bool canSerialize() const override { return true; }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;
  bool isPickable() const override { return true; }
  bool survives(World &world) const override;
  bool interact(World &world, ServerPlayer &player) override;
  bool interact(World &world, ServerPlayer &player, bool offhand);
  bool hurt(World &world, DamageKind kind, float damage) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void setFramedItem(World &world, ItemStack stack);
  void setRotation(World &world, int rot);
  void rotate(World &world);
  int rotation() const noexcept { return rotation_; }
  const ItemStack &framedItem() const noexcept { return framedItem_; }
  virtual bool isGlow() const noexcept { return false; }
  virtual std::string_view frameItemId() const { return "minecraft:item_frame"; }
  /// 计算比较器读取的模拟红石信号强度：空框为 0，有物品时为 `1 + rotation_`（范围 1~8）。
  int getAnalogOutput() const noexcept;

  /// 为真时展示框不可被旋转、取物或破坏（对应原版 `Fixed` NBT 标签）。
  bool fixed = false;
  float dropChance = 1.0f;

protected:
  ItemFrame(std::string typeName, Pos attachPos, Direction direction);
  Aabb calculateBoundingBox(Pos pos, Direction direction) const override;
  void dropItem(World &world) override;

private:
  void dropFrameItems(World &world, bool includeFrame, bool creative);
  ItemStack framedItem_;
  int rotation_ = 0;
};

/// 荧光物品展示框（`minecraft:glow_item_frame`），通过虚分发覆写荧光标志与掉落物 ID。
class GlowItemFrame final : public ItemFrame {
public:
  GlowItemFrame(Pos attachPos, Direction direction);
  bool isGlow() const noexcept override { return true; }
  std::string_view frameItemId() const override {
    return "minecraft:glow_item_frame";
  }
};

/// 画实体（`minecraft:painting`），对应原版 26.1 `Painting.java`。
/// 持有变种尺寸与 2D 朝向（`facing` / `variant`），支持多格墙面支撑校验与破坏掉落。
class PaintingEntity final : public HangingEntity {
public:
  static constexpr std::uint8_t kDataPaintingVariantId = 9;

  PaintingEntity(Pos attachPos, Direction direction,
                 std::string_view variant = "minecraft:kebab");

  bool canSerialize() const override { return true; }
  bool isPickable() const override { return true; }
  bool survives(World &world) const override;
  bool hurt(World &world, DamageKind kind, float damage) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  std::string_view variant() const noexcept;
  int variantIndex() const noexcept { return variantIndex_; }
  void setVariant(std::string_view variantId);
  void setVariantIndex(int index);
  int paintingWidth() const noexcept;
  int paintingHeight() const noexcept;

  static int variantIndexFromName(std::string_view name) noexcept;
  static std::string_view variantNameFromIndex(int index) noexcept;

protected:
  Aabb calculateBoundingBox(Pos pos, Direction direction) const override;

private:
  int variantIndex_ = 0;
  std::string variantId_;
};

/// 拴绳结实体（`minecraft:leash_knot`），对应原版 26.1 `LeashFenceKnotEntity.java`。
/// 依附于 `#minecraft:fences` 方块并定期检验支撑性，支持玩家交互挂接/转移/解拴。
class LeashFenceKnotEntity final : public Entity {
public:
  explicit LeashFenceKnotEntity(Pos attachPos = {});

  bool canSerialize() const override { return false; }
  bool isPickable() const override { return true; }
  Pos attachPos() const noexcept { return attachPos_; }
  bool survives(World &world) const;

  void tick(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool interact(World &world, ServerPlayer &player, bool offhand);
  void notifyLeasheeRemoved(Entity &leashee) override;
  bool hurt(World &world, DamageKind kind, float damage) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  static std::shared_ptr<LeashFenceKnotEntity> getKnot(World &world, Pos pos);
  static std::shared_ptr<LeashFenceKnotEntity> createKnot(World &world,
                                                          Pos pos);
  static std::shared_ptr<LeashFenceKnotEntity> getOrCreateKnot(World &world,
                                                               Pos pos);

private:
  bool detachAllLeashes(World &world, bool dropLeads);

  Pos attachPos_{};
  int checkInterval_ = 0;
};

} // namespace tuff
