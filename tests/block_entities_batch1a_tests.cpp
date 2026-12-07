#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/light/snapshot.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <optional>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

using namespace tuff;

// Run 1A：把 `DaylightDetector` / `EnchantingTable` / `EndPortal` 三种方块实体
// 从 `SkeletonBlockEntity` 提升为对齐 26.1 的具体 `BlockEntity` 子类。
//
// 覆盖四类断言：
//   1. 放置即建 BE（`AutoEnsureOnPlace`）与强类型访问器。
//   2. 行为：阳光探测器每 20 刻重算 POWER、切换 INVERTED 立即重算。
//   3. NBT：空状态不凭空写字段，`CustomName` 与 `extraNbt` 无损往返。
//   4. 注册表：三者都不再是骨架类型，且都不是 `ClientSynced`。
namespace {

const BlockState airState() { return Blocks::AIR.defaultState(); }

template <class T>
std::shared_ptr<T> reload(const BlockEntity &be, const BlockState &state) {
  return blockEntityCast<T>(loadBlockEntityFromNbt(saveBlockEntityWithId(be), state));
}

// 通过描述表派发服务端刻，等价于 `Level.tickBlockEntities` 对
// `BlockEntityTicker<DaylightDetectorBlockEntity>` 的调用。
void tickDaylightDetector(World &world, Pos pos) {
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::DaylightDetector);
  assert(desc.tickServer != nullptr);
  auto be = world.getBlockEntity(pos);
  assert(be != nullptr);
  desc.tickServer(world, pos, world.getBlock(pos), *be);
}

// 键集合比较：`saveBlockEntityWithId` 先铺 `extraNbt` 再写 id/x/y/z，
// 因此键序与源标签不同，但集合必须一致（不新增、不丢失）。
std::vector<std::string> sortedKeys(const nbt::Tag &tag) {
  std::vector<std::string> keys = tag.isCompound()
                                      ? tag.asCompound().keys()
                                      : std::vector<std::string>{};
  std::sort(keys.begin(), keys.end());
  return keys;
}

nbt::Tag makeTag(std::string_view id) {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("id", nbt::Tag::makeString(id));
  return tag;
}

// ===========================================================================
// 1. DaylightDetectorBlockEntity
// ===========================================================================
// 安装整块天空光（15）的持久化光照数据：`DaylightDetectorBlock` 的公式读的是
// `getBrightness(LightLayer.SKY, pos)`，没有光照数据时是 0。
void installFullSkyLight(World &world, int sectionY) {
  std::array<std::uint8_t, 2048> dark{};
  std::array<std::uint8_t, 2048> fullSky{};
  fullSky.fill(0xFF);
  PersistedLightSection section;
  section.sectionY = sectionY;
  section.blockLight = dark;
  section.skyLight = fullSky;
  PersistedChunkLight persisted;
  persisted.isLightOn = true;
  persisted.sections.push_back(section);
  world.setChunkPersistedLight(0, 0, std::move(persisted));
}

void testDaylightDetectorPlacementAndTick() {
  static_assert(!std::is_polymorphic_v<DaylightDetectorBlockEntity>);

  World world;
  world.loadChunk(0, 0);
  world.setSkyDarken(0);
  // 方块放在 y=70 -> sectionY = 4（16 格一段）。
  installFullSkyLight(world, 4);
  assert(world.skyBrightness(Pos{3, 70, 3}) == std::optional<int>{15});

  const Pos pos{3, 70, 3};
  // 放置方块：`AutoEnsureOnPlace` 应立刻建出具体的 BE。
  world.setBlock(pos, Blocks::DAYLIGHT_DETECTOR.defaultState(), 3);
  auto be = daylightDetectorEntityAt(world, pos);
  assert(be != nullptr);
  assert(be->type == BlockEntityType::DaylightDetector);
  assert(be->pos == pos);
  // 强类型访问器对错误类型返回 nullptr。
  assert(enchantingTableEntityAt(world, pos) == nullptr);
  assert(endPortalEntityAt(world, pos) == nullptr);
  // 不再是骨架类型，cast 到骨架也必然为空。
  assert(blockEntityCast<SkeletonBlockEntity>(be.get()) == nullptr);

  // --- 每 20 刻重算：非 20 的倍数时不改方块 ---
  world.setGameTime(19);
  world.setDayTime(6000); // NOON
  const auto before19 = world.getBlock(pos);
  daylightDetectorUpdateSignalStrength(world, pos, before19);
  const int noonPower = static_cast<int>(
      propertyValue(world.getBlock(pos), PropertyKind::Power, 0));
  assert(noonPower == 15);

  // 故意写一个与目标不符的 POWER，然后验证非 20 倍数刻不会改它。
  world.setBlock(pos, world.getBlock(pos).with(PropertyKind::Power, 0), 3);
  be = daylightDetectorEntityAt(world, pos);
  assert(be != nullptr);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 0);
  world.setGameTime(19);
  tickDaylightDetector(world, pos);
  // 19 % 20 != 0 -> 不变。
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 0);

  // 第 20 刻才会重算。
  world.setGameTime(20);
  tickDaylightDetector(world, pos);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 15);

  // --- 午夜：太阳角在 [PI, 2PI) 区间，cos 为负 -> 0 ---
  world.setGameTime(40);
  world.setDayTime(18000); // MIDNIGHT
  tickDaylightDetector(world, pos);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 0);

  // --- 天空光 0（被遮挡）时白天也是 0 ---
  world.setGameTime(60);
  world.setDayTime(6000);
  world.setSkyDarken(15);
  tickDaylightDetector(world, pos);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 0);
  world.setSkyDarken(0);

  // S3D-P1-32：26.1 OVERWORLD_DAY SUN_ANGLE 使用 symmetricCubicBezier(0.362, 0.241)
  // 缓动；在 12000 刻（日落）与 0 刻（日出），线性角给出 power=5，缓动角给出 power=7。
  world.setGameTime(80);
  world.setDayTime(12000);
  tickDaylightDetector(world, pos);
  const int sunsetPower = static_cast<int>(
      propertyValue(world.getBlock(pos), PropertyKind::Power, 0));
  assert(sunsetPower == 7);

  world.setGameTime(100);
  world.setDayTime(0);
  tickDaylightDetector(world, pos);
  const int sunrisePower = static_cast<int>(
      propertyValue(world.getBlock(pos), PropertyKind::Power, 0));
  assert(sunrisePower == 7);
}

void testDaylightDetectorInvertedToggle() {
  World world;
  world.loadChunk(0, 0);
  world.setSkyDarken(0);
  world.setDayTime(6000);
  installFullSkyLight(world, 4);

  const Pos pos{5, 70, 5};
  world.setBlock(pos, Blocks::DAYLIGHT_DETECTOR.defaultState(), 3);
  auto be = daylightDetectorEntityAt(world, pos);
  assert(be != nullptr);

  // --- 放置即注册 generic ticker：`world.tick()` 走到第 20 刻时会重算 ---
  world.setBlock(pos, world.getBlock(pos).with(PropertyKind::Power,
                                               static_cast<std::uint8_t>(0)),
                 3);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 0);
  for (int t = 0; t < 20; ++t)
    world.tick();
  assert(world.gameTime() % 20 == 0);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 15);

  // 先手动跑一次信号计算（游戏时间对齐到 20 的倍数）。
  world.setGameTime(20);
  daylightDetectorUpdateSignalStrength(world, pos, world.getBlock(pos));
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 15);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Inverted, 0) == 0);

  // --- 切换到 inverted：`useWithoutItem` 必须立即把 power 变成 15 - 15 = 0 ---
  BlockUseContext ctx;
  assert(Blocks::DAYLIGHT_DETECTOR.useWithoutItem(world, pos,
                                                  world.getBlock(pos), ctx));
  assert(propertyValue(world.getBlock(pos), PropertyKind::Inverted, 0) == 1);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 0);

  // 夜晚切回非 inverted：立即重算为 0。
  world.setDayTime(18000);
  assert(Blocks::DAYLIGHT_DETECTOR.useWithoutItem(world, pos,
                                                  world.getBlock(pos), ctx));
  assert(propertyValue(world.getBlock(pos), PropertyKind::Inverted, 0) == 0);
  assert(propertyValue(world.getBlock(pos), PropertyKind::Power, 0) == 0);
}

void testDaylightDetectorNbtRoundTrip() {
  const BlockState state = Blocks::DAYLIGHT_DETECTOR.defaultState();
  auto be = std::make_shared<DaylightDetectorBlockEntity>(Pos{1, 64, 1}, state);

  // `saveAdditional` / `loadAdditional` 都是空实现 -> 只有 id/x/y/z。
  const nbt::Tag saved = saveBlockEntityWithId(*be);
  assert(saved.asCompound().keys() ==
         (std::vector<std::string>{"id", "x", "y", "z"}));

  // `extraNbt` 必须无损保留，且不被凭空"发明"字段。
  nbt::Tag tag = makeTag("minecraft:daylight_detector");
  tag.put("x", nbt::Tag::makeInt(9));
  tag.put("y", nbt::Tag::makeInt(64));
  tag.put("z", nbt::Tag::makeInt(-9));
  tag.put("CustomUnknown", nbt::Tag::makeString("keep me"));
  nbt::Tag nested = nbt::Tag::makeCompound();
  nested.put("v", nbt::Tag::makeLong(0x1234));
  tag.put("Nested", std::move(nested));

  auto loaded = blockEntityCast<DaylightDetectorBlockEntity>(
      loadBlockEntityFromNbt(tag, state));
  assert(loaded != nullptr);
  assert(loaded->type == BlockEntityType::DaylightDetector);
  const nbt::Tag again = saveBlockEntityWithId(*loaded);
  assert(again.get("CustomUnknown") &&
         again.get("CustomUnknown")->asStringView() == "keep me");
  assert(again.get("Nested") && again.get("Nested")->isCompound());
  assert(again.get("Nested")->get("v")->asNumber() == 0x1234);
  // 没有新增任何自定义键（键序按 extraNbt 优先，这里比集合）。
  assert(sortedKeys(again) == sortedKeys(tag));
}

// ===========================================================================
// 2. EnchantingTableBlockEntity
// ===========================================================================
void testEnchantingTablePlacementAndCustomName() {
  static_assert(!std::is_polymorphic_v<EnchantingTableBlockEntity>);

  const BlockState state = Blocks::ENCHANTING_TABLE.defaultState();

  // --- 空状态：不写 CustomName ---
  {
    auto table =
        std::make_shared<EnchantingTableBlockEntity>(Pos{1, 64, 1}, state);
    assert(!table->hasCustomName());
    assert(table->getCustomName() == nullptr);
    const nbt::Tag saved = saveBlockEntityWithId(*table);
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z"}));
    assert(saved.get("CustomName") == nullptr);
    auto again = reload<EnchantingTableBlockEntity>(*table, state);
    assert(again != nullptr);
    assert(!again->hasCustomName());
  }

  // --- 设置了 CustomName：往返一致 ---
  {
    auto table =
        std::make_shared<EnchantingTableBlockEntity>(Pos{2, 64, 2}, state);
    table->setCustomName(nbt::Tag::makeString("My Altar"));
    assert(table->hasCustomName());
    const nbt::Tag saved = saveBlockEntityWithId(*table);
    assert(saved.get("CustomName") &&
           saved.get("CustomName")->asStringView() == "My Altar");

    auto again = reload<EnchantingTableBlockEntity>(*table, state);
    assert(again != nullptr);
    assert(again->hasCustomName());
    assert(again->customName->asStringView() == "My Altar");
    assert(saveBlockEntityWithId(*again).asCompound().keys() ==
           saved.asCompound().keys());
  }

  // --- 带样式的 Component（TAG_Compound）也按原始 Tag 保存 ---
  {
    nbt::Tag styled = nbt::Tag::makeCompound();
    styled.put("text", nbt::Tag::makeString("Altar"));
    styled.put("italic", nbt::Tag::makeByte(0));

    auto table =
        std::make_shared<EnchantingTableBlockEntity>(Pos{3, 64, 3}, state);
    table->setCustomName(styled);
    auto again = reload<EnchantingTableBlockEntity>(*table, state);
    assert(again != nullptr);
    assert(again->customName->isCompound());
    assert(again->customName->get("text")->asStringView() == "Altar");
    assert(again->customName->get("italic")->asNumber() == 0);
  }

  // --- 空字符串 Component 视为"没有名字"（`parseCustomNameSafe` 语义），不写盘 ---
  {
    nbt::Tag tag = makeTag("minecraft:enchanting_table");
    tag.put("CustomName", nbt::Tag::makeString(""));
    auto loaded = blockEntityCast<EnchantingTableBlockEntity>(
        loadBlockEntityFromNbt(tag, state));
    assert(loaded != nullptr);
    assert(!loaded->hasCustomName());
    const nbt::Tag saved = saveBlockEntityWithId(*loaded);
    assert(saved.get("CustomName") == nullptr);
  }

  // --- extraNbt 保留 ---
  {
    nbt::Tag tag = makeTag("minecraft:enchanting_table");
    tag.put("SomeFutureField", nbt::Tag::makeInt(7));
    tag.put("CustomName", nbt::Tag::makeString("Keep"));
    auto loaded = blockEntityCast<EnchantingTableBlockEntity>(
        loadBlockEntityFromNbt(tag, state));
    assert(loaded != nullptr);
    const nbt::Tag saved = saveBlockEntityWithId(*loaded);
    assert(saved.get("SomeFutureField") &&
           saved.get("SomeFutureField")->asNumber() == 7);
    assert(saved.get("CustomName")->asStringView() == "Keep");
  }

  // --- 放置即建 BE ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 70, 4};
    world.setBlock(pos, state, 3);
    auto placed = enchantingTableEntityAt(world, pos);
    assert(placed != nullptr);
    assert(placed->type == BlockEntityType::EnchantingTable);
    assert(daylightDetectorEntityAt(world, pos) == nullptr);
  }
}

// ===========================================================================
// 3. EndPortalBlockEntity
// ===========================================================================
void testEndPortalEntity() {
  static_assert(!std::is_polymorphic_v<EndPortalBlockEntity>);

  const BlockState state = Blocks::END_PORTAL.defaultState();

  // `TheEndPortalBlockEntity.shouldRenderFace`：`direction.getAxis() == Axis.Y`。
  auto portal = std::make_shared<EndPortalBlockEntity>(Pos{1, 64, 1}, state);
  assert(EndPortalBlockEntity::shouldRenderFace(Direction::Up));
  assert(EndPortalBlockEntity::shouldRenderFace(Direction::Down));
  assert(!EndPortalBlockEntity::shouldRenderFace(Direction::North));
  assert(!EndPortalBlockEntity::shouldRenderFace(Direction::South));
  assert(!EndPortalBlockEntity::shouldRenderFace(Direction::East));
  assert(!EndPortalBlockEntity::shouldRenderFace(Direction::West));

  // 没有 saveAdditional/loadAdditional -> 空状态只有 id/x/y/z。
  const nbt::Tag saved = saveBlockEntityWithId(*portal);
  assert(saved.asCompound().keys() ==
         (std::vector<std::string>{"id", "x", "y", "z"}));

  // extraNbt 保留。
  nbt::Tag tag = makeTag("minecraft:end_portal");
  tag.put("x", nbt::Tag::makeInt(6));
  tag.put("y", nbt::Tag::makeInt(64));
  tag.put("z", nbt::Tag::makeInt(6));
  tag.put("FutureKey", nbt::Tag::makeString("kept"));
  auto loaded = blockEntityCast<EndPortalBlockEntity>(
      loadBlockEntityFromNbt(tag, state));
  assert(loaded != nullptr);
  const nbt::Tag again = saveBlockEntityWithId(*loaded);
  assert(again.get("FutureKey") &&
         again.get("FutureKey")->asStringView() == "kept");
  assert(sortedKeys(again) == sortedKeys(tag));

  // 放置即建 BE。
  World world;
  world.loadChunk(0, 0);
  const Pos pos{6, 70, 6};
  world.setBlock(pos, state, 3);
  auto placed = endPortalEntityAt(world, pos);
  assert(placed != nullptr);
  assert(placed->type == BlockEntityType::EndPortal);
  assert(enchantingTableEntityAt(world, pos) == nullptr);
}

// ===========================================================================
// 4. 注册表：不再是骨架类型 / 不是 ClientSynced
// ===========================================================================
void testRegistryPromotion() {
  for (const BlockEntityType type :
       {BlockEntityType::DaylightDetector, BlockEntityType::EnchantingTable,
        BlockEntityType::EndPortal}) {
    assert(!SkeletonBlockEntity::isSkeletonType(type));
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(type);
    assert(desc.type == type);
    assert(desc.create != nullptr);
    assert(desc.saveAdditional != nullptr);
    assert(desc.loadAdditional != nullptr);
    assert(desc.autoEnsureOnPlace());
    // 三者都没有覆写 getUpdatePacket/getUpdateTag。
    assert(desc.buildUpdateTag == nullptr);
    assert((desc.flags & blockEntityFlag(BlockEntityFlags::ClientSynced)) == 0);
    // create 出来的必须是具体类型，不是骨架。
    auto be = desc.create({0, 64, 0}, airState());
    assert(be != nullptr);
    assert(blockEntityCast<SkeletonBlockEntity>(be.get()) == nullptr);
  }

  // 阳光探测器有服务端刻；其余两者没有。
  assert(blockEntityTypeDesc(BlockEntityType::DaylightDetector).tickServer !=
         nullptr);
  assert(blockEntityTypeDesc(BlockEntityType::EnchantingTable).tickServer ==
         nullptr);
  assert(blockEntityTypeDesc(BlockEntityType::EndPortal).tickServer == nullptr);

  // 强类型 cast 互相隔离。
  auto table = blockEntityTypeDesc(BlockEntityType::EnchantingTable)
                   .create({0, 64, 0}, airState());
  assert(blockEntityCast<EnchantingTableBlockEntity>(table.get()) != nullptr);
  assert(blockEntityCast<DaylightDetectorBlockEntity>(table.get()) == nullptr);
  assert(blockEntityCast<EndPortalBlockEntity>(table.get()) == nullptr);

  auto detector = blockEntityTypeDesc(BlockEntityType::DaylightDetector)
                      .create({0, 64, 0}, airState());
  assert(blockEntityCast<DaylightDetectorBlockEntity>(detector.get()) !=
         nullptr);

  auto endPortal = blockEntityTypeDesc(BlockEntityType::EndPortal)
                       .create({0, 64, 0}, airState());
  assert(blockEntityCast<EndPortalBlockEntity>(endPortal.get()) != nullptr);
}

} // namespace

int main() {
  testDaylightDetectorPlacementAndTick();
  testDaylightDetectorInvertedToggle();
  testDaylightDetectorNbtRoundTrip();
  testEnchantingTablePlacementAndCustomName();
  testEndPortalEntity();
  testRegistryPromotion();
  std::cout << "block_entities_batch1a_tests passed!\n";
  return 0;
}
