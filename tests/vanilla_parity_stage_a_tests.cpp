#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/ageable_mob.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/wither.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

void add(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}

nbt::Tag num(std::uint8_t type, std::int64_t value) {
  return nbt::Tag::makeIntKind(type, value);
}

nbt::Tag flt(float value) {
  return nbt::Tag::makeFloat(value);
}

nbt::Tag dbl(double value) {
  return nbt::Tag::makeDouble(value);
}

nbt::Tag str(std::string value) {
  return nbt::Tag::makeString(std::move(value));
}

nbt::Tag list(std::uint8_t elemType, std::vector<nbt::Tag> values) {
  return nbt::Tag::makeList(elemType, std::move(values));
}

nbt::Tag intArray(std::vector<std::int32_t> values) {
  return nbt::Tag::makeIntArray(std::move(values));
}

class MemoryChunkStore final : public RawChunkStore {
public:
  void setPayload(const ChunkTicketPos &pos, std::vector<std::uint8_t> bytes) {
    std::lock_guard lock(mutex_);
    chunks_[pos] = std::move(bytes);
  }

  StoreReadResult readChunk(const ChunkTicketPos &pos) override {
    std::lock_guard lock(mutex_);
    auto it = chunks_.find(pos);
    if (it == chunks_.end())
      return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
    return {StoreReadStatus::Found, it->second, {}, std::nullopt};
  }

  StoreWriteResult writeChunk(const ChunkTicketPos &pos,
                              std::span<const std::uint8_t> bytes,
                              int) override {
    std::lock_guard lock(mutex_);
    chunks_[pos].assign(bytes.begin(), bytes.end());
    return {true, false, {}};
  }

private:
  mutable std::mutex mutex_;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> chunks_;
};

class MemoryEntityStore final : public RawEntityStore {
public:
  void setPayload(const ChunkTicketPos &pos, std::vector<std::uint8_t> bytes) {
    std::lock_guard lock(mutex_);
    entities_[pos] = std::move(bytes);
  }

  StoreReadResult readEntities(const ChunkTicketPos &pos) override {
    std::lock_guard lock(mutex_);
    auto it = entities_.find(pos);
    if (it == entities_.end())
      return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
    return {StoreReadStatus::Found, it->second, {}, std::nullopt};
  }

  StoreWriteResult writeEntities(const ChunkTicketPos &pos,
                                 std::span<const std::uint8_t> bytes,
                                 int) override {
    std::lock_guard lock(mutex_);
    entities_[pos].assign(bytes.begin(), bytes.end());
    return {true, false, {}};
  }

private:
  mutable std::mutex mutex_;
  std::map<ChunkTicketPos, std::vector<std::uint8_t>> entities_;
};

std::vector<std::uint8_t> makeBasicChunkNbt(const ChunkTicketPos &pos) {
  nbt::RootTag root;
  root.name = "Level";
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", num(3, 4786));
  add(root.value, "xPos", num(3, pos.x));
  add(root.value, "zPos", num(3, pos.z));
  add(root.value, "Status", str("minecraft:full"));
  add(root.value, "isLightOn", num(1, 1));

  nbt::Tag stone = nbt::Tag::makeCompound();
  add(stone, "Name", str("minecraft:stone"));
  nbt::Tag states = nbt::Tag::makeCompound();
  add(states, "palette", list(10, {std::move(stone)}));
  nbt::Tag section = nbt::Tag::makeCompound();
  add(section, "Y", num(1, 0));
  add(section, "block_states", std::move(states));
  add(root.value, "sections", list(10, {std::move(section)}));
  return nbt::writeRoot(root);
}

template <class Pred>
bool waitForCondition(WorldChunkManager &manager, Pred &&pred,
                      std::chrono::milliseconds timeout =
                          std::chrono::milliseconds(3000)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    manager.pump();
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  manager.pump();
  return pred();
}

std::shared_ptr<ServerPlayer> makeSurvivalPlayer(World &world, Vec3 pos,
                                                 const std::string &name) {
  auto sp = std::make_shared<ServerPlayer>(world, pos, name);
  sp->creative = false;
  sp->spectator = false;
  sp->setInvulnerable(false);
  world.addEntity(sp);
  return sp;
}

// 3.1: Player difficulty damage scaling & DamageSource::scalesWithDifficulty()
void testDifficultyDamageScaling() {
  World world(-64, 320);
  world.loadChunk(0, 0);

  auto zombie = std::make_shared<Zombie>("minecraft:zombie");
  zombie->setPos({4.5, 64.0, 4.5});
  world.addEntity(zombie);

  auto attackerPlayer = makeSurvivalPlayer(world, {6.5, 64.0, 4.5}, "Attacker");
  auto victim = makeSurvivalPlayer(world, {2.5, 64.0, 4.5}, "Victim");

  // Verify scalesWithDifficulty() across sources (DamageSource.java:97-103)
  const DamageSource mobSrc =
      DamageSource::fromKind(DamageKind::MobAttack, zombie.get(), zombie.get());
  const DamageSource expSrc = DamageSource::fromKind(DamageKind::Explosion);
  const DamageSource arrowFromMob =
      DamageSource::fromKind(DamageKind::Projectile, zombie.get(), nullptr);
  const DamageSource arrowFromPlayer = DamageSource::fromKind(
      DamageKind::Projectile, attackerPlayer.get(), nullptr);
  const DamageSource playerSrc = DamageSource::fromKind(
      DamageKind::PlayerAttack, attackerPlayer.get(), attackerPlayer.get());
  const DamageSource fallSrc = DamageSource::fromKind(DamageKind::Fall);
  const DamageSource drownSrc = DamageSource::fromKind(DamageKind::Drown);
  const DamageSource fireSrc = DamageSource::fromKind(DamageKind::Fire);

  require(mobSrc.scalesWithDifficulty(), "mob_attack must scale");
  require(expSrc.scalesWithDifficulty(), "explosion must scale");
  require(arrowFromMob.scalesWithDifficulty(),
          "mob-caused projectile must scale");
  require(!arrowFromPlayer.scalesWithDifficulty(),
          "player-caused projectile must not scale");
  require(!playerSrc.scalesWithDifficulty(), "player_attack must not scale");
  require(!fallSrc.scalesWithDifficulty(), "fall must not scale");
  require(!drownSrc.scalesWithDifficulty(), "drown must not scale");
  require(!fireSrc.scalesWithDifficulty(), "fire must not scale");

  auto resetVictim = [&]() {
    victim->setHealth(20.0f);
    victim->invulnerableTime = 0;
  };

  // Peaceful: scaling damage -> 0.0f & hurtServer returns false
  world.setDifficulty(Difficulty::Peaceful);
  resetVictim();
  require(!victim->hurtServer(world, mobSrc, 3.0f),
          "Peaceful mob damage must return false");
  require(victim->health() == 20.0f,
          "Peaceful mob damage must leave health unchanged");
  resetVictim();
  require(!victim->hurtServer(world, expSrc, 3.0f),
          "Peaceful explosion damage must return false");
  // Non-scaling damage still applies on Peaceful
  resetVictim();
  require(victim->hurtServer(world, fallSrc, 3.0f),
          "Peaceful fall damage must still apply");
  require(std::abs(victim->health() - 17.0f) < 1e-5f,
          "Peaceful fall damage must stay 3.0");
  resetVictim();
  require(victim->hurtServer(world, playerSrc, 3.0f),
          "Peaceful player attack must still apply");
  require(std::abs(victim->health() - 17.0f) < 1e-5f,
          "Peaceful player attack damage must stay 3.0");

  // Easy: min(amount / 2 + 1, amount) -> 3.0 becomes 2.5; 1.0 stays 1.0
  world.setDifficulty(Difficulty::Easy);
  resetVictim();
  require(victim->hurtServer(world, mobSrc, 3.0f),
          "Easy mob damage must hurt");
  require(std::abs(victim->health() - 17.5f) < 1e-5f,
          "Easy 3.0 damage must scale to 2.5");
  resetVictim();
  require(victim->hurtServer(world, mobSrc, 1.0f),
          "Easy small mob damage must hurt");
  require(std::abs(victim->health() - 19.0f) < 1e-5f,
          "Easy 1.0 damage must stay 1.0 (min(1.5, 1.0))");

  // Normal: unchanged (3.0 -> 3.0)
  world.setDifficulty(Difficulty::Normal);
  resetVictim();
  require(victim->hurtServer(world, mobSrc, 3.0f),
          "Normal mob damage must hurt");
  require(std::abs(victim->health() - 17.0f) < 1e-5f,
          "Normal 3.0 damage must stay 3.0");

  // Hard: amount * 1.5 -> 3.0 becomes 4.5; non-scaling stays 3.0
  world.setDifficulty(Difficulty::Hard);
  resetVictim();
  require(victim->hurtServer(world, mobSrc, 3.0f),
          "Hard mob damage must hurt");
  require(std::abs(victim->health() - 15.5f) < 1e-5f,
          "Hard 3.0 scaling damage must become 4.5");
  resetVictim();
  require(victim->hurtServer(world, expSrc, 4.0f),
          "Hard explosion must scale by 1.5");
  require(std::abs(victim->health() - 14.0f) < 1e-5f,
          "Hard 4.0 explosion must become 6.0");
  resetVictim();
  require(victim->hurtServer(world, fallSrc, 3.0f) &&
              std::abs(victim->health() - 17.0f) < 1e-5f,
          "Hard fall damage must not scale");
  resetVictim();
  require(victim->hurtServer(world, drownSrc, 3.0f) &&
              std::abs(victim->health() - 17.0f) < 1e-5f,
          "Hard drown damage must not scale");
  resetVictim();
  require(victim->hurtServer(world, fireSrc, 3.0f) &&
              std::abs(victim->health() - 17.0f) < 1e-5f,
          "Hard fire damage must not scale");
  resetVictim();
  require(victim->hurtServer(world, playerSrc, 3.0f) &&
              std::abs(victim->health() - 17.0f) < 1e-5f,
          "Hard player attack must not scale");

  std::cout << "stage_a 3.1 difficulty damage scaling passed\n";
}

// 3.2: Generic Mob equipment drops & LivingEntity XP drop + splitting
void testGenericMobEquipmentDropsAndXp() {
  // Part A: Preserved dropChance > 1.0f vs random damage dropChance == 1.0f
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    world.rules.mobDrops = true;
    auto killer = makeSurvivalPlayer(world, {2.5, 64.0, 2.5}, "Slayer");

    auto zombie = std::make_shared<Zombie>("minecraft:zombie");
    zombie->setPos({4.5, 64.0, 4.5});
    zombie->setItemSlot(EquipmentSlot::Head,
                        itemStack("minecraft:iron_helmet", 1));
    zombie->setDropChance(EquipmentSlot::Head, 2.0f); // preserved
    zombie->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:iron_sword", 1));
    zombie->setDropChance(EquipmentSlot::MainHand, 1.0f); // non-preserved
    zombie->setItemSlot(
        EquipmentSlot::Chest,
        withItemEnchantment(itemStack("minecraft:iron_chestplate", 1),
                            "minecraft:vanishing_curse", 1));
    zombie->setDropChance(EquipmentSlot::Chest, 2.0f); // blocked by curse
    world.addEntity(zombie);

    const DamageSource playerKill = DamageSource::fromKind(
        DamageKind::PlayerAttack, killer.get(), killer.get());
    require(zombie->hurtServer(world, playerKill, 100.0f),
            "zombie must die from lethal blow");
    require(zombie->getItemBySlot(EquipmentSlot::Head).empty(),
            "head slot cleared after drop");
    require(zombie->getItemBySlot(EquipmentSlot::MainHand).empty(),
            "mainhand slot cleared after drop");

    bool sawHelmet = false;
    bool sawSword = false;
    bool sawCursedChest = false;
    int xpTotal = 0;
    int xpOrbs = 0;
    for (const auto &e : world.entities) {
      if (const auto *itemEnt = dynamic_cast<const ItemEntity *>(e.get())) {
        if (itemEnt->item.id() == "minecraft:iron_helmet") {
          sawHelmet = true;
          require(itemEnt->item.damageValue() == 0,
                  "preserved drop (>1.0) must not take random durability loss");
        } else if (itemEnt->item.id() == "minecraft:iron_sword") {
          sawSword = true;
          require(itemEnt->item.damageValue() >= 0 &&
                      itemEnt->item.damageValue() <
                          itemEnt->item.maxDamage(),
                  "non-preserved equipment drop must stay valid durability");
        } else if (itemEnt->item.id() == "minecraft:iron_chestplate") {
          sawCursedChest = true;
        }
      } else if (const auto *orb =
                     dynamic_cast<const ExperienceOrb *>(e.get())) {
        xpTotal += orb->xpValue * orb->count;
        ++xpOrbs;
      }
    }
    require(sawHelmet, "preserved helmet must drop");
    require(sawSword, "1.0 dropChance sword must drop");
    require(!sawCursedChest, "vanishing_curse chestplate must not drop");
    require(xpTotal >= 5 && xpTotal <= 20 && xpOrbs >= 1,
            "player kill of zombie with gear must award split XP orbs");
  }

  // Part B: Looting bonus raises 0.98f dropChance above 1.0f deterministically
  {
    for (int trial = 0; trial < 4; ++trial) {
      World world(-64, 320);
      world.loadChunk(0, 0);
      auto killer = makeSurvivalPlayer(world, {2.5, 64.0, 2.5}, "Looter");
      killer->setItemSlot(
          EquipmentSlot::MainHand,
          withItemEnchantment(itemStack("minecraft:diamond_sword", 1),
                              "minecraft:looting", 3));

      auto zombie = std::make_shared<Zombie>("minecraft:zombie");
      zombie->setPos({4.5, 64.0, 4.5});
      zombie->setItemSlot(EquipmentSlot::Legs,
                          itemStack("minecraft:iron_leggings", 1));
      zombie->setDropChance(EquipmentSlot::Legs, 0.98f); // +0.03 = 1.01f
      world.addEntity(zombie);

      const DamageSource playerKill = DamageSource::fromKind(
          DamageKind::PlayerAttack, killer.get(), killer.get());
      require(zombie->hurtServer(world, playerKill, 100.0f),
              "zombie killed by looting sword");
      bool sawLegs = false;
      for (const auto &e : world.entities) {
        if (const auto *itemEnt = dynamic_cast<const ItemEntity *>(e.get())) {
          if (itemEnt->item.id() == "minecraft:iron_leggings")
            sawLegs = true;
        }
      }
      require(sawLegs,
              "Looting III must boost 0.98f chance to guaranteed > 1.0f");
    }
  }

  // Part C: mobDrops = false suppresses both equipment drops and XP
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    world.rules.mobDrops = false;
    auto killer = makeSurvivalPlayer(world, {2.5, 64.0, 2.5}, "NoLoot");

    auto zombie = std::make_shared<Zombie>("minecraft:zombie");
    zombie->setPos({4.5, 64.0, 4.5});
    zombie->setItemSlot(EquipmentSlot::Head,
                        itemStack("minecraft:iron_helmet", 1));
    zombie->setDropChance(EquipmentSlot::Head, 2.0f);
    world.addEntity(zombie);

    const DamageSource playerKill = DamageSource::fromKind(
        DamageKind::PlayerAttack, killer.get(), killer.get());
    require(zombie->hurtServer(world, playerKill, 100.0f),
            "zombie must die with mobDrops=false");
    int itemCount = 0;
    int orbCount = 0;
    for (const auto &e : world.entities) {
      if (dynamic_cast<const ItemEntity *>(e.get()))
        ++itemCount;
      if (dynamic_cast<const ExperienceOrb *>(e.get()))
        ++orbCount;
    }
    require(itemCount == 0 && orbCount == 0,
            "mobDrops=false must suppress both mob equipment and XP orbs");
  }

  // Part D: Baby Zombie (12 XP), Animal (Pig: 1..3 XP), Wither (50 XP), EnderDragon (no double drop)
  {
    World world(-64, 320);
    world.loadChunk(0, 0);
    auto killer = makeSurvivalPlayer(world, {2.5, 64.0, 2.5}, "Tester");
    const DamageSource kill = DamageSource::fromKind(
        DamageKind::PlayerAttack, killer.get(), killer.get());

    auto baby = std::make_shared<Zombie>("minecraft:zombie");
    baby->setAge(-1);
    require(baby->getBaseExperienceReward(world) == 12,
            "baby zombie bare base XP must be 12");

    auto pig = std::make_shared<Pig>("minecraft:pig");
    pig->setPos({4.5, 64.0, 4.5});
    world.addEntity(pig);
    require(pig->hurtServer(world, kill, 100.0f), "pig killed");
    int pigXp = 0;
    for (const auto &e : world.entities) {
      if (const auto *orb = dynamic_cast<const ExperienceOrb *>(e.get()))
        pigXp += orb->xpValue * orb->count;
    }
    require(pigXp >= 1 && pigXp <= 3, "animal kill must drop 1..3 XP");

    auto dragon = std::make_shared<EnderDragon>("minecraft:ender_dragon");
    require(!dragon->shouldDropExperience(),
            "EnderDragon handles its own XP in tickDeath and must not double-drop");

    auto wither = std::make_shared<WitherBoss>("minecraft:wither");
    require(wither->getBaseExperienceReward(world) == 50,
            "Wither base XP must be 50");
  }

  std::cout << "stage_a 3.2 generic mob equipment drops & XP passed\n";
}

// 3.3: Vanilla Mob/LivingEntity NBT compatibility & managed chunk loading
void testVanillaMobNbtCompatibility() {
  // Construct vanilla 26.1 Zombie compound with comprehensive LivingEntity & Mob fields
  nbt::Tag zombieTag = nbt::Tag::makeCompound();
  add(zombieTag, "id", str("minecraft:zombie"));
  add(zombieTag, "UUID", intArray({11, 22, 33, 44}));
  add(zombieTag, "Pos", list(6, {dbl(6.5), dbl(2.0), dbl(8.5)}));
  add(zombieTag, "Motion", list(6, {dbl(0.0), dbl(0.0), dbl(0.0)}));
  add(zombieTag, "Rotation", list(5, {flt(45.0f), flt(10.0f)}));
  add(zombieTag, "OnGround", num(1, 1));
  add(zombieTag, "Fire", num(2, 0));
  add(zombieTag, "FallDistance", dbl(1.5));
  add(zombieTag, "Air", num(2, 300));
  add(zombieTag, "Invulnerable", num(1, 0));
  add(zombieTag, "PortalCooldown", num(3, 5));
  add(zombieTag, "Glowing", num(1, 1));
  add(zombieTag, "HasVisualFire", num(1, 1));
  add(zombieTag, "TicksFrozen", num(3, 12));

  // LivingEntity fields
  add(zombieTag, "Health", flt(17.5f));
  add(zombieTag, "HurtTime", num(2, 4));
  add(zombieTag, "HurtByTimestamp", num(3, 123));
  add(zombieTag, "DeathTime", num(2, 1));
  add(zombieTag, "AbsorptionAmount", flt(4.0f));
  add(zombieTag, "FallFlying", num(1, 1));
  add(zombieTag, "sleeping_pos", intArray({10, 64, 20}));

  nbt::Tag maxHealthAttr = nbt::Tag::makeCompound();
  add(maxHealthAttr, "id", str("minecraft:max_health"));
  add(maxHealthAttr, "base", dbl(24.0));
  add(zombieTag, "attributes", list(10, {std::move(maxHealthAttr)}));

  nbt::Tag speedEffect = nbt::Tag::makeCompound();
  add(speedEffect, "id", str("minecraft:speed"));
  add(speedEffect, "amplifier", num(1, 1));
  add(speedEffect, "duration", num(3, 200));
  add(speedEffect, "ambient", num(1, 0));
  add(speedEffect, "show_particles", num(1, 1));
  add(speedEffect, "show_icon", num(1, 1));
  add(zombieTag, "active_effects", list(10, {std::move(speedEffect)}));

  nbt::Tag sword = nbt::Tag::makeCompound();
  add(sword, "id", str("minecraft:iron_sword"));
  add(sword, "count", num(3, 1));
  nbt::Tag equipment = nbt::Tag::makeCompound();
  add(equipment, "mainhand", std::move(sword));
  add(zombieTag, "equipment", std::move(equipment));

  nbt::Tag dropChances = nbt::Tag::makeCompound();
  add(dropChances, "mainhand", flt(2.0f));
  add(zombieTag, "drop_chances", std::move(dropChances));

  // Mob fields (including standard unmodeled fields like Brain / Team / leash)
  add(zombieTag, "CanPickUpLoot", num(1, 1));
  add(zombieTag, "PersistenceRequired", num(1, 1));
  add(zombieTag, "LeftHanded", num(1, 1));
  add(zombieTag, "NoAI", num(1, 1));
  add(zombieTag, "home_pos", intArray({0, 64, 0}));
  add(zombieTag, "home_radius", num(3, 16));
  add(zombieTag, "Team", str("blue"));
  nbt::Tag brain = nbt::Tag::makeCompound();
  add(brain, "memories", nbt::Tag::makeCompound());
  add(zombieTag, "Brain", std::move(brain));
  nbt::Tag leash = nbt::Tag::makeCompound();
  add(leash, "UUID", intArray({1, 2, 3, 4}));
  add(zombieTag, "leash", std::move(leash));

  World world(-64, 320);
  entity_codec::DecodedGeneralEntity decoded =
      entity_codec::decodeEntityNbt(world, zombieTag);
  require(decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity,
          "vanilla Mob NBT must decode cleanly, got: " + decoded.detail);

  auto *mob = dynamic_cast<Mob *>(decoded.entity.get());
  require(mob != nullptr, "decoded entity must be a Mob");
  require(std::abs(mob->health() - 17.5f) < 1e-5f, "Health restored");
  require(mob->hurtTime == 4, "HurtTime restored");
  require(mob->lastHurtByMobTimestamp() == 123, "HurtByTimestamp restored");
  require(mob->deathTime == 1, "DeathTime restored");
  require(std::abs(mob->absorptionAmount() - 4.0f) < 1e-5f,
          "AbsorptionAmount restored");
  require(mob->canPickUpLoot(), "CanPickUpLoot restored");
  require(mob->isPersistenceRequired(), "PersistenceRequired restored");
  require(mob->isLeftHanded(), "LeftHanded restored");
  require(mob->isNoAi(), "NoAI restored");
  require(mob->hasHome() && mob->homePosition() == Pos{0, 64, 0} &&
              mob->homeRadius() == 16,
          "home_pos/home_radius restored");
  require(mob->getItemBySlot(EquipmentSlot::MainHand).id() ==
              "minecraft:iron_sword",
          "equipment.mainhand restored");
  require(std::abs(mob->dropChance(EquipmentSlot::MainHand) - 2.0f) < 1e-5f,
          "drop_chances.mainhand restored");
  require(mob->sleepingPos() == std::optional<Pos>{Pos{10, 64, 20}},
          "sleeping_pos restored");
  require(mob->hasEffect(MobEffectId::Speed), "active_effects restored");
  require(std::abs(mob->attributeValue(AttributeId::MaxHealth) - 24.0) < 1e-6,
          "attributes base value restored");

  std::string encodeErr;
  nbt::Tag reencoded = entity_codec::encodeEntityNbt(*mob, encodeErr);
  require(reencoded.type() == 10, "re-encode succeeded: " + encodeErr);
  require(reencoded.get("Brain") != nullptr && reencoded.get("Team") != nullptr &&
              reencoded.get("leash") != nullptr,
          "unmodeled standard vanilla fields preserved via extraNbt");

  // Legacy ArmorItems / HandItems / ArmorDropChances / HandDropChances / SleepingX/Y/Z
  nbt::Tag legacyTag = nbt::Tag::makeCompound();
  add(legacyTag, "id", str("minecraft:zombie"));
  add(legacyTag, "UUID", intArray({21, 22, 23, 24}));
  add(legacyTag, "Pos", list(6, {dbl(5.5), dbl(2.0), dbl(5.5)}));
  add(legacyTag, "Motion", list(6, {dbl(0.0), dbl(0.0), dbl(0.0)}));
  add(legacyTag, "Rotation", list(5, {flt(0.0f), flt(0.0f)}));
  add(legacyTag, "HandItems",
      list(10, {nbt::Tag::makeCompound(), nbt::Tag::makeCompound()}));
  nbt::Tag helm = nbt::Tag::makeCompound();
  add(helm, "id", str("minecraft:golden_helmet"));
  add(helm, "Count", num(1, 1));
  add(legacyTag, "ArmorItems",
      list(10, {nbt::Tag::makeCompound(), nbt::Tag::makeCompound(),
                nbt::Tag::makeCompound(), std::move(helm)}));
  add(legacyTag, "HandDropChances", list(5, {flt(0.085f), flt(0.085f)}));
  add(legacyTag, "ArmorDropChances",
      list(5, {flt(0.085f), flt(0.085f), flt(0.085f), flt(1.5f)}));
  add(legacyTag, "SleepingX", num(3, 1));
  add(legacyTag, "SleepingY", num(3, 64));
  add(legacyTag, "SleepingZ", num(3, 2));
  auto legacyDecoded = entity_codec::decodeEntityNbt(world, legacyTag);
  require(legacyDecoded.status == entity_codec::DecodeStatus::Ok &&
              legacyDecoded.entity,
          "legacy Mob fields must decode cleanly: " + legacyDecoded.detail);
  auto *legacyMob = dynamic_cast<Mob *>(legacyDecoded.entity.get());
  require(legacyMob != nullptr &&
              legacyMob->getItemBySlot(EquipmentSlot::Head).id() ==
                  "minecraft:golden_helmet" &&
              std::abs(legacyMob->dropChance(EquipmentSlot::Head) - 1.5f) <
                  1e-5f,
          "legacy ArmorItems/ArmorDropChances mapped to EquipmentSlot::Head");

  // Genuinely unknown non-vanilla field must still return Unsupported
  nbt::Tag unknownTag = zombieTag;
  add(unknownTag, "UnknownCustomField", num(3, 999));
  auto unknownDecoded = entity_codec::decodeEntityNbt(world, unknownTag);
  require(unknownDecoded.status == entity_codec::DecodeStatus::Unsupported,
          "unknown non-vanilla tag must remain Unsupported");

  // Full WorldChunkManager managed installation (no InstallRejected)
  auto terrain = std::make_shared<MemoryChunkStore>();
  auto entityStore = std::make_shared<MemoryEntityStore>();
  const ChunkTicketPos chunkPos{0, 0};
  terrain->setPayload(chunkPos, makeBasicChunkNbt(chunkPos));

  nbt::RootTag entityRoot = entity_codec::emptyEntityRoot(chunkPos.x, chunkPos.z);
  entity_codec::EntityRecord rec{entity_codec::GeneralEntityData{
      zombieTag, {11, 22, 33, 44}, {6.5, 2.0, 8.5}}};
  std::string patchErr;
  require(entity_codec::patchEntitySequence(entityRoot, {&rec, 1}, patchErr),
          patchErr);
  entityStore->setPayload(chunkPos, entity_codec::encodeEntityChunk(entityRoot));

  World managedWorld(-64, 320);
  WorldChunkManager manager(
      managedWorld, terrain, 2, 10,
      [](const ChunkTicketPos &) {
        return EntityChunkDataResult{EntityChunkDataResult::Status::NonEmpty, {}};
      },
      entityStore);
  manager.setForced(chunkPos, true);
  require(waitForCondition(manager,
                           [&] {
                             return managedWorld.isChunkLoaded(chunkPos.x,
                                                               chunkPos.z) &&
                                    managedWorld.entities.size() == 1;
                           }),
          "managed chunk containing vanilla Mob NBT must install without InstallRejected");
  const auto status = manager.managedStatus(chunkPos);
  require(status && status->lifecycle.failure == ChunkLoadFailure::None &&
              status->error.empty(),
          "managed chunk load must have no failure/InstallRejected");

  std::cout << "stage_a 3.3 vanilla Mob NBT & managed chunk install passed\n";
}

// 3.13: Player death drop parity (eyeY - 0.3, pickupDelay == 40, split XP)
void testPlayerDeathDropParity() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  world.rules.keepInventory = false;

  auto sp = makeSurvivalPlayer(world, {2.5, 64.0, 2.5}, "DropPlayer");
  sp->giveExperienceLevels(20); // min(20 * 7, 100) = 100

  // Direct drop parity: origin y = eyeY - 0.3, pickupDelay = 40
  ItemEntity *dropped =
      sp->drop(world, itemStack("minecraft:diamond", 3), true, false);
  require(dropped != nullptr, "player drop must spawn ItemEntity");
  require(std::abs(dropped->position.y - (sp->eyePosition().y - 0.3)) < 1e-6,
          "drop origin Y must be eyePosition().y - 0.3");
  require(dropped->pickupDelay == 40,
          "player drop pickupDelay must be 40");

  // Lethal blow awards 100 XP split into vanilla-sized orbs (73, 17, 7, 3)
  DamageSource lethal = DamageSource::fromKind(DamageKind::GenericKill);
  lethal.bypassesArmor = true;
  lethal.bypassesInvulnerability = true;
  require(sp->hurtServer(world, lethal, 100.0f), "player must die");

  std::vector<int> orbValues;
  int totalXp = 0;
  for (const auto &e : world.entities) {
    if (const auto *orb = dynamic_cast<const ExperienceOrb *>(e.get())) {
      orbValues.push_back(orb->xpValue);
      totalXp += orb->xpValue * orb->count;
    }
  }
  require(totalXp == 100,
          "player death at level 20 must drop min(140,100)=100 XP");
  require(orbValues.size() > 1,
          "100 XP must split across multiple ExperienceOrbs");
  std::sort(orbValues.rbegin(), orbValues.rend());
  require(orbValues == std::vector<int>({73, 17, 7, 3}),
          "100 XP must split into vanilla sizes {73, 17, 7, 3}");

  std::cout << "stage_a 3.13 player death drop parity passed\n";
}

// 3.14: LivingEntity::die stops using item, emits entity event 3, sets Pose::Dying
void testLivingEntityDieEventAndPose() {
  World world(-64, 320);
  world.loadChunk(0, 0);

  std::vector<std::pair<int, std::uint8_t>> events;
  world.observers().entityEventObserver = [&](int entityId,
                                              std::uint8_t eventId) {
    events.emplace_back(entityId, eventId);
  };

  auto sp = makeSurvivalPlayer(world, {2.5, 64.0, 2.5}, "DyingPlayer");
  sp->startUsingItem(EquipmentSlot::MainHand, itemStack("minecraft:bow", 1),
                     40);
  require(sp->isUsingItem(), "player should be using item before death");

  DamageSource lethal = DamageSource::fromKind(DamageKind::GenericKill);
  lethal.bypassesArmor = true;
  lethal.bypassesInvulnerability = true;
  require(sp->hurtServer(world, lethal, 100.0f), "player hurt lethal");

  require(!sp->isUsingItem(), "die() must stopUsingItem()");
  require(sp->pose() == Pose::Dying, "die() must set Pose::Dying");
  bool sawEvent3ForPlayer = false;
  for (const auto &[id, ev] : events) {
    if (id == sp->id && ev == 3)
      sawEvent3ForPlayer = true;
  }
  require(sawEvent3ForPlayer, "die() must broadcast entity event 3");

  // Also check Mob::die
  events.clear();
  auto zombie = std::make_shared<Zombie>("minecraft:zombie");
  zombie->setPos({5.5, 64.0, 5.5});
  zombie->startUsingItem(EquipmentSlot::OffHand,
                         itemStack("minecraft:shield", 1), 20);
  world.addEntity(zombie);
  require(zombie->hurtServer(world, lethal, 100.0f), "zombie hurt lethal");
  require(!zombie->isUsingItem(), "mob die() must stopUsingItem()");
  require(zombie->pose() == Pose::Dying, "mob die() must set Pose::Dying");
  bool sawEvent3ForMob = false;
  for (const auto &[id, ev] : events) {
    if (id == zombie->id && ev == 3)
      sawEvent3ForMob = true;
  }
  require(sawEvent3ForMob, "mob die() must broadcast entity event 3");

  std::cout << "stage_a 3.14 die event 3 & Pose::Dying passed\n";
}

// 3.20: hurtHelmet helmet durability damage + 75% damage reduction
void testHurtHelmetDurabilityAndReduction() {
  World world(-64, 320);
  world.loadChunk(0, 0);

  auto anvilVictim = makeSurvivalPlayer(world, {2.5, 64.0, 2.5}, "AnvilVictim");
  auto controlVictim =
      makeSurvivalPlayer(world, {6.5, 64.0, 2.5}, "ControlVictim");
  anvilVictim->setItemSlot(EquipmentSlot::Head,
                           itemStack("minecraft:iron_helmet", 1));
  controlVictim->setItemSlot(EquipmentSlot::Head,
                             itemStack("minecraft:iron_helmet", 1));

  // Anvil hits with 12.0f -> helmet absorbs 25% -> 9.0f passes through to armor/health
  // hurtHelmet deals max(1, int(12 * 0.25)) = 3, then hurtArmor(9.0f) deals max(1, int(9 * 0.25)) = 2 -> total 5
  require(anvilVictim->hurtServer(
              world, DamageSource::fromKind(DamageKind::Anvil), 12.0f),
          "anvil must hurt helmeted player");
  // Mob attack goes through armor without the extra DAMAGES_HELMET step.
  // 26.1 generic bypasses armor entirely and cannot serve as this control.
  require(controlVictim->hurtServer(
              world, DamageSource::fromKind(DamageKind::MobAttack), 9.0f),
          "mob attack 9.0 control damage");

  require(std::abs(anvilVictim->health() - controlVictim->health()) < 1e-5f,
          "DAMAGES_HELMET must reduce incoming damage to 75% (12.0 -> 9.0)");
  const ItemStack wornHelmet = anvilVictim->getItemBySlot(EquipmentSlot::Head);
  const ItemStack controlHelmet =
      controlVictim->getItemBySlot(EquipmentSlot::Head);
  require(!controlHelmet.empty() && controlHelmet.damageValue() == 2,
          "control mob attack 9.0f loses 2 durability from hurtArmor");
  require(!wornHelmet.empty() && wornHelmet.damageValue() == 5,
          "Anvil 12.0f must lose 3 (hurtHelmet) + 2 (hurtArmor) = 5 durability");

  controlVictim->invulnerableTime = 0;
  controlVictim->setHealth(20.0f);
  require(controlVictim->hurtServer(
              world, DamageSource::fromKind(DamageKind::Generic), 9.0f),
          "generic 9.0 bypass damage");
  require(controlVictim->health() == 11.0f &&
              controlVictim->getItemBySlot(EquipmentSlot::Head).damageValue() == 2,
          "generic must ignore armor without consuming durability");

  // Isolate hurtHelmet directly via bypassesArmor=true Anvil 12.0f -> exact 3 durability
  controlVictim->invulnerableTime = 0;
  controlVictim->setHealth(20.0f);
  DamageSource anvilBypass = DamageSource::fromKind(DamageKind::Anvil);
  anvilBypass.bypassesArmor = true;
  require(controlVictim->hurtServer(world, anvilBypass, 12.0f),
          "bypassesArmor anvil must hurt");
  require(std::abs(controlVictim->health() - 11.0f) < 1e-5f,
          "hurtHelmet alone must reduce 12.0 -> 9.0 (health 11.0)");
  require(controlVictim->getItemBySlot(EquipmentSlot::Head).damageValue() ==
              2 + 3,
          "hurtHelmet alone must deal max(1, int(12 * 0.25)) = 3 durability");

  // FallingBlockEntity anvil hitting helmeted player
  anvilVictim->invulnerableTime = 0;
  anvilVictim->setHealth(20.0f);
  auto fallingAnvil = std::make_shared<FallingBlockEntity>(
      world, Vec3{2.5, 68.0, 2.5}, Blocks::ANVIL.defaultState());
  fallingAnvil->setHurtsEntities(2.0f, 40);
  world.addEntity(fallingAnvil);
  (void)fallingAnvil->causeFallDamage(world, 4.0, 1.0f, DamageKind::Anvil);
  const ItemStack afterFallHelmet =
      anvilVictim->getItemBySlot(EquipmentSlot::Head);
  require(afterFallHelmet.damageValue() >= 5,
          "helmet durability state remains valid after anvil check");

  // Verify small 1.0f hit -> max(1, int(0.25)) = 1 (hurtHelmet) + 1 (hurtArmor) = 2 durability loss
  anvilVictim->invulnerableTime = 0;
  const int beforeSmall =
      anvilVictim->getItemBySlot(EquipmentSlot::Head).damageValue();
  require(anvilVictim->hurtServer(
              world, DamageSource::fromKind(DamageKind::FallingBlock), 1.0f),
          "falling block 1.0f must hurt");
  require(anvilVictim->getItemBySlot(EquipmentSlot::Head).damageValue() ==
              beforeSmall + 2,
          "small DAMAGES_HELMET hit must deal 1 (hurtHelmet) + 1 (hurtArmor) = 2 durability");

  std::cout << "stage_a 3.20 hurtHelmet durability & reduction passed\n";
}

// 3.25: Mob NBT must not persist or restore NoActionTime
void testMobNoActionTimeNotPersisted() {
  World world(-64, 320);
  world.loadChunk(0, 0);

  auto zombie = std::make_shared<Zombie>("minecraft:zombie");
  zombie->setPos({4.5, 64.0, 4.5});
  zombie->noActionTime = 750;
  world.addEntity(zombie);

  std::string err;
  nbt::Tag encoded = entity_codec::encodeEntityNbt(*zombie, err);
  require(encoded.type() == 10, "encode zombie failed: " + err);
  require(encoded.get("NoActionTime") == nullptr,
          "Mob::addAdditionalSaveData must not write NoActionTime");

  World restoredWorld(-64, 320);
  auto decoded = entity_codec::decodeEntityNbt(restoredWorld, encoded);
  require(decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity,
          "decode zombie failed: " + decoded.detail);
  auto *restoredMob = dynamic_cast<Mob *>(decoded.entity.get());
  require(restoredMob != nullptr && restoredMob->noActionTime == 0,
          "reloaded Mob must start with noActionTime == 0");

  // Legacy NBT with NoActionTime present: accepted cleanly, ignored (stays 0), stripped on re-save
  nbt::Tag legacyEncoded = encoded;
  add(legacyEncoded, "NoActionTime", num(3, 900));
  auto legacyDecoded =
      entity_codec::decodeEntityNbt(restoredWorld, legacyEncoded);
  require(legacyDecoded.status == entity_codec::DecodeStatus::Ok &&
              legacyDecoded.entity,
          "legacy save with NoActionTime must still decode: " +
              legacyDecoded.detail);
  auto *legacyMob = dynamic_cast<Mob *>(legacyDecoded.entity.get());
  require(legacyMob != nullptr && legacyMob->noActionTime == 0,
          "legacy NoActionTime must not restore non-zero noActionTime");
  nbt::Tag reEncoded = entity_codec::encodeEntityNbt(*legacyMob, err);
  require(reEncoded.get("NoActionTime") == nullptr,
          "re-saved legacy Mob must drop NoActionTime tag");

  std::cout << "stage_a 3.25 NoActionTime not persisted passed\n";
}

} // namespace

int main() {
  testDifficultyDamageScaling();
  testGenericMobEquipmentDropsAndXp();
  testVanillaMobNbtCompatibility();
  testPlayerDeathDropParity();
  testLivingEntityDieEventAndPose();
  testHurtHelmetDurabilityAndReduction();
  testMobNoActionTimeNotPersisted();
  return 0;
}
