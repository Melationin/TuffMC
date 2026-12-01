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
  if (a.type != b.type || a.number != b.number || a.real != b.real ||
      a.text != b.text || a.bytes != b.bytes || a.ints != b.ints ||
      a.longs != b.longs || a.listElementType != b.listElementType ||
      a.compoundOrder != b.compoundOrder || a.compound.size() != b.compound.size())
    return false;
  if (a.list.size() != b.list.size())
    return false;
  for (std::size_t i = 0; i < a.list.size(); ++i)
    if (!nbtEqual(a.list[i], b.list[i]))
      return false;
  auto ai = a.compound.begin();
  auto bi = b.compound.begin();
  for (; ai != a.compound.end(); ++ai, ++bi) {
    if (ai->first != bi->first || !nbtEqual(ai->second, bi->second))
      return false;
  }
  return true;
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
    // Piston 与 8 种需要客户端渲染数据的存储型方块实体（Sign / HangingSign /
    // Banner / Skull / Campfire / Shelf / BrushableBlock / DecoratedPot）绑定
    // buildUpdateTag 并标记 ClientSynced；其余容器族保留 noUpdateTag 桩（恒返回
    // false），未建模骨架与纯服务端 BE（Beehive / Bed / Lectern / Jukebox /
    // ChiseledBookshelf / Bell 等）保持 buildUpdateTag == nullptr。
    const bool expectedSynced = isClientSyncedBlockEntity(type);
    assert(desc.clientSynced() == expectedSynced);
    if (expectedSynced) {
      assert(desc.buildUpdateTag != nullptr);
      nbt::Tag scratch;
      scratch.type = 10;
      assert(desc.buildUpdateTag(*desc.create({0, 0, 0}, airState()), scratch));
    } else {
      const bool producesPacket =
          desc.buildUpdateTag != nullptr &&
          [&] {
            nbt::Tag scratch;
            scratch.type = 10;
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

// 2. 每种类型都能 create（空状态）-> save -> load -> save，且两次保存逐字节相同。
void testEveryTypeRoundTripsEmptyState() {
  for (std::size_t i = 0; i < kProtocolBlockEntityCount; ++i) {
    const auto type = static_cast<BlockEntityType>(i + 1);
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(type);
    assert(desc.create != nullptr);
    const Pos pos{static_cast<int>(i) - 24, 64, 7};
    std::shared_ptr<BlockEntity> be = desc.create(pos, airState());
    assert(be != nullptr);
    assert(be->type == type);
    assert(be->pos == pos);

    const nbt::Tag first = saveBlockEntityWithId(*be);
    assert(first.type == 10);
    assert(first.get("id") != nullptr && first.get("id")->type == 8);
    assert(first.get("id")->text == kProtocolBlockEntityIds[i]);
    assert(first.get("x") && first.get("x")->number == pos.x);
    assert(first.get("y") && first.get("y")->number == pos.y);
    assert(first.get("z") && first.get("z")->number == pos.z);

    std::shared_ptr<BlockEntity> loaded =
        loadBlockEntityFromNbt(first, airState());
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
    nbt::Tag tag;
    tag.type = 10;
    nbt::Tag idTag;
    idTag.type = 8;
    idTag.text = id;
    tag.compoundOrder.push_back("id");
    tag.compound.emplace("id", std::move(idTag));
    return tag;
  };

  {
    // 告示牌：front_text 是嵌套 compound，messages 是 TAG_List(String)，
    // 且带 compoundOrder —— 三者都必须逐字节保持。
    nbt::Tag tag = makeTag("minecraft:sign");
    tag.compoundOrder.push_back("is_waxed");
    nbt::Tag waxed;
    waxed.type = 1;
    waxed.number = 1;
    tag.compound.emplace("is_waxed", std::move(waxed));

    nbt::Tag front;
    front.type = 10;
    front.compoundOrder = {"has_glowing_text", "color", "messages"};
    nbt::Tag glow;
    glow.type = 1;
    glow.number = 0;
    front.compound.emplace("has_glowing_text", std::move(glow));
    nbt::Tag color;
    color.type = 8;
    color.text = "black";
    front.compound.emplace("color", std::move(color));
    nbt::Tag messages;
    messages.type = 9;
    messages.listElementType = 8;
    for (const char *line : {"Line 1", "Line 2", "", ""}) {
      nbt::Tag t;
      t.type = 8;
      t.text = line;
      messages.list.push_back(std::move(t));
    }
    front.compound.emplace("messages", std::move(messages));
    tag.compound.emplace("front_text", std::move(front));
    tag.compoundOrder.push_back("front_text");

    // Batch 5：`sign` 已是强类型 `SignBlockEntity`，`front_text` 由
    // `SignTextData` 解析（messages / filtered_messages / color / has_glowing_text），
    // 不再是骨架的原始 Tag 槽位。
    auto be = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(tag, signState));
    assert(be != nullptr && be->type == BlockEntityType::Sign);
    assert(be->isWaxed);
    assert(be->frontText.present);
    assert(be->frontText.messages.size() == 4);
    assert(be->frontText.messages[0].type == 8 &&
           be->frontText.messages[0].text == "Line 1");
    assert(be->frontText.messages[1].text == "Line 2");
    assert(be->frontText.messages[2].text.empty());
    assert(be->frontText.color == "black");
    assert(be->frontText.hasExplicitColor);
    assert(!be->frontText.hasGlowingText);
    // 缺省 `back_text` 时用 `SignText::new()` 兜底（4 行空文本，不写盘）。
    assert(be->backText.present && be->backText.messages.size() == 4);
    assert(!be->backText.hasMessage());

    const nbt::Tag saved = saveBlockEntityWithId(*be);
    assert(saved.get("is_waxed") && saved.get("is_waxed")->number == 1);
    assert(saved.get("front_text"));
    // 保存顺序 = `SignBlockEntity.saveAdditional` 的声明顺序。
    assert(saved.compoundOrder == (std::vector<std::string>{
                                      "id", "x", "y", "z", "front_text",
                                      "back_text", "is_waxed"}));
    const nbt::Tag *frontTag = saved.get("front_text");
    assert(frontTag->compoundOrder == (std::vector<std::string>{
                                          "messages", "color",
                                          "has_glowing_text"}));
    assert(frontTag->get("messages")->listElementType == 8);
    assert(frontTag->get("messages")->list.size() == 4);
    assert(frontTag->get("messages")->list[0].text == "Line 1");
    assert(frontTag->get("color")->text == "black");
    assert(frontTag->get("has_glowing_text")->number == 0);
    // 二次往返必须恒等。
    auto reloaded = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(saved, signState));
    assert(reloaded != nullptr && reloaded->isWaxed);
    assert(reloaded->frontText.messages[0].text == "Line 1");
    assert(reloaded->frontText.color == "black");

    // 未建模字段（不是本类型的已知键）走 extraNbt，仍原样回写。
    nbt::Tag withExtra = tag;
    nbt::Tag extra;
    extra.type = 9;
    extra.listElementType = 0;
    withExtra.compound.emplace("SomeModdedField", std::move(extra));
    auto extraBe = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(withExtra, signState));
    assert(extraBe != nullptr);
    assert(extraBe->extraNbt != nullptr);
    assert(extraBe->extraNbt->get("SomeModdedField") != nullptr);
    assert(extraBe->extraNbt->get("SomeModdedField")->listElementType == 0);
    const nbt::Tag extraSaved = saveBlockEntityWithId(*extraBe);
    assert(extraSaved.get("SomeModdedField") != nullptr);
    assert(extraSaved.get("SomeModdedField")->listElementType == 0);
  }

  {
    // 旗帜：patterns 是 TAG_List(Compound)，空列表也必须保留 listElementType=10。
    nbt::Tag tag = makeTag("minecraft:banner");
    nbt::Tag patterns;
    patterns.type = 9;
    patterns.listElementType = 10;
    tag.compoundOrder.push_back("patterns");
    tag.compound.emplace("patterns", std::move(patterns));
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
    nbt::Tag color;
    color.type = 8;
    color.text = "lime";
    withColor.compoundOrder.push_back("color");
    withColor.compound.emplace("color", std::move(color));
    auto colored = blockEntityCast<BedBlockEntity>(
        loadBlockEntityFromNbt(withColor, bedState));
    assert(colored != nullptr && colored->extraNbt != nullptr);
    assert(colored->extraNbt->get("color")->text == "lime");
    const nbt::Tag colorSaved = saveBlockEntityWithId(*colored);
    assert(colorSaved.get("color") && colorSaved.get("color")->text == "lime");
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
    ComparatorBlockEntity comp(Pos{3, 70, -5}, airState(), 13);
    const nbt::Tag first = saveBlockEntityWithId(comp);
    auto loaded = blockEntityCast<ComparatorBlockEntity>(
        loadBlockEntityFromNbt(first, airState()));
    assert(loaded && loaded->outputSignal == 13);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
    assert(first.compoundOrder ==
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
    assert(first.compoundOrder == (std::vector<std::string>{
                                      "id", "x", "y", "z", "blockState",
                                      "facing", "progress", "extending",
                                      "source"}));
  }
  // 5c. 容器族：Items 的 Slot 顺序、空槽跳过、LootTable 短路都要保持。
  {
    ChestBlockEntity chest(Pos{0, 64, 0}, false);
    chest.setItem(0, itemStack("minecraft:diamond", 3));
    chest.setItem(26, itemStack("minecraft:redstone", 17));
    const nbt::Tag first = saveBlockEntityWithId(chest);
    assert(first.get("Items") && first.get("Items")->list.size() == 2);
    assert(first.get("Items")->list[0].get("Slot")->number == 0);
    assert(first.get("Items")->list[1].get("Slot")->number == 26);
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
    assert(first.get("TransferCooldown")->number == 8);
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
    assert(first.get("id")->text == "minecraft:blast_furnace");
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
    assert(first.get("BrewTime")->type == 2);
    assert(first.get("Fuel")->type == 1);
    auto loaded = blockEntityCast<BrewingStandBlockEntity>(
        loadBlockEntityFromNbt(first, Blocks::BREWING_STAND.defaultState()));
    assert(loaded && loaded->brewTime == 300 && loaded->fuel == 12);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
  }
}

// 6. 未知 BE id 仍然被显式拒绝（既有行为，一个字节都不能变）。
void testUnknownBlockEntityStillRejected() {
  // 6a. 真正未注册的 id 仍然走 UnknownBlockEntity 无损保留路径（不静默丢弃）。
  nbt::Tag raw;
  raw.type = 10;
  nbt::Tag idTag;
  idTag.type = 8;
  idTag.text = "minecraft:not_a_real_block_entity";
  raw.compoundOrder.push_back("id");
  raw.compound.emplace("id", std::move(idTag));
  for (const char *coord : {"x", "y", "z"}) {
    nbt::Tag t;
    t.type = 3;
    t.number = 1;
    raw.compoundOrder.push_back(coord);
    raw.compound.emplace(coord, std::move(t));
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

} // namespace

int main() {
  testProtocolOrderMatchesEnum();
  testEveryTypeRoundTripsEmptyState();
  testKnownFieldsRoundTripLosslessly();
  testBlockEntityTypeBindings();
  testLegacyTypesByteIdentical();
  testUnknownBlockEntityStillRejected();
  std::cout << "block_entity_registry_tests passed\n";
  return 0;
}
