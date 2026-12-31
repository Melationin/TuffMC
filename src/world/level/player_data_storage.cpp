#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/level/player_data_storage.hpp"

#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/saved_data.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace tuff {
namespace {

const nbt::Tag *field(const nbt::Tag &compound, std::string_view key) noexcept {
  return compound.isCompound() ? compound.get(key) : nullptr;
}

std::optional<std::int64_t> intField(const nbt::Tag &compound,
                                     std::string_view key) noexcept {
  const nbt::Tag *t = field(compound, key);
  if (!t || !t->isInteger())
    return std::nullopt;
  return t->asNumber();
}

std::optional<double> tagAsDouble(const nbt::Tag &t) noexcept {
  if (t.isFloat() || t.isDouble())
    return t.asReal();
  if (t.isInteger())
    return static_cast<double>(t.asNumber());
  return std::nullopt;
}

std::optional<double> realField(const nbt::Tag &compound,
                                std::string_view key) noexcept {
  const nbt::Tag *t = field(compound, key);
  if (!t)
    return std::nullopt;
  return tagAsDouble(*t);
}

bool boolField(const nbt::Tag &compound, std::string_view key,
               bool fallback) noexcept {
  const nbt::Tag *t = field(compound, key);
  if (!t || !t->isInteger())
    return fallback;
  return t->asNumber() != 0;
}

std::string sanitizeUuidFilename(std::string_view uuid) {
  std::string out;
  out.reserve(uuid.size());
  for (char c : uuid) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
        (c >= 'A' && c <= 'F') || c == '-') {
      out.push_back(static_cast<char>(
          (c >= 'A' && c <= 'F') ? (c - 'A' + 'a') : c));
    }
  }
  return out;
}

void backupCorruptedFile(const std::filesystem::path &src,
                         std::string_view uuid) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(src, ec) || ec)
    return;
  const std::time_t now =
      std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tmUtc{};
#ifdef _WIN32
  gmtime_s(&tmUtc, &now);
#else
  gmtime_r(&now, &tmUtc);
#endif
  std::ostringstream oss;
  oss << uuid << "_corrupted_" << std::put_time(&tmUtc, "%Y-%m-%d_%H-%M-%S")
      << ".dat";
  const auto dst = src.parent_path() / oss.str();
  std::filesystem::copy_file(
      src, dst, std::filesystem::copy_options::overwrite_existing, ec);
}

void applyGameModeToPlayer(ServerPlayer &player, int mode) {
  const int clamped = std::clamp(mode, 0, 3);
  player.creative = (clamped == 1);
  player.adventure = (clamped == 2);
  player.setSpectator(clamped == 3);
  player.noPhysics = (clamped == 3);
  player.mayBuild = (clamped == 0 || clamped == 1);
  if (clamped == 3)
    player.flying = true;
  else if (clamped != 1)
    player.flying = false;
  auto &reachAttr = player.attributes().ensure(AttributeId::BlockInteractionRange);
  if (player.creative) {
    reachAttr.addOrUpdateTransientModifier(AttributeModifier{
        "minecraft:creative_mode_block_range", 0.5, AttributeOp::AddValue});
  } else {
    reachAttr.removeModifier("minecraft:creative_mode_block_range");
  }
}

void upgradePlayerRootInPlace(nbt::RootTag &root) {
  if (!root.value.isCompound())
    throw nbt::Error("player data root must be a compound");
  const nbt::Tag *dvTag = root.value.get("DataVersion");
  const std::int64_t dv =
      (dvTag && dvTag->isInteger()) ? dvTag->asNumber() : 0;
  if (dv > kCurrentDataVersion) {
    throw nbt::Error("unsupported future player DataVersion: " +
                     std::to_string(dv));
  }
  if (dv < kCurrentDataVersion) {
    (void)DataFixer::upgradeEntityNbt(root);
    // Matches 26.1 InlineBlockPosFormatFix (58-75) + PlayerRespawnDataFix (14-28):
    // migrate legacy SpawnX/SpawnY/SpawnZ/SpawnAngle/SpawnDimension/SpawnForced
    // into the modern 26.1 `respawn` compound and convert legacy `angle` -> `yaw`/`pitch`.
    if (!root.value.contains("respawn")) {
      const auto sx = intField(root.value, "SpawnX");
      const auto sy = intField(root.value, "SpawnY");
      const auto sz = intField(root.value, "SpawnZ");
      if (sx && sy && sz) {
        nbt::Tag respawn = nbt::Tag::makeCompound();
        respawn.put("pos", nbt::Tag::makeIntArray({static_cast<std::int32_t>(*sx),
                                                   static_cast<std::int32_t>(*sy),
                                                   static_cast<std::int32_t>(*sz)}));
        std::string dimId = "minecraft:overworld";
        if (const nbt::Tag *dimTag = field(root.value, "SpawnDimension")) {
          if (dimTag->isString() && !dimTag->asStringView().empty()) {
            try {
              dimId = normalizeDimensionId(dimTag->asStringView());
            } catch (...) {
              dimId = "minecraft:overworld";
            }
          } else if (dimTag->isInteger()) {
            if (dimTag->asNumber() == -1)
              dimId = "minecraft:the_nether";
            else if (dimTag->asNumber() == 1)
              dimId = "minecraft:the_end";
          }
        }
        respawn.put("dimension", nbt::Tag::makeString(std::move(dimId)));
        float yaw = 0.0f;
        if (auto angle = realField(root.value, "SpawnAngle");
            angle && std::isfinite(*angle)) {
          yaw = static_cast<float>(*angle);
        }
        respawn.put("yaw", nbt::Tag::makeFloat(yaw));
        respawn.put("pitch", nbt::Tag::makeFloat(0.0f));
        if (const nbt::Tag *forcedTag = field(root.value, "SpawnForced");
            forcedTag && forcedTag->isInteger()) {
          respawn.put("forced",
                      nbt::Tag::makeByte(forcedTag->asNumber() != 0 ? 1 : 0));
        }
        root.value.put("respawn", std::move(respawn));
      }
      root.value.erase("SpawnX");
      root.value.erase("SpawnY");
      root.value.erase("SpawnZ");
      root.value.erase("SpawnAngle");
      root.value.erase("SpawnDimension");
      root.value.erase("SpawnForced");
    }
    if (nbt::Tag *respawnTag = root.value.get("respawn");
        respawnTag && respawnTag->isCompound()) {
      if (!respawnTag->contains("dimension")) {
        respawnTag->put("dimension", nbt::Tag::makeString("minecraft:overworld"));
      }
      if (!respawnTag->contains("yaw")) {
        float yaw = 0.0f;
        if (auto angle = realField(*respawnTag, "angle");
            angle && std::isfinite(*angle)) {
          yaw = static_cast<float>(*angle);
        }
        respawnTag->put("yaw", nbt::Tag::makeFloat(yaw));
      }
      if (!respawnTag->contains("pitch")) {
        respawnTag->put("pitch", nbt::Tag::makeFloat(0.0f));
      }
      respawnTag->erase("angle");
    }
    root.value.put("DataVersion", nbt::Tag::makeInt(kCurrentDataVersion));
  }
}

} // namespace

PlayerDataStorage::PlayerDataStorage(std::filesystem::path worldDir)
    : worldDir_(std::move(worldDir)) {}

std::string
PlayerDataStorage::formatUuid(const std::array<std::int32_t, 4> &words) {
  const std::uint32_t w0 = static_cast<std::uint32_t>(words[0]);
  const std::uint32_t w1 = static_cast<std::uint32_t>(words[1]);
  const std::uint32_t w2 = static_cast<std::uint32_t>(words[2]);
  const std::uint32_t w3 = static_cast<std::uint32_t>(words[3]);
  char buf[40]{};
  std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%04x%08x", w0,
                (w1 >> 16) & 0xFFFFu, w1 & 0xFFFFu, (w2 >> 16) & 0xFFFFu,
                w2 & 0xFFFFu, w3);
  return std::string(buf);
}

std::filesystem::path
PlayerDataStorage::playerFilePath(std::string_view dashedUuid) const {
  return storage::WorldLayout(worldDir_).playerData(
      sanitizeUuidFilename(dashedUuid));
}

std::filesystem::path
PlayerDataStorage::playerOldFilePath(std::string_view dashedUuid) const {
  return storage::WorldLayout(worldDir_).playerDataOld(
      sanitizeUuidFilename(dashedUuid));
}

nbt::RootTag PlayerDataStorage::encodePlayer(
    const ServerPlayer &player, std::string_view dimensionId,
    bool respawnForced, const nbt::RootTag *existingDocument,
    const nbt::Tag *recipeBookTag) {
  nbt::RootTag root;
  if (existingDocument && existingDocument->value.isCompound()) {
    root = *existingDocument;
  } else {
    root.value = nbt::Tag::makeCompound();
  }
  root.name.clear();
  nbt::Tag &c = root.value;

  c.put("DataVersion", nbt::Tag::makeInt(kCurrentDataVersion));

  // Pos / Motion / Rotation
  {
    std::vector<nbt::Tag> posList;
    posList.reserve(3);
    posList.push_back(nbt::Tag::makeDouble(player.position.x));
    posList.push_back(nbt::Tag::makeDouble(player.position.y));
    posList.push_back(nbt::Tag::makeDouble(player.position.z));
    c.put("Pos", nbt::Tag::makeList(6, std::move(posList)));

    std::vector<nbt::Tag> motionList;
    motionList.reserve(3);
    motionList.push_back(nbt::Tag::makeDouble(player.deltaMovement.x));
    motionList.push_back(nbt::Tag::makeDouble(player.deltaMovement.y));
    motionList.push_back(nbt::Tag::makeDouble(player.deltaMovement.z));
    c.put("Motion", nbt::Tag::makeList(6, std::move(motionList)));

    std::vector<nbt::Tag> rotList;
    rotList.reserve(2);
    rotList.push_back(nbt::Tag::makeFloat(player.yaw));
    rotList.push_back(nbt::Tag::makeFloat(player.pitch));
    c.put("Rotation", nbt::Tag::makeList(5, std::move(rotList)));
  }

  // Base entity fields
  c.put("fall_distance", nbt::Tag::makeDouble(player.fallDistance));
  c.put("Fire", nbt::Tag::makeShort(static_cast<std::int16_t>(player.remainingFireTicks)));
  c.put("Air", nbt::Tag::makeShort(static_cast<std::int16_t>(player.airSupply())));
  c.put("OnGround", nbt::Tag::makeByte(player.onGround ? 1 : 0));
  c.put("Invulnerable", nbt::Tag::makeByte(player.isInvulnerable() ? 1 : 0));
  c.put("PortalCooldown", nbt::Tag::makeInt(player.portalCooldown));
  c.put("UUID", nbt::Tag::makeIntArray({player.uuid[0], player.uuid[1],
                                        player.uuid[2], player.uuid[3]}));

  // Dimension & GameMode
  const std::string normalizedDim =
      dimensionId.empty() ? std::string("minecraft:overworld")
                          : normalizeDimensionId(dimensionId);
  c.put("Dimension", nbt::Tag::makeString(normalizedDim));
  c.put("playerGameType", nbt::Tag::makeInt(player.effectiveGameMode()));

  // LivingEntity + ServerPlayer fields (Health, attributes, active_effects,
  // equipment, seenCredits, TimeSinceRest, warden_spawn_tracker, EnderItems, etc.)
  player.addAdditionalSaveData(c);

  // Ensure equipment reflects player.inventory armor/offhand/mainhand even if
  // caller mutated player.inventory directly without going through setInventoryItem.
  {
    nbt::Tag eq = nbt::Tag::makeCompound();
    if (const nbt::Tag *existingEq = c.get("equipment");
        existingEq && existingEq->isCompound()) {
      eq = *existingEq;
    }
    const auto putEqSlot = [&](const char *key, const ItemStack &st) {
      if (!st.empty())
        eq.put(key, encodeItemStackNbt(st, true));
      else
        eq.erase(key);
    };
    const int sel = std::clamp(player.selectedSlot, 0, 8);
    putEqSlot("mainhand", player.inventory[static_cast<std::size_t>(sel)]);
    putEqSlot("offhand", player.inventory[40]);
    putEqSlot("feet", player.inventory[36]);
    putEqSlot("legs", player.inventory[37]);
    putEqSlot("chest", player.inventory[38]);
    putEqSlot("head", player.inventory[39]);
    if (!eq.asCompound().empty())
      c.put("equipment", std::move(eq));
    else
      c.erase("equipment");
  }

  // Inventory (0..35 main + hotbar; armor/offhand stored in equipment above,
  // and also accepted in Inventory on load)
  c.put("SelectedItemSlot", nbt::Tag::makeInt(std::clamp(player.selectedSlot, 0, 8)));
  {
    std::vector<nbt::Tag> invList;
    for (int i = 0; i < 36; ++i) {
      const ItemStack &st = player.inventory[static_cast<std::size_t>(i)];
      if (st.empty())
        continue;
      nbt::Tag entry = encodeItemStackNbt(st, true);
      if (!entry.isCompound())
        entry = nbt::Tag::makeCompound();
      entry.put("Slot", nbt::Tag::makeByte(static_cast<std::int8_t>(i)));
      invList.push_back(std::move(entry));
    }
    c.put("Inventory",
          nbt::Tag::makeList(invList.empty() ? 0 : 10, std::move(invList)));
  }

  // FoodData
  c.put("foodLevel", nbt::Tag::makeInt(player.foodData.foodLevel));
  c.put("foodTickTimer", nbt::Tag::makeInt(player.foodData.tickTimer));
  c.put("foodSaturationLevel",
        nbt::Tag::makeFloat(player.foodData.saturationLevel));
  c.put("foodExhaustionLevel",
        nbt::Tag::makeFloat(player.foodData.exhaustionLevel));

  // XP / Sleep
  c.put("SleepTimer", nbt::Tag::makeShort(static_cast<std::int16_t>(player.sleepCounter)));
  c.put("XpLevel", nbt::Tag::makeInt(player.experienceLevel));
  c.put("XpP", nbt::Tag::makeFloat(player.experienceProgress));
  c.put("XpTotal", nbt::Tag::makeInt(player.totalExperience));
  c.put("XpSeed", nbt::Tag::makeInt(player.enchantmentSeed));

  // Abilities
  {
    nbt::Tag abilities = nbt::Tag::makeCompound();
    abilities.put("invulnerable",
                  nbt::Tag::makeByte((player.creative || player.spectator ||
                                      player.isInvulnerable())
                                         ? 1
                                         : 0));
    abilities.put("flying", nbt::Tag::makeByte(player.flying ? 1 : 0));
    abilities.put("mayfly",
                  nbt::Tag::makeByte((player.creative || player.spectator) ? 1 : 0));
    abilities.put("instabuild", nbt::Tag::makeByte(player.creative ? 1 : 0));
    abilities.put("mayBuild", nbt::Tag::makeByte(player.mayBuild ? 1 : 0));
    abilities.put("walkSpeed", nbt::Tag::makeFloat(0.1f));
    abilities.put("flySpeed", nbt::Tag::makeFloat(0.05f));
    c.put("abilities", std::move(abilities));
  }

  // RespawnConfig
  c.erase("SpawnX");
  c.erase("SpawnY");
  c.erase("SpawnZ");
  c.erase("SpawnAngle");
  c.erase("SpawnDimension");
  c.erase("SpawnForced");
  if (player.respawnPos.has_value()) {
    nbt::Tag respawn = nbt::Tag::makeCompound();
    respawn.put("pos",
                nbt::Tag::makeIntArray({player.respawnPos->x,
                                        player.respawnPos->y,
                                        player.respawnPos->z}));
    respawn.put("dimension",
                nbt::Tag::makeString(player.respawnDimensionId.empty()
                                         ? std::string("minecraft:overworld")
                                         : normalizeDimensionId(
                                               player.respawnDimensionId)));
    const float respawnPitch =
        std::isfinite(player.respawnPitch)
            ? std::clamp(player.respawnPitch, -90.0f, 90.0f)
            : 0.0f;
    respawn.put("yaw", nbt::Tag::makeFloat(player.respawnYaw));
    respawn.put("pitch", nbt::Tag::makeFloat(respawnPitch));
    respawn.put("forced",
                nbt::Tag::makeByte((respawnForced || player.respawnForced) ? 1 : 0));
    c.put("respawn", std::move(respawn));
  } else {
    c.erase("respawn");
  }

  // RecipeBook (26.1 ServerRecipeBook)
  if (recipeBookTag && recipeBookTag->isCompound()) {
    c.put("recipeBook", *recipeBookTag);
  }

  return root;
}

LoadedPlayerData PlayerDataStorage::decodePlayer(ServerPlayer &player,
                                                 const nbt::RootTag &root) {
  LoadedPlayerData result;
  result.rawDocument = root;
  const nbt::Tag &c = root.value;
  if (!c.isCompound())
    return result;

  // Pos
  if (const nbt::Tag *posTag = field(c, "Pos");
      posTag && posTag->isList() && posTag->asList().size() >= 3) {
    const auto &l = posTag->asList();
    const auto x = tagAsDouble(l[0]);
    const auto y = tagAsDouble(l[1]);
    const auto z = tagAsDouble(l[2]);
    if (x && y && z && std::isfinite(*x) && std::isfinite(*y) &&
        std::isfinite(*z)) {
      player.setPos(
          std::clamp(*x, -3.0000512e7, 3.0000512e7),
          std::clamp(*y, -2.0e7, 2.0e7),
          std::clamp(*z, -3.0000512e7, 3.0000512e7));
      player.setOldPosAndRot();
    }
  }

  // Motion
  if (const nbt::Tag *motTag = field(c, "Motion");
      motTag && motTag->isList() && motTag->asList().size() >= 3) {
    const auto &l = motTag->asList();
    auto vx = tagAsDouble(l[0]);
    auto vy = tagAsDouble(l[1]);
    auto vz = tagAsDouble(l[2]);
    if (vx && vy && vz && std::isfinite(*vx) && std::isfinite(*vy) &&
        std::isfinite(*vz)) {
      if (std::abs(*vx) > 10.0)
        *vx = 0.0;
      if (std::abs(*vy) > 10.0)
        *vy = 0.0;
      if (std::abs(*vz) > 10.0)
        *vz = 0.0;
      player.setDeltaMovement(*vx, *vy, *vz);
    }
  }

  // Rotation
  if (const nbt::Tag *rotTag = field(c, "Rotation");
      rotTag && rotTag->isList() && rotTag->asList().size() >= 2) {
    const auto &l = rotTag->asList();
    const auto yawOpt = tagAsDouble(l[0]);
    const auto pitchOpt = tagAsDouble(l[1]);
    if (yawOpt && pitchOpt) {
      const float yaw = static_cast<float>(*yawOpt);
      const float pitch = static_cast<float>(*pitchOpt);
      if (std::isfinite(yaw) && std::isfinite(pitch)) {
        player.yaw = std::fmod(yaw, 360.0f);
        player.pitch = std::clamp(pitch, -90.0f, 90.0f);
        player.setYHeadRot(player.yaw);
        player.setOldPosAndRot();
      }
    }
  }

  // Base entity fields
  if (auto fd = realField(c, "fall_distance"))
    player.fallDistance = *fd;
  if (auto fire = intField(c, "Fire"))
    player.remainingFireTicks = static_cast<int>(*fire);
  if (auto air = intField(c, "Air"))
    player.setAirSupply(static_cast<int>(*air));
  player.onGround = boolField(c, "OnGround", player.onGround);
  player.setInvulnerable(boolField(c, "Invulnerable", player.isInvulnerable()));
  if (auto pc = intField(c, "PortalCooldown"))
    player.portalCooldown = static_cast<int>(*pc);
  if (const nbt::Tag *uuidTag = field(c, "UUID");
      uuidTag && uuidTag->isIntArray() && uuidTag->asInts().size() == 4) {
    const auto &ints = uuidTag->asInts();
    // A player joining an active session can already be indexed. A conflicting
    // saved UUID must not replace another entity or invalidate the login key.
    EntitySectionManager::setUuid(player, {ints[0], ints[1], ints[2], ints[3]});
  }

  // Dimension
  if (const nbt::Tag *dimTag = field(c, "Dimension");
      dimTag && dimTag->isString() && !dimTag->asStringView().empty()) {
    try {
      result.dimension = normalizeDimensionId(dimTag->asStringView());
    } catch (...) {
      result.dimension = "minecraft:overworld";
    }
  }

  // GameMode
  if (auto gm = intField(c, "playerGameType")) {
    result.gameMode = std::clamp(static_cast<int>(*gm), 0, 3);
    applyGameModeToPlayer(player, result.gameMode);
  } else {
    result.gameMode = player.effectiveGameMode();
  }
  if (auto prevGm = intField(c, "previousPlayerGameType")) {
    result.previousGameMode = std::clamp(static_cast<int>(*prevGm), 0, 3);
  }

  // Abilities (may override flying/mayBuild within mode)
  if (const nbt::Tag *ab = field(c, "abilities"); ab && ab->isCompound()) {
    player.flying = boolField(*ab, "flying", player.flying);
    player.mayBuild = boolField(*ab, "mayBuild", player.mayBuild);
  }

  // LivingEntity + ServerPlayer fields (Health, attributes, active_effects,
  // equipment, EnderItems, TimeSinceRest, warden_spawn_tracker, seenCredits, etc.)
  player.readAdditionalSaveData(c);

  // SelectedItemSlot & Inventory
  const int selSlot =
      std::clamp(static_cast<int>(intField(c, "SelectedItemSlot").value_or(0)),
                 0, 8);
  std::array<ItemStack, 41> loadedInv{};
  // Seed armor/offhand from LivingEntity equipment_ if loaded via readAdditionalSaveData
  loadedInv[36] = player.getItemBySlot(EquipmentSlot::Feet);
  loadedInv[37] = player.getItemBySlot(EquipmentSlot::Legs);
  loadedInv[38] = player.getItemBySlot(EquipmentSlot::Chest);
  loadedInv[39] = player.getItemBySlot(EquipmentSlot::Head);
  loadedInv[40] = player.getItemBySlot(EquipmentSlot::OffHand);

  if (const nbt::Tag *invTag = field(c, "Inventory");
      invTag && invTag->isList()) {
    for (const nbt::Tag &entry : invTag->asList()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *slotTag = entry.get("Slot");
      if (!slotTag || !slotTag->isInteger())
        continue;
      int slot = static_cast<int>(slotTag->asNumber());
      // Support both 26.1 (0..35, 36..40) and legacy pre-1.21.5 armor/offhand (100..103, -106)
      if (slot == 100)
        slot = 36;
      else if (slot == 101)
        slot = 37;
      else if (slot == 102)
        slot = 38;
      else if (slot == 103)
        slot = 39;
      else if (slot == -106 || static_cast<std::uint8_t>(slot) == 150)
        slot = 40;
      if (slot < 0 || slot >= static_cast<int>(loadedInv.size()))
        continue;
      if (auto decoded = decodeItemStackNbt(entry); decoded && !decoded->empty())
        loadedInv[static_cast<std::size_t>(slot)] = std::move(*decoded);
    }
  }
  player.syncInventoryFromSession(loadedInv, selSlot);

  // FoodData
  if (auto fl = intField(c, "foodLevel"))
    player.foodData.foodLevel = std::clamp(static_cast<int>(*fl), 0, 20);
  if (auto ftt = intField(c, "foodTickTimer"))
    player.foodData.tickTimer = std::max(0, static_cast<int>(*ftt));
  if (auto fs = realField(c, "foodSaturationLevel"))
    player.foodData.saturationLevel = static_cast<float>(*fs);
  if (auto fe = realField(c, "foodExhaustionLevel"))
    player.foodData.exhaustionLevel = static_cast<float>(*fe);

  // XP / Sleep
  if (auto st = intField(c, "SleepTimer"))
    player.sleepCounter = static_cast<int>(*st);
  if (auto xpL = intField(c, "XpLevel"))
    player.experienceLevel = std::max(0, static_cast<int>(*xpL));
  if (auto xpP = realField(c, "XpP"))
    player.experienceProgress = std::clamp(static_cast<float>(*xpP), 0.0f, 1.0f);
  if (auto xpT = intField(c, "XpTotal"))
    player.totalExperience = std::max(0, static_cast<int>(*xpT));
  if (auto xpS = intField(c, "XpSeed"))
    player.enchantmentSeed = static_cast<int>(*xpS);

  // RespawnConfig
  player.respawnPos.reset();
  player.respawnDimensionId = "minecraft:overworld";
  player.respawnYaw = 0.0f;
  player.respawnPitch = 0.0f;
  player.respawnForced = false;
  if (const nbt::Tag *respawnTag = field(c, "respawn");
      respawnTag && respawnTag->isCompound()) {
    const nbt::Tag *posArr = field(*respawnTag, "pos");
    if (posArr && posArr->isIntArray() && posArr->asInts().size() == 3) {
      const auto &ints = posArr->asInts();
      player.respawnPos = Pos{ints[0], ints[1], ints[2]};
    } else if (posArr && posArr->isList() && posArr->asList().size() >= 3) {
      const auto &l = posArr->asList();
      if (l[0].isInteger() && l[1].isInteger() && l[2].isInteger()) {
        player.respawnPos = Pos{static_cast<int>(l[0].asNumber()),
                                static_cast<int>(l[1].asNumber()),
                                static_cast<int>(l[2].asNumber())};
      }
    }
    if (const nbt::Tag *dimTag = field(*respawnTag, "dimension");
        dimTag && dimTag->isString() && !dimTag->asStringView().empty()) {
      try {
        player.respawnDimensionId =
            normalizeDimensionId(dimTag->asStringView());
      } catch (...) {
        player.respawnDimensionId = "minecraft:overworld";
      }
    }
    if (auto yaw = realField(*respawnTag, "yaw"))
      player.respawnYaw = static_cast<float>(*yaw);
    else if (auto angle = realField(*respawnTag, "angle"))
      player.respawnYaw = static_cast<float>(*angle);
    if (auto pitch = realField(*respawnTag, "pitch")) {
      const float p = static_cast<float>(*pitch);
      if (std::isfinite(p))
        player.respawnPitch = std::clamp(p, -90.0f, 90.0f);
    }
    result.respawnForced = boolField(*respawnTag, "forced", false);
    player.respawnForced = result.respawnForced;
  } else {
    // Matches 26.1 InlineBlockPosFormatFix (58-75) + PlayerRespawnDataFix (14-28):
    // when modern `respawn` compound is absent, migrate legacy SpawnX/Y/Z/Angle/
    // Dimension/Forced fields directly so callers invoking decodePlayer on pre-26.1
    // player NBT recover the player's respawn configuration cleanly.
    const auto sx = intField(c, "SpawnX");
    const auto sy = intField(c, "SpawnY");
    const auto sz = intField(c, "SpawnZ");
    if (sx && sy && sz) {
      player.respawnPos = Pos{static_cast<int>(*sx), static_cast<int>(*sy),
                              static_cast<int>(*sz)};
      if (const nbt::Tag *dimTag = field(c, "SpawnDimension")) {
        if (dimTag->isString() && !dimTag->asStringView().empty()) {
          try {
            player.respawnDimensionId =
                normalizeDimensionId(dimTag->asStringView());
          } catch (...) {
            player.respawnDimensionId = "minecraft:overworld";
          }
        } else if (dimTag->isInteger()) {
          if (dimTag->asNumber() == -1)
            player.respawnDimensionId = "minecraft:the_nether";
          else if (dimTag->asNumber() == 1)
            player.respawnDimensionId = "minecraft:the_end";
        }
      }
      if (auto angle = realField(c, "SpawnAngle");
          angle && std::isfinite(*angle)) {
        player.respawnYaw = static_cast<float>(*angle);
      }
      player.respawnPitch = 0.0f;
      result.respawnForced = boolField(c, "SpawnForced", false);
      player.respawnForced = result.respawnForced;
    }
  }

  if (const nbt::Tag *rbTag = field(c, "recipeBook");
      rbTag && rbTag->isCompound()) {
    result.recipeBook = *rbTag;
  }

  return result;
}

void PlayerDataStorage::save(const ServerPlayer &player,
                             std::string_view dimensionId, bool respawnForced,
                             const nbt::RootTag *existingDocument,
                             const nbt::Tag *recipeBookTag) const {
  save(formatUuid(player.uuid), player, dimensionId, respawnForced,
       existingDocument, recipeBookTag);
}

void PlayerDataStorage::save(std::string_view dashedUuid,
                             const ServerPlayer &player,
                             std::string_view dimensionId, bool respawnForced,
                             const nbt::RootTag *existingDocument,
                             const nbt::Tag *recipeBookTag) const {
  if (worldDir_.empty())
    return;
  const std::string cleanUuid = sanitizeUuidFilename(dashedUuid);
  if (cleanUuid.empty())
    throw nbt::Error("cannot save player data with empty UUID");
  const nbt::RootTag doc = encodePlayer(player, dimensionId, respawnForced,
                                        existingDocument, recipeBookTag);
  saved_data::writeGzipNbtAtomic(playerFilePath(cleanUuid), doc,
                                 /*keepOldBackup=*/true);
}

std::optional<nbt::RootTag>
PlayerDataStorage::readRaw(std::string_view dashedUuid) const {
  if (worldDir_.empty())
    return std::nullopt;
  const std::string cleanUuid = sanitizeUuidFilename(dashedUuid);
  if (cleanUuid.empty())
    return std::nullopt;

  const auto primary = playerFilePath(cleanUuid);
  std::error_code ec;
  if (std::filesystem::exists(primary, ec) && !ec) {
    try {
      if (auto loaded = saved_data::readGzipNbt(primary)) {
        upgradePlayerRootInPlace(*loaded);
        return loaded;
      }
    } catch (const std::exception &) {
      backupCorruptedFile(primary, cleanUuid);
    }
  }

  const auto oldPath = playerOldFilePath(cleanUuid);
  if (std::filesystem::exists(oldPath, ec) && !ec) {
    try {
      if (auto loaded = saved_data::readGzipNbt(oldPath)) {
        upgradePlayerRootInPlace(*loaded);
        return loaded;
      }
    } catch (const std::exception &) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

std::optional<LoadedPlayerData>
PlayerDataStorage::load(std::string_view dashedUuid,
                        ServerPlayer &player) const {
  auto raw = readRaw(dashedUuid);
  if (!raw)
    return std::nullopt;
  return decodePlayer(player, *raw);
}

std::optional<LoadedPlayerData>
PlayerDataStorage::load(ServerPlayer &player) const {
  return load(formatUuid(player.uuid), player);
}

} // namespace tuff
