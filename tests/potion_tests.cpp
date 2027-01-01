#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/thrown_potion.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/item/potion_brewing.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/level/world.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace tuff;

namespace {

void check(bool cond, const char *msg) {
  if (!cond) {
    std::cerr << "potion_tests failed: " << msg << "\n";
    std::abort();
  }
}

void prepareFlatFloor(World &w, int y = 63) {
  for (int cx = -1; cx <= 1; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      w.loadChunk(cx, cz);
    }
  }
  const BlockState stone = Blocks::SMOOTH_STONE.defaultState();
  for (int x = -12; x <= 12; ++x) {
    for (int z = -12; z <= 12; ++z) {
      w.rawSetBlock({x, y, z}, stone);
    }
  }
}

void testMobEffectMetadataAndPotionContents() {
  // All 40 MobEffect registry IDs map cleanly 0..39 with official non-zero colors.
  for (int id = 0; id < 40; ++id) {
    const auto eff = mobEffectByRegistryId(id);
    check(eff.has_value(), "registry id 0..39 valid");
    check(mobEffectRegistryId(*eff) == id, "registry id roundtrip");
    check(mobEffectColor(*eff) > 0, "mob effect color populated");
  }
  check(!mobEffectByRegistryId(-1).has_value(), "negative registry id rejected");
  check(!mobEffectByRegistryId(40).has_value(), "out-of-range registry id rejected");
  check(mobEffectColor(MobEffectId::Speed) == 3402751, "speed color matches 26.1");
  check(mobEffectColor(MobEffectId::Oozing) == 10092451, "oozing color matches 26.1");

  // Water potion -> default water color, potionIsWaterOnly == true.
  const ItemStack water = makePotionStack("minecraft:potion", "water", 1);
  check(potionIsWaterOnly(water), "water bottle detected");
  check(potionContentsColor(water) == -13083194, "default water color");
  check(collectPotionEffects(water).empty(), "water bottle has no effects");

  // Custom color, custom name, and nested hidden_effect NBT round-trip.
  ItemComponentData comp;
  PotionContentsData pc;
  pc.potionId = "minecraft:healing";
  pc.customColor = 0x123456;
  pc.customName = "custom_elixir";
  MobEffectInstance hidden(MobEffectId::Speed, 200, 0, true, false, false);
  MobEffectInstance top(MobEffectId::Speed, 100, 1, false, true, true);
  top.hiddenEffect = std::make_unique<MobEffectInstance>(hidden);
  pc.customEffects.push_back(std::move(top));
  comp.set<ComponentId::PotionContents>(std::move(pc));
  ItemStack custom = withItemComponents(itemStack("minecraft:potion", 1), std::move(comp));

  check(!potionIsWaterOnly(custom), "healing + custom effects is not water");
  check(potionContentsColor(custom) == 0x123456, "custom_color overrides potion color");
  const auto effects = collectPotionEffects(custom);
  check(effects.size() == 2, "collectPotionEffects merges base potion and custom_effects");

  const nbt::Tag encoded = encodeItemStackNbt(custom, true);
  const auto decoded = decodeItemStackNbt(encoded);
  check(decoded.has_value() && decoded->components != nullptr, "potion NBT decode");
  const auto *dpc = decoded->components->get<ComponentId::PotionContents>();
  check(dpc != nullptr, "NBT potion_contents present");
  check(dpc->potionId == "minecraft:healing", "NBT potion id");
  check(dpc->customColor == 0x123456, "NBT custom_color");
  check(dpc->customName == "custom_elixir", "NBT custom_name");
  check(dpc->customEffects.size() == 1, "NBT custom_effects count");
  const auto &rt = dpc->customEffects[0];
  check(rt.effect == MobEffectId::Speed && rt.amplifier == 1 && rt.duration == 100 &&
            !rt.ambient && rt.visible && rt.showIcon && rt.hiddenEffect != nullptr &&
            rt.hiddenEffect->duration == 200 && rt.hiddenEffect->ambient &&
            !rt.hiddenEffect->visible && !rt.hiddenEffect->showIcon,
        "NBT hidden_effect recursive round-trip");
}

void testHungerSaturationAbsorptionAndFlags() {
  World w;
  prepareFlatFloor(w);

  auto player = std::make_shared<ServerPlayer>(w, Vec3{0.5, 64.0, 0.5}, "tester");
  player->creative = false;
  w.addEntity(player);

  // Callback tracking
  int addedCallbacks = 0;
  int removedCallbacks = 0;
  player->onMobEffectAdded = [&](const MobEffectInstance &) { ++addedCallbacks; };
  player->onMobEffectRemoved = [&](MobEffectId) { ++removedCallbacks; };

  // Invisibility & Glowing shared flags + hiddenEffect restore.
  check(player->addEffect(MobEffectInstance{MobEffectId::Invisibility, 10, 0}),
        "add invisibility");
  check(player->isInvisible(), "invisibility sets invisible flag");
  check(player->addEffect(MobEffectInstance{MobEffectId::Glowing, 2, 0}),
        "add weak short glowing");
  check(player->isGlowing(), "glowing sets glowing flag");
  check(player->addEffect(MobEffectInstance{MobEffectId::Glowing, 1, 1}),
        "stronger glowing pushes weaker into hiddenEffect");
  check(addedCallbacks == 3, "add/update fired onMobEffectAdded");
  w.tick();
  check(player->isGlowing() && player->getEffect(MobEffectId::Glowing)->amplifier == 0,
        "hidden glowing restored upon expiry");
  w.tick();
  check(!player->hasEffect(MobEffectId::Glowing) && !player->isGlowing(),
        "glowing cleared after hidden expiry");
  check(removedCallbacks == 1, "expired effect fired onMobEffectRemoved");

  // hasGlowingTag preserves glowing flag even after Glowing effect removed.
  player->setGlowingTag(true);
  player->addEffect(MobEffectInstance{MobEffectId::Glowing, 1, 0});
  w.tick();
  check(!player->hasEffect(MobEffectId::Glowing) && player->isGlowing(),
        "hasGlowingTag stays active when glowing effect expires");
  player->setGlowingTag(false);

  // Saturation instantaneous (duration 1) & multi-tick (duration 3).
  player->foodData.foodLevel = 10;
  player->foodData.saturationLevel = 0.0f;
  player->addEffect(MobEffectInstance{MobEffectId::Saturation, 1, 1}); // amp 1 -> +2 food, +4 sat
  check(player->foodData.foodLevel == 12 &&
            std::abs(player->foodData.saturationLevel - 4.0f) < 1e-4f,
        "instantaneous saturation feeds player");

  // Hunger exhaustion per tick.
  player->foodData.exhaustionLevel = 0.0f;
  player->addEffect(MobEffectInstance{MobEffectId::Hunger, 5, 1}); // 0.005 * 2 = 0.01/tick
  w.tick();
  check(player->foodData.exhaustionLevel >= 0.0099f,
        "hunger effect increases exhaustion per tick");

  // Absorption sets absorptionAmount and auto-removes when absorbed to <= 0.
  player->addEffect(MobEffectInstance{MobEffectId::Absorption, 100, 0});
  check(player->absorptionAmount() == 4.0f, "absorption grants 4 HP");
  player->setAbsorptionAmount(0.0f);
  w.tick();
  check(!player->hasEffect(MobEffectId::Absorption),
        "absorption effect removed when absorptionAmount <= 0");
}

void testTrialChambersEffects() {
  const auto slimeCount = [](const World &world) {
    int count = 0;
    for (const auto &e : world.entities)
      if (!e->isRemoved() && e->typeName() == "minecraft:slime")
        ++count;
    return count;
  };
  const auto kill = [](World &w, Zombie &zombie) {
    zombie.setNoAi(true);
    check(zombie.hurtServer(w, DamageSource::fromKind(DamageKind::GenericKill),
                            1000.0f),
          "lethal damage accepted");
  };
  // 1) Oozing spawns up to 2 size-2 slimes and respects maxEntityCramming; Slimes immune.
  {
    World w;
    prepareFlatFloor(w);
    auto slime = std::make_shared<Slime>();
    check(!slime->canBeAffected(MobEffectId::Oozing), "slime immune to oozing");
    check(!slime->addEffect(MobEffectInstance{MobEffectId::Oozing, 100, 0}),
          "addEffect oozing rejected on slime");

    auto zombie = std::make_shared<Zombie>("minecraft:zombie");
    zombie->setPos({0.5, 64.0, 0.5});
    zombie->addEffect(MobEffectInstance{MobEffectId::Oozing, 100, 0});
    w.addEntity(zombie);
    kill(w, *zombie);
    check(slimeCount(w) == 0, "oozing waits for KILLED removal");
    for (int t = 0; t < 19; ++t)
      w.tick();
    check(slimeCount(w) == 0 && !zombie->isRemoved(), "no oozing during death");
    w.tick();
    check(zombie->isRemoved(), "death animation completed");

    int spawnedSlimes = 0;
    for (const auto &ent : w.entities) {
      if (auto *s = dynamic_cast<Slime *>(ent.get())) {
        ++spawnedSlimes;
        check(s->size == 2, "oozing spawns size-2 slimes");
      }
    }
    check(spawnedSlimes == 2, "oozing spawns 2 slimes");
  }

  // OozingMobEffect.NearbySlimes samples the two-block expansion at removal.
  // Advance the dying mob alone so existing slimes cannot jump away.
  for (int nearby : {0, 1, 2}) {
    World w;
    prepareFlatFloor(w);
    w.rules.maxEntityCramming = 2;
    auto z = std::make_shared<Zombie>("minecraft:zombie");
    z->setPos({0.5, 64.0, 0.5});
    z->addEffect(MobEffectInstance{MobEffectId::Oozing, 100, 0});
    w.addEntity(z);
    kill(w, *z);
    for (int t = 0; t < 19; ++t)
      z->baseTick(w);
    for (int i = 0; i < 2; ++i) {
      auto slime = std::make_shared<Slime>();
      slime->setSize(2, true);
      slime->setPos({i < nearby ? 0.5 : 6.5, 64.0, 0.5});
      w.addEntity(slime);
    }
    z->baseTick(w);
    check(z->isRemoved() && slimeCount(w) == 2 + (2 - nearby),
          "oozing counts nearby slimes on the actual removal tick");
  }

  // Only effects still present at KILLED removal are dispatched. An early
  // discard is not a kill, and the optional immediate-removal mode is one.
  for (int mode = 0; mode < 3; ++mode) {
    World w;
    prepareFlatFloor(w);
    auto z = std::make_shared<Zombie>("minecraft:zombie");
    z->setPos({0.5, 64.0, 0.5});
    z->addEffect(MobEffectInstance{MobEffectId::Oozing, mode == 0 ? 3 : 100, 0});
    w.addEntity(z);
    w.immediateMobRemoval = mode == 2;
    kill(w, *z);
    if (mode == 1)
      z->discard();
    if (mode == 2) {
      check(z->isRemoved() && slimeCount(w) == 2, "immediate KILLED effects");
      z->triggerOnDeathMobEffects(w);
      check(slimeCount(w) == 2, "no repeated removal effects");
    } else {
      for (int t = 0; t < 20; ++t)
        w.tick();
      check(slimeCount(w) == 0, "expired effect or discarded corpse");
    }
  }

  // 2) Weaving uses the final position and requires mobGriefing on removal.
  {
    World w;
    prepareFlatFloor(w);
    auto zombie = std::make_shared<Zombie>("minecraft:zombie");
    zombie->setPos({0.5, 64.0, 0.5});
    zombie->addEffect(MobEffectInstance{MobEffectId::Weaving, 200, 0});
    w.addEntity(zombie);

    zombie->getRandom().setSeed(42);
    kill(w, *zombie);
    for (int i = 0; i < 19; ++i)
      w.tick();
    for (int dx = -1; dx <= 1; ++dx)
      for (int dz = -1; dz <= 1; ++dz)
        check(!w.getBlock({dx, 64, dz}).is(Blocks::COBWEB), "no early weaving");
    zombie->setPos({5.5, 64.0, 0.5});
    w.tick();
    int cobwebs = 0;
    for (int dx = -1; dx <= 1; ++dx)
      for (int dy = -1; dy <= 1; ++dy)
        for (int dz = -1; dz <= 1; ++dz)
          if (w.getBlock({5 + dx, 64 + dy, dz}).is(Blocks::COBWEB))
            ++cobwebs;
    check(cobwebs > 0 && cobwebs <= 3, "weaving places up to the requested webs at removal");

    // Check Weaving cobweb movement multiplier in tick (0.5 vs 0.25 horizontal speed).
    World cw;
    cw.setSeed(42);
    prepareFlatFloor(cw);
    cw.rawSetBlock({0, 64, 0}, Blocks::COBWEB.defaultState());
    cw.rawSetBlock({6, 64, 0}, Blocks::COBWEB.defaultState());
    auto weaver = std::make_shared<Zombie>("minecraft:zombie");
    weaver->setPos({0.5, 64.0, 0.5});
    weaver->addEffect(MobEffectInstance{MobEffectId::Weaving, 200, 0});
    cw.addEntity(weaver);
    auto plain = std::make_shared<Zombie>("minecraft:zombie");
    plain->setPos({6.5, 64.0, 0.5});
    cw.addEntity(plain);
    cw.tick(); // applyEffectsFromBlocks sets stuckSpeedMultiplier_ for next move
    const double weaverX0 = weaver->position.x;
    const double plainX0 = plain->position.x;
    weaver->setDeltaMovement({1.0, 0.0, 0.0});
    plain->setDeltaMovement({1.0, 0.0, 0.0});
    cw.tick();
    check((weaver->position.x - weaverX0) > (plain->position.x - plainX0) * 1.5,
          "weaving retains higher speed inside cobweb than plain mob");
  }

  // 3) WindCharged emits burst explosion pushing nearby entity on KILLED removal
  //    (20-tick death animation completion per LivingEntity.java:566-572, 708-731).
  {
    World w;
    prepareFlatFloor(w);
    auto victim = std::make_shared<Zombie>("minecraft:zombie");
    victim->setNoAi(true);
    victim->setPos({2.5, 64.0, 0.5});
    w.addEntity(victim);
    auto winded = std::make_shared<Zombie>("minecraft:zombie");
    winded->setNoAi(true);
    winded->setPos({0.5, 64.0, 0.5});
    winded->addEffect(MobEffectInstance{MobEffectId::WindCharged, 100, 0});
    w.addEntity(winded);
    winded->setHealth(0.0f);
    winded->die(w, DamageSource::fromKind(DamageKind::Generic));
    double maxVictimSpeedSq = 0.0;
    for (int t = 0; t < 20; ++t) {
      w.tick();
      maxVictimSpeedSq =
          std::max(maxVictimSpeedSq, victim->deltaMovement.lengthSqr());
    }
    check(maxVictimSpeedSq > 0.01,
          "wind_charged burst pushes nearby entity on KILLED removal");
  }

  // 4) Infested has 10% chance per hit to spawn 1..2 silverfish.
  {
    World w;
    prepareFlatFloor(w);
    auto host = std::make_shared<Zombie>("minecraft:zombie");
    host->setPos({0.5, 64.0, 0.5});
    host->attributes().setBaseValue(AttributeId::MaxHealth, 200.0);
    host->setHealth(200.0f);
    host->addEffect(MobEffectInstance{MobEffectId::Infested, 500, 0});
    w.addEntity(host);
    for (int i = 0; i < 60; ++i) {
      host->invulnerableTime = 0;
      host->hurtServer(w, DamageSource::fromKind(DamageKind::Generic), 1.0f);
    }
    int silverfish = 0;
    for (const auto &ent : w.entities) {
      if (ent && ent->typeName() == "minecraft:silverfish")
        ++silverfish;
    }
    check(silverfish >= 1, "infested spawned silverfish across hits");
  }
}

void testAreaEffectCloudAndTippedArrow() {
  World w;
  prepareFlatFloor(w);

  // Throw lingering potion of swiftness (base 1800 ticks -> cloud 0.25x = 450 ticks).
  auto thrown = std::make_shared<ThrownLingeringPotion>(
      makePotionStack("minecraft:lingering_potion", "swiftness", 1));
  thrown->setPos({0.5, 64.2, 0.5});
  thrown->deltaMovement = {0.0, -0.5, 0.0};
  w.addEntity(thrown);
  for (int t = 0; t < 4 && !thrown->isRemoved(); ++t)
    w.tick();
  check(thrown->isRemoved(), "lingering potion breaks on floor");

  AreaEffectCloud *cloud = nullptr;
  for (const auto &ent : w.entities) {
    if (auto *c = dynamic_cast<AreaEffectCloud *>(ent.get())) {
      cloud = c;
      break;
    }
  }
  check(cloud != nullptr, "lingering potion spawns AreaEffectCloud");
  check(std::abs(cloud->radius() - 3.0f) < 1e-4f, "cloud starts at radius 3.0");
  check(cloud->particle().typeId == 21 && cloud->particle().color != -1,
        "cloud syncs ENTITY_EFFECT particle with opaque color");

  // Save/load NBT preserves AreaEffectCloud state.
  nbt::Tag cloudTag = nbt::Tag::makeCompound();
  cloud->addAdditionalSaveData(cloudTag);
  AreaEffectCloud restored;
  restored.readAdditionalSaveData(cloudTag);
  check(std::abs(restored.radius() - cloud->radius()) < 1e-4f &&
            restored.duration() == cloud->duration() &&
            std::abs(restored.potionDurationScale() - 0.25f) < 1e-4f &&
            restored.particle() == cloud->particle(),
        "AreaEffectCloud NBT roundtrip");

  // Victim inside cloud gets 0.25x duration after waitTime (10 ticks) on tick % 5 == 0 (3600 * 0.25 = 900).
  auto target = std::make_shared<Zombie>("minecraft:zombie");
  target->setPos({0.5, 64.0, 0.5});
  w.addEntity(target);
  const float radiusBeforeApply = cloud->radius();
  for (int t = 0; t < 16; ++t)
    w.tick();
  const auto *spd = target->getEffect(MobEffectId::Speed);
  check(spd != nullptr && spd->duration <= 900 && spd->duration >= 890,
        "AreaEffectCloud applies 0.25x duration potion effect");
  check(cloud->radius() <= radiusBeforeApply - 0.5f,
        "AreaEffectCloud shrinks by 0.5 on application");

  // InstantHealth lingering cloud heals by 0.5x = 2 HP (amplifier 0).
  World hw;
  prepareFlatFloor(hw);
  auto healCloud = std::make_shared<AreaEffectCloud>(Vec3{0.5, 64.0, 0.5});
  healCloud->setWaitTime(0);
  healCloud->setDuration(100);
  healCloud->setPotionDurationScale(0.25f);
  healCloud->setPotionContents(
      makePotionStack("minecraft:lingering_potion", "healing", 1));
  hw.addEntity(healCloud);
  auto injured = std::make_shared<ServerPlayer>(hw, Vec3{0.5, 64.0, 0.5}, "p");
  injured->setHealth(10.0f);
  hw.addEntity(injured);
  for (int t = 0; t < 6; ++t)
    hw.tick();
  check(std::abs(injured->health() - 12.0f) < 1e-4f,
        "AreaEffectCloud instant_health heals 0.5x (2 HP)");

  // Tipped arrow sets kDataEffectColorId + 1/8 duration scaling when fired from bow.
  ItemStack tipped =
      makePotionStack("minecraft:tipped_arrow", "swiftness", 1);
  ItemStack bow = itemStack(Items::BOW, 1);
  ItemUseParams bowParams;
  bowParams.player = injured.get();
  bowParams.eyePos = injured->eyePosition();
  bowParams.findOrConsumeProjectile = [&](bool) -> std::optional<ItemStack> {
    return tipped;
  };
  const std::size_t beforeArrowEnts = hw.entities.size();
  const ItemUseResult bowRes = Items::BOW.releaseUsing(hw, bow, bowParams, 20);
  check(bowRes.outcome == InteractionOutcome::Success &&
            hw.entities.size() > beforeArrowEnts,
        "bow fires tipped arrow");
  auto *arrow = dynamic_cast<Arrow *>(hw.entities.back().get());
  check(arrow != nullptr && arrow->effectColor == potionContentsColor(tipped) &&
            arrow->customEffects.size() == 1 &&
            arrow->customEffects[0].duration == 450, // 3600 / 8 = 450
        "tipped_arrow sets effectColor and 1/8 duration");
}

void testDrinkingPotionScaleAndAttribution() {
  struct Drinker : ServerPlayer {
    using ServerPlayer::ServerPlayer;
    DamageSource received;
    float amount = 0.0f;
    bool hurtServer(World &, const DamageSource &source, float damage) override {
      received = source;
      amount = damage;
      return true;
    }
  };

  World world;
  prepareFlatFloor(world);
  auto player = std::make_shared<Drinker>(world, Vec3{0.5, 64.0, 0.5}, "p");
  world.addEntity(player);
  ItemUseParams params;
  params.player = player.get();
  for (const auto &[scale, expected] :
       {std::pair{0.0f, 1}, std::pair{0.5f, 50}, std::pair{1.0f, 101}}) {
    ItemComponentData components;
    PotionContentsData pc;
    pc.potionId = "minecraft:harming";
    pc.customEffects.emplace_back(MobEffectId::Speed, 101, 0);
    pc.customEffects.emplace_back(MobEffectId::NightVision, -1, 0);
    components.set<ComponentId::PotionContents>(std::move(pc));
    components.setExtra(ComponentId::PotionDurationScale,
                        nbt::Tag::makeFloat(scale));
    ItemStack potion = withItemComponents(itemStack(Items::POTION), std::move(components));
    if (scale == 1.0f)
      potion = withRemovedItemComponent(std::move(potion), "minecraft:potion_duration_scale");
    check(finishUsingItem(world, potion, params).consumesAction(), "finished potion use");
    check(potion.is(Items::GLASS_BOTTLE), "drinking returns a bottle");
    const auto *speed = player->getEffect(MobEffectId::Speed);
    const auto *vision = player->getEffect(MobEffectId::NightVision);
    check(speed && speed->duration == expected, "drinking floors and clamps finite duration");
    check(vision && vision->isInfiniteDuration(), "drinking keeps infinite duration");
    check(player->amount == 6.0f && player->received.causingEntity == player.get() &&
              player->received.directEntity == player.get(),
          "drinking applies full instant damage attributed to the drinker");
  }
}

void testSplashPreservesDuplicatesAndDerivesIcons() {
  struct Splash : ThrownPotion {
    using ThrownPotion::ThrownPotion;
    using ThrownPotion::onHitPotion;
  };

  World world;
  prepareFlatFloor(world);
  const Vec3 feet{0.5, 64.0, 0.5};
  auto target = std::make_shared<ServerPlayer>(world, feet, "target");
  target->setHealth(5.0f);
  world.addEntity(target);

  ItemComponentData components;
  PotionContentsData pc;
  pc.potionId = "minecraft:healing";
  pc.customEffects = {
      potionByName("healing")->effects.front(),
      {MobEffectId::Speed, 200, 0, false, false, true},
      {MobEffectId::Strength, 200, 0, false, true, false},
  };
  components.set<ComponentId::PotionContents>(std::move(pc));
  Splash splash(withItemComponents(itemStack(Items::SPLASH_POTION), std::move(components)));
  splash.setPos(feet);
  splash.onHitPotion(world, target.get(), feet);
  check(target->health() == 13.0f, "identical base and custom instant effects both apply");
  const auto *speed = target->getEffect(MobEffectId::Speed);
  const auto *strength = target->getEffect(MobEffectId::Strength);
  check(speed && !speed->showIcon && strength && strength->showIcon,
        "splash derives icon visibility from effect visibility");
}

void testPotionBrewingAndBrewingStand() {
  check(Blocks::BREWING_STAND.supported(), "BREWING_STAND marked supported");

  const ItemStack water = makePotionStack("minecraft:potion", "water", 1);
  const ItemStack wart = itemStack("minecraft:nether_wart", 1);
  const ItemStack powder = itemStack("minecraft:blaze_powder", 1);
  const ItemStack breeze = itemStack("minecraft:breeze_rod", 1);
  const ItemStack gunpowder = itemStack("minecraft:gunpowder", 1);
  const ItemStack breath = itemStack("minecraft:dragon_breath", 1);

  check(PotionBrewing::hasMix(water, wart), "water + nether_wart valid");
  const ItemStack awkward = PotionBrewing::mix(wart, water);
  auto potionIdOf = [](const ItemStack &s) -> std::string_view {
    if (!s.components) return {};
    const auto *p = s.components->get<ComponentId::PotionContents>();
    return p ? std::string_view(p->potionId) : std::string_view{};
  };
  check(potionIdOf(awkward) == "minecraft:awkward",
        "water + nether_wart -> awkward");

  check(PotionBrewing::hasMix(awkward, breeze), "awkward + breeze_rod valid");
  const ItemStack wind = PotionBrewing::mix(breeze, awkward);
  check(potionIdOf(wind) == "minecraft:wind_charged",
        "awkward + breeze_rod -> wind_charged");
  check(potionIdOf(PotionBrewing::mix(breeze, water)) == "minecraft:mundane",
        "water + breeze_rod -> mundane");

  const ItemStack splashWind = PotionBrewing::mix(gunpowder, wind);
  check(splashWind.id() == "minecraft:splash_potion" &&
            potionIdOf(splashWind) == "minecraft:wind_charged",
        "gunpowder converts to splash_potion");
  const ItemStack lingWind = PotionBrewing::mix(breath, splashWind);
  check(lingWind.id() == "minecraft:lingering_potion" &&
            potionIdOf(lingWind) == "minecraft:wind_charged",
        "dragon_breath converts to lingering_potion");
  check(PotionBrewing::isBrewingFuel(powder), "blaze_powder is brewing_fuel");

  // BrewingStandBlockEntity full 400-tick cycle + bottle states + remainder + NBT + comparator.
  World w;
  prepareFlatFloor(w);
  const Pos standPos{2, 64, 2};
  w.setBlock(standPos, Blocks::BREWING_STAND.defaultState(), 3);
  auto stand = brewingStandEntityAt(w, standPos);
  check(stand != nullptr, "BrewingStandBlockEntity created on place");

  // Sided slot restrictions check.
  check(stand->canPlaceItem(3, wart), "slot 3 accepts nether_wart");
  check(!stand->canPlaceItem(3, itemStack("minecraft:diamond", 1)),
        "slot 3 rejects non-ingredient");
  check(stand->canPlaceItem(4, powder), "slot 4 accepts blaze_powder");
  check(!stand->canPlaceItem(4, wart), "slot 4 rejects non-fuel");
  check(stand->canPlaceItem(0, water), "slot 0 accepts potion");
  check(!stand->canPlaceItem(0, wart), "slot 0 rejects ingredient");

  stand->setItem(0, makePotionStack("minecraft:splash_potion", "awkward", 1));
  stand->setItem(3, itemStack("minecraft:dragon_breath", 1));
  stand->setItem(4, itemStack("minecraft:blaze_powder", 1));
  stand->setChanged(w);

  w.tick();
  check(stand->fuel == 19 && stand->brewTime == 400,
        "tick 1 consumes blaze_powder (20 -> 19) and starts 400-tick brew (brewTime = 400)");
  check(w.getBlock(standPos).getView("has_bottle_0") == "true" &&
            w.getBlock(standPos).getView("has_bottle_1") == "false",
        "has_bottle_0 state updated");
  check(Blocks::BREWING_STAND.getAnalogOutputSignal(
            w, standPos, w.getBlock(standPos), Direction::North) > 0,
        "brewing_stand comparator signal > 0");

  for (int t = 0; t < 400; ++t)
    w.tick();

  check(stand->brewTime == 0, "brew completes at 400 ticks");
  check(stand->getItem(0).id() == "minecraft:lingering_potion" &&
            potionIdOf(stand->getItem(0)) == "minecraft:awkward",
        "splash_potion brewed to lingering_potion");
  // S3C-P1-8: consuming the last dragon_breath shrinks before querying item
  // remainder (resolves to AIR), so slot 3 empties with no extra glass bottle.
  check(stand->getItem(3).empty(),
        "last dragon_breath leaves ingredient slot empty (vanilla 26.1 parity)");

  // S3C-P1-8: when 2+ dragon_breath are present, 1 remains and 1 glass_bottle drops.
  const std::size_t entsBeforeTwoBreath = w.entities.size();
  stand->setItem(0, makePotionStack("minecraft:splash_potion", "awkward", 1));
  stand->setItem(3, itemStack("minecraft:dragon_breath", 2));
  stand->setChanged(w);
  for (int t = 0; t < 401; ++t)
    w.tick();
  check(stand->getItem(3).id() == "minecraft:dragon_breath" &&
            stand->getItem(3).count == 1,
        "2 dragon_breath consumes 1 and leaves 1 in slot 3");
  bool droppedGlassBottle = false;
  for (std::size_t i = entsBeforeTwoBreath; i < w.entities.size(); ++i) {
    if (auto *ie = dynamic_cast<ItemEntity *>(w.entities[i].get());
        ie && ie->item.is(Items::GLASS_BOTTLE)) {
      droppedGlassBottle = true;
    }
  }
  check(droppedGlassBottle,
        "non-last dragon_breath drops glass_bottle remainder in world");

  // S3C-P1-7: potion without base potion ID matches container mix predicate,
  // and PotionBrewing.mix returns it unchanged (exact Java 26.1 PotionBrewing.java:108).
  {
    ItemStack customOnlyPotion = itemStack(Items::POTION, 1);
    ItemStack gunpowder = itemStack(Items::GUNPOWDER, 1);
    check(PotionBrewing::hasContainerMix(customOnlyPotion, gunpowder),
          "no-base-ID potion matches container mix predicate");
    ItemStack mixed = PotionBrewing::mix(gunpowder, customOnlyPotion);
    check(mixed.is(Items::POTION),
          "no-base-ID potion remains unchanged in PotionBrewing::mix");
    ItemStack removedContents =
        withRemovedItemComponent(makePotionStack("minecraft:potion", "water", 1),
                                 "minecraft:potion_contents");
    check(!PotionBrewing::hasPotionMix(removedContents, wart),
          "removed potion_contents does not match potion mix");
  }

  // Removing block drops all contained items.
  const std::size_t beforeBreakEnts = w.entities.size();
  w.removeBlock(standPos, false);
  check(w.entities.size() > beforeBreakEnts, "breaking brewing stand drops contents");
}

} // namespace

int main() {
  testMobEffectMetadataAndPotionContents();
  testHungerSaturationAbsorptionAndFlags();
  testTrialChambersEffects();
  testAreaEffectCloudAndTippedArrow();
  testDrinkingPotionScaleAndAttribution();
  testSplashPreservesDuplicatesAndDerivesIcons();
  testPotionBrewingAndBrewingStand();
  std::cout << "potion tests passed\n";
  return 0;
}
