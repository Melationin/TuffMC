#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/block/block_drops.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/gameplay.hpp"
#endif

#include "world/level/internal.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"

#include <array>
#include <cstdint>

namespace tuff {
namespace detail {
void bindBlockDropsBehaviours(Block &block);
} // namespace detail

namespace {

// ---------------------------------------------------------------------------
// DropExperienceBlock 的 xpRange 表：逐条对照 26.1 `Blocks.java` 里
// `new DropExperienceBlock(...)` 的 `IntProvider` 实参。
//   ConstantInt.of(0)   -> 金/铁/铜矿，永远 0 经验（原版仍然调用 tryDropExperience，
//                          但因为 experience == 0 不会生成经验球）。
//   UniformInt.of(a, b) -> `Mth.randomBetweenInclusive`，即 `a + nextInt(b - a + 1)`。
// ---------------------------------------------------------------------------
struct ExperienceRange {
  int minInclusive;
  int maxInclusive;
};

constexpr ExperienceRange kNoExperience{0, 0};

ExperienceRange oreExperienceRange(const Block &block) {
  // coal_ore / deepslate_coal_ore: UniformInt(0, 2)
  if (&block == &Blocks::COAL_ORE || &block == &Blocks::DEEPSLATE_COAL_ORE)
    return {0, 2};
  // nether_gold_ore: UniformInt(0, 1)
  if (&block == &Blocks::NETHER_GOLD_ORE)
    return {0, 1};
  // lapis_ore / deepslate_lapis_ore / nether_quartz_ore: UniformInt(2, 5)
  if (&block == &Blocks::LAPIS_ORE || &block == &Blocks::DEEPSLATE_LAPIS_ORE ||
      &block == &Blocks::NETHER_QUARTZ_ORE)
    return {2, 5};
  // diamond_ore / deepslate_diamond_ore / emerald_ore / deepslate_emerald_ore:
  // UniformInt(3, 7)
  if (&block == &Blocks::DIAMOND_ORE ||
      &block == &Blocks::DEEPSLATE_DIAMOND_ORE ||
      &block == &Blocks::EMERALD_ORE ||
      &block == &Blocks::DEEPSLATE_EMERALD_ORE)
    return {3, 7};
  // gold_ore / deepslate_gold_ore / iron_ore / deepslate_iron_ore /
  // copper_ore / deepslate_copper_ore: ConstantInt(0)
  return kNoExperience;
}

bool isDropExperienceBlock(const Block &block) {
  return &block == &Blocks::GOLD_ORE || &block == &Blocks::DEEPSLATE_GOLD_ORE ||
         &block == &Blocks::IRON_ORE || &block == &Blocks::DEEPSLATE_IRON_ORE ||
         &block == &Blocks::COPPER_ORE ||
         &block == &Blocks::DEEPSLATE_COPPER_ORE ||
         &block == &Blocks::COAL_ORE || &block == &Blocks::DEEPSLATE_COAL_ORE ||
         &block == &Blocks::NETHER_GOLD_ORE || &block == &Blocks::LAPIS_ORE ||
         &block == &Blocks::DEEPSLATE_LAPIS_ORE ||
         &block == &Blocks::NETHER_QUARTZ_ORE ||
         &block == &Blocks::DIAMOND_ORE ||
         &block == &Blocks::DEEPSLATE_DIAMOND_ORE ||
         &block == &Blocks::EMERALD_ORE ||
         &block == &Blocks::DEEPSLATE_EMERALD_ORE;
}

// 对应 `EnchantmentHelper.processBlockExperience`（`EnchantmentHelper.java:103-107`）：
// 按工具 `minecraft:enchantments` 组件逐条运行 `minecraft:block_experience` 值效果，
// 以 `float` 累加修改后按 Java `MutableFloat.intValue()` 截断为 `int`。
// 26.1 原版 43 种附魔中唯一携带 `EnchantmentEffectComponents.BLOCK_EXPERIENCE`
// 的是 `minecraft:silk_touch`（`SetValue(0.0F)`，见 `Enchantments.java:675`）。
// TODO(S3A-R-P1-1): TuffMC 当前仅在 `enchantment.hpp` 中建表 43 种静态原版附魔，
// 尚未实现数据驱动的 `Registries.ENCHANTMENT` 加载器与 `EnchantmentValueEffect`
// (`minecraft:block_experience`) 数据包效果评估；数据包加载落地后应替换此处的原版分派。
int processBlockExperience(const ItemStack &tool, int amount) {
  float modifiedAmount = static_cast<float>(amount);
  if (const auto *ench = (tool.components &&
      !tool.components->isRemoved(ComponentId::Enchantments))
      ? tool.components->get<ComponentId::Enchantments>() : nullptr) {
    for (const auto &[id, level] : *ench) {
      if (level <= 0)
        continue;
      const auto *spec = findEnchantmentSpec(id);
      if (spec && spec->id == "minecraft:silk_touch")
        modifiedAmount = 0.0f;
    }
  }
  return static_cast<int>(modifiedAmount);
}

// 对应 `Block.tryDropExperience`。
void tryDropExperience(World &world, Pos pos, const ItemStack &tool,
                       ExperienceRange range) {
  const int sampled =
      range.minInclusive == range.maxInclusive
          ? range.minInclusive
          : range.minInclusive +
                world.random.nextInt(range.maxInclusive - range.minInclusive + 1);
  const int experience = processBlockExperience(tool, sampled);
  if (experience > 0)
    popBlockExperience(world, pos, experience);
}

// ---- spawnAfterBreak 绑定 ----

void dropExperienceBlockSpawnAfterBreak(World &world, Pos pos,
                                        const BlockState &state,
                                        const ItemStack &tool,
                                        bool dropExperience) {
  if (!dropExperience)
    return;
  tryDropExperience(world, pos, tool, oreExperienceRange(state.block()));
}

// 对应 `SpawnerBlock.spawnAfterBreak`：`15 + nextInt(15) + nextInt(15)`。
void spawnerSpawnAfterBreak(World &world, Pos pos, const BlockState &,
                            const ItemStack &, bool dropExperience) {
  if (!dropExperience)
    return;
  const int magicCount =
      15 + world.random.nextInt(15) + world.random.nextInt(15);
  popBlockExperience(world, pos, magicCount);
}

// 对应 `RedStoneOreBlock.spawnAfterBreak`：`UniformInt.of(1, 5)`。
void redstoneOreSpawnAfterBreak(World &world, Pos pos, const BlockState &,
                                const ItemStack &tool, bool dropExperience) {
  if (!dropExperience)
    return;
  tryDropExperience(world, pos, tool, ExperienceRange{1, 5});
}

void sculkConstantOneSpawnAfterBreak(World &world, Pos pos, const BlockState &,
                                     const ItemStack &tool,
                                     bool dropExperience) {
  if (!dropExperience)
    return;
  tryDropExperience(world, pos, tool, ExperienceRange{1, 1});
}

// 对应 `SculkSensorBlock` / `SculkShriekerBlock` / `SculkCatalystBlock` 的
// `ConstantInt.of(5)`。
void sculkConstantFiveSpawnAfterBreak(World &world, Pos pos, const BlockState &,
                                      const ItemStack &tool,
                                      bool dropExperience) {
  if (!dropExperience)
    return;
  tryDropExperience(world, pos, tool, ExperienceRange{5, 5});
}

// 对应 `InfestedBlock.spawnAfterBreak`：非精准采集破坏虫蚀方块时生成蠹虫。
void infestedSpawnAfterBreak(World &world, Pos pos, const BlockState &,
                             const ItemStack &tool, bool dropExperience) {
  (void)dropExperience;
  if (!world.rules.blockDrops)
    return;
  if (const auto *ench = (tool.components &&
      !tool.components->isRemoved(ComponentId::Enchantments))
      ? tool.components->get<ComponentId::Enchantments>() : nullptr) {
    for (const auto &[id, level] : *ench) {
      const auto *spec = findEnchantmentSpec(id);
      if (level > 0 && spec && enchantmentInTag(*spec, "minecraft:prevents_infested_spawns"))
        return;
    }
  }
  auto silverfish = std::make_shared<Silverfish>();
  silverfish->setPos(pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5);
  world.addEntity(std::move(silverfish));
#ifdef TUFF_CARPET
  if (carpet::silverFishDropGravel)
    world.spawnItem(pos, "minecraft:gravel");
#endif
}

// 对应 `MovingPistonBlock.getDrops`：查找活跃的 `PistonMovingBlockEntity`
// 并沿用原始掉落上下文对 `movedState` 求值，避免爆炸等路径直接丢弃被搬运方块的掉落物。
std::vector<ItemStack> movingPistonGetDrops(World &world, Pos pos,
                                            const BlockState &,
                                            const BlockDropsContext &ctx) {
  const auto *piston =
      blockEntityCast<PistonMovingBlockEntity>(ctx.blockEntity);
  std::shared_ptr<PistonMovingBlockEntity> owned;
  if (!piston) {
    owned = world.getBlockEntity<PistonMovingBlockEntity>(pos);
    piston = owned.get();
  }
  if (!piston || piston->movedState.isAir() ||
      piston->movedState.is(Blocks::MOVING_PISTON)) {
    return {};
  }
  BlockLootOptions opts;
  opts.tool = ctx.tool;
  opts.breaker = ctx.breaker;
  opts.blockEntity = ctx.blockEntity;
  opts.explosionRadius = ctx.explosionRadius;
  return world.getBlockDrops(pos, piston->movedState, opts);
}

} // namespace

// 对应 `ExperienceOrb.award`：按 `getExperienceValue` 的分档把总量拆成若干经验球。
void popBlockExperience(World &world, Pos pos, int amount) {
  if (!world.rules.blockDrops || amount <= 0)
    return;
  const Vec3 center{static_cast<double>(pos.x) + 0.5,
                    static_cast<double>(pos.y) + 0.5,
                    static_cast<double>(pos.z) + 0.5};
  ExperienceOrb::award(world, center, amount);
}

namespace detail {
void bindBlockDropsBehaviours(Block &block) {
  auto &b = block.behaviours_;
  if (isDropExperienceBlock(block)) {
    b.spawnAfterBreak = &dropExperienceBlockSpawnAfterBreak;
  } else if (&block == &Blocks::SPAWNER) {
    b.spawnAfterBreak = &spawnerSpawnAfterBreak;
  } else if (&block == &Blocks::REDSTONE_ORE ||
             &block == &Blocks::DEEPSLATE_REDSTONE_ORE) {
    b.spawnAfterBreak = &redstoneOreSpawnAfterBreak;
  } else if (&block == &Blocks::SCULK) {
    b.spawnAfterBreak = &sculkConstantOneSpawnAfterBreak;
  } else if (&block == &Blocks::SCULK_SENSOR ||
             &block == &Blocks::CALIBRATED_SCULK_SENSOR ||
             &block == &Blocks::SCULK_SHRIEKER ||
             &block == &Blocks::SCULK_CATALYST) {
    b.spawnAfterBreak = &sculkConstantFiveSpawnAfterBreak;
  } else if (&block == &Blocks::INFESTED_STONE ||
             &block == &Blocks::INFESTED_COBBLESTONE ||
             &block == &Blocks::INFESTED_STONE_BRICKS ||
             &block == &Blocks::INFESTED_MOSSY_STONE_BRICKS ||
             &block == &Blocks::INFESTED_CRACKED_STONE_BRICKS ||
             &block == &Blocks::INFESTED_CHISELED_STONE_BRICKS ||
             &block == &Blocks::INFESTED_DEEPSLATE) {
    b.spawnAfterBreak = &infestedSpawnAfterBreak;
  } else if (&block == &Blocks::MOVING_PISTON) {
    b.getDrops = &movingPistonGetDrops;
  }
}
} // namespace detail

} // namespace tuff
