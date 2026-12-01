#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace tuff;

// Batch 5：「纯存储型」方块实体（13 种）的行为断言。
//
// 覆盖四类：
//   1. NBT 往返：逐条对照 Java 的 saveAdditional / loadAdditional（键名、Tag 类型、
//      写入条件、键序）。
//   2. 交互：useItemOn / useWithoutItem（告示牌涂蜡/染色/发光、讲台放书、
//      唱片机放取唱片、雕纹书架放取书、书架交换、饰纹陶罐存取）。
//   3. 掉落与移除：preRemoveSideEffects（营火食物、唱片机唱片、讲台书、陶罐内容物、
//      书架/雕纹书架的书）。
//   4. 模拟输出与刻：讲台/唱片机/雕纹书架/陶罐的比较器信号、营火冷却、唱片播放推进。
namespace {

ItemStack makeDisc(std::string_view itemId, std::string_view songId) {
  ItemStack disc = itemStack(itemId, 1);
  auto components = disc.components
                        ? std::make_shared<ItemComponentData>(*disc.components)
                        : std::make_shared<ItemComponentData>();
  nbt::Tag song;
  song.type = 8;
  song.text = std::string(songId);
  components->extraComponents["minecraft:jukebox_playable"] = std::move(song);
  disc.components = components;
  return disc;
}

ItemStack makeBook(std::string_view itemId, std::string_view contentComponent,
                   int pages) {
  ItemStack book = itemStack(itemId, 1);
  auto components = book.components
                        ? std::make_shared<ItemComponentData>(*book.components)
                        : std::make_shared<ItemComponentData>();
  nbt::Tag content;
  content.type = 10;
  nbt::Tag pagesTag;
  pagesTag.type = 9;
  pagesTag.listElementType = 8;
  for (int i = 0; i < pages; ++i) {
    nbt::Tag page;
    page.type = 8;
    page.text = "page " + std::to_string(i);
    pagesTag.list.push_back(std::move(page));
  }
  content.compoundOrder.push_back("pages");
  content.compound.emplace("pages", std::move(pagesTag));
  components->extraComponents[std::string(contentComponent)] = std::move(content);
  book.components = components;
  return book;
}

nbt::Tag makeTag(std::string_view id) {
  nbt::Tag tag;
  tag.type = 10;
  nbt::Tag idTag;
  idTag.type = 8;
  idTag.text = std::string(id);
  tag.compoundOrder.push_back("id");
  tag.compound.emplace("id", std::move(idTag));
  return tag;
}

// 重新读入一个刚保存的 BE，验证「读入 → 写回 → 再读入」恒等。
template <class T>
std::shared_ptr<T> reload(const BlockEntity &be, const BlockState &state) {
  return blockEntityCast<T>(loadBlockEntityFromNbt(saveBlockEntityWithId(be), state));
}

// ===========================================================================
// 1. 告示牌：SignText 编解码 + 涂蜡 / 染色 / 发光
// ===========================================================================
void testSignTextRoundTrip() {
  const BlockState signState = Blocks::OAK_SIGN.defaultState();

  // --- 默认构造：4 行空文本 + black + 不发光（对应 new SignText()） ---
  {
    auto sign = std::make_shared<SignBlockEntity>(BlockEntityType::Sign, Pos{1, 64, 1},
                                                  signState);
    assert(sign->frontText.present && sign->backText.present);
    assert(!sign->frontText.hasMessage());
    const nbt::Tag saved = saveBlockEntityWithId(*sign);
    // `SignBlockEntity.saveAdditional` 无条件写出三键。
    assert(saved.compoundOrder ==
           (std::vector<std::string>{"id", "x", "y", "z", "front_text",
                                     "back_text", "is_waxed"}));
    const nbt::Tag *front = saved.get("front_text");
    assert(front && front->compoundOrder ==
                        (std::vector<std::string>{"messages", "color",
                                                  "has_glowing_text"}));
    assert(front->get("messages")->list.size() == 4);
    assert(front->get("messages")->listElementType == 8);
    assert(front->get("color")->text == "black");
    assert(front->get("has_glowing_text")->number == 0);
    assert(saved.get("is_waxed")->number == 0);

    auto again = reload<SignBlockEntity>(*sign, signState);
    assert(again && !again->frontText.hasMessage());
  }

  // --- 完整往返：颜色 / 发光 / 蜡封 / 4 行文本 ---
  {
    auto sign = std::make_shared<SignBlockEntity>(BlockEntityType::Sign, Pos{2, 64, 2},
                                                  signState);
    sign->frontText.setLiteralMessages(
        {"Hello", "Sign", "", "Line 4"});
    sign->frontText.color = "red";
    sign->frontText.hasExplicitColor = true;
    sign->frontText.hasGlowingText = true;
    sign->frontText.hasExplicitGlowing = true;
    sign->backText.setLiteralMessages({"Back", "", "", ""});
    sign->isWaxed = true;

    auto again = reload<SignBlockEntity>(*sign, signState);
    assert(again);
    assert(again->isWaxed);
    assert(again->frontText.color == "red");
    assert(again->frontText.hasGlowingText);
    assert(again->frontText.messages[0].text == "Hello");
    assert(again->frontText.messages[3].text == "Line 4");
    assert(again->backText.messages[0].text == "Back");
    assert(!again->backText.hasGlowingText);
  }

  // --- 复合标签 Component（带样式）：保持原样，且列表元素类型统一为 10 ---
  {
    nbt::Tag tag = makeTag("minecraft:sign");
    nbt::Tag front;
    front.type = 10;
    nbt::Tag messages;
    messages.type = 9;
    messages.listElementType = 10;
    for (int i = 0; i < 4; ++i) {
      nbt::Tag line;
      line.type = 10;
      nbt::Tag text;
      text.type = 8;
      text.text = i == 0 ? "Styled" : "";
      line.compoundOrder.push_back("text");
      line.compound.emplace("text", std::move(text));
      messages.list.push_back(std::move(line));
    }
    front.compoundOrder.push_back("messages");
    front.compound.emplace("messages", std::move(messages));
    tag.compoundOrder.push_back("front_text");
    tag.compound.emplace("front_text", std::move(front));

    auto sign = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(tag, signState));
    assert(sign && sign->frontText.hasMessage());
    const nbt::Tag saved = saveBlockEntityWithId(*sign);
    assert(saved.get("front_text")->get("messages")->listElementType == 10);
    assert(saved.get("front_text")->get("messages")->list.size() == 4);
  }

  // --- messages 长度不是 4：整棵保留（原版会丢弃该 BE，我们选择不丢数据） ---
  {
    nbt::Tag tag = makeTag("minecraft:sign");
    nbt::Tag front;
    front.type = 10;
    nbt::Tag messages;
    messages.type = 9;
    messages.listElementType = 8;
    for (const char *line : {"only two", "lines"}) {
      nbt::Tag t;
      t.type = 8;
      t.text = line;
      messages.list.push_back(std::move(t));
    }
    front.compoundOrder.push_back("messages");
    front.compound.emplace("messages", std::move(messages));
    tag.compoundOrder.push_back("front_text");
    tag.compound.emplace("front_text", std::move(front));

    auto sign = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(tag, signState));
    assert(sign && sign->frontText.rawFallback);
    const nbt::Tag saved = saveBlockEntityWithId(*sign);
    assert(saved.get("front_text")->get("messages")->list.size() == 2);
  }

  // --- HangingSign 与 Sign 共用同一实现 ---
  {
    const BlockState hanging =
        Blocks::OAK_HANGING_SIGN.defaultState();
    nbt::Tag tag = makeTag("minecraft:hanging_sign");
    auto be = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(tag, hanging));
    assert(be && be->type == BlockEntityType::HangingSign);
    assert(be->frontText.present);
  }
}

void testSignInteraction() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 4};
  world.setBlock(pos, Blocks::OAK_SIGN.defaultState(), 3);
  auto sign = world.getBlockEntity<SignBlockEntity>(pos);
  assert(sign != nullptr); // AutoEnsureOnPlace 打开后放置即建 BE

  auto makeCtx = [&](const Item &item, float yaw) {
    BlockUseContext ctx;
    ctx.playerYaw = yaw;
    ctx.clickedFace = Direction::Up;
    ItemStack stack(item, 1);
    static ItemStack held;
    held = stack;
    ctx.heldItem = &held;
    return ctx;
  };

  // --- canApplyToSign 默认要求该面有文字：空告示牌上蜜脾无效 ---
  {
    BlockUseContext ctx = makeCtx(Items::HONEYCOMB, 0.0f);
    ItemStack held = itemStack("minecraft:honeycomb", 1);
    ctx.heldItem = &held;
    assert(!world.getBlock(pos).block().useItemOn(world, pos, world.getBlock(pos),
                                                  ctx));
    assert(!sign->isWaxed);
  }

  // --- 写上文字后：蜜脾 → 涂蜡 ---
  sign->frontText.setLiteralMessages({"Front", "", "", ""});
  sign->backText.setLiteralMessages({"Back", "", "", ""});
  {
    ItemStack held = itemStack("minecraft:honeycomb", 1);
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f; // 正对正面
    ctx.heldItem = &held;
    assert(world.getBlock(pos).block().useItemOn(world, pos, world.getBlock(pos),
                                                 ctx));
    assert(sign->isWaxed);
  }

  // --- 已蜡封：任何涂敷器都不再生效 ---
  {
    ItemStack held = itemStack("minecraft:red_dye", 1);
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    ctx.heldItem = &held;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(sign->frontText.color == "black");
  }

  // --- 换一块新告示牌：染料 / 发光墨囊 / 墨囊 ---
  const Pos pos2{6, 64, 4};
  world.setBlock(pos2, Blocks::OAK_SIGN.defaultState(), 3);
  auto sign2 = world.getBlockEntity<SignBlockEntity>(pos2);
  assert(sign2 != nullptr);
  sign2->frontText.setLiteralMessages({"Hello", "", "", ""});
  sign2->backText.setLiteralMessages({"Hello", "", "", ""});

  {
    ItemStack held = itemStack("minecraft:red_dye", 1);
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    ctx.heldItem = &held;
    assert(world.getBlock(pos2).block().useItemOn(
        world, pos2, world.getBlock(pos2), ctx));
    assert(sign2->frontText.color == "red");
  }
  {
    ItemStack held = itemStack("minecraft:glow_ink_sac", 1);
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    ctx.heldItem = &held;
    assert(world.getBlock(pos2).block().useItemOn(
        world, pos2, world.getBlock(pos2), ctx));
    assert(sign2->frontText.hasGlowingText);
  }
  {
    ItemStack held = itemStack("minecraft:ink_sac", 1);
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    ctx.heldItem = &held;
    assert(world.getBlock(pos2).block().useItemOn(
        world, pos2, world.getBlock(pos2), ctx));
    assert(!sign2->frontText.hasGlowingText);
  }
  // --- 同色再涂：`SignText.setColor` 返回同一对象 → tryApplyToSign 返回 false，
  //     因此方块交互返回 false（物品不被消耗）。---
  {
    ItemStack held = itemStack("minecraft:red_dye", 1);
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    ctx.heldItem = &held;
    assert(!world.getBlock(pos2).block().useItemOn(
        world, pos2, world.getBlock(pos2), ctx));
  }

  // --- 蜡封的告示牌拒绝编辑（useWithoutItem 返回 true 但不改状态） ---
  {
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    const BlockState before = world.getBlock(pos);
    assert(world.getBlock(pos).block().useWithoutItem(world, pos, before, ctx));
    assert(world.getBlock(pos) == before);
    assert(sign->isWaxed);
  }
}

// ===========================================================================
// 2. 旗帜 / 头颅 / 床：NBT 往返
// ===========================================================================
void testBannerSkullBedRoundTrip() {
  const BlockState bannerState = Blocks::WHITE_BANNER.defaultState();

  // --- 旗帜：patterns 为空时不写键（对应 if (!patterns.equals(EMPTY))） ---
  {
    auto banner = std::make_shared<BannerBlockEntity>(Pos{1, 64, 1}, bannerState);
    assert(banner->getPatterns().empty());
    const nbt::Tag saved = saveBlockEntityWithId(*banner);
    assert(saved.get("patterns") == nullptr);
    assert(saved.get("CustomName") == nullptr);
  }

  // --- 旗帜：有图层 → TAG_List(Compound) 的 {pattern, color} ---
  {
    auto banner = std::make_shared<BannerBlockEntity>(Pos{2, 64, 2}, bannerState);
    banner->setPatterns({
        {"minecraft:base", "white"},
        {"minecraft:border", "red"},
    });
    nbt::Tag name;
    name.type = 8;
    name.text = "My Banner";
    banner->customName = name;
    auto again = reload<BannerBlockEntity>(*banner, bannerState);
    assert(again);
    assert(again->getPatterns().size() == 2);
    assert(again->getPatterns()[0].patternId == "minecraft:base");
    assert(again->getPatterns()[1].color == "red");
    assert(again->customName && again->customName->text == "My Banner");
  }

  // --- 旗帜：非法 patterns 形状整棵保留 ---
  {
    nbt::Tag tag = makeTag("minecraft:banner");
    nbt::Tag patterns;
    patterns.type = 9;
    patterns.listElementType = 8; // 错的元素类型（应为 10）
    nbt::Tag patternEntry;
    patternEntry.type = 8;
    patternEntry.text = "minecraft:base";
    patterns.list.push_back(std::move(patternEntry));
    tag.compoundOrder.push_back("patterns");
    tag.compound.emplace("patterns", std::move(patterns));
    auto banner = blockEntityCast<BannerBlockEntity>(
        loadBlockEntityFromNbt(tag, bannerState));
    assert(banner && banner->rawPatterns);
    const nbt::Tag saved = saveBlockEntityWithId(*banner);
    assert(saved.get("patterns")->listElementType == 8);
  }

  // --- 头颅：三键都是 storeNullable ---
  {
    const BlockState skullState = Blocks::SKELETON_SKULL.defaultState();
    auto skull = std::make_shared<SkullBlockEntity>(Pos{3, 64, 3}, skullState);
    assert(skull->getOwnerProfile() == nullptr);
    const nbt::Tag emptySaved = saveBlockEntityWithId(*skull);
    assert(emptySaved.get("profile") == nullptr);
    assert(emptySaved.get("note_block_sound") == nullptr);
    assert(emptySaved.get("custom_name") == nullptr);

    nbt::Tag profile;
    profile.type = 10;
    nbt::Tag name;
    name.type = 8;
    name.text = "Notch";
    profile.compoundOrder.push_back("name");
    profile.compound.emplace("name", std::move(name));
    skull->profile = profile;
    skull->noteBlockSound = "minecraft:block.note_block.imitate.zombie";
    nbt::Tag customName;
    customName.type = 8;
    customName.text = "Trophy";
    skull->customName = customName;

    auto again = reload<SkullBlockEntity>(*skull, skullState);
    assert(again);
    assert(again->getOwnerProfile() != nullptr);
    assert(again->getOwnerProfile()->get("name")->text == "Notch");
    assert(again->getNoteBlockSound() &&
           *again->getNoteBlockSound() ==
               "minecraft:block.note_block.imitate.zombie");
    assert(again->customName && again->customName->text == "Trophy");
  }

  // --- 床：没有 saveAdditional，NBT 里没有 color ---
  {
    const BlockState bedState = Blocks::RED_BED.defaultState();
    auto bed = std::make_shared<BedBlockEntity>(Pos{4, 64, 4}, bedState);
    assert(bed->getColor() == "red");
    const nbt::Tag saved = saveBlockEntityWithId(*bed);
    assert(saved.compoundOrder == (std::vector<std::string>{"id", "x", "y", "z"}));
    assert(saved.get("color") == nullptr);
    // 颜色跟着方块类型走，不依赖任何持久字段。
    auto bed2 = std::make_shared<BedBlockEntity>(Pos{5, 64, 5},
                                                 Blocks::LIME_BED.defaultState());
    assert(bed2->getColor() == "lime");
    // 白床也是 "white"，不是 "red"：确认不是硬编码。
    auto bed3 = std::make_shared<BedBlockEntity>(Pos{6, 64, 6},
                                                 Blocks::WHITE_BED.defaultState());
    assert(bed3->getColor() == "white");
  }
}

// ===========================================================================
// 3. 营火：NBT + 冷却刻 + 掉落
// ===========================================================================
void testCampfireBehaviour() {
  const BlockState campfireState = Blocks::CAMPFIRE.defaultState();

  // --- NBT：Items + CookingTimes + CookingTotalTimes（两个 IntArray） ---
  {
    auto campfire =
        std::make_shared<CampfireBlockEntity>(Pos{1, 64, 1}, campfireState);
    campfire->items[0] = itemStack("minecraft:potato", 1);
    campfire->items[2] = itemStack("minecraft:beef", 1);
    campfire->cookingProgress = {0, 0, 120, 0};
    campfire->cookingTime = {600, 0, 600, 0};
    const nbt::Tag saved = saveBlockEntityWithId(*campfire);
    assert(saved.compoundOrder ==
           (std::vector<std::string>{"id", "x", "y", "z", "Items",
                                     "CookingTimes", "CookingTotalTimes"}));
    assert(saved.get("Items")->list.size() == 2);
    assert(saved.get("Items")->listElementType == 10);
    assert(saved.get("CookingTimes")->type == 11);
    assert(saved.get("CookingTimes")->ints.size() == 4);
    assert(saved.get("CookingTimes")->ints[2] == 120);
    assert(saved.get("CookingTotalTimes")->ints[0] == 600);

    auto again = reload<CampfireBlockEntity>(*campfire, campfireState);
    assert(again);
    assert(again->items[0].id() == "minecraft:potato");
    assert(again->items[1].empty());
    assert(again->items[2].id() == "minecraft:beef");
    assert(again->cookingProgress[2] == 120);
    assert(again->cookingTime[0] == 600);
  }

  // --- 空营火：Items 仍写出（saveAllItems(..., true)），两个数组也总是写出 ---
  {
    auto campfire =
        std::make_shared<CampfireBlockEntity>(Pos{2, 64, 2}, campfireState);
    const nbt::Tag saved = saveBlockEntityWithId(*campfire);
    assert(saved.get("Items") != nullptr);
    assert(saved.get("Items")->list.empty());
    assert(saved.get("Items")->listElementType == 10);
    assert(saved.get("CookingTimes")->ints.size() == 4);
  }

  // --- cooldownTick：Mth.clamp(progress - 2, 0, cookingTime) ---
  {
    auto campfire =
        std::make_shared<CampfireBlockEntity>(Pos{3, 64, 3}, campfireState);
    campfire->cookingProgress = {10, 1, 300, 0};
    campfire->cookingTime = {600, 600, 200, 0};
    assert(campfire->cooldownTick());
    // slot0: 8, slot1: max(0, -1)=0, slot2: clamp(298, 0, 200)=200, slot3 未变。
    assert(campfire->cookingProgress[0] == 8);
    assert(campfire->cookingProgress[1] == 0);
    assert(campfire->cookingProgress[2] == 200);
    assert(campfire->cookingProgress[3] == 0);
    // 全部归零后再调用不再报告变化。
    campfire->cookingProgress = {0, 0, 0, 0};
    assert(!campfire->cooldownTick());
  }

  // --- preRemoveSideEffects：拆掉营火掉落 4 格食物 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 4};
    world.setBlock(pos, campfireState, 3);
    auto campfire = world.getBlockEntity<CampfireBlockEntity>(pos);
    assert(campfire != nullptr);
    campfire->items[0] = itemStack("minecraft:potato", 1);
    campfire->items[1] = itemStack("minecraft:beef", 2);
    // 换成空气 → 触发 preRemoveSideEffects(dropItems=true)。
    world.setBlock(pos, airState(), 3);
    int dropped = 0;
    for (const auto &entry : world.log) {
      if (entry.kind == "entity_spawn" && entry.detail.starts_with("minecraft:item:"))
        ++dropped;
    }
    assert(dropped >= 2);
    assert(campfire->items[0].empty() && campfire->items[1].empty());
  }

  // --- 不掉落路径（flags & 256）：内容物被清空但不产生物品实体 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{5, 64, 5};
    world.setBlock(pos, campfireState, 3);
    auto campfire = world.getBlockEntity<CampfireBlockEntity>(pos);
    assert(campfire != nullptr);
    campfire->items[0] = itemStack("minecraft:potato", 1);
    // `LevelChunk.setBlockState` 的 `UPDATE_SUPPRESS_DROPS = 256` 是 **flags** 位，
    // 不是 `setBlock` 的 `limit` 参数，因此要并进 flags 里传。
    world.setBlock(pos, airState(), 3 | 256);
    assert(campfire->items[0].empty());
    for (const auto &entry : world.log) {
      assert(!(entry.kind == "entity_spawn" &&
               entry.detail.starts_with("minecraft:item:")));
    }
  }
}

// ===========================================================================
// 4. 蜂巢：NBT 往返（bees / flower_pos）
// ===========================================================================
void testBeehiveRoundTrip() {
  const BlockState hiveState = Blocks::BEEHIVE.defaultState();

  // --- 空蜂巢：bees 始终写出（listOf 的空列表），flower_pos 不写 ---
  {
    auto hive = std::make_shared<BeehiveBlockEntity>(Pos{1, 64, 1}, hiveState);
    const nbt::Tag saved = saveBlockEntityWithId(*hive);
    assert(saved.compoundOrder ==
           (std::vector<std::string>{"id", "x", "y", "z", "bees"}));
    assert(saved.get("bees")->type == 9);
    assert(saved.get("bees")->listElementType == 10);
    assert(saved.get("bees")->list.empty());
    assert(saved.get("flower_pos") == nullptr);
  }

  // --- 有蜜蜂 + 花朵位置：flower_pos 是 IntArray[3] ---
  {
    auto hive = std::make_shared<BeehiveBlockEntity>(Pos{2, 64, 2}, hiveState);
    nbt::Tag occupant;
    occupant.type = 10;
    nbt::Tag entityData;
    entityData.type = 10;
    nbt::Tag id;
    id.type = 8;
    id.text = "minecraft:bee";
    entityData.compoundOrder.push_back("id");
    entityData.compound.emplace("id", std::move(id));
    occupant.compoundOrder = {"entity_data", "ticks_in_hive",
                              "min_ticks_in_hive"};
    occupant.compound.emplace("entity_data", std::move(entityData));
    nbt::Tag ticks;
    ticks.type = 3;
    ticks.number = 42;
    occupant.compound.emplace("ticks_in_hive", std::move(ticks));
    nbt::Tag minTicks;
    minTicks.type = 3;
    minTicks.number = 600;
    occupant.compound.emplace("min_ticks_in_hive", std::move(minTicks));
    hive->bees.push_back(std::move(occupant));
    hive->flowerPos = std::array<int, 3>{10, 64, 20};

    auto again = reload<BeehiveBlockEntity>(*hive, hiveState);
    assert(again);
    assert(again->occupantCount() == 1);
    assert(again->bees[0].get("entity_data")->get("id")->text == "minecraft:bee");
    assert(again->bees[0].get("ticks_in_hive")->number == 42);
    assert(again->flowerPos.has_value());
    assert((*again->flowerPos)[0] == 10);
    assert((*again->flowerPos)[1] == 64);
    assert((*again->flowerPos)[2] == 20);
    const nbt::Tag saved = saveBlockEntityWithId(*again);
    assert(saved.get("flower_pos")->type == 11);
    assert(saved.get("flower_pos")->ints.size() == 3);
  }
}

// ===========================================================================
// 5. 讲台：NBT + 放书 + 翻页 + 模拟输出 + 移除掉落
// ===========================================================================
void testLecternBehaviour() {
  const BlockState lecternState = Blocks::LECTERN.defaultState();

  // --- 空讲台：Book / Page 都不写 ---
  {
    auto lectern =
        std::make_shared<LecternBlockEntity>(Pos{1, 64, 1}, lecternState);
    assert(!lectern->hasBook());
    assert(lectern->pageCount() == 0);
    const nbt::Tag saved = saveBlockEntityWithId(*lectern);
    assert(saved.compoundOrder == (std::vector<std::string>{"id", "x", "y", "z"}));
    assert(saved.get("Book") == nullptr);
    assert(saved.get("Page") == nullptr);
    // 没有书时 `getRedstoneSignal()` 是 pageProgress(1.0) * 14 = 14（不含 +1）。
    assert(lectern->getRedstoneSignal() == 14);
  }

  // --- 有书：Book + Page 都写，pageCount 由 written_book_content.pages 推导 ---
  {
    auto lectern =
        std::make_shared<LecternBlockEntity>(Pos{2, 64, 2}, lecternState);
    lectern->setBook(
        makeBook("minecraft:written_book", "minecraft:written_book_content", 5));
    assert(lectern->hasBook());
    assert(lectern->pageCount() == 5);
    assert(lectern->page == 0);
    const nbt::Tag saved = saveBlockEntityWithId(*lectern);
    assert(saved.get("Book") != nullptr);
    assert(saved.get("Page") != nullptr);
    assert(saved.get("Page")->type == 3);
    assert(saved.get("Page")->number == 0);

    auto again = reload<LecternBlockEntity>(*lectern, lecternState);
    assert(again);
    assert(again->hasBook());
    assert(again->pageCount() == 5);
    assert(again->page == 0);
  }

  // --- writable_book_content 也认 ---
  {
    auto lectern =
        std::make_shared<LecternBlockEntity>(Pos{3, 64, 3}, lecternState);
    lectern->setBook(
        makeBook("minecraft:writable_book", "minecraft:writable_book_content", 3));
    assert(lectern->hasBook());
    assert(lectern->pageCount() == 3);
  }

  // --- getRedstoneSignal：floor(page / (pageCount-1) * 14) + 1 ---
  {
    auto lectern =
        std::make_shared<LecternBlockEntity>(Pos{4, 64, 4}, lecternState);
    lectern->setBook(
        makeBook("minecraft:written_book", "minecraft:written_book_content", 5));
    assert(lectern->getRedstoneSignal() == 1);            // page 0 → 1
    lectern->page = 2;                                    // 2/4 = 0.5 → 7 + 1
    assert(lectern->getRedstoneSignal() == 8);
    lectern->page = 4;                                    // 4/4 = 1.0 → 14 + 1
    assert(lectern->getRedstoneSignal() == 15);
  }

  // --- setPage 的 clamp 与"无变化返回 false" ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{5, 64, 5};
    world.setBlock(pos, lecternState, 3);
    auto lectern = world.getBlockEntity<LecternBlockEntity>(pos);
    assert(lectern != nullptr);
    lectern->setBook(
        makeBook("minecraft:written_book", "minecraft:written_book_content", 3));
    assert(!lectern->setPage(world, pos, 0));   // 已经是 0
    assert(lectern->setPage(world, pos, 1));
    assert(lectern->page == 1);
    // 越界向上 clamp 到 pageCount - 1 == 2。
    assert(lectern->setPage(world, pos, 99));
    assert(lectern->page == 2);
    // 越界向下 clamp 到 0。
    assert(lectern->setPage(world, pos, -5));
    assert(lectern->page == 0);
  }

  // --- Page 载入时 clamp 到 [0, pageCount-1] ---
  {
    nbt::Tag tag = makeTag("minecraft:lectern");
    nbt::Tag book = encodeItemStackField(
        makeBook("minecraft:written_book", "minecraft:written_book_content", 2));
    tag.compoundOrder.push_back("Book");
    tag.compound.emplace("Book", std::move(book));
    nbt::Tag page;
    page.type = 3;
    page.number = 99;
    tag.compoundOrder.push_back("Page");
    tag.compound.emplace("Page", std::move(page));
    auto lectern = blockEntityCast<LecternBlockEntity>(
        loadBlockEntityFromNbt(tag, lecternState));
    assert(lectern && lectern->page == 1);
  }

  // --- 模拟输出：无书 0，有书走 BE ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{6, 64, 6};
    world.setBlock(pos, lecternState, 3);
    assert(Blocks::LECTERN.hasAnalogOutputSignal());
    assert(Blocks::LECTERN.getAnalogOutputSignal(world, pos,
                                                 world.getBlock(pos),
                                                 Direction::North) == 0);
    auto lectern = world.getBlockEntity<LecternBlockEntity>(pos);
    assert(lectern != nullptr);
    lectern->setBook(
        makeBook("minecraft:written_book", "minecraft:written_book_content", 5));
    world.setBlock(pos, world.getBlock(pos).with(PropertyKind::HasBook,
                                                 std::uint8_t{1}),
                   3);
    assert(Blocks::LECTERN.getAnalogOutputSignal(world, pos,
                                                 world.getBlock(pos),
                                                 Direction::North) == 1);
    lectern->page = 4;
    assert(Blocks::LECTERN.getAnalogOutputSignal(world, pos,
                                                 world.getBlock(pos),
                                                 Direction::North) == 15);
  }

  // --- useItemOn：放书（lectern_books 标签） ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{7, 64, 7};
    world.setBlock(pos, lecternState, 3);
    auto lectern = world.getBlockEntity<LecternBlockEntity>(pos);
    assert(lectern != nullptr);
    // 非书物品：不处理。
    {
      ItemStack held = itemStack("minecraft:stone", 1);
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                    world.getBlock(pos), ctx));
      assert(!lectern->hasBook());
    }
    // 书：放上去，HAS_BOOK 置 true。
    {
      ItemStack held = makeBook("minecraft:written_book",
                                "minecraft:written_book_content", 4);
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                   world.getBlock(pos), ctx));
      assert(lectern->hasBook());
      assert(lectern->pageCount() == 4);
      assert(propertyValue(world.getBlock(pos), PropertyKind::HasBook, 0) == 1);
    }
    // 已有书：再放被拒绝。
    {
      ItemStack held = makeBook("minecraft:written_book",
                                "minecraft:written_book_content", 4);
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                    world.getBlock(pos), ctx));
    }
  }

  // --- preRemoveSideEffects：拆掉有书的讲台掉落书 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{8, 64, 8};
    world.setBlock(pos, Blocks::LECTERN.defaultState().with(
                            PropertyKind::HasBook, std::uint8_t{1}),
                   3);
    auto lectern = world.getBlockEntity<LecternBlockEntity>(pos);
    assert(lectern != nullptr);
    lectern->setBook(
        makeBook("minecraft:written_book", "minecraft:written_book_content", 2));
    world.setBlock(pos, airState(), 3);
    bool droppedBook = false;
    for (const auto &entry : world.log) {
      if (entry.kind == "entity_spawn" &&
          entry.detail == "minecraft:item:minecraft:written_book")
        droppedBook = true;
    }
    assert(droppedBook);
    assert(lectern->book.empty());
  }
}

// ===========================================================================
// 6. 唱片机：NBT + 放/取唱片 + 播放推进 + 比较器 + 移除掉落
// ===========================================================================
void testJukeboxBehaviour() {
  const BlockState jukeboxState = Blocks::JUKEBOX.defaultState();

  // --- 空唱片机：两键都不写 ---
  {
    auto jukebox =
        std::make_shared<JukeboxBlockEntity>(Pos{1, 64, 1}, jukeboxState);
    const nbt::Tag saved = saveBlockEntityWithId(*jukebox);
    assert(saved.compoundOrder == (std::vector<std::string>{"id", "x", "y", "z"}));
    assert(saved.get("RecordItem") == nullptr);
    assert(saved.get("ticks_since_song_started") == nullptr);
    assert(jukebox->getComparatorOutput() == 0);
    assert(!jukebox->isPlaying());
  }

  // --- 有唱片：RecordItem + ticks_since_song_started(Long) ---
  {
    auto jukebox =
        std::make_shared<JukeboxBlockEntity>(Pos{2, 64, 2}, jukeboxState);
    jukebox->item = makeDisc("minecraft:music_disc_cat", "minecraft:cat");
    // 先进入播放态：原版只有 `song != null` 时才写 `ticks_since_song_started`。
    jukebox->playSong();
    jukebox->ticksSinceSongStarted = 1234;
    const nbt::Tag saved = saveBlockEntityWithId(*jukebox);
    assert(saved.get("RecordItem") != nullptr);
    assert(saved.get("ticks_since_song_started") != nullptr);
    assert(saved.get("ticks_since_song_started")->type == 4);
    assert(saved.get("ticks_since_song_started")->number == 1234);

    auto again = reload<JukeboxBlockEntity>(*jukebox, jukeboxState);
    assert(again);
    assert(again->item.id() == "minecraft:music_disc_cat");
    assert(again->ticksSinceSongStarted == 1234);
    // `JukeboxSongs.CAT` 的 comparatorOutput == 2。
    assert(again->getComparatorOutput() == 2);
    assert(again->isPlaying());
  }

  // --- 已播完的 ticks 不再载入（对应 setSongWithoutPlaying 的 !hasFinished 门控） ---
  {
    nbt::Tag tag = makeTag("minecraft:jukebox");
    nbt::Tag record = encodeItemStackField(
        makeDisc("minecraft:music_disc_11", "minecraft:11"));
    tag.compoundOrder.push_back("RecordItem");
    tag.compound.emplace("RecordItem", std::move(record));
    nbt::Tag ticks;
    ticks.type = 4;
    // `minecraft:11` 长度 71 秒 → 1420 刻 + 20 = 1440 刻结束；这里给 999999。
    ticks.number = 999999;
    tag.compoundOrder.push_back("ticks_since_song_started");
    tag.compound.emplace("ticks_since_song_started", std::move(ticks));
    auto jukebox = blockEntityCast<JukeboxBlockEntity>(
        loadBlockEntityFromNbt(tag, jukeboxState));
    assert(jukebox);
    assert(jukebox->item.id() == "minecraft:music_disc_11");
    assert(jukebox->ticksSinceSongStarted == 0);
    assert(!jukebox->isPlaying());
  }

  // --- tickSong：逐刻推进，到 lengthInTicks + 20 时停下 ---
  {
    auto jukebox =
        std::make_shared<JukeboxBlockEntity>(Pos{3, 64, 3}, jukeboxState);
    jukebox->item = makeDisc("minecraft:music_disc_13", "minecraft:13");
    jukebox->playSong();
    // `minecraft:13` 长度 178 秒 → ceil(178*20) = 3560 刻 + 20 = 3580 刻结束。
    jukebox->ticksSinceSongStarted = 3578;
    assert(!jukebox->tickSong());
    assert(jukebox->ticksSinceSongStarted == 3579);
    assert(jukebox->isPlaying());
    // 3579 → 3580 仍只是推进（判完是否结束再 ++）。
    assert(!jukebox->tickSong());
    assert(jukebox->ticksSinceSongStarted == 3580);
    assert(jukebox->isPlaying());
    // 已到 3580（= lengthInTicks + 20）→ 停止（ticks 归零、song 置 null）并报告状态变化。
    assert(jukebox->tickSong());
    assert(jukebox->ticksSinceSongStarted == 0);
    assert(!jukebox->isPlaying());
    // song 已是 null：后续 tick 什么都不做（原版 `if (this.song != null)`）。
    assert(!jukebox->tickSong());
    assert(jukebox->ticksSinceSongStarted == 0);
  }

  // --- 放唱片：useItemOn ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 4};
    world.setBlock(pos, jukeboxState, 3);
    auto jukebox = world.getBlockEntity<JukeboxBlockEntity>(pos);
    assert(jukebox != nullptr);
    // 非唱片物品：不处理。
    {
      ItemStack held = itemStack("minecraft:stone", 1);
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(!world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
    }
    // 唱片：插入并置 HAS_RECORD。
    {
      ItemStack held = makeDisc("minecraft:music_disc_cat", "minecraft:cat");
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
      assert(jukebox->item.id() == "minecraft:music_disc_cat");
      assert(jukebox->ticksSinceSongStarted == 0);
      assert(propertyValue(world.getBlock(pos), PropertyKind::HasRecord, 0) == 1);
    }
    // 已有唱片：再放被拒绝。
    {
      ItemStack held = makeDisc("minecraft:music_disc_13", "minecraft:13");
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(!world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
      assert(jukebox->item.id() == "minecraft:music_disc_cat");
    }
    // 空手取唱片。
    {
      BlockUseContext ctx;
      const std::size_t before = world.log.size();
      assert(world.getBlock(pos).block().useWithoutItem(
          world, pos, world.getBlock(pos), ctx));
      assert(jukebox->item.empty());
      assert(propertyValue(world.getBlock(pos), PropertyKind::HasRecord, 0) == 0);
      bool droppedDisc = false;
      for (std::size_t i = before; i < world.log.size(); ++i) {
        if (world.log[i].kind == "entity_spawn" &&
            world.log[i].detail == "minecraft:item:minecraft:music_disc_cat")
          droppedDisc = true;
      }
      assert(droppedDisc);
    }
    // 已经空了：useWithoutItem 不处理。
    {
      BlockUseContext ctx;
      assert(!world.getBlock(pos).block().useWithoutItem(
          world, pos, world.getBlock(pos), ctx));
    }
  }

  // --- preRemoveSideEffects：拆掉唱片机掉唱片 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{5, 64, 5};
    world.setBlock(pos, jukeboxState, 3);
    auto jukebox = world.getBlockEntity<JukeboxBlockEntity>(pos);
    assert(jukebox != nullptr);
    jukebox->item = makeDisc("minecraft:music_disc_cat", "minecraft:cat");
    world.setBlock(pos, airState(), 3);
    bool dropped = false;
    for (const auto &entry : world.log) {
      if (entry.kind == "entity_spawn" &&
          entry.detail == "minecraft:item:minecraft:music_disc_cat")
        dropped = true;
    }
    assert(dropped);
    assert(jukebox->item.empty());
  }
}

// ===========================================================================
// 7. 饰纹陶罐：NBT + 存取 + 模拟输出 + 移除掉落
// ===========================================================================
void testDecoratedPotBehaviour() {
  const BlockState potState = Blocks::DECORATED_POT.defaultState();

  // --- 空陶罐：三键都不写 ---
  {
    auto pot = std::make_shared<DecoratedPotBlockEntity>(Pos{1, 64, 1}, potState);
    assert(pot->decorationsEmpty());
    const nbt::Tag saved = saveBlockEntityWithId(*pot);
    assert(saved.compoundOrder == (std::vector<std::string>{"id", "x", "y", "z"}));
    assert(saved.get("sherds") == nullptr);
    assert(saved.get("item") == nullptr);
    assert(pot->comparatorSignal() == 0);
  }

  // --- 陶片：sherds 是 TAG_List(String)，尾部 brick 折叠 ---
  {
    auto pot = std::make_shared<DecoratedPotBlockEntity>(Pos{2, 64, 2}, potState);
    pot->hasSherds = true;
    pot->sherds = {"minecraft:angler_pottery_sherd", "minecraft:brick",
                   "minecraft:brick", "minecraft:skull_pottery_sherd"};
    assert(!pot->decorationsEmpty());
    const nbt::Tag saved = saveBlockEntityWithId(*pot);
    assert(saved.get("sherds")->type == 9);
    assert(saved.get("sherds")->listElementType == 8);
    // 4 面都参与（最后一面非空），中间的 brick 也写出。
    assert(saved.get("sherds")->list.size() == 4);
    assert(saved.get("sherds")->list[0].text ==
           "minecraft:angler_pottery_sherd");
    assert(saved.get("sherds")->list[1].text == "minecraft:brick");
    assert(saved.get("sherds")->list[3].text ==
           "minecraft:skull_pottery_sherd");

    auto again = reload<DecoratedPotBlockEntity>(*pot, potState);
    assert(again);
    assert(again->hasSherds);
    assert(again->sherds[0] == "minecraft:angler_pottery_sherd");
    assert(again->sherds[3] == "minecraft:skull_pottery_sherd");
  }

  // --- 只有第一面：列表截断到 1（对应 ordered() 的尾部折叠） ---
  {
    auto pot = std::make_shared<DecoratedPotBlockEntity>(Pos{3, 64, 3}, potState);
    pot->hasSherds = true;
    pot->sherds = {"minecraft:angler_pottery_sherd", "", "", ""};
    const nbt::Tag saved = saveBlockEntityWithId(*pot);
    assert(saved.get("sherds")->list.size() == 1);
  }

  // --- 物品：item 键；比较器按 `getRedstoneSignalFromContainer` ---
  {
    auto pot = std::make_shared<DecoratedPotBlockEntity>(Pos{4, 64, 4}, potState);
    pot->item = itemStack("minecraft:stone", 32);
    const nbt::Tag saved = saveBlockEntityWithId(*pot);
    assert(saved.get("item") != nullptr);
    auto again = reload<DecoratedPotBlockEntity>(*pot, potState);
    assert(again);
    assert(again->item.id() == "minecraft:stone");
    assert(again->item.count == 32);
    // 32/64 = 0.5 → floor(7)+1 = 8。
    assert(again->comparatorSignal() == 8);
  }

  // --- 战利品表优先于 item（对应 trySaveLootTable 的短路） ---
  {
    auto pot = std::make_shared<DecoratedPotBlockEntity>(Pos{5, 64, 5}, potState);
    pot->item = itemStack("minecraft:stone", 1);
    pot->lootTable = "minecraft:pots/trial_chambers";
    pot->lootTableSeed = 7;
    const nbt::Tag saved = saveBlockEntityWithId(*pot);
    assert(saved.get("LootTable") != nullptr);
    assert(saved.get("LootTableSeed") != nullptr);
    assert(saved.get("item") == nullptr);
    auto again = reload<DecoratedPotBlockEntity>(*pot, potState);
    assert(again);
    assert(again->lootTable && *again->lootTable == "minecraft:pots/trial_chambers");
    assert(again->lootTableSeed == 7);
    assert(again->item.empty());
  }

  // --- 模拟输出：方块侧槽位 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{6, 64, 6};
    world.setBlock(pos, potState, 3);
    assert(Blocks::DECORATED_POT.hasAnalogOutputSignal());
    assert(Blocks::DECORATED_POT.getAnalogOutputSignal(world, pos,
                                                       world.getBlock(pos),
                                                       Direction::North) == 0);
    auto pot = world.getBlockEntity<DecoratedPotBlockEntity>(pos);
    assert(pot != nullptr);
    pot->item = itemStack("minecraft:stone", 64);
    // 64/64 = 1.0 → floor(14)+1 = 15。
    assert(Blocks::DECORATED_POT.getAnalogOutputSignal(world, pos,
                                                       world.getBlock(pos),
                                                       Direction::North) == 15);
  }

  // --- useItemOn：放入物品（同类同组件才能叠加） ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{7, 64, 7};
    world.setBlock(pos, potState, 3);
    auto pot = world.getBlockEntity<DecoratedPotBlockEntity>(pos);
    assert(pot != nullptr);
    {
      ItemStack held = itemStack("minecraft:stone", 5);
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
      assert(pot->item.count == 1);
    }
    {
      ItemStack held = itemStack("minecraft:stone", 5);
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
      assert(pot->item.count == 2);
    }
    // 不同物品：拒绝。
    {
      ItemStack held = itemStack("minecraft:dirt", 1);
      BlockUseContext ctx;
      ctx.heldItem = &held;
      assert(!world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
      assert(pot->item.id() == "minecraft:stone");
    }
  }

  // --- preRemoveSideEffects：拆掉陶罐掉内容物 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{8, 64, 8};
    world.setBlock(pos, potState, 3);
    auto pot = world.getBlockEntity<DecoratedPotBlockEntity>(pos);
    assert(pot != nullptr);
    pot->item = itemStack("minecraft:diamond", 1);
    world.setBlock(pos, airState(), 3);
    bool dropped = false;
    for (const auto &entry : world.log) {
      if (entry.kind == "entity_spawn" &&
          entry.detail == "minecraft:item:minecraft:diamond")
        dropped = true;
    }
    assert(dropped);
    assert(pot->item.empty());
  }
}

// ===========================================================================
// 8. 雕纹书架：NBT + 放/取书 + 槽位占用属性 + 模拟输出 + 移除掉落
// ===========================================================================
void testChiseledBookshelfBehaviour() {
  const BlockState shelfState = Blocks::CHISELED_BOOKSHELF.defaultState();

  // --- 空书架：Items 始终写出，last_interacted_slot 缺省 -1 ---
  {
    auto shelf = std::make_shared<ChiseledBookShelfBlockEntity>(
        Pos{1, 64, 1}, shelfState);
    assert(shelf->lastInteractedSlot == -1);
    assert(shelf->getRedstoneSignal() == 0);
    assert(shelf->occupiedCount() == 0);
    const nbt::Tag saved = saveBlockEntityWithId(*shelf);
    assert(saved.compoundOrder == (std::vector<std::string>{
                                      "id", "x", "y", "z", "Items",
                                      "last_interacted_slot"}));
    assert(saved.get("Items") != nullptr);
    assert(saved.get("Items")->list.empty());
    assert(saved.get("Items")->listElementType == 10);
    assert(saved.get("last_interacted_slot")->type == 3);
    assert(saved.get("last_interacted_slot")->number == -1);
  }

  // --- 6 格装满 + last_interacted_slot 往返 ---
  {
    auto shelf = std::make_shared<ChiseledBookShelfBlockEntity>(
        Pos{2, 64, 2}, shelfState);
    for (int i = 0; i < 6; ++i)
      shelf->items[static_cast<std::size_t>(i)] =
          itemStack("minecraft:book", 1);
    shelf->lastInteractedSlot = 4;
    assert(shelf->occupiedCount() == 6);
    assert(shelf->getRedstoneSignal() == 5);
    auto again = reload<ChiseledBookShelfBlockEntity>(*shelf, shelfState);
    assert(again);
    assert(again->occupiedCount() == 6);
    assert(again->lastInteractedSlot == 4);
    assert(again->getRedstoneSignal() == 5);
    assert(again->items[5].id() == "minecraft:book");
  }

  // --- 越界/空洞：只保留合法槽位 ---
  {
    auto shelf = std::make_shared<ChiseledBookShelfBlockEntity>(
        Pos{3, 64, 3}, shelfState);
    shelf->items[3] = itemStack("minecraft:book", 1);
    auto again = reload<ChiseledBookShelfBlockEntity>(*shelf, shelfState);
    assert(again);
    assert(again->occupiedCount() == 1);
    assert(again->items[3].id() == "minecraft:book");
    assert(again->items[0].empty());
  }

  // --- 交互：放书（bookshelf_books 标签）+ 槽位属性 + 取书 ---
  {
    World world;
    world.loadChunk(0, 0);
    // 朝南的书架：正面朝南，命中面必须是 South。
    const Pos pos{4, 64, 4};
    const BlockState state =
        shelfState.with("facing", "south");
    world.setBlock(pos, state, 3);
    auto shelf = world.getBlockEntity<ChiseledBookShelfBlockEntity>(pos);
    assert(shelf != nullptr);

    auto ctxFor = [](ItemStack &held, double hitX, double hitY) {
      BlockUseContext ctx;
      ctx.clickedFace = Direction::South;
      ctx.hitX = hitX;
      ctx.hitY = hitY;
      ctx.heldItem = &held;
      return ctx;
    };

    // 非书物品：不处理。
    {
      ItemStack held = itemStack("minecraft:stone", 1);
      BlockUseContext ctx = ctxFor(held, 0.1, 0.9);
      assert(!world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
    }
    // 书：放进槽位 0（South + hitX=0.1 → column 0；hitY=0.9 → row 0）。
    {
      ItemStack held = itemStack("minecraft:book", 1);
      BlockUseContext ctx = ctxFor(held, 0.1, 0.9);
      assert(world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
      assert(shelf->items[0].id() == "minecraft:book");
      assert(shelf->lastInteractedSlot == 0);
      assert(propertyValue(world.getBlock(pos), PropertyKind::Slot0Occupied,
                           0) == 1);
      assert(propertyValue(world.getBlock(pos), PropertyKind::Slot1Occupied,
                           0) == 0);
    }
    // 同一槽位已有书：再放被拒绝。
    {
      ItemStack held = itemStack("minecraft:book", 1);
      BlockUseContext ctx = ctxFor(held, 0.1, 0.9);
      assert(!world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
    }
    // 另一槽位：column 2 / row 1 → slot 2 + 1*3 = 5。
    {
      ItemStack held = itemStack("minecraft:book", 1);
      BlockUseContext ctx = ctxFor(held, 0.9, 0.1);
      assert(world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
      assert(shelf->items[5].id() == "minecraft:book");
      assert(shelf->lastInteractedSlot == 5);
      assert(propertyValue(world.getBlock(pos), PropertyKind::Slot5Occupied,
                           0) == 1);
    }
    // 空手取书：从槽位 0 取出。
    {
      BlockUseContext ctx;
      ctx.clickedFace = Direction::South;
      ctx.hitX = 0.1;
      ctx.hitY = 0.9;
      const std::size_t before = world.log.size();
      assert(world.getBlock(pos).block().useWithoutItem(
          world, pos, world.getBlock(pos), ctx));
      assert(shelf->items[0].empty());
      assert(shelf->lastInteractedSlot == 0);
      assert(propertyValue(world.getBlock(pos), PropertyKind::Slot0Occupied,
                           0) == 0);
      bool droppedBook = false;
      for (std::size_t i = before; i < world.log.size(); ++i) {
        if (world.log[i].kind == "entity_spawn" &&
            world.log[i].detail == "minecraft:item:minecraft:book")
          droppedBook = true;
      }
      assert(droppedBook);
    }
    // 空槽位取书：消耗交互但不做事。
    {
      BlockUseContext ctx;
      ctx.clickedFace = Direction::South;
      ctx.hitX = 0.1;
      ctx.hitY = 0.9;
      assert(world.getBlock(pos).block().useWithoutItem(
          world, pos, world.getBlock(pos), ctx));
    }
    // 命中面不是方块正面：不处理。
    {
      ItemStack held = itemStack("minecraft:book", 1);
      BlockUseContext ctx = ctxFor(held, 0.1, 0.9);
      ctx.clickedFace = Direction::North;
      assert(!world.getBlock(pos).block().useItemOn(
          world, pos, world.getBlock(pos), ctx));
    }
  }

  // --- 模拟输出：last_interacted_slot + 1 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{5, 64, 5};
    world.setBlock(pos, shelfState, 3);
    assert(Blocks::CHISELED_BOOKSHELF.hasAnalogOutputSignal());
    auto shelf = world.getBlockEntity<ChiseledBookShelfBlockEntity>(pos);
    assert(shelf != nullptr);
    assert(Blocks::CHISELED_BOOKSHELF.getAnalogOutputSignal(
               world, pos, world.getBlock(pos), Direction::North) == 0);
    shelf->lastInteractedSlot = 0;
    assert(Blocks::CHISELED_BOOKSHELF.getAnalogOutputSignal(
               world, pos, world.getBlock(pos), Direction::North) == 1);
    shelf->lastInteractedSlot = 5;
    assert(Blocks::CHISELED_BOOKSHELF.getAnalogOutputSignal(
               world, pos, world.getBlock(pos), Direction::North) == 6);
  }

  // --- preRemoveSideEffects：拆掉书架掉落 6 格书 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{6, 64, 6};
    world.setBlock(pos, shelfState, 3);
    auto shelf = world.getBlockEntity<ChiseledBookShelfBlockEntity>(pos);
    assert(shelf != nullptr);
    shelf->items[1] = itemStack("minecraft:book", 1);
    shelf->items[4] = itemStack("minecraft:writable_book", 1);
    world.setBlock(pos, airState(), 3);
    int dropped = 0;
    for (const auto &entry : world.log) {
      if (entry.kind == "entity_spawn" &&
          entry.detail.starts_with("minecraft:item:minecraft:"))
        ++dropped;
    }
    assert(dropped >= 2);
    assert(shelf->items[1].empty() && shelf->items[4].empty());
  }
}

// ===========================================================================
// 9. 书架：NBT + 交换 + 掉落
// ===========================================================================
void testShelfBehaviour() {
  const BlockState shelfState = Blocks::OAK_SHELF.defaultState();

  // --- 空书架：Items（始终写出）+ align_items_to_bottom（Byte） ---
  {
    auto shelf = std::make_shared<ShelfBlockEntity>(Pos{1, 64, 1}, shelfState);
    assert(!shelf->alignItemsToBottom);
    const nbt::Tag saved = saveBlockEntityWithId(*shelf);
    assert(saved.compoundOrder ==
           (std::vector<std::string>{"id", "x", "y", "z", "Items",
                                     "align_items_to_bottom"}));
    assert(saved.get("Items") != nullptr);
    assert(saved.get("Items")->list.empty());
    assert(saved.get("align_items_to_bottom")->type == 1);
    assert(saved.get("align_items_to_bottom")->number == 0);
  }

  // --- 3 格 + align_items_to_bottom 往返 ---
  {
    auto shelf = std::make_shared<ShelfBlockEntity>(Pos{2, 64, 2}, shelfState);
    shelf->items[0] = itemStack("minecraft:potion", 1);
    shelf->items[2] = itemStack("minecraft:flower_pot", 1);
    shelf->alignItemsToBottom = true;
    auto again = reload<ShelfBlockEntity>(*shelf, shelfState);
    assert(again);
    assert(again->alignItemsToBottom);
    assert(again->items[0].id() == "minecraft:potion");
    assert(again->items[1].empty());
    assert(again->items[2].id() == "minecraft:flower_pot");
  }

  // --- 交互：单格交换（未通电） ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{3, 64, 3};
    const BlockState state = shelfState.with("facing", "south");
    world.setBlock(pos, state, 3);
    auto shelf = world.getBlockEntity<ShelfBlockEntity>(pos);
    assert(shelf != nullptr);

    ItemStack held = itemStack("minecraft:stick", 8);
    BlockUseContext ctx;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1; // column 0, row 0 → slot 0
    ctx.hitY = 0.5;
    ctx.heldItem = &held;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    assert(shelf->items[0].id() == "minecraft:stick");
    // `getMaxStackSize() == 1`：只放 1 个。
    assert(shelf->items[0].count == 1);

    // 再交换：原来的木棍被丢出，换上新的物品。
    ItemStack held2 = itemStack("minecraft:apple", 1);
    BlockUseContext ctx2;
    ctx2.clickedFace = Direction::South;
    ctx2.hitX = 0.1;
    ctx2.hitY = 0.5;
    ctx2.heldItem = &held2;
    const std::size_t before = world.log.size();
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx2));
    assert(shelf->items[0].id() == "minecraft:apple");
    bool droppedStick = false;
    for (std::size_t i = before; i < world.log.size(); ++i) {
      if (world.log[i].kind == "entity_spawn" &&
          world.log[i].detail == "minecraft:item:minecraft:stick")
        droppedStick = true;
    }
    assert(droppedStick);
  }

  // --- 通电但未提供快捷栏回调时：返回 true 且不修改书架内容 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 4};
    const BlockState state =
        shelfState.with("facing", "south").with(PropertyKind::Powered,
                                                std::uint8_t{1});
    world.setBlock(pos, state, 3);
    auto shelf = world.getBlockEntity<ShelfBlockEntity>(pos);
    assert(shelf != nullptr);
    shelf->items[0] = itemStack("minecraft:apple", 1);
    ItemStack held = itemStack("minecraft:stick", 1);
    BlockUseContext ctx;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1;
    ctx.hitY = 0.5;
    ctx.heldItem = &held;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    assert(shelf->items[0].id() == "minecraft:apple");
  }

  // --- preRemoveSideEffects：拆掉书架掉落 3 格 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{5, 64, 5};
    world.setBlock(pos, shelfState, 3);
    auto shelf = world.getBlockEntity<ShelfBlockEntity>(pos);
    assert(shelf != nullptr);
    shelf->items[0] = itemStack("minecraft:potion", 1);
    shelf->items[2] = itemStack("minecraft:flower_pot", 1);
    world.setBlock(pos, airState(), 3);
    int dropped = 0;
    for (const auto &entry : world.log) {
      if (entry.kind == "entity_spawn" &&
          entry.detail.starts_with("minecraft:item:minecraft:"))
        ++dropped;
    }
    assert(dropped >= 2);
    assert(shelf->items[0].empty() && shelf->items[2].empty());
  }
}

// ===========================================================================
// 10. 可疑方块（刷子）：NBT 往返 + item_use 未就绪时交互返回 false
// ===========================================================================
void testBrushableBehaviour() {
  const BlockState sandState = Blocks::SUSPICIOUS_SAND.defaultState();

  // --- 空：item / hit_direction / LootTable 都不写 ---
  {
    auto brushable =
        std::make_shared<BrushableBlockEntity>(Pos{1, 64, 1}, sandState);
    const nbt::Tag saved = saveBlockEntityWithId(*brushable);
    assert(saved.compoundOrder == (std::vector<std::string>{"id", "x", "y", "z"}));
    assert(saved.get("item") == nullptr);
    assert(saved.get("hit_direction") == nullptr);
    assert(!brushable->hitDirection.has_value());
  }

  // --- item + hit_direction（LEGACY_ID_CODEC，TAG_Byte） ---
  {
    auto brushable =
        std::make_shared<BrushableBlockEntity>(Pos{2, 64, 2}, sandState);
    brushable->item = itemStack("minecraft:archer_pottery_sherd", 1);
    brushable->hitDirection = Direction::East;
    const nbt::Tag saved = saveBlockEntityWithId(*brushable);
    assert(saved.get("item") != nullptr);
    assert(saved.get("hit_direction")->type == 1);
    assert(saved.get("hit_direction")->number ==
           static_cast<std::int8_t>(Direction::East));
    auto again = reload<BrushableBlockEntity>(*brushable, sandState);
    assert(again);
    assert(again->item.id() == "minecraft:archer_pottery_sherd");
    assert(again->hitDirection.has_value());
    assert(*again->hitDirection == Direction::East);
  }

  // --- 战利品表优先于 item ---
  {
    auto brushable =
        std::make_shared<BrushableBlockEntity>(Pos{3, 64, 3}, sandState);
    brushable->item = itemStack("minecraft:emerald", 1);
    brushable->lootTable = "minecraft:archaeology/desert_pyramid";
    brushable->lootTableSeed = 42;
    const nbt::Tag saved = saveBlockEntityWithId(*brushable);
    assert(saved.get("LootTable") != nullptr);
    assert(saved.get("LootTableSeed") != nullptr);
    assert(saved.get("item") == nullptr);
    auto again = reload<BrushableBlockEntity>(*brushable, sandState);
    assert(again);
    assert(again->lootTable &&
           *again->lootTable == "minecraft:archaeology/desert_pyramid");
    assert(again->lootTableSeed == 42);
    assert(again->item.empty());
  }

  // --- 拆除：物品被丢弃而不是掉落（原版无 preRemoveSideEffects 覆写，
  //     且 BrushableBlockEntity 不是 Container） ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 4};
    world.setBlock(pos, sandState, 3);
    auto brushable = world.getBlockEntity<BrushableBlockEntity>(pos);
    assert(brushable != nullptr);
    brushable->item = itemStack("minecraft:emerald", 1);
    world.setBlock(pos, airState(), 3);
    assert(brushable->item.empty());
    for (const auto &entry : world.log) {
      assert(!(entry.kind == "entity_spawn" &&
               entry.detail == "minecraft:item:minecraft:emerald"));
    }
  }

  // --- 刷子交互：已接入 BrushableBlockEntity::brush 考古刷扫，非刷子物品仍返回 false ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{5, 64, 5};
    world.setBlock(pos, sandState, 3);
    ItemStack held = itemStack("minecraft:brush", 1);
    assert(held.item() && held.item()->behavior() == ItemBehaviorKind::Brush);
    BlockUseContext ctx;
    ctx.heldItem = &held;
    ctx.clickedFace = Direction::Up;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    auto be = brushableEntityAt(world, pos);
    assert(be && be->brushCount == 1);
    // 非刷子物品同样不处理。
    ItemStack stone = itemStack("minecraft:stone", 1);
    BlockUseContext ctx2;
    ctx2.heldItem = &stone;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx2));
  }
}

// ===========================================================================
// 11. 铜傀儡雕像：没有 BE 自有字段，姿态在方块属性里
// ===========================================================================
void testCopperGolemStatueBehaviour() {
  const BlockState statueState =
      Blocks::COPPER_GOLEM_STATUE.defaultState();
  auto statue = std::make_shared<CopperGolemStatueBlockEntity>(
      Pos{1, 64, 1}, statueState);
  const nbt::Tag saved = saveBlockEntityWithId(*statue);
  // `CopperGolemStatueBlockEntity` 没有任何 saveAdditional 覆写。
  assert(saved.compoundOrder == (std::vector<std::string>{"id", "x", "y", "z"}));
  // 姿态来自 `POSE` 方块属性，模拟输出是 `ordinal + 1`（Batch 1 已接线）。
  World world;
  world.loadChunk(0, 0);
  const Pos pos{1, 64, 1};
  world.setBlock(pos, statueState, 3);
  assert(Blocks::COPPER_GOLEM_STATUE.hasAnalogOutputSignal());
  assert(Blocks::COPPER_GOLEM_STATUE.getAnalogOutputSignal(
             world, pos, world.getBlock(pos), Direction::North) == 1);
  const BlockState sitting = statueState.with(PropertyKind::CopperGolemPose,
                                              std::uint8_t{1});
  world.setBlock(pos, sitting, 3);
  assert(Blocks::COPPER_GOLEM_STATUE.getAnalogOutputSignal(
             world, pos, world.getBlock(pos), Direction::North) == 2);
}

// ===========================================================================
// 12. AutoEnsureOnPlace：放置即建 BE、类型正确、可跨读取存活
// ===========================================================================
void testAutoEnsureOnPlace() {
  World world;
  world.loadChunk(0, 0);

  struct Case {
    const Block *block;
    BlockEntityType expected;
  };
  const Case cases[] = {
      {&Blocks::OAK_SIGN, BlockEntityType::Sign},
      {&Blocks::CRIMSON_WALL_SIGN, BlockEntityType::Sign},
      {&Blocks::OAK_HANGING_SIGN, BlockEntityType::HangingSign},
      {&Blocks::WHITE_BANNER, BlockEntityType::Banner},
      {&Blocks::SKELETON_SKULL, BlockEntityType::Skull},
      {&Blocks::RED_BED, BlockEntityType::Bed},
      {&Blocks::CAMPFIRE, BlockEntityType::Campfire},
      {&Blocks::BEEHIVE, BlockEntityType::Beehive},
      {&Blocks::LECTERN, BlockEntityType::Lectern},
      {&Blocks::JUKEBOX, BlockEntityType::Jukebox},
      {&Blocks::DECORATED_POT, BlockEntityType::DecoratedPot},
      {&Blocks::CHISELED_BOOKSHELF, BlockEntityType::ChiseledBookshelf},
      {&Blocks::OAK_SHELF, BlockEntityType::Shelf},
      {&Blocks::SUSPICIOUS_SAND, BlockEntityType::BrushableBlock},
      {&Blocks::COPPER_GOLEM_STATUE, BlockEntityType::CopperGolemStatue},
  };

  // 布局：每行放 5 个，z 坐标逐行递增，保证全部落在已加载的 (0,0) 区块内。
  int index = 0;
  for (const Case &entry : cases) {
    const int x = (index % 5) * 2;
    const int z = (index / 5) * 2;
    const Pos pos{x, 64, z};
    // 先铺一层石头：部分方块（如铜傀儡雕像）有 canSurvive 前置条件。
    world.setBlock(Pos{x, 63, z}, Blocks::STONE.defaultState(), 3);
    world.setBlock(pos, entry.block->defaultState(), 3);
    auto be = world.getBlockEntity(pos);
    assert(be != nullptr);
    assert(be->type == entry.expected);
    assert(be->pos == pos);
    // 同状态重写不应该替换已存在的 BE。
    const auto *rawBefore = be.get();
    world.setBlock(pos, entry.block->defaultState(), 2);
    auto again = world.getBlockEntity(pos);
    assert(again.get() == rawBefore);
    ++index;
  }

  // 每种描述符都必须打开 AutoEnsureOnPlace；8 种需要客户端同步的存储 BE
  // 绑定 buildUpdateTag 与 ClientSynced，其余 6 种保持 buildUpdateTag == nullptr。
  auto isClientSyncedStorage = [](BlockEntityType type) noexcept {
    switch (type) {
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
  };
  for (const BlockEntityType type :
       {BlockEntityType::Sign, BlockEntityType::HangingSign,
        BlockEntityType::Banner, BlockEntityType::Skull, BlockEntityType::Bed,
        BlockEntityType::Campfire, BlockEntityType::Beehive,
        BlockEntityType::Lectern, BlockEntityType::Jukebox,
        BlockEntityType::DecoratedPot, BlockEntityType::ChiseledBookshelf,
        BlockEntityType::Shelf, BlockEntityType::BrushableBlock,
        BlockEntityType::CopperGolemStatue}) {
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(type);
    assert(desc.autoEnsureOnPlace());
    if (isClientSyncedStorage(type)) {
      assert(desc.buildUpdateTag != nullptr);
      assert(desc.clientSynced());
    } else {
      assert(desc.buildUpdateTag == nullptr);
      assert(!desc.clientSynced());
    }
    assert(desc.create != nullptr);
    assert(desc.saveAdditional != nullptr);
    assert(desc.loadAdditional != nullptr);
    // Batch 5 的类型不再是骨架。
    assert(!SkeletonBlockEntity::isSkeletonType(type));
  }
  assert(blockEntityTypeDesc(BlockEntityType::Bell).buildUpdateTag == nullptr);
  assert(!blockEntityTypeDesc(BlockEntityType::Bell).clientSynced());
}

// ===========================================================================
// 13. 回归验证：无 BE 模拟输出判空、consumeHeldItem、负 Y 陶罐、components 往返与原版唱片/书兜底
// ===========================================================================
void testNullBlockEntityAnalogOutputSafe() {
  World world;
  world.loadChunk(0, 0);

  const Pos lecternPos{2, 64, 2};
  const Pos jukeboxPos{4, 64, 2};
  const Pos bookshelfPos{6, 64, 2};
  const Pos potPos{8, 64, 2};

  world.rawSetBlock(lecternPos,
                    Blocks::LECTERN.defaultState().with(PropertyKind::HasBook,
                                                        std::uint8_t{1}));
  world.rawSetBlock(jukeboxPos,
                    Blocks::JUKEBOX.defaultState().with(PropertyKind::HasRecord,
                                                        std::uint8_t{1}));
  world.rawSetBlock(bookshelfPos, Blocks::CHISELED_BOOKSHELF.defaultState());
  world.rawSetBlock(potPos, Blocks::DECORATED_POT.defaultState());

  for (Pos p : {lecternPos, jukeboxPos, bookshelfPos, potPos}) {
    assert(world.getBlockEntity(p) == nullptr);
    const BlockState st = world.getBlock(p);
    assert(st.block().getAnalogOutputSignal(world, p, st, Direction::North) ==
           0);
  }
}

void testStorageUseItemOnConsumptionFlags() {
  World world;
  world.loadChunk(0, 0);

  // Sign: 成功时消耗，失败/幂等时不消耗。
  {
    const Pos pos{1, 65, 1};
    world.setBlock(pos, Blocks::OAK_SIGN.defaultState(), 3);
    auto sign = world.getBlockEntity<SignBlockEntity>(pos);
    assert(sign != nullptr);
    sign->frontText.setLiteralMessages({"Hello", "", "", ""});

    bool consumed = false;
    ItemStack dye = itemStack(Items::RED_DYE, 2);
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    ctx.heldItem = &dye;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(consumed);

    // 同色再染一次失败 -> 不消耗。
    consumed = false;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                   world.getBlock(pos), ctx));
    assert(!consumed);

    // 涂蜡成功 -> 消耗；涂蜡后再染失败 -> 不消耗。
    ItemStack wax = itemStack(Items::HONEYCOMB, 2);
    ctx.heldItem = &wax;
    consumed = false;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(consumed);

    ItemStack blueDye = itemStack(Items::BLUE_DYE, 1);
    ctx.heldItem = &blueDye;
    consumed = false;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                   world.getBlock(pos), ctx));
    assert(!consumed);
  }

  // Jukebox: 首次插入消耗，已有唱片/非唱片不消耗。
  {
    const Pos pos{3, 65, 1};
    world.setBlock(pos, Blocks::JUKEBOX.defaultState(), 3);
    ItemStack disc = itemStack(Items::MUSIC_DISC_CAT, 1);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.heldItem = &disc;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(consumed);

    consumed = false;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                   world.getBlock(pos), ctx));
    assert(!consumed);
  }

  // Lectern: 插入消耗，已有书不消耗。
  {
    const Pos pos{5, 65, 1};
    world.setBlock(pos, Blocks::LECTERN.defaultState(), 3);
    ItemStack book = itemStack(Items::WRITABLE_BOOK, 1);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.heldItem = &book;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(consumed);

    consumed = false;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                   world.getBlock(pos), ctx));
    assert(!consumed);
  }

  // ChiseledBookshelf: 放入消耗，错面/满格不消耗。
  {
    const Pos pos{7, 65, 1};
    world.setBlock(pos,
                   Blocks::CHISELED_BOOKSHELF.defaultState().with("facing",
                                                                  "south"),
                   3);
    ItemStack book = itemStack(Items::BOOK, 4);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1;
    ctx.hitY = 0.9;
    ctx.heldItem = &book;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(consumed);

    consumed = false;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                   world.getBlock(pos), ctx));
    assert(!consumed);
  }

  // DecoratedPot: 放入消耗，不同物品拒绝且不消耗。
  {
    const Pos pos{9, 65, 1};
    world.setBlock(pos, Blocks::DECORATED_POT.defaultState(), 3);
    ItemStack stone = itemStack(Items::STONE, 5);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.heldItem = &stone;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(consumed);

    ItemStack dirt = itemStack(Items::DIRT, 1);
    ctx.heldItem = &dirt;
    consumed = false;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                   world.getBlock(pos), ctx));
    assert(!consumed);
  }

  // Shelf: 持物交换消耗；空手取物不消耗；通电 TODO 路径不消耗。
  {
    const Pos pos{11, 65, 1};
    world.setBlock(pos, Blocks::OAK_SHELF.defaultState().with("facing", "south"),
                   3);
    ItemStack stick = itemStack(Items::STICK, 4);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1;
    ctx.hitY = 0.5;
    ctx.heldItem = &stick;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(consumed);

    // 空手点击取下：consumeHeldItem 保持 false。
    ctx.heldItem = nullptr;
    consumed = false;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(!consumed);

    // 通电状态且未提供快捷栏回调：返回 true 且不消耗手持物品。
    world.setBlock(pos,
                   Blocks::OAK_SHELF.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::Powered, std::uint8_t{1}),
                   3);
    ctx.heldItem = &stick;
    consumed = false;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(!consumed);
  }
}

void testDecoratedPotNegativeY() {
  World world;
  world.loadChunk(0, 0);
  const Pos negPos{2, -32, 2};
  world.setBlock(negPos, Blocks::DECORATED_POT.defaultState(), 3);
  BlockUseContext emptyCtx;
  assert(world.getBlock(negPos).block().useWithoutItem(
      world, negPos, world.getBlock(negPos), emptyCtx));

  ItemStack stone = itemStack(Items::STONE, 1);
  bool consumed = false;
  BlockUseContext itemCtx;
  itemCtx.heldItem = &stone;
  itemCtx.consumeHeldItem = &consumed;
  assert(world.getBlock(negPos).block().useItemOn(
      world, negPos, world.getBlock(negPos), itemCtx));
  assert(consumed);
  auto pot = world.getBlockEntity<DecoratedPotBlockEntity>(negPos);
  assert(pot != nullptr && pot->item.is(Items::STONE) && pot->item.count == 1);
}

void testComponentsPreservedOnPotAndBrushable() {
  auto makeEntityNbtWithComponents = [](const char *id, const char *note) {
    nbt::Tag tag;
    tag.type = 10;
    auto putStr = [&](const char *k, const char *v) {
      nbt::Tag s;
      s.type = 8;
      s.text = v;
      tag.compoundOrder.push_back(k);
      tag.compound.emplace(k, std::move(s));
    };
    auto putInt = [&](const char *k, int v) {
      nbt::Tag n;
      n.type = 3;
      n.number = v;
      tag.compoundOrder.push_back(k);
      tag.compound.emplace(k, std::move(n));
    };
    putStr("id", id);
    putInt("x", 4);
    putInt("y", 64);
    putInt("z", 4);

    nbt::Tag comps;
    comps.type = 10;
    nbt::Tag custom;
    custom.type = 8;
    custom.text = note;
    comps.compoundOrder.push_back("minecraft:custom_name");
    comps.compound.emplace("minecraft:custom_name", std::move(custom));
    tag.compoundOrder.push_back("components");
    tag.compound.emplace("components", std::move(comps));
    return tag;
  };

  {
    const nbt::Tag raw =
        makeEntityNbtWithComponents("minecraft:decorated_pot", "PotName");
    auto pot = blockEntityCast<DecoratedPotBlockEntity>(
        loadBlockEntityFromNbt(raw, Blocks::DECORATED_POT.defaultState()));
    assert(pot != nullptr && pot->extraNbt != nullptr);
    assert(pot->extraNbt->get("components") != nullptr);
    const nbt::Tag saved = saveBlockEntityWithId(*pot);
    const nbt::Tag *comps = saved.get("components");
    assert(comps != nullptr && comps->get("minecraft:custom_name") != nullptr);
    assert(comps->get("minecraft:custom_name")->text == "PotName");
  }
  {
    const nbt::Tag raw =
        makeEntityNbtWithComponents("minecraft:brushable_block", "SandName");
    auto brushable = blockEntityCast<BrushableBlockEntity>(
        loadBlockEntityFromNbt(raw, Blocks::SUSPICIOUS_SAND.defaultState()));
    assert(brushable != nullptr && brushable->extraNbt != nullptr);
    assert(brushable->extraNbt->get("components") != nullptr);
    const nbt::Tag saved = saveBlockEntityWithId(*brushable);
    const nbt::Tag *comps = saved.get("components");
    assert(comps != nullptr && comps->get("minecraft:custom_name") != nullptr);
    assert(comps->get("minecraft:custom_name")->text == "SandName");
  }
}

void testPlainVanillaDiscAndBookOnJukeboxAndLectern() {
  World world;
  world.loadChunk(0, 0);

  // 原版默认唱片（无额外 extraComponents["minecraft:jukebox_playable"]）。
  const Pos jukeboxPos{3, 64, 10};
  world.setBlock(jukeboxPos, Blocks::JUKEBOX.defaultState(), 3);
  ItemStack plainDisc = itemStack(Items::MUSIC_DISC_CAT, 1);
  assert(JukeboxBlockEntity::songIdOf(plainDisc) == "minecraft:cat");
  bool discConsumed = false;
  BlockUseContext discCtx;
  discCtx.heldItem = &plainDisc;
  discCtx.consumeHeldItem = &discConsumed;
  assert(world.getBlock(jukeboxPos)
             .block()
             .useItemOn(world, jukeboxPos, world.getBlock(jukeboxPos), discCtx));
  assert(discConsumed);
  auto jukebox = world.getBlockEntity<JukeboxBlockEntity>(jukeboxPos);
  assert(jukebox != nullptr && jukebox->isPlaying());
  assert(jukebox->getComparatorOutput() == 2);

  // 原版默认可写/成书（无额外 extraComponents["minecraft:writable_book_content"]）。
  const Pos lecternPos{5, 64, 10};
  world.setBlock(lecternPos, Blocks::LECTERN.defaultState(), 3);
  ItemStack plainBook = itemStack(Items::WRITABLE_BOOK, 1);
  bool bookConsumed = false;
  BlockUseContext bookCtx;
  bookCtx.heldItem = &plainBook;
  bookCtx.consumeHeldItem = &bookConsumed;
  assert(world.getBlock(lecternPos)
             .block()
             .useItemOn(world, lecternPos, world.getBlock(lecternPos), bookCtx));
  assert(bookConsumed);
  auto lectern = world.getBlockEntity<LecternBlockEntity>(lecternPos);
  assert(lectern != nullptr && lectern->hasBook());
  assert(lectern->getRedstoneSignal() == 15);
  lectern->setBook(itemStack(Items::WRITTEN_BOOK, 1));
  assert(lectern->hasBook());
}

void testBlockEventDispatchAndAllBlockEntities() {
  World world;
  world.loadChunk(0, 0);

  std::vector<BlockEvent> observed;
  world.observers().blockEventObserver = [&](const BlockEvent &e) {
    observed.push_back(e);
  };

  // 1. DecoratedPot: wobble(Positive=0) on insert, wobble(Negative=1) on empty use.
  {
    const Pos potPos{2, 64, 12};
    world.setBlock(potPos, Blocks::DECORATED_POT.defaultState(), 3);
    auto pot = decoratedPotEntityAt(world, potPos);
    assert(pot != nullptr && !pot->lastWobbleStyle.has_value());

    ItemStack stone = itemStack(Items::STONE, 2);
    bool consumed = false;
    BlockUseContext insertCtx;
    insertCtx.heldItem = &stone;
    insertCtx.consumeHeldItem = &consumed;
    assert(Blocks::DECORATED_POT.useItemOn(
        world, potPos, world.getBlock(potPos), insertCtx));
    assert(consumed);
    world.tick();
    assert(pot->lastWobbleStyle == DecoratedPotWobbleStyle::Positive);
    assert(pot->wobbleStartedAtTick == world.gameTime());
    assert(!observed.empty() && observed.back().pos == potPos &&
           observed.back().type == 1 && observed.back().data == 0);

    BlockUseContext emptyCtx;
    assert(Blocks::DECORATED_POT.useWithoutItem(
        world, potPos, world.getBlock(potPos), emptyCtx));
    world.tick();
    assert(pot->lastWobbleStyle == DecoratedPotWobbleStyle::Negative);
    assert(pot->wobbleStartedAtTick == world.gameTime());
    assert(observed.back().pos == potPos && observed.back().type == 1 &&
           observed.back().data == 1);

    // Invalid event type / out-of-range wobble style rejected cleanly.
    assert(!Blocks::DECORATED_POT.triggerEvent(
        world, potPos, world.getBlock(potPos), 1, 2));
    assert(!Blocks::DECORATED_POT.triggerEvent(
        world, potPos, world.getBlock(potPos), 2, 0));
    assert(pot->lastWobbleStyle == DecoratedPotWobbleStyle::Negative);
  }

  // 2. BellBlockEntity & BellBlock: AutoEnsureOnPlace, isProperHit, neighborChanged,
  //    onProjectileHit, and 50-tick shake reset.
  {
    assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::Bell));
    assert(blockEntityTypeDesc(BlockEntityType::Bell).autoEnsureOnPlace());

    const Pos bellFloor{4, 64, 12};
    world.setBlock(bellFloor,
                   Blocks::BELL.defaultState()
                       .with("attachment", "floor")
                       .with("facing", "north"),
                   3);
    auto bell = bellEntityAt(world, bellFloor);
    assert(bell != nullptr && !bell->shaking && bell->ticks == 0);

    // Reject vertical face, hitY > 0.8124, or wrong axis on floor.
    BlockUseContext badFace;
    badFace.clickedFace = Direction::Up;
    badFace.hitY = 0.5;
    assert(!Blocks::BELL.useWithoutItem(world, bellFloor,
                                        world.getBlock(bellFloor), badFace));
    BlockUseContext tooHigh;
    tooHigh.clickedFace = Direction::North;
    tooHigh.hitY = 0.85;
    assert(!Blocks::BELL.useWithoutItem(world, bellFloor,
                                        world.getBlock(bellFloor), tooHigh));
    BlockUseContext wrongAxis;
    wrongAxis.clickedFace = Direction::East;
    wrongAxis.hitY = 0.5;
    assert(!Blocks::BELL.useWithoutItem(world, bellFloor,
                                        world.getBlock(bellFloor), wrongAxis));
    assert(world.blockEventCount() == 0);

    // Valid hit on floor (South matches North/South axis).
    BlockUseContext goodFloor;
    goodFloor.clickedFace = Direction::South;
    goodFloor.hitY = 0.5;
    assert(Blocks::BELL.useWithoutItem(world, bellFloor,
                                       world.getBlock(bellFloor), goodFloor));
    world.tick();
    assert(bell->shaking && bell->clickDirection == Direction::South &&
           bell->ticks == 1);
    assert(observed.back().pos == bellFloor && observed.back().type == 1 &&
           observed.back().data == static_cast<int>(Direction::South));

    for (int t = 0; t < 48; ++t)
      world.tick();
    assert(bell->shaking && bell->ticks == 49);
    world.tick();
    assert(!bell->shaking && bell->ticks == 0);

    // single_wall requires perpendicular face; ceiling accepts any horizontal face.
    const Pos bellWall{6, 64, 12};
    world.setBlock(bellWall,
                   Blocks::BELL.defaultState()
                       .with("attachment", "single_wall")
                       .with("facing", "north"),
                   3);
    auto wallBell = bellEntityAt(world, bellWall);
    assert(wallBell != nullptr);
    BlockUseContext wallBad;
    wallBad.clickedFace = Direction::North;
    wallBad.hitY = 0.5;
    assert(!Blocks::BELL.useWithoutItem(world, bellWall,
                                        world.getBlock(bellWall), wallBad));
    BlockUseContext wallGood;
    wallGood.clickedFace = Direction::West;
    wallGood.hitY = 0.5;
    assert(Blocks::BELL.useWithoutItem(world, bellWall,
                                       world.getBlock(bellWall), wallGood));
    world.tick();
    assert(wallBell->shaking && wallBell->clickDirection == Direction::West);

    const Pos bellCeil{8, 64, 12};
    world.setBlock(bellCeil,
                   Blocks::BELL.defaultState()
                       .with("attachment", "ceiling")
                       .with("facing", "north"),
                   3);
    BlockUseContext ceilHit;
    ceilHit.clickedFace = Direction::East;
    ceilHit.hitY = 0.5;
    assert(Blocks::BELL.useWithoutItem(world, bellCeil,
                                       world.getBlock(bellCeil), ceilHit));
    world.tick();
    assert(observed.back().pos == bellCeil &&
           observed.back().data == static_cast<int>(Direction::East));

    // Redstone rising edge rings bell using its facing direction.
    const Pos rsBellPos{10, 64, 12};
    world.setBlock(rsBellPos,
                   Blocks::BELL.defaultState().with("facing", "east"), 3);
    auto rsBell = bellEntityAt(world, rsBellPos);
    assert(rsBell != nullptr);
    world.setBlock({10, 64, 13}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    world.tick();
    assert(propertyValue(world.getBlock(rsBellPos), PropertyKind::Powered, 0) ==
           1);
    assert(rsBell->shaking && rsBell->clickDirection == Direction::East);

    // Projectile hit rings bell via hit.direction.
    const Pos projBellPos{12, 64, 12};
    world.setBlock(projBellPos, Blocks::BELL.defaultState(), 3);
    auto projBell = bellEntityAt(world, projBellPos);
    assert(projBell != nullptr);
    Arrow arrow;
    BlockHitResult hit;
    hit.hit = true;
    hit.pos = projBellPos;
    hit.direction = Direction::West;
    hit.location = {12.0, 64.5, 12.5};
    Blocks::BELL.onProjectileHit(world, world.getBlock(projBellPos), hit, arrow);
    world.tick();
    assert(projBell->shaking && projBell->clickDirection == Direction::West);

    assert(!Blocks::BELL.triggerEvent(world, projBellPos,
                                      world.getBlock(projBellPos), 2, 0));
    assert(!Blocks::BELL.triggerEvent(world, projBellPos,
                                      world.getBlock(projBellPos), 1, 6));
  }

  // 3. EnderChestBlockEntity: AutoEnsureOnPlace, updateOpenCount, lidShouldBeOpen.
  {
    assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::EnderChest));
    assert(
        blockEntityTypeDesc(BlockEntityType::EnderChest).autoEnsureOnPlace());

    const Pos ecPos{2, 64, 14};
    world.setBlock(ecPos, Blocks::ENDER_CHEST.defaultState(), 3);
    auto ec = enderChestEntityAt(world, ecPos);
    assert(ec != nullptr && ec->openCount == 0 && !ec->lidShouldBeOpen);

    enderChestUpdateOpenCount(world, ecPos, world.getBlock(ecPos), -1);
    assert(world.blockEventCount() == 0);

    enderChestUpdateOpenCount(world, ecPos, world.getBlock(ecPos), +1);
    world.tick();
    assert(ec->openCount == 1 && ec->lidShouldBeOpen);
    assert(observed.back().pos == ecPos && observed.back().type == 1 &&
           observed.back().data == 1);

    enderChestUpdateOpenCount(world, ecPos, world.getBlock(ecPos), -1);
    world.tick();
    assert(ec->openCount == 0 && !ec->lidShouldBeOpen);
    assert(observed.back().pos == ecPos && observed.back().type == 1 &&
           observed.back().data == 0);
    assert(!Blocks::ENDER_CHEST.triggerEvent(world, ecPos,
                                             world.getBlock(ecPos), 2, 1));
  }

  // 4. MobSpawner & EndGateway triggerEvent (SkeletonBlockEntity-backed).
  {
    const Pos spawnerPos{4, 64, 14};
    world.rawSetBlock(spawnerPos, Blocks::SPAWNER.defaultState());
    auto spawnerBe =
        blockEntityTypeDesc(BlockEntityType::MobSpawner)
            .create(spawnerPos, Blocks::SPAWNER.defaultState());
    world.setBlockEntity(spawnerBe);

    // Without MinSpawnDelay, Delay resets to default 200.
    assert(Blocks::SPAWNER.triggerEvent(world, spawnerPos,
                                        world.getBlock(spawnerPos), 1, 0));
    const nbt::Tag *delayDefault =
        skeletonBlockEntityField(*spawnerBe, "Delay");
    assert(delayDefault && delayDefault->type == 2 &&
           delayDefault->number == 200);

    // With explicit MinSpawnDelay=80, Delay resets to 80.
    nbt::Tag minTag;
    minTag.type = 2;
    minTag.number = 80;
    blockEntityCast<SkeletonBlockEntity>(spawnerBe.get())
        ->setField(1, minTag);
    assert(Blocks::SPAWNER.triggerEvent(world, spawnerPos,
                                        world.getBlock(spawnerPos), 1, 0));
    const nbt::Tag *delayCustom = skeletonBlockEntityField(*spawnerBe, "Delay");
    assert(delayCustom && delayCustom->type == 2 && delayCustom->number == 80);
    assert(!Blocks::SPAWNER.triggerEvent(world, spawnerPos,
                                         world.getBlock(spawnerPos), 2, 0));

    const Pos gwPos{6, 64, 14};
    world.rawSetBlock(gwPos, Blocks::END_GATEWAY.defaultState());
    auto gwBe = blockEntityTypeDesc(BlockEntityType::EndGateway)
                    .create(gwPos, Blocks::END_GATEWAY.defaultState());
    world.setBlockEntity(gwBe);
    assert(Blocks::END_GATEWAY.triggerEvent(world, gwPos,
                                            world.getBlock(gwPos), 1, 0));
    assert(!Blocks::END_GATEWAY.triggerEvent(world, gwPos,
                                             world.getBlock(gwPos), 2, 0));
  }

  // 5. BaseEntityBlock missing-BE safety.
  {
    const Pos missingPot{8, 64, 14};
    world.rawSetBlock(missingPot, Blocks::DECORATED_POT.defaultState());
    assert(!Blocks::DECORATED_POT.triggerEvent(
        world, missingPot, world.getBlock(missingPot), 1, 0));
  }

  world.observers().blockEventObserver = nullptr;
}

// ===========================================================================
// 14. 营火烹饪完整周期（placeFood / cookTick / cooldownTick / 同步与事件）
// ===========================================================================
void testCampfireCookingLifecycle() {
  World world;
  world.loadChunk(0, 0);

  std::vector<std::pair<GameEventId, Pos>> gameEvents;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &) {
    gameEvents.emplace_back(
        id, Pos{static_cast<int>(std::floor(pos.x)),
                static_cast<int>(std::floor(pos.y)),
                static_cast<int>(std::floor(pos.z))});
  };
  std::vector<std::pair<BlockEntityType, Pos>> synced;
  world.observers().blockEntitySyncObserver = [&](const BlockEntity &be) {
    synced.emplace_back(be.type, be.pos);
  };

  const Pos pos{2, 64, 2};
  world.setBlock(
      pos, Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit, std::uint8_t{1}),
      3);
  auto campfire = world.getBlockEntity<CampfireBlockEntity>(pos);
  assert(campfire != nullptr);

  // 非可烤物（石头）被拒绝，不消耗。
  {
    ItemStack stone = itemStack("minecraft:stone", 4);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &stone;
    ctx.consumeHeldItem = &consumed;
    assert(!world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(!consumed);
    assert(!campfire->placeFood(world, pos, stone, false));
    assert(campfire->items[0].empty());
  }

  // 可烤生肉 / 土豆被接受：cookingTime == 600，触发 BlockChange 与 Sync。
  gameEvents.clear();
  synced.clear();
  {
    ItemStack beef = itemStack("minecraft:beef", 3);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &beef;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    assert(consumed);
    assert(campfire->items[0].id() == "minecraft:beef");
    assert(campfire->items[0].count == 1);
    assert(campfire->cookingTime[0] == 600);
    assert(campfire->cookingProgress[0] == 0);
    assert(!gameEvents.empty() &&
           gameEvents.back().first == GameEventId::BlockChange &&
           gameEvents.back().second == pos);
    assert(!synced.empty() && synced.back().first == BlockEntityType::Campfire &&
           synced.back().second == pos);
  }

  // 填满剩余 3 格（potato）。
  for (int slot = 1; slot < CampfireBlockEntity::kSlots; ++slot) {
    ItemStack potato = itemStack("minecraft:potato", 1);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &potato;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    assert(consumed);
    assert(campfire->items[static_cast<std::size_t>(slot)].id() ==
           "minecraft:potato");
    assert(campfire->cookingTime[static_cast<std::size_t>(slot)] == 600);
  }

  // 第 5 个可烤物品被拒绝放入（placeFood == false；useItemOn 返回 CONSUME=true 但不消耗）。
  {
    ItemStack extraBeef = itemStack("minecraft:beef", 2);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &extraBeef;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    assert(!consumed);
    assert(!campfire->placeFood(world, pos, extraBeef, false));
    assert(extraBeef.count == 2);
  }

  // 单独放一个新点燃营火，完整运行 600 tick 烹饪出 cooked_beef。
  const Pos cookPos{4, 64, 4};
  world.setBlock(
      cookPos,
      Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit, std::uint8_t{1}),
      3);
  auto cookCampfire = world.getBlockEntity<CampfireBlockEntity>(cookPos);
  assert(cookCampfire != nullptr);
  {
    ItemStack beef = itemStack("minecraft:beef", 1);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &beef;
    ctx.consumeHeldItem = &consumed;
    assert(world.getBlock(cookPos).block().useItemOn(
        world, cookPos, world.getBlock(cookPos), ctx));
    assert(consumed);
    assert(cookCampfire->cookingTime[0] == 600);
  }

  for (int t = 0; t < 599; ++t) {
    world.tick();
  }
  assert(cookCampfire->cookingProgress[0] == 599);
  assert(cookCampfire->items[0].id() == "minecraft:beef");

  gameEvents.clear();
  synced.clear();
  world.tick(); // 第 600 tick 完成烹饪
  assert(cookCampfire->items[0].empty());
  assert(cookCampfire->cookingProgress[0] == 0);
  assert(cookCampfire->cookingTime[0] == 0);

  bool foundCookedBeef = false;
  for (const auto &ent : world.entities) {
    if (auto *itemEnt = dynamic_cast<ItemEntity *>(ent.get());
        itemEnt && !itemEnt->isRemoved()) {
      if (itemEnt->item.id() == "minecraft:cooked_beef" &&
          itemEnt->item.count == 1) {
        foundCookedBeef = true;
      }
    }
  }
  assert(foundCookedBeef);

  bool hadBlockChangeAtCook = false;
  for (const auto &[ev, evPos] : gameEvents) {
    if (ev == GameEventId::BlockChange && evPos == cookPos)
      hadBlockChangeAtCook = true;
  }
  assert(hadBlockChangeAtCook);

  bool hadSyncAtCook = false;
  for (const auto &[ty, syncPos] : synced) {
    if (ty == BlockEntityType::Campfire && syncPos == cookPos)
      hadSyncAtCook = true;
  }
  assert(hadSyncAtCook);

  // 熄灭营火通过 world.tick() 运行 cooldownTick（每 tick -2）。
  const Pos unlitPos{6, 64, 6};
  world.setBlock(
      unlitPos,
      Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit, std::uint8_t{0}),
      3);
  auto unlitCampfire = world.getBlockEntity<CampfireBlockEntity>(unlitPos);
  assert(unlitCampfire != nullptr);
  unlitCampfire->items[0] = itemStack("minecraft:beef", 1);
  unlitCampfire->cookingTime[0] = 600;
  unlitCampfire->cookingProgress[0] = 5;
  world.tick();
  assert(unlitCampfire->cookingProgress[0] == 3);
  world.tick();
  assert(unlitCampfire->cookingProgress[0] == 1);
  world.tick();
  assert(unlitCampfire->cookingProgress[0] == 0);

  world.observers().gameEventObserver = nullptr;
  world.observers().blockEntitySyncObserver = nullptr;
}

// ===========================================================================
// 15. 蜜蜂实体 + 蜂巢完整生命周期与采集
// ===========================================================================
void testBeeAndBeehiveLifecycle() {
  // --- 15a. createEntityById("minecraft:bee") 与 NBT 往返 ---
  {
    World world;
    world.loadChunk(0, 0);
    auto ent = createEntityById(world, "minecraft:bee", Vec3{2.5, 65.0, 2.5});
    auto bee = std::dynamic_pointer_cast<Bee>(ent);
    assert(bee != nullptr);

    nbt::Tag nbtIn;
    nbtIn.type = 10;
    auto putInt = [&](const char *k, int type, std::int64_t val) {
      nbt::Tag t;
      t.type = type;
      t.number = val;
      nbtIn.compoundOrder.push_back(k);
      nbtIn.compound.emplace(k, std::move(t));
    };
    auto putIntArray = [&](const char *k, std::initializer_list<std::int32_t> v) {
      nbt::Tag t;
      t.type = 11;
      t.ints.assign(v.begin(), v.end());
      nbtIn.compoundOrder.push_back(k);
      nbtIn.compound.emplace(k, std::move(t));
    };
    putInt("HasNectar", 1, 1);
    putInt("HasStung", 1, 1);
    putInt("TicksSincePollination", 3, 123);
    putInt("CannotEnterHiveTicks", 3, 350);
    putIntArray("hive_pos", {10, 64, 12});
    putIntArray("flower_pos", {14, 65, 16});
    putInt("AngerTime", 3, 420);

    bee->readAdditionalSaveData(nbtIn);
    assert(bee->hasNectar());
    assert(bee->hasStung());
    assert(bee->ticksWithoutNectarSinceExitingHive() == 123);
    assert(bee->stayOutOfHiveCountdown() == 350);
    assert(bee->hivePos() == (Pos{10, 64, 12}));
    assert(bee->savedFlowerPos() == (Pos{14, 65, 16}));
    assert(bee->remainingPersistentAngerTime() == 420);

    nbt::Tag nbtOut;
    nbtOut.type = 10;
    bee->addAdditionalSaveData(nbtOut);
    assert(nbtOut.get("HasNectar") && nbtOut.get("HasNectar")->number == 1);
    assert(nbtOut.get("HasStung") && nbtOut.get("HasStung")->number == 1);
    assert(nbtOut.get("TicksSincePollination") &&
           nbtOut.get("TicksSincePollination")->number == 123);
    assert(nbtOut.get("CannotEnterHiveTicks") &&
           nbtOut.get("CannotEnterHiveTicks")->number == 350);
    assert(nbtOut.get("hive_pos") && nbtOut.get("hive_pos")->ints ==
                                         (std::vector<std::int32_t>{10, 64, 12}));
    assert(nbtOut.get("flower_pos") &&
           nbtOut.get("flower_pos")->ints ==
               (std::vector<std::int32_t>{14, 65, 16}));
    assert(nbtOut.get("AngerTime") && nbtOut.get("AngerTime")->number == 420);

    std::string err;
    nbt::Tag encoded = entity_codec::encodeEntityNbt(*bee, err);
    assert(err.empty() && encoded.type == 10);
    assert(encoded.get("HasNectar") && encoded.get("HasNectar")->number == 1);
    assert(encoded.get("HasStung") && encoded.get("HasStung")->number == 1);
    assert(encoded.get("TicksSincePollination") &&
           encoded.get("TicksSincePollination")->number == 123);
    assert(encoded.get("CannotEnterHiveTicks") &&
           encoded.get("CannotEnterHiveTicks")->number == 350);
    assert(encoded.get("hive_pos") && encoded.get("flower_pos"));
    assert(encoded.get("AngerTime") && encoded.get("AngerTime")->number == 420);
  }

  // --- 15b. Bee 蜇伤目标：Poison + hasStung + entity.bee.sting + 毒刺后死亡 ---
  {
    World world;
    world.loadChunk(0, 0);
    world.setDifficulty(Difficulty::Normal);
    // 用石墙围出 3x3x3 封闭空腔，防止蜜蜂在 1200 tick 倒计时期间飞出已加载区块 (0,0)。
    for (int x = 3; x <= 7; ++x) {
      for (int y = 63; y <= 67; ++y) {
        for (int z = 3; z <= 7; ++z) {
          const bool wall =
              (x == 3 || x == 7 || y == 63 || y == 67 || z == 3 || z == 7);
          if (wall) {
            world.rawSetBlock(Pos{x, y, z}, Blocks::STONE.defaultState());
          }
        }
      }
    }

    std::vector<std::string> sounds;
    world.observers().soundObserver = [&](const SoundBroadcast &s) {
      sounds.push_back(s.soundId);
    };

    auto bee = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{5.5, 65.0, 5.5}));
    assert(bee != nullptr);
    auto victim = std::make_shared<ServerPlayer>(
        world, Vec3{5.5, 65.0, 5.5}, "BeeVictim");
    victim->creative = false;
    world.addEntity(bee);
    world.addEntity(victim);

    assert(bee->doHurtTarget(world, *victim));
    assert(bee->hasStung());
    assert(victim->getEffect(MobEffectId::Poison) != nullptr);
    assert(std::find(sounds.begin(), sounds.end(), "minecraft:entity.bee.sting") !=
           sounds.end());

    for (int t = 0; t < Bee::kStingDeathCountdown + 5 && bee->isAlive(); ++t) {
      world.tick();
    }
    assert(!bee->isAlive());
    world.observers().soundObserver = nullptr;
  }

  // --- 15c. addOccupant（入巢 / 音效 / 3 格上限）与晴朗白天出巢 + 产蜜 ---
  {
    World world;
    world.loadChunk(0, 0);
    world.setDayTime(6000);
    world.weather().raining = false;
    world.weather().thundering = false;
    world.weather().clearWeatherTime = 20000;

    std::vector<std::string> sounds;
    world.observers().soundObserver = [&](const SoundBroadcast &s) {
      sounds.push_back(s.soundId);
    };

    const Pos capHivePos{8, 64, 8};
    world.setBlock(capHivePos,
                   Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
    auto capHive = beehiveEntityAt(world, capHivePos);
    assert(capHive != nullptr);

    auto b1 = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{8.5, 64.5, 9.5}));
    auto b2 = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{8.5, 64.5, 9.5}));
    auto b3 = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{8.5, 64.5, 9.5}));
    auto b4 = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{8.5, 64.5, 9.5}));
    b1->setHasNectar(true);
    world.addEntity(b1);
    world.addEntity(b2);
    world.addEntity(b3);
    world.addEntity(b4);

    assert(capHive->addOccupant(world, capHivePos, *b1, true));
    assert(b1->isRemoved());
    assert(capHive->occupantCount() == 1);
    assert(std::find(sounds.begin(), sounds.end(),
                     "minecraft:block.beehive.enter") != sounds.end());
    assert(capHive->addOccupant(world, capHivePos, *b2, false));
    assert(capHive->addOccupant(world, capHivePos, *b3, true));
    assert(capHive->occupantCount() == 3);
    assert(capHive->isFull());
    assert(!capHive->addOccupant(world, capHivePos, *b4, true));
    assert(!b4->isRemoved());
    assert(capHive->occupantCount() == 3);

    // 独立蜂巢：晴朗白天达到 min_ticks_in_hive (2400) 后自动释放并增加 honey_level。
    const Pos relHivePos{12, 64, 12};
    world.setBlock(relHivePos,
                   Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
    auto relHive = beehiveEntityAt(world, relHivePos);
    assert(relHive != nullptr);
    auto nectarBee = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{12.5, 64.5, 13.5}));
    nectarBee->setHasNectar(true);
    world.addEntity(nectarBee);
    assert(relHive->addOccupant(world, relHivePos, *nectarBee, true));
    assert(relHive->occupantCount() == 1);

    for (int t = 0; t < 2399; ++t) {
      world.tick();
    }
    assert(relHive->occupantCount() == 1);

    sounds.clear();
    world.tick(); // 第 2400 tick
    assert(relHive->occupantCount() == 0);
    const int honey = propertyValue(world.getBlock(relHivePos),
                                    PropertyKind::HoneyLevel, 0);
    assert(honey == 1 || honey == 2);
    assert(Blocks::BEEHIVE.getAnalogOutputSignal(
               world, relHivePos, world.getBlock(relHivePos),
               Direction::North) == honey);
    assert(std::find(sounds.begin(), sounds.end(),
                     "minecraft:block.beehive.exit") != sounds.end());

    std::shared_ptr<Bee> releasedBee;
    for (const auto &e : world.entities) {
      if (auto cand = std::dynamic_pointer_cast<Bee>(e);
          cand && !cand->isRemoved() && cand->hivePos() == relHivePos) {
        releasedBee = cand;
      }
    }
    assert(releasedBee != nullptr);
    assert(!releasedBee->hasNectar());
    assert(releasedBee->stayOutOfHiveCountdown() == 400);

    world.observers().soundObserver = nullptr;
  }

  // --- 15d. 雨天/夜晚阻止正常出巢；邻近火焰触发 Emergency 紧急出巢 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos hivePos{10, 64, 10};
    world.setBlock(hivePos,
                   Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
    auto hive = beehiveEntityAt(world, hivePos);
    assert(hive != nullptr);

    auto bee = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{10.5, 64.5, 11.5}));
    bee->setHasNectar(true);
    assert(hive->addOccupant(world, hivePos, *bee, true));
    nbt_util::putTag(hive->bees[0], "ticks_in_hive", nbt_util::intTag(3, 2400));

    // 下雨阻止释放。
    world.setDayTime(6000);
    world.weather().raining = true;
    world.weather().rainTime = 1000;
    world.tick();
    assert(hive->occupantCount() == 1);

    // 夜晚阻止释放。
    world.weather().raining = false;
    world.weather().clearWeatherTime = 10000;
    world.setDayTime(18000);
    world.tick();
    assert(hive->occupantCount() == 1);

    // 周围有火时在 beehiveTickServer 中以 Emergency 释放。
    world.rawSetBlock(Pos{11, 64, 10}, Blocks::FIRE.defaultState());
    world.tick();
    assert(hive->occupantCount() == 0);
  }

  // --- 15e. honey_level == 5 采集（有营火安抚 vs 无营火激怒）与比较器输出 ---
  {
    World world;
    world.loadChunk(0, 0);
    world.setDifficulty(Difficulty::Normal);
    std::vector<std::string> sounds;
    world.observers().soundObserver = [&](const SoundBroadcast &s) {
      sounds.push_back(s.soundId);
    };

    // 比较器信号 0..5。
    const Pos cmpPos{2, 64, 10};
    world.setBlock(cmpPos, Blocks::BEEHIVE.defaultState(), 3);
    for (int lvl = 0; lvl <= 5; ++lvl) {
      world.setBlock(
          cmpPos,
          Blocks::BEEHIVE.defaultState().with(PropertyKind::HoneyLevel,
                                              static_cast<std::uint8_t>(lvl)),
          3);
      assert(Blocks::BEEHIVE.getAnalogOutputSignal(
                 world, cmpPos, world.getBlock(cmpPos), Direction::North) == lvl);
    }

    // 有点燃营火安抚：剪刀掉 3 蜜脾、玻璃瓶给蜂蜜瓶，蜜蜂留在巢内。
    const Pos campPos{6, 64, 10};
    const Pos sedHivePos{6, 66, 10};
    world.setBlock(
        campPos,
        Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit, std::uint8_t{1}),
        3);
    world.setBlock(sedHivePos,
                   Blocks::BEEHIVE.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::HoneyLevel, std::uint8_t{5}),
                   3);
    assert(BeehiveBlockEntity::isSedated(world, sedHivePos));
    auto sedHive = beehiveEntityAt(world, sedHivePos);
    assert(sedHive != nullptr);
    auto sedBee = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{6.5, 66.5, 11.5}));
    assert(sedHive->addOccupant(world, sedHivePos, *sedBee, false));

    {
      ItemStack shears = itemStack("minecraft:shears", 1);
      BlockUseContext ctx;
      ctx.creative = false;
      ctx.heldItem = &shears;
      sounds.clear();
      assert(Blocks::BEEHIVE.useItemOn(
          world, sedHivePos, world.getBlock(sedHivePos), ctx));
      assert(propertyValue(world.getBlock(sedHivePos), PropertyKind::HoneyLevel,
                           -1) == 0);
      assert(sedHive->occupantCount() == 1);
      assert(std::find(sounds.begin(), sounds.end(),
                       "minecraft:block.beehive.shear") != sounds.end());
      bool droppedHoneycomb3 = false;
      for (const auto &e : world.entities) {
        if (auto *ie = dynamic_cast<ItemEntity *>(e.get());
            ie && !ie->isRemoved() && ie->item.id() == "minecraft:honeycomb" &&
            ie->item.count == 3) {
          droppedHoneycomb3 = true;
        }
      }
      assert(droppedHoneycomb3);
    }

    world.setBlock(sedHivePos,
                   Blocks::BEEHIVE.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::HoneyLevel, std::uint8_t{5}),
                   3);
    {
      ItemStack bottle = itemStack("minecraft:glass_bottle", 2);
      bool consumed = false;
      ItemStack given;
      BlockUseContext ctx;
      ctx.creative = false;
      ctx.heldItem = &bottle;
      ctx.consumeHeldItem = &consumed;
      ctx.giveItem = [&](const ItemStack &stack) {
        given = stack;
        return true;
      };
      sounds.clear();
      assert(Blocks::BEEHIVE.useItemOn(
          world, sedHivePos, world.getBlock(sedHivePos), ctx));
      assert(consumed);
      assert(given.id() == "minecraft:honey_bottle" && given.count == 1);
      assert(propertyValue(world.getBlock(sedHivePos), PropertyKind::HoneyLevel,
                           -1) == 0);
      assert(sedHive->occupantCount() == 1);
      assert(std::find(sounds.begin(), sounds.end(),
                       "minecraft:item.bottle.fill") != sounds.end());
    }

    // 无营火安抚：采集清空蜂巢并激怒蜂群攻击玩家。
    const Pos angryHivePos{12, 66, 10};
    world.setBlock(angryHivePos,
                   Blocks::BEEHIVE.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::HoneyLevel, std::uint8_t{5}),
                   3);
    assert(!BeehiveBlockEntity::isSedated(world, angryHivePos));
    auto angryHive = beehiveEntityAt(world, angryHivePos);
    assert(angryHive != nullptr);
    auto angryBeeInHive = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{12.5, 66.5, 11.5}));
    assert(angryHive->addOccupant(world, angryHivePos, *angryBeeInHive, false));

    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{12.5, 66.0, 12.0}, "HoneyThief");
    player->creative = false;
    world.addEntity(player);

    ItemStack shears = itemStack("minecraft:shears", 1);
    BlockUseContext angryCtx;
    angryCtx.creative = false;
    angryCtx.heldItem = &shears;
    angryCtx.sourceEntity = player.get();
    assert(Blocks::BEEHIVE.useItemOn(
        world, angryHivePos, world.getBlock(angryHivePos), angryCtx));
    assert(angryHive->occupantCount() == 0);

    std::shared_ptr<Bee> releasedAngryBee;
    for (const auto &e : world.entities) {
      if (auto cand = std::dynamic_pointer_cast<Bee>(e);
          cand && !cand->isRemoved() && cand->hivePos() == angryHivePos) {
        releasedAngryBee = cand;
      }
    }
    assert(releasedAngryBee != nullptr);
    assert(releasedAngryBee->isAngry());
    assert(releasedAngryBee->isAngryAt(*player, world));
    assert(releasedAngryBee->getTarget().get() == player.get());

    world.observers().soundObserver = nullptr;
  }
}

// ===========================================================================
// 16. 展示架（Shelf）侧链状态机与通电快捷栏整排交换
// ===========================================================================
void testShelfSideChainAndHotbarSwap() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.loadChunk(0, 1);
  world.loadChunk(1, 1);

  std::vector<std::string> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &s) {
    sounds.push_back(s.soundId);
  };
  std::vector<std::pair<GameEventId, Pos>> gameEvents;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &) {
    gameEvents.emplace_back(
        id, Pos{static_cast<int>(std::floor(pos.x)),
                static_cast<int>(std::floor(pos.y)),
                static_cast<int>(std::floor(pos.z))});
  };

  auto sideChainOf = [&](Pos p) {
    return world.getBlock(p).getView("side_chain");
  };

  const BlockState poweredNorth =
      Blocks::OAK_SHELF.defaultState()
          .with("facing", "north")
          .with(PropertyKind::Powered, std::uint8_t{1});

  // 1) 放置 1 / 2 / 3 个水平邻接同朝向通电 Shelf 的 side_chain 变化（facing=north）。
  // 用下方红石块真实供电，避免邻接更新时 neighborChanged 把强制置位的 powered=1 熄灭。
  const Pos s1{2, 64, 20};
  const Pos s2{3, 64, 20};
  const Pos s3{4, 64, 20};
  world.setBlock(Pos{2, 63, 20}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  world.setBlock(Pos{3, 63, 20}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  world.setBlock(Pos{4, 63, 20}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  world.setBlock(s1, poweredNorth, 3);
  assert(sideChainOf(s1) == "unconnected");

  world.setBlock(s2, poweredNorth, 3);
  assert(sideChainOf(s1) == "right");
  assert(sideChainOf(s2) == "left");

  world.setBlock(s3, poweredNorth, 3);
  assert(sideChainOf(s1) == "right");
  assert(sideChainOf(s2) == "center");
  assert(sideChainOf(s3) == "left");

  // 辅助快捷栏回调。
  std::array<ItemStack, 9> hotbar{};
  auto makeHotbarCtx = [&](BlockUseContext &ctx, Direction face) {
    ctx.clickedFace = face;
    ctx.hitX = 0.5;
    ctx.hitY = 0.5;
    ctx.getHotbarSlot = [&](int slot) -> ItemStack {
      return (slot >= 0 && slot < 9) ? hotbar[static_cast<std::size_t>(slot)]
                                     : ItemStack{};
    };
    ctx.setHotbarSlot = [&](int slot, ItemStack stack) {
      if (slot >= 0 && slot < 9)
        hotbar[static_cast<std::size_t>(slot)] = std::move(stack);
    };
  };

  // 2) 3 连通电展示架整排交换全部 9 个快捷栏槽位（0..8）。
  {
    auto be1 = shelfEntityAt(world, s1);
    auto be2 = shelfEntityAt(world, s2);
    auto be3 = shelfEntityAt(world, s3);
    // facing=north 时：s3(left, 0..2), s2(center, 3..5), s1(right, 6..8)。
    be3->items = {itemStack("minecraft:stone", 1), itemStack("minecraft:dirt", 1),
                  itemStack("minecraft:cobblestone", 1)};
    be2->items = {itemStack("minecraft:oak_planks", 1),
                  itemStack("minecraft:sand", 1),
                  itemStack("minecraft:gravel", 1)};
    be1->items = {itemStack("minecraft:stick", 1), itemStack("minecraft:apple", 1),
                  itemStack("minecraft:coal", 1)};
    for (int i = 0; i < 9; ++i)
      hotbar[static_cast<std::size_t>(i)] = itemStack("minecraft:iron_ingot", i + 1);

    BlockUseContext ctx;
    makeHotbarCtx(ctx, Direction::North);
    sounds.clear();
    gameEvents.clear();
    assert(Blocks::OAK_SHELF.useItemOn(world, s2, world.getBlock(s2), ctx));
    assert(hotbar[0].id() == "minecraft:stone");
    assert(hotbar[1].id() == "minecraft:dirt");
    assert(hotbar[2].id() == "minecraft:cobblestone");
    assert(hotbar[3].id() == "minecraft:oak_planks");
    assert(hotbar[4].id() == "minecraft:sand");
    assert(hotbar[5].id() == "minecraft:gravel");
    assert(hotbar[6].id() == "minecraft:stick");
    assert(hotbar[7].id() == "minecraft:apple");
    assert(hotbar[8].id() == "minecraft:coal");
    assert(be3->items[0].id() == "minecraft:iron_ingot" &&
           be3->items[0].count == 1);
    assert(be1->items[2].id() == "minecraft:iron_ingot" &&
           be1->items[2].count == 9);
    assert(std::find(sounds.begin(), sounds.end(),
                     "minecraft:block.shelf.multi_swap") != sounds.end());
    assert(!gameEvents.empty() &&
           gameEvents.back().first == GameEventId::ItemInteractFinish &&
           gameEvents.back().second == s2);
  }

  // 3) 1 连通电展示架仅交换 6..8；2 连通电展示架仅交换 3..8。
  {
    const Pos singlePos{8, 64, 20};
    world.setBlock(Pos{8, 63, 20}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    world.setBlock(singlePos, poweredNorth, 3);
    assert(sideChainOf(singlePos) == "unconnected");
    auto singleBe = shelfEntityAt(world, singlePos);
    singleBe->items = {itemStack("minecraft:diamond", 1),
                       itemStack("minecraft:emerald", 1),
                       itemStack("minecraft:gold_ingot", 1)};
    for (int i = 0; i < 9; ++i)
      hotbar[static_cast<std::size_t>(i)] = itemStack("minecraft:glass", 1);

    BlockUseContext ctx;
    makeHotbarCtx(ctx, Direction::North);
    sounds.clear();
    gameEvents.clear();
    assert(Blocks::OAK_SHELF.useItemOn(
        world, singlePos, world.getBlock(singlePos), ctx));
    for (int i = 0; i < 6; ++i)
      assert(hotbar[static_cast<std::size_t>(i)].id() == "minecraft:glass");
    assert(hotbar[6].id() == "minecraft:diamond");
    assert(hotbar[7].id() == "minecraft:emerald");
    assert(hotbar[8].id() == "minecraft:gold_ingot");
    assert(std::find(sounds.begin(), sounds.end(),
                     "minecraft:block.shelf.multi_swap") != sounds.end());
    assert(!gameEvents.empty() &&
           gameEvents.back().first == GameEventId::ItemInteractFinish);
  }
  {
    const Pos pairA{12, 64, 20};
    const Pos pairB{13, 64, 20};
    world.setBlock(Pos{12, 63, 20}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    world.setBlock(Pos{13, 63, 20}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    world.setBlock(pairA, poweredNorth, 3);
    world.setBlock(pairB, poweredNorth, 3);
    assert(sideChainOf(pairA) == "right");
    assert(sideChainOf(pairB) == "left");
    auto beA = shelfEntityAt(world, pairA);
    auto beB = shelfEntityAt(world, pairB);
    beB->items = {itemStack("minecraft:beef", 1), itemStack("minecraft:porkchop", 1),
                  itemStack("minecraft:chicken", 1)};
    beA->items = {itemStack("minecraft:bread", 1), itemStack("minecraft:apple", 1),
                  itemStack("minecraft:carrot", 1)};
    for (int i = 0; i < 9; ++i)
      hotbar[static_cast<std::size_t>(i)] = itemStack("minecraft:clay_ball", 1);

    BlockUseContext ctx;
    makeHotbarCtx(ctx, Direction::North);
    sounds.clear();
    gameEvents.clear();
    assert(Blocks::OAK_SHELF.useItemOn(world, pairA, world.getBlock(pairA), ctx));
    for (int i = 0; i < 3; ++i)
      assert(hotbar[static_cast<std::size_t>(i)].id() == "minecraft:clay_ball");
    assert(hotbar[3].id() == "minecraft:beef");
    assert(hotbar[4].id() == "minecraft:porkchop");
    assert(hotbar[5].id() == "minecraft:chicken");
    assert(hotbar[6].id() == "minecraft:bread");
    assert(hotbar[7].id() == "minecraft:apple");
    assert(hotbar[8].id() == "minecraft:carrot");
    assert(std::find(sounds.begin(), sounds.end(),
                     "minecraft:block.shelf.multi_swap") != sounds.end());
    assert(!gameEvents.empty() &&
           gameEvents.back().first == GameEventId::ItemInteractFinish);
  }

  // 4) 红石断电：中间展示架断电后自身复位 unconnected 并断开左右邻居。
  {
    const Pos u1{2, 64, 24};
    const Pos u2{3, 64, 24};
    const Pos u3{4, 64, 24};
    world.setBlock(Pos{2, 64, 25}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    world.setBlock(Pos{3, 64, 25}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    world.setBlock(Pos{4, 64, 25}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    world.setBlock(u1, poweredNorth, 3);
    world.setBlock(u2, poweredNorth, 3);
    world.setBlock(u3, poweredNorth, 3);
    assert(sideChainOf(u1) == "right");
    assert(sideChainOf(u2) == "center");
    assert(sideChainOf(u3) == "left");

    // 撤除中间红石块 -> u2 断电并复位 unconnected，u1/u3 同步退回 unconnected。
    world.setBlock(Pos{3, 64, 25}, airState(), 3);
    assert(propertyValue(world.getBlock(u2), PropertyKind::Powered, 1) == 0);
    assert(sideChainOf(u2) == "unconnected");
    assert(sideChainOf(u1) == "unconnected");
    assert(sideChainOf(u3) == "unconnected");
  }

  world.observers().soundObserver = nullptr;
  world.observers().gameEventObserver = nullptr;
}

// ===========================================================================
// 17. 8 种存储型 BE 的 buildUpdateTag 协议同步标签与 blockEntitySyncObserver
// ===========================================================================
void testStorageBlockEntityClientSync() {
  auto buildTag = [](const BlockEntity &be) {
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
    assert(desc.clientSynced());
    assert(desc.buildUpdateTag != nullptr);
    nbt::Tag out;
    out.type = 10;
    assert(desc.buildUpdateTag(be, out));
    return out;
  };

  // 1. Sign & HangingSign: front_text / back_text / is_waxed
  {
    SignBlockEntity sign(BlockEntityType::Sign, Pos{1, 64, 1},
                         Blocks::OAK_SIGN.defaultState());
    sign.frontText.setLiteralMessages({"Front", "", "", ""});
    sign.backText.setLiteralMessages({"Back", "", "", ""});
    sign.isWaxed = true;
    const nbt::Tag tag = buildTag(sign);
    assert(tag.get("front_text") != nullptr);
    assert(tag.get("back_text") != nullptr);
    assert(tag.get("is_waxed") && tag.get("is_waxed")->number == 1);

    SignBlockEntity hanging(BlockEntityType::HangingSign, Pos{1, 65, 1},
                            Blocks::OAK_HANGING_SIGN.defaultState());
    hanging.frontText.setLiteralMessages({"Hang", "", "", ""});
    const nbt::Tag hTag = buildTag(hanging);
    assert(hTag.get("front_text") != nullptr);
    assert(hTag.get("back_text") != nullptr);
    assert(hTag.get("is_waxed") != nullptr);
  }

  // 2. Banner: patterns
  {
    BannerBlockEntity banner(Pos{2, 64, 1}, Blocks::WHITE_BANNER.defaultState());
    banner.setPatterns({{"minecraft:stripe_top", "red"}});
    const nbt::Tag tag = buildTag(banner);
    assert(tag.get("patterns") && tag.get("patterns")->list.size() == 1);
  }

  // 3. Skull: profile / note_block_sound
  {
    SkullBlockEntity skull(Pos{3, 64, 1}, Blocks::SKELETON_SKULL.defaultState());
    skull.noteBlockSound = "minecraft:entity.creeper.primed";
    const nbt::Tag tag = buildTag(skull);
    assert(tag.get("note_block_sound") &&
           tag.get("note_block_sound")->text ==
               "minecraft:entity.creeper.primed");
  }

  // 4. Campfire: Items（不含 CookingTimes）
  {
    CampfireBlockEntity campfire(Pos{4, 64, 1}, Blocks::CAMPFIRE.defaultState());
    campfire.items[0] = itemStack("minecraft:beef", 1);
    campfire.cookingProgress[0] = 120;
    campfire.cookingTime[0] = 600;
    const nbt::Tag tag = buildTag(campfire);
    assert(tag.get("Items") && tag.get("Items")->list.size() == 1);
    assert(tag.get("CookingTimes") == nullptr);
  }

  // 5. Shelf: Items + align_items_to_bottom
  {
    ShelfBlockEntity shelf(Pos{5, 64, 1}, Blocks::OAK_SHELF.defaultState());
    shelf.items[1] = itemStack("minecraft:apple", 1);
    shelf.alignItemsToBottom = true;
    const nbt::Tag tag = buildTag(shelf);
    assert(tag.get("Items") && tag.get("Items")->list.size() == 1);
    assert(tag.get("align_items_to_bottom") &&
           tag.get("align_items_to_bottom")->number == 1);
  }

  // 6. BrushableBlock: item / hit_direction
  {
    BrushableBlockEntity brushable(Pos{6, 64, 1},
                                   Blocks::SUSPICIOUS_SAND.defaultState());
    brushable.item = itemStack("minecraft:diamond", 1);
    brushable.hitDirection = Direction::East;
    const nbt::Tag tag = buildTag(brushable);
    assert(tag.get("item") != nullptr);
    assert(tag.get("hit_direction") &&
           tag.get("hit_direction")->number ==
               static_cast<int>(Direction::East));
  }

  // 7. DecoratedPot: sherds
  {
    DecoratedPotBlockEntity pot(Pos{7, 64, 1},
                                Blocks::DECORATED_POT.defaultState());
    pot.sherds = {"minecraft:arms_up_pottery_sherd", "minecraft:brick",
                  "minecraft:brick", "minecraft:prize_pottery_sherd"};
    pot.hasSherds = true;
    const nbt::Tag tag = buildTag(pot);
    assert(tag.get("sherds") && tag.get("sherds")->list.size() == 4);
  }

  // 8. World blockEntitySyncObserver 在修改操作时触发。
  {
    World world;
    world.loadChunk(0, 0);
    std::vector<std::pair<BlockEntityType, Pos>> syncLog;
    world.observers().blockEntitySyncObserver = [&](const BlockEntity &be) {
      syncLog.emplace_back(be.type, be.pos);
    };

    const Pos signPos{1, 65, 2};
    world.setBlock(signPos, Blocks::OAK_SIGN.defaultState(), 3);
    auto signBe = world.getBlockEntity<SignBlockEntity>(signPos);
    assert(signBe != nullptr);
    signBe->frontText.setLiteralMessages({"Sync", "", "", ""});
    ItemStack dye = itemStack("minecraft:red_dye", 1);
    BlockUseContext signCtx;
    signCtx.playerYaw = 180.0f;
    signCtx.heldItem = &dye;
    assert(Blocks::OAK_SIGN.useItemOn(world, signPos, world.getBlock(signPos),
                                      signCtx));
    assert(!syncLog.empty() && syncLog.back().first == BlockEntityType::Sign &&
           syncLog.back().second == signPos);

    syncLog.clear();
    const Pos potPos{3, 65, 2};
    world.setBlock(potPos, Blocks::DECORATED_POT.defaultState(), 3);
    ItemStack stone = itemStack("minecraft:stone", 1);
    BlockUseContext potCtx;
    potCtx.heldItem = &stone;
    assert(Blocks::DECORATED_POT.useItemOn(world, potPos,
                                           world.getBlock(potPos), potCtx));
    assert(!syncLog.empty() &&
           syncLog.back().first == BlockEntityType::DecoratedPot &&
           syncLog.back().second == potPos);

    syncLog.clear();
    const Pos shelfPos{5, 65, 2};
    world.setBlock(shelfPos,
                   Blocks::OAK_SHELF.defaultState().with("facing", "south"), 3);
    ItemStack stick = itemStack("minecraft:stick", 1);
    BlockUseContext shelfCtx;
    shelfCtx.clickedFace = Direction::South;
    shelfCtx.hitX = 0.1;
    shelfCtx.hitY = 0.5;
    shelfCtx.heldItem = &stick;
    assert(Blocks::OAK_SHELF.useItemOn(world, shelfPos,
                                       world.getBlock(shelfPos), shelfCtx));
    assert(!syncLog.empty() && syncLog.back().first == BlockEntityType::Shelf &&
           syncLog.back().second == shelfPos);

    world.observers().blockEntitySyncObserver = nullptr;
  }
}

} // namespace

int main() {
  testSignTextRoundTrip();
  testSignInteraction();
  testBannerSkullBedRoundTrip();
  testCampfireBehaviour();
  testBeehiveRoundTrip();
  testLecternBehaviour();
  testJukeboxBehaviour();
  testDecoratedPotBehaviour();
  testChiseledBookshelfBehaviour();
  testShelfBehaviour();
  testBrushableBehaviour();
  testCopperGolemStatueBehaviour();
  testAutoEnsureOnPlace();
  testNullBlockEntityAnalogOutputSafe();
  testStorageUseItemOnConsumptionFlags();
  testDecoratedPotNegativeY();
  testComponentsPreservedOnPotAndBrushable();
  testPlainVanillaDiscAndBookOnJukeboxAndLectern();
  testBlockEventDispatchAndAllBlockEntities();
  testCampfireCookingLifecycle();
  testBeeAndBeehiveLifecycle();
  testShelfSideChainAndHotbarSwap();
  testStorageBlockEntityClientSync();
  std::cout << "storage_block_entities_tests passed!\n";
  return 0;
}
