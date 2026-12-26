#include "tuff/core/nbt.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/recipe_book.hpp"
#include "tuff/world/level/stats_counter.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool condition, const std::string &msg) {
  if (!condition)
    throw std::runtime_error(msg);
}

std::filesystem::path resolveProtocolDir(const char *arg) {
  std::filesystem::path p = arg ? std::filesystem::path(arg)
                                : std::filesystem::path("assets/protocol775");
  std::error_code ec;
  if (std::filesystem::exists(p / "packet_ids.tsv", ec))
    return p;
  std::filesystem::path cur = std::filesystem::current_path(ec);
  for (int i = 0; i < 6 && !cur.empty(); ++i) {
    const auto cand = cur / "assets/protocol775";
    if (std::filesystem::exists(cand / "packet_ids.tsv", ec))
      return cand;
    const auto parent = cur.parent_path();
    if (parent == cur)
      break;
    cur = parent;
  }
  return p;
}

Bytes extractPayloadAndCheckId(Bytes frameBytes, int expectedPacketId) {
  auto body = popFrame(frameBytes);
  require(body.has_value() && frameBytes.empty(),
          "expected exactly one valid framed packet");
  Reader r(*body);
  const int pid = r.varInt();
  require(pid == expectedPacketId,
          "packet id mismatch: got " + std::to_string(pid) + ", expected " +
              std::to_string(expectedPacketId));
  auto rest = r.raw(r.remaining());
  return Bytes(rest.begin(), rest.end());
}

int readPacketId(Bytes frameBytes) {
  auto body = popFrame(frameBytes);
  require(body.has_value() && frameBytes.empty(),
          "expected valid framed packet");
  Reader r(*body);
  return r.varInt();
}

void writeTextFile(const std::filesystem::path &path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  require(static_cast<bool>(out), "failed to open for write: " + path.string());
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  require(static_cast<bool>(out), "failed writing: " + path.string());
}

void testPlayerDataAndSessionPersistence(const std::filesystem::path &scratch,
                                         const ProtocolData &protocol) {
  const std::filesystem::path worldDir = scratch / "world_persist";
  std::filesystem::create_directories(worldDir);

  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  const std::string uuidStr = "11223344-5566-4777-8899-aabbccddeeff";

  // 1. Seed initial SessionProgression state and save to worldDir + PlayerDataStorage.
  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  world.loadChunk(0, 0);
  ServerPlayer player(world, {8.5, 64.0, 8.5}, "Alex");
  player.uuid = {0x11223344, 0x55664777, static_cast<std::int32_t>(0x8899aabb),
                 static_cast<std::int32_t>(0xccddeeff)};

  SessionProgression prog(advReg);
  prog.recipeBook().setBookSetting(RecipeBookType::Crafting, true, true);
  prog.recipeBook().setBookSetting(RecipeBookType::Smoker, false, true);
  prog.recipeBook().addRecipes(
      std::vector<std::string>{"minecraft:crafting_table",
                               "minecraft:oak_planks"},
      true);
  prog.onInventoryChanged([&]() -> const ServerPlayer & {
    player.setInventoryItem(0, itemStack("minecraft:crafting_table", 1));
    return player;
  }());
  prog.onBlockMined("minecraft:stone");
  prog.onItemCrafted("minecraft:crafting_table", 1, &player);
  prog.onEntityKilled("minecraft:zombie");
  prog.saveForPlayer(worldDir, uuidStr);
  require(std::filesystem::exists(worldDir / "players" / "advancements" /
                                  (uuidStr + ".json")),
          "players/advancements/<uuid>.json created");
  require(std::filesystem::exists(worldDir / "players" / "stats" /
                                  (uuidStr + ".json")),
          "players/stats/<uuid>.json created");

  // Save players/data/<uuid>.dat with recipeBook + preserved custom field.
  nbt::RootTag existingDoc;
  existingDoc.value = nbt::Tag::makeCompound();
  existingDoc.value.put("CustomUnknownTag", nbt::Tag::makeInt(98765));

  PlayerDataStorage pds(worldDir);
  const nbt::Tag rbNbt = prog.saveRecipeBookNbt();
  pds.save(uuidStr, player, "minecraft:overworld", false, &existingDoc, &rbNbt);
  require(std::filesystem::exists(worldDir / "players" / "data" /
                                  (uuidStr + ".dat")),
          "players/data/<uuid>.dat created");

  // 2. Reload into fresh ServerPlayer + SessionProgression.
  ServerPlayer restoredPlayer(world, {0.0, 64.0, 0.0}, "Alex");
  auto loaded = pds.load(uuidStr, restoredPlayer);
  require(loaded.has_value(), "PlayerDataStorage::load must succeed");
  require(loaded->recipeBook.has_value() && loaded->recipeBook->isCompound(),
          "LoadedPlayerData must expose recipeBook compound");
  const nbt::Tag *unknownField =
      loaded->rawDocument.value.get("CustomUnknownTag");
  require(unknownField && unknownField->isInteger() &&
              unknownField->asNumber() == 98765,
          "unknown playerdata field must be preserved");

  SessionProgression reloaded(advReg);
  reloaded.loadForPlayer(worldDir, uuidStr, &loaded->rawDocument.value);

  require(reloaded.advancements().isDone("minecraft:story/root"),
          "reloaded advancements must keep story/root");
  require(reloaded.stats().getValue(StatCategory::Mined, "minecraft:stone") == 1,
          "reloaded mined stone stat mismatch");
  require(reloaded.stats().getValue(StatCategory::Crafted,
                                    "minecraft:crafting_table") == 1,
          "reloaded crafted crafting_table stat mismatch");
  require(reloaded.stats().getValue(StatCategory::Killed, "minecraft:zombie") == 1,
          "reloaded killed zombie stat mismatch");
  require(reloaded.recipeBook().isOpen(RecipeBookType::Crafting) &&
              reloaded.recipeBook().isFiltering(RecipeBookType::Crafting) &&
              reloaded.recipeBook().isFiltering(RecipeBookType::Smoker),
          "reloaded recipeBook settings mismatch");
  require(reloaded.recipeBook().contains("minecraft:crafting_table") &&
              reloaded.recipeBook().contains("minecraft:oak_planks"),
          "reloaded recipeBook known recipes mismatch");
  require(reloaded.recipeBook().isHighlighted("minecraft:crafting_table"),
          "reloaded recipeBook highlight mismatch");

  // 3. Initial join sync frames: update_advancements(reset=true), recipe_book_settings, recipe_book_add(replace=true).
  const auto initFrames = reloaded.buildInitialSyncFrames(protocol, true);
  require(initFrames.size() == 3,
          "buildInitialSyncFrames must produce exactly 3 frames");
  {
    const Bytes advPayload = extractPayloadAndCheckId(
        initFrames[0],
        protocol.packet("play", "clientbound", "update_advancements"));
    Reader r(advPayload);
    require(r.bool_() == true, "initial update_advancements must have reset=true");
    require(r.varInt() >= 1, "initial update_advancements must include visible nodes");
  }
  {
    const Bytes setPayload = extractPayloadAndCheckId(
        initFrames[1],
        protocol.packet("play", "clientbound", "recipe_book_settings"));
    Reader r(setPayload);
    require(r.bool_() == true && r.bool_() == true,
            "initial recipe_book_settings crafting open/filtering mismatch");
  }
  {
    const Bytes addPayload = extractPayloadAndCheckId(
        initFrames[2],
        protocol.packet("play", "clientbound", "recipe_book_add"));
    Reader r(addPayload);
    const int count = r.varInt();
    require(count == 2,
            "initial recipe_book_add must contain 2 unlocked recipes");
    // Verify replace=true at end by checking last byte of frame payload.
    require(!addPayload.empty() && addPayload.back() == 1,
            "initial recipe_book_add must have replace=true");
  }

  // Subsequent flushDirtyFrames with no changes must be empty.
  require(reloaded.flushDirtyFrames(protocol, true).empty(),
          "flushDirtyFrames immediately after initial sync must be empty");
}

void testActionHooksAndStatsAndPackets(const ProtocolData &protocol) {
  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  {
    tuff::adv::AdvancementDefinition tickAdv;
    tickAdv.id = "custom:tick_and_loc";
    tickAdv.criteria.emplace(
        "t", AdvancementCriterion{"t", CriteriaTriggerId::Tick, {}});
    AdvancementCriterion locCrit;
    locCrit.name = "l";
    locCrit.trigger = CriteriaTriggerId::Location;
    locCrit.conditions.location = AdvLocationPredicate{};
    locCrit.conditions.location->dimension = "minecraft:overworld";
    tickAdv.criteria.emplace("l", std::move(locCrit));
    require(advReg.add(std::move(tickAdv)), "add custom:tick_and_loc");
  }

  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  world.loadChunk(0, 0);
  ServerPlayer player(world, {4.5, 65.0, 4.5}, "Steve");
  player.setShiftKeyDown(true);

  SessionProgression prog(advReg);
  require(prog.buildInitialSyncFrames(protocol, true).size() == 3,
          "expected 3 initial frames");

  // Action hooks: mine, craft, use, kill, killed_by, dimension, consume, place, tick
  prog.onBlockMined("minecraft:diamond_ore");
  prog.onItemCrafted("minecraft:stick", 4);
  prog.onItemUsed("minecraft:iron_pickaxe", 2);
  prog.onEntityKilled("minecraft:ender_dragon");
  prog.onPlayerKilledBy("minecraft:creeper");
  prog.onDimensionChanged("minecraft:overworld", "minecraft:the_nether");
  prog.onConsumeItem(itemStack("minecraft:apple", 1));
  prog.onBlockPlaced("minecraft:wheat");
  prog.onTick(player, &world);

  require(prog.advancements().isDone("minecraft:end/kill_dragon"),
          "onEntityKilled must complete end/kill_dragon");
  require(prog.advancements().isDone("minecraft:adventure/root"),
          "onPlayerKilledBy must complete adventure/root");
  require(prog.advancements().isDone("minecraft:nether/root"),
          "onDimensionChanged must complete nether/root");
  require(prog.advancements().isDone("minecraft:husbandry/root"),
          "onConsumeItem must complete husbandry/root");
  require(prog.advancements().isDone("minecraft:husbandry/plant_seed"),
          "onBlockPlaced must complete husbandry/plant_seed");
  require(prog.advancements().isDone("custom:tick_and_loc"),
          "onTick must trigger tick and location criteria");

  // Flush dirty incremental update_advancements (reset=false).
  const auto dirtyFrames = prog.flushDirtyFrames(protocol, true);
  require(dirtyFrames.size() == 1,
          "expected 1 incremental update_advancements frame");
  {
    const Bytes payload = extractPayloadAndCheckId(
        dirtyFrames[0],
        protocol.packet("play", "clientbound", "update_advancements"));
    Reader r(payload);
    require(r.bool_() == false,
            "incremental update_advancements must have reset=false");
  }

  // REQUEST_STATS -> award_stats
  const Bytes statsFrame = prog.buildStatsResponseFrame(protocol);
  const Bytes statsPayload = extractPayloadAndCheckId(
      statsFrame, protocol.packet("play", "clientbound", "award_stats"));
  Reader sr(statsPayload);
  const int statCount = sr.varInt();
  require(statCount >= 10,
          "expected at least 10 encoded stat entries in award_stats");
  bool sawPlayTime = false;
  bool sawSneakTime = false;
  bool sawDeaths = false;
  bool sawMobKills = false;
  for (int i = 0; i < statCount; ++i) {
    const int cat = sr.varInt();
    const int keyId = sr.varInt();
    const int val = sr.varInt();
    if (cat == statCategoryProtocolId(StatCategory::Custom)) {
      if (keyId == customStatProtocolId("minecraft:play_time") && val == 1)
        sawPlayTime = true;
      if (keyId == customStatProtocolId("minecraft:sneak_time") && val == 1)
        sawSneakTime = true;
      if (keyId == customStatProtocolId("minecraft:deaths") && val == 1)
        sawDeaths = true;
      if (keyId == customStatProtocolId("minecraft:mob_kills") && val == 1)
        sawMobKills = true;
    }
  }
  require(sr.empty(), "trailing bytes in award_stats");
  require(sawPlayTime && sawSneakTime && sawDeaths && sawMobKills,
          "missing expected custom stats in award_stats");

  // Serverbound handlers: recipe_book_change_settings, recipe_book_seen_recipe, seen_advancements
  {
    Writer w;
    w.varInt(static_cast<int>(RecipeBookType::BlastFurnace));
    w.bool_(true);
    w.bool_(true);
    Reader r(w.data);
    (void)prog.handleRecipeBookChangeSettings(protocol, r);
    require(prog.recipeBook().isOpen(RecipeBookType::BlastFurnace) &&
                prog.recipeBook().isFiltering(RecipeBookType::BlastFurnace),
            "handleRecipeBookChangeSettings must update settings");
  }
  {
    Writer w;
    w.varInt(0); // OpenedTab
    w.string("minecraft:nether/root");
    Reader r(w.data);
    prog.handleSeenAdvancements(r);
    require(prog.selectedAdvancementTab() == "minecraft:nether/root",
            "handleSeenAdvancements must update selected tab");
    const auto tabFrames = prog.flushDirtyFrames(protocol, true);
    require(tabFrames.size() == 1 &&
                readPacketId(tabFrames[0]) ==
                    protocol.packet("play", "clientbound",
                                    "select_advancements_tab"),
            "flushDirtyFrames must emit select_advancements_tab");
  }
}

void testRecipeCommandsAndPlaceRecipe(const ProtocolData &protocol) {
  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  {
    tuff::adv::AdvancementDefinition recAdv;
    recAdv.id = "custom:unlock_table";
    AdvancementCriterion c;
    c.name = "unlock";
    c.trigger = CriteriaTriggerId::RecipeUnlocked;
    c.conditions.recipeId = "minecraft:crafting_table";
    recAdv.criteria.emplace("unlock", std::move(c));
    require(advReg.add(std::move(recAdv)), "add custom:unlock_table");
  }

  SessionProgression prog(advReg);
  const auto *tableEntry =
      prog.recipeCatalog().findById("minecraft:crafting_table");
  require(tableEntry != nullptr,
          "RecipeDisplayCatalog must load minecraft:crafting_table");

  // /recipe give
  std::vector<Bytes> grantFrames;
  const int granted =
      prog.grantRecipes({"minecraft:crafting_table"}, protocol, grantFrames);
  require(granted == 1 && grantFrames.size() == 1 &&
              readPacketId(grantFrames[0]) ==
                  protocol.packet("play", "clientbound", "recipe_book_add"),
          "/recipe give must unlock and emit recipe_book_add");
  require(prog.advancements().isDone("custom:unlock_table"),
          "/recipe give must trigger RecipeUnlocked criterion");
  require(prog.recipeBook().isHighlighted("minecraft:crafting_table"),
          "newly granted recipe must be highlighted");

  // recipe_book_seen_recipe clears highlight
  {
    Writer w;
    w.varInt(tableEntry->displayEntry.id);
    Reader r(w.data);
    prog.handleRecipeBookSeenRecipe(r);
    require(!prog.recipeBook().isHighlighted("minecraft:crafting_table"),
            "handleRecipeBookSeenRecipe must clear highlight");
  }

  // /recipe take
  std::vector<Bytes> revokeFrames;
  const int revoked =
      prog.revokeRecipes({"minecraft:crafting_table"}, protocol, revokeFrames);
  require(revoked == 1 && revokeFrames.size() == 1 &&
              readPacketId(revokeFrames[0]) ==
                  protocol.packet("play", "clientbound", "recipe_book_remove"),
          "/recipe take must revoke and emit recipe_book_remove");
  require(!prog.recipeBook().contains("minecraft:crafting_table"),
          "revoked recipe must no longer be in recipeBook");

  // place_recipe with limitedCrafting
  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  world.loadChunk(0, 0);
  ServerPlayer player(world, {0.5, 64.0, 0.5}, "Crafter");
  player.creative = false;

  auto makePlacePacket = [&](std::int32_t cid, std::int32_t dispId, bool max) {
    Writer w;
    w.varInt(cid);
    w.varInt(dispId);
    w.bool_(max);
    return w.data;
  };

  // 1) Locked recipe must be rejected EVEN when limitedCrafting=false
  //    (matching Java 26.1 ServerGamePacketListenerImpl.handlePlaceRecipe:1944).
  {
    const Bytes raw = makePlacePacket(0, tableEntry->displayEntry.id, false);
    Reader r(raw);
    const auto out =
        prog.handlePlaceRecipe(protocol, r, player, world, /*limitedCrafting=*/false);
    require(out.empty(),
            "B1-R3/S5A-P0-1: locked recipe must be rejected even when limitedCrafting=false");
  }
  {
    const Bytes raw = makePlacePacket(0, tableEntry->displayEntry.id, false);
    Reader r(raw);
    const auto out =
        prog.handlePlaceRecipe(protocol, r, player, world, /*limitedCrafting=*/true);
    require(out.empty(),
            "limitedCrafting=true must reject locked recipe");
  }

  // Grant recipe, still missing ingredients -> place_ghost_recipe
  grantFrames.clear();
  require(prog.grantRecipes({"minecraft:crafting_table"}, protocol,
                            grantFrames) == 1,
          "re-grant crafting_table");
  {
    const Bytes raw = makePlacePacket(0, tableEntry->displayEntry.id, false);
    Reader r(raw);
    const auto out =
        prog.handlePlaceRecipe(protocol, r, player, world, /*limitedCrafting=*/true);
    require(out.size() == 1 &&
                readPacketId(out[0]) ==
                    protocol.packet("play", "clientbound", "place_ghost_recipe"),
            "missing ingredients must emit place_ghost_recipe");
  }

  // Give 8 oak planks -> place_recipe (useMaxItems=true) moves all 8 (2 per slot)
  player.setInventoryItem(0, itemStack("minecraft:oak_planks", 8));
  {
    const Bytes raw = makePlacePacket(0, tableEntry->displayEntry.id, true);
    Reader r(raw);
    const auto out =
        prog.handlePlaceRecipe(protocol, r, player, world, /*limitedCrafting=*/true);
    require(out.size() == 1 &&
                readPacketId(out[0]) ==
                    protocol.packet("play", "clientbound",
                                    "container_set_content"),
            "successful place_recipe must emit container_set_content");
    require(player.getInventoryItem(0).empty(),
            "all 8 planks must be moved from inventory into 2x2 grid");
    const auto &grid = prog.lastPlacedCraftingGrid();
    require(grid[0].count == 2 && grid[1].count == 2 && grid[2].count == 2 &&
                grid[3].count == 2,
            "expected 2 planks in each of the 4 crafting slots");
  }

  // /recipe give * unlocks bulk recipes
  grantFrames.clear();
  const int bulkCount = prog.grantRecipes({"*"}, protocol, grantFrames);
  require(bulkCount > 100 && !grantFrames.empty(),
          "grantRecipes(\"*\") must unlock vanilla catalog recipes");

  // Automatic recipe placement must skip valuable bows, including when
  // estimating available ingredients for the ghost recipe.
  {
    World w;
    w.loadChunk(0, 0);
    ServerPlayer crafter(w, {4.5, 64.0, 4.5}, "BowCrafter");
    const auto *entry = prog.recipeCatalog().findById("minecraft:dispenser");
    require(entry != nullptr, "dispenser recipe available");
    PlaceRecipePacket pkt{};
    pkt.containerId = 1;
    pkt.recipeDisplayId = entry->displayEntry.id;
    pkt.useMaxItems = true;
    std::array<ItemStack, 9> grid{};
    const auto bow = itemStack("minecraft:bow", 1);
    crafter.setInventoryItem(0, withItemCustomName(bow, "Keep"));
    crafter.setInventoryItem(1, withItemDamage(bow, 1));
    crafter.setInventoryItem(2, withItemEnchantment(bow, "minecraft:power", 1));
    crafter.setInventoryItem(3, itemStack("minecraft:cobblestone", 7));
    crafter.setInventoryItem(4, itemStack("minecraft:redstone", 1));
    const auto missing = prog.placeRecipeIntoGrid(pkt, crafter, w, false, 3, 3, grid);
    require(missing.sendGhostRecipe && grid[4].empty(),
            "protected bows cannot supply the recipe book");
    crafter.setInventoryItem(5, bow);
    const auto placed = prog.placeRecipeIntoGrid(pkt, crafter, w, false, 3, 3, grid);
    require(placed.mutated && grid[4].isSameItemSameComponents(bow) &&
                crafter.inventory[5].empty() && !crafter.inventory[0].empty() &&
                !crafter.inventory[1].empty() && !crafter.inventory[2].empty(),
            "recipe book uses only the plain bow");
  }

  // B1-R3: Creative full-inventory clearGrid drops remainder as ItemEntity
  // instead of silently discarding it (ServerPlaceRecipe.java:80-87 + Inventory.java:306-315).
  {
    World dropWorld(overworldDimensionType(), 100000, "minecraft:overworld");
    dropWorld.loadChunk(0, 0);
    ServerPlayer creativePlayer(dropWorld, {4.5, 64.0, 4.5}, "CreativeCrafter");
    creativePlayer.creative = true;
    for (int s = 0; s < 36; ++s) {
      creativePlayer.setInventoryItem(s, itemStack("minecraft:stone", 64));
    }
    // Put 4 oak_planks in slot 35 so crafting_table CAN be placed, and a stick in
    // crafting grid slot 0 that cannot fit in the full 36-slot inventory.
    creativePlayer.setInventoryItem(35, itemStack("minecraft:oak_planks", 4));
    std::array<ItemStack, 4> grid{};
    grid[0] = itemStack("minecraft:stick", 3);

    PlaceRecipePacket pkt{};
    pkt.containerId = 0;
    pkt.recipeDisplayId = tableEntry->displayEntry.id;
    pkt.useMaxItems = false;

    const auto outcome = prog.placeRecipeIntoGrid(
        pkt, creativePlayer, dropWorld, /*limitedCrafting=*/false, 2, 2, grid);
    require(outcome.mutated && !outcome.sendGhostRecipe,
            "B1-R3: creative placement with full inventory must succeed");
    require(grid[0].id() == "minecraft:oak_planks" && grid[0].count == 1,
            "B1-R3: grid must receive placed planks");
    int droppedSticks = 0;
    for (const auto &e : dropWorld.entities) {
      if (e && e->isItemEntity()) {
        const auto *ie = static_cast<const ItemEntity *>(e.get());
        if (ie->item.id() == "minecraft:stick")
          droppedSticks += ie->item.count;
      }
    }
    require(droppedSticks == 3,
            "B1-R3: creative full-inventory grid remainder must drop as ItemEntity");

    // Also test missing-ingredients ghost-recipe path with full inventory in Creative:
    // put 2 emeralds in grid, no planks left -> clears grid & drops 2 emeralds!
    creativePlayer.setInventoryItem(35, itemStack("minecraft:stone", 64));
    grid = {};
    grid[0] = itemStack("minecraft:emerald", 2);
    const auto ghostOutcome = prog.placeRecipeIntoGrid(
        pkt, creativePlayer, dropWorld, /*limitedCrafting=*/false, 2, 2, grid);
    require(ghostOutcome.mutated && ghostOutcome.sendGhostRecipe,
            "B1-R3: creative missing-ingredient path must clear grid and emit ghost");
    require(grid[0].empty(), "B1-R3: grid must be cleared");
    int droppedEmeralds = 0;
    for (const auto &e : dropWorld.entities) {
      if (e && e->isItemEntity()) {
        const auto *ie = static_cast<const ItemEntity *>(e.get());
        if (ie->item.id() == "minecraft:emerald")
          droppedEmeralds += ie->item.count;
      }
    }
    require(droppedEmeralds == 2,
            "B1-R3: creative ghost-recipe clearGrid remainder must drop as ItemEntity");

    // Survival mode with full inventory must NOT drop or mutate grid.
    creativePlayer.creative = false;
    grid = {};
    grid[0] = itemStack("minecraft:diamond", 1);
    const std::size_t entityCountBefore = dropWorld.entities.size();
    const auto survOutcome = prog.placeRecipeIntoGrid(
        pkt, creativePlayer, dropWorld, /*limitedCrafting=*/false, 2, 2, grid);
    require(!survOutcome.mutated && !survOutcome.sendGhostRecipe &&
                grid[0].id() == "minecraft:diamond" &&
                dropWorld.entities.size() == entityCountBefore,
            "B1-R3: survival full-inventory place_recipe must do nothing");

    // F1-R6: Creative mode with full inventory and the recipe ALREADY placed in
    // the crafting grid: clicking the same recipe again (single or max) must
    // leave the placed recipe intact without clearing or dropping ingredients.
    creativePlayer.creative = true;
    for (int s = 0; s < 36; ++s)
      creativePlayer.setInventoryItem(s, itemStack("minecraft:stone", 64));
    grid = {itemStack("minecraft:oak_planks", 1),
            itemStack("minecraft:oak_planks", 1),
            itemStack("minecraft:oak_planks", 1),
            itemStack("minecraft:oak_planks", 1)};
    const std::size_t entitiesBeforeSameClick = dropWorld.entities.size();
    pkt.useMaxItems = false;
    const auto sameSingle = prog.placeRecipeIntoGrid(
        pkt, creativePlayer, dropWorld, /*limitedCrafting=*/false, 2, 2, grid);
    require(!sameSingle.mutated && !sameSingle.sendGhostRecipe &&
                grid[0].id() == "minecraft:oak_planks" && grid[0].count == 1 &&
                grid[3].id() == "minecraft:oak_planks" && grid[3].count == 1 &&
                dropWorld.entities.size() == entitiesBeforeSameClick,
            "F1-R6: clicking already-placed recipe in Creative with full inventory keeps grid intact");
    pkt.useMaxItems = true;
    const auto sameMax = prog.placeRecipeIntoGrid(
        pkt, creativePlayer, dropWorld, /*limitedCrafting=*/false, 2, 2, grid);
    require(!sameMax.mutated && !sameMax.sendGhostRecipe &&
                grid[0].count == 1 && grid[3].count == 1 &&
                dropWorld.entities.size() == entitiesBeforeSameClick,
            "F1-R6: shift-clicking already-placed recipe with no extra ingredients keeps grid intact");

    // And if full inventory HAS extra oak_planks, clicking increments grid to 2
    // per slot while reusing the grid planks (dropping zero items).
    creativePlayer.setInventoryItem(0, itemStack("minecraft:oak_planks", 64));
    pkt.useMaxItems = false;
    const auto incOutcome = prog.placeRecipeIntoGrid(
        pkt, creativePlayer, dropWorld, /*limitedCrafting=*/false, 2, 2, grid);
    require(incOutcome.mutated && !incOutcome.sendGhostRecipe &&
                grid[0].count == 2 && grid[3].count == 2 &&
                creativePlayer.inventory[0].count == 60 &&
                dropWorld.entities.size() == entitiesBeforeSameClick,
            "F1-R6: Creative full-inventory increment reuses grid ingredients without dropping");
  }
}

void testTransactionalReloadAndRollback(const std::filesystem::path &scratch,
                                        const ProtocolData &protocol) {
  const std::filesystem::path packOk = scratch / "pack_ok";
  // 5 tag types: block, item, entity_type, worldgen/biome, worldgen/structure
  writeTextFile(packOk / "pack.mcmeta",
                R"({"pack":{"pack_format":61,"description":"ok"}})");
  writeTextFile(packOk / "data/custom/tags/block/my_blocks.json",
                R"({"replace":false,"values":["minecraft:stone"]})");
  writeTextFile(packOk / "data/custom/tags/item/my_items.json",
                R"({"replace":false,"values":["minecraft:diamond"]})");
  writeTextFile(packOk / "data/custom/tags/entity_type/my_mobs.json",
                R"({"replace":false,"values":["minecraft:zombie"]})");
  writeTextFile(packOk / "data/custom/tags/worldgen/biome/my_biomes.json",
                R"({"replace":false,"values":["minecraft:plains"]})");
  writeTextFile(packOk / "data/custom/tags/worldgen/structure/my_structs.json",
                R"({"replace":false,"values":["minecraft:village_plains"]})");
  writeTextFile(packOk / "data/custom/advancement/pack_adv.json",
                R"({
                  "criteria": { "tick": { "trigger": "minecraft:tick" } }
                })");
  writeTextFile(packOk / "data/custom/function/on_load.mcfunction",
                "# comment\nsay loaded\n");
  writeTextFile(packOk / "data/custom/function/on_tick.mcfunction",
                "say ticked\n");
  writeTextFile(packOk / "data/minecraft/tags/function/load.json",
                R"({"values":["custom:on_load"]})");
  writeTextFile(packOk / "data/minecraft/tags/function/tick.json",
                R"({"values":["custom:on_tick"]})");

  World overworld(overworldDimensionType(), 100000, "minecraft:overworld");
  World nether(netherDimensionType(), 100000, "minecraft:the_nether");
  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  RecipeDisplayCatalog recCat = RecipeDisplayCatalog::defaultCatalog();

  TransactionalReloadTargets targets;
  targets.worlds = {&overworld, &nether};
  targets.advancements = &advReg;
  targets.recipeCatalog = &recCat;

  const auto resOk = reloadDataPacksTransactional(targets, {packOk});
  if (!resOk.applied) {
    std::string msg = "valid datapack reload must succeed:";
    for (const auto &d : resOk.diagnostics)
      msg += " [" + d + "]";
    throw std::runtime_error(msg);
  }
  for (World *w : targets.worlds) {
    require(w->tagBundle().blocks.hasTag("custom:my_blocks") &&
                w->tagBundle().items.hasTag("custom:my_items") &&
                w->tagBundle().entityTypes.hasTag("custom:my_mobs") &&
                w->tagBundle().biomes.hasTag("custom:my_biomes") &&
                w->tagBundle().structures.hasTag("custom:my_structs"),
            "all 5 tag registries must be loaded on all dimensions");
    require(w->findFunction("custom:on_load") != nullptr &&
                w->findFunctionTag("minecraft:load") != nullptr &&
                w->findFunctionTag("minecraft:tick") != nullptr,
            "functions and #minecraft:load/#minecraft:tick must be loaded");
  }
  require(advReg.contains("custom:pack_adv"),
          "datapack advancement must be loaded");

  // Verify play/clientbound/update_tags encodes all updated registries cleanly.
  const Bytes playTagsFrame = encodePlayUpdateTags(protocol, overworld.tagBundle());
  const Bytes playTagsPayload = extractPayloadAndCheckId(
      playTagsFrame, protocol.packet("play", "clientbound", "update_tags"));
  require(!playTagsPayload.empty(), "play update_tags payload must not be empty");

  // Now simulate multi-dimension failure during reload (overworld passes, nether fails)!
  const std::filesystem::path packNext = scratch / "pack_next";
  writeTextFile(packNext / "pack.mcmeta",
                R"({"pack":{"pack_format":61,"description":"next"}})");
  writeTextFile(packNext / "data/custom/tags/block/next_only.json",
                R"({"replace":false,"values":["minecraft:dirt"]})");
  writeTextFile(packNext / "data/custom/advancement/next_adv.json",
                R"({"criteria":{"tick":{"trigger":"minecraft:tick"}}})");
  writeTextFile(packNext / "data/custom/function/next_fn.mcfunction",
                "say next\n");

  targets.previousPacks = {packOk};
  targets.extraWorldValidator = [&](World &w,
                                    const std::vector<std::filesystem::path> &,
                                    std::string *err) -> bool {
    if (w.dimensionId() == "minecraft:the_nether") {
      if (err)
        *err = "simulated nether failure";
      return false;
    }
    return true;
  };

  const auto resFail = reloadDataPacksTransactional(targets, {packOk, packNext});
  require(!resFail.applied,
          "reload must fail when second dimension rejects");
  for (World *w : targets.worlds) {
    require(!w->tagBundle().blocks.hasTag("custom:next_only"),
            "rolled-back worlds must NOT retain packNext block tags");
    require(w->tagBundle().blocks.hasTag("custom:my_blocks") &&
                w->tagBundle().items.hasTag("custom:my_items") &&
                w->tagBundle().entityTypes.hasTag("custom:my_mobs") &&
                w->tagBundle().biomes.hasTag("custom:my_biomes") &&
                w->tagBundle().structures.hasTag("custom:my_structs"),
            "rolled-back worlds must keep all 5 previous tag registries");
    require(w->findFunction("custom:next_fn") == nullptr &&
                w->findFunction("custom:on_load") != nullptr,
            "rolled-back worlds must keep previous functions");
  }
  require(!advReg.contains("custom:next_adv") &&
              advReg.contains("custom:pack_adv"),
          "rolled-back AdvancementRegistry must keep previous state");

  // S5D-P1-6: cyclic tags skip the cycle-closing edge and omit unresolvable
  // cycle tags without aborting unrelated valid tags (TagLoader.java:97-140).
  targets.extraWorldValidator = {};
  const std::filesystem::path packBadTag = scratch / "pack_bad_tag";
  writeTextFile(packBadTag / "data/custom/tags/block/cycle_a.json",
                R"({"values":["#custom:cycle_b"]})");
  writeTextFile(packBadTag / "data/custom/tags/block/cycle_b.json",
                R"({"values":["#custom:cycle_a"]})");
  const auto resCycle =
      reloadDataPacksTransactional(targets, {packOk, packBadTag});
  require(resCycle.applied, "cyclic tag skips cycle-closing edge without rejecting valid packs");
  require(overworld.tagBundle().blocks.hasTag("custom:my_blocks") &&
              !overworld.tagBundle().blocks.hasTag("custom:cycle_a"),
          "unrelated valid tags remain loaded while cyclic tag is omitted");
}

void testSessionPlaceRecipeAndQuickCraft(const ProtocolData &protocol) {
  auto joinSession = [&](Session &session, std::string_view name) {
    Writer hs;
    hs.varInt(775);
    hs.string("localhost");
    hs.i16(25565);
    hs.varInt(2);
    session.receive(frame(0, hs.data));
    Writer hello;
    hello.string(name);
    hello.raw(Uuid{});
    session.receive(frame(0, hello.data));
    (void)session.takeOutput();
    session.receive(frame(3, {}));
    (void)session.takeOutput();
    Writer kp;
    kp.varInt(0);
    session.receive(frame(
        protocol.packet("configuration", "serverbound", "select_known_packs"),
        kp.data));
    (void)session.takeOutput();
    session.receive(frame(3, {}));
    (void)session.takeOutput();
    Writer ackTp;
    ackTp.varInt(1);
    session.receive(frame(
        protocol.packet("play", "serverbound", "accept_teleportation"),
        ackTp.data));
    (void)session.takeOutput();
  };

  auto sendClick = [&](Session &session, int cid, int slotNum, int buttonNum,
                       int input) {
    Writer w;
    w.varInt(cid);
    w.varInt(0); // stateId (forces resync when mismatched)
    w.i16(static_cast<std::int16_t>(slotNum));
    w.u8(static_cast<std::uint8_t>(buttonNum));
    w.varInt(input);
    w.varInt(0); // changedSlots count
    w.bool_(false); // carried HashedStack absent
    session.receive(
        frame(protocol.packet("play", "serverbound", "container_click"), w.data));
  };

  // --- S5A-P0-1: Session::handlePlaceRecipe wired to active crafting menu ---
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    world.loadChunk(0, 0);
    world.rawSetBlock({8, 66, 9}, defaultState("crafting_table"));
    world.rules.limitedCrafting = true;

    AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
    SessionProgression prog(advReg);
    std::vector<Bytes> grantFrames;
    require(prog.grantRecipes({"minecraft:crafting_table", "minecraft:chest"},
                              protocol, grantFrames) == 2,
            "grant crafting_table and chest recipes");

    const auto *tableEntry =
        prog.recipeCatalog().findById("minecraft:crafting_table");
    const auto *chestEntry = prog.recipeCatalog().findById("minecraft:chest");
    require(tableEntry != nullptr && chestEntry != nullptr,
            "catalog must contain crafting_table and chest");

    ServerOptions opts;
    opts.spawn = {8.5, 66.0, 8.5};
    opts.chunks = {{0, 0}};
    opts.spawnPlayerEntity = true;
    Session session(world, protocol, opts);
    session.setProgression(&prog);
    joinSession(session, "RecipePlacer");
    session.setGameMode(0); // Survival
    (void)session.takeOutput();

    // Give 8 oak planks in hotbar slot 0 and 1 stick in crafting grid slot 0.
    session.playerEntity()->setInventoryItem(0, itemStack("minecraft:oak_planks", 8));
    session.playerEntity()->setInventoryItem(1, itemStack("minecraft:stick", 1));
    // Place stick into player 2x2 crafting slot 1 via PICKUP clicks (slot 37 -> slot 1).
    sendClick(session, 0, 37, 0, 0);
    sendClick(session, 0, 1, 0, 0);
    require(session.craftingGrid()[0].id() == "minecraft:stick",
            "stick placed in active 2x2 crafting grid slot 0");
    (void)session.takeOutput();

    auto sendPlaceRecipe = [&](int cid, std::int32_t dispId, bool maxItems) {
      Writer w;
      w.varInt(cid);
      w.varInt(dispId);
      w.bool_(maxItems);
      session.receive(frame(
          protocol.packet("play", "serverbound", "place_recipe"), w.data));
    };

    // 1) Mismatched containerId (cid=5 while player inventory cid=0 is active) -> ignored!
    sendPlaceRecipe(5, tableEntry->displayEntry.id, true);
    require(session.takeOutput().empty(),
            "mismatched containerId must be ignored");
    require(session.craftingGrid()[0].id() == "minecraft:stick",
            "mismatched containerId must not alter active crafting grid");

    // 2) Valid 2x2 place_recipe (cid=0, crafting_table, useMaxItems=true):
    //    - returns stick from active crafting grid back to inventory
    //    - places 2 oak planks in each of the 4 active craftingGrid_ slots
    //    - computes craftingOutput_ = crafting_table
    sendPlaceRecipe(0, tableEntry->displayEntry.id, true);
    auto outFrames = session.takeOutput();
    require(!outFrames.empty(),
            "valid 2x2 place_recipe must emit container_set_content");
    bool sawSetContent = false;
    for (const auto &f : outFrames) {
      if (readPacketId(f) ==
          protocol.packet("play", "clientbound", "container_set_content")) {
        sawSetContent = true;
      }
    }
    require(sawSetContent, "expected container_set_content after place_recipe");
    require(session.craftingGrid()[0].count == 2 &&
                session.craftingGrid()[1].count == 2 &&
                session.craftingGrid()[2].count == 2 &&
                session.craftingGrid()[3].count == 2,
            "active Session::craftingGrid_ must receive 2 oak_planks per slot");
    require(session.craftingOutput().id() == "minecraft:crafting_table",
            "Session::craftingOutput_ must be recomputed to crafting_table");
    bool foundReturnedStick = false;
    for (int i = 0; i < 36; ++i) {
      if (session.inventory()[static_cast<std::size_t>(i)].id() ==
          "minecraft:stick") {
        foundReturnedStick = true;
        break;
      }
    }
    require(foundReturnedStick,
            "existing stick in crafting grid must be returned to inventory");

    // Clicking slot 0 now actually crafts a crafting_table from the placed grid!
    sendClick(session, 0, 0, 0, 0);
    require(session.carriedItem().id() == "minecraft:crafting_table" &&
                session.carriedItem().count == 1,
            "clicking output slot after place_recipe must craft crafting_table");
    require(session.craftingGrid()[0].count == 1,
            "crafting must consume 1 plank from each placed crafting slot");
    // Drop carried crafting_table into slot 38 (hotbar 2) and clear grid.
    sendClick(session, 0, 38, 0, 0);
    (void)session.takeOutput();

    // 3) 3x3 recipe (chest) while only 2x2 inventory is open -> ghost recipe!
    sendPlaceRecipe(0, chestEntry->displayEntry.id, false);
    auto ghostFrames = session.takeOutput();
    bool sawGhost = false;
    for (const auto &f : ghostFrames) {
      if (readPacketId(f) ==
          protocol.packet("play", "clientbound", "place_ghost_recipe")) {
        sawGhost = true;
      }
    }
    require(sawGhost, "3x3 recipe in 2x2 grid must emit place_ghost_recipe");

    // 4) Open 3x3 crafting table at {8, 66, 9}, give 8 oak_planks, place chest!
    session.playerEntity()->setInventoryItem(0, ItemStack{});
    session.playerEntity()->setInventoryItem(9, itemStack("minecraft:oak_planks", 8));
    Writer useBlock;
    useBlock.varInt(0); // MainHand
    useBlock.position({8, 66, 9});
    useBlock.varInt(1); // Up
    useBlock.f32(0.5f);
    useBlock.f32(1.0f);
    useBlock.f32(0.5f);
    useBlock.bool_(false);
    useBlock.bool_(false);
    useBlock.varInt(1);
    session.receive(
        frame(protocol.packet("play", "serverbound", "use_item_on"), useBlock.data));
    const int tableCid = session.openContainerId();
    require(tableCid > 0, "crafting table screen must be open");
    (void)session.takeOutput();

    // cid=0 while crafting table is open must be ignored.
    sendPlaceRecipe(0, tableEntry->displayEntry.id, false);
    require(session.takeOutput().empty(),
            "place_recipe with cid=0 while crafting table open must be ignored");

    // Place 3x3 chest recipe into open crafting table!
    sendPlaceRecipe(tableCid, chestEntry->displayEntry.id, false);
    auto tableFrames = session.takeOutput();
    bool sawTableContent = false;
    for (const auto &f : tableFrames) {
      if (readPacketId(f) ==
          protocol.packet("play", "clientbound", "container_set_content")) {
        sawTableContent = true;
      }
    }
    require(sawTableContent,
            "3x3 crafting table place_recipe must emit container_set_content");
    require(session.inventory()[9].empty(),
            "all 8 planks must move from inventory into 3x3 crafting table");
    // Craft chest from slot 0 of crafting table!
    sendClick(session, tableCid, 0, 0, 0);
    require(session.carriedItem().id() == "minecraft:chest" &&
                session.carriedItem().count == 1,
            "clicking slot 0 in 3x3 table after place_recipe must craft chest");
  }

  // --- S5B-P0-1: QuickCraft drag distribution & validation ---
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    world.loadChunk(0, 0);
    world.setBlock({8, 66, 9}, defaultState("ender_chest"));

    ServerOptions opts;
    opts.spawn = {8.5, 66.0, 8.5};
    opts.chunks = {{0, 0}};
    opts.spawnPlayerEntity = true;
    Session session(world, protocol, opts);
    joinSession(session, "QuickCrafter");
    session.setGameMode(0);
    (void)session.takeOutput();

    // 1) Drag 12 oak_planks across 3 empty slots in player inventory -> 4, 4, 4 (cursor empty)!
    session.playerEntity()->setInventoryItem(0, itemStack("minecraft:oak_planks", 12));
    // Pickup slot 36 (hotbar 0) into cursor.
    sendClick(session, 0, 36, 0, 0);
    require(session.carriedItem().count == 12, "carried 12 planks");
    // QUICK_CRAFT mode 0 (distribute evenly): start(0), add slots 9, 10, 11 (1), end(2).
    sendClick(session, 0, -999, 0, 5);
    sendClick(session, 0, 9, 1, 5);
    sendClick(session, 0, 10, 1, 5);
    sendClick(session, 0, 11, 1, 5);
    // Also attempt to drag over result slot 0 -> must be rejected by canDragTo/mayPlace!
    sendClick(session, 0, 0, 1, 5);
    sendClick(session, 0, -999, 2, 5);
    require(session.inventory()[9].count == 4 &&
                session.inventory()[10].count == 4 &&
                session.inventory()[11].count == 4,
            "dragging 12 items over 3 slots must distribute 4, 4, 4");
    require(session.carriedItem().empty(),
            "cursor must be empty after even 12/3 drag");

    // 2) Drag 2 items over 3 slots -> only first 2 slots admitted during collection!
    session.playerEntity()->setInventoryItem(1, itemStack("minecraft:stone", 2));
    sendClick(session, 0, 37, 0, 0);
    require(session.carriedItem().count == 2, "carried 2 stone");
    sendClick(session, 0, -999, 0, 5);
    sendClick(session, 0, 12, 1, 5);
    sendClick(session, 0, 13, 1, 5);
    sendClick(session, 0, 14, 1, 5); // 3rd slot exceeds carried.count=2 -> rejected
    sendClick(session, 0, -999, 2, 5);
    require(session.inventory()[12].count == 1 &&
                session.inventory()[13].count == 1 &&
                session.inventory()[14].empty(),
            "dragging 2 items over 3 slots must only fill first 2 slots");
    require(session.carriedItem().empty(), "cursor empty after 2/2 drag");

    // 3) Single-slot drag with right-click mode (type=1) acts as right-click PICKUP (places 1)!
    session.playerEntity()->setInventoryItem(2, itemStack("minecraft:dirt", 5));
    sendClick(session, 0, 38, 0, 0);
    sendClick(session, 0, -999, 4, 5); // type=1, header=0
    sendClick(session, 0, 15, 5, 5);   // type=1, header=1
    sendClick(session, 0, -999, 6, 5); // type=1, header=2
    require(session.inventory()[15].count == 1 &&
                session.carriedItem().count == 4,
            "1-slot right-click drag must place 1 item and leave 4 in cursor");
    // Put remaining 4 dirt back into slot 38.
    sendClick(session, 0, 38, 0, 0);

    // 4) Ender chest: drag 12 cobblestones across 3 ender chest slots -> 4, 4, 4!
    session.playerEntity()->setInventoryItem(3, itemStack("minecraft:cobblestone", 12));
    Writer openEnder;
    openEnder.varInt(0);
    openEnder.position({8, 66, 9});
    openEnder.varInt(1);
    openEnder.f32(0.5f);
    openEnder.f32(1.0f);
    openEnder.f32(0.5f);
    openEnder.bool_(false);
    openEnder.bool_(false);
    openEnder.varInt(2);
    session.receive(frame(
        protocol.packet("play", "serverbound", "use_item_on"), openEnder.data));
    const int enderCid = session.openContainerId();
    require(enderCid > 0, "ender chest menu must be open");
    // Pickup hotbar 3 = slot 27 + 27 + 3 = 57.
    sendClick(session, enderCid, 57, 0, 0);
    require(session.carriedItem().count == 12, "carried 12 cobblestone in ender chest");
    sendClick(session, enderCid, -999, 0, 5);
    sendClick(session, enderCid, 0, 1, 5);
    sendClick(session, enderCid, 1, 1, 5);
    sendClick(session, enderCid, 2, 1, 5);
    sendClick(session, enderCid, -999, 2, 5);
    const auto &enderInv = session.playerEntity()->enderChestInventory();
    require(enderInv[0].count == 4 && enderInv[1].count == 4 &&
                enderInv[2].count == 4 && session.carriedItem().empty(),
            "ender chest 12/3 drag must distribute 4, 4, 4 cleanly");
  }
}

void testBatch3ProgressionFixes(const ProtocolData &protocol) {
  // 1. S5A-P1-18 + F1-R8: player time stats advance once per server tick even
  //    while /tick freeze holds world.gameTime() constant, and sleeping skips
  //    time_since_rest.
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    world.loadChunk(0, 0);
    ServerPlayer player(world, {8.5, 66.0, 8.5}, "StatSleeper");
    SessionProgression prog;

    // Hold world.gameTime() constant (simulating /tick freeze).
    world.setGameTime(10);
    prog.onTick(player, &world);
    prog.onTick(player, &world);
    require(prog.stats().getValue(StatCategory::Custom, "minecraft:play_time") == 2,
            "F1-R8: play_time advances on each server tick while world.gameTime() is frozen");
    require(prog.stats().getValue(StatCategory::Custom, "minecraft:time_since_rest") == 2,
            "F1-R8: time_since_rest advances on each awake tick while frozen");

    player.setSleepingPos(Pos{8, 66, 8});
    prog.onTick(player, &world);
    require(prog.stats().getValue(StatCategory::Custom, "minecraft:play_time") == 3,
            "F1-R8: play_time continues advancing while sleeping");
    require(prog.stats().getValue(StatCategory::Custom, "minecraft:time_since_rest") == 2,
            "S5A-P1-18: sleeping skips time_since_rest increment");
  }

  // 1b. F2-R1 part A: Survival knowledge book use consumes book, unlocks
  //     recipes via SessionProgression, emits recipe_book_add, and increments
  //     StatCategory::Used("minecraft:knowledge_book"); invalid knowledge book
  //     in Survival still consumes 1 book without unlocking recipes or stat.
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    world.loadChunk(0, 0);
    ServerOptions opts;
    opts.spawn = {8.5, 66.0, 8.5};
    opts.chunks = {{0, 0}};
    opts.playerId = 8120;
    opts.spawnPlayerEntity = true;
    Session session(world, protocol, opts);
    AdvancementRegistry emptyAdvReg;
    SessionProgression prog(emptyAdvReg);
    session.setProgression(&prog);
    {
      Writer hs;
      hs.varInt(775);
      hs.string("localhost");
      hs.i16(25565);
      hs.varInt(2);
      session.receive(frame(0, hs.data));
      Writer hello;
      hello.string("BookReader");
      hello.raw(Uuid{});
      session.receive(frame(0, hello.data));
      (void)session.takeOutput();
      session.receive(frame(3, {}));
      (void)session.takeOutput();
      Writer known;
      known.varInt(0);
      session.receive(frame(7, known.data));
      (void)session.takeOutput();
      session.receive(frame(3, {}));
      (void)session.takeOutput();
      Writer tp;
      tp.varInt(1);
      session.receive(frame(
          protocol.packet("play", "serverbound", "accept_teleportation"),
          tp.data));
      (void)session.takeOutput();
    }
    session.setGameMode(0); // Survival

    // Give 1 valid knowledge book with minecraft:recipes = ["minecraft:oak_planks"].
    auto validComp = std::make_shared<ItemComponentData>();
    validComp->setExtra("minecraft:recipes",
        nbt::Tag::makeList(8, {nbt::Tag::makeString("minecraft:oak_planks")}));
    ItemStack validBook(Items::KNOWLEDGE_BOOK, 1, validComp);
    session.playerEntity()->setInventoryItem(0, validBook);
    (void)session.takeOutput();

    auto sendUseItem = [&](int hand, int seq) {
      Writer u;
      u.varInt(hand);
      u.varInt(seq);
      u.f32(0.0f);
      u.f32(0.0f);
      session.receive(
          frame(protocol.packet("play", "serverbound", "use_item"), u.data));
    };

    sendUseItem(0, 1);
    require(session.inventory()[0].empty(),
            "F2-R1A: valid knowledge book consumed in Survival");
    require(prog.recipeBook().contains("minecraft:oak_planks"),
            "F2-R1A: valid knowledge book unlocks minecraft:oak_planks");
    require(prog.stats().getValue(StatCategory::Used,
                                  "minecraft:knowledge_book") == 1,
            "F2-R1A: valid knowledge book increments Used stat");
    const int recipeBookAddId =
        protocol.packet("play", "clientbound", "recipe_book_add");
    bool sawRecipeAdd = false;
    for (const auto &f : session.takeOutput()) {
      if (readPacketId(f) == recipeBookAddId)
        sawRecipeAdd = true;
    }
    require(sawRecipeAdd,
            "F2-R1A: valid knowledge book emits recipe_book_add packet");

    // Invalid knowledge book in Survival: still consumes 1 book, unlocks nothing,
    // does not increment Used stat.
    auto badComp = std::make_shared<ItemComponentData>();
    badComp->setExtra("minecraft:recipes",
        nbt::Tag::makeList(8, {nbt::Tag::makeString("minecraft:no_such_recipe")}));
    ItemStack badBook(Items::KNOWLEDGE_BOOK, 1, badComp);
    session.playerEntity()->setInventoryItem(0, badBook);
    (void)session.takeOutput();
    sendUseItem(0, 2);
    require(session.inventory()[0].empty(),
            "F2-R1A: invalid knowledge book still consumed in Survival");
    require(prog.stats().getValue(StatCategory::Used,
                                  "minecraft:knowledge_book") == 1,
            "F2-R1A: invalid knowledge book does not increment Used stat");
  }

  // 2. S5A-P1-19: survival block break calls onBlockMined and block place calls onBlockPlaced.
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    world.loadChunk(0, 0);
    world.setBlock({8, 65, 8}, Blocks::STONE.defaultState(), 2);
    world.setBlock({8, 65, 9}, Blocks::STONE.defaultState(), 2);
    world.setBlock({8, 66, 10}, Blocks::SLIME_BLOCK.defaultState(), 2); // hardness 0 -> instant break

    AdvancementRegistry advReg;
    std::string err;
    require(advReg.loadSingleJson(
                "test:place_stone",
                R"({
                  "criteria": {
                    "placed": {
                      "trigger": "minecraft:placed_block",
                      "conditions": {
                        "block": "minecraft:stone"
                      }
                    }
                  }
                })",
                &err),
            "load place_stone advancement: " + err);
    SessionProgression prog(advReg);

    ServerOptions opts;
    opts.spawn = {8.5, 66.0, 8.5};
    opts.chunks = {{0, 0}};
    opts.spawnPlayerEntity = true;
    Session session(world, protocol, opts);
    session.setProgression(&prog);

    Writer hs;
    hs.varInt(775);
    hs.string("localhost");
    hs.i16(25565);
    hs.varInt(2);
    session.receive(frame(0, hs.data));
    Writer hello;
    hello.string("MinerPlacer");
    hello.raw(Uuid{});
    session.receive(frame(0, hello.data));
    (void)session.takeOutput();
    session.receive(frame(3, {}));
    (void)session.takeOutput();
    Writer kp;
    kp.varInt(0);
    session.receive(frame(
        protocol.packet("configuration", "serverbound", "select_known_packs"),
        kp.data));
    (void)session.takeOutput();
    session.receive(frame(
        protocol.packet("configuration", "serverbound", "finish_configuration"),
        {}));
    (void)session.takeOutput();
    Writer tp;
    tp.varInt(1);
    session.receive(frame(
        protocol.packet("play", "serverbound", "accept_teleportation"),
        tp.data));
    session.setGameMode(0);
    session.playerEntity()->setInventoryItem(0, itemStack("minecraft:stone", 4));
    (void)session.takeOutput();

    // Place stone on top of {8, 65, 9} -> {8, 66, 9}.
    Writer place;
    place.varInt(0);
    place.position({8, 65, 9});
    place.varInt(1); // Up
    place.f32(0.5f);
    place.f32(1.0f);
    place.f32(0.5f);
    place.bool_(false);
    place.bool_(false);
    place.varInt(1);
    session.receive(frame(
        protocol.packet("play", "serverbound", "use_item_on"), place.data));
    require(world.getBlock({8, 66, 9}).is(Blocks::STONE),
            "S5A-P1-19: stone placed");
    require(prog.stats().getValue(StatCategory::Used, "minecraft:stone") == 1,
            "S5A-P1-19: placing block records Used stat via onBlockPlaced");
    require(prog.advancements().isDone("test:place_stone"),
            "S5A-P1-19: placing block triggers placed_block advancement");

    // Break instant-break slime_block at {8, 66, 10} in Survival.
    Writer mine;
    mine.varInt(0); // START_DESTROY_BLOCK
    mine.position({8, 66, 10});
    mine.u8(1);
    mine.varInt(2);
    session.receive(frame(
        protocol.packet("play", "serverbound", "player_action"), mine.data));
    require(world.getBlock({8, 66, 10}).isAir(),
            "S5A-P1-19: slime block broken");
    require(prog.stats().getValue(StatCategory::Mined, "minecraft:slime_block") == 1,
            "S5A-P1-19: breaking block records Mined stat via onBlockMined");
  }

  // 3. S5A-P1-20: advancement reward loot tables roll into inventory and drop overflow.
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    world.loadChunk(0, 0);
    auto lootReg = std::make_shared<LootTableRegistry>();
    std::string err;
    require(lootReg->loadSingleJson(
                "test:adv_reward_diamonds",
                R"({
                  "type": "minecraft:advancement_reward",
                  "pools": [{
                    "rolls": 1,
                    "entries": [{
                      "type": "minecraft:item",
                      "name": "minecraft:diamond",
                      "functions": [{"function": "minecraft:set_count", "count": 3}]
                    }]
                  }]
                })",
                err),
            "load custom loot table: " + err);
    world.setLootTables(lootReg);

    AdvancementRegistry advReg;
    require(advReg.loadSingleJson(
                "test:loot_adv_1",
                R"({
                  "criteria": {"t": {"trigger": "minecraft:tick"}},
                  "rewards": {"loot": ["test:adv_reward_diamonds"]}
                })",
                &err),
            "load loot_adv_1: " + err);
    require(advReg.loadSingleJson(
                "test:loot_adv_2",
                R"({
                  "criteria": {"im": {"trigger": "minecraft:impossible"}},
                  "rewards": {"loot": ["test:adv_reward_diamonds"]}
                })",
                &err),
            "load loot_adv_2: " + err);

    ServerPlayer player(world, {8.5, 66.0, 8.5}, "LootWinner");
    SessionProgression prog(advReg);
    world.setGameTime(1);
    prog.onTick(player, &world);
    require(prog.advancements().isDone("test:loot_adv_1"),
            "S5A-P1-20: loot_adv_1 granted");
    int invDiamonds = 0;
    for (int i = 0; i < 36; ++i) {
      if (player.inventory[i].id() == "minecraft:diamond")
        invDiamonds += player.inventory[i].count;
    }
    require(invDiamonds == 3,
            "S5A-P1-20: reward loot diamonds inserted into player inventory");

    // Fill all 36 main inventory slots with stone so next reward overflows to ItemEntity!
    for (int i = 0; i < 36; ++i)
      player.setInventoryItem(i, itemStack("minecraft:stone", 64));
    require(prog.advancements().grantCriterion(advReg, "test:loot_adv_2", "im"),
            "grant loot_adv_2");
    world.setGameTime(2);
    prog.onTick(player, &world);

    bool foundOverflowDrop = false;
    for (const auto &ent : world.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(ent.get())) {
        if (ie->item.id() == "minecraft:diamond" && ie->item.count == 3 &&
            ie->pickupDelay == 0 && ie->owner == player.uuid) {
          foundOverflowDrop = true;
        }
      }
    }
    require(foundOverflowDrop,
            "S5A-P1-20: full-inventory reward loot drops ItemEntity with pickupDelay=0 and player owner");
  }
}

} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path protocolDir =
        resolveProtocolDir(argc > 1 ? argv[1] : nullptr);
    const std::filesystem::path scratch =
        argc > 2 ? std::filesystem::path(argv[2])
                 : std::filesystem::temp_directory_path() /
                       "batch6-progression-live-scratch";
    std::error_code ec;
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    const ProtocolData protocol(protocolDir);

    testPlayerDataAndSessionPersistence(scratch, protocol);
    testActionHooksAndStatsAndPackets(protocol);
    testRecipeCommandsAndPlaceRecipe(protocol);
    testTransactionalReloadAndRollback(scratch, protocol);
    testSessionPlaceRecipeAndQuickCraft(protocol);
    testBatch3ProgressionFixes(protocol);

    std::filesystem::remove_all(scratch, ec);
    std::cout << "batch6_progression_live_test: ALL PASSED\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAILED: " << e.what() << "\n";
    return 1;
  }
}
