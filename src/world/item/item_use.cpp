#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/projectile.hpp"
#endif
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/decoration/end_crystal.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/item/item_use.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/world/item/item_combat_use.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/bonemeal.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/levelgen/feature.hpp"
#include "tuff/world/block/bonemeal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <numbers>
#include <type_traits>
#include <unordered_set>

namespace tuff {

Vec3 ItemUseParams::projectileOrigin(bool atEyeHeight) const {
  Vec3 origin = player ? player->eyePosition() : eyePos;
  if (!atEyeHeight)
    origin.y -= 0.1f;
  return origin;
}

namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;
} // namespace

ItemUseResult spearUse(World &world, const Item &item, ItemStack &stack,
                       const ItemUseParams &params);
void spearOnUseTick(World &world, const Item &item, ItemStack &stack,
                    const ItemUseParams &params, int remainingUseTicks);
ItemUseResult spearReleaseUsing(World &world, const Item &item, ItemStack &stack,
                                const ItemUseParams &params, int useTicks);

ItemUseResult leadUseOn(World &world, const Item &item, ItemStack &stack,
                        const ItemUseOnParams &params);
ItemUseResult leadInteractLivingEntity(World &world, const Item &item,
                                       ItemStack &stack, ServerPlayer &player,
                                       LivingEntity &target, bool creative,
                                       bool mainHand);
ItemUseResult enderEyeUseOn(World &world, const Item &item, ItemStack &stack,
                            const ItemUseOnParams &params);
ItemUseResult enderEyeUse(World &world, const Item &item, ItemStack &stack,
                          const ItemUseParams &params);
ItemUseResult debugStickUseOn(World &world, const Item &item, ItemStack &stack,
                              const ItemUseOnParams &params);

namespace {

const nbt::Tag *itemComponentOverride(const ItemStack &stack,
                                      std::string_view id) {
  if (!stack.components || itemIsComponentRemoved(stack, id))
    return nullptr;
  return stack.components->getExtra(id);
}

BlockState copyMatchingProperties(const BlockState &from, const Block &to) {
  BlockState dst = to.defaultState();
  const auto props = from.properties();
  for (const auto &[k, v] : props) {
    if (dst.hasProperty(k))
      dst = dst.with(k, v);
  }
  return dst;
}

void giveOrDropStack(World &world, ServerPlayer *player, ItemStack stack) {
  if (!player || stack.empty())
    return;
  const int accepted = player->onItemPickup ? player->onItemPickup(stack) : 0;
  if (accepted < stack.count) {
    stack.count -= std::max(0, accepted);
    world.spawnItemAt(player->position, stack);
  }
}

void createFilledResult(
    World &world, ItemStack &stack, ItemStack filled, ServerPlayer *player,
    bool creative, const std::function<void(const ItemStack &)> &creativeGive = {}) {
  if (creative) {
    if (creativeGive)
      creativeGive(filled);
    else if (player &&
             !std::any_of(player->inventory.begin(), player->inventory.end(),
                          [&](const ItemStack &item) {
                            return item.isSameItemSameComponents(filled);
                          }) &&
             player->onItemPickup)
      player->onItemPickup(filled);
  } else if (--stack.count <= 0) {
    stack = std::move(filled);
  } else {
    giveOrDropStack(world, player, std::move(filled));
  }
}

template <typename Real>
int useCooldownTicks(Real seconds) {
  if (!std::isfinite(seconds) || seconds <= 0)
    return 0;
  constexpr int maxTicks = std::numeric_limits<int>::max();
  if (static_cast<double>(seconds) >= static_cast<double>(maxTicks) / 20.0)
    return maxTicks;
  const double ticks = static_cast<double>(seconds * Real{20});
  return static_cast<int>(std::min(ticks, static_cast<double>(maxTicks)));
}

void applyAfterUseComponents(World &world, ItemStack &stack,
                             const ItemStack &before, ServerPlayer *player,
                             bool creative) {
  if (!creative && stack.count < before.count &&
      !itemIsComponentRemoved(before, "minecraft:use_remainder")) {
    ItemStack remainder;
    if (const auto *component = itemComponentOverride(before, "minecraft:use_remainder")) {
      remainder = decodeItemStackTemplateNbt(*component).value_or(ItemStack{});
    } else {
      remainder = itemStack(before.item()->useRemainderItem());
    }
    if (stack.empty())
      stack = std::move(remainder);
    else
      giveOrDropStack(world, player, std::move(remainder));
  }
  applyItemUseCooldown(before, player);
}

void consumeOrGiveRemainder(World &world, ItemStack &stack, ServerPlayer *player,
                            bool creative, std::string_view remainderId) {
  if (creative)
    return;
  --stack.count;
  if (stack.count <= 0) {
    if (!remainderId.empty())
      stack = itemStack(std::string(remainderId), 1);
    else
      stack = {};
    return;
  }
  if (!remainderId.empty() && player) {
    ItemStack rem = itemStack(std::string(remainderId), 1);
    const int accepted = player->onItemPickup ? player->onItemPickup(rem) : 0;
    if (accepted <= 0)
      world.spawnItemAt(player->position, std::string(rem.id()), rem.count);
  }
}

void shrinkOne(ItemStack &stack, bool creative) {
  if (creative || stack.empty())
    return;
  --stack.count;
  if (stack.count <= 0)
    stack = {};
}

bool hurtItemOne(World &world, ItemStack &stack, ServerPlayer *player,
                 bool creative, bool mainHand = true, int damage = 1) {
  if (creative || stack.empty())
    return false;
  if (stack.hurtAndBreak(damage, false, &world.random)) {
    if (player)
      player->broadcastBreakEvent(
          world, mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
    return true;
  }
  return false;
}

bool canLightFlameTarget(const World &world, const BlockState &state) {
  if (!(world.hasTag(state, BlockTag::Campfires) ||
        world.hasTag(state, BlockTag::Candles) ||
        world.hasTag(state, BlockTag::CandleCakes)))
    return false;
  if (state.getView("waterlogged", "false") == "true")
    return false;
  return state.getView("lit", "false") == "false";
}

bool canSurviveFireAt(World &world, Pos p, bool soul) {
  if (soul) {
    return world.hasTag(world.getBlock(p.relative(Direction::Down)),
                        BlockTag::SoulFireBaseBlocks);
  }
  const Pos below = p.relative(Direction::Down);
  const BlockState belowState = world.getBlock(below);
  if (faceSturdy(world, below, belowState, Direction::Up))
    return true;
  for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                      Direction::South, Direction::West, Direction::East}) {
    if (world.getBlock(p.relative(d)).block().metadata().ignitedByLava)
      return true;
  }
  return false;
}

float wrapDegreesF(float deg) {
  float v = std::fmod(deg, 360.0f);
  if (v >= 180.0f)
    v -= 360.0f;
  if (v < -180.0f)
    v += 360.0f;
  return v;
}

struct RayHit {
  bool hit = false;
  Pos pos{};
  Direction face = Direction::Up;
  Vec3 location{};
};

void clipAabbRay(double minX, double minY, double minZ, double maxX,
                 double maxY, double maxZ, Vec3 from, double dx, double dy,
                 double dz, double &bestScale, std::optional<Direction> &dir) {
  auto clipPlane = [&](double da, double db, double dc, double point,
                       double minB, double maxB, double minC, double maxC,
                       Direction hitDir, double fromA, double fromB,
                       double fromC) {
    const double s = (point - fromA) / da;
    const double pb = fromB + s * db;
    const double pc = fromC + s * dc;
    if (0.0 < s && s < bestScale && minB - 1.0e-7 < pb &&
        pb < maxB + 1.0e-7 && minC - 1.0e-7 < pc && pc < maxC + 1.0e-7) {
      bestScale = s;
      dir = hitDir;
    }
  };
  if (dx > 1.0e-7)
    clipPlane(dx, dy, dz, minX, minY, maxY, minZ, maxZ, Direction::West, from.x,
              from.y, from.z);
  else if (dx < -1.0e-7)
    clipPlane(dx, dy, dz, maxX, minY, maxY, minZ, maxZ, Direction::East, from.x,
              from.y, from.z);
  if (dy > 1.0e-7)
    clipPlane(dy, dz, dx, minY, minZ, maxZ, minX, maxX, Direction::Down, from.y,
              from.z, from.x);
  else if (dy < -1.0e-7)
    clipPlane(dy, dz, dx, maxY, minZ, maxZ, minX, maxX, Direction::Up, from.y,
              from.z, from.x);
  if (dz > 1.0e-7)
    clipPlane(dz, dx, dy, minZ, minX, maxX, minY, maxY, Direction::North,
              from.z, from.x, from.y);
  else if (dz < -1.0e-7)
    clipPlane(dz, dx, dy, maxZ, minX, maxX, minY, maxY, Direction::South,
              from.z, from.x, from.y);
}

enum class FluidClipMode { None, SourceOnly, Any };

RayHit povClip(World &world, Vec3 from, float yaw, float pitch, double reach,
               FluidClipMode fluidMode,
               const std::function<bool(Pos)> &canVisit = {}) {
  const double yawRad = -yaw * (std::numbers::pi / 180.0);
  const double pitchRad = pitch * (std::numbers::pi / 180.0);
  const double cosP = std::cos(pitchRad);
  const Vec3 view{std::sin(yawRad) * cosP, -std::sin(pitchRad),
                  std::cos(yawRad) * cosP};
  const Vec3 to = from + view * reach;
  const double totalDx = to.x - from.x;
  const double totalDy = to.y - from.y;
  const double totalDz = to.z - from.z;
  if (totalDx * totalDx + totalDy * totalDy + totalDz * totalDz < 1.0e-12)
    return {};

  const auto testCell = [&](Pos pos) -> RayHit {
    if (!world.isLoaded(pos) || (canVisit && !canVisit(pos)))
      return {};
    const BlockState state = world.getBlock(pos);
    double bestScale = 1.0;
    std::optional<Direction> bestDir;
    for (const ShapeBox &b : outlineShape(state)) {
      clipAabbRay(pos.x + b.x0 / 16.0, pos.y + b.y0 / 16.0, pos.z + b.z0 / 16.0,
                  pos.x + b.x1 / 16.0, pos.y + b.y1 / 16.0, pos.z + b.z1 / 16.0,
                  from, totalDx, totalDy, totalDz, bestScale, bestDir);
    }
    if (fluidMode != FluidClipMode::None) {
      const FluidState fluid = fluidStateOf(state);
      const bool match = !fluid.isEmpty() &&
                         (fluidMode == FluidClipMode::Any || fluid.isSource());
      if (match) {
        const float height = fluidHeight(world, pos, fluid);
        clipAabbRay(pos.x, pos.y, pos.z, pos.x + 1.0, pos.y + height,
                    pos.z + 1.0, from, totalDx, totalDy, totalDz, bestScale,
                    bestDir);
      }
    }
    if (bestDir) {
      return {true, pos, *bestDir,
              from + Vec3{totalDx * bestScale, totalDy * bestScale,
                          totalDz * bestScale}};
    }
    return {};
  };

  const double toX = to.x + 1.0e-7 * totalDx;
  const double toY = to.y + 1.0e-7 * totalDy;
  const double toZ = to.z + 1.0e-7 * totalDz;
  const double fromX = from.x - 1.0e-7 * totalDx;
  const double fromY = from.y - 1.0e-7 * totalDy;
  const double fromZ = from.z - 1.0e-7 * totalDz;
  int cx = static_cast<int>(std::floor(fromX));
  int cy = static_cast<int>(std::floor(fromY));
  int cz = static_cast<int>(std::floor(fromZ));
  if (RayHit hit = testCell({cx, cy, cz}); hit.hit)
    return hit;

  const double dx = toX - fromX, dy = toY - fromY, dz = toZ - fromZ;
  const auto sign = [](double v) { return (v > 0.0) - (v < 0.0); };
  const auto frac = [](double v) { return v - std::floor(v); };
  const int sx = sign(dx), sy = sign(dy), sz = sign(dz);
  const double tDeltaX = sx == 0 ? 1.0e30 : sx / dx;
  const double tDeltaY = sy == 0 ? 1.0e30 : sy / dy;
  const double tDeltaZ = sz == 0 ? 1.0e30 : sz / dz;
  double tX = tDeltaX * (sx > 0 ? 1.0 - frac(fromX) : frac(fromX));
  double tY = tDeltaY * (sy > 0 ? 1.0 - frac(fromY) : frac(fromY));
  double tZ = tDeltaZ * (sz > 0 ? 1.0 - frac(fromZ) : frac(fromZ));

  for (int step = 0; step < 64 && (tX <= 1.0 || tY <= 1.0 || tZ <= 1.0);
       ++step) {
    if (tX < tY) {
      if (tX < tZ) {
        cx += sx;
        tX += tDeltaX;
      } else {
        cz += sz;
        tZ += tDeltaZ;
      }
    } else if (tY < tZ) {
      cy += sy;
      tY += tDeltaY;
    } else {
      cz += sz;
      tZ += tDeltaZ;
    }
    if (RayHit hit = testCell({cx, cy, cz}); hit.hit)
      return hit;
  }
  return {};
}

const phmap::flat_hash_map<std::string_view, const Block *, AnkerlStringHash> &
axeStrippablesTable() {
  static const phmap::flat_hash_map<std::string_view, const Block *,
                                    AnkerlStringHash>
      m = {
      {"minecraft:oak_wood", &Blocks::STRIPPED_OAK_WOOD},
      {"minecraft:oak_log", &Blocks::STRIPPED_OAK_LOG},
      {"minecraft:dark_oak_wood", &Blocks::STRIPPED_DARK_OAK_WOOD},
      {"minecraft:dark_oak_log", &Blocks::STRIPPED_DARK_OAK_LOG},
      {"minecraft:pale_oak_wood", &Blocks::STRIPPED_PALE_OAK_WOOD},
      {"minecraft:pale_oak_log", &Blocks::STRIPPED_PALE_OAK_LOG},
      {"minecraft:acacia_wood", &Blocks::STRIPPED_ACACIA_WOOD},
      {"minecraft:acacia_log", &Blocks::STRIPPED_ACACIA_LOG},
      {"minecraft:cherry_wood", &Blocks::STRIPPED_CHERRY_WOOD},
      {"minecraft:cherry_log", &Blocks::STRIPPED_CHERRY_LOG},
      {"minecraft:birch_wood", &Blocks::STRIPPED_BIRCH_WOOD},
      {"minecraft:birch_log", &Blocks::STRIPPED_BIRCH_LOG},
      {"minecraft:jungle_wood", &Blocks::STRIPPED_JUNGLE_WOOD},
      {"minecraft:jungle_log", &Blocks::STRIPPED_JUNGLE_LOG},
      {"minecraft:spruce_wood", &Blocks::STRIPPED_SPRUCE_WOOD},
      {"minecraft:spruce_log", &Blocks::STRIPPED_SPRUCE_LOG},
      {"minecraft:warped_stem", &Blocks::STRIPPED_WARPED_STEM},
      {"minecraft:warped_hyphae", &Blocks::STRIPPED_WARPED_HYPHAE},
      {"minecraft:crimson_stem", &Blocks::STRIPPED_CRIMSON_STEM},
      {"minecraft:crimson_hyphae", &Blocks::STRIPPED_CRIMSON_HYPHAE},
      {"minecraft:mangrove_wood", &Blocks::STRIPPED_MANGROVE_WOOD},
      {"minecraft:mangrove_log", &Blocks::STRIPPED_MANGROVE_LOG},
      {"minecraft:bamboo_block", &Blocks::STRIPPED_BAMBOO_BLOCK},
  };
  return m;
}

// ---------------------------------------------------------------------------
// 对应 `BoneMealItem.growCrop`（`BoneMealItem.java:66-81`）：
// 第一步 `isValidBonemealTarget`，第二步 `isBonemealSuccess`，第三步 `performBonemeal`。
// 返回 true 表示骨粉被消耗（即使 `isBonemealSuccess` 为 false，原版也同样
// `itemStack.shrink(1)` 并返回 `InteractionResult.SUCCESS`）。
bool growCrop(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  const Block &block = state.block();
  if (!block.isValidBonemealTarget(world, pos, state))
    return false;
  if (block.isBonemealSuccess(world, world.random, pos, state)) {
    (void)block.performBonemeal(world, pos, state);
  }
  return true;
}

void applyEntityItemComponents(Entity &entity, const ItemStack &stack) {
  if (stack.components && !itemIsComponentRemoved(stack, "minecraft:custom_name")) {
    if (const auto name = stack.components->customNamePlain())
      entity.setCustomName(*name);
  }
  if (const auto *data = itemComponentOverride(stack, "minecraft:custom_data");
      data && data->isCompound() && !data->asCompound().empty()) {
    if (!entity.extraNbt)
      entity.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    entity.extraNbt->put("data", *data);
  }
}

std::shared_ptr<Entity> configurePlacedEntity(World &world,
                                             std::shared_ptr<Entity> entity,
                                             const ItemStack &stack,
                                             const ServerPlayer *player) {
  applyEntityItemComponents(*entity, stack);
  const nbt::Tag *data = itemComponentOverride(stack, "minecraft:entity_data");
  if (!data || !data->isCompound())
    return entity;
  const auto id = nbt_util::getString(*data, "id");
  const std::string_view type{entity->typeName()};
  if (!id || (*id != type && (id->find(':') != std::string_view::npos ||
                              type != "minecraft:" + std::string(*id))))
    return entity;
  if ((type == "minecraft:falling_block" ||
       type == "minecraft:command_block_minecart" ||
       type == "minecraft:spawner_minecart") &&
      (!player || player->permissionLevel < 2))
    return entity;

  std::string error;
  nbt::Tag merged = entity_codec::encodeEntityNbt(*entity, error);
  if (!merged.isCompound())
    return entity;
  for (const auto &[key, value] : data->asCompound()) {
    if (key != "id" && key != "UUID" && key != "Passengers")
      merged.put(key, value);
  }
  auto decoded = entity_codec::decodeEntityNbt(world, merged);
  if (decoded.entity)
    return std::move(decoded.entity);
  return entity;
}

bool placeMinecartEntityOnRail(World &world, Pos railPos,
                              std::string_view entityTypeId,
                              const ItemStack &stack, const ServerPlayer *player) {
  if (entityTypeId.empty())
    return false;
  const BlockState state = world.getBlock(railPos);
  if (!isRailBlock(state))
    return false;
  const double raised = railShapeIsSlope(railShapeOf(state)) ? 0.5 : 0.0;
  const Vec3 spawnPos{railPos.x + 0.5, railPos.y + 0.0625 + raised,
                      railPos.z + 0.5};
  auto cart = createEntityById(world, entityTypeId, spawnPos);
  if (!cart)
    return false;
  world.addEntity(configurePlacedEntity(world, std::move(cart), stack, player));
  return true;
}

void copperConversionFeedback(World &world, Pos pos, const BlockState &oldState,
                              ServerPlayer *player, int event) {
  const auto excluded = player ? std::optional{player->id} : std::nullopt;
  world.levelEvent(event, pos, 0, excluded);
  if (oldState.block().isChest() &&
      oldState.getView("type", "single") != "single") {
    const Pos neighbor = chestConnectedBlockPos(pos, oldState);
    world.gameEvent(GameEventId::BlockChange, neighbor,
                    GameEventContext::of(player, world.getBlock(neighbor)));
    world.levelEvent(event, neighbor, 0, excluded);
  }
}

ItemUseResult axeUseOn(World &world, const Item &, ItemStack &stack,
                       const ItemUseOnParams &params) {
  ItemUseResult result;
  if (params.mainHand && params.offhandBlocksAttacks && !params.secondaryActive)
    return result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  std::string_view sound = "minecraft:item.axe.strip";
  int event = 0;
  std::optional<BlockState> next = blockStateForAxeStrip(clickedState);
  if (!next) {
    next = blockStateForCopperScrape(clickedState);
    sound = "minecraft:item.axe.scrape";
    event = LevelEvents::PARTICLES_SCRAPE;
  }
  if (!next) {
    next = blockStateForCopperWaxOff(clickedState);
    sound = "minecraft:item.axe.wax_off";
    event = LevelEvents::PARTICLES_WAX_OFF;
  }
  if (!next)
    return result;
  const auto excluded = params.player ? std::optional{params.player->id}
                                      : std::nullopt;
  world.playSound(sound, SoundSource::Blocks, pos, 1.0f, 1.0f, excluded);
  if (event != 0)
    copperConversionFeedback(world, pos, clickedState, params.player, event);
  world.setBlock(pos, *next, 11);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(params.player, *next));
  hurtItemOne(world, stack, params.player, params.creative, params.mainHand);
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(pos);
  return result;
}

ItemUseResult shovelUseOn(World &world, const Item &, ItemStack &stack,
                          const ItemUseOnParams &params) {
  ItemUseResult result;
  if (params.clickedFace == Direction::Down)
    return result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  std::optional<BlockState> updated;
  if (clickedState.is(Blocks::GRASS_BLOCK) || clickedState.is(Blocks::DIRT) ||
      clickedState.is(Blocks::PODZOL) ||
      clickedState.is(Blocks::COARSE_DIRT) ||
      clickedState.is(Blocks::MYCELIUM) ||
      clickedState.is(Blocks::ROOTED_DIRT)) {
    if (isAirState(world.getBlock(pos.relative(Direction::Up)))) {
      const auto excluded = params.player ? std::optional{params.player->id}
                                          : std::nullopt;
      world.playSound("minecraft:item.shovel.flatten", SoundSource::Blocks, pos,
                      1.0f, 1.0f, excluded);
      updated = Blocks::DIRT_PATH.defaultState();
    }
  } else if ((clickedState.is(Blocks::CAMPFIRE) ||
              clickedState.is(Blocks::SOUL_CAMPFIRE)) &&
             clickedState.getView("lit", "false") == "true") {
    world.levelEvent(LevelEvents::SOUND_EXTINGUISH_FIRE, pos);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(params.player));
    updated = clickedState.with("lit", "false");
  }
  if (!updated)
    return result;
  world.setBlock(pos, *updated, 11);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(params.player, *updated));
  hurtItemOne(world, stack, params.player, params.creative, params.mainHand);
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(pos);
  return result;
}

ItemUseResult hoeUseOn(World &world, const Item &, ItemStack &stack,
                       const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  std::optional<BlockState> updated;
  std::optional<std::string_view> droppedItem;
  const bool airAbove =
      params.clickedFace != Direction::Down &&
      isAirState(world.getBlock(pos.relative(Direction::Up)));
  if ((clickedState.is(Blocks::GRASS_BLOCK) ||
       clickedState.is(Blocks::DIRT_PATH) || clickedState.is(Blocks::DIRT)) &&
      airAbove) {
    updated = Blocks::FARMLAND.defaultState();
  } else if (clickedState.is(Blocks::COARSE_DIRT) && airAbove) {
    updated = Blocks::DIRT.defaultState();
  } else if (clickedState.is(Blocks::ROOTED_DIRT)) {
    updated = Blocks::DIRT.defaultState();
    droppedItem = "minecraft:hanging_roots";
  }
  if (!updated)
    return result;
  const auto excluded = params.player ? std::optional{params.player->id}
                                      : std::nullopt;
  world.playSound("minecraft:item.hoe.till", SoundSource::Blocks, pos, 1.0f,
                  1.0f, excluded);
  world.setBlock(pos, *updated, 11);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(params.player, *updated));
  if (droppedItem) {
    const Pos rel = pos.relative(params.clickedFace);
    world.spawnItemAt({rel.x + 0.5, rel.y + 0.5, rel.z + 0.5},
                      std::string(*droppedItem), 1);
  }
  hurtItemOne(world, stack, params.player, params.creative, params.mainHand);
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(pos);
  return result;
}

ItemUseResult honeycombUseOn(World &world, const Item &, ItemStack &stack,
                             const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  const auto waxed = blockStateForCopperWaxOn(clickedState);
  if (!waxed)
    return result;
  shrinkOne(stack, params.creative);
  world.setBlock(pos, *waxed, 11);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(params.player, *waxed));
  copperConversionFeedback(world, pos, clickedState, params.player,
                           LevelEvents::PARTICLES_AND_SOUND_WAX_ON);
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(pos);
  return result;
}

template <bool IsFlint>
ItemUseResult flameUseOn(World &world, const Item &, ItemStack &stack,
                         const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  auto spend = [&]() {
    if constexpr (IsFlint)
      hurtItemOne(world, stack, params.player, params.creative, params.mainHand);
    else
      shrinkOne(stack, params.creative);
  };
  if (canLightFlameTarget(world, clickedState)) {
    world.setBlock(pos, clickedState.with("lit", "true"), 11);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(params.player));
    spend();
    result.outcome = InteractionOutcome::Success;
    result.updatedBlocks.push_back(pos);
    return result;
  }
  if (clickedState.is(Blocks::TNT)) {
    if (world.primeTntBlock(pos, params.player)) {
      spend();
      result.outcome = InteractionOutcome::Success;
      result.updatedBlocks.push_back(pos);
      return result;
    }
    result.outcome = InteractionOutcome::Pass;
    return result;
  }
  const Pos rel = pos.relative(params.clickedFace);
  if (!world.isLoaded(rel) || !isAirState(world.getBlock(rel))) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const bool soul = canSurviveFireAt(world, rel, true);
  const bool canLightPortal =
      !soul && isInPortalDimension(world) &&
      PortalShape::findEmptyPortalShape(world, rel, PortalAxis::X).has_value();
  if (soul || canSurviveFireAt(world, rel, false) || canLightPortal) {
    world.setBlock(rel,
                   soul ? Blocks::SOUL_FIRE.defaultState()
                        : Blocks::FIRE.defaultState(),
                   11);
    world.gameEvent(GameEventId::BlockPlace, IsFlint ? pos : rel,
                    GameEventContext::of(params.player));
    spend();
    result.outcome = InteractionOutcome::Success;
    result.placedPos = rel;
    result.updatedBlocks.push_back(rel);
    return result;
  }
  result.outcome = InteractionOutcome::Fail;
  return result;
}

// 对应 `BoneMealItem.useOn`（`BoneMealItem.java:36-64`）。
ItemUseResult boneMealUseOn(World &world, const Item &, ItemStack &stack,
                            const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos pos = params.clickedPos;
  if (growCrop(world, pos)) {
    if (params.player) {
      world.gameEvent(GameEventId::ItemInteractFinish, params.player->position,
                      GameEventContext::of(params.player));
    } else {
      world.gameEvent(GameEventId::ItemInteractFinish, pos);
    }
    world.levelEvent(LevelEvents::PARTICLES_AND_SOUND_PLANT_GROWTH, pos, 15);
    shrinkOne(stack, params.creative);
    result.outcome = InteractionOutcome::Success;
    result.serverSwing = true;
    result.updatedBlocks.push_back(pos);
    return result;
  }

  // `BoneMealItem.java:51-53`：`clickedState.isFaceSturdy(level, pos,
  // context.getClickedFace())` 成立时才尝试水下骨粉，作用于**被点击面的相邻格**。
  const BlockState clickedState = world.getBlock(pos);
  const Pos relative = pos.relative(params.clickedFace);
  if (faceSturdy(world, pos, clickedState, params.clickedFace) &&
      growWaterPlant(world, relative, params.clickedFace)) {
    if (params.player) {
      world.gameEvent(GameEventId::ItemInteractFinish, params.player->position,
                      GameEventContext::of(params.player));
    } else {
      world.gameEvent(GameEventId::ItemInteractFinish, relative);
    }
    world.levelEvent(LevelEvents::PARTICLES_AND_SOUND_PLANT_GROWTH, relative,
                     15);
    shrinkOne(stack, params.creative);
    result.outcome = InteractionOutcome::Success;
    result.updatedBlocks.push_back(relative);
    return result;
  }
  return result;
}

ItemUseResult minecartUseOn(World &world, const Item &item, ItemStack &stack,
                            const ItemUseOnParams &params) {
  ItemUseResult result;
  if (!placeMinecartEntityOnRail(world, params.clickedPos,
                                 item.spawnEntityType(), stack, params.player)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  world.gameEvent(
      GameEventId::EntityPlace, params.clickedPos,
      GameEventContext::of(
          params.player,
          world.getBlock(params.clickedPos.relative(Direction::Down))));
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult armorStandUseOn(World &world, const Item &, ItemStack &stack,
                              const ItemUseOnParams &params) {
  ItemUseResult result;
  if (params.clickedFace == Direction::Down) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Pos pos = params.clickedPos;
  const bool repl = isReplaceable(world.getBlock(pos));
  const Pos placePos = repl ? pos : pos.relative(params.clickedFace);
  if (!world.isLoaded(placePos)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Pos above = placePos.relative(Direction::Up);
  if (!isReplaceable(world.getBlock(placePos)) ||
      !isReplaceable(world.getBlock(above))) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Vec3 spawnPos{placePos.x + 0.5, static_cast<double>(placePos.y),
                      placePos.z + 0.5};
  const EntityType *standType = entityType("minecraft:armor_stand");
  if (!standType) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Aabb box = standType->dimensions().makeBoundingBox(spawnPos);
  if (!world.noCollision(box) || !world.entitiesIn(box).empty()) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  auto stand = configurePlacedEntity(
      world, std::make_shared<ArmorStand>(world, spawnPos), stack, params.player);
  const float snapYaw =
      std::floor((wrapDegreesF(params.playerYaw - 180.0f) + 22.5f) / 45.0f) *
      45.0f;
  stand->yaw = snapYaw;
  stand->pitch = 0.0f;
  world.addEntity(std::move(stand));
  world.gameEvent(GameEventId::EntityPlace, spawnPos,
                  GameEventContext::of(params.player));
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  result.placedPos = placePos;
  return result;
}

template <bool Glow>
ItemUseResult itemFrameUseOn(World &world, const Item &, ItemStack &stack,
                             const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos attachPos = params.clickedPos.relative(params.clickedFace);
  if (!world.isLoaded(attachPos)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  std::shared_ptr<ItemFrame> frame;
  if constexpr (Glow)
    frame = std::make_shared<GlowItemFrame>(attachPos, params.clickedFace);
  else
    frame = std::make_shared<ItemFrame>(attachPos, params.clickedFace);
  auto configured = std::dynamic_pointer_cast<ItemFrame>(
      configurePlacedEntity(world, std::move(frame), stack, params.player));
  if (!configured->survives(world)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Vec3 framePos = configured->position;
  world.addEntity(std::move(configured));
  world.gameEvent(GameEventId::EntityPlace, framePos,
                  GameEventContext::of(params.player));
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  result.placedPos = attachPos;
  return result;
}

ItemUseResult paintingUseOn(World &world, const Item &, ItemStack &stack,
                            const ItemUseOnParams &params) {
  const Pos target = params.clickedPos.relative(params.clickedFace);
  if (params.clickedFace == Direction::Up || params.clickedFace == Direction::Down ||
      !world.isLoaded(target))
    return {InteractionOutcome::Fail, {}, {}};

  auto painting = std::make_shared<PaintingEntity>(target, params.clickedFace);
  std::vector<int> fitting;
  int largestArea = 0;
  const auto firstVariant = PaintingEntity::variantNameFromIndex(0);
  for (int index = 0;; ++index) {
    const auto name = PaintingEntity::variantNameFromIndex(index);
    if (index != 0 && name == firstVariant)
      break;
    if (name == "minecraft:earth" || name == "minecraft:wind" ||
        name == "minecraft:water" || name == "minecraft:fire")
      continue;
    painting->setVariantIndex(index);
    const int area = painting->paintingWidth() * painting->paintingHeight();
    if (area < largestArea || !painting->survives(world))
      continue;
    if (area > largestArea) {
      fitting.clear();
      largestArea = area;
    }
    fitting.push_back(index);
  }
  if (fitting.empty())
    return {InteractionOutcome::Consume, {}, {}};
  const int selected = world.random.nextInt(static_cast<int>(fitting.size()));
  painting->setVariantIndex(fitting[static_cast<std::size_t>(selected)]);
  if (const auto *variant = itemComponentOverride(stack, "minecraft:painting/variant");
      variant && variant->isString())
    painting->setVariant(variant->asStringView());
  auto configured = std::dynamic_pointer_cast<PaintingEntity>(
      configurePlacedEntity(world, std::move(painting), stack, params.player));
  if (!configured->survives(world))
    return {InteractionOutcome::Consume, {}, {}};

  world.playSound("minecraft:entity.painting.place", SoundSource::Blocks,
                  configured->position, 1.0f, 1.0f);
  world.gameEvent(GameEventId::EntityPlace, configured->position,
                  GameEventContext::of(params.player));
  world.addEntity(std::move(configured));
  shrinkOne(stack, params.creative);
  return {InteractionOutcome::Success, {}, target};
}

ItemUseResult endCrystalUseOn(World &world, const Item &, ItemStack &stack,
                              const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  if (!clickedState.is(Blocks::OBSIDIAN) && !clickedState.is(Blocks::BEDROCK)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Pos above = pos.relative(Direction::Up);
  if (!world.isLoaded(above) || !isAirState(world.getBlock(above))) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Aabb box{static_cast<double>(above.x), static_cast<double>(above.y),
                 static_cast<double>(above.z), above.x + 1.0, above.y + 2.0,
                 above.z + 1.0};
  if (!world.entitiesIn(box).empty()) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  auto crystal = std::make_shared<EndCrystal>(
      world, Vec3{above.x + 0.5, static_cast<double>(above.y), above.z + 0.5});
  crystal->showBottom = false;
  crystal->syncDataFields();
  world.addEntity(std::move(crystal));
  if (auto *fight = world.dragonFight())
    fight->tryRespawn(world);
  world.gameEvent(GameEventId::EntityPlace, above,
                  GameEventContext::of(params.player));
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  result.placedPos = above;
  return result;
}

ItemUseResult solidBucketUseOn(World &world, const Item &item, ItemStack &stack,
                               const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  BlockPlaceContext context;
  context.clickedPos = context.targetPos = pos;
  context.clickedFace = params.clickedFace;
  context.horizontalFacing = params.horizontalFacing;
  context.playerYaw = params.playerYaw;
  context.playerPitch = params.playerPitch;
  context.hitX = params.clickLocation.x - pos.x;
  context.hitY = params.clickLocation.y - pos.y;
  context.hitZ = params.clickLocation.z - pos.z;
  context.sneaking = params.secondaryActive;
  context.heldItem = &stack;
  context.sourceEntity = params.player;
  context.replacingClickedOnBlock = true;
  if (!clickedState.block().canBeReplaced(clickedState, context)) {
    context.replacingClickedOnBlock = false;
    context.targetPos = pos.relative(params.clickedFace);
  }
  const Pos target = context.targetPos;
  const BlockState existing = world.getBlock(target);
  if (!world.isLoaded(target) ||
      (!context.replacingClickedOnBlock &&
       !existing.block().canBeReplaced(existing, context))) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Block *block = item.primaryBlock();
  const auto placement =
      block ? block->getStateForPlacement(world, context) : std::nullopt;
  if (!placement ||
      !placement->block().canSurvive(world, target, *placement) ||
#ifdef TUFF_PLUGIN_LOADER
      !plugin::BucketUse::allow(&params, target) ||
#endif
      !world.setBlock(target, *placement, 11)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  BlockState placed = world.getBlock(target);
  if (placed.is(*block)) {
    const BlockState updated = applyItemBlockStateComponent(stack, placed);
    if (updated != placed)
      world.setBlock(target, updated, 2);
    placed = updated;
    placed.block().setPlacedBy(world, target, placed);
  }
  const auto excluded = params.player ? std::optional{params.player->id}
                                      : std::nullopt;
  world.playSound("minecraft:item.bucket.empty_powder_snow", SoundSource::Blocks,
                  target, 1.0f, 0.8f, excluded);
  world.gameEvent(GameEventId::BlockPlace, target,
                  GameEventContext::of(params.player, placed));
  consumeOrGiveRemainder(world, stack, params.player, params.creative,
                         "minecraft:bucket");
  result.outcome = InteractionOutcome::Success;
  result.placedPos = target;
  result.updatedBlocks.push_back(target);
  return result;
}

Vec3 viewVectorForAngles(float pitchDeg, float yawDeg);

ItemUseResult boatUse(World &world, const Item &item, ItemStack &stack,
                      const ItemUseParams &params) {
  ItemUseResult result;
  const RayHit hit = povClip(world, params.eyePos, params.yaw, params.pitch,
                             params.reach, FluidClipMode::Any,
                             params.canVisitBlock);
  if (!hit.hit || (params.canInteract && !params.canInteract(hit.pos)))
    return result;
  const Aabb playerBox = params.player
                             ? params.player->boundingBox()
                             : Aabb::ofSize(params.eyePos, 0.0, 0.0, 0.0);
  const Vec3 view = viewVectorForAngles(params.pitch, params.yaw);
  const Aabb search = playerBox.expandTowards(view * 5.0).inflate(1.0);
  for (const Entity *entity : world.entitiesIn(search)) {
    if (entity == params.player || !entity->isPickable())
      continue;
    // In 26.1 only pickable projectiles override Entity.getPickRadius().
    const double pickRadius =
        dynamic_cast<const Projectile *>(entity) ? 1.0 : 0.0;
    if (entity->boundingBox().inflate(pickRadius).contains(params.eyePos))
      return result;
  }
  auto boat = createEntityById(world, item.spawnEntityType(), hit.location);
  if (!boat)
    return result;
  boat = configurePlacedEntity(world, std::move(boat), stack, params.player);
  boat->yaw = params.yaw;
  if (!world.noCollision(boat.get(), boat->boundingBox())) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  world.addEntity(std::move(boat));
  world.gameEvent(GameEventId::EntityPlace, hit.location,
                  GameEventContext::of(params.player));
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult placeOnWaterBlockUse(World &world, const Item &item,
                                   ItemStack &stack,
                                   const ItemUseParams &params) {
  ItemUseResult result;
  const RayHit hit = povClip(world, params.eyePos, params.yaw, params.pitch,
                             params.reach, FluidClipMode::SourceOnly,
                             params.canVisitBlock);
  if (!hit.hit || (params.canInteract && !params.canInteract(hit.pos)))
    return result;
  const FluidState fs = fluidStateOf(world.getBlock(hit.pos));
  if (fs.isEmpty() || !Fluids::water().isSame(fs.getType()) || !fs.isSource())
    return result;
  const Pos placePos = hit.pos.relative(Direction::Up);
  if (!world.isLoaded(placePos) || !isAirState(world.getBlock(placePos))) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Block *block = item.primaryBlock();
  if (!block)
    return result;
  const BlockState placed =
      applyItemBlockStateComponent(stack, block->defaultState());
  world.setBlock(placePos, placed, 11);
  world.gameEvent(GameEventId::BlockPlace, placePos,
                  GameEventContext::of(params.player, placed));
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  result.placedPos = placePos;
  result.updatedBlocks.push_back(placePos);
  return result;
}

void playThrowableLaunchSound(World &world, const ItemUseParams &params,
                              std::string_view sound, SoundSource source) {
  const Vec3 pos = params.player ? params.player->position : params.eyePos;
  const float pitch = 0.4f / (world.random.nextFloat() * 0.4f + 0.8f);
  world.playSound(sound, source, pos, 0.5f, pitch);
}

template <typename ProjT, float Power = 1.5f>
ItemUseResult throwableUse(World &world, const Item &, ItemStack &stack,
                           const ItemUseParams &params) {
  auto proj = std::make_shared<ProjT>();
  if constexpr (std::is_base_of_v<ThrowableItemProjectile, ProjT>) {
    proj->item = stack;
    proj->item.count = 1;
  }
  proj->syncDataFields();
  if (params.player)
    proj->setOwner(params.player);
  proj->setPos(params.projectileOrigin(std::is_same_v<ProjT, WindCharge>));
  constexpr float roll = std::is_same_v<ProjT, ThrownExperienceBottle> ? -20.0f : 0.0f;
  proj->shootFromRotation(world, params.pitch, params.yaw, roll, Power, 1.0f);
#ifdef TUFF_PLUGIN_LOADER
  plugin::ProjectileLaunch launch(world, params.player, *proj, stack.id(), params.mainHand);
  if (!launch.allow())
    return {};
#endif
  if constexpr (std::is_same_v<ProjT, Snowball>)
    playThrowableLaunchSound(world, params, "minecraft:entity.snowball.throw",
                             SoundSource::Neutral);
  else if constexpr (std::is_same_v<ProjT, ThrownEgg>)
    playThrowableLaunchSound(world, params, "minecraft:entity.egg.throw",
                             SoundSource::Players);
  else if constexpr (std::is_same_v<ProjT, ThrownEnderpearl>)
    playThrowableLaunchSound(world, params, "minecraft:entity.ender_pearl.throw",
                             SoundSource::Neutral);
  else if constexpr (std::is_same_v<ProjT, ThrownExperienceBottle>)
    playThrowableLaunchSound(world, params, "minecraft:entity.experience_bottle.throw",
                             SoundSource::Neutral);
  auto added = world.addEntity(std::move(proj));
#ifdef TUFF_PLUGIN_LOADER
  launch.finish(added.get());
#endif
  if (!added)
    return {};
  if constexpr (std::is_same_v<ProjT, WindCharge>)
    playThrowableLaunchSound(world, params, "minecraft:entity.wind_charge.throw",
                             SoundSource::Neutral);
  shrinkOne(stack, params.creative);
  ItemUseResult result;
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult bottleUse(World &world, const Item &, ItemStack &stack,
                        const ItemUseParams &params) {
  ItemUseResult result;
  if (params.player) {
    for (Entity *entity : world.entitiesIn(params.player->boundingBox().inflate(2.0))) {
      auto *cloud = dynamic_cast<AreaEffectCloud *>(entity);
      Entity *owner = cloud && cloud->isAlive() ? cloud->owner(world) : nullptr;
      if (!dynamic_cast<EnderDragon *>(owner))
        continue;
      cloud->setRadius(cloud->radius() - 0.5f);
      world.playSound("minecraft:item.bottle.fill_dragonbreath", SoundSource::Neutral,
                      params.player->position, 1.0f, 1.0f);
      world.gameEvent(GameEventId::FluidPickup, params.player->position,
                      GameEventContext::of(params.player));
      createFilledResult(world, stack, itemStack(Items::DRAGON_BREATH),
                         params.player, params.creative, params.creativeGiveItem);
      return {InteractionOutcome::Success, {}, {}};
    }
  }
  const RayHit hit = povClip(world, params.eyePos, params.yaw, params.pitch,
                             params.reach, FluidClipMode::SourceOnly,
                             params.canVisitBlock);
  if (!hit.hit || (params.canInteract && !params.canInteract(hit.pos)))
    return result;
  const FluidState fs = fluidStateOf(world.getBlock(hit.pos));
  if (fs.isEmpty() || !Fluids::water().isSame(fs.getType()) || !fs.isSource())
    return result;
  world.gameEvent(GameEventId::FluidPickup, hit.pos,
                  GameEventContext::of(params.player));
  createFilledResult(world, stack, makePotionStack("minecraft:potion", "minecraft:water"),
                     params.player, params.creative, params.creativeGiveItem);
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult emptyBucketUse(World &world, const Item &, ItemStack &stack,
                             const ItemUseParams &params) {
  ItemUseResult result;
  const RayHit hit = povClip(world, params.eyePos, params.yaw, params.pitch,
                             params.reach, FluidClipMode::SourceOnly,
                             params.canVisitBlock);
  if (!hit.hit || (params.canInteract && !params.canInteract(hit.pos)))
    return result;
  const BlockState state = world.getBlock(hit.pos);
  std::string taken;
  if (state.is(Blocks::POWDER_SNOW)) {
#ifdef TUFF_PLUGIN_LOADER
    if (!plugin::BucketUse::allow(&params, hit.pos))
      return result;
#endif
    taken = "minecraft:powder_snow_bucket";
    world.setBlock(hit.pos, airState(), 11);
  } else if (state.block().isLiquidContainer() &&
             state.block().isWaterloggedHost() && waterloggedOf(state)) {
#ifdef TUFF_PLUGIN_LOADER
    if (!plugin::BucketUse::allow(&params, hit.pos))
      return result;
#endif
    world.setBlock(hit.pos,
                   state.with(PropertyKind::Waterlogged, std::uint8_t{0}), 3);
    taken = "minecraft:water_bucket";
  } else if (isLiquidBlock(state)) {
    const FluidState fluid = fluidStateOf(state);
    if (fluid.isSource() && !fluid.isEmpty()) {
#ifdef TUFF_PLUGIN_LOADER
      if (!plugin::BucketUse::allow(&params, hit.pos))
        return result;
#endif
      taken = fluid.is(Fluids::lava()) ? "minecraft:lava_bucket"
                                       : "minecraft:water_bucket";
      world.setBlock(hit.pos, airState(), 11);
    }
  }
  if (taken.empty())
    return result;
  world.gameEvent(GameEventId::FluidPickup, hit.pos,
                  GameEventContext::of(params.player));
  createFilledResult(world, stack, itemStack(taken), params.player,
                     params.creative, params.creativeGiveItem);
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(hit.pos);
  return result;
}

template <bool IsLava>
bool tryPlaceFluidBucket(World &world, const ItemUseParams &params,
                         ItemUseResult &result, Pos &outPlacedPos) {
  const RayHit hit = povClip(world, params.eyePos, params.yaw, params.pitch,
                             params.reach, FluidClipMode::None,
                             params.canVisitBlock);
  if (!hit.hit || (params.canInteract && !params.canInteract(hit.pos)))
    return false;
  constexpr bool isWater = !IsLava;
  const BlockState clickedState = world.getBlock(hit.pos);
  const Pos initialPos = (isWater && clickedState.block().isLiquidContainer())
                             ? hit.pos
                             : hit.pos.relative(hit.face);
  auto tryEmpty = [&](auto &self, Pos p, bool allowFallback) -> bool {
    if (!world.isLoaded(p) || (params.canInteract && !params.canInteract(p)))
      return false;
    const BlockState s = world.getBlock(p);
    const bool mayReplace = isReplaceable(s) || !blocksMotion(s);
    const bool canContainer = isWater && s.block().isLiquidContainer() &&
                              canPlaceLiquid(s, Fluids::water());
    const bool canInside =
        s.isAir() ||
        ((mayReplace || canContainer) && (!params.sneaking || !allowFallback));
    if (!canInside)
      return allowFallback && self(self, hit.pos.relative(hit.face), false);
#ifdef TUFF_PLUGIN_LOADER
    if (!plugin::BucketUse::allow(&params, p))
      return false;
#endif
    if (isWater && world.dimension().waterEvaporates) {
      const float first = world.random.nextFloat();
      const float pitch = 2.6f + (first - world.random.nextFloat()) * 0.8f;
      world.playSound("minecraft:block.fire.extinguish", SoundSource::Blocks,
                      p, 0.5f, pitch);
      for (int i = 0; i < 8; ++i) {
        world.sendParticles("minecraft:large_smoke",
                            {p.x + world.random.nextFloat(),
                             p.y + world.random.nextFloat(),
                             p.z + world.random.nextFloat()},
                            1, {}, 0.0f);
      }
      outPlacedPos = p;
      return true;
    }
    if (isWater && s.block().isLiquidContainer() &&
        s.block().isWaterloggedHost()) {
      placeLiquid(world, p, s, fluidStateOf(Blocks::WATER.defaultState()));
      result.updatedBlocks.push_back(p);
      outPlacedPos = p;
      return true;
    }
    if (!s.isAir() && mayReplace && !isLiquidBlock(s))
      world.updateOrDestroy(p, s, airState(), 3, 512);
    const BlockState fluidBlock =
        (isWater ? Blocks::WATER : Blocks::LAVA).defaultState();
    const bool ok =
        world.setBlock(p, fluidBlock, 11) || fluidStateOf(s).isSource();
    if (ok) {
      result.updatedBlocks.push_back(p);
      outPlacedPos = p;
    }
    return ok;
  };
  const bool emptied = tryEmpty(tryEmpty, initialPos, true);
  if (emptied && (!isWater || !world.dimension().waterEvaporates)) {
    world.gameEvent(GameEventId::FluidPlace, outPlacedPos,
                    GameEventContext::of(params.player));
  }
  if (std::find(result.updatedBlocks.begin(), result.updatedBlocks.end(),
                hit.pos) == result.updatedBlocks.end()) {
    result.updatedBlocks.push_back(hit.pos);
  }
  return emptied;
}

template <bool IsLava>
ItemUseResult fluidBucketUse(World &world, const Item &, ItemStack &stack,
                             const ItemUseParams &params) {
  ItemUseResult result;
  Pos placedPos{};
  if (tryPlaceFluidBucket<IsLava>(world, params, result, placedPos)) {
    consumeOrGiveRemainder(world, stack, params.player, params.creative,
                           "minecraft:bucket");
    result.outcome = InteractionOutcome::Success;
    return result;
  }
  result.outcome = InteractionOutcome::Fail;
  return result;
}

double computeSpawnEggYOffset(World &world, Pos spawnPos, bool movedUp,
                              const EntityDimensions &dims) {
  const Aabb queryBox{
      static_cast<double>(spawnPos.x),
      static_cast<double>(spawnPos.y) - (movedUp ? 1.0 : 0.0),
      static_cast<double>(spawnPos.z),
      static_cast<double>(spawnPos.x) + 1.0,
      static_cast<double>(spawnPos.y) + 1.0,
      static_cast<double>(spawnPos.z) + 1.0};
  std::vector<ShapeBox> boxes;
  world.collectCollisionBoxes(queryBox, boxes);
  const Aabb entityBox = dims.makeBoundingBox(
      {spawnPos.x + 0.5, static_cast<double>(spawnPos.y) + 1.0,
       spawnPos.z + 0.5});
  double dy = movedUp ? -2.0 : -1.0;
  for (const ShapeBox &b : boxes) {
    if (entityBox.maxX - 1.0e-7 > b.x0 && entityBox.minX + 1.0e-7 < b.x1 &&
        entityBox.maxZ - 1.0e-7 > b.z0 && entityBox.minZ + 1.0e-7 < b.z1 &&
        entityBox.minY >= b.y1 - 1.0e-7) {
      dy = std::max(dy, b.y1 - entityBox.minY);
    }
  }
  return 1.0 + dy;
}

bool spawnMobFromEgg(World &world, std::string_view typeId,
                     ItemStack &stack, Vec3 spawnPos, bool creative,
                     ServerPlayer *player) {
  if (!canCreateEntityById(typeId))
    return false;
  if (const EntityType *et = entityType(std::string(typeId));
      et && !et->allowedInPeaceful && world.difficulty == Difficulty::Peaceful) {
    return false;
  }
  auto entity = createEntityById(world, typeId, spawnPos);
  if (!entity)
    return false;
  const float randomYaw = wrapDegreesF(world.random.nextFloat() * 360.0f);
  entity->yaw = randomYaw;
  entity->pitch = 0.0f;
  if (auto *living = dynamic_cast<LivingEntity *>(entity.get())) {
    living->yHeadRot = randomYaw;
    living->yBodyRot = randomYaw;
    living->yHeadRotO = randomYaw;
    living->yBodyRotO = randomYaw;
  }
  if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
    mob->finalizeSpawn(world.random, 0.0f, {}, EntitySpawnReason::SpawnItemUse);
  }
  world.addEntity(configurePlacedEntity(world, std::move(entity), stack, player));
  shrinkOne(stack, creative);
  return true;
}

std::string spawnEggEntityType(const ItemStack &stack) {
  // TODO: Register ENTITY_DATA as a spawn egg prototype component so
  // inventory NBT normalization also retains removals of this default.
  if (itemIsComponentRemoved(stack, "minecraft:entity_data"))
    return {};
  if (const auto *data = itemComponentOverride(stack, "minecraft:entity_data")) {
    if (const auto id = nbt_util::getString(*data, "id"); id && !id->empty())
      return id->find(':') == std::string_view::npos
                 ? "minecraft:" + std::string(*id) : std::string(*id);
    return {};
  }
  return std::string(stack.item()->spawnEntityType());
}

ItemUseResult spawnEggUseOn(World &world, const Item &, ItemStack &stack,
                            const ItemUseOnParams &params) {
  ItemUseResult result;
  const std::string typeId = spawnEggEntityType(stack);
  auto spawner = spawnerEntityAt(world, params.clickedPos);
  auto trial = trialSpawnerEntityAt(world, params.clickedPos);
  if (spawner || trial) {
    if (typeId.empty() || !entityType(std::string(typeId)) ||
        !world.rules.spawnerBlocksWork)
      return {InteractionOutcome::Fail, {}, {}};
    if (spawner) {
      spawner->setEntityId(typeId);
      storageSetChanged(world, params.clickedPos, BlockEntityType::MobSpawner);
    } else {
      trial->overrideEntityToSpawn(typeId);
      const BlockState updated = world.getBlock(params.clickedPos).with(
          PropertyKind::TrialSpawnerState,
          static_cast<std::uint8_t>(TrialSpawnerState::WaitingForPlayers));
      world.setBlock(params.clickedPos, updated, 3);
      trial->cachedState = updated;
      storageSetChanged(world, params.clickedPos, BlockEntityType::TrialSpawner);
    }
    world.gameEvent(GameEventId::BlockChange, params.clickedPos,
                    GameEventContext::of(params.player));
    shrinkOne(stack, params.creative);
    return {InteractionOutcome::Success, {params.clickedPos}, {}};
  }
  if (!canCreateEntityById(typeId)) {
    // TODO: unsupported mob type in SpawnEggItem::useOn.
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const BlockState clickedState = world.getBlock(params.clickedPos);
  const bool emptyShape =
      collisionShape(world, params.clickedPos, clickedState).empty();
  const Pos target =
      emptyShape ? params.clickedPos : params.clickedPos.relative(params.clickedFace);
  if (!world.isLoaded(target)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const bool movedUp =
      (target != params.clickedPos) && (params.clickedFace == Direction::Up);
  const EntityType *et = entityType(std::string(typeId));
  const EntityDimensions dims =
      et ? et->dimensions() : EntityDimensions{0.6f, 1.8f, 1.53f, false};
  const double yOff = computeSpawnEggYOffset(world, target, movedUp, dims);
  const Vec3 spawnPos{target.x + 0.5, static_cast<double>(target.y) + yOff,
                      target.z + 0.5};
  if (!spawnMobFromEgg(world, typeId, stack, spawnPos, params.creative, params.player)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  world.gameEvent(GameEventId::EntityPlace, target,
                  GameEventContext::of(params.player));
  result.outcome = InteractionOutcome::Success;
  result.placedPos = target;
  return result;
}

ItemUseResult spawnEggUse(World &world, const Item &, ItemStack &stack,
                          const ItemUseParams &params) {
  ItemUseResult result;
  const RayHit hit = povClip(world, params.eyePos, params.yaw, params.pitch,
                             params.reach, FluidClipMode::SourceOnly,
                             params.canVisitBlock);
  if (!hit.hit)
    return result;
  const BlockState hitState = world.getBlock(hit.pos);
  if (!isLiquidBlock(hitState))
    return result;
  if (params.canInteract && !params.canInteract(hit.pos)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const std::string typeId = spawnEggEntityType(stack);
  if (!canCreateEntityById(typeId)) {
    // TODO: unsupported mob type in SpawnEggItem::use.
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const Vec3 spawnPos{hit.pos.x + 0.5, static_cast<double>(hit.pos.y),
                      hit.pos.z + 0.5};
  if (!spawnMobFromEgg(world, typeId, stack, spawnPos, params.creative, params.player)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  world.gameEvent(GameEventId::EntityPlace, hit.pos,
                  GameEventContext::of(params.player));
  result.outcome = InteractionOutcome::Success;
  result.placedPos = hit.pos;
  return result;
}

ItemUseResult spawnEggInteractLivingEntity(World &world, const Item &,
                                           ItemStack &stack, ServerPlayer &,
                                           LivingEntity &target,
                                           bool creative, bool) {
  ItemUseResult result;
  const std::string typeId = spawnEggEntityType(stack);
  if (target.typeName() != typeId || !canCreateEntityById(typeId))
    return result;
  const MobTypeSpec *spec = findMobTypeSpec(typeId);
  if (!spec || (!spec->isAgeable() && !spec->hasSlot16BabyData() &&
                !spec->isPiglin())) {
    return result;
  }
  std::shared_ptr<Mob> mob;
  if (auto *animal = dynamic_cast<Animal *>(&target)) {
    mob = animal->getBreedOffspring(world, *animal);
  } else {
    mob = std::dynamic_pointer_cast<Mob>(
        createEntityById(world, typeId, target.position));
  }
  if (!mob)
    return result;
  mob->setPos(target.position);
  mob->oldPosition = target.position;
  mob->setBaby(true);
  if (!mob->isBaby())
    return result;
  applyEntityItemComponents(*mob, stack);
  world.addEntity(std::move(mob));
  shrinkOne(stack, creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

std::optional<std::uint8_t> dyeColorFromComponentName(std::string_view name) {
  if (name.rfind("minecraft:", 0) == 0)
    name.remove_prefix(10);
  static constexpr std::array<std::string_view, 16> kColorNames{{
      "white",
      "orange",
      "magenta",
      "light_blue",
      "yellow",
      "lime",
      "pink",
      "gray",
      "light_gray",
      "cyan",
      "purple",
      "blue",
      "brown",
      "green",
      "red",
      "black",
  }};
  for (std::uint8_t i = 0; i < kColorNames.size(); ++i) {
    if (name == kColorNames[i])
      return i;
  }
  return std::nullopt;
}

std::optional<int> tropicalFishPatternPackedFromName(std::string_view name) {
  if (name.rfind("minecraft:", 0) == 0)
    name.remove_prefix(10);
  struct PatternEntry {
    std::string_view name;
    int packedId;
  };
  static constexpr std::array<PatternEntry, 12> kPatterns{{
      {"kob", 0 | (0 << 8)},
      {"sunstreak", 0 | (1 << 8)},
      {"snooper", 0 | (2 << 8)},
      {"dasher", 0 | (3 << 8)},
      {"brinely", 0 | (4 << 8)},
      {"spotty", 0 | (5 << 8)},
      {"flopper", 1 | (0 << 8)},
      {"stripey", 1 | (1 << 8)},
      {"glitter", 1 | (2 << 8)},
      {"blockfish", 1 | (3 << 8)},
      {"betty", 1 | (4 << 8)},
      {"clayfish", 1 | (5 << 8)},
  }};
  for (const auto &entry : kPatterns) {
    if (name == entry.name)
      return entry.packedId;
  }
  return std::nullopt;
}

std::string_view emptySoundForMobBucket(std::string_view itemId) {
  if (itemId == "minecraft:axolotl_bucket")
    return "minecraft:item.bucket.empty_axolotl";
  if (itemId == "minecraft:tadpole_bucket")
    return "minecraft:item.bucket.empty_tadpole";
  return "minecraft:item.bucket.empty_fish";
}

} // namespace

#ifdef TUFF_PLUGIN_LOADER
// Air-use can be vetoed before the native bucket callback has a target.
// Repeat only the read-only clip in that case, including the possible fallback.
void plugin::repairAirBucket(World &world, const ItemUseParams &params,
                             const ItemStack &held, std::vector<Pos> &updates) {
  if (!held.item() || (held.item()->behavior() != ItemBehaviorKind::Bucket &&
                       held.item()->behavior() != ItemBehaviorKind::MobBucket))
    return;
  const bool pickup = held.is(Items::BUCKET);
  const RayHit hit = povClip(world, params.eyePos, params.yaw, params.pitch,
                             params.reach, pickup ? FluidClipMode::SourceOnly
                                                  : FluidClipMode::None,
                             params.canVisitBlock);
  if (!hit.hit)
    return;
  updates.push_back(hit.pos);
  const Pos adjacent = hit.pos.relative(hit.face);
  if (!pickup && world.isLoaded(adjacent))
    updates.push_back(adjacent);
}
#endif

void restoreMobBucketData(World &world, Entity &entity, const ItemStack &stack) {
  auto *axolotl = dynamic_cast<Axolotl *>(&entity);
  if (axolotl)
    axolotl->setFromBucket(true);
  if (auto *fish = dynamic_cast<AbstractFish *>(&entity))
    fish->setFromBucket(true);

  if (stack.components) {
    if (const auto name = stack.components->customNamePlain();
        name && !name->empty()) {
      entity.setCustomName(*name);
    }
  }
  if (!stack.components)
    return;

  if (const nbt::Tag *bed =
          stack.components->getExtra(ComponentId::BucketEntityData);
      bed && bed->isCompound()) {
    const nbt::Tag &tag = *bed;
    auto boolField = [&](std::string_view key) -> std::optional<bool> {
      const nbt::Tag *f = tag.get(key);
      if (!f || !f->isNumeric())
        return std::nullopt;
      return f->asNumber() != 0;
    };
    if (auto *mob = dynamic_cast<Mob *>(&entity)) {
      if (auto v = boolField("NoAI"))
        mob->setNoAi(*v);
      if (const nbt::Tag *hp = tag.get("Health"); hp && hp->isNumeric())
        mob->setHealth(static_cast<float>(hp->asReal()));
    }
    if (auto v = boolField("Silent"))
      entity.setSilent(*v);
    if (auto v = boolField("NoGravity"))
      entity.setNoGravity(*v);
    if (auto v = boolField("Glowing"))
      entity.setGlowingTag(*v);
    if (auto v = boolField("Invulnerable"))
      entity.setInvulnerable(*v);
    if (auto *tadpole = dynamic_cast<Tadpole *>(&entity)) {
      if (auto v = boolField("AgeLocked"))
        tadpole->setAgeLocked(*v);
      if (const nbt::Tag *age = tag.get("Age"); age && age->isNumeric())
        tadpole->setTadpoleAge(&world, static_cast<int>(age->asNumber()));
    } else if (auto *mob = dynamic_cast<Mob *>(&entity)) {
      if (const nbt::Tag *age = tag.get("Age"); age && age->isNumeric())
        mob->setAge(static_cast<int>(age->asNumber()));
    }
    if (axolotl) {
      if (auto v = boolField("AgeLocked"))
        axolotl->setAgeLocked(*v);
      if (const nbt::Tag *variant = tag.get("Variant");
          variant && variant->isNumeric()) {
        axolotl->setVariant(static_cast<Axolotl::Variant>(
            std::clamp(variant->asNumber(), std::int64_t{0}, std::int64_t{4})));
      }
    }
    if (auto *fish = dynamic_cast<TropicalFish *>(&entity)) {
      if (const nbt::Tag *variant = tag.get("BucketVariantTag");
          variant && variant->isNumeric()) {
        fish->setPackedVariant(static_cast<int>(variant->asNumber()));
      }
    }
  }

  if (axolotl) {
    if (const nbt::Tag *it = stack.components->getExtra(ComponentId::AxolotlVariant)) {
      constexpr std::array<std::string_view, 5> variants{
          "lucy", "wild", "gold", "cyan", "blue"};
      if (it->isString()) {
        const auto match = std::find(variants.begin(), variants.end(),
                                     it->asStringView());
        if (match != variants.end())
          axolotl->setVariant(static_cast<Axolotl::Variant>(
              match - variants.begin()));
      } else if (it->isInteger()) {
        const auto variant = it->asNumber();
        if (variant >= 0 && variant < static_cast<std::int64_t>(variants.size()))
          axolotl->setVariant(static_cast<Axolotl::Variant>(variant));
      }
    }
  }

  if (auto *salmon = dynamic_cast<Salmon *>(&entity)) {
    if (const nbt::Tag *it = stack.components->getExtra(ComponentId::SalmonSize)) {
      if (it->isString()) {
        const std::string_view s = it->asStringView();
        if (s == "small")
          salmon->setVariantId(0);
        else if (s == "large")
          salmon->setVariantId(2);
        else
          salmon->setVariantId(1);
      } else if (it->isNumeric()) {
        salmon->setVariantId(static_cast<int>(it->asNumber()));
      }
    }
  }

  if (auto *fish = dynamic_cast<TropicalFish *>(&entity)) {
    int packed = fish->getPackedVariant();
    bool changed = false;
    if (const nbt::Tag *it = stack.components->getExtra(ComponentId::TropicalFishPattern)) {
      std::optional<int> pat;
      if (it->isString())
        pat = tropicalFishPatternPackedFromName(it->asStringView());
      else if (it->isNumeric())
        pat = static_cast<int>(it->asNumber());
      if (pat) {
        packed = (*pat & 0xFFFF) | (packed & ~0xFFFF);
        changed = true;
      }
    }
    if (const nbt::Tag *it = stack.components->getExtra(ComponentId::TropicalFishBaseColor)) {
      std::optional<int> col;
      if (it->isString()) {
        if (auto d = dyeColorFromComponentName(it->asStringView()))
          col = *d;
      } else if (it->isNumeric()) {
        col = static_cast<int>(it->asNumber()) & 0xFF;
      }
      if (col) {
        packed = (packed & ~(0xFF << 16)) | ((*col & 0xFF) << 16);
        changed = true;
      }
    }
    if (const nbt::Tag *it = stack.components->getExtra(ComponentId::TropicalFishPatternColor)) {
      std::optional<int> col;
      if (it->isString()) {
        if (auto d = dyeColorFromComponentName(it->asStringView()))
          col = *d;
      } else if (it->isNumeric()) {
        col = static_cast<int>(it->asNumber()) & 0xFF;
      }
      if (col) {
        packed = (packed & ~(0xFF << 24)) | ((*col & 0xFF) << 24);
        changed = true;
      }
    }
    if (changed)
      fish->setPackedVariant(packed);
  }
}

namespace {

ItemUseResult mobBucketUse(World &world, const Item &item, ItemStack &stack,
                           const ItemUseParams &params) {
  ItemUseResult result;
  Pos placedPos{};
  if (!tryPlaceFluidBucket<false>(world, params, result, placedPos)) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  if (!world.dimension().waterEvaporates)
    world.playSound(emptySoundForMobBucket(item.name()), SoundSource::Neutral,
                    placedPos, 1.0f, 1.0f);
  const std::string_view typeId = item.spawnEntityType();
  if (canCreateEntityById(typeId)) {
    const Vec3 spawnPos{placedPos.x + 0.5, static_cast<double>(placedPos.y),
                        placedPos.z + 0.5};
    if (auto entity = createEntityById(world, typeId, spawnPos)) {
      if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
        mob->setPersistenceRequired();
        mob->finalizeSpawn(world.random, 0.0f, {}, EntitySpawnReason::Bucket);
      }
      restoreMobBucketData(world, *entity, stack);
      world.addEntity(std::move(entity));
    }
  }
  world.gameEvent(GameEventId::EntityPlace, placedPos,
                  GameEventContext::of(params.player));
  consumeOrGiveRemainder(world, stack, params.player, params.creative,
                         "minecraft:bucket");
  result.outcome = InteractionOutcome::Success;
  result.placedPos = placedPos;
  return result;
}

ItemUseResult potionUseOn(World &world, const Item &, ItemStack &stack,
                          const ItemUseOnParams &params) {
  const Pos pos = params.clickedPos;
  if (params.clickedFace == Direction::Down || !potionIsWaterOnly(stack) ||
      !world.hasTag(world.getBlock(pos), BlockTag::ConvertableToMud))
    return {};
  world.playSound("minecraft:entity.generic.splash", SoundSource::Blocks,
                  pos, 1.0f, 1.0f);
  createFilledResult(world, stack, itemStack(Items::GLASS_BOTTLE),
                     params.player, params.creative);
  for (int i = 0; i < 5; ++i) {
    const Vec3 particlePos{pos.x + world.random.nextDouble(), pos.y + 1.0,
                           pos.z + world.random.nextDouble()};
    world.sendParticles("minecraft:splash", particlePos, 1, {}, 1.0f);
  }
  world.playSound("minecraft:item.bottle.empty", SoundSource::Blocks,
                  pos, 1.0f, 1.0f);
  world.gameEvent(GameEventId::FluidPlace, pos);
  world.setBlock(pos, Blocks::MUD.defaultState(), 3);
  return {InteractionOutcome::Success, {pos}, {}};
}

ItemUseResult splashPotionUse(World &world, const Item &, ItemStack &stack,
                              const ItemUseParams &params) {
  ItemStack single = stack;
  single.count = 1;
  auto proj = std::make_shared<ThrownPotion>(std::move(single));
  proj->syncDataFields();
  if (params.player)
    proj->setOwner(params.player);
  proj->setPos(params.projectileOrigin());
  proj->shootFromRotation(world, params.pitch, params.yaw, -20.0f, 0.5f, 1.0f);
#ifdef TUFF_PLUGIN_LOADER
  plugin::ProjectileLaunch launch(world, params.player, *proj, stack.id(), params.mainHand);
  if (!launch.allow())
    return {};
#endif
  playThrowableLaunchSound(world, params, "minecraft:entity.splash_potion.throw",
                           SoundSource::Players);
  auto added = world.addEntity(std::move(proj));
#ifdef TUFF_PLUGIN_LOADER
  launch.finish(added.get());
#endif
  if (!added)
    return {};
  shrinkOne(stack, params.creative);
  ItemUseResult result;
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult lingeringPotionUse(World &world, const Item &, ItemStack &stack,
                                 const ItemUseParams &params) {
  ItemStack single = stack;
  single.count = 1;
  auto proj = std::make_shared<ThrownLingeringPotion>(std::move(single));
  proj->syncDataFields();
  if (params.player)
    proj->setOwner(params.player);
  proj->setPos(params.projectileOrigin());
  proj->shootFromRotation(world, params.pitch, params.yaw, -20.0f, 0.5f, 1.0f);
#ifdef TUFF_PLUGIN_LOADER
  plugin::ProjectileLaunch launch(world, params.player, *proj, stack.id(), params.mainHand);
  if (!launch.allow())
    return {};
#endif
  playThrowableLaunchSound(world, params, "minecraft:entity.lingering_potion.throw",
                           SoundSource::Neutral);
  auto added = world.addEntity(std::move(proj));
#ifdef TUFF_PLUGIN_LOADER
  launch.finish(added.get());
#endif
  if (!added)
    return {};
  shrinkOne(stack, params.creative);
  ItemUseResult result;
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult dyeInteractLivingEntity(World &, const Item &item,
                                      ItemStack &stack, ServerPlayer &,
                                      LivingEntity &target, bool creative, bool) {
  ItemUseResult result;
  const auto color = dyeColorIdFromItemName(item.name());
  if (!color)
    return result;
  if (auto *sheep = dynamic_cast<Sheep *>(&target)) {
    if (sheep->isAlive() && !sheep->isSheared() && sheep->color() != *color) {
      sheep->setColor(*color);
      shrinkOne(stack, creative);
      result.outcome = InteractionOutcome::Success;
      return result;
    }
  }
  return result;
}

ItemUseResult nameTagInteractLivingEntity(World &, const Item &,
                                          ItemStack &stack, ServerPlayer &,
                                          LivingEntity &target, bool creative,
                                          bool) {
  ItemUseResult result;
  if (!stack.components ||
      itemIsComponentRemoved(stack, "minecraft:custom_name") ||
      !stack.components->customNameTag() ||
      !target.type().canSerialize)
    return result;
  if (target.isAlive()) {
    target.setCustomName(stack.components->customNamePlain().value_or(""));
    if (auto *mob = dynamic_cast<Mob *>(&target))
      mob->setPersistenceRequired();
    shrinkOne(stack, creative);
  }
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult shearsUseOn(World &world, const Item &, ItemStack &stack,
                          const ItemUseOnParams &params) {
  ItemUseResult result;
  const Pos pos = params.clickedPos;
  const BlockState clickedState = world.getBlock(pos);
  if (clickedState.is(Blocks::KELP) || clickedState.is(Blocks::WEEPING_VINES) ||
      clickedState.is(Blocks::TWISTING_VINES) || clickedState.is(Blocks::CAVE_VINES)) {
    if (clickedState.getView("age") == "25")
      return result;
    world.playSound("minecraft:block.growing_plant.crop", SoundSource::Blocks,
                    pos, 1.0f, 1.0f);
    const BlockState capped = clickedState.with("age", "25");
    world.setBlock(pos, capped, 3);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(params.player, capped));
    hurtItemOne(world, stack, params.player, params.creative, params.mainHand);
    return {InteractionOutcome::Success, {pos}, {}};
  }
  if (!clickedState.is(Blocks::PUMPKIN))
    return result;
  const Direction facing =
      (params.clickedFace != Direction::Up &&
       params.clickedFace != Direction::Down)
          ? params.clickedFace
          : opposite(params.horizontalFacing);
  world.setBlock(
      pos, Blocks::CARVED_PUMPKIN.defaultState().with("facing",
                                                      directionName(facing)),
      11);
  world.gameEvent(GameEventId::Shear, pos,
                  GameEventContext::of(params.player));
  const Pos step = Pos{}.relative(facing);
  const Vec3 dropPos{pos.x + 0.5 + step.x * 0.65, pos.y + 0.1,
                     pos.z + 0.5 + step.z * 0.65};
  const Vec3 vel{0.05 * step.x + world.random.nextDouble() * 0.02, 0.05,
                 0.05 * step.z + world.random.nextDouble() * 0.02};
  auto drop = std::make_shared<ItemEntity>(
      world, dropPos, itemStack("minecraft:pumpkin_seeds", 4), vel);
  drop->pickupDelay = 10;
  world.addEntity(std::move(drop));
  hurtItemOne(world, stack, params.player, params.creative, params.mainHand);
  result.outcome = InteractionOutcome::Success;
  result.updatedBlocks.push_back(pos);
  return result;
}

ItemUseResult shearsInteractLivingEntity(World &world, const Item &,
                                         ItemStack &stack, ServerPlayer &player,
                                         LivingEntity &target, bool creative,
                                         bool mainHand) {
  ItemUseResult result;
  if (auto *sheep = dynamic_cast<Sheep *>(&target)) {
    if (sheep->isAlive() && !sheep->isSheared() && !sheep->isBaby()) {
      const Vec3 spawnPos = sheep->position + Vec3{0.0, 0.5, 0.0};
      sheep->dropFromShearingLootTable(
          world, "minecraft:shearing/sheep", stack, [&](ItemStack drop) {
            for (int i = 0; i < drop.count; ++i) {
              ItemStack single = drop;
              single.count = 1;
              const Vec3 vel{
                  (world.random.nextFloat() - world.random.nextFloat()) * 0.1,
                  0.2 + world.random.nextFloat() * 0.05,
                  (world.random.nextFloat() - world.random.nextFloat()) * 0.1};
              auto itemEnt = std::make_shared<ItemEntity>(
                  world, spawnPos, std::move(single), vel);
              itemEnt->pickupDelay = 10;
              world.addEntity(std::move(itemEnt));
            }
          });
      sheep->setSheared(true);
      world.gameEvent(GameEventId::Shear, sheep->position,
                      GameEventContext::of(&player));
      hurtItemOne(world, stack, &player, creative, mainHand);
      result.outcome = InteractionOutcome::Success;
    }
    return result;
  }
  if (auto *golem = dynamic_cast<SnowGolem *>(&target)) {
    if (golem->isAlive() && golem->hasPumpkin()) {
      golem->dropFromShearingLootTable(
          world, "minecraft:shearing/snow_golem", stack, [&](ItemStack drop) {
            world.spawnItemAt(golem->position + Vec3{0.0, golem->eyeHeight(), 0.0},
                              drop);
          });
      golem->setPumpkin(false);
      world.gameEvent(GameEventId::Shear, golem->position,
                      GameEventContext::of(&player));
      hurtItemOne(world, stack, &player, creative, mainHand);
      result.outcome = InteractionOutcome::Success;
    }
    return result;
  }
  if (auto *mooshroom = dynamic_cast<Mooshroom *>(&target)) {
    if (mooshroom->readyForShearing()) {
      const Vec3 shearPos = mooshroom->position;
      mooshroom->shear(world, SoundSource::Players, stack);
      world.gameEvent(GameEventId::Shear, shearPos,
                      GameEventContext::of(&player));
      hurtItemOne(world, stack, &player, creative, mainHand);
      result.outcome = InteractionOutcome::Success;
    }
    return result;
  }
  if (auto *bogged = dynamic_cast<Bogged *>(&target)) {
    if (bogged->readyForShearing()) {
      bogged->shear(world, SoundSource::Players, stack);
      world.gameEvent(GameEventId::Shear, bogged->position,
                      GameEventContext::of(&player));
      hurtItemOne(world, stack, &player, creative, mainHand);
      result.outcome = InteractionOutcome::Success;
    }
    return result;
  }
  return result;
}

std::shared_ptr<AbstractArrow> createArrowForAmmo(const ItemStack &ammo) {
  if (ammo.is(Items::SPECTRAL_ARROW)) {
    auto spectral = std::make_shared<SpectralArrow>();
    spectral->setPickupItemStack(ammo);
    return spectral;
  }
  auto arrow = std::make_shared<Arrow>();
  arrow->setPickupItemStack(ammo);
  return arrow;
}

ItemUseResult bowUse(World &, const Item &, ItemStack &,
                     const ItemUseParams &params) {
  ItemUseResult result;
  if (params.creative || (params.findOrConsumeProjectile &&
                          params.findOrConsumeProjectile(false).has_value())) {
    result.outcome = InteractionOutcome::Consume;
  } else {
    result.outcome = InteractionOutcome::Fail;
  }
  return result;
}

ItemUseResult bowReleaseUsing(World &world, const Item &, ItemStack &stack,
                              const ItemUseParams &params, int useTicks) {
  ItemUseResult result;
  const float f = static_cast<float>(useTicks) / 20.0f;
  const float power = std::min(1.0f, (f * f + f * 2.0f) / 3.0f);
  if (power < 0.1f)
    return result;

  const bool hasInfinity = stack.enchantmentLevel("minecraft:infinity") > 0;
  std::optional<ItemStack> ammo;
  if (params.findOrConsumeProjectile)
    ammo = params.findOrConsumeProjectile(false);
  if ((!ammo || ammo->empty()) && params.creative) {
    ammo = itemStack(Items::ARROW, 1);
  }
  if (!ammo || ammo->empty())
    return result;

  const bool infiniteArrow =
      params.creative || (hasInfinity && ammo->is(Items::ARROW));
  auto arrow = createArrowForAmmo(*ammo);
  if (params.player)
    arrow->setOwner(params.player);
  arrow->setFiredFromWeapon(stack);
  arrow->setPos(params.projectileOrigin());
  arrow->shootFromRotation(world, params.pitch, params.yaw, 0.0f,
                           power * 3.0f, 1.0f);
  arrow->setCritArrow(power == 1.0f);
  if (stack.enchantmentLevel("minecraft:flame") > 0)
    arrow->igniteForSeconds(100.0f);
  arrow->pickup = infiniteArrow ? AbstractArrow::Pickup::CreativeOnly
                                : AbstractArrow::Pickup::Allowed;
#ifdef TUFF_PLUGIN_LOADER
  plugin::ProjectileLaunch launch(world, params.player, *arrow, stack.id(), params.mainHand, true);
  if (!launch.allow())
    return result;
#endif
  if (!infiniteArrow) {
    const auto consumed = params.findOrConsumeProjectile(true);
    if (!consumed || consumed->empty()) {
#ifdef TUFF_PLUGIN_LOADER
      launch.finish(nullptr);
#endif
      return result;
    }
  }
  auto added = world.addEntity(std::move(arrow));
#ifdef TUFF_PLUGIN_LOADER
  launch.finish(added.get());
#endif
  if (!added)
    return result;
  hurtItemOne(world, stack, params.player, params.creative, params.mainHand);
  const Vec3 soundPos = params.player ? params.player->position : params.eyePos;
  const float pitch =
      1.0f / (world.random.nextFloat() * 0.4f + 1.2f) + power * 0.5f;
  world.playSound("minecraft:entity.arrow.shoot", SoundSource::Players, soundPos,
                  1.0f, pitch);
  result.outcome = InteractionOutcome::Success;
  return result;
}

Vec3 viewVectorForAngles(float pitchDeg, float yawDeg) {
  constexpr double degToRad = std::numbers::pi / 180.0;
  return {-std::sin(yawDeg * degToRad) * std::cos(pitchDeg * degToRad),
          -std::sin(pitchDeg * degToRad),
          std::cos(yawDeg * degToRad) * std::cos(pitchDeg * degToRad)};
}

Vec3 crossbowShotDirection(float pitchDeg, float yawDeg, float angleDeg) {
  const Vec3 view = viewVectorForAngles(pitchDeg, yawDeg);
  if (std::abs(angleDeg) < 1.0e-5f)
    return view;
  const Vec3 up = viewVectorForAngles(pitchDeg - 90.0f, yawDeg);
  const Vec3 cross = {up.y * view.z - up.z * view.y,
                      up.z * view.x - up.x * view.z,
                      up.x * view.y - up.y * view.x};
  const double a = static_cast<double>(angleDeg) * (std::numbers::pi / 180.0);
  const double c = std::cos(a);
  const double s = std::sin(a);
  return {view.x * c + cross.x * s, view.y * c + cross.y * s,
          view.z * c + cross.z * s};
}

std::optional<ItemStack> crossbowAmmo(const ItemUseParams &params, bool consume) {
  if (params.player) {
    for (const auto hand : {EquipmentSlot::OffHand, EquipmentSlot::MainHand}) {
      const ItemStack &held = params.player->getItemBySlot(hand);
      if (!(held.is(Items::FIREWORK_ROCKET) || held.is(Items::ARROW) ||
            held.is(Items::SPECTRAL_ARROW) || held.is(Items::TIPPED_ARROW)))
        continue;
      ItemStack projectile = held;
      projectile.count = 1;
      if (consume) {
        ItemStack remainder = held;
        shrinkOne(remainder, false);
        params.player->setItemSlot(hand, std::move(remainder));
      }
      return projectile;
    }
  }
  if (params.findOrConsumeProjectile)
    return params.findOrConsumeProjectile(consume);
  return std::nullopt;
}

ItemUseResult crossbowUse(World &world, const Item &, ItemStack &stack,
                          const ItemUseParams &params) {
  ItemUseResult result;
  if (const auto *cp = stack.components
                           ? stack.components->get<ComponentId::ChargedProjectiles>()
                           : nullptr;
      cp && !cp->empty()) {
    const auto projectiles = *cp;
    const std::size_t count = projectiles.size();
    const float maxAngle =
        stack.enchantmentLevel("minecraft:multishot") > 0 ? 10.0f : 0.0f;
    const float angleStep =
        count <= 1 ? 0.0f : (2.0f * maxAngle) / static_cast<float>(count - 1);
    const float angleOffset =
        static_cast<float>((count - 1) % 2) * angleStep * 0.5f;
    float direction = 1.0f;
    const std::uint8_t pierce = static_cast<std::uint8_t>(
        std::clamp(stack.enchantmentLevel("minecraft:piercing"), 0, 255));
    const ItemStack weaponCopy = stack;

    // Multishot spends a single charge. Clear it only on the first
    // accepted shot; a partial veto must never create extra ammunition.
    bool fired = false;
    auto fire = [&](std::shared_ptr<Projectile> shot) {
#ifdef TUFF_PLUGIN_LOADER
      plugin::ProjectileLaunch launch(world, params.player, *shot, weaponCopy.id(),
                                      params.mainHand, true);
      if (!launch.allow())
        return false;
#endif
      auto added = world.addEntity(std::move(shot));
      if (added && !fired) {
        ItemComponentData comp = *stack.components;
        comp.clear(ComponentId::ChargedProjectiles);
        stack = withItemComponents(std::move(stack), std::move(comp));
        fired = true;
      }
#ifdef TUFF_PLUGIN_LOADER
      launch.finish(added.get());
#endif
      return added != nullptr;
    };

    bool hasFirework = false;
    for (const ItemStack &projStack : projectiles) {
      if (projStack.is(Items::FIREWORK_ROCKET)) {
        hasFirework = true;
        break;
      }
    }
    const float power = hasFirework ? 1.6f : 3.15f;

    for (std::size_t i = 0; i < count; ++i) {
      const ItemStack &projStack = projectiles[i];
      if (projStack.empty())
        continue;
      const float angle =
          angleOffset + direction * static_cast<float>((i + 1) / 2) * angleStep;
      direction = -direction;
      const Vec3 dir = crossbowShotDirection(params.pitch, params.yaw, angle);
      const float pitchBase =
          (i == 0) ? 1.0f
                   : (1.0f / (world.random.nextFloat() * 0.5f + 1.8f) +
                      ((i & 1) == 1 ? 0.63f : 0.43f));
      if (projStack.is(Items::FIREWORK_ROCKET)) {
        auto rocket = std::make_shared<FireworkRocketEntity>(
            world, params.eyePos - Vec3{0.0, 0.15, 0.0}, projStack,
            params.player, true);
        rocket->shoot(world, dir.x, dir.y, dir.z, power, 1.0f);
        if (!fire(std::move(rocket)))
          continue;
        world.playSound("minecraft:item.crossbow.shoot", SoundSource::Players,
                        params.eyePos, 1.0f, pitchBase);
        hurtItemOne(world, stack, params.player, params.creative,
                    params.mainHand, 3);
        if (stack.empty())
          break;
        continue;
      }
      auto arrow = createArrowForAmmo(projStack);
      if (params.player)
        arrow->setOwner(params.player);
      arrow->setFiredFromWeapon(weaponCopy);
      arrow->setPos(params.projectileOrigin());
      arrow->shoot(world, dir.x, dir.y, dir.z, power, 1.0f);
      arrow->setCritArrow(true);
      arrow->setPierceLevel(pierce);
      arrow->pickup = (params.creative || i > 0)
                          ? AbstractArrow::Pickup::CreativeOnly
                          : AbstractArrow::Pickup::Allowed;
      if (!fire(std::move(arrow)))
        continue;
      world.playSound("minecraft:item.crossbow.shoot", SoundSource::Players,
                      params.eyePos, 1.0f, pitchBase);
      hurtItemOne(world, stack, params.player, params.creative,
                  params.mainHand, 1);
      if (stack.empty())
        break;
    }
    if (!fired)
      return result;
    result.outcome = InteractionOutcome::Consume;
    return result;
  }
  if (params.creative || crossbowAmmo(params, false)) {
    result.outcome = InteractionOutcome::Consume;
    result.useDurationTicks = kCrossbowUseTicks;
  } else {
    result.outcome = InteractionOutcome::Fail;
  }
  return result;
}

std::int64_t crossbowChargeTicks(const ItemStack &stack) {
  constexpr int kDefaultCrossbowChargeTicks = 25;
  const int quickCharge = stack.enchantmentLevel("minecraft:quick_charge");
  return std::max<std::int64_t>(
      0, kDefaultCrossbowChargeTicks - 5 * static_cast<std::int64_t>(quickCharge));
}

void crossbowOnUseTick(World &world, const Item &, ItemStack &stack,
                      const ItemUseParams &params, int remainingUseTicks) {
  if (static_cast<std::int64_t>(kCrossbowUseTicks) - remainingUseTicks <
          crossbowChargeTicks(stack) ||
      (stack.components && stack.components->get<ComponentId::ChargedProjectiles>() &&
       !stack.components->get<ComponentId::ChargedProjectiles>()->empty()))
    return;
  auto ammo = crossbowAmmo(params, !params.creative);
  if ((!ammo || ammo->empty()) && params.creative) {
    ammo = itemStack("minecraft:arrow", 1);
  }
  if (!ammo || ammo->empty())
    return;
  ammo->count = 1;
  ItemComponentData comp =
      stack.components ? *stack.components : ItemComponentData{};
  comp.unmarkComponentRemoved("minecraft:charged_projectiles");
  const int shotCount =
      stack.enchantmentLevel("minecraft:multishot") > 0 ? 3 : 1;
  auto &charged = comp.getOrEmplace<ComponentId::ChargedProjectiles>();
  for (int i = 0; i < shotCount; ++i) {
    charged.push_back(*ammo);
  }
  stack = withItemComponents(std::move(stack), std::move(comp));
  world.playSound("minecraft:item.crossbow.loading_end", SoundSource::Players,
                  params.player ? params.player->position : params.eyePos, 1.0f,
                  1.0f / (world.random.nextFloat() * 0.5f + 1.0f) + 0.2f);
}

ItemUseResult crossbowReleaseUsing(World &, const Item &, ItemStack &stack,
                                   const ItemUseParams &, int useTicks) {
  if (useTicks >= crossbowChargeTicks(stack) && stack.components &&
      stack.components->get<ComponentId::ChargedProjectiles>() &&
      !stack.components->get<ComponentId::ChargedProjectiles>()->empty())
    return {InteractionOutcome::Success, {}, {}};
  return {};
}

std::optional<EquipmentSlot> toEquipmentSlot(EquipSlotKind kind) {
  switch (kind) {
  case EquipSlotKind::MainHand: return EquipmentSlot::MainHand;
  case EquipSlotKind::OffHand: return EquipmentSlot::OffHand;
  case EquipSlotKind::Feet: return EquipmentSlot::Feet;
  case EquipSlotKind::Legs: return EquipmentSlot::Legs;
  case EquipSlotKind::Chest: return EquipmentSlot::Chest;
  case EquipSlotKind::Head: return EquipmentSlot::Head;
  case EquipSlotKind::Body: return EquipmentSlot::Body;
  case EquipSlotKind::Saddle: return EquipmentSlot::Saddle;
  default: return std::nullopt;
  }
}

bool itemIsSwappable(const ItemStack &stack) {
  if (!itemHasComponent(stack, "minecraft:equippable"))
    return false;
  if (const auto *component = itemComponentOverride(stack, "minecraft:equippable"))
    return nbt_util::getBool(*component, "swappable").value_or(true);
  return stack.item()->equipSwappable();
}

ItemUseResult equippableUse(World &world, const Item &, ItemStack &stack,
                            const ItemUseParams &params) {
  const EquipSlotKind kind = itemEquipmentSlot(stack);
  const auto slot = toEquipmentSlot(kind);
  if (!slot || !params.player || !itemCanEquipOn(stack, *params.player, world))
    return {};

  ItemStack old = params.player->getItemBySlot(*slot);
  if (old.isSameItemSameComponents(stack) ||
      (!params.creative && EnchantmentHelper::hasBindingCurse(old)))
    return {InteractionOutcome::Fail, {}, {}};

  ItemStack single = stack;
  single.count = 1;
  if (params.swapEquipment) {
    const auto swapped = params.swapEquipment(kind, single);
    if (!swapped)
      return {InteractionOutcome::Fail, {}, {}};
    old = *swapped;
  } else {
    params.player->setItemSlot(*slot, std::move(single));
  }
  if (stack.count == 1) {
    if (!old.empty() || !params.creative)
      stack = std::move(old);
  } else {
    shrinkOne(stack, params.creative);
    giveOrDropStack(world, params.player, std::move(old));
  }
  return {InteractionOutcome::Success, {}, {}};
}

void applyChorusFruitTeleport(World &world, ServerPlayer &player, double diameter = 16.0) {
  if (player.isPassenger())
    player.stopRiding();
  for (int attempt = 0; attempt < 16; ++attempt) {
    const double xx =
        player.position.x + (world.random.nextDouble() - 0.5) * diameter;
    const double yy = std::clamp(
        player.position.y + (world.random.nextDouble() - 0.5) * diameter,
        static_cast<double>(world.minY()),
        static_cast<double>(world.maxY() - 1));
    const double zz =
        player.position.z + (world.random.nextDouble() - 0.5) * diameter;
    Pos pos{static_cast<int>(std::floor(xx)), static_cast<int>(std::floor(yy)),
            static_cast<int>(std::floor(zz))};
    if (!world.isLoaded(pos))
      continue;
    double y = yy;
    bool landed = false;
    while (!landed && pos.y > world.minY()) {
      const Pos below = pos.relative(Direction::Down);
      if (!world.isLoaded(below))
        break;
      if (blocksMotion(world.getBlock(below))) {
        landed = true;
      } else {
        y -= 1.0;
        pos = below;
      }
    }
    if (!landed)
      continue;
    const Aabb destBox =
        player.getDimensions(player.pose()).makeBoundingBox({xx, y, zz});
    if (world.noCollision(&player, destBox) &&
        !world.containsAnyLiquid(destBox)) {
      const Vec3 prevPos = player.position;
      player.setPos({xx, y, zz});
      world.synchronizeEntityAfterMove(player, prevPos);
      world.gameEvent(GameEventId::Teleport, prevPos,
                      GameEventContext::of(&player));
      player.resetFallDistance();
      world.broadcastEntityEvent(player, EntityEvent::Teleport);
      break;
    }
  }
}

InteractionOutcome finishConsuming(World &world, ItemStack &stack,
                                   ServerPlayer *player, bool creative);

ItemUseResult foodItemUse(World &world, const Item &, ItemStack &stack,
                          const ItemUseParams &params) {
  if (!itemIsConsumable(stack))
    return {};
  return {finishConsuming(world, stack, params.player, params.creative), {}, {}};
}

ItemUseResult consumableDefaultUse(World &world, const Item &item,
                                   ItemStack &stack,
                                   const ItemUseParams &params) {
  if (!itemIsConsumable(stack))
    return {};
  if (params.callerTicksUse ||
      itemComponentOverride(stack, "minecraft:consumable")) {
    if (params.player && itemIsFood(stack) && !params.creative &&
        !itemCanAlwaysEat(stack) && !params.player->foodData.needsFood()) {
      return {InteractionOutcome::Fail, {}, {}};
    }
    const int ticks = useCooldownTicks(itemConsumeSeconds(stack));
    if (ticks > 0)
      return {InteractionOutcome::Consume, {}, {}, ticks};
    return foodItemUse(world, item, stack, params);
  }
  if (&item == &Items::OMINOUS_BOTTLE && params.player) {
    const int ticks = useCooldownTicks(itemConsumeSeconds(stack));
    if (ticks > 0) {
      const EquipmentSlot hand =
          params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand;
      params.player->startUsingItem(hand, stack, ticks);
      return {InteractionOutcome::Consume, {}, {}, ticks};
    }
    return foodItemUse(world, item, stack, params);
  }
  ItemUseResult result;
  result.outcome = consumeFoodItem(world, stack, params.player, params.creative);
  if (result.consumesAction() &&
      (&item == &Items::POTION || &item == &Items::MILK_BUCKET)) {
    result.outcome = InteractionOutcome::Success;
  }
  return result;
}

const std::unordered_set<std::string> &knowledgeBookVanillaRecipeIds() {
  static const std::unordered_set<std::string> kIds = []() {
    std::unordered_set<std::string> ids;
    const auto dir = discoverDefaultRecipeDirectory();
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) ||
        !std::filesystem::is_directory(dir, ec)) {
      return ids;
    }
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(dir, ec)) {
      if (ec)
        break;
      if (!entry.is_regular_file(ec) || entry.path().extension() != ".json")
        continue;
      auto rel = std::filesystem::relative(entry.path(), dir, ec);
      if (ec)
        continue;
      rel.replace_extension();
      ids.emplace("minecraft:" + rel.generic_string());
    }
    return ids;
  }();
  return kIds;
}

bool isKnownKnowledgeBookRecipe(const World &world, std::string_view recipeId) {
  const auto &vanillaIds = knowledgeBookVanillaRecipeIds();
  if (vanillaIds.contains(std::string(recipeId)))
    return true;
  const RecipeRegistry &reg = world.recipes();
  for (const auto &r : reg.cookingRecipes()) {
    if (r.id == recipeId)
      return true;
  }
  for (const auto &r : reg.stonecutterRecipes()) {
    if (r.id == recipeId)
      return true;
  }
  for (const auto &r : reg.smithingRecipes()) {
    if (r.id == recipeId)
      return true;
  }
  return false;
}

// Matches Java 26.1 KnowledgeBookItem.use (KnowledgeBookItem.java:26-53):
// 1. Read DataComponents.RECIPES before consuming the stack.
// 2. Consume 1 knowledge book in survival/adventure mode BEFORE validating
//    the recipes list component (lines 30-34).
// 3. Validate all recipe IDs against the recipe catalog; fail if empty or any
//    recipe ID is invalid.
ItemUseResult knowledgeBookUse(World &world, const Item &, ItemStack &stack,
                               const ItemUseParams &params) {
  std::vector<std::string> recipeIds;
  bool hasInvalidEntry = false;
  if (stack.components && !itemIsComponentRemoved(stack, "minecraft:recipes")) {
    const nbt::Tag *recipesTag = stack.components->getExtra(ComponentId::Recipes);
    if (recipesTag && recipesTag->isList()) {
      const auto &list = recipesTag->asList();
      recipeIds.reserve(list.size());
      for (const auto &entry : list) {
        if (!entry.isString()) {
          hasInvalidEntry = true;
          break;
        }
        std::string norm(entry.asStringView());
        if (norm.empty()) {
          hasInvalidEntry = true;
          break;
        }
        if (norm.find(':') == std::string::npos)
          norm.insert(0, "minecraft:");
        recipeIds.push_back(std::move(norm));
      }
    }
  }

  // Consume 1 book BEFORE checking whether recipes is empty or valid.
  shrinkOne(stack, params.creative);

  if (hasInvalidEntry || recipeIds.empty())
    return {InteractionOutcome::Fail, {}, {}};

  for (const auto &recipeId : recipeIds) {
    if (!isKnownKnowledgeBookRecipe(world, recipeId))
      return {InteractionOutcome::Fail, {}, {}};
  }

  // Awarding recipes and StatCategory::Used("minecraft:knowledge_book") on
  // Success (and committing the consumed hand stack even on Fail in survival)
  // are handled by the session interaction layer.
  return {InteractionOutcome::Success, {}, {}};
}

} // namespace

std::optional<BlockState> blockStateForAxeStrip(const BlockState &oldState) {
  const auto &m = axeStrippablesTable();
  const auto it = m.find(oldState.nameView());
  if (it == m.end())
    return std::nullopt;
  return copyMatchingProperties(oldState, *it->second);
}

std::optional<BlockState> blockStateForCopperScrape(const BlockState &oldState) {
  if (const Block *prev = copperPrevScraped(oldState.block()))
    return copyMatchingProperties(oldState, *prev);
  return std::nullopt;
}

std::optional<BlockState> blockStateForCopperWaxOn(const BlockState &oldState) {
  if (const Block *waxed = copperWaxed(oldState.block()))
    return copyMatchingProperties(oldState, *waxed);
  return std::nullopt;
}

std::optional<BlockState> blockStateForCopperWaxOff(const BlockState &oldState) {
  if (const Block *unwaxed = copperUnwaxed(oldState.block()))
    return copyMatchingProperties(oldState, *unwaxed);
  return std::nullopt;
}

BlockState applyItemBlockStateComponent(const ItemStack &stack,
                                          BlockState placedState) {
  const auto *bs = stack.components
                       ? stack.components->get<ComponentId::BlockState>()
                       : nullptr;
  if (!bs || bs->empty())
    return placedState;
  if (!placedState.isSchemaState())
    return placedState;
  const Block &owner = placedState.block();
  const StateDefinition &def = owner.stateDefinition();
  for (const auto &[k, v] : *bs) {
    std::uint32_t nextVariant = 0;
    if (def.with(placedState.variant(), k, v, nextVariant))
      placedState = BlockState::fromId(owner.firstState() + nextVariant);
  }
  return placedState;
}

namespace detail {
void bindItemBehaviours(Item &item) {
  auto &b = item.behaviours_;

  switch (item.behavior()) {
  case ItemBehaviorKind::Axe:
    b.useOn = &axeUseOn;
    break;
  case ItemBehaviorKind::Shovel:
    b.useOn = &shovelUseOn;
    break;
  case ItemBehaviorKind::Hoe:
    b.useOn = &hoeUseOn;
    break;
  case ItemBehaviorKind::Honeycomb:
    b.useOn = &honeycombUseOn;
    break;
  case ItemBehaviorKind::FlintAndSteel:
    b.useOn = &flameUseOn<true>;
    break;
  case ItemBehaviorKind::FireCharge:
    b.useOn = &flameUseOn<false>;
    break;
  case ItemBehaviorKind::BoneMeal:
    b.useOn = &boneMealUseOn;
    break;
  case ItemBehaviorKind::Minecart:
    b.useOn = &minecartUseOn;
    break;
  case ItemBehaviorKind::ArmorStand:
    b.useOn = &armorStandUseOn;
    break;
  case ItemBehaviorKind::ItemFrame:
    b.useOn = (&item == &Items::GLOW_ITEM_FRAME) ? &itemFrameUseOn<true>
                                                  : &itemFrameUseOn<false>;
    break;
  case ItemBehaviorKind::EndCrystal:
    b.useOn = &endCrystalUseOn;
    break;
  case ItemBehaviorKind::SolidBucket:
    b.useOn = &solidBucketUseOn;
    break;
  case ItemBehaviorKind::Shears:
    b.useOn = &shearsUseOn;
    b.interactLivingEntity = &shearsInteractLivingEntity;
    break;
  case ItemBehaviorKind::SpawnEgg:
    b.useOn = &spawnEggUseOn;
    b.use = &spawnEggUse;
    b.interactLivingEntity = &spawnEggInteractLivingEntity;
    break;
  case ItemBehaviorKind::MobBucket:
    b.use = &mobBucketUse;
    break;
  case ItemBehaviorKind::Dye:
    b.interactLivingEntity = &dyeInteractLivingEntity;
    break;
  case ItemBehaviorKind::NameTag:
    b.interactLivingEntity = &nameTagInteractLivingEntity;
    break;
  case ItemBehaviorKind::Bow:
    b.use = &bowUse;
    b.releaseUsing = &bowReleaseUsing;
    break;
  case ItemBehaviorKind::Crossbow:
    b.use = &crossbowUse;
    b.releaseUsing = &crossbowReleaseUsing;
    b.onUseTick = &crossbowOnUseTick;
    break;
  case ItemBehaviorKind::Trident:
    b.use = &tridentUseWithRiptide;
    b.releaseUsing = &tridentReleaseUsingFull;
    break;
  case ItemBehaviorKind::Spear:
    b.use = &spearUse;
    b.onUseTick = &spearOnUseTick;
    b.releaseUsing = &spearReleaseUsing;
    break;
  case ItemBehaviorKind::Lead:
    b.useOn = &leadUseOn;
    b.interactLivingEntity = &leadInteractLivingEntity;
    break;
  case ItemBehaviorKind::EnderEye:
    b.useOn = &enderEyeUseOn;
    b.use = &enderEyeUse;
    break;
  case ItemBehaviorKind::DebugStick:
    b.useOn = &debugStickUseOn;
    break;
  case ItemBehaviorKind::Shield:
    b.use = &shieldUse;
    break;
  case ItemBehaviorKind::FishingRod:
    b.use = &fishingRodUse;
    break;
  case ItemBehaviorKind::FireworkRocket:
    b.use = &fireworkRocketUse;
    b.useOn = &fireworkRocketUseOn;
    break;
  case ItemBehaviorKind::Spyglass:
    b.use = &spyglassUse;
    b.releaseUsing = &spyglassReleaseUsing;
    b.finishUsing = &spyglassFinishUsing;
    break;
  case ItemBehaviorKind::Instrument:
    b.use = &goatHornUse;
    break;
  case ItemBehaviorKind::Brush:
    b.useOn = &brushUseOn;
    b.onUseTick = &brushOnUseTick;
    break;
  case ItemBehaviorKind::Bundle:
    b.use = &bundleUse;
    b.onUseTick = &bundleOnUseTick;
    break;
  case ItemBehaviorKind::WritableBook:
    b.use = &writableBookUse;
    break;
  case ItemBehaviorKind::WrittenBook:
    b.use = &writtenBookUse;
    break;
  case ItemBehaviorKind::KnowledgeBook:
    b.use = &knowledgeBookUse;
    break;
  case ItemBehaviorKind::Map:
  case ItemBehaviorKind::EmptyMap:
    if (&item == &Items::MAP)
      b.use = &emptyMapUse;
    break;
  case ItemBehaviorKind::Compass:
    b.useOn = &compassUseOn;
    break;
  case ItemBehaviorKind::Potion:
  case ItemBehaviorKind::SplashPotion:
  case ItemBehaviorKind::LingeringPotion:
    if (&item == &Items::POTION) {
      b.useOn = &potionUseOn;
    } else if (&item == &Items::SPLASH_POTION)
      b.use = &splashPotionUse;
    else if (&item == &Items::LINGERING_POTION)
      b.use = &lingeringPotionUse;
    break;

  case ItemBehaviorKind::Boat:
    b.use = &boatUse;
    break;
  case ItemBehaviorKind::PlaceOnWaterBlock:
    b.use = &placeOnWaterBlockUse;
    break;
  case ItemBehaviorKind::Snowball:
    b.use = &throwableUse<Snowball>;
    break;
  case ItemBehaviorKind::Egg:
    b.use = &throwableUse<ThrownEgg>;
    break;
  case ItemBehaviorKind::EnderPearl:
    b.use = &throwableUse<ThrownEnderpearl>;
    break;
  case ItemBehaviorKind::ExperienceBottle:
    b.use = &throwableUse<ThrownExperienceBottle, 0.7f>;
    break;
  case ItemBehaviorKind::WindCharge:
    b.use = &throwableUse<WindCharge>;
    break;
  case ItemBehaviorKind::Bottle:
    // items_registry.inc classifies ExperienceBottleItem as Bottle due to
    // substring match; route Items::EXPERIENCE_BOTTLE to throwable dispatch.
    b.use = (&item == &Items::EXPERIENCE_BOTTLE)
                ? &throwableUse<ThrownExperienceBottle, 0.7f>
                : &bottleUse;
    break;
  case ItemBehaviorKind::Bucket:
    if (&item == &Items::BUCKET)
      b.use = &emptyBucketUse;
    else if (&item == &Items::WATER_BUCKET)
      b.use = &fluidBucketUse<false>;
    else if (&item == &Items::LAVA_BUCKET)
      b.use = &fluidBucketUse<true>;
    break;

  default:
    break;
  }

  // items_registry.inc classifies PlaceOnWaterBlockItem (lily_pad / frogspawn)
  // as Block; bind water-surface placement directly by item identity.
  if (&item == &Items::LILY_PAD || &item == &Items::FROGSPAWN)
    b.use = &placeOnWaterBlockUse;

  if (&item == &Items::PAINTING)
    b.useOn = &paintingUseOn;

  if (!b.use && (item.isFood() || &item == &Items::POTION ||
                 &item == &Items::MILK_BUCKET || &item == &Items::OMINOUS_BOTTLE)) {
    b.use = &consumableDefaultUse;
    b.finishUsing = &foodItemUse;
  }
}
} // namespace detail

bool placeMinecartOnRail(World &world, Pos railPos, std::string_view itemId) {
  const Item *item = itemByName(itemId);
  return item &&
         placeMinecartEntityOnRail(world, railPos, item->spawnEntityType(),
                                   itemStack(*item), nullptr);
}

std::optional<std::uint8_t> dyeColorIdFromItemName(std::string_view itemId) {
  if (itemId.rfind("minecraft:", 0) == 0)
    itemId.remove_prefix(10);
  static constexpr std::array<std::string_view, 16> kDyeNames{{
      "white_dye",
      "orange_dye",
      "magenta_dye",
      "light_blue_dye",
      "yellow_dye",
      "lime_dye",
      "pink_dye",
      "gray_dye",
      "light_gray_dye",
      "cyan_dye",
      "purple_dye",
      "blue_dye",
      "brown_dye",
      "green_dye",
      "red_dye",
      "black_dye",
  }};
  for (std::uint8_t i = 0; i < kDyeNames.size(); ++i) {
    if (itemId == kDyeNames[i])
      return i;
  }
  return std::nullopt;
}

ItemToolUse itemToolUse(const ItemStack &stack) {
  if (!itemHasComponent(stack, "minecraft:tool"))
    return {};
  if (const auto *tool = itemComponentOverride(stack, "minecraft:tool")) {
    return {static_cast<int>(std::clamp<std::int64_t>(
                nbt_util::getInt(*tool, "damage_per_block").value_or(1), 0,
                std::numeric_limits<int>::max())),
            nbt_util::getBool(*tool, "can_destroy_blocks_in_creative").value_or(true)};
  }
  return {stack.item()->toolDamagePerBlock(), stack.item()->canDestroyInCreative()};
}

EquipSlotKind itemEquipmentSlot(const ItemStack &stack) {
  if (!itemHasComponent(stack, "minecraft:equippable"))
    return EquipSlotKind::None;
  if (const auto *component = itemComponentOverride(stack, "minecraft:equippable")) {
    const auto slot = nbt_util::getString(*component, "slot");
    if (!slot)
      return EquipSlotKind::None;
    static constexpr std::array<std::string_view, 9> slots{
        "", "mainhand", "offhand", "feet", "legs", "chest", "head", "body", "saddle"};
    const auto found = std::find(slots.begin(), slots.end(), *slot);
    return found == slots.end()
               ? EquipSlotKind::None
               : static_cast<EquipSlotKind>(found - slots.begin());
  }
  return stack.item()->equipSlot();
}

bool itemCanEquipOn(const ItemStack &stack, const Entity &entity,
                    const World &world) {
  const auto *component = itemComponentOverride(stack, "minecraft:equippable");
  if (!component) {
    switch (itemEquipmentSlot(stack)) {
    case EquipSlotKind::Saddle:
      return world.hasEntityTypeTag(entity.typeName(), "minecraft:can_equip_saddle")
          .value_or(false);
    case EquipSlotKind::Body:
      if (stack.is(Items::WOLF_ARMOR))
        return entity.typeName() == "minecraft:wolf";
      if (stack.id().ends_with("_horse_armor"))
        return world.hasEntityTypeTag(entity.typeName(), "minecraft:can_wear_horse_armor")
            .value_or(false);
      if (stack.id().ends_with("_carpet"))
        return entity.typeName() == "minecraft:llama" ||
               entity.typeName() == "minecraft:trader_llama";
      if (stack.id().ends_with("_harness"))
        return world.hasEntityTypeTag(entity.typeName(), "minecraft:can_equip_harness")
            .value_or(false);
      return false;
    case EquipSlotKind::None:
      return false;
    default:
      return true;
    }
  }
  const auto *entities = component->get("allowed_entities");
  if (!entities)
    return true;
  const auto matches = [&](const nbt::Tag &entry) {
    if (!entry.isString())
      return false;
    const auto id = entry.asStringView();
    if (id.starts_with('#'))
      return world.hasEntityTypeTag(entity.typeName(), id.substr(1)).value_or(false);
    return id == entity.typeName() ||
           (id.find(':') == std::string_view::npos &&
            entity.typeName() == "minecraft:" + std::string(id));
  };
  if (entities->isList())
    return std::any_of(entities->asList().begin(), entities->asList().end(), matches);
  return matches(*entities);
}

void applyItemUseCooldown(const ItemStack &stack, ServerPlayer *player) {
  if (!player || !itemHasComponent(stack, "minecraft:use_cooldown"))
    return;
  if (stack.components) {
    if (const auto *cd = stack.components->get<ComponentId::UseCooldown>()) {
      const int ticks = useCooldownTicks(cd->seconds);
      if (ticks > 0)
        player->cooldowns.addCooldown(stack, ticks);
      return;
    }
    if (const nbt::Tag *cdTag = stack.components->getExtra(ComponentId::UseCooldown);
        cdTag && cdTag->isCompound()) {
      if (auto seconds = nbt_util::getReal(*cdTag, "seconds")) {
        const int ticks = useCooldownTicks(*seconds);
        if (ticks > 0)
          player->cooldowns.addCooldown(stack, ticks);
      }
      return;
    }
  }
  if (const Item *item = stack.item();
      item && item->useCooldownSeconds() > 0.0f) {
    const int ticks = useCooldownTicks(item->useCooldownSeconds());
    if (ticks > 0)
      player->cooldowns.addCooldown(stack, ticks);
  }
}

ItemUseResult Item::useOn(World &world, ItemStack &stack,
                          const ItemUseOnParams &params) const {
  if (params.player && params.player->isItemOnCooldown(stack)) {
    ItemUseResult result;
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  if (!behaviours_.useOn)
    return {};
  return behaviours_.useOn(world, *this, stack, params);
}

ItemUseResult Item::use(World &world, ItemStack &stack,
                        const ItemUseParams &params) const {
  if (params.player && params.player->isItemOnCooldown(stack)) {
    ItemUseResult result;
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const ItemStack before = stack;
  ItemUseResult result;
  if (behaviours_.use && behaviours_.use != &consumableDefaultUse &&
      behaviours_.use != &shieldUse) {
    result = behaviours_.use(world, *this, stack, params);
  } else if (itemIsConsumable(stack)) {
    return consumableDefaultUse(world, *this, stack, params);
  } else if (itemIsSwappable(stack)) {
    result = equippableUse(world, *this, stack, params);
  } else if (itemHasComponent(stack, "minecraft:blocks_attacks")) {
    result = shieldUse(world, *this, stack, params);
  }
  if (result.consumesAction() && result.useDurationTicks == 0 &&
      behavior() != ItemBehaviorKind::Bow && behavior() != ItemBehaviorKind::Crossbow &&
      behavior() != ItemBehaviorKind::Trident && behavior() != ItemBehaviorKind::Spear) {
    applyAfterUseComponents(world, stack, before, params.player, params.creative);
  }
  return result;
}

ItemUseResult Item::interactLivingEntity(World &world, ItemStack &stack,
                                         ServerPlayer &player,
                                         LivingEntity &target,
                                         bool creative, bool mainHand) const {
  if (!behaviours_.interactLivingEntity)
    return {};
  ItemUseResult result = behaviours_.interactLivingEntity(
      world, *this, stack, player, target, creative, mainHand);
  if (result.consumesAction())
    world.gameEvent(GameEventId::EntityInteract, target.position,
                    GameEventContext::of(&player));
  return result;
}

ItemUseResult Item::releaseUsing(World &world, ItemStack &stack,
                                 const ItemUseParams &params,
                                 int useTicks) const {
  if (!behaviours_.releaseUsing)
    return {};
  const ItemStack before = stack;
  ItemUseResult result =
      behaviours_.releaseUsing(world, *this, stack, params, useTicks);
  if (result.consumesAction())
    applyAfterUseComponents(world, stack, before, params.player, params.creative);
  return result;
}

void Item::onUseTick(World &world, ItemStack &stack, const ItemUseParams &params,
                     int remainingUseTicks) const {
  if (!behaviours_.onUseTick)
    return;
  behaviours_.onUseTick(world, *this, stack, params, remainingUseTicks);
}

ItemUseResult Item::finishUsing(World &world, ItemStack &stack,
                                const ItemUseParams &params) const {
  if (!behaviours_.use && itemIsConsumable(stack))
    return foodItemUse(world, *this, stack, params);
  const ItemStack before = stack;
  const ItemUseResult result = behaviours_.finishUsing
                                   ? behaviours_.finishUsing(world, *this, stack, params)
                                   : ItemUseResult{};
  applyAfterUseComponents(world, stack, before, params.player, params.creative);
  return result;
}

ItemUseResult useItemOnBlock(World &world, ItemStack &stack,
                             const ItemUseOnParams &params) {
  if (stack.empty())
    return {};
  const Item *item = stack.item();
  return item ? item->useOn(world, stack, params) : ItemUseResult{};
}

namespace {

void applyCustomConsumeEffects(World &world, ServerPlayer &player,
                               const nbt::Tag &component) {
  const auto *effects = component.get("on_consume_effects");
  if (!effects || !effects->isList())
    return;
  for (const auto &entry : effects->asList()) {
    auto type = nbt_util::getString(entry, "type").value_or("");
    if (type.starts_with("minecraft:"))
      type.remove_prefix(10);
    if (type == "apply_effects") {
      const auto *list = entry.get("effects");
      if (!list || !list->isList())
        continue;
      if (world.random.nextFloat() <
          nbt_util::getReal(entry, "probability").value_or(1.0)) {
        for (const auto &raw : list->asList()) {
          if (auto effect = codec::NbtCodec<MobEffectInstance>::decode(raw))
            player.addEffect(std::move(effect).value(), &player);
        }
      }
    } else if (type == "remove_effects") {
      const auto *list = entry.get("effects");
      if (!list)
        continue;
      const auto removeEffect = [&](const nbt::Tag &id) {
        if (id.isString()) {
          if (const auto effect = mobEffectIdFromName(id.asStringView()))
            player.removeEffect(*effect);
        }
      };
      if (list->isList()) {
        for (const auto &id : list->asList())
          removeEffect(id);
      } else {
        removeEffect(*list);
      }
    } else if (type == "clear_all_effects") {
      player.removeAllEffects();
    } else if (type == "teleport_randomly") {
      applyChorusFruitTeleport(
          world, player, nbt_util::getReal(entry, "diameter").value_or(16.0));
    } else if (type == "play_sound") {
      const auto *sound = entry.get("sound");
      if (sound) {
        const auto id = sound->isString()
                            ? sound->asStringView()
                            : nbt_util::getString(*sound, "sound_id").value_or("");
        if (!id.empty())
          world.playSound(id, SoundSource::Players, player.position, 1.0f, 1.0f);
      }
    }
  }
}

InteractionOutcome finishConsuming(World &world, ItemStack &stack,
                                   ServerPlayer *player, bool creative) {
  const ItemStack before = stack;
  const Item *item = stack.item();
  if (player && itemIsFood(stack))
    player->foodData.add(itemFoodNutrition(stack), itemFoodSaturation(stack));

  if (player) {
    if (itemHasComponent(stack, "minecraft:potion_contents"))
      applyDrinkingPotionEffects(world, *player, stack);
    if (itemHasComponent(stack, "minecraft:ominous_bottle_amplifier")) {
      const auto *component = itemComponentOverride(stack, "minecraft:ominous_bottle_amplifier");
      const int amp = component && component->isInteger()
                          ? static_cast<int>(std::clamp<std::int64_t>(component->asNumber(), 0, 4))
                          : 0;
      player->addEffect(
          MobEffectInstance{MobEffectId::BadOmen, 120000, amp, false, false, true});
    }
    if (itemHasComponent(stack, "minecraft:suspicious_stew_effects")) {
      if (const auto *effects = itemComponentOverride(stack, "minecraft:suspicious_stew_effects");
          effects && effects->isList()) {
        for (const auto &entry : effects->asList()) {
          const auto id = nbt_util::getString(entry, "id");
          if (!id)
            continue;
          if (const auto effect = mobEffectIdFromName(*id)) {
            const int duration = static_cast<int>(
                nbt_util::getInt(entry, "duration").value_or(160));
            player->addEffect(MobEffectInstance{*effect, duration, 0}, player);
          }
        }
      }
    }

    const auto *consumable = itemComponentOverride(stack, "minecraft:consumable");
    if (consumable) {
      applyCustomConsumeEffects(world, *player, *consumable);
    } else if (item == &Items::MILK_BUCKET) {
      player->removeAllEffects();
    } else if (item == &Items::OMINOUS_BOTTLE) {
      world.playSound("minecraft:item.ominous_bottle.dispose",
                      SoundSource::Players, player->position, 1.0f, 1.0f);
    } else if (item == &Items::GOLDEN_APPLE) {
      player->addEffect(MobEffectInstance{MobEffectId::Regeneration, 100, 1},
                        player);
      player->addEffect(MobEffectInstance{MobEffectId::Absorption, 2400, 0},
                        player);
    } else if (item == &Items::ENCHANTED_GOLDEN_APPLE) {
      player->addEffect(MobEffectInstance{MobEffectId::Regeneration, 400, 1},
                        player);
      player->addEffect(MobEffectInstance{MobEffectId::Resistance, 6000, 0},
                        player);
      player->addEffect(
          MobEffectInstance{MobEffectId::FireResistance, 6000, 0}, player);
      player->addEffect(MobEffectInstance{MobEffectId::Absorption, 2400, 3},
                        player);
    } else if (item == &Items::CHORUS_FRUIT) {
      applyChorusFruitTeleport(world, *player);
    } else if (item == &Items::HONEY_BOTTLE) {
      player->removeEffect(MobEffectId::Poison);
    } else if (item == &Items::ROTTEN_FLESH) {
      if (world.random.nextFloat() < 0.8f) {
        player->addEffect(MobEffectInstance{MobEffectId::Hunger, 600, 0},
                          player);
      }
    } else if (item == &Items::SPIDER_EYE) {
      player->addEffect(MobEffectInstance{MobEffectId::Poison, 100, 0}, player);
    } else if (item == &Items::PUFFERFISH) {
      player->addEffect(MobEffectInstance{MobEffectId::Poison, 1200, 1},
                        player);
      player->addEffect(MobEffectInstance{MobEffectId::Hunger, 300, 2}, player);
      player->addEffect(MobEffectInstance{MobEffectId::Nausea, 300, 0}, player);
    } else if (item == &Items::CHICKEN) {
      if (world.random.nextFloat() < 0.3f) {
        player->addEffect(MobEffectInstance{MobEffectId::Hunger, 600, 0},
                          player);
      }
    } else if (item == &Items::POISONOUS_POTATO) {
      if (world.random.nextFloat() < 0.6f) {
        player->addEffect(MobEffectInstance{MobEffectId::Poison, 100, 0},
                          player);
      }
    }
    const bool drinks = consumable
                            ? nbt_util::getString(*consumable, "animation") == "drink"
                            : item->useAnim() == ItemUseAnim::Drink;
    world.gameEvent(drinks ? GameEventId::Drink : GameEventId::Eat,
                    player->position, GameEventContext::of(player));
  }
  shrinkOne(stack, creative);
  applyAfterUseComponents(world, stack, before, player, creative);
  return InteractionOutcome::Consume;
}

} // namespace

InteractionOutcome consumeFoodItem(World &world, ItemStack &stack,
                                   ServerPlayer *player, bool creative) {
  if (!itemIsConsumable(stack))
    return InteractionOutcome::Pass;
  if (player && player->isItemOnCooldown(stack))
    return InteractionOutcome::Fail;
  if (player && itemIsFood(stack) && !creative && !itemCanAlwaysEat(stack) &&
      !player->foodData.needsFood())
    return InteractionOutcome::Pass;
  return finishConsuming(world, stack, player, creative);
}

ItemUseResult useItemInAir(World &world, ItemStack &stack,
                           const ItemUseParams &params) {
  return stack.empty() ? ItemUseResult{} : stack.item()->use(world, stack, params);
}

ItemUseResult interactItemOnLivingEntity(World &world, ItemStack &stack,
                                         ServerPlayer &player,
                                         LivingEntity &target, bool creative,
                                         bool mainHand) {
  if (stack.empty())
    return {};
  const Item *item = stack.item();
  return item ? item->interactLivingEntity(world, stack, player, target,
                                           creative, mainHand)
              : ItemUseResult{};
}

ItemUseResult releaseUsingItem(World &world, ItemStack &stack,
                               const ItemUseParams &params, int useTicks) {
  if (stack.empty())
    return {};
  const Item *item = stack.item();
  return item ? item->releaseUsing(world, stack, params, useTicks)
              : ItemUseResult{};
}

void onUseTickItem(World &world, ItemStack &stack, const ItemUseParams &params,
                   int remainingUseTicks) {
  if (stack.empty())
    return;
  if (const Item *item = stack.item())
    item->onUseTick(world, stack, params, remainingUseTicks);
}

ItemUseResult finishUsingItem(World &world, ItemStack &stack,
                              const ItemUseParams &params) {
  if (stack.empty())
    return {};
  const Item *item = stack.item();
  return item ? item->finishUsing(world, stack, params) : ItemUseResult{};
}

} // namespace tuff
