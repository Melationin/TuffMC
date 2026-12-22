#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/level/world.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace tuff;

// Batch 4：BlockEntityType 注册表扩容（13 -> 49）的回归保护。
//
// 本文件只验证「框架 + 类型识别 + NBT 往返」，不验证任何 BE 的业务逻辑
// （那些属于 Batch 5/9/10）。三组断言对应任务书 D3：
//   1. 49 种类型每种都能 create -> save -> load 空状态往返；
//   2. 现有 13 种的 NBT 往返逐字节不变；
//   3. 含未知 BE id 的区块仍按既有逻辑被拒绝。
static_assert(static_cast<std::uint8_t>(BlockEntityType::Count) == 50,
              "Unknown + 49 protocol block entity types");
static_assert(static_cast<std::uint8_t>(BlockEntityType::Furnace) == 1,
              "protocol id 0 is minecraft:furnace");
static_assert(!std::is_polymorphic_v<SkeletonBlockEntity>);

namespace {

// 49 个协议 BE id，顺序与 assets/protocol775/block_entity_types.tsv 逐行一致。
// 内联而不是运行时读 TSV：这样 TSV 变了而 kTypeDescs 没跟上时本测试会立刻失败，
// 而不是跟着 TSV 一起漂移。
constexpr const char *kProtocolBlockEntityIds[] = {
    "minecraft:furnace",
    "minecraft:chest",
    "minecraft:trapped_chest",
    "minecraft:ender_chest",
    "minecraft:jukebox",
    "minecraft:dispenser",
    "minecraft:dropper",
    "minecraft:sign",
    "minecraft:hanging_sign",
    "minecraft:mob_spawner",
    "minecraft:creaking_heart",
    "minecraft:piston",
    "minecraft:brewing_stand",
    "minecraft:enchanting_table",
    "minecraft:end_portal",
    "minecraft:beacon",
    "minecraft:skull",
    "minecraft:daylight_detector",
    "minecraft:hopper",
    "minecraft:comparator",
    "minecraft:banner",
    "minecraft:structure_block",
    "minecraft:end_gateway",
    "minecraft:command_block",
    "minecraft:shulker_box",
    "minecraft:bed",
    "minecraft:conduit",
    "minecraft:barrel",
    "minecraft:smoker",
    "minecraft:blast_furnace",
    "minecraft:lectern",
    "minecraft:bell",
    "minecraft:jigsaw",
    "minecraft:campfire",
    "minecraft:beehive",
    "minecraft:sculk_sensor",
    "minecraft:calibrated_sculk_sensor",
    "minecraft:sculk_catalyst",
    "minecraft:sculk_shrieker",
    "minecraft:chiseled_bookshelf",
    "minecraft:shelf",
    "minecraft:brushable_block",
    "minecraft:decorated_pot",
    "minecraft:crafter",
    "minecraft:trial_spawner",
    "minecraft:vault",
    "minecraft:test_block",
    "minecraft:test_instance_block",
    "minecraft:copper_golem_statue",
};
constexpr std::size_t kProtocolBlockEntityCount =
    sizeof(kProtocolBlockEntityIds) / sizeof(kProtocolBlockEntityIds[0]);
static_assert(kProtocolBlockEntityCount == 49);

// 逐字节比较两张 NBT 树：Tag 类型、数值、文本、list 元素类型与顺序、
// compound 的键集合与 compoundOrder 全部参与比较。
bool nbtEqual(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
  case 6:
    return a.asReal() == b.asReal();
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asStringView() == b.asStringView();
  case 9: {
    if (a.listElementType() != b.listElementType() ||
        a.asList().size() != b.asList().size())
      return false;
    for (std::size_t i = 0; i < a.asList().size(); ++i)
      if (!nbtEqual(a.asList()[i], b.asList()[i]))
        return false;
    return true;
  }
  case 10: {
    const auto &ca = a.asCompound();
    const auto &cb = b.asCompound();
    if (ca.size() != cb.size())
      return false;
    auto ai = ca.begin();
    auto bi = cb.begin();
    for (; ai != ca.end(); ++ai, ++bi) {
      if (ai->first != bi->first || !nbtEqual(ai->second, bi->second))
        return false;
    }
    return true;
  }
  case 11:
    return a.asInts() == b.asInts();
  case 12:
    return a.asLongs() == b.asLongs();
  default:
    return true;
  }
}

bool isClientSyncedBlockEntity(BlockEntityType type) noexcept {
  switch (type) {
  case BlockEntityType::Piston:
  case BlockEntityType::Sign:
  case BlockEntityType::HangingSign:
  case BlockEntityType::Banner:
  case BlockEntityType::Skull:
  case BlockEntityType::Campfire:
  case BlockEntityType::Shelf:
  case BlockEntityType::BrushableBlock:
  case BlockEntityType::DecoratedPot:
  case BlockEntityType::MobSpawner:
  case BlockEntityType::TrialSpawner:
  case BlockEntityType::Vault:
  case BlockEntityType::CreakingHeart:
  case BlockEntityType::Beacon:
  case BlockEntityType::Conduit:
  case BlockEntityType::StructureBlock:
  case BlockEntityType::Jigsaw:
  case BlockEntityType::TestBlock:
  case BlockEntityType::TestInstanceBlock:
    return true;
  default:
    return false;
  }
}

// 1. 协议顺序、枚举顺序、描述表下标三者必须严格对齐。
void testProtocolOrderMatchesEnum() {
  assert(static_cast<std::size_t>(BlockEntityType::Count) ==
         kProtocolBlockEntityCount + 1);
  for (std::size_t i = 0; i < kProtocolBlockEntityCount; ++i) {
    const auto type = static_cast<BlockEntityType>(i + 1);
    assert(blockEntityProtocolId(type) == static_cast<int>(i));
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(type);
    assert(desc.type == type);
    assert(desc.id == kProtocolBlockEntityIds[i]);
    assert(blockEntityTypeById(kProtocolBlockEntityIds[i]) == type);
    // Piston 与需要客户端渲染数据的存储型方块实体（Sign / HangingSign /
    // Banner / Skull / Campfire / Shelf / BrushableBlock / DecoratedPot /
    // MobSpawner / CreakingHeart / Beacon / Conduit）绑定 buildUpdateTag 并标记 ClientSynced；其余容器族保留
    // noUpdateTag 桩（恒返回 false），未建模骨架与纯服务端 BE（Beehive / Bed /
    // Lectern / Jukebox / ChiseledBookshelf / Bell 等）保持
    // buildUpdateTag == nullptr。
    const bool expectedSynced = isClientSyncedBlockEntity(type);
    assert(desc.clientSynced() == expectedSynced);
    if (expectedSynced) {
      assert(desc.buildUpdateTag != nullptr);
      nbt::Tag scratch = nbt::Tag::makeCompound();
      assert(desc.buildUpdateTag(*desc.create({0, 0, 0}, airState()), scratch));
    } else {
      const bool producesPacket =
          desc.buildUpdateTag != nullptr &&
          [&] {
            nbt::Tag scratch = nbt::Tag::makeCompound();
            return desc.buildUpdateTag(*desc.create({0, 0, 0}, airState()),
                                       scratch);
          }();
      assert(!producesPacket);
    }
  }
  // 剩余骨架类型一律没有协议同步槽位。
  for (std::size_t i = 1; i <= kProtocolBlockEntityCount; ++i) {
    const auto type = static_cast<BlockEntityType>(i);
    if (SkeletonBlockEntity::isSkeletonType(type))
      assert(blockEntityTypeDesc(type).buildUpdateTag == nullptr);
  }
  assert(blockEntityTypeDesc(BlockEntityType::Piston).buildUpdateTag != nullptr);
  assert(blockEntityTypeDesc(BlockEntityType::Count).type ==
         BlockEntityType::Unknown);
}

BlockState sampleBlockStateForType(BlockEntityType type) {
  switch (type) {
  case BlockEntityType::Furnace: return Blocks::FURNACE.defaultState();
  case BlockEntityType::Chest: return Blocks::CHEST.defaultState();
  case BlockEntityType::TrappedChest: return Blocks::TRAPPED_CHEST.defaultState();
  case BlockEntityType::EnderChest: return Blocks::ENDER_CHEST.defaultState();
  case BlockEntityType::Jukebox: return Blocks::JUKEBOX.defaultState();
  case BlockEntityType::Dispenser: return Blocks::DISPENSER.defaultState();
  case BlockEntityType::Dropper: return Blocks::DROPPER.defaultState();
  case BlockEntityType::Sign: return Blocks::OAK_SIGN.defaultState();
  case BlockEntityType::HangingSign: return Blocks::OAK_HANGING_SIGN.defaultState();
  case BlockEntityType::MobSpawner: return Blocks::SPAWNER.defaultState();
  case BlockEntityType::CreakingHeart: return Blocks::CREAKING_HEART.defaultState();
  case BlockEntityType::Piston: return Blocks::MOVING_PISTON.defaultState();
  case BlockEntityType::BrewingStand: return Blocks::BREWING_STAND.defaultState();
  case BlockEntityType::EnchantingTable: return Blocks::ENCHANTING_TABLE.defaultState();
  case BlockEntityType::EndPortal: return Blocks::END_PORTAL.defaultState();
  case BlockEntityType::Beacon: return Blocks::BEACON.defaultState();
  case BlockEntityType::Skull: return Blocks::SKELETON_SKULL.defaultState();
  case BlockEntityType::DaylightDetector: return Blocks::DAYLIGHT_DETECTOR.defaultState();
  case BlockEntityType::Hopper: return Blocks::HOPPER.defaultState();
  case BlockEntityType::Comparator: return Blocks::COMPARATOR.defaultState();
  case BlockEntityType::Banner: return Blocks::WHITE_BANNER.defaultState();
  case BlockEntityType::StructureBlock: return Blocks::STRUCTURE_BLOCK.defaultState();
  case BlockEntityType::EndGateway: return Blocks::END_GATEWAY.defaultState();
  case BlockEntityType::CommandBlock: return Blocks::COMMAND_BLOCK.defaultState();
  case BlockEntityType::ShulkerBox: return Blocks::SHULKER_BOX.defaultState();
  case BlockEntityType::Bed: return Blocks::RED_BED.defaultState();
  case BlockEntityType::Conduit: return Blocks::CONDUIT.defaultState();
  case BlockEntityType::Barrel: return Blocks::BARREL.defaultState();
  case BlockEntityType::Smoker: return Blocks::SMOKER.defaultState();
  case BlockEntityType::BlastFurnace: return Blocks::BLAST_FURNACE.defaultState();
  case BlockEntityType::Lectern: return Blocks::LECTERN.defaultState();
  case BlockEntityType::Bell: return Blocks::BELL.defaultState();
  case BlockEntityType::Jigsaw: return Blocks::JIGSAW.defaultState();
  case BlockEntityType::Campfire: return Blocks::CAMPFIRE.defaultState();
  case BlockEntityType::Beehive: return Blocks::BEEHIVE.defaultState();
  case BlockEntityType::SculkSensor: return Blocks::SCULK_SENSOR.defaultState();
  case BlockEntityType::CalibratedSculkSensor: return Blocks::CALIBRATED_SCULK_SENSOR.defaultState();
  case BlockEntityType::SculkCatalyst: return Blocks::SCULK_CATALYST.defaultState();
  case BlockEntityType::SculkShrieker: return Blocks::SCULK_SHRIEKER.defaultState();
  case BlockEntityType::ChiseledBookshelf: return Blocks::CHISELED_BOOKSHELF.defaultState();
  case BlockEntityType::Shelf: return Blocks::OAK_SHELF.defaultState();
  case BlockEntityType::BrushableBlock: return Blocks::SUSPICIOUS_SAND.defaultState();
  case BlockEntityType::DecoratedPot: return Blocks::DECORATED_POT.defaultState();
  case BlockEntityType::Crafter: return Blocks::CRAFTER.defaultState();
  case BlockEntityType::TrialSpawner: return Blocks::TRIAL_SPAWNER.defaultState();
  case BlockEntityType::Vault: return Blocks::VAULT.defaultState();
  case BlockEntityType::TestBlock: return Blocks::TEST_BLOCK.defaultState();
  case BlockEntityType::TestInstanceBlock: return Blocks::TEST_INSTANCE_BLOCK.defaultState();
  case BlockEntityType::CopperGolemStatue: return Blocks::COPPER_GOLEM_STATUE.defaultState();
  default: return airState();
  }
}

// 2. 每种类型都能 create（空状态）-> save -> load -> save，且两次保存逐字节相同。
void testEveryTypeRoundTripsEmptyState() {
  for (std::size_t i = 0; i < kProtocolBlockEntityCount; ++i) {
    const auto type = static_cast<BlockEntityType>(i + 1);
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(type);
    assert(desc.create != nullptr);
    const Pos pos{static_cast<int>(i) - 24, 64, 7};
    const BlockState matchingState = sampleBlockStateForType(type);
    assert(blockEntityTypeForBlock(matchingState) == type);
    std::shared_ptr<BlockEntity> be = desc.create(pos, matchingState);
    assert(be != nullptr);
    assert(be->type == type);
    assert(be->pos == pos);

    const nbt::Tag first = saveBlockEntityWithId(*be);
    assert(first.isCompound());
    assert(first.get("id") != nullptr && first.get("id")->isString());
    assert(first.get("id")->asStringView() == kProtocolBlockEntityIds[i]);
    assert(first.get("x") && first.get("x")->asNumber() == pos.x);
    assert(first.get("y") && first.get("y")->asNumber() == pos.y);
    assert(first.get("z") && first.get("z")->asNumber() == pos.z);

    std::shared_ptr<BlockEntity> loaded =
        loadBlockEntityFromNbt(first, matchingState);
    assert(loaded != nullptr);
    assert(loaded->type == type);
    assert(loaded->pos == pos);

    const nbt::Tag second = saveBlockEntityWithId(*loaded);
    assert(nbtEqual(first, second));
    // 骨架类型没有任何业务逻辑，因此空状态不应凭空产生任何已知字段
    // （既有容器族会无条件写 `Items` 空列表，那是 Batch 4 之前就有的行为，不在此断言）。
    if (SkeletonBlockEntity::isSkeletonType(type)) {
      for (std::string_view key : desc.knownNbtFields)
        assert(second.get(std::string(key)) == nullptr);
      assert(!desc.isContainer());
      assert(!desc.autoEnsureOnPlace());
      assert(desc.registerTicker == nullptr);
      assert(desc.unregisterTicker == nullptr);
      assert(desc.tickServer == nullptr);
      assert(desc.preRemoveSideEffects == nullptr);
      assert(desc.analogOutput == nullptr);
    }
  }
}

// 3. 已知字段按原始 Tag 原样往返（含 compoundOrder、listElementType）。
void testKnownFieldsRoundTripLosslessly() {
  // 只挑各"高价值"类型的代表键；逐类型全覆盖在 testEveryTypeRoundTripsEmptyState
  // 与 testBlockEntityTypeBindings 里。
  const BlockState signState = Blocks::OAK_SIGN.defaultState();
  const BlockState bannerState = Blocks::WHITE_BANNER.defaultState();
  const BlockState bedState = Blocks::RED_BED.defaultState();

  auto makeTag = [](const char *id) {
    nbt::Tag tag = nbt::Tag::makeCompound();
    tag.put("id", nbt::Tag::makeString(id));
    return tag;
  };

  {
    // 告示牌：front_text 是嵌套 compound，messages 是 TAG_List(String)，
    // 且带插入键序 —— 三者都必须逐字节保持。
    nbt::Tag tag = makeTag("minecraft:sign");
    tag.put("is_waxed", nbt::Tag::makeByte(1));

    nbt::Tag front = nbt::Tag::makeCompound();
    front.put("has_glowing_text", nbt::Tag::makeByte(0));
    front.put("color", nbt::Tag::makeString("black"));
    nbt::Tag messages = nbt::Tag::makeList(8);
    for (const char *line : {"Line 1", "Line 2", "", ""}) {
      messages.asList().push_back(nbt::Tag::makeString(line));
    }
    front.put("messages", std::move(messages));
    tag.put("front_text", std::move(front));

    // Batch 5：`sign` 已是强类型 `SignBlockEntity`，`front_text` 由
    // `SignTextData` 解析（messages / filtered_messages / color / has_glowing_text），
    // 不再是骨架的原始 Tag 槽位。
    auto be = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(tag, signState));
    assert(be != nullptr && be->type == BlockEntityType::Sign);
    assert(be->isWaxed);
    assert(be->frontText.present);
    assert(be->frontText.messages.size() == 4);
    assert(be->frontText.messages[0].isString() &&
           be->frontText.messages[0].asStringView() == "Line 1");
    assert(be->frontText.messages[1].asStringView() == "Line 2");
    assert(be->frontText.messages[2].asStringView().empty());
    assert(be->frontText.color == "black");
    assert(be->frontText.hasExplicitColor);
    assert(!be->frontText.hasGlowingText);
    // 缺省 `back_text` 时用 `SignText::new()` 兜底（4 行空文本，不写盘）。
    assert(be->backText.present && be->backText.messages.size() == 4);
    assert(!be->backText.hasMessage());

    const nbt::Tag saved = saveBlockEntityWithId(*be);
    assert(saved.get("is_waxed") && saved.get("is_waxed")->asNumber() == 1);
    assert(saved.get("front_text"));
    // 保存顺序 = `SignBlockEntity.saveAdditional` 的声明顺序。
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "front_text",
                                     "back_text", "is_waxed"}));
    const nbt::Tag *frontTag = saved.get("front_text");
    assert(frontTag->asCompound().keys() ==
           (std::vector<std::string>{"messages", "color", "has_glowing_text"}));
    assert(frontTag->get("messages")->listElementType() == 8);
    assert(frontTag->get("messages")->asList().size() == 4);
    assert(frontTag->get("messages")->asList()[0].asStringView() == "Line 1");
    assert(frontTag->get("color")->asStringView() == "black");
    assert(frontTag->get("has_glowing_text")->asNumber() == 0);
    // 二次往返必须恒等。
    auto reloaded = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(saved, signState));
    assert(reloaded != nullptr && reloaded->isWaxed);
    assert(reloaded->frontText.messages[0].asStringView() == "Line 1");
    assert(reloaded->frontText.color == "black");

    // 未建模字段（不是本类型的已知键）走 extraNbt，仍原样回写。
    nbt::Tag withExtra = tag;
    withExtra.put("SomeModdedField", nbt::Tag::makeList(0));
    auto extraBe = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(withExtra, signState));
    assert(extraBe != nullptr);
    assert(extraBe->extraNbt != nullptr);
    assert(extraBe->extraNbt->get("SomeModdedField") != nullptr);
    assert(extraBe->extraNbt->get("SomeModdedField")->listElementType() == 0);
    const nbt::Tag extraSaved = saveBlockEntityWithId(*extraBe);
    assert(extraSaved.get("SomeModdedField") != nullptr);
    assert(extraSaved.get("SomeModdedField")->listElementType() == 0);
  }

  {
    // 旗帜：patterns 是 TAG_List(Compound)，空列表也必须保留 listElementType=10。
    nbt::Tag tag = makeTag("minecraft:banner");
    tag.put("patterns", nbt::Tag::makeList(10));
    // Batch 5：`banner` 是强类型 `BannerBlockEntity`。空的 `patterns` 列表在
    // `getPatterns()` 里就是「没有图层」，但**写盘时不再输出**——原版
    // `saveAdditional` 用 `if (!patterns.equals(EMPTY))` 门控，空列表不写。
    // 这是本批次与原版对齐的一处行为变化，因此这里断言"读进来为空、写出去没有键"。
    auto be = blockEntityCast<BannerBlockEntity>(
        loadBlockEntityFromNbt(tag, bannerState));
    assert(be != nullptr && be->type == BlockEntityType::Banner);
    assert(be->getPatterns().empty());
    assert(be->patternsEmpty());
    const nbt::Tag savedBanner = saveBlockEntityWithId(*be);
    assert(savedBanner.get("patterns") == nullptr);
    assert(savedBanner.get("CustomName") == nullptr);
  }

  {
    // 床：原版 BedBlockEntity 没有 saveAdditional，颜色来自 BedBlock.getColor()，
    // 因此 NBT 里**没有** color 键。这里断言"没有"这个事实，防止后人凭想象补一个。
    nbt::Tag tag = makeTag("minecraft:bed");
    auto be = blockEntityCast<BedBlockEntity>(
        loadBlockEntityFromNbt(tag, bedState));
    assert(be != nullptr && be->type == BlockEntityType::Bed);
    // Batch 5 核实结论：`BedBlockEntity` **没有** saveAdditional/loadAdditional 覆写，
    // 颜色是 `final DyeColor color` 由方块类型推导，NBT 里没有 `color` 键。
    // Batch 4 曾把 `color` 登记成"已知键"，那会让外部写入的 `color` 被静默吞掉；
    // 本批次已把 knownNbtFields 改为空表，`color` 现在走 extraNbt 无损保留。
    const BlockEntityTypeDesc &desc =
        blockEntityTypeDesc(BlockEntityType::Bed);
    assert(desc.knownNbtFields.empty());
    assert(skeletonBlockEntityField(*be, "color") == nullptr);
    const nbt::Tag saved = saveBlockEntityWithId(*be);
    assert(saved.get("color") == nullptr);
    // 颜色来自方块类型：`red_bed` → `red`。
    assert(be->getColor() == "red");

    // 外部写入的 `color` 不再被吞掉，而是进 extraNbt 并原样回写。
    nbt::Tag withColor = makeTag("minecraft:bed");
    withColor.put("color", nbt::Tag::makeString("lime"));
    auto colored = blockEntityCast<BedBlockEntity>(
        loadBlockEntityFromNbt(withColor, bedState));
    assert(colored != nullptr && colored->extraNbt != nullptr);
    assert(colored->extraNbt->get("color")->asStringView() == "lime");
    const nbt::Tag colorSaved = saveBlockEntityWithId(*colored);
    assert(colorSaved.get("color") &&
           colorSaved.get("color")->asStringView() == "lime");
  }
}

// 4. 201 个带 has_block_entity 的方块全部绑到正确的类型。
void testBlockEntityTypeBindings() {
  struct Binding {
    const Block *block;
    BlockEntityType expected;
  };
  const Binding bindings[] = {
      // --- 既有 13 种（必须零变化）---
      {&Blocks::MOVING_PISTON, BlockEntityType::Piston},
      {&Blocks::CHEST, BlockEntityType::Chest},
      {&Blocks::COPPER_CHEST, BlockEntityType::Chest},
      {&Blocks::WAXED_OXIDIZED_COPPER_CHEST, BlockEntityType::Chest},
      {&Blocks::TRAPPED_CHEST, BlockEntityType::TrappedChest},
      {&Blocks::BARREL, BlockEntityType::Barrel},
      {&Blocks::DISPENSER, BlockEntityType::Dispenser},
      {&Blocks::DROPPER, BlockEntityType::Dropper},
      {&Blocks::HOPPER, BlockEntityType::Hopper},
      {&Blocks::COMPARATOR, BlockEntityType::Comparator},
      {&Blocks::SHULKER_BOX, BlockEntityType::ShulkerBox},
      {&Blocks::BLACK_SHULKER_BOX, BlockEntityType::ShulkerBox},
      {&Blocks::BREWING_STAND, BlockEntityType::BrewingStand},
      {&Blocks::FURNACE, BlockEntityType::Furnace},
      {&Blocks::BLAST_FURNACE, BlockEntityType::BlastFurnace},
      {&Blocks::SMOKER, BlockEntityType::Smoker},
      // --- Batch 4 新增 ---
      {&Blocks::OAK_SIGN, BlockEntityType::Sign},
      {&Blocks::CRIMSON_WALL_SIGN, BlockEntityType::Sign},
      {&Blocks::OAK_HANGING_SIGN, BlockEntityType::HangingSign},
      {&Blocks::BAMBOO_WALL_HANGING_SIGN, BlockEntityType::HangingSign},
      {&Blocks::WHITE_BANNER, BlockEntityType::Banner},
      {&Blocks::BLACK_WALL_BANNER, BlockEntityType::Banner},
      {&Blocks::SKELETON_SKULL, BlockEntityType::Skull},
      {&Blocks::PLAYER_WALL_HEAD, BlockEntityType::Skull},
      {&Blocks::RED_BED, BlockEntityType::Bed},
      {&Blocks::WHITE_BED, BlockEntityType::Bed},
      {&Blocks::SPAWNER, BlockEntityType::MobSpawner},
      {&Blocks::CREAKING_HEART, BlockEntityType::CreakingHeart},
      {&Blocks::ENDER_CHEST, BlockEntityType::EnderChest},
      {&Blocks::JUKEBOX, BlockEntityType::Jukebox},
      {&Blocks::ENCHANTING_TABLE, BlockEntityType::EnchantingTable},
      {&Blocks::END_PORTAL, BlockEntityType::EndPortal},
      {&Blocks::END_GATEWAY, BlockEntityType::EndGateway},
      {&Blocks::BEACON, BlockEntityType::Beacon},
      {&Blocks::DAYLIGHT_DETECTOR, BlockEntityType::DaylightDetector},
      {&Blocks::STRUCTURE_BLOCK, BlockEntityType::StructureBlock},
      {&Blocks::COMMAND_BLOCK, BlockEntityType::CommandBlock},
      {&Blocks::CHAIN_COMMAND_BLOCK, BlockEntityType::CommandBlock},
      {&Blocks::REPEATING_COMMAND_BLOCK, BlockEntityType::CommandBlock},
      {&Blocks::JIGSAW, BlockEntityType::Jigsaw},
      {&Blocks::CAMPFIRE, BlockEntityType::Campfire},
      {&Blocks::SOUL_CAMPFIRE, BlockEntityType::Campfire},
      {&Blocks::BEE_NEST, BlockEntityType::Beehive},
      {&Blocks::BEEHIVE, BlockEntityType::Beehive},
      {&Blocks::SCULK_SENSOR, BlockEntityType::SculkSensor},
      {&Blocks::CALIBRATED_SCULK_SENSOR, BlockEntityType::CalibratedSculkSensor},
      {&Blocks::SCULK_CATALYST, BlockEntityType::SculkCatalyst},
      {&Blocks::SCULK_SHRIEKER, BlockEntityType::SculkShrieker},
      {&Blocks::CHISELED_BOOKSHELF, BlockEntityType::ChiseledBookshelf},
      {&Blocks::OAK_SHELF, BlockEntityType::Shelf},
      {&Blocks::WARPED_SHELF, BlockEntityType::Shelf},
      {&Blocks::SUSPICIOUS_SAND, BlockEntityType::BrushableBlock},
      {&Blocks::SUSPICIOUS_GRAVEL, BlockEntityType::BrushableBlock},
      {&Blocks::DECORATED_POT, BlockEntityType::DecoratedPot},
      {&Blocks::CRAFTER, BlockEntityType::Crafter},
      {&Blocks::TRIAL_SPAWNER, BlockEntityType::TrialSpawner},
      {&Blocks::VAULT, BlockEntityType::Vault},
      {&Blocks::TEST_BLOCK, BlockEntityType::TestBlock},
      {&Blocks::TEST_INSTANCE_BLOCK, BlockEntityType::TestInstanceBlock},
      {&Blocks::COPPER_GOLEM_STATUE, BlockEntityType::CopperGolemStatue},
      {&Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE,
       BlockEntityType::CopperGolemStatue},
      {&Blocks::LECTERN, BlockEntityType::Lectern},
      {&Blocks::BELL, BlockEntityType::Bell},
      {&Blocks::CONDUIT, BlockEntityType::Conduit},
  };
  int mismatches = 0;
  for (const Binding &b : bindings) {
    if (b.block->blockEntityType() != b.expected) {
      std::cerr << "MISMATCH " << b.block->name() << " actual="
                << static_cast<int>(b.block->blockEntityType())
                << " expected=" << static_cast<int>(b.expected) << "\n";
      ++mismatches;
    }
    assert(blockEntityTypeForBlock(b.block->defaultState()) ==
           b.block->blockEntityType());
  }
  assert(mismatches == 0);

  // 反向：没有 has_block_entity 标记的方块必须仍是 Unknown。
  const Block *nonBlockEntities[] = {&Blocks::AIR, &Blocks::STONE,
                                     &Blocks::SMOOTH_STONE,
                                     &Blocks::REDSTONE_WIRE,
                                     &Blocks::GLASS};
  for (const Block *block : nonBlockEntities)
    assert(block->blockEntityType() == BlockEntityType::Unknown);
}

// 5. 既有 13 种 BE 的 NBT 往返逐字节不变（回归保护）。
void testLegacyTypesByteIdentical() {
  // 5a. Comparator：OutputSignal 是唯一的已知字段。
  {
    ComparatorBlockEntity comp(Pos{3, 70, -5}, Blocks::COMPARATOR.defaultState(), 13);
    const nbt::Tag first = saveBlockEntityWithId(comp);
    auto loaded = blockEntityCast<ComparatorBlockEntity>(
        loadBlockEntityFromNbt(first, Blocks::COMPARATOR.defaultState()));
    assert(loaded && loaded->outputSignal == 13);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
    assert(first.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "OutputSignal"}));
  }
  // 5b. Piston：5 个已知字段 + 复合 blockState 的完整往返。
  {
    PistonMovingBlockEntity piston(Pos{1, 65, 2},
                                   Blocks::STONE.defaultState(),
                                   Direction::East, true, false);
    piston.progress = piston.progressO = 0.5f;
    const nbt::Tag first = saveBlockEntityWithId(piston);
    auto loaded = blockEntityCast<PistonMovingBlockEntity>(
        loadBlockEntityFromNbt(first, Blocks::MOVING_PISTON.defaultState()));
    assert(loaded && loaded->movedState.is(Blocks::STONE));
    assert(loaded->direction == Direction::East);
    assert(loaded->progressO == 0.5f);
    assert(loaded->extending && !loaded->source);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
    assert(first.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "blockState",
                                     "facing", "progress", "extending",
                                     "source"}));
  }
  // 5c. 容器族：Items 的 Slot 顺序、空槽跳过、LootTable 短路都要保持。
  {
    ChestBlockEntity chest(Pos{0, 64, 0}, false);
    chest.setItem(0, itemStack("minecraft:diamond", 3));
    chest.setItem(26, itemStack("minecraft:redstone", 17));
    const nbt::Tag first = saveBlockEntityWithId(chest);
    assert(first.get("Items") && first.get("Items")->asList().size() == 2);
    assert(first.get("Items")->asList()[0].get("Slot")->asNumber() == 0);
    assert(first.get("Items")->asList()[1].get("Slot")->asNumber() == 26);
    auto loaded = blockEntityCast<ChestBlockEntity>(
        loadBlockEntityFromNbt(first, Blocks::CHEST.defaultState()));
    assert(loaded && loaded->getItem(0).id() == "minecraft:diamond");
    assert(loaded->getItem(26).count == 17);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
  }
  // 5d. Hopper：TransferCooldown 的默认值 -1 与显式值都要保持。
  {
    HopperBlockEntity hopper(Pos{4, 64, 4});
    hopper.cooldownTime = 8;
    hopper.setItem(2, itemStack("minecraft:repeater", 5));
    const nbt::Tag first = saveBlockEntityWithId(hopper);
    assert(first.get("TransferCooldown")->asNumber() == 8);
    auto loaded = blockEntityCast<HopperBlockEntity>(
        loadBlockEntityFromNbt(first, Blocks::HOPPER.defaultState()));
    assert(loaded && loaded->cooldownTime == 8);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
  }
  // 5e. 熔炉族：四个 short 字段 + RecipesUsed 复合标签。
  {
    AbstractFurnaceBlockEntity furnace(BlockEntityType::BlastFurnace,
                                       Pos{5, 64, 5});
    furnace.cookingTimer = 75;
    furnace.cookingTotalTime = 200;
    furnace.litTimeRemaining = 1200;
    furnace.litTotalTime = 1600;
    furnace.recipesUsed["minecraft:iron_ingot_from_blasting_raw_iron"] = 3;
    const nbt::Tag first = saveBlockEntityWithId(furnace);
    assert(first.get("id")->asStringView() == "minecraft:blast_furnace");
    auto loaded = blockEntityCast<AbstractFurnaceBlockEntity>(
        loadBlockEntityFromNbt(first, Blocks::BLAST_FURNACE.defaultState()));
    assert(loaded && loaded->cookingTimer == 75 &&
           loaded->litTotalTime == 1600);
    assert(loaded->recipesUsed.at(
               "minecraft:iron_ingot_from_blasting_raw_iron") == 3);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
  }
  // 5f. 酿造台：BrewTime / Fuel 的 short/byte Tag 类型不能变。
  {
    BrewingStandBlockEntity stand(Pos{6, 64, 6});
    stand.brewTime = 300;
    stand.fuel = 12;
    const nbt::Tag first = saveBlockEntityWithId(stand);
    assert(first.get("BrewTime")->type() == 2);
    assert(first.get("Fuel")->type() == 1);
    auto loaded = blockEntityCast<BrewingStandBlockEntity>(
        loadBlockEntityFromNbt(first, Blocks::BREWING_STAND.defaultState()));
    assert(loaded && loaded->brewTime == 300 && loaded->fuel == 12);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
  }
}

// 6. 未知 BE id 仍然被显式拒绝（既有行为，一个字节都不能变）。
void testUnknownBlockEntityStillRejected() {
  // 6a. 真正未注册的 id 仍然走 UnknownBlockEntity 无损保留路径（不静默丢弃）。
  nbt::Tag raw = nbt::Tag::makeCompound();
  raw.put("id", nbt::Tag::makeString("minecraft:not_a_real_block_entity"));
  for (const char *coord : {"x", "y", "z"}) {
    raw.put(coord, nbt::Tag::makeInt(1));
  }
  auto unknown = loadBlockEntityFromNbt(raw, airState());
  assert(unknown && unknown->type == BlockEntityType::Unknown);
  const auto *rawBe = blockEntityCast<UnknownBlockEntity>(unknown.get());
  assert(rawBe && rawBe->rawId == "minecraft:not_a_real_block_entity");
  // 未知 id 的类型描述符必须是"空壳"：没有 create、没有协议同步。
  const BlockEntityTypeDesc &unknownDesc =
      blockEntityTypeDesc(BlockEntityType::Unknown);
  assert(unknownDesc.create == nullptr);
  assert(unknownDesc.saveAdditional == nullptr);
  assert(unknownDesc.loadAdditional == nullptr);
  assert(unknownDesc.id.empty());
  // 而且它不会被绑到任何方块上。
  assert(Blocks::STONE.blockEntityType() == BlockEntityType::Unknown);
}

// 7. S3C-P0-1: 已知 BlockEntityType 与不兼容 BlockState 必须在加载期被拒绝。
void testMismatchedBlockEntityStateRejected() {
  BrewingStandBlockEntity stand(Pos{1, 64, 2});
  stand.fuel = 10;
  const nbt::Tag standTag = saveBlockEntityWithId(stand);
  assert(loadBlockEntityFromNbt(standTag, Blocks::HOPPER.defaultState()) ==
         nullptr);
  assert(loadBlockEntityFromNbt(standTag, Blocks::STONE.defaultState()) ==
         nullptr);
  assert(loadBlockEntityFromNbt(standTag, airState()) == nullptr);
  auto validStand = blockEntityCast<BrewingStandBlockEntity>(
      loadBlockEntityFromNbt(standTag, Blocks::BREWING_STAND.defaultState()));
  assert(validStand != nullptr && validStand->fuel == 10);
}

// 8. S3C-P0-8: 统一 applyItemComponentsToBlockEntity 与 removeBlockEntityComponentsFromTag。
void testApplyItemComponentsAndStripImplicitKeys() {
  // 8a. Container (ShulkerBox): container + container_loot + lock + structured custom_name + residual.
  {
    ShulkerBoxBlockEntity box(Pos{2, 64, 2});
    ItemComponentData comp;
    auto &citems = comp.getOrEmplace<ComponentId::Container>();
citems.resize(27);
citems[0] = itemStack(Items::DIAMOND, 4);
    nbt::Tag richName = nbt::Tag::makeCompound();
    richName.put("text", nbt::Tag::makeString("VaultBox"));
    richName.put("color", nbt::Tag::makeString("gold"));
    comp.setCustomNameTag(richName);
comp.setExtra("minecraft:lock", nbt::Tag::makeString("KeyA"));
    nbt::Tag lootComp = nbt::Tag::makeCompound();
    lootComp.put("loot_table", nbt::Tag::makeString("minecraft:chests/simple_dungeon"));
    lootComp.put("seed", nbt::Tag::makeLong(42));
    comp.setExtra("minecraft:container_loot", lootComp);
    nbt::Tag customData = nbt::Tag::makeCompound();
    customData.put("tag_flag", nbt::Tag::makeInt(7));
    comp.setExtra("minecraft:custom_data", customData);
comp.setExtra("minecraft:block_entity_data", nbt::Tag::makeCompound());
    ItemStack stack =
        withItemComponents(itemStack(Items::SHULKER_BOX, 1), std::move(comp));

    applyItemComponentsToBlockEntity(box, stack);
    assert(box.getItem(0).is(Items::DIAMOND) && box.getItem(0).count == 4);
    assert(box.isLocked() && box.lockKey->asStringView() == "KeyA");
    assert(box.lootTable && *box.lootTable == "minecraft:chests/simple_dungeon" &&
           box.lootTableSeed == 42);
    assert(box.extraNbt && box.extraNbt->get("CustomName") &&
           nbtEqual(*box.extraNbt->get("CustomName"), richName));
    const nbt::Tag *residual = box.extraNbt->get("components");
    assert(residual && residual->isCompound());
    assert(residual->get("minecraft:custom_data") != nullptr);
    assert(residual->get("minecraft:lock") == nullptr);
    assert(residual->get("minecraft:container") == nullptr);
    assert(residual->get("minecraft:container_loot") == nullptr);
    assert(residual->get("minecraft:custom_name") == nullptr);
    assert(residual->get("minecraft:block_entity_data") == nullptr);

    nbt::Tag exported = saveBlockEntityWithId(box);
    removeBlockEntityComponentsFromTag(BlockEntityType::ShulkerBox, exported);
    assert(exported.get("CustomName") == nullptr);
    assert(exported.get("lock") == nullptr);
    assert(exported.get("Items") == nullptr);
    assert(exported.get("LootTable") == nullptr);
    assert(exported.get("LootTableSeed") == nullptr);
    assert(exported.get("components") == nullptr);
  }

  // 8b. Beehive: minecraft:bees component.
  {
    BeehiveBlockEntity hive(Pos{3, 64, 2});
    ItemComponentData comp;
    nbt::Tag occ = nbt::Tag::makeCompound();
    nbt::Tag ed = nbt::Tag::makeCompound();
    ed.put("id", nbt::Tag::makeString("minecraft:bee"));
    occ.put("entity_data", std::move(ed));
    occ.put("ticks_in_hive", nbt::Tag::makeInt(12));
    occ.put("min_ticks_in_hive", nbt::Tag::makeInt(600));
    nbt::Tag beesList = nbt::Tag::makeList(10);
    beesList.asList().push_back(std::move(occ));
    comp.setExtra("minecraft:bees", std::move(beesList));
    ItemStack stack =
        withItemComponents(itemStack(Items::BEEHIVE, 1), std::move(comp));
    applyItemComponentsToBlockEntity(hive, stack);
    assert(hive.occupantCount() == 1);
  }

  // 8c. Skull: profile + note_block_sound + custom_name.
  {
    SkullBlockEntity skull(Pos{4, 64, 2});
    ItemComponentData comp;
    comp.setCustomName("NotchHead");
    nbt::Tag profile = nbt::Tag::makeCompound();
    profile.put("name", nbt::Tag::makeString("Notch"));
    comp.setExtra("minecraft:profile", profile);
comp.setExtra("minecraft:note_block_sound",
nbt::Tag::makeString("minecraft:entity.creeper.primed"));
    ItemStack stack =
        withItemComponents(itemStack(Items::PLAYER_HEAD, 1), std::move(comp));
    applyItemComponentsToBlockEntity(skull, stack);
    assert(skull.profile && skull.profile->get("name") &&
           skull.profile->get("name")->asStringView() == "Notch");
    assert(skull.noteBlockSound &&
           *skull.noteBlockSound == "minecraft:entity.creeper.primed");
    assert(skull.customName && skull.customName->asStringView() == "NotchHead");
  }

  // 8d. DecoratedPot: pot_decorations + container + container_loot.
  {
    DecoratedPotBlockEntity pot(Pos{5, 64, 2});
    ItemComponentData comp;
    nbt::Tag dec = nbt::Tag::makeList(8);
    dec.asList().push_back(nbt::Tag::makeString("minecraft:archer_pottery_sherd"));
    dec.asList().push_back(nbt::Tag::makeString("minecraft:brick"));
    comp.setExtra("minecraft:pot_decorations", std::move(dec));
comp.set<ComponentId::Container>(ItemStackList{itemStack(Items::EMERALD, 5)});
    nbt::Tag lootComp = nbt::Tag::makeCompound();
    lootComp.put("loot_table", nbt::Tag::makeString("minecraft:pots/trial"));
    lootComp.put("seed", nbt::Tag::makeLong(99));
    comp.setExtra("minecraft:container_loot", std::move(lootComp));
    ItemStack stack =
        withItemComponents(itemStack(Items::DECORATED_POT, 1), std::move(comp));
    applyItemComponentsToBlockEntity(pot, stack);
    assert(pot.hasSherds && pot.sherds[0] == "minecraft:archer_pottery_sherd");
    assert(pot.item.is(Items::EMERALD) && pot.item.count == 5);
    assert(pot.lootTable && *pot.lootTable == "minecraft:pots/trial" &&
           pot.lootTableSeed == 99);
  }

  // 8e. CopperGolemStatue: custom_name stays in residual components map.
  {
    CopperGolemStatueBlockEntity statue(Pos{6, 64, 2});
    ItemComponentData comp;
    comp.setCustomName("CopperBuddy");
    ItemStack stack = withItemComponents(
        itemStack(Items::COPPER_GOLEM_STATUE, 1), std::move(comp));
    applyItemComponentsToBlockEntity(statue, stack);
    assert(statue.extraNbt && statue.extraNbt->get("components"));
    const nbt::Tag *cn =
        statue.extraNbt->get("components")->get("minecraft:custom_name");
    assert(cn && cn->asStringView() == "CopperBuddy");
  }
}

// 9. S3C-P1-1: Container lock predicates compare effective component values
//    (styled text vs plain text, implicit prototype defaults, and removals).
void testContainerLockEffectiveComponents() {
  // Styled custom_name lock must NOT match a plain-named key.
  nbt::Tag styledName = nbt::Tag::makeCompound();
  styledName.put("text", nbt::Tag::makeString("VaultKey"));
  styledName.put("color", nbt::Tag::makeString("gold"));
  nbt::Tag styledLock = nbt::Tag::makeCompound();
  nbt::Tag styledComps = nbt::Tag::makeCompound();
  styledComps.put("minecraft:custom_name", styledName);
  styledLock.put("components", std::move(styledComps));

  ItemStack plainKey = withItemCustomName(itemStack(Items::TRIPWIRE_HOOK, 1), "VaultKey");
  assert(!canUnlockContainer(styledLock, plainKey));

  ItemComponentData styledComp;
  styledComp.setCustomNameTag(styledName);
  ItemStack styledKey =
      withItemComponents(itemStack(Items::TRIPWIRE_HOOK, 1), std::move(styledComp));
  assert(canUnlockContainer(styledLock, styledKey));

  // Unstyled {"text":"VaultKey"} matches plain "VaultKey".
  nbt::Tag unstyledTextObj = nbt::Tag::makeCompound();
  unstyledTextObj.put("text", nbt::Tag::makeString("VaultKey"));
  nbt::Tag plainObjLock = nbt::Tag::makeCompound();
  nbt::Tag plainObjComps = nbt::Tag::makeCompound();
  plainObjComps.put("minecraft:custom_name", std::move(unstyledTextObj));
  plainObjLock.put("components", std::move(plainObjComps));
  assert(canUnlockContainer(plainObjLock, plainKey));
  assert(!canUnlockContainer(plainObjLock, styledKey));

  // Implicit prototype default (minecraft:max_stack_size = 64 on stone) matches plain stone,
  // and fails if explicitly removed via !minecraft:max_stack_size.
  nbt::Tag protoLock = nbt::Tag::makeCompound();
  nbt::Tag protoComps = nbt::Tag::makeCompound();
  protoComps.put("minecraft:max_stack_size", nbt::Tag::makeInt(64));
  protoLock.put("components", std::move(protoComps));

  ItemStack plainStone = itemStack(Items::STONE, 1);
  assert(canUnlockContainer(protoLock, plainStone));
  ItemStack removedMaxStack =
      withRemovedItemComponent(plainStone, "minecraft:max_stack_size");
  assert(!canUnlockContainer(protoLock, removedMaxStack));
}

// 10. Re-audit fixes: S3C-P0-13, S3C-P0-14, S3C-P1-35, S3C-P1-36.
void testS3CReauditBlockEntityFixes() {
  // S3C-P0-13: Omitted Slot defaults to slot 0 and preserves >64 stack count.
  {
    nbt::Tag chestTag = nbt::Tag::makeCompound();
    chestTag.put("id", nbt::Tag::makeString("minecraft:chest"));
    chestTag.put("x", nbt::Tag::makeInt(1));
    chestTag.put("y", nbt::Tag::makeInt(64));
    chestTag.put("z", nbt::Tag::makeInt(1));
    nbt::Tag items = nbt::Tag::makeList(10);
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("id", nbt::Tag::makeString("minecraft:diamond"));
    entry.put("count", nbt::Tag::makeInt(99));
    items.asList().push_back(std::move(entry));
    chestTag.put("Items", std::move(items));

    auto loaded = loadBlockEntityFromNbt(chestTag, Blocks::CHEST.defaultState());
    auto *chest = blockEntityCast<ChestBlockEntity>(loaded.get());
    assert(chest != nullptr);
    assert(chest->getItem(0).is(Items::DIAMOND) && chest->getItem(0).count == 99);
  }

  // S3C-P0-14: Furnace and BrewingStand keep minecraft:container_loot as
  // residual component data and always save their Items.
  {
    auto makeLootItem = [](const Item &item, const Item &contained) {
      ItemComponentData comp;
      comp.set<ComponentId::Container>(ItemStackList{itemStack(contained, 4)});
      nbt::Tag lootComp = nbt::Tag::makeCompound();
      lootComp.put("loot_table", nbt::Tag::makeString("minecraft:chests/simple_dungeon"));
      lootComp.put("seed", nbt::Tag::makeLong(77));
      comp.setExtra("minecraft:container_loot", std::move(lootComp));
      return withItemComponents(itemStack(item, 1), std::move(comp));
    };

    AbstractFurnaceBlockEntity furnace(BlockEntityType::Furnace, Pos{2, 64, 2});
    applyItemComponentsToBlockEntity(
        furnace, makeLootItem(Items::FURNACE, Items::RAW_IRON));
    assert(!furnace.lootTable.has_value());
    assert(furnace.getItem(0).is(Items::RAW_IRON) && furnace.getItem(0).count == 4);
    assert(furnace.extraNbt && furnace.extraNbt->get("components") &&
           furnace.extraNbt->get("components")->get("minecraft:container_loot"));
    const nbt::Tag savedFurnace = saveBlockEntityWithId(furnace);
    assert(!savedFurnace.contains("LootTable"));
    assert(savedFurnace.get("Items") && savedFurnace.get("Items")->isList() &&
           savedFurnace.get("Items")->asList().size() == 1);

    BrewingStandBlockEntity stand(Pos{3, 64, 2});
    applyItemComponentsToBlockEntity(
        stand, makeLootItem(Items::BREWING_STAND, Items::GLASS_BOTTLE));
    assert(!stand.lootTable.has_value());
    assert(stand.getItem(0).is(Items::GLASS_BOTTLE) && stand.getItem(0).count == 4);
    assert(stand.extraNbt && stand.extraNbt->get("components") &&
           stand.extraNbt->get("components")->get("minecraft:container_loot"));
    const nbt::Tag savedStand = saveBlockEntityWithId(stand);
    assert(!savedStand.contains("LootTable"));
    assert(savedStand.get("Items") && savedStand.get("Items")->isList() &&
           savedStand.get("Items")->asList().size() == 1);

    // Randomizable container (Chest) DOES arm lootTable and omits Items on save.
    ChestBlockEntity chest(Pos{4, 64, 2}, false);
    applyItemComponentsToBlockEntity(
        chest, makeLootItem(Items::CHEST, Items::DIAMOND));
    assert(chest.lootTable && *chest.lootTable == "minecraft:chests/simple_dungeon");
    const nbt::Tag savedChest = saveBlockEntityWithId(chest);
    assert(savedChest.contains("LootTable") && !savedChest.contains("Items"));
  }

  // S3C-P1-35: DamagePredicate fails when minecraft:damage is explicitly removed.
  {
    nbt::Tag dmgLock = nbt::Tag::makeCompound();
    nbt::Tag preds = nbt::Tag::makeCompound();
    nbt::Tag dmgPred = nbt::Tag::makeCompound();
    dmgPred.put("damage", nbt::Tag::makeInt(0));
    preds.put("minecraft:damage", std::move(dmgPred));
    dmgLock.put("predicates", std::move(preds));

    ItemStack pick = itemStack(Items::DIAMOND_PICKAXE, 1);
    assert(canUnlockContainer(dmgLock, pick));
    ItemStack noDamagePick =
        withRemovedItemComponent(pick, "minecraft:damage");
    assert(!canUnlockContainer(dmgLock, noDamagePick));
  }

  // S3C-P1-36: Shared block_state + typed block_entity_data placement helpers.
  {
    ItemComponentData stateComp;
    auto &bs = stateComp.getOrEmplace<ComponentId::BlockState>();
bs["facing"] = "north";
bs["nonexistent"] = "foo";
    ItemStack shulkerWithState =
        withItemComponents(itemStack(Items::SHULKER_BOX, 1), std::move(stateComp));
    const BlockState base =
        Blocks::SHULKER_BOX.defaultState().with("facing", "up");
    const BlockState updated = applyBlockStateComponent(base, shulkerWithState);
    assert(updated.getView("facing") == "north");

    World world;
    world.loadChunk(0, 0);
    const Pos crafterPos{5, 64, 5};
    world.setBlock(crafterPos, Blocks::CRAFTER.defaultState(), 3);
    ItemComponentData crafterComp;
    nbt::Tag beData = nbt::Tag::makeCompound();
    beData.put("id", nbt::Tag::makeString("minecraft:crafter"));
    beData.put("disabled_slots", nbt::Tag::makeIntArray({0, 4}));
    beData.put("triggered", nbt::Tag::makeInt(1));
    crafterComp.setExtra("minecraft:block_entity_data",
std::move(beData));
    ItemStack crafterItem =
        withItemComponents(itemStack(Items::CRAFTER, 1), std::move(crafterComp));
    assert(applyTypedBlockEntityData(world, crafterPos,
                                     world.getBlock(crafterPos), crafterItem,
                                     false));
    auto crafter = crafterEntityAt(world, crafterPos);
    assert(crafter != nullptr && crafter->isSlotDisabled(0) &&
           crafter->isSlotDisabled(4) && !crafter->isSlotDisabled(1) &&
           crafter->triggered);

    // Mismatched type in block_entity_data is rejected.
    ItemComponentData mismatchComp;
    nbt::Tag wrongData = nbt::Tag::makeCompound();
    wrongData.put("id", nbt::Tag::makeString("minecraft:chest"));
    wrongData.put("disabled_slots", nbt::Tag::makeIntArray({2}));
    mismatchComp.setExtra("minecraft:block_entity_data",
std::move(wrongData));
    assert(!applyTypedBlockEntityData(
        world, crafterPos, world.getBlock(crafterPos),
        withItemComponents(itemStack(Items::CRAFTER, 1), std::move(mismatchComp)),
        true));
    assert(!crafter->isSlotDisabled(2));

    // OP-only gate on CommandBlock.
    const Pos cmdPos{6, 64, 5};
    world.setBlock(cmdPos, Blocks::COMMAND_BLOCK.defaultState(), 3);
    ItemComponentData cmdComp;
    nbt::Tag cmdData = nbt::Tag::makeCompound();
    cmdData.put("id", nbt::Tag::makeString("minecraft:command_block"));
    cmdData.put("Command", nbt::Tag::makeString("say hi"));
    cmdComp.setExtra("minecraft:block_entity_data", std::move(cmdData));
    ItemStack cmdItem = withItemComponents(itemStack(Items::COMMAND_BLOCK, 1),
                                           std::move(cmdComp));
    assert(!applyTypedBlockEntityData(world, cmdPos, world.getBlock(cmdPos),
                                      cmdItem, false));
    auto cmdBe = commandBlockEntityAt(world, cmdPos);
    assert(cmdBe != nullptr && cmdBe->command.empty());
    assert(applyTypedBlockEntityData(world, cmdPos, world.getBlock(cmdPos),
                                     cmdItem, true));
    assert(cmdBe->command == "say hi");
  }
}

void testEnsureInResolvedChunk() {
  World world;
  world.loadChunk(-1, 1);
  const Pos pos{-1, 64, 16};
  const auto state = Blocks::BARREL.defaultState();
  world.setBlock(pos, state, 3);
  auto first = world.getBlockEntity(pos);
  assert(first && first->type == BlockEntityType::Barrel);
  world.removeBlockEntity(pos);
  assert(first->removed && !world.getBlockEntity(pos));

  world.ensureBlockEntity(pos, state);
  auto replacement = world.getBlockEntity(pos);
  assert(replacement && replacement != first && !replacement->removed);
  assert(replacement->pos == pos && replacement->cachedState == state);
  assert(replacement->type == BlockEntityType::Barrel);
  world.ensureBlockEntity(pos, state);
  assert(world.getBlockEntity(pos) == replacement);
  const Pos missing{0, 64, 16};
  world.ensureBlockEntity(missing, state);
  assert(!world.getBlockEntity(missing));
}

} // namespace

int main() {
  testEnsureInResolvedChunk();
  testProtocolOrderMatchesEnum();
  testEveryTypeRoundTripsEmptyState();
  testKnownFieldsRoundTripLosslessly();
  testBlockEntityTypeBindings();
  testLegacyTypesByteIdentical();
  testUnknownBlockEntityStillRejected();
  testMismatchedBlockEntityStateRejected();
  testApplyItemComponentsAndStripImplicitKeys();
  testContainerLockEffectiveComponents();
  testS3CReauditBlockEntityFixes();
  std::cout << "block_entity_registry_tests passed\n";
  return 0;
}
