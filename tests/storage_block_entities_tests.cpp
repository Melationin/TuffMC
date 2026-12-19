#include "tuff/world/entity/entity.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
  components->setExtra("minecraft:jukebox_playable",
      nbt::Tag::makeString(songId));
  disc.components = components;
  return disc;
}

ItemStack makeBook(std::string_view itemId, std::string_view contentComponent,
                   int pages) {
  ItemStack book = itemStack(itemId, 1);
  auto components = book.components
                        ? std::make_shared<ItemComponentData>(*book.components)
                        : std::make_shared<ItemComponentData>();
  nbt::Tag content = nbt::Tag::makeCompound();
  nbt::Tag pagesTag = nbt::Tag::makeList(8);
  for (int i = 0; i < pages; ++i) {
    pagesTag.asList().push_back(nbt::Tag::makeString("page " + std::to_string(i)));
  }
  content.put("pages", std::move(pagesTag));
  components->setExtra(contentComponent, std::move(content));
  book.components = components;
  return book;
}

nbt::Tag makeTag(std::string_view id) {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("id", nbt::Tag::makeString(id));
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "front_text",
                                     "back_text", "is_waxed"}));
    const nbt::Tag *front = saved.get("front_text");
    assert(front && front->asCompound().keys() ==
                        (std::vector<std::string>{"messages", "color",
                                                  "has_glowing_text"}));
    assert(front->get("messages")->asList().size() == 4);
    assert(front->get("messages")->listElementType() == 8);
    assert(front->get("color")->asStringView() == "black");
    assert(front->get("has_glowing_text")->asNumber() == 0);
    assert(saved.get("is_waxed")->asNumber() == 0);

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
    assert(again->frontText.messages[0].asStringView() == "Hello");
    assert(again->frontText.messages[3].asStringView() == "Line 4");
    assert(again->backText.messages[0].asStringView() == "Back");
    assert(!again->backText.hasGlowingText);
  }

  // --- 复合标签 Component（带样式）：保持原样，且列表元素类型统一为 10 ---
  {
    nbt::Tag tag = makeTag("minecraft:sign");
    nbt::Tag front = nbt::Tag::makeCompound();
    nbt::Tag messages = nbt::Tag::makeList(10);
    for (int i = 0; i < 4; ++i) {
      nbt::Tag line = nbt::Tag::makeCompound();
      line.put("text", nbt::Tag::makeString(i == 0 ? "Styled" : ""));
      messages.asList().push_back(std::move(line));
    }
    front.put("messages", std::move(messages));
    tag.put("front_text", std::move(front));

    auto sign = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(tag, signState));
    assert(sign && sign->frontText.hasMessage());
    const nbt::Tag saved = saveBlockEntityWithId(*sign);
    assert(saved.get("front_text")->get("messages")->listElementType() == 10);
    assert(saved.get("front_text")->get("messages")->asList().size() == 4);
  }

  // --- messages 长度不是 4：整棵保留（原版会丢弃该 BE，我们选择不丢数据） ---
  {
    nbt::Tag tag = makeTag("minecraft:sign");
    nbt::Tag front = nbt::Tag::makeCompound();
    nbt::Tag messages = nbt::Tag::makeList(8);
    for (const char *line : {"only two", "lines"}) {
      messages.asList().push_back(nbt::Tag::makeString(line));
    }
    front.put("messages", std::move(messages));
    tag.put("front_text", std::move(front));

    auto sign = blockEntityCast<SignBlockEntity>(
        loadBlockEntityFromNbt(tag, signState));
    assert(sign && sign->frontText.rawFallback);
    const nbt::Tag saved = saveBlockEntityWithId(*sign);
    assert(saved.get("front_text")->get("messages")->asList().size() == 2);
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
    banner->customName = nbt::Tag::makeString("My Banner");
    auto again = reload<BannerBlockEntity>(*banner, bannerState);
    assert(again);
    assert(again->getPatterns().size() == 2);
    assert(again->getPatterns()[0].patternId == "minecraft:base");
    assert(again->getPatterns()[1].color == "red");
    assert(again->customName &&
           again->customName->asStringView() == "My Banner");
  }

  // --- 旗帜：非法 patterns 形状整棵保留 ---
  {
    nbt::Tag tag = makeTag("minecraft:banner");
    nbt::Tag patterns =
        nbt::Tag::makeList(8, {nbt::Tag::makeString("minecraft:base")});
    tag.put("patterns", std::move(patterns));
    auto banner = blockEntityCast<BannerBlockEntity>(
        loadBlockEntityFromNbt(tag, bannerState));
    assert(banner && banner->rawPatterns);
    const nbt::Tag saved = saveBlockEntityWithId(*banner);
    assert(saved.get("patterns")->listElementType() == 8);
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

    nbt::Tag profile = nbt::Tag::makeCompound();
    profile.put("name", nbt::Tag::makeString("Notch"));
    skull->profile = std::move(profile);
    skull->noteBlockSound = "minecraft:block.note_block.imitate.zombie";
    skull->customName = nbt::Tag::makeString("Trophy");

    auto again = reload<SkullBlockEntity>(*skull, skullState);
    assert(again);
    assert(again->getOwnerProfile() != nullptr);
    assert(again->getOwnerProfile()->get("name")->asStringView() == "Notch");
    assert(again->getNoteBlockSound() &&
           *again->getNoteBlockSound() ==
               "minecraft:block.note_block.imitate.zombie");
    assert(again->customName && again->customName->asStringView() == "Trophy");
  }

  // --- 床：没有 saveAdditional，NBT 里没有 color ---
  {
    const BlockState bedState = Blocks::RED_BED.defaultState();
    auto bed = std::make_shared<BedBlockEntity>(Pos{4, 64, 4}, bedState);
    assert(bed->getColor() == "red");
    const nbt::Tag saved = saveBlockEntityWithId(*bed);
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z"}));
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "Items",
                                     "CookingTimes", "CookingTotalTimes"}));
    assert(saved.get("Items")->asList().size() == 2);
    assert(saved.get("Items")->listElementType() == 10);
    assert(saved.get("CookingTimes")->type() == 11);
    assert(saved.get("CookingTimes")->asInts().size() == 4);
    assert(saved.get("CookingTimes")->asInts()[2] == 120);
    assert(saved.get("CookingTotalTimes")->asInts()[0] == 600);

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
    assert(saved.get("Items")->asList().empty());
    assert(saved.get("Items")->listElementType() == 10);
    assert(saved.get("CookingTimes")->asInts().size() == 4);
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "bees"}));
    assert(saved.get("bees")->type() == 9);
    assert(saved.get("bees")->listElementType() == 10);
    assert(saved.get("bees")->asList().empty());
    assert(saved.get("flower_pos") == nullptr);
  }

  // --- 有蜜蜂 + 花朵位置：flower_pos 是 IntArray[3] ---
  {
    auto hive = std::make_shared<BeehiveBlockEntity>(Pos{2, 64, 2}, hiveState);
    nbt::Tag occupant = nbt::Tag::makeCompound();
    nbt::Tag entityData = nbt::Tag::makeCompound();
    entityData.put("id", nbt::Tag::makeString("minecraft:bee"));
    occupant.put("entity_data", std::move(entityData));
    occupant.put("ticks_in_hive", nbt::Tag::makeInt(42));
    occupant.put("min_ticks_in_hive", nbt::Tag::makeInt(600));
    hive->bees.push_back(std::move(occupant));
    hive->flowerPos = std::array<int, 3>{10, 64, 20};

    auto again = reload<BeehiveBlockEntity>(*hive, hiveState);
    assert(again);
    assert(again->occupantCount() == 1);
    assert(again->bees[0].get("entity_data")->get("id")->asStringView() ==
           "minecraft:bee");
    assert(again->bees[0].get("ticks_in_hive")->asNumber() == 42);
    assert(again->flowerPos.has_value());
    assert((*again->flowerPos)[0] == 10);
    assert((*again->flowerPos)[1] == 64);
    assert((*again->flowerPos)[2] == 20);
    const nbt::Tag saved = saveBlockEntityWithId(*again);
    assert(saved.get("flower_pos")->type() == 11);
    assert(saved.get("flower_pos")->asInts().size() == 3);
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z"}));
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
    assert(saved.get("Page")->type() == 3);
    assert(saved.get("Page")->asNumber() == 0);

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
    tag.put("Book", std::move(book));
    tag.put("Page", nbt::Tag::makeInt(99));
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z"}));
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
    assert(saved.get("ticks_since_song_started")->type() == 4);
    assert(saved.get("ticks_since_song_started")->asNumber() == 1234);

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
    tag.put("RecordItem", std::move(record));
    // `minecraft:11` 长度 71 秒 → 1420 刻 + 20 = 1440 刻结束；这里给 999999。
    tag.put("ticks_since_song_started", nbt::Tag::makeLong(999999));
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z"}));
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
    assert(saved.get("sherds")->type() == 9);
    assert(saved.get("sherds")->listElementType() == 8);
    // 4 面都参与（最后一面非空），中间的 brick 也写出。
    assert(saved.get("sherds")->asList().size() == 4);
    assert(saved.get("sherds")->asList()[0].asStringView() ==
           "minecraft:angler_pottery_sherd");
    assert(saved.get("sherds")->asList()[1].asStringView() ==
           "minecraft:brick");
    assert(saved.get("sherds")->asList()[3].asStringView() ==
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
    assert(saved.get("sherds")->asList().size() == 1);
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
    assert(saved.asCompound().keys() == (std::vector<std::string>{
                                            "id", "x", "y", "z", "Items",
                                            "last_interacted_slot"}));
    assert(saved.get("Items") != nullptr);
    assert(saved.get("Items")->asList().empty());
    assert(saved.get("Items")->listElementType() == 10);
    assert(saved.get("last_interacted_slot")->type() == 3);
    assert(saved.get("last_interacted_slot")->asNumber() == -1);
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z", "Items",
                                     "align_items_to_bottom"}));
    assert(saved.get("Items") != nullptr);
    assert(saved.get("Items")->asList().empty());
    assert(saved.get("align_items_to_bottom")->type() == 1);
    assert(saved.get("align_items_to_bottom")->asNumber() == 0);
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

  // --- 交互：单格整组交换（未通电，S3D-P1-10） ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{3, 64, 3};
    const BlockState state = shelfState.with("facing", "south");
    world.setBlock(pos, state, 3);
    auto shelf = world.getBlockEntity<ShelfBlockEntity>(pos);
    assert(shelf != nullptr);

    std::array<ItemStack, 9> hotbar{};
    hotbar[0] = itemStack("minecraft:stick", 8);
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1; // column 0, row 0 → slot 0
    ctx.hitY = 0.5;
    ctx.selectedHotbarSlot = 0;
    ctx.heldItem = &hotbar[0];
    ctx.getHotbarSlot = [&](int s) { return hotbar[static_cast<std::size_t>(s)]; };
    ctx.setHotbarSlot = [&](int s, ItemStack st) {
      hotbar[static_cast<std::size_t>(s)] = std::move(st);
    };
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    assert(shelf->items[0].id() == "minecraft:stick");
    assert(shelf->items[0].count == 8);
    assert(hotbar[0].empty());

    // 再交换：整组木棍回到选中快捷栏槽位（不掉到世界），苹果进入展示架。
    hotbar[0] = itemStack("minecraft:apple", 3);
    ctx.heldItem = &hotbar[0];
    const std::size_t before = world.log.size();
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                 world.getBlock(pos), ctx));
    assert(shelf->items[0].id() == "minecraft:apple" &&
           shelf->items[0].count == 3);
    assert(hotbar[0].id() == "minecraft:stick" && hotbar[0].count == 8);
    bool droppedStick = false;
    for (std::size_t i = before; i < world.log.size(); ++i) {
      if (world.log[i].kind == "entity_spawn" &&
          world.log[i].detail == "minecraft:item:minecraft:stick")
        droppedStick = true;
    }
    assert(!droppedStick);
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
    assert(saved.asCompound().keys() ==
           (std::vector<std::string>{"id", "x", "y", "z"}));
    assert(saved.get("item") == nullptr);
    assert(saved.get("hit_direction") == nullptr);
    assert(!brushable->hitDirection.has_value());
  }

  // --- S3D-P2-5：item 持久化，瞬态 hit_direction 不写入普通存档（仅进 updateTag 与 loadAdditional） ---
  {
    auto brushable =
        std::make_shared<BrushableBlockEntity>(Pos{2, 64, 2}, sandState);
    brushable->item = itemStack("minecraft:archer_pottery_sherd", 1);
    brushable->hitDirection = Direction::East;
    const nbt::Tag saved = saveBlockEntityWithId(*brushable);
    assert(saved.get("item") != nullptr);
    assert(saved.get("hit_direction") == nullptr);
    auto again = reload<BrushableBlockEntity>(*brushable, sandState);
    assert(again);
    assert(again->item.id() == "minecraft:archer_pottery_sherd");
    assert(!again->hitDirection.has_value());

    // 客户端同步 updateTag 保留 hit_direction（TAG_Byte）与 item。
    nbt::Tag updateTag = nbt::Tag::makeCompound();
    assert(blockEntityTypeDesc(BlockEntityType::BrushableBlock)
               .buildUpdateTag(*brushable, updateTag));
    assert(updateTag.get("item") != nullptr);
    assert(updateTag.get("hit_direction") != nullptr);
    assert(updateTag.get("hit_direction")->type() == 1);
    assert(updateTag.get("hit_direction")->asNumber() ==
           static_cast<std::int8_t>(Direction::East));

    // loadAdditional 仍可从同步/旧存档标签读回 hit_direction，再次普通保存时不回写也不泄漏进 extraNbt。
    nbt::Tag withHitDir = saved;
    withHitDir.put(
        "hit_direction",
        nbt::Tag::makeByte(static_cast<std::int8_t>(Direction::East)));
    auto loadedSync = blockEntityCast<BrushableBlockEntity>(
        loadBlockEntityFromNbt(withHitDir, sandState));
    assert(loadedSync);
    assert(loadedSync->hitDirection.has_value() &&
           *loadedSync->hitDirection == Direction::East);
    const nbt::Tag resaved = saveBlockEntityWithId(*loadedSync);
    assert(resaved.get("hit_direction") == nullptr);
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
  assert(saved.asCompound().keys() ==
         (std::vector<std::string>{"id", "x", "y", "z"}));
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

  // Shelf: 直接经选中快捷栏槽位整组互换，不走 consumeHeldItem 通用扣 1。
  {
    const Pos pos{11, 65, 1};
    world.setBlock(pos, Blocks::OAK_SHELF.defaultState().with("facing", "south"),
                   3);
    ItemStack selected = itemStack(Items::STICK, 4);
    bool consumed = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1;
    ctx.hitY = 0.5;
    ctx.selectedHotbarSlot = 0;
    ctx.heldItem = &selected;
    ctx.consumeHeldItem = &consumed;
    ctx.getHotbarSlot = [&](int s) { return s == 0 ? selected : ItemStack{}; };
    ctx.setHotbarSlot = [&](int s, ItemStack st) {
      if (s == 0)
        selected = std::move(st);
    };
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(!consumed);
    assert(selected.empty());

    // 空手点击取下：整组回到选中快捷栏槽位，consumeHeldItem 保持 false。
    ctx.heldItem = nullptr;
    consumed = false;
    assert(world.getBlock(pos).block().useItemOn(world, pos,
                                                  world.getBlock(pos), ctx));
    assert(!consumed);
    assert(selected.is(Items::STICK) && selected.count == 4);

    // 通电状态且未提供快捷栏回调：返回 true 且不消耗手持物品。
    world.setBlock(pos,
                   Blocks::OAK_SHELF.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::Powered, std::uint8_t{1}),
                   3);
    ctx.getHotbarSlot = {};
    ctx.setHotbarSlot = {};
    ctx.heldItem = &selected;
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
    nbt::Tag tag = nbt::Tag::makeCompound();
    tag.put("id", nbt::Tag::makeString(id));
    tag.put("x", nbt::Tag::makeInt(4));
    tag.put("y", nbt::Tag::makeInt(64));
    tag.put("z", nbt::Tag::makeInt(4));

    nbt::Tag comps = nbt::Tag::makeCompound();
    comps.put("minecraft:custom_name", nbt::Tag::makeString(note));
    tag.put("components", std::move(comps));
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
    assert(comps->get("minecraft:custom_name")->asStringView() == "PotName");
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
    assert(comps->get("minecraft:custom_name")->asStringView() == "SandName");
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

    // Projectile hit rings bell via hit.direction on a valid face/height.
    const Pos projBellPos{12, 64, 12};
    world.setBlock(projBellPos,
                   Blocks::BELL.defaultState().with("facing", "west"), 3);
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

  // 4. MobSpawner (SpawnerBlockEntity) & EndGateway triggerEvent.
  {
    const Pos spawnerPos{4, 64, 14};
    world.rawSetBlock(spawnerPos, Blocks::SPAWNER.defaultState());
    auto spawnerBe =
        blockEntityTypeDesc(BlockEntityType::MobSpawner)
            .create(spawnerPos, Blocks::SPAWNER.defaultState());
    world.setBlockEntity(spawnerBe);

    // Server-side onEventTriggered returns true for event 1 so protocol
    // broadcast fires, without clobbering server's spawnDelay (vanilla only
    // resets spawnDelay to minSpawnDelay on the client).
    auto spawner = blockEntityCast<SpawnerBlockEntity>(spawnerBe.get());
    assert(spawner != nullptr);
    const std::int16_t initialDelay = spawner->spawnDelay;
    assert(Blocks::SPAWNER.triggerEvent(world, spawnerPos,
                                        world.getBlock(spawnerPos), 1, 0));
    assert(spawner->spawnDelay == initialDelay);

    spawner->minSpawnDelay = 80;
    spawner->spawnDelay = 345;
    assert(Blocks::SPAWNER.triggerEvent(world, spawnerPos,
                                        world.getBlock(spawnerPos), 1, 0));
    assert(spawner->spawnDelay == 345);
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
  // S3D-P2-3：对应 CampfireBlockEntity.cookTick（CampfireBlockEntity.java:62-76），
  // 烹饪完成仅清空物品槽，保留 cookingProgress 与 cookingTime。
  assert(cookCampfire->cookingProgress[0] == 600);
  assert(cookCampfire->cookingTime[0] == 600);
  {
    const nbt::Tag savedAfterCook = saveBlockEntityWithId(*cookCampfire);
    assert(savedAfterCook.get("CookingTimes")->asInts()[0] == 600);
    assert(savedAfterCook.get("CookingTotalTimes")->asInts()[0] == 600);
  }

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

  // S3D-P2-3：熄灭后 cooldownTick 继续递减空槽残留的 cookingProgress；再次 placeFood 时重置为 0。
  world.setBlock(
      cookPos,
      Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit, std::uint8_t{0}),
      3);
  world.tick();
  assert(cookCampfire->cookingProgress[0] == 598);
  assert(cookCampfire->cookingTime[0] == 600);
  world.setBlock(
      cookPos,
      Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit, std::uint8_t{1}),
      3);
  {
    ItemStack beef2 = itemStack("minecraft:beef", 1);
    assert(cookCampfire->placeFood(world, cookPos, beef2, false));
    assert(cookCampfire->cookingProgress[0] == 0);
    assert(cookCampfire->cookingTime[0] == 600);
  }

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

    nbt::Tag nbtIn = nbt::Tag::makeCompound();
    auto putInt = [&](const char *k, int type, std::int64_t val) {
      nbtIn.put(k, nbt::Tag::makeIntKind(static_cast<std::uint8_t>(type), val));
    };
    auto putIntArray = [&](const char *k, std::initializer_list<std::int32_t> v) {
      nbtIn.put(k, nbt::Tag::makeIntArray(std::vector<std::int32_t>(v)));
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

    nbt::Tag nbtOut = nbt::Tag::makeCompound();
    bee->addAdditionalSaveData(nbtOut);
    assert(nbtOut.get("HasNectar") && nbtOut.get("HasNectar")->asNumber() == 1);
    assert(nbtOut.get("HasStung") && nbtOut.get("HasStung")->asNumber() == 1);
    assert(nbtOut.get("TicksSincePollination") &&
           nbtOut.get("TicksSincePollination")->asNumber() == 123);
    assert(nbtOut.get("CannotEnterHiveTicks") &&
           nbtOut.get("CannotEnterHiveTicks")->asNumber() == 350);
    assert(nbtOut.get("hive_pos") &&
           nbtOut.get("hive_pos")->asInts() ==
               (std::vector<std::int32_t>{10, 64, 12}));
    assert(nbtOut.get("flower_pos") &&
           nbtOut.get("flower_pos")->asInts() ==
               (std::vector<std::int32_t>{14, 65, 16}));
    assert(nbtOut.get("AngerTime") &&
           nbtOut.get("AngerTime")->asNumber() == 420);

    std::string err;
    nbt::Tag encoded = entity_codec::encodeEntityNbt(*bee, err);
    assert(err.empty() && encoded.type() == 10);
    assert(encoded.get("HasNectar") &&
           encoded.get("HasNectar")->asNumber() == 1);
    assert(encoded.get("HasStung") && encoded.get("HasStung")->asNumber() == 1);
    assert(encoded.get("TicksSincePollination") &&
           encoded.get("TicksSincePollination")->asNumber() == 123);
    assert(encoded.get("CannotEnterHiveTicks") &&
           encoded.get("CannotEnterHiveTicks")->asNumber() == 350);
    assert(encoded.get("hive_pos") && encoded.get("flower_pos"));
    assert(encoded.get("AngerTime") &&
           encoded.get("AngerTime")->asNumber() == 420);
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

    // 独立蜂巢：晴朗白天按 `ticksInHive++ > minTicksInHive`（2400）在第 2402 刻自动释放并增加 honey_level。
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

    for (int t = 0; t < 2400; ++t) {
      world.tick();
    }
    assert(relHive->occupantCount() == 1);
    assert(relHive->bees[0].get("ticks_in_hive")->asNumber() == 2400);
    world.tick(); // 第 2401 tick：2400 > 2400 为假，递增为 2401 仍不出巢
    assert(relHive->occupantCount() == 1);
    assert(relHive->bees[0].get("ticks_in_hive")->asNumber() == 2401);

    sounds.clear();
    world.tick(); // 第 2402 tick：2401 > 2400 为真，递增为 2402 后释放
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
    nbt_util::putTag(hive->bees[0], "ticks_in_hive", nbt_util::intTag(3, 2401));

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

    // 邻接普通火经 beehiveUpdateShape 立即以 Emergency 释放（S3D-P1-28）。
    world.setBlock(Pos{11, 64, 10}, Blocks::FIRE.defaultState(), 3);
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
    // S3D-P1-16: BeehiveBlockEntity.emptyAllLivingFromHive calls bee.setTarget(player)
    // without starting the persistent anger timer synchronously; NeutralMob updates
    // persistent anger on the bee's next AI tick.
    assert(releasedAngryBee->getTarget().get() == player.get());
    assert(!releasedAngryBee->isAngry());
    releasedAngryBee->customServerAiStep(world);
    assert(releasedAngryBee->isAngry());
    assert(releasedAngryBee->isAngryAt(*player, world));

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
    // S3D-P1-11：每个参与的通电展示架在各自位置发出 EntityInteract（而非单个 ItemInteractFinish）。
    assert(gameEvents.size() == 3);
    assert(gameEvents[0].first == GameEventId::EntityInteract &&
           gameEvents[0].second == s3);
    assert(gameEvents[1].first == GameEventId::EntityInteract &&
           gameEvents[1].second == s2);
    assert(gameEvents[2].first == GameEventId::EntityInteract &&
           gameEvents[2].second == s1);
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
    assert(gameEvents.size() == 1 &&
           gameEvents[0].first == GameEventId::EntityInteract &&
           gameEvents[0].second == singlePos);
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
    assert(gameEvents.size() == 2 &&
           gameEvents[0].first == GameEventId::EntityInteract &&
           gameEvents[0].second == pairB &&
           gameEvents[1].first == GameEventId::EntityInteract &&
           gameEvents[1].second == pairA);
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
    nbt::Tag out = nbt::Tag::makeCompound();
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
    assert(tag.get("is_waxed") && tag.get("is_waxed")->asNumber() == 1);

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
    assert(tag.get("patterns") && tag.get("patterns")->asList().size() == 1);
  }

  // 3. Skull: profile / note_block_sound
  {
    SkullBlockEntity skull(Pos{3, 64, 1}, Blocks::SKELETON_SKULL.defaultState());
    skull.noteBlockSound = "minecraft:entity.creeper.primed";
    const nbt::Tag tag = buildTag(skull);
    assert(tag.get("note_block_sound") &&
           tag.get("note_block_sound")->asStringView() ==
               "minecraft:entity.creeper.primed");
  }

  // 4. Campfire: Items（不含 CookingTimes）
  {
    CampfireBlockEntity campfire(Pos{4, 64, 1}, Blocks::CAMPFIRE.defaultState());
    campfire.items[0] = itemStack("minecraft:beef", 1);
    campfire.cookingProgress[0] = 120;
    campfire.cookingTime[0] = 600;
    const nbt::Tag tag = buildTag(campfire);
    assert(tag.get("Items") && tag.get("Items")->asList().size() == 1);
    assert(tag.get("CookingTimes") == nullptr);
  }

  // 5. Shelf: Items + align_items_to_bottom
  {
    ShelfBlockEntity shelf(Pos{5, 64, 1}, Blocks::OAK_SHELF.defaultState());
    shelf.items[1] = itemStack("minecraft:apple", 1);
    shelf.alignItemsToBottom = true;
    const nbt::Tag tag = buildTag(shelf);
    assert(tag.get("Items") && tag.get("Items")->asList().size() == 1);
    assert(tag.get("align_items_to_bottom") &&
           tag.get("align_items_to_bottom")->asNumber() == 1);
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
           tag.get("hit_direction")->asNumber() ==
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
    assert(tag.get("sherds") && tag.get("sherds")->asList().size() == 4);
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

// ===========================================================================
// 18. Track 3-D Batch 2B P1 回归断言（Sign/Campfire/Bell/Lectern/Jukebox/
//     Shelf/ChiseledBookshelf/Beehive/EnderChest）
// ===========================================================================
void testTrack3DParityFixes() {
  // --- S3D-P1-1 / S3D-P1-2 / S3D-P1-3：告示牌点击命令、位置正反面判定与样式保留编辑 ---
  {
    World world;
    world.loadChunk(0, 0);
    world.scoreboard().addObjective("sign_hits", "dummy", "SignHits");

    const Pos wallPos{5, 65, 5};
    const BlockState wallSouth =
        Blocks::OAK_WALL_SIGN.defaultState().with("facing", "south");
    world.setBlock(wallPos, wallSouth, 3);
    auto sign = signEntityAt(world, wallPos);
    assert(sign != nullptr);

    // S3D-P1-2：面向南的墙牌位于北侧贴墙（hitbox 中心 z = 5 + 1/16 = 5.0625）。
    // 玩家站在南侧 (5.5, 65, 6.0) 即使相机斜看 (yaw=90)，位置相对中心仍面向正面。
    assert(signIsFacingFront(wallPos, wallSouth, Vec3{5.5, 65.0, 6.0}));
    assert(!signIsFacingFront(wallPos, wallSouth, Vec3{5.5, 65.0, 4.5}));
    // 站在同一格内、但位于墙牌贴面南侧 (5.5, 65, 5.2) 仍为正面（依赖 hitbox 偏移 1/16）。
    assert(signIsFacingFront(wallPos, wallSouth, Vec3{5.5, 65.0, 5.2}));

    // 挂牌（CeilingHangingSign & WallHangingSign）
    const Pos hangPos{7, 66, 5};
    const BlockState wallHangSouth =
        Blocks::OAK_WALL_HANGING_SIGN.defaultState().with("facing", "south");
    assert(signIsFacingFront(hangPos, wallHangSouth, Vec3{7.5, 66.0, 7.0}));
    assert(!signIsFacingFront(hangPos, wallHangSouth, Vec3{7.5, 66.0, 4.0}));

    // S3D-P1-3：编辑带样式与 click_event 的告示牌行，保留样式并分离 raw / filtered。
    nbt::Tag styledLine = nbt::Tag::makeCompound();
    styledLine.put("text", nbt::Tag::makeString("Click me"));
    styledLine.put("color", nbt::Tag::makeString("gold"));
    styledLine.put("bold", nbt::Tag::makeByte(1));
    nbt::Tag clickEvt = nbt::Tag::makeCompound();
    clickEvt.put("action", nbt::Tag::makeString("run_command"));
    clickEvt.put("command",
                 nbt::Tag::makeString("/scoreboard players add @s sign_hits 1"));
    styledLine.put("click_event", std::move(clickEvt));
    sign->frontText.messages[0] = styledLine;
    sign->frontText.filteredMessages[0] = styledLine;
    sign->frontText.updateMessages({"EditedRaw", "", "", ""},
                                   {"EditedFilt", "", "", ""}, false);
    assert(sign->frontText.messages[0].isCompound());
    assert(sign->frontText.messages[0].get("text")->asStringView() ==
           "EditedRaw");
    assert(sign->frontText.messages[0].get("color")->asStringView() == "gold");
    assert(sign->frontText.messages[0].get("bold")->asNumber() == 1);
    assert(sign->frontText.messages[0].get("click_event") != nullptr);
    assert(sign->frontText.filteredMessages[0].get("text")->asStringView() ==
           "EditedFilt");
    assert(sign->frontText.filteredDiffers());
    assert(signHasClickCommands(*sign, true));

    // S3D-P1-1：useItemOn 涂敷成功执行点击命令，useWithoutItem（未蜡封/已蜡封）均执行点击命令。
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{5.5, 65.0, 6.5}, "SignClicker");
    player->yaw = 90.0f; // 斜看，验证使用位置判定仍命中正面！
    player->creative = false;
    world.addEntity(player);

    ItemStack dye = itemStack(Items::RED_DYE, 1);
    BlockUseContext ctx;
    ctx.sourceEntity = player.get();
    ctx.playerYaw = player->yaw;
    ctx.heldItem = &dye;
    assert(Blocks::OAK_WALL_SIGN.useItemOn(world, wallPos, wallSouth, ctx));
    assert(sign->frontText.color == "red");
    const Score *s1 =
        world.scoreboard().getPlayerScoreInfo("SignClicker", "sign_hits");
    assert(s1 != nullptr && s1->value == 1);

    // 涂蜡并再次点击（useWithoutItem）：即使已蜡封也执行点击命令并播放失败音。
    sign->setWaxed(true);
    ctx.heldItem = nullptr;
    assert(
        Blocks::OAK_WALL_SIGN.useWithoutItem(world, wallPos, wallSouth, ctx));
    const Score *s2 =
        world.scoreboard().getPlayerScoreInfo("SignClicker", "sign_hits");
    assert(s2 != nullptr && s2->value == 2);
  }

  // --- S3D-P1-5：营火 placeFood 保留游戏事件来源实体 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos campPos{2, 64, 2};
    world.setBlock(campPos, Blocks::CAMPFIRE.defaultState(), 3);
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{2.5, 64.0, 3.5}, "Chef");
    player->creative = false;
    world.addEntity(player);

    const Entity *capturedSource = nullptr;
    world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                              const GameEventContext &gctx) {
      if (id == GameEventId::BlockChange)
        capturedSource = gctx.sourceEntity;
    };
    ItemStack beef = itemStack(Items::BEEF, 1);
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &beef;
    ctx.sourceEntity = player.get();
    assert(Blocks::CAMPFIRE.useItemOn(world, campPos, world.getBlock(campPos),
                                      ctx));
    assert(capturedSource == player.get());
    world.observers().gameEventObserver = nullptr;
  }

  // --- S3D-P1-6：钟的弹射物命中校验 isProperHit 且转发玩家来源 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos bellPos{4, 64, 2};
    const BlockState floorNorth = Blocks::BELL.defaultState()
                                      .with("attachment", "floor")
                                      .with("facing", "north");
    world.setBlock(bellPos, floorNorth, 3);
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{4.5, 64.0, 5.5}, "BellArcher");
    world.addEntity(player);

    auto arrow = std::make_shared<Arrow>();
    arrow->setOwner(player.get());
    world.addEntity(arrow);

    const Entity *ringSource = nullptr;
    world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                              const GameEventContext &gctx) {
      if (id == GameEventId::BlockChange)
        ringSource = gctx.sourceEntity;
    };

    // 顶面射击 -> 非法命中，不应敲响。
    BlockHitResult topHit{true, bellPos, Direction::Up, Vec3{4.5, 65.0, 2.5},
                          false};
    assert(!bellOnProjectileHit(world, floorNorth, topHit, *arrow));
    assert(ringSource == nullptr);

    // 高度 > 0.8124 -> 非法命中，不应敲响。
    BlockHitResult highHit{true, bellPos, Direction::North,
                           Vec3{4.5, 64.9, 2.0}, false};
    assert(!bellOnProjectileHit(world, floorNorth, highHit, *arrow));
    assert(ringSource == nullptr);

    // 垂直于 floor 附着轴的侧面 -> 非法命中。
    BlockHitResult sideHit{true, bellPos, Direction::East,
                           Vec3{5.0, 64.5, 2.5}, false};
    assert(!bellOnProjectileHit(world, floorNorth, sideHit, *arrow));
    assert(ringSource == nullptr);

    // 正确轴且高度 <= 0.8124 -> 敲响且 BLOCK_CHANGE 携带玩家拥有者。
    BlockHitResult goodHit{true, bellPos, Direction::South,
                           Vec3{4.5, 64.5, 3.0}, false};
    assert(bellOnProjectileHit(world, floorNorth, goodHit, *arrow));
    assert(ringSource == player.get());
    world.observers().gameEventObserver = nullptr;
  }

  // --- S3D-P1-7：讲台解析成书 selector / score 组件 ---
  {
    World world;
    world.loadChunk(0, 0);
    world.scoreboard().addObjective("gold", "dummy", "Gold");
    world.scoreboard().setScore("Scholar", "gold", 42);
    const Pos lecternPos{6, 64, 2};
    world.setBlock(lecternPos, Blocks::LECTERN.defaultState(), 3);
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{6.5, 64.0, 3.5}, "Scholar");
    world.addEntity(player);

    WrittenBookContent wb;
    wb.title = "Notes";
    wb.author = "Scholar";
    wb.resolved = false;
    wb.pages = {"", ""};
    nbt::Tag p0 = nbt::Tag::makeCompound();
    p0.put("selector", nbt::Tag::makeString("@s"));
    nbt::Tag p1 = nbt::Tag::makeCompound();
    nbt::Tag sc = nbt::Tag::makeCompound();
    sc.put("name", nbt::Tag::makeString("*"));
    sc.put("objective", nbt::Tag::makeString("gold"));
    p1.put("score", std::move(sc));
    wb.rawPageTags = {p0, p1};
    ItemStack book = withItemWrittenBook(itemStack(Items::WRITTEN_BOOK, 1), wb);

    BlockUseContext ctx;
    ctx.heldItem = &book;
    ctx.sourceEntity = player.get();
    assert(Blocks::LECTERN.useItemOn(world, lecternPos,
                                     world.getBlock(lecternPos), ctx));
    auto lectern = lecternEntityAt(world, lecternPos);
    assert(lectern != nullptr && lectern->book.components &&
           lectern->book.components->get<ComponentId::WrittenBookContent>());
    const auto &resolved = *lectern->book.components->get<ComponentId::WrittenBookContent>();
    assert(resolved.resolved);
    assert(resolved.pages.size() == 2);
    assert(resolved.pages[0] == "Scholar");
    assert(resolved.pages[1] == "42");
  }

  // --- S3D-P1-8 / S3D-P1-9：唱片机组件移除、自定义歌曲注册与振动事件 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos jukePos{8, 64, 2};
    world.setBlock(jukePos, Blocks::JUKEBOX.defaultState(), 3);
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{8.5, 64.0, 3.5}, "DJ");
    world.addEntity(player);

    // 移除 `minecraft:jukebox_playable` 后，即使是 music_disc_cat 也不可播放。
    ItemStack strippedDisc = itemStack(Items::MUSIC_DISC_CAT, 1);
    auto strippedComp = std::make_shared<ItemComponentData>();
    strippedComp->markComponentRemoved("minecraft:jukebox_playable");
    strippedDisc.components = strippedComp;
    assert(JukeboxBlockEntity::songIdOf(strippedDisc).empty());
    assert(jukeboxSongIdForStack(world, strippedDisc).empty());
    {
      BlockUseContext ctx;
      ctx.heldItem = &strippedDisc;
      ctx.sourceEntity = player.get();
      assert(!Blocks::JUKEBOX.useItemOn(world, jukePos, world.getBlock(jukePos),
                                        ctx));
    }

    // 自定义注册歌曲：浮点时长 + 自定义比较器输出。
    registerCustomJukeboxSong(
        JukeboxSongDefinition{"custom:test_song", 1.5f, 11, 99});
    ItemStack customDisc = makeDisc("minecraft:stick", "custom:test_song");
    assert(jukeboxSongIdForStack(world, customDisc) == "custom:test_song");

    std::vector<std::pair<GameEventId, const Entity *>> events;
    world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                              const GameEventContext &gctx) {
      events.emplace_back(id, gctx.sourceEntity);
    };
    {
      BlockUseContext ctx;
      ctx.heldItem = &customDisc;
      ctx.sourceEntity = player.get();
      assert(Blocks::JUKEBOX.useItemOn(world, jukePos, world.getBlock(jukePos),
                                       ctx));
    }
    auto juke = jukeboxEntityAt(world, jukePos);
    assert(juke != nullptr && juke->getComparatorOutput() == 11);
    // S3D-P1-9：手动插入同时发出状态上下文 BLOCK_CHANGE（sourceEntity==nullptr）与玩家上下文 BLOCK_CHANGE。
    bool sawStateChange = false;
    bool sawPlayerChange = false;
    for (const auto &[id, src] : events) {
      if (id == GameEventId::BlockChange && src == nullptr)
        sawStateChange = true;
      if (id == GameEventId::BlockChange && src == player.get())
        sawPlayerChange = true;
    }
    assert(sawStateChange && sawPlayerChange);

    // 播放结束（ceil(1.5*20)+20 = 50 刻）后再拆掉唱片机，仍无条件发出 JukeboxStopPlay。
    juke->ticksSinceSongStarted = 50;
    assert(juke->tickSong());
    assert(!juke->isPlaying());
    events.clear();
    world.setBlock(jukePos, airState(), 3);
    bool sawUnconditionalStop = false;
    for (const auto &ev : events) {
      if (ev.first == GameEventId::JukeboxStopPlay)
        sawUnconditionalStop = true;
    }
    assert(sawUnconditionalStop);

    // 手动弹出时发出状态上下文 BLOCK_CHANGE。
    world.setBlock(jukePos, Blocks::JUKEBOX.defaultState(), 3);
    {
      ItemStack catDisc = itemStack(Items::MUSIC_DISC_CAT, 1);
      BlockUseContext ctx;
      ctx.heldItem = &catDisc;
      ctx.sourceEntity = player.get();
      assert(Blocks::JUKEBOX.useItemOn(world, jukePos, world.getBlock(jukePos),
                                       ctx));
    }
    events.clear();
    {
      BlockUseContext ctx;
      ctx.sourceEntity = player.get();
      assert(Blocks::JUKEBOX.useWithoutItem(
          world, jukePos, world.getBlock(jukePos), ctx));
    }
    bool sawEjectBlockChange = false;
    for (const auto &[id, src] : events) {
      if (id == GameEventId::BlockChange && src == nullptr)
        sawEjectBlockChange = true;
    }
    assert(sawEjectBlockChange);

    world.observers().gameEventObserver = nullptr;
    clearCustomJukeboxSongs();
  }

  // --- S3D-P1-10：展示架拒绝副手 + 创造模式空槽保留副本 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos shelfPos{10, 64, 2};
    const BlockState st =
        Blocks::OAK_SHELF.defaultState().with("facing", "south");
    world.setBlock(shelfPos, st, 3);
    auto shelf = shelfEntityAt(world, shelfPos);
    assert(shelf != nullptr);

    ItemStack selected = itemStack(Items::DIAMOND, 12);
    BlockUseContext ctx;
    ctx.creative = true;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1;
    ctx.hitY = 0.5;
    ctx.selectedHotbarSlot = 0;
    ctx.heldItem = &selected;
    ctx.getHotbarSlot = [&](int s) { return s == 0 ? selected : ItemStack{}; };
    ctx.setHotbarSlot = [&](int s, ItemStack stack) {
      if (s == 0)
        selected = std::move(stack);
    };

    // 副手被拒绝。
    assert(!shelfUseItemOnHand(world, shelfPos, st, ctx, true));
    assert(shelf->items[0].empty());

    // 创造模式放进空槽：展示架得到整组 12 个，快捷栏保留副本 12 个。
    assert(shelfUseItemOnHand(world, shelfPos, st, ctx, false));
    assert(shelf->items[0].is(Items::DIAMOND) && shelf->items[0].count == 12);
    assert(selected.is(Items::DIAMOND) && selected.count == 12);
  }

  // --- S3D-P1-12：雕纹书架按 SLOT_OCCUPIED_PROPERTIES 门控 ---
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{12, 64, 2};
    // 槽 0 在方块状态里标记 occupied=true，但 BE 槽为空 -> 拒绝插入。
    const BlockState desyncOccupied =
        Blocks::CHISELED_BOOKSHELF.defaultState()
            .with("facing", "south")
            .with(PropertyKind::Slot0Occupied, std::uint8_t{1});
    world.setBlock(pos, desyncOccupied, 3);
    ItemStack book = itemStack(Items::BOOK, 1);
    BlockUseContext ctx;
    ctx.clickedFace = Direction::South;
    ctx.hitX = 0.1;
    ctx.hitY = 0.9; // row 0, col 0 -> slot 0
    ctx.heldItem = &book;
    assert(!Blocks::CHISELED_BOOKSHELF.useItemOn(world, pos, desyncOccupied,
                                                 ctx));

    // 槽 0 在方块状态里标记 occupied=false，但 BE 槽非空 -> useWithoutItem 不取出，useItemOn 允许写入。
    const BlockState desyncEmpty =
        Blocks::CHISELED_BOOKSHELF.defaultState()
            .with("facing", "south")
            .with(PropertyKind::Slot0Occupied, std::uint8_t{0});
    world.setBlock(pos, desyncEmpty, 3);
    auto shelf = chiseledBookshelfEntityAt(world, pos);
    assert(shelf != nullptr);
    shelf->items[0] = itemStack(Items::ENCHANTED_BOOK, 1);
    ctx.heldItem = nullptr;
    assert(Blocks::CHISELED_BOOKSHELF.useWithoutItem(world, pos, desyncEmpty,
                                                     ctx));
    assert(shelf->items[0].is(Items::ENCHANTED_BOOK)); // 未被取出
    ctx.heldItem = &book;
    assert(Blocks::CHISELED_BOOKSHELF.useItemOn(world, pos, desyncEmpty, ctx));
    assert(shelf->items[0].is(Items::BOOK));
    assert(propertyValue(world.getBlock(pos), PropertyKind::Slot0Occupied, 0) ==
           1);
  }

  // --- S3D-P1-28 / 29 / 30 / 31：蜂箱火焰/熔岩、同刻蜜量、战利品表与副手采集、4 格激怒距离 ---
  {
    World world;
    world.loadChunk(0, 0);
    world.setDayTime(6000);
    world.weather().raining = false;
    world.weather().clearWeatherTime = 20000;

    // S3D-P1-28：SOUL_FIRE 与 LAVA 不疏散；对角普通火不在 serverTick 疏散，在 setChanged 疏散。
    const Pos hivePos{2, 65, 10};
    world.setBlock(hivePos,
                   Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
    auto hive = beehiveEntityAt(world, hivePos);
    assert(hive != nullptr);
    auto b1 = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{2.5, 65.5, 11.5}));
    assert(hive->addOccupant(world, hivePos, *b1, false));
    world.setBlock(Pos{3, 65, 10}, Blocks::SOUL_FIRE.defaultState(), 3);
    world.setBlock(Pos{1, 65, 10}, Blocks::LAVA.defaultState(), 3);
    world.tick();
    assert(hive->occupantCount() == 1);
    assert(!BeehiveBlockEntity::isFireNearby(world, hivePos));

    // 对角普通火：不触发相邻 updateShape，且 serverTick 不扫描 -> 蜜蜂留在巢内，直到 setChanged。
    world.rawSetBlock(Pos{3, 66, 11}, Blocks::FIRE.defaultState());
    world.tick();
    assert(hive->occupantCount() == 1);
    assert(BeehiveBlockEntity::isFireNearby(world, hivePos));
    hive->setChanged(world, hivePos);
    assert(hive->occupantCount() == 0);
    world.rawSetBlock(Pos{3, 66, 11}, airState());
    world.rawSetBlock(Pos{3, 65, 10}, airState());
    world.rawSetBlock(Pos{1, 65, 10}, airState());

    // S3D-P2-4 / S3B-P2-4：无花蜜占格（min_ticks_in_hive=600）从 0 开始在第 602 刻释放（而非第 600 刻）。
    {
      World minWorld;
      minWorld.loadChunk(0, 0);
      minWorld.rules.spawnMobs = false;
      minWorld.setDayTime(6000);
      minWorld.weather().raining = false;
      minWorld.weather().clearWeatherTime = 20000;
      const Pos minHivePos{4, 65, 10};
      minWorld.setBlock(
          minHivePos, Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
      auto minHive = beehiveEntityAt(minWorld, minHivePos);
      assert(minHive != nullptr);
      auto plainBee = std::dynamic_pointer_cast<Bee>(
          createEntityById(minWorld, "minecraft:bee", Vec3{4.5, 65.5, 11.5}));
      assert(minHive->addOccupant(minWorld, minHivePos, *plainBee, false));
      for (int t = 0; t < 600; ++t)
        minWorld.tick();
      assert(minHive->occupantCount() == 1);
      assert(minHive->bees[0].get("ticks_in_hive")->asNumber() == 600);
      minWorld.tick(); // tick 601: 600 > 600 false -> stored 601
      assert(minHive->occupantCount() == 1);
      assert(minHive->bees[0].get("ticks_in_hive")->asNumber() == 601);
      // 先测出入口被阻挡时第 602 刻仍递增并保存为 602，然后打开阻挡立刻释放。
      minWorld.setBlock(Pos{4, 65, 11}, Blocks::STONE.defaultState(), 3);
      minWorld.tick(); // tick 602: 601 > 600 true -> stored 602，但前方被阻挡
      assert(minHive->occupantCount() == 1);
      assert(minHive->bees[0].get("ticks_in_hive")->asNumber() == 602);
      minWorld.setBlock(Pos{4, 65, 11}, airState(), 3);
      minWorld.tick();
      assert(minHive->occupantCount() == 0);
    }

    // S3D-P1-29：同一刻 2 只采蜜蜂出巢均使用刻初捕获的 honey_level=0，不累加到 2。
    const Pos multiHivePos{6, 65, 10};
    world.setSeed(1); // 固定种子避免命中 1% 额外 +2 概率
    world.setBlock(multiHivePos,
                   Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
    auto multiHive = beehiveEntityAt(world, multiHivePos);
    assert(multiHive != nullptr);
    auto nb1 = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{6.5, 65.5, 11.5}));
    auto nb2 = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{6.5, 65.5, 11.5}));
    nb1->setHasNectar(true);
    nb2->setHasNectar(true);
    assert(multiHive->addOccupant(world, multiHivePos, *nb1, true));
    assert(multiHive->addOccupant(world, multiHivePos, *nb2, true));
    nbt_util::putTag(multiHive->bees[0], "ticks_in_hive",
                     nbt_util::intTag(3, 2401));
    nbt_util::putTag(multiHive->bees[1], "ticks_in_hive",
                     nbt_util::intTag(3, 2401));
    world.tick();
    assert(multiHive->occupantCount() == 0);
    assert(propertyValue(world.getBlock(multiHivePos), PropertyKind::HoneyLevel,
                         0) == 1);

    // S3D-P1-30：minecraft:harvest/beehive 战利品表 + 副手剪刀耗耐久 + 最后一个玻璃瓶原地替换。
    std::string lootErr;
    auto lootReg = std::make_shared<LootTableRegistry>();
    const bool loaded = lootReg->loadSingleJson(
        "minecraft:harvest/beehive",
        R"({"type":"minecraft:block_interact","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:diamond","functions":[{"function":"minecraft:set_count","count":2}]}]}]})",
        lootErr);
    assert(loaded);
    world.setLootTables(lootReg);

    const Pos lootHivePos{10, 66, 10};
    world.setBlock(Pos{10, 64, 10},
                   Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit,
                                                        std::uint8_t{1}),
                   3);
    world.setBlock(lootHivePos,
                   Blocks::BEEHIVE.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::HoneyLevel, std::uint8_t{5}),
                   3);
    auto harvester = std::make_shared<ServerPlayer>(
        world, Vec3{10.5, 66.0, 12.0}, "Harvester");
    harvester->creative = false;
    harvester->setInventoryItem(0, itemStack(Items::STICK, 1));
    harvester->setInventoryItem(40, itemStack(Items::SHEARS, 1));
    world.addEntity(harvester);

    BlockUseContext shearCtx;
    shearCtx.creative = false;
    shearCtx.sourceEntity = harvester.get();
    shearCtx.selectedHotbarSlot = 0;
    shearCtx.heldItem = &harvester->inventory[40];
    assert(beehiveUseItemOnHand(world, lootHivePos, world.getBlock(lootHivePos),
                                shearCtx, true));
    // 副手剪刀消耗 1 点耐久，主手不变；掉落来自自定义 harvest/beehive 表的 2 颗钻石。
    assert(harvester->getInventoryItem(40).damageValue() == 1);
    assert(harvester->getInventoryItem(0).is(Items::STICK));
    bool droppedCustomLoot = false;
    for (const auto &e : world.entities) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get());
          ie && !ie->isRemoved() && ie->item.is(Items::DIAMOND) &&
          ie->item.count == 2) {
        droppedCustomLoot = true;
      }
    }
    assert(droppedCustomLoot);

    // 副手仅剩 1 个玻璃瓶：原地替换为蜂蜜瓶，不触发 giveItem。
    world.setBlock(lootHivePos,
                   Blocks::BEEHIVE.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::HoneyLevel, std::uint8_t{5}),
                   3);
    harvester->setInventoryItem(40, itemStack(Items::GLASS_BOTTLE, 1));
    bool giveCalled = false;
    BlockUseContext bottleCtx;
    bottleCtx.creative = false;
    bottleCtx.sourceEntity = harvester.get();
    bottleCtx.heldItem = &harvester->inventory[40];
    bottleCtx.giveItem = [&](const ItemStack &) {
      giveCalled = true;
      return true;
    };
    assert(beehiveUseItemOnHand(world, lootHivePos, world.getBlock(lootHivePos),
                                bottleCtx, true));
    assert(!giveCalled);
    assert(harvester->getInventoryItem(40).is(Items::HONEY_BOTTLE) &&
           harvester->getInventoryItem(40).count == 1);

    // S3B-P2-6：多瓶玻璃瓶（count > 1）时先尝试插入玩家背包，满背包时掉落蜂蜜瓶而非失败。
    world.setBlock(lootHivePos,
                   Blocks::BEEHIVE.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::HoneyLevel, std::uint8_t{5}),
                   3);
    for (int slot = 0; slot <= 35; ++slot)
      harvester->setInventoryItem(slot, {});
    harvester->setInventoryItem(0, itemStack(Items::GLASS_BOTTLE, 2));
    {
      BlockUseContext multiBottleCtx;
      multiBottleCtx.creative = false;
      multiBottleCtx.sourceEntity = harvester.get();
      multiBottleCtx.selectedHotbarSlot = 0;
      multiBottleCtx.heldItem = &harvester->inventory[0];
      assert(beehiveUseItemOnHand(world, lootHivePos,
                                  world.getBlock(lootHivePos), multiBottleCtx,
                                  false));
      assert(harvester->getInventoryItem(0).is(Items::GLASS_BOTTLE) &&
             harvester->getInventoryItem(0).count == 1);
      assert(harvester->getInventoryItem(1).is(Items::HONEY_BOTTLE) &&
             harvester->getInventoryItem(1).count == 1);
    }

    // 背包全部占满 + count == 2：手里剩 1 个玻璃瓶，蜂蜜瓶掉落到世界。
    world.setBlock(lootHivePos,
                   Blocks::BEEHIVE.defaultState()
                       .with("facing", "south")
                       .with(PropertyKind::HoneyLevel, std::uint8_t{5}),
                   3);
    for (int slot = 0; slot <= 35; ++slot)
      harvester->setInventoryItem(slot, itemStack(Items::STICK, 1));
    harvester->setInventoryItem(0, itemStack(Items::GLASS_BOTTLE, 2));
    auto countDroppedHoney = [&]() {
      int n = 0;
      for (const auto &e : world.entities) {
        if (auto *ie = dynamic_cast<ItemEntity *>(e.get());
            ie && !ie->isRemoved() && ie->item.is(Items::HONEY_BOTTLE)) {
          n += ie->item.count;
        }
      }
      return n;
    };
    const int droppedHoneyBefore = countDroppedHoney();
    {
      BlockUseContext fullInvCtx;
      fullInvCtx.creative = false;
      fullInvCtx.sourceEntity = harvester.get();
      fullInvCtx.selectedHotbarSlot = 0;
      fullInvCtx.heldItem = &harvester->inventory[0];
      assert(beehiveUseItemOnHand(world, lootHivePos,
                                  world.getBlock(lootHivePos), fullInvCtx,
                                  false));
      assert(harvester->getInventoryItem(0).is(Items::GLASS_BOTTLE) &&
             harvester->getInventoryItem(0).count == 1);
      assert(countDroppedHoney() == droppedHoneyBefore + 1);
    }

    // S3D-P1-31：emptyAllLivingFromHive 强制 <= 4 格（sqr <= 16.0）距离判定。
    const Pos distHivePos{14, 65, 10};
    world.setBlock(distHivePos,
                   Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
    auto distHive = beehiveEntityAt(world, distHivePos);
    assert(distHive != nullptr);
    auto farBee = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{14.5, 65.5, 11.5}));
    assert(distHive->addOccupant(world, distHivePos, *farBee, false));
    auto farPlayer = std::make_shared<ServerPlayer>(
        world, Vec3{14.5, 65.0, 20.0}, "FarPlayer");
    farPlayer->creative = false;
    world.addEntity(farPlayer);
    auto releasedFar = distHive->emptyAllLivingFromHive(
        world, distHivePos, world.getBlock(distHivePos), farPlayer.get(),
        BeeReleaseStatus::Emergency);
    assert(releasedFar.size() == 1);
    auto *releasedFarBee = dynamic_cast<Bee *>(releasedFar[0].get());
    assert(releasedFarBee != nullptr && !releasedFarBee->isAngry());
  }

  // --- S3D-P1-34：打开末影箱激怒附近可见成年猪灵 ---
  {
    World world;
    world.loadChunk(0, 0);
    world.difficulty = Difficulty::Normal;
    const Pos ecPos{4, 64, 14};
    world.setBlock(ecPos, Blocks::ENDER_CHEST.defaultState(), 3);
    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{4.5, 64.0, 15.5}, "EnderThief");
    player->creative = false;
    world.addEntity(player);

    auto piglin = std::make_shared<Piglin>();
    piglin->setPos(Vec3{6.5, 64.0, 15.5});
    world.addEntity(piglin);

    // 上方被导电方块遮挡时打不开 -> 不激怒猪灵。
    world.setBlock(ecPos.relative(Direction::Up), Blocks::STONE.defaultState(),
                   3);
    BlockUseContext ctx;
    ctx.sourceEntity = player.get();
    ctx.creative = false;
    assert(Blocks::ENDER_CHEST.useWithoutItem(
        world, ecPos, world.getBlock(ecPos), ctx));
    assert(!piglin->brain().hasMemoryValue(MemoryModuleType::AngryAt));

    // 移除上方方块 -> 成功打开末影箱并激怒猪灵。
    world.setBlock(ecPos.relative(Direction::Up), airState(), 3);
    assert(Blocks::ENDER_CHEST.useWithoutItem(
        world, ecPos, world.getBlock(ecPos), ctx));
    assert(piglin->brain().hasMemoryValue(MemoryModuleType::AngryAt));
  }
}

void testBatchR2ReAuditFixes() {
  // 1. S3D-P1-1: Sign text-filtering preference (hasMessage, signHasEditableText,
  //    signUseItemOn, signUseWithoutItem).
  {
    World world;
    world.loadChunk(0, 0);
    const Pos signPos{2, 64, 2};
    const Pos targetPos{2, 66, 2};
    world.setBlock(signPos, Blocks::OAK_SIGN.defaultState().with("rotation", "0"), 3);
    world.setBlock(targetPos, airState(), 2);
    auto sign = signEntityAt(world, signPos);
    assert(sign != nullptr);
    // Raw front text has a message + click command, filtered front text is blank.
    nbt::Tag rawCmd = nbt::Tag::makeCompound();
    rawCmd.put("text", nbt::Tag::makeString("Click"));
    nbt::Tag clickEv = nbt::Tag::makeCompound();
    clickEv.put("action", nbt::Tag::makeString("run_command"));
    clickEv.put("command", nbt::Tag::makeString("setblock 2 66 2 minecraft:gold_block"));
    rawCmd.put("click_event", std::move(clickEv));
    sign->frontText.messages[0] = std::move(rawCmd);
    sign->frontText.filteredMessages[0] = nbt::Tag::makeString("");
    assert(sign->frontText.hasMessage(false));
    assert(!sign->frontText.hasMessage(true));

    // Non-literal compound on raw back line vs plain string on filtered back line.
    nbt::Tag nonLiteral = nbt::Tag::makeCompound();
    nonLiteral.put("translate", nbt::Tag::makeString("block.minecraft.stone"));
    sign->backText.messages[0] = std::move(nonLiteral);
    sign->backText.filteredMessages[0] = nbt::Tag::makeString("Plain");
    assert(!signHasEditableText(*sign, false, false));
    assert(signHasEditableText(*sign, false, true));

    auto filteredPlayer = std::make_shared<ServerPlayer>(
        world, Vec3{2.5, 64.0, 4.5}, "Filtered");
    filteredPlayer->setTextFilteringEnabled(true);
    world.addEntity(filteredPlayer);
    auto unfilteredPlayer = std::make_shared<ServerPlayer>(
        world, Vec3{2.5, 64.0, 4.5}, "Unfiltered");
    unfilteredPlayer->setTextFilteringEnabled(false);
    world.addEntity(unfilteredPlayer);

    // Waxed sign with click_event only on unfiltered line: filtered player does
    // not run the click command; unfiltered player executes it.
    sign->isWaxed = true;
    BlockUseContext ctx;
    ctx.playerYaw = 180.0f;
    ctx.sourceEntity = filteredPlayer.get();
    assert(Blocks::OAK_SIGN.useWithoutItem(world, signPos,
                                           world.getBlock(signPos), ctx));
    assert(world.getBlock(targetPos).isAir());
    ctx.sourceEntity = unfilteredPlayer.get();
    assert(Blocks::OAK_SIGN.useWithoutItem(world, signPos,
                                           world.getBlock(signPos), ctx));
    assert(world.getBlock(targetPos).is(Blocks::GOLD_BLOCK));

    // Unwaxed sign: filtered player cannot dye when filtered text is blank,
    // unfiltered player can.
    sign->isWaxed = false;
    ItemStack dye = itemStack(Items::RED_DYE, 1);
    ctx.heldItem = &dye;
    ctx.sourceEntity = filteredPlayer.get();
    assert(!Blocks::OAK_SIGN.useItemOn(world, signPos, world.getBlock(signPos),
                                       ctx));
    ctx.sourceEntity = unfilteredPlayer.get();
    assert(Blocks::OAK_SIGN.useItemOn(world, signPos, world.getBlock(signPos),
                                      ctx));
    assert(sign->frontText.color == "red");
  }

  // 2. S3D-P1-2: wallHangingSignShouldChain helper.
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 2};
    const BlockState wallHanging =
        Blocks::OAK_WALL_HANGING_SIGN.defaultState().with("facing", "north");
    world.setBlock(pos, wallHanging, 3);
    auto sign = signEntityAt(world, pos);
    assert(sign != nullptr);
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 0.5}, "Chainer");
    world.addEntity(player);
    const ItemStack hangingItem = itemStack(Items::OAK_HANGING_SIGN, 1);
    const ItemStack stick = itemStack(Items::STICK, 1);

    // Side face (East/West) with hanging sign item chains (returns true).
    assert(wallHangingSignShouldChain(world, pos, wallHanging, player.get(),
                                      hangingItem, Direction::East, false));
    // Non-hanging-sign item never chains.
    assert(!wallHangingSignShouldChain(world, pos, wallHanging, player.get(),
                                       stick, Direction::East, false));
    // Front/back editable faces (North/South) never chain.
    assert(!wallHangingSignShouldChain(world, pos, wallHanging, player.get(),
                                       hangingItem, Direction::North, false));
    assert(!wallHangingSignShouldChain(world, pos, wallHanging, player.get(),
                                       hangingItem, Direction::South, false));
    // Waxed sign without click commands still chains on side face; with click
    // commands on faced side, does not chain unless filtered view hides them.
    sign->isWaxed = true;
    assert(wallHangingSignShouldChain(world, pos, wallHanging, player.get(),
                                      hangingItem, Direction::East, false));
    nbt::Tag cmdLine = nbt::Tag::makeCompound();
    cmdLine.put("text", nbt::Tag::makeString("Run"));
    nbt::Tag clickEv = nbt::Tag::makeCompound();
    clickEv.put("action", nbt::Tag::makeString("run_command"));
    clickEv.put("command", nbt::Tag::makeString("say test"));
    cmdLine.put("click_event", std::move(clickEv));
    sign->frontText.messages[0] = std::move(cmdLine);
    sign->frontText.filteredMessages[0] = nbt::Tag::makeString("");
    assert(!wallHangingSignShouldChain(world, pos, wallHanging, player.get(),
                                       hangingItem, Direction::East, false));
    assert(wallHangingSignShouldChain(world, pos, wallHanging, player.get(),
                                      hangingItem, Direction::East, true));
  }

  // 3. S3D-P1-5: Campfire queries active world.recipes().
  {
    auto customRecipes = std::make_shared<RecipeRegistry>();
    std::string err;
    const bool ok = customRecipes->loadSingleJson(
        "test:campfire_stick_to_diamond",
        R"({"type":"minecraft:campfire_cooking","ingredient":"minecraft:stick","result":{"id":"minecraft:diamond"},"experience":0.35,"cookingtime":10})",
        err);
    assert(ok);

    World world;
    world.loadChunk(0, 0);
    world.setRecipes(customRecipes);
    const Pos cfPos{6, 64, 2};
    world.setBlock(cfPos, Blocks::CAMPFIRE.defaultState(), 3);
    auto cf = campfireEntityAt(world, cfPos);
    assert(cf != nullptr);

    // Default beef is absent from custom registry -> rejected.
    ItemStack beef = itemStack(Items::BEEF, 1);
    BlockUseContext ctx;
    ctx.heldItem = &beef;
    assert(!Blocks::CAMPFIRE.useItemOn(world, cfPos, world.getBlock(cfPos),
                                       ctx));

    // Custom stick recipe -> accepted, cooks in 10 ticks into diamond.
    ItemStack stick = itemStack(Items::STICK, 1);
    bool consumed = false;
    ctx.creative = false;
    ctx.heldItem = &stick;
    ctx.consumeHeldItem = &consumed;
    assert(Blocks::CAMPFIRE.useItemOn(world, cfPos, world.getBlock(cfPos),
                                      ctx));
    assert(consumed);
    assert(cf->cookingTime[0] == 10);
    for (int t = 0; t < 10; ++t)
      cf->cookTick(world, cfPos, world.getBlock(cfPos));
    bool droppedDiamond = false;
    for (const auto &e : world.entities) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get());
          ie && !ie->isRemoved() && ie->item.is(Items::DIAMOND)) {
        droppedDiamond = true;
      }
    }
    assert(droppedDiamond);
  }

  // 4. S3D-P1-6: Jukebox preRemove routes through record change + stop events
  //    without resurrecting the broken block.
  {
    World world;
    world.loadChunk(0, 0);
    const Pos jPos{8, 64, 2};
    world.setBlock(jPos, Blocks::JUKEBOX.defaultState(), 3);
    ItemStack disc = itemStack(Items::MUSIC_DISC_13, 1);
    BlockUseContext ctx;
    ctx.heldItem = &disc;
    assert(Blocks::JUKEBOX.useItemOn(world, jPos, world.getBlock(jPos), ctx));
    assert(jukeboxEntityAt(world, jPos)->isPlaying());

    std::vector<GameEventId> events;
    world.observers().gameEventObserver =
        [&](GameEventId id, Vec3, const GameEventContext &) {
          events.push_back(id);
        };
    world.setBlock(jPos, airState(), 3);
    world.observers().gameEventObserver = nullptr;

    assert(world.getBlock(jPos).isAir());
    assert(std::find(events.begin(), events.end(), GameEventId::BlockChange) !=
           events.end());
    assert(std::find(events.begin(), events.end(),
                     GameEventId::JukeboxStopPlay) != events.end());
    bool droppedDisc = false;
    for (const auto &e : world.entities) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get());
          ie && !ie->isRemoved() && ie->item.is(Items::MUSIC_DISC_13)) {
        droppedDisc = true;
      }
    }
    assert(droppedDisc);
  }

  // 5. S3D-P1-8: DecoratedPot unpack uses LootTable::fill with lootTableSeed.
  {
    auto lootReg = std::make_shared<LootTableRegistry>();
    std::string err;
    assert(lootReg->loadSingleJson(
        "test:pot_seeded",
        R"({"type":"minecraft:chest","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:emerald","weight":1},{"type":"minecraft:item","name":"minecraft:diamond","weight":1}]}]})",
        err));
    auto unpackWithSeed = [&](std::int64_t seed) {
      World w;
      w.loadChunk(0, 0);
      w.setLootTables(lootReg);
      const Pos p{2, 64, 6};
      w.setBlock(p, Blocks::DECORATED_POT.defaultState(), 2);
      auto pot = decoratedPotEntityAt(w, p);
      assert(pot != nullptr);
      pot->lootTable = "test:pot_seeded";
      pot->lootTableSeed = seed;
      (void)Blocks::DECORATED_POT.getAnalogOutputSignal(
          w, p, w.getBlock(p), Direction::North);
      assert(!pot->lootTable.has_value());
      assert(pot->lootTableSeed == 0);
      return std::string(pot->item.id());
    };
    const std::string first = unpackWithSeed(123456789LL);
    const std::string second = unpackWithSeed(123456789LL);
    assert(first == second);
    assert(first == "minecraft:emerald" || first == "minecraft:diamond");
  }

  // 6. S3D-P1-16: BeehiveBlockEntity::angerNearbyBees uses NO_SPECTATORS for draw,
  //    includes Creative in draw, and delegates target validation to Mob::setTarget.
  {
    World world;
    world.loadChunk(0, 0);
    const Pos hivePos{10, 64, 6};
    world.setBlock(hivePos, Blocks::BEEHIVE.defaultState(), 3);
    auto hive = beehiveEntityAt(world, hivePos);
    assert(hive != nullptr);

    auto spectator = std::make_shared<ServerPlayer>(
        world, Vec3{10.5, 64.0, 7.5}, "Spec");
    spectator->spectator = true;
    world.addEntity(spectator);

    auto creative = std::make_shared<ServerPlayer>(
        world, Vec3{10.5, 64.0, 7.5}, "Crea");
    creative->creative = true;
    world.addEntity(creative);

    auto bee = std::dynamic_pointer_cast<Bee>(
        createEntityById(world, "minecraft:bee", Vec3{10.5, 65.0, 7.5}));
    world.addEntity(bee);

    // Only Spectator + Creative nearby: Spectator excluded, Creative drawn then
    // rejected by Mob::setTarget -> bee has no target and is not angry.
    hive->angerNearbyBees(world, hivePos, nullptr);
    assert(bee->getTarget() == nullptr);
    assert(!bee->isAngry());

    // Add Survival player alongside Creative: with multiple bees some draw
    // Survival (targeted immediately, !isAngry until tick) and some draw Creative
    // (rejected, target remains nullptr).
    world.setSeed(42);
    auto survival = std::make_shared<ServerPlayer>(
        world, Vec3{10.5, 64.0, 7.5}, "Surv");
    survival->creative = false;
    world.addEntity(survival);
    std::vector<std::shared_ptr<Bee>> swarm;
    for (int i = 0; i < 20; ++i) {
      auto b = std::dynamic_pointer_cast<Bee>(
          createEntityById(world, "minecraft:bee", Vec3{10.5, 65.0, 7.5}));
      world.addEntity(b);
      swarm.push_back(b);
    }
    hive->angerNearbyBees(world, hivePos, nullptr);
    int targetedSurvival = 0;
    int untargeted = 0;
    for (const auto &b : swarm) {
      assert(!b->isAngry()); // setTarget does not synchronously start anger timer
      if (b->getTarget().get() == survival.get())
        ++targetedSurvival;
      else if (b->getTarget() == nullptr)
        ++untargeted;
      else
        assert(false && "creative/spectator must never become bee target");
    }
    assert(targetedSurvival > 0 && untargeted > 0);
  }

  // 7. S3D-P1-17: Beehive releaseOccupant rejects non-beehive_inhabitors before
  //    honey increment, sound, GameEvent::BlockChange, or occupant removal.
  {
    World world;
    world.loadChunk(0, 0);
    world.setDayTime(6000);
    world.weather().raining = false;
    const Pos hivePos{12, 64, 6};
    world.setBlock(hivePos,
                   Blocks::BEEHIVE.defaultState().with("facing", "south"), 3);
    auto hive = beehiveEntityAt(world, hivePos);
    assert(hive != nullptr);

    nbt::Tag occ = nbt::Tag::makeCompound();
    nbt::Tag ed = nbt::Tag::makeCompound();
    ed.put("id", nbt::Tag::makeString("minecraft:pig"));
    occ.put("entity_data", std::move(ed));
    occ.put("ticks_in_hive", nbt::Tag::makeInt(2500));
    occ.put("min_ticks_in_hive", nbt::Tag::makeInt(2400));
    hive->bees.push_back(std::move(occ));

    int exitSounds = 0;
    int blockChanges = 0;
    world.observers().soundObserver = [&](const SoundBroadcast &s) {
      if (s.soundId == "minecraft:block.beehive.exit")
        ++exitSounds;
    };
    world.observers().gameEventObserver =
        [&](GameEventId id, Vec3, const GameEventContext &) {
          if (id == GameEventId::BlockChange)
            ++blockChanges;
        };

    auto released = hive->emptyAllLivingFromHive(
        world, hivePos, world.getBlock(hivePos), nullptr,
        BeeReleaseStatus::HoneyDelivered);
    world.observers().soundObserver = nullptr;
    world.observers().gameEventObserver = nullptr;

    assert(released.empty());
    assert(hive->occupantCount() == 1);
    assert(propertyValue(world.getBlock(hivePos), PropertyKind::HoneyLevel,
                         0) == 0);
    assert(exitSounds == 0);
    assert(blockChanges == 0);
  }

  // 8. S3D-P1-25: Bell resonance/glowing uses minecraft:raiders entity_type tag.
  {
    const std::filesystem::path packRoot =
        std::filesystem::temp_directory_path() / "tuff_bell_raiders_tag_test";
    std::error_code ec;
    std::filesystem::remove_all(packRoot, ec);
    const auto tagPath =
        packRoot / "data/minecraft/tags/entity_type/raiders.json";
    std::filesystem::create_directories(tagPath.parent_path(), ec);
    {
      std::ofstream out(tagPath, std::ios::binary | std::ios::trunc);
      out << R"({"replace":true,"values":["minecraft:pig"]})";
    }

    World world;
    world.loadChunk(0, 0);
    const auto reloadRes = world.reloadTags({packRoot});
    assert(reloadRes.applied);

    const Pos bellPos{4, 64, 10};
    world.setBlock(bellPos, Blocks::BELL.defaultState(), 3);
    auto bell = bellEntityAt(world, bellPos);
    assert(bell != nullptr);

    auto pig = std::dynamic_pointer_cast<LivingEntity>(
        createEntityById(world, "minecraft:pig", Vec3{8.5, 64.0, 10.5}));
    auto pillager = std::dynamic_pointer_cast<LivingEntity>(
        createEntityById(world, "minecraft:pillager", Vec3{8.5, 64.0, 10.5}));
    assert(pig != nullptr && pillager != nullptr);
    world.addEntity(pig);
    world.addEntity(pillager);

    bell->onHit(world, bellPos, world.getBlock(bellPos), Direction::North);
    assert(Blocks::BELL.triggerEvent(world, bellPos, world.getBlock(bellPos), 1,
                                     static_cast<int>(Direction::North)));
    for (int i = 0; i < 65; ++i) {
      world.setGameTime(world.gameTime() + 1);
      blockEntityTypeDesc(BlockEntityType::Bell)
          .tickServer(world, bellPos, world.getBlock(bellPos), *bell);
    }
    assert(pig->hasEffect(MobEffectId::Glowing));
    assert(!pillager->hasEffect(MobEffectId::Glowing));

    world.reloadTags({});
    std::filesystem::remove_all(packRoot, ec);
  }

  // 9. Pre-agreed: CommandBlockEntity::onModeSwitch(world, pos).
  {
    World world;
    world.loadChunk(0, 0);
    const Pos repPos{6, 64, 12};
    world.rawSetBlock(repPos, Blocks::REPEATING_COMMAND_BLOCK.defaultState());
    auto repBe = std::make_shared<CommandBlockEntity>(
        repPos, Blocks::REPEATING_COMMAND_BLOCK.defaultState());
    world.setBlockEntity(repBe);
    repBe->powered = false;
    repBe->automatic = false;
    repBe->onModeSwitch(world, repPos);
    assert(!world.hasScheduledTick(repPos,
                                   BlockRef(Blocks::REPEATING_COMMAND_BLOCK)));
    repBe->automatic = true;
    repBe->onModeSwitch(world, repPos);
    assert(world.hasScheduledTick(repPos,
                                  BlockRef(Blocks::REPEATING_COMMAND_BLOCK)));

    const Pos impPos{8, 64, 12};
    world.rawSetBlock(impPos, Blocks::COMMAND_BLOCK.defaultState());
    auto impBe = std::make_shared<CommandBlockEntity>(
        impPos, Blocks::COMMAND_BLOCK.defaultState());
    world.setBlockEntity(impBe);
    impBe->automatic = true;
    impBe->onModeSwitch(world, impPos);
    assert(!world.hasScheduledTick(impPos, BlockRef(Blocks::COMMAND_BLOCK)));
  }

  // 10. Pre-agreed: World::clearBlockTicksAndEventsInBox(minPos, maxPos).
  {
    World world;
    world.loadChunk(0, 0);
    const Pos inside{2, 64, 2};
    const Pos outside{8, 64, 8};
    world.setBlock(inside, Blocks::REPEATER.defaultState(), 2);
    world.setBlock(outside, Blocks::REPEATER.defaultState(), 2);
    world.scheduleTick(inside, BlockRef(Blocks::REPEATER), 5);
    world.scheduleTick(outside, BlockRef(Blocks::REPEATER), 5);
    world.blockEvent(inside, BlockRef(Blocks::PISTON), 0, 1);
    world.blockEvent(outside, BlockRef(Blocks::PISTON), 0, 1);

    assert(world.hasScheduledTick(inside, BlockRef(Blocks::REPEATER)));
    assert(world.hasScheduledTick(outside, BlockRef(Blocks::REPEATER)));
    assert(world.blockEventCount() == 2);

    world.clearBlockTicksAndEventsInBox(Pos{1, 63, 1}, Pos{3, 65, 3});
    assert(!world.hasScheduledTick(inside, BlockRef(Blocks::REPEATER)));
    assert(world.hasScheduledTick(outside, BlockRef(Blocks::REPEATER)));
    assert(world.blockEventCount() == 1);
    const auto remainingEvents = world.pendingBlockEvents();
    assert(remainingEvents.size() == 1 && remainingEvents[0].pos == outside);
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
  testTrack3DParityFixes();
  testBatchR2ReAuditFixes();
  std::cout << "storage_block_entities_tests passed!\n";
  return 0;
}
