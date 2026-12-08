#pragma once
// Batch 5：「纯存储型」方块实体（Batch 4 的 36 个骨架子集中的 13 种）。
//
// 设计边界（逐条对照 26.1 的 `net/minecraft/world/level/block/entity/*.java`）：
//  * 每个结构体只持有 Java 里**真正被 `saveAdditional`/`loadAdditional` 持久化**的成员；
//    transient 字段（`SignBlockEntity.playerWhoMayEdit`、`JukeboxSongPlayer.song`、
//    `BrushableBlockEntity.brushCount` 等）按原版语义不进 NBT，也不在这里冒充持久状态。
//  * 未识别的子标签一律整棵保留（`rawFallback`），保证「读入 → 写回」对任意载荷恒等。
//  * 仍然零虚表 / 零 RTTI：每类提供 `static constexpr bool matchesType(...)`，
//    由 `blockEntityCast<T>()` 做编译期分派。
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace tuff {

class Block;
class CopperGolem;
class Creaking;
class Entity;
class LivingEntity;
class Projectile;
class ServerPlayer;
class World;
struct BlockHitResult;
struct BlockUseContext;
struct DamageSource;

// ---------------------------------------------------------------------------
// 通用小工具
// ---------------------------------------------------------------------------

// 把 `ItemStack` 按原版 `Containers.dropItemStack` 语义散落为物品实体。
void storageDropItem(World &world, Pos pos, const ItemStack &stack);

// 对应 `BlockEntity.setChanged()`：标脏区块并刷新比较器/输出信号。
void storageSetChanged(World &world, Pos pos, BlockEntityType type);

// `ContainerHelper.saveAllItems(output, items, true)`：始终写出 `Items`
//（即使为空列表，`listElementType` 固定为 10）。
nbt::Tag encodeItemsList(const std::vector<ItemStack> &items);
// 对应 `ContainerHelper.loadAllItems`：读 `Items`，越界槽位丢弃。
void decodeItemsList(const nbt::Tag &in, std::vector<ItemStack> &items);

// `ItemStack.CODEC` 的复合标签编解码（与 `containers.cpp` 共用同一实现）。
nbt::Tag encodeItemStackField(const ItemStack &stack);
std::optional<ItemStack> decodeItemStackField(const nbt::Tag &tag);

// ---------------------------------------------------------------------------
// 1. SignText / SignBlockEntity（`SignText.java`、`SignBlockEntity.java`）
//
// SignText.DIRECT_CODEC 的键序（RecordCodecBuilder 字段声明顺序）：
//   messages（Component[]，定长 4）、filtered_messages（可选，仅在与 messages 不同时写出）、
//   color（DyeColor 名，缺省 black）、has_glowing_text（缺省 false）。
// Component 在 NBT 里既可能是 TAG_String（纯文本）也可能是 TAG_Compound（带样式），
// 因此这里按**原始 Tag** 保存，不做任何文本化。
// ---------------------------------------------------------------------------
struct SignTextData {
  static constexpr int kLines = 4;
  // 4 行的原始 Component tag；`type == 0`（TAG_End）表示该行缺失。
  std::array<nbt::Tag, kLines> messages{};
  // 过滤后文本；仅在 `filteredDiffers()` 为真时写盘（对应 lenientOptionalFieldOf）。
  std::array<nbt::Tag, kLines> filteredMessages{};
  std::string color = "black";
  bool hasGlowingText = false;
  // `color` / `has_glowing_text` 是否在原始 NBT 中出现过：原版写盘时**总是**写出这两个键
  //（`fieldOf("color").orElse(...)`），区分"缺省"只为诊断，不影响编码。
  bool hasExplicitColor = false;
  bool hasExplicitGlowing = false;
  // 原版 `loadAdditional` 用 `orElseGet(SignText::new)` 兜底：没有 front_text 时是空文本。
  bool present = false;
  // 字段形状非法（messages 不是 4 元列表等）时整棵保留，写盘时原样回写而不是"修补"。
  std::optional<nbt::Tag> rawFallback;

  // 对应 `SignText` 的默认构造：4 行 `CommonComponents.EMPTY`，color = black，
  // hasGlowingText = false。`SignBlockEntity` 的构造函数对 front/back 都调
  // `createDefaultSignText()`，因此**默认构造就已经是"存在"的空文本**，
  // 不是 `present == false`。
  SignTextData();
  SignTextData(const SignTextData &) = default;
  SignTextData &operator=(const SignTextData &) = default;
  SignTextData(SignTextData &&) noexcept = default;
  SignTextData &operator=(SignTextData &&) noexcept = default;
  ~SignTextData() = default;

  bool filteredDiffers() const;
  // 对应 `SignText.hasMessage(Player)`：4 行中任意一行非空。
  bool hasMessage(bool filtered = false) const;
  // 重置成默认空文本（对应 `new SignText()`）。
  void reset();
  static SignTextData fromTag(const nbt::Tag &tag);
  nbt::Tag toTag() const;
  // 用一组纯文本行覆盖（保留每行既有样式；对应 `SignBlockEntity.setMessages`）。
  void setLiteralMessages(const std::array<std::string, kLines> &lines);
  // 对应 `SignBlockEntity.setMessages`：保留既有行样式并按过滤设置写入 raw/filtered 变体。
  void updateMessages(const std::array<std::string, kLines> &rawLines,
                      const std::array<std::string, kLines> &filteredLines,
                      bool textFilteringEnabled = false);
  // 对应 `SignText.hasAnyClickCommands`：该面是否含可执行点击事件。
  bool hasAnyClickCommands(bool filtered = false) const;
};

struct SignBlockEntity final : BlockEntity {
  SignBlockEntity() : BlockEntity(BlockEntityType::Sign) {}
  explicit SignBlockEntity(BlockEntityType type, Pos pos,
                           BlockState cachedState = {})
      : BlockEntity(type, pos, cachedState) {}

  static bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Sign || t == BlockEntityType::HangingSign;
  }

  SignTextData frontText;
  SignTextData backText;
  bool isWaxed = false;
  // 26.1 `SignBlockEntity.playerWhoMayEdit`（瞬态字段，不持久化）。
  std::optional<std::array<std::int32_t, 4>> playerWhoMayEdit;

  SignTextData &text(bool isFront) { return isFront ? frontText : backText; }
  const SignTextData &text(bool isFront) const {
    return isFront ? frontText : backText;
  }
  // 对应 `SignBlockEntity.setWaxed`：仅当值变化时返回 true（调用方据此更新状态/发包）。
  bool setWaxed(bool waxed);
};

// ---------------------------------------------------------------------------
// 2. BannerBlockEntity（`BannerBlockEntity.java`）
// `patterns` = BannerPatternLayers：`[{pattern: <id>, color: <dye>}]`，DyeColor 名为字符串，
// BannerPattern 是注册表 holder（写盘是资源位置字符串）。
// ---------------------------------------------------------------------------
struct BannerPatternLayer {
  std::string patternId;
  std::string color = "white";
};

struct BannerBlockEntity final : BlockEntity {
  BannerBlockEntity() : BlockEntity(BlockEntityType::Banner) {}
  explicit BannerBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Banner, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Banner;
  }

  static constexpr int kMaxPatterns = 6;

  // 原版 `getPatterns()` / `setPatterns()`（BannerBlockEntity 只对外暴露 getPatterns，
  // setPatterns 由 `applyImplicitComponents` 与命令写入；这里两者都提供）。
  const std::vector<BannerPatternLayer> &getPatterns() const { return patterns; }
  void setPatterns(std::vector<BannerPatternLayer> layers);
  bool patternsEmpty() const { return patterns.empty(); }

  // `CustomName` 是 Component，按原始 Tag 保存（`storeNullable`）。
  std::optional<nbt::Tag> customName;
  std::vector<BannerPatternLayer> patterns;
  // `patterns` 不是期望形状时整棵保留。
  std::optional<nbt::Tag> rawPatterns;
};

// ---------------------------------------------------------------------------
// 3. SkullBlockEntity（`SkullBlockEntity.java`）
// profile / note_block_sound / custom_name 三键全部 `storeNullable`。
// `animationTickCount` / `isAnimating` 是 transient（`animation()` 刻内更新，不落盘）。
// ---------------------------------------------------------------------------
struct SkullBlockEntity final : BlockEntity {
  SkullBlockEntity() : BlockEntity(BlockEntityType::Skull) {}
  explicit SkullBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Skull, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Skull;
  }

  // `ResolvableProfile.CODEC`：既可能是 `{name:...}`/`{id:...}`/`{properties:[...]}` 复合标签，
  // 也可能是资源位置字符串。原样保存 Tag 即可无损往返。
  // TODO(Batch 5)：尚未建模强类型 `ResolvableProfile`（需要 GameProfile 与皮肤属性表），
  // 因此 `getOwnerProfile()` 目前只返回原始 Tag。
  std::optional<nbt::Tag> profile;
  std::optional<std::string> noteBlockSound;
  std::optional<nbt::Tag> customName;

  const nbt::Tag *getOwnerProfile() const { return profile ? &*profile : nullptr; }
  const std::optional<std::string> &getNoteBlockSound() const {
    return noteBlockSound;
  }
};

// ---------------------------------------------------------------------------
// 4. BedBlockEntity（`BedBlockEntity.java`）
// **原版没有任何 saveAdditional/loadAdditional 覆写**：颜色是 `final DyeColor color`，
// 由构造期的 `((BedBlock)blockState.getBlock()).getColor()` 推导，NBT 里没有 `color` 键
//（Java 源码已逐行确认；Batch 4 把 `color` 登记为 knownNbtFields 是错的，本批次改正）。
// ---------------------------------------------------------------------------
struct BedBlockEntity final : BlockEntity {
  BedBlockEntity() : BlockEntity(BlockEntityType::Bed) {}
  explicit BedBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Bed, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Bed;
  }

  // 对应 `BedBlockEntity.getColor()`：颜色来自方块类型名（`<color>_bed`）。
  // 原版把颜色存成 `final` 成员；本引擎直接由 `cachedState` 推导，避免第二真值源。
  // TODO(Batch 5)：`DyeColor` 尚未建模为强类型枚举，返回小写颜色名。
  std::string getColor() const;
};

// ---------------------------------------------------------------------------
// 5. CampfireBlockEntity（`CampfireBlockEntity.java`）
// `ContainerHelper.saveAllItems(..., true)` + `CookingTimes`(IntArray) + `CookingTotalTimes`(IntArray)。
// ---------------------------------------------------------------------------
struct CampfireBlockEntity final : BlockEntity {
  CampfireBlockEntity() : BlockEntity(BlockEntityType::Campfire) {}
  explicit CampfireBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Campfire, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Campfire;
  }

  static constexpr int kSlots = 4;

  std::array<ItemStack, kSlots> items{};
  std::array<int, kSlots> cookingProgress{};
  std::array<int, kSlots> cookingTime{};

  // 对应 `CampfireBlockEntity.cooldownTick`（熄灭后的进度回退，每次 -2）。
  // 返回 true 表示有槽位进度变化。
  bool cooldownTick();

  // 对应 `CampfireBlockEntity.placeFood`：匹配 `RecipeKind::CampfireCooking`
  // 并将 1 个物品放入首个空槽位。
  bool placeFood(World &world, Pos pos, ItemStack &stack, bool creative,
                 Entity *sourceEntity = nullptr);

  // 对应 `CampfireBlockEntity.cookTick`：点燃状态下推进烹饪进度并在完成时掉落产物。
  bool cookTick(World &world, Pos pos, const BlockState &state);
};

// ---------------------------------------------------------------------------
// 6. BeehiveBlockEntity（`BeehiveBlockEntity.java`）
// `bees`（小写）是 Occupant 列表：`{entity_data, ticks_in_hive, min_ticks_in_hive}`；
// `flower_pos` 是 BlockPos（写盘为 IntArray[3]），`storeNullable`。
// ---------------------------------------------------------------------------
enum class BeeReleaseStatus {
  HoneyDelivered,
  BeeReleased,
  Emergency,
};

struct BeehiveBlockEntity final : BlockEntity {
  BeehiveBlockEntity() : BlockEntity(BlockEntityType::Beehive) {}
  explicit BeehiveBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Beehive, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Beehive;
  }

  static constexpr int kMaxOccupants = 3;

  // 逐条原始 Occupant 复合标签（保持 listElementType 与键序）。
  std::vector<nbt::Tag> bees;
  std::optional<std::array<int, 3>> flowerPos;

  std::size_t occupantCount() const { return bees.size(); }
  bool isEmpty() const noexcept { return bees.empty(); }
  bool isFull() const noexcept { return bees.size() >= kMaxOccupants; }

  // 对应 `CampfireBlock.isSmokeyPos(level, pos)`：下方 5 格内有未遮挡的点燃营火。
  static bool isSedated(const World &world, Pos pos);
  // 对应 `BeehiveBlockEntity.isFireNearby`：3x3x3 范围内存在 `FireBlock`（`minecraft:fire`）。
  static bool isFireNearby(const World &world, Pos pos);
  // 对应 `BeehiveBlockEntity.setChanged`：若 3x3x3 内存在 `FireBlock` 则紧急疏散，再标脏。
  void setChanged(World &world, Pos pos);

  bool addOccupant(World &world, Pos pos, Entity &beeEntity, bool hasNectar);
  bool releaseOccupant(
      World &world, Pos pos, const BlockState &state, const nbt::Tag &occupant,
      BeeReleaseStatus status,
      std::vector<std::shared_ptr<Entity>> *releasedOut = nullptr);
  std::vector<std::shared_ptr<Entity>>
  emptyAllLivingFromHive(World &world, Pos pos, const BlockState &state,
                         LivingEntity *attacker, BeeReleaseStatus status);
  void angerNearbyBees(World &world, Pos pos, LivingEntity *attacker = nullptr);
};

// ---------------------------------------------------------------------------
// 7. LecternBlockEntity（`LecternBlockEntity.java`）
// `Book`(ItemStack, 仅当非空) + `Page`(Int, 仅当书写出)；`pageCount` 由书的 components 推导。
// ---------------------------------------------------------------------------
struct LecternBlockEntity final : BlockEntity {
  LecternBlockEntity() : BlockEntity(BlockEntityType::Lectern) {}
  explicit LecternBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Lectern, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Lectern;
  }

  ItemStack book;
  int page = 0;

  // 对应 `LecternBlockEntity.hasBook()`：带 WRITTEN_BOOK_CONTENT 或 WRITABLE_BOOK_CONTENT。
  bool hasBook() const;
  // 对应 `LecternBlockEntity.getPageCount(ItemStack)`。
  static int pageCountOf(const ItemStack &stack);
  int pageCount() const { return pageCountOf(book); }
  // 对应私有 `setPage`：clamp 到 [0, pageCount-1]，变化时标脏并发出翻页信号。
  bool setPage(World &world, Pos pos, int newPage);
  // 对应 `setBook`：写入书本并把 page 归零、重算 pageCount。
  void setBook(const ItemStack &stack);
  // 对应 `LecternBlockEntity.setBook(ItemStack, Player)`：在世界可用时先解析成书组件并标脏。
  void setBook(World &world, Pos pos, const ItemStack &stack,
               Entity *resolutionContext = nullptr);
  // 对应带世界上下文的 `resolveBook`（用于放入与带世界加载/挂载）。
  void resolveBookInWorld(World &world, Pos pos,
                          Entity *resolutionContext = nullptr);
  // 对应 `getRedstoneSignal()`：`floor(pageProgress * 14) + (hasBook ? 1 : 0)`。
  int getRedstoneSignal() const;
};

// ---------------------------------------------------------------------------
// 8. JukeboxBlockEntity（`JukeboxBlockEntity.java`）
// `RecordItem`(ItemStack, 仅当非空) + `ticks_since_song_started`(Long, 仅当有歌)。
// ---------------------------------------------------------------------------
// 对应 26.1 `JukeboxSong` 注册表项（支持内置 21 首与数据包/自定义注册表扩展）。
struct JukeboxSongDefinition {
  std::string id;
  float lengthInSeconds = 0.0f;
  int comparatorOutput = 0;
  int registryId = -1;
};

void registerCustomJukeboxSong(JukeboxSongDefinition song);
void clearCustomJukeboxSongs();
std::optional<JukeboxSongDefinition>
findJukeboxSongDefinition(std::string_view id);
std::string jukeboxSongIdForStack(const World &world, const ItemStack &stack);

struct JukeboxBlockEntity final : BlockEntity {
  JukeboxBlockEntity() : BlockEntity(BlockEntityType::Jukebox) {}
  explicit JukeboxBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Jukebox, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Jukebox;
  }

  ItemStack item;
  // 对应 `JukeboxSongPlayer.song != null`。这是**独立于唱片槽位**的状态：
  // 原版只有在 `setTheItem`/`play` 或 `loadAdditional` 里 `setSongWithoutPlaying`
  // 成功时才把 song 置上；仅仅"槽里有唱片"并不等于"正在播放"。
  // 例如磁盘上 `ticks_since_song_started` 缺失或已 `hasFinished` 时，
  // `setSongWithoutPlaying` 不生效，载入后 `isPlaying()` 就是 false。
  bool songActive = false;
  std::int64_t ticksSinceSongStarted = 0;

  // 对应 `JukeboxSong.fromStack(stack)`：读 `jukebox_playable` 组件的 `song` 资源位置。
  static std::string songIdOf(const ItemStack &stack);
  // `JukeboxSongPlayer.isPlaying()`：song != null（= `songActive`）。
  bool isPlaying() const;
  // 对应 `JukeboxSongPlayer.play(level, song)`：重置进度并开始播放。
  void playSong();
  // 对应 `getComparatorOutput()`：歌曲注册表项的 `comparator_output`。
  int getComparatorOutput() const;
  // 对应 `JukeboxSongPlayer.tick`：推进播放位置，播完即停（返回 true 表示状态改变）。
  bool tickSong();
  void stopSong();
};

// ---------------------------------------------------------------------------
// 9. DecoratedPotBlockEntity（`DecoratedPotBlockEntity.java`）
// `sherds`（PotDecorations：4 个物品 id 的列表，brick 表示空）+ `item`（单物品容器）
// + RandomizableContainer 的 `LootTable` / `LootTableSeed`。
// ---------------------------------------------------------------------------
enum class DecoratedPotWobbleStyle : std::uint8_t {
  Positive = 0,
  Negative = 1,
};

struct DecoratedPotBlockEntity final : BlockEntity {
  DecoratedPotBlockEntity() : BlockEntity(BlockEntityType::DecoratedPot) {}
  explicit DecoratedPotBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::DecoratedPot, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::DecoratedPot;
  }

  static constexpr int kSides = 4;

  // PotDecorations.ordered() 顺序：back / left / right / front；空位用 `minecraft:brick`。
  std::array<std::string, kSides> sherds{};
  bool hasSherds = false;
  ItemStack item;
  std::optional<std::string> lootTable;
  std::int64_t lootTableSeed = 0;

  // 非持久化晃动动画状态（DecoratedPotBlockEntity.wobble / triggerEvent）。
  std::int64_t wobbleStartedAtTick = 0;
  std::optional<DecoratedPotWobbleStyle> lastWobbleStyle;

  bool decorationsEmpty() const;
  // 对应 `RandomizableContainer.tryLoadLootTable` / `trySaveLootTable`。
  bool tryLoadLootTable(const nbt::Tag &in);
  bool trySaveLootTable(nbt::Tag &out) const;
  // 对应容器比较器信号（`AbstractContainerMenu.getRedstoneSignalFromContainer` 的单格版本）。
  int comparatorSignal() const;
  void wobble(World &world, Pos pos, const BlockState &state,
              DecoratedPotWobbleStyle style) const;
};

// ---------------------------------------------------------------------------
// 10. ChiseledBookShelfBlockEntity（`ChiseledBookShelfBlockEntity.java`）
// `ContainerHelper.saveAllItems(..., true)` + `last_interacted_slot`(Int)。
// ---------------------------------------------------------------------------
struct ChiseledBookShelfBlockEntity final : BlockEntity {
  ChiseledBookShelfBlockEntity()
      : BlockEntity(BlockEntityType::ChiseledBookshelf) {}
  explicit ChiseledBookShelfBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::ChiseledBookshelf, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::ChiseledBookshelf;
  }

  static constexpr int kSlots = 6;
  static constexpr int kDefaultLastInteractedSlot = -1;

  std::array<ItemStack, kSlots> items{};
  int lastInteractedSlot = kDefaultLastInteractedSlot;

  // 对应 `getAnalogOutputSignal`：`lastInteractedSlot + 1`。
  int getRedstoneSignal() const { return lastInteractedSlot + 1; }
  int occupiedCount() const;
};

// ---------------------------------------------------------------------------
// 11. ShelfBlockEntity（`ShelfBlockEntity.java`）
// `ContainerHelper.saveAllItems(..., true)` + `align_items_to_bottom`(Boolean)。
// ---------------------------------------------------------------------------
struct ShelfBlockEntity final : BlockEntity {
  ShelfBlockEntity() : BlockEntity(BlockEntityType::Shelf) {}
  explicit ShelfBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Shelf, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Shelf;
  }

  static constexpr int kSlots = 3;

  std::array<ItemStack, kSlots> items{};
  bool alignItemsToBottom = false;
};

// ---------------------------------------------------------------------------
// 12. BrushableBlockEntity（`BrushableBlockEntity.java`）
// `item` / `hit_direction` / 战利品表三键；`brushCount`、`brushCountResetsAtTick`、
// `coolDownEndsAtTick` 均为 transient（不落盘，见 Java 的 getUpdateTag 只带 hit_direction 与 item）。
// ---------------------------------------------------------------------------
struct BrushableBlockEntity final : BlockEntity {
  BrushableBlockEntity() : BlockEntity(BlockEntityType::BrushableBlock) {}
  explicit BrushableBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::BrushableBlock, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::BrushableBlock;
  }

  ItemStack item;
  std::optional<Direction> hitDirection;
  std::optional<std::string> lootTable;
  std::int64_t lootTableSeed = 0;

  // 非持久化刷扫进度与冷却状态（`BrushableBlockEntity.java`）。
  int brushCount = 0;
  std::int64_t brushCountResetsAtTick = 0;
  std::int64_t coolDownEndsAtTick = 0;

  int completionState() const noexcept;
  bool tryLoadLootTable(const nbt::Tag &in);
  bool trySaveLootTable(nbt::Tag &out) const;
  bool brush(World &world, Pos pos, ServerPlayer &player, Direction hitDir,
             ItemStack &brushStack);
  bool brush(World &world, Pos pos, ServerPlayer *player, Direction hitDir,
             const ItemStack &brushStack);
  void checkReset(World &world, Pos pos);
};

// ---------------------------------------------------------------------------
// 13. CopperGolemStatueBlockEntity（`CopperGolemStatueBlockEntity.java`）
// **没有**任何 saveAdditional/loadAdditional 覆写：pose 在 `POSE` 方块属性里，
// 自定义名走 `components`（`DataComponents.CUSTOM_NAME`），不在 BE 自有字段。
// ---------------------------------------------------------------------------
struct CopperGolemStatueBlockEntity final : BlockEntity {
  CopperGolemStatueBlockEntity()
      : BlockEntity(BlockEntityType::CopperGolemStatue) {}
  explicit CopperGolemStatueBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::CopperGolemStatue, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::CopperGolemStatue;
  }

  void createStatue(const CopperGolem &copperGolem);
  std::shared_ptr<CopperGolem> removeStatue(World &world, Pos pos,
                                            const BlockState &state) const;
};

static_assert(!std::is_polymorphic_v<SignBlockEntity>);
static_assert(!std::is_polymorphic_v<BannerBlockEntity>);
static_assert(!std::is_polymorphic_v<SkullBlockEntity>);
static_assert(!std::is_polymorphic_v<BedBlockEntity>);
static_assert(!std::is_polymorphic_v<CampfireBlockEntity>);
static_assert(!std::is_polymorphic_v<BeehiveBlockEntity>);
static_assert(!std::is_polymorphic_v<LecternBlockEntity>);
static_assert(!std::is_polymorphic_v<JukeboxBlockEntity>);
static_assert(!std::is_polymorphic_v<DecoratedPotBlockEntity>);
static_assert(!std::is_polymorphic_v<ChiseledBookShelfBlockEntity>);
static_assert(!std::is_polymorphic_v<ShelfBlockEntity>);
static_assert(!std::is_polymorphic_v<BrushableBlockEntity>);
// ---------------------------------------------------------------------------
// 14. BellBlockEntity（`BellBlockEntity.java`）
// 原版没有 saveAdditional/loadAdditional 覆写；状态均为运行期摇铃/共鸣计时。
// ---------------------------------------------------------------------------
struct BellBlockEntity final : BlockEntity {
  BellBlockEntity() : BlockEntity(BlockEntityType::Bell) {}
  explicit BellBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Bell, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Bell;
  }

  int ticks = 0;
  bool shaking = false;
  Direction clickDirection = Direction::North;
  bool resonating = false;
  int resonationTicks = 0;
  std::int64_t lastRingTimestamp = 0;
  std::vector<int> nearbyEntityIds;
  bool nearbyEntitiesPopulated = false;

  void onHit(World &world, Pos pos, const BlockState &state, Direction dir);
};

// ---------------------------------------------------------------------------
// 15. EnderChestBlockEntity（`EnderChestBlockEntity.java`）
// 原版没有 saveAdditional/loadAdditional 覆写；物品存放在玩家实体上。
// ---------------------------------------------------------------------------
struct EnderChestBlockEntity final : BlockEntity {
  EnderChestBlockEntity() : BlockEntity(BlockEntityType::EnderChest) {}
  explicit EnderChestBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::EnderChest, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::EnderChest;
  }

  int openCount = 0;
  bool lidShouldBeOpen = false;
};

// ---------------------------------------------------------------------------
// 16. EndGatewayBlockEntity（`TheEndGatewayBlockEntity.java`）
// 持久化 Age / exit_portal / ExactTeleport，并在服务端刻内推进 age 与 teleportCooldown。
// ---------------------------------------------------------------------------
struct EndGatewayBlockEntity final : BlockEntity {
  static constexpr std::int64_t kSpawnTime = 200;
  static constexpr int kCooldownTime = 40;
  static constexpr std::int64_t kAttentionInterval = 2400;
  static constexpr int kEventCooldown = 1;
  static constexpr int kGatewayHeightAboveSurface = 10;

  EndGatewayBlockEntity() : BlockEntity(BlockEntityType::EndGateway) {}
  explicit EndGatewayBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::EndGateway, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::EndGateway;
  }

  std::int64_t age = 0;
  int teleportCooldown = 0;
  std::optional<Pos> exitPortal;
  bool exactTeleport = false;

  bool isSpawning() const noexcept { return age < kSpawnTime; }
  bool isCoolingDown() const noexcept { return teleportCooldown > 0; }
  void setExitPosition(Pos exactPosition, bool exact) noexcept {
    exactTeleport = exact;
    exitPortal = exactPosition;
  }
  static void triggerCooldown(World &world, Pos pos, const BlockState &state,
                              EndGatewayBlockEntity &gateway);
};

static_assert(!std::is_polymorphic_v<CopperGolemStatueBlockEntity>);
static_assert(!std::is_polymorphic_v<BellBlockEntity>);
static_assert(!std::is_polymorphic_v<EnderChestBlockEntity>);
static_assert(!std::is_polymorphic_v<EndGatewayBlockEntity>);

// ---------------------------------------------------------------------------
// 17. DaylightDetectorBlockEntity（`DaylightDetectorBlockEntity.java`）
// Java 侧是一个**完全空**的 BlockEntity：没有 saveAdditional/loadAdditional，
// 也没有 getUpdatePacket/getUpdateTag。光强是方块状态 `POWER`，由
// `DaylightDetectorBlock.tickEntity`（每 20 刻）与 `useWithoutItem` 重算。
// 结构体因此不持有任何持久成员，只作为"放置即存在"的锚点。
// ---------------------------------------------------------------------------
struct DaylightDetectorBlockEntity final : BlockEntity {
  DaylightDetectorBlockEntity()
      : BlockEntity(BlockEntityType::DaylightDetector) {}
  explicit DaylightDetectorBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::DaylightDetector, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::DaylightDetector;
  }
};

// ---------------------------------------------------------------------------
// 18. EnchantingTableBlockEntity（`EnchantingTableBlockEntity.java`）
// 只持久化 `CustomName`（`storeNullable`，Component；缺省时**不写**该键）。
// `time/flip/oFlip/flipT/flipA/open/oOpen/rot/oRot/tRot` 是客户端书本动画状态，
// 服务端不落盘也不刻（`getTicker` 只在 `level.isClientSide()` 时返回）。
// ---------------------------------------------------------------------------
struct EnchantingTableBlockEntity final : BlockEntity {
  EnchantingTableBlockEntity()
      : BlockEntity(BlockEntityType::EnchantingTable) {}
  explicit EnchantingTableBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::EnchantingTable, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::EnchantingTable;
  }

  // 对应 `EnchantingTableBlockEntity.name`：Component 按原始 Tag 保存。
  std::optional<nbt::Tag> customName;

  // `EnchantingTableBlockEntity.DEFAULT_NAME` = `Component.translatable("container.enchant")`.
  static constexpr std::string_view kDefaultNameKey = "container.enchant";

  // 对应 `getCustomName()`：没有自定义名时返回 nullptr。
  const nbt::Tag *getCustomName() const {
    return customName ? &*customName : nullptr;
  }
  // 对应 `setCustomName(Component)`：传 nullptr 即清除。
  void setCustomName(std::optional<nbt::Tag> name) {
    customName = std::move(name);
  }
  // 对应 `getName()` 的"有名字"分支判断：只有非空 Component 才算设置了自定义名。
  bool hasCustomName() const;
};

// ---------------------------------------------------------------------------
// 18b. BeaconBlockEntity（`BeaconBlockEntity.java`）
//
// 持久化严格对照 26.1 `saveAdditional`：`primary_effect` / `secondary_effect`
//（仅当效果非空时写成资源位置字符串）、`Levels`（**总是**写出）、`CustomName`
//（storeNullable）、`lock`（`LockCode.addToTag`，即 `lock` 键，只在有锁时写出）。
// 26.1 的 `loadAdditional` **不读回** `Levels`（与原版桩一致：等级由每 80 刻的
// `updateBase` 重新计算），所以读入后 levels 保持 0；这样做的好处是
//「空状态 save -> load -> save」逐字节恒等。
//
// `beamSections/checkingBeamSections/lastCheckY` 是运行时状态，不进 NBT。
// 原版 `BEACON_EFFECTS` 的四层效果池是本类型唯一的合法效果集合
//（speed/haste、resistance/jump_boost、strength、regeneration）。
// ---------------------------------------------------------------------------
struct BeaconBeamSection {
  int color = 0xFFFFFF;
  int height = 0;
};

struct BeaconBlockEntity final : BlockEntity {
  static constexpr int kMaxLevels = 4;
  static constexpr int kDataLevels = 0;
  static constexpr int kDataPrimary = 1;
  static constexpr int kDataSecondary = 2;
  static constexpr int kDataCount = 3;
  static constexpr int kBlocksCheckPerTick = 10;
  static constexpr int kAmbientIntervalTicks = 80;
  // `Component.translatable("container.beacon")`
  static constexpr std::string_view kDefaultNameKey = "container.beacon";
  // `BeaconBlockEntity.BEACON_EFFECTS` 展平后的 `VALID_EFFECTS`。
  static constexpr std::array<MobEffectId, 6> kValidEffects{
      MobEffectId::Speed,      MobEffectId::Haste,
      MobEffectId::Resistance, MobEffectId::JumpBoost,
      MobEffectId::Strength,   MobEffectId::Regeneration};

  BeaconBlockEntity() : BlockEntity(BlockEntityType::Beacon) {}
  explicit BeaconBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Beacon, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Beacon;
  }

  // 对应 `BeaconBlockEntity.filterEffect`。
  static bool isValidEffect(MobEffectId id) noexcept {
    for (MobEffectId e : kValidEffects)
      if (e == id)
        return true;
    return false;
  }
  // 对应 `BeaconMenu.encodeEffect` / `decodeEffect`（注册表 ID + 1）。
  static int encodeEffect(std::optional<MobEffectId> effect) noexcept {
    return effect ? mobEffectRegistryId(*effect) + 1 : 0;
  }
  static std::optional<MobEffectId> decodeEffect(int id) noexcept {
    return id == 0 ? std::nullopt : mobEffectByRegistryId(id - 1);
  }

  // 对应 `ContainerData.get`。
  int dataValue(int id) const noexcept {
    switch (id) {
    case kDataLevels:
      return levels;
    case kDataPrimary:
      return encodeEffect(primaryPower);
    case kDataSecondary:
      return encodeEffect(secondaryPower);
    default:
      return 0;
    }
  }
  // 对应 `ContainerData.set`：效果先经 filterEffect，data 1 在非客户端且已有光柱时
  // 播放 `BEACON_POWER_SELECT`。
  bool setDataValue(int id, int value, World *world = nullptr);

  std::optional<MobEffectId> primaryPower;
  std::optional<MobEffectId> secondaryPower;
  int levels = 0;

  // `name` / `lockKey`：Component / LockCode 按原始 Tag 保存。
  std::optional<nbt::Tag> customName;
  std::optional<nbt::Tag> lockKey;

  // 运行时：当前光柱分段与增量检测状态。
  std::vector<BeaconBeamSection> beamSections;
  std::vector<BeaconBeamSection> checkingBeamSections;
  int lastCheckY = 0;
  bool checkInitialized = false;

  bool hasBeam() const noexcept {
    return levels != 0 && !beamSections.empty();
  }
  bool isLocked() const noexcept {
    return lockKey.has_value() && !lockKey->isEnd();
  }
  bool canUnlock(const ItemStack &held) const;
  const nbt::Tag *getCustomName() const {
    return customName ? &*customName : nullptr;
  }
  void setCustomName(std::optional<nbt::Tag> name) {
    customName = std::move(name);
  }
  bool hasCustomName() const;
};

static_assert(!std::is_polymorphic_v<BeaconBlockEntity>);

// ---------------------------------------------------------------------------
// 19. EndPortalBlockEntity（`TheEndPortalBlockEntity.java`）
// 没有 saveAdditional/loadAdditional；唯一的行为是 `shouldRenderFace`。
// ---------------------------------------------------------------------------
struct EndPortalBlockEntity final : BlockEntity {
  EndPortalBlockEntity() : BlockEntity(BlockEntityType::EndPortal) {}
  explicit EndPortalBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::EndPortal, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::EndPortal;
  }

  // 对应 `TheEndPortalBlockEntity.shouldRenderFace`：
  // `direction.getAxis() == Axis.Y`（即 Up / Down 两面）。
  static constexpr bool shouldRenderFace(Direction face) noexcept {
    return face == Direction::Up || face == Direction::Down;
  }
};

// ---------------------------------------------------------------------------
// 20. SpawnerBlockEntity（`SpawnerBlockEntity.java` + `net/minecraft/world/level/BaseSpawner.java`）
//
// 持久化字段完全对应 `BaseSpawner.save/load`：7 个按 TAG_Short 写出的整数
//（Delay / MinSpawnDelay / MaxSpawnDelay / SpawnCount / MaxNearbyEntities /
// RequiredPlayerRange / SpawnRange）+ `SpawnData`（storeNullable）+ `SpawnPotentials`
//（LIST_CODEC）。
//
// 与原版的**唯一**编码差异（有意为之、见任务书）：`SpawnPotentials` 只在
// "读入时存在且非空" 时写回。原版 load 在缺少该键时会用
// `WeightedList.of(nextSpawnData)` 补一个默认列表并立刻写出，这会让
// 「空状态 save -> load -> save」不再逐字节恒等；TuffMC 选择不凭空造出该键，
// 保证 `testEveryTypeRoundTripsEmptyState` 的确定性往返。
// `nextSpawnData`（运行时"下一个要生成的 SpawnData"）由 `spawnData` 承担：
// `delay()` 命中 `SpawnPotentials` 时会把选中的 `data` 换成新的 `spawnData`，
// 与 `BaseSpawner.delay` 的 `setNextSpawnData` 等价。
// ---------------------------------------------------------------------------
struct SpawnerBlockEntity final : BlockEntity {
  static constexpr std::int32_t kDefaultSpawnDelay = 20;
  static constexpr std::int32_t kDefaultMinSpawnDelay = 200;
  static constexpr std::int32_t kDefaultMaxSpawnDelay = 800;
  static constexpr std::int32_t kDefaultSpawnCount = 4;
  static constexpr std::int32_t kDefaultMaxNearbyEntities = 6;
  static constexpr std::int32_t kDefaultRequiredPlayerRange = 16;
  static constexpr std::int32_t kDefaultSpawnRange = 4;
  // `BaseSpawner.EVENT_SPAWN`：delay() 广播的 BlockEvent id。
  static constexpr int kEventSpawn = 1;

  SpawnerBlockEntity() : BlockEntity(BlockEntityType::MobSpawner) {}
  explicit SpawnerBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::MobSpawner, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::MobSpawner;
  }

  // 对齐 `BaseSpawner.java:43-56`：运行期 7 个配置/计时字段均为 32 位 `int`，
  // 仅在 NBT 写盘（与 `Delay` 读盘）边界按 `TAG_Short` 窄化。
  std::int32_t spawnDelay = kDefaultSpawnDelay;
  std::int32_t minSpawnDelay = kDefaultMinSpawnDelay;
  std::int32_t maxSpawnDelay = kDefaultMaxSpawnDelay;
  std::int32_t spawnCount = kDefaultSpawnCount;
  std::int32_t maxNearbyEntities = kDefaultMaxNearbyEntities;
  std::int32_t requiredPlayerRange = kDefaultRequiredPlayerRange;
  std::int32_t spawnRange = kDefaultSpawnRange;

  // `SpawnData`：`{entity: {id: ...}, custom_spawn_rules: {...}, equipment: {...}}`。
  // 按原始 Tag 保存，未建模的子标签同样无损往返。
  std::optional<nbt::Tag> spawnData;
  // `SpawnPotentials`：`[{weight: <int>, data: <SpawnData>}]`。
  std::optional<nbt::Tag> spawnPotentials;

  // 对应 `SpawnerBlockEntity.setEntityId` / `BaseSpawner.setEntityId`：
  // 写入 `SpawnData.entity.id`，其余 SpawnData 子键保持不变。
  void setEntityId(std::string_view entityId);
  // 对应 `BaseSpawner` 里反复读取的 `nextSpawnData.getEntityToSpawn().getString("id")`。
  std::string entityId() const;
  // 对应 `spawnPotentials` 的 `WeightedList.isEmpty()`。
  bool spawnPotentialsEmpty() const;
};

// ---------------------------------------------------------------------------
// 21. CreakingHeartBlockEntity（`CreakingHeartBlockEntity.java`）
//
// 持久化只有一个键：`creaking`（可选 UUID，按 `UUIDUtil.CODEC` 写成 4 个
// int32 的 TAG_Int_Array）。空状态**不写**该键，保证「空状态 save -> load -> save」
// 逐字节恒等（`testEveryTypeRoundTripsEmptyState`）。
// 其余成员（ticksExisted / ticker / emitter / emitterTarget / outputSignal /
// hurtCooldown）都是运行时状态，与原版一样不落盘。
// ---------------------------------------------------------------------------
struct CreakingHeartBlockEntity final : BlockEntity {
  static constexpr int kPlayerDetectionRange = 32;
  static constexpr int kCreakingRoamingRadius = 32;
  static constexpr int kDistanceCreakingTooFar = 34;
  static constexpr int kSpawnRangeXZ = 16;
  static constexpr int kSpawnRangeY = 8;
  static constexpr int kAttemptsPerSpawn = 5;
  static constexpr int kUpdateTicks = 20;
  static constexpr int kUpdateTicksVariance = 5;
  static constexpr int kHurtCallTotalTicks = 100;
  static constexpr int kNumberHurtCalls = 10;
  static constexpr int kHurtCallInterval = 10;
  static constexpr int kMaxDepth = 2;
  static constexpr int kMaxCount = 64;
  static constexpr int kTicksGracePeriod = 30;

  CreakingHeartBlockEntity() : BlockEntity(BlockEntityType::CreakingHeart) {}
  explicit CreakingHeartBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::CreakingHeart, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::CreakingHeart;
  }

  // 对应 Java 的 `Either<Creaking, UUID> creakingInfo`：本仓库只在 BE 里保存
  // UUID，活体 Creaking 通过 `World::entities` 按 UUID 解析。
  std::optional<std::array<std::int32_t, 4>> creakingUuid;
  int ticksExisted = 0;
  int ticker = 0;
  int emitter = 0;
  int outputSignal = 0;
  int hurtCooldown = 0;
  std::optional<Vec3> emitterTarget;

  // 对应 `CreakingHeartBlock.hasRequiredLogs`：沿 `axis` 正负两侧的邻居都必须是
  // `#minecraft:pale_oak_logs` 且 `axis` 属性一致。
  bool hasRequiredLogs(const World &world, Pos pos,
                       const BlockState &state) const;
  // 对应 26.1 `EnvironmentAttributes.CREAKING_ACTIVE`：自然地表维度夜间
  //（12600 <= dayTime % 24000 < 23401）。
  bool isCreakingActive(const World &world) const;
  // 按 UUID 找活体守护者；找不到且超过 30 刻宽限期则清空绑定。
  Creaking *liveProtector(World &world);
  // 对应 `computeAnalogOutputSignal`。
  int computeAnalogOutputSignal(World &world);
  // 对应 `CreakingHeartBlockEntity.removeProtector(@Nullable DamageSource)`。
  void removeProtector(World &world, const DamageSource *damageSource = nullptr);
};

// ---------------------------------------------------------------------------
// 22. ConduitBlockEntity（`ConduitBlockEntity.java`）
//
// 持久化只有一个键：`Target`（可选 UUID，按 `UUIDUtil.CODEC` 写成 4 个 int32
// 的 TAG_Int_Array）。空状态**不写**该键，保证「空状态 save -> load -> save」
// 逐字节恒等（`testEveryTypeRoundTripsEmptyState`）。
// 其余成员（tickCount / isActive / isHunting / effectBlocks /
// nextAmbientSoundActivation）都是运行时状态，与原版一样不落盘。
// `getUpdateTag` = `saveCustomOnly`，因此客户端同步标签里只有 `Target`。
// ---------------------------------------------------------------------------
struct ConduitBlockEntity final : BlockEntity {
  // `ConduitBlockEntity.java` 常量：MIN_ACTIVE_SIZE / MIN_KILL_SIZE / KILL_RANGE /
  // EFFECT_DURATION / BLOCK_REFRESH_RATE。
  static constexpr int kMinActiveSize = 16;
  static constexpr int kMinKillSize = 42;
  static constexpr int kKillRange = 8;
  static constexpr int kEffectDuration = 260;
  static constexpr int kBlockRefreshRate = 2;
  static constexpr int kEffectRangeStep = 7;
  static constexpr int kEffectRangeUnit = 16;

  ConduitBlockEntity() : BlockEntity(BlockEntityType::Conduit) {}
  explicit ConduitBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Conduit, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Conduit;
  }

  int tickCount = 0;
  bool isActive = false;
  bool isHunting = false;
  std::vector<Pos> effectBlocks;
  std::optional<std::array<std::int32_t, 4>> targetUuid;
  std::int64_t nextAmbientSoundActivation = 0;
};

// ---------------------------------------------------------------------------
// 23. TrialSpawnerBlockEntity（`TrialSpawnerBlockEntity.java` + trialspawner 包）
//
// 持久化字段严格对应 `TrialSpawnerStateData.Packed.MAP_CODEC`（7 键）与
// `TrialSpawner.FullConfig.MAP_CODEC`（4 键），共 11 个。Java 的
// `optionalFieldOf(name, default)` 在编码时会省略"等于缺省值"的字段，因此这里
// 同样只在非缺省时写出：`cooldown_ends_at==0`、`next_mob_spawns_at==0`、
// `total_mobs_spawned==0`、`target_cooldown_length==36000`、
// `required_player_range==14`、空玩家/生物集合、缺失的 `spawn_data` /
// `ejecting_loot_table` / `*_config` 都不写键。空状态因此与
// `{id,x,y,z}` 逐字节恒等。
//
// `normal_config` / `ominous_config` 在 26.1 是 registry holder：NBT 里既可能是
// 资源位置字符串（引用数据包注册的配置），也可能是内联 compound。这里保留原始
// Tag 用于无损回写，另外解析出运行期 `TrialSpawnerConfig` 供 FSM 使用。
// ---------------------------------------------------------------------------
enum class TrialSpawnerState : std::uint8_t {
  Inactive = 0,
  WaitingForPlayers = 1,
  Active = 2,
  WaitingForRewardEjection = 3,
  EjectingReward = 4,
  Cooldown = 5,
};

std::string_view trialSpawnerStateName(TrialSpawnerState state) noexcept;
TrialSpawnerState trialSpawnerStateFromName(std::string_view name) noexcept;
// 从方块状态 `trial_spawner_state` 读取；缺失属性时按 Java 的 INACTIVE 兜底。
TrialSpawnerState trialSpawnerStateOf(const BlockState &state) noexcept;

// 对应 `TrialSpawnerConfig`（26.1 record + Builder 缺省值）。
struct TrialSpawnerConfig {
  struct LootEntry {
    std::string id;
    int weight = 1;
  };

  static constexpr int kDefaultSpawnRange = 4;
  static constexpr float kDefaultTotalMobs = 6.0f;
  static constexpr float kDefaultSimultaneousMobs = 2.0f;
  static constexpr float kDefaultTotalMobsAddedPerPlayer = 2.0f;
  static constexpr float kDefaultSimultaneousMobsAddedPerPlayer = 1.0f;
  static constexpr int kDefaultTicksBetweenSpawn = 40;
  static constexpr std::int64_t kTicksBetweenItemSpawners = 160;

  int spawnRange = kDefaultSpawnRange;
  float totalMobs = kDefaultTotalMobs;
  float simultaneousMobs = kDefaultSimultaneousMobs;
  float totalMobsAddedPerPlayer = kDefaultTotalMobsAddedPerPlayer;
  float simultaneousMobsAddedPerPlayer =
      kDefaultSimultaneousMobsAddedPerPlayer;
  int ticksBetweenSpawn = kDefaultTicksBetweenSpawn;
  // `spawn_potentials`：`[{weight, data: SpawnData}]` 原样保留（可选）。
  std::optional<nbt::Tag> spawnPotentials;
  // `loot_tables_to_eject`：加权战利品表 ID 列表。
  std::vector<LootEntry> lootTablesToEject;
  std::string itemsToDropWhenOminous =
      "minecraft:spawners/trial_chamber/items_to_drop_when_ominous";

  // `TrialSpawnerConfig.DEFAULT`（normal 与缺省 ominous 均使用常规默认战利品表；
  // 仅显式指定或预设 ominous 配置覆盖为 ominous 战利品表）。
  static TrialSpawnerConfig defaults(bool ominous);
  // 从内联 compound 解析（缺失键用 Java 缺省值）；字符串/空 Tag 返回 defaults。
  static TrialSpawnerConfig fromTag(const nbt::Tag &tag, bool ominous);

  int calculateTargetTotalMobs(int additionalPlayers) const;
  int calculateTargetSimultaneousMobs(int additionalPlayers) const;
  // 规范化编码（字段顺序与 `TrialSpawnerConfig.DIRECT_CODEC` 一致）。
  nbt::Tag toTag() const;
  bool operator==(const TrialSpawnerConfig &other) const;
};

struct TrialSpawnerBlockEntity final : BlockEntity {
  static constexpr int kDetectPlayerSpawnBuffer = 40;
  static constexpr int kDefaultTargetCooldownLength = 36000;
  static constexpr int kDefaultPlayerScanRange = 14;
  static constexpr int kMaxMobTrackingDistance = 47;
  static constexpr int kPlayerScanInterval = 20;
  static constexpr int kTrialOmenPerBadOmenLevel = 18000;
  static constexpr int kDelayBeforeEjectAfterKillingLastMob = 40;
  // 26.1 `TrialSpawnerState.TIME_BETWEEN_EACH_EJECTION = Mth.floor(30.0F)`。
  static constexpr int kTimeBetweenEachEjection = 30;

  struct DispensingItemEntry {
    ItemStack item;
    int weight = 1;
  };

  TrialSpawnerBlockEntity() : BlockEntity(BlockEntityType::TrialSpawner) {}
  explicit TrialSpawnerBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::TrialSpawner, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::TrialSpawner;
  }

  // `TrialSpawnerStateData` 的 7 个持久字段。
  std::vector<std::array<std::int32_t, 4>> registeredPlayers;
  std::vector<std::array<std::int32_t, 4>> currentMobs;
  std::int64_t cooldownEndsAt = 0;
  std::int64_t nextMobSpawnsAt = 0;
  int totalMobsSpawned = 0;
  std::optional<nbt::Tag> spawnData;
  std::optional<std::string> ejectingLootTable;

  // `TrialSpawner.FullConfig` 的 4 个持久字段（两份配置 + 两个 int）。
  std::optional<nbt::Tag> normalConfigTag;
  std::optional<nbt::Tag> ominousConfigTag;
  TrialSpawnerConfig normalConfig = TrialSpawnerConfig::defaults(false);
  TrialSpawnerConfig ominousConfig = TrialSpawnerConfig::defaults(true);
  int targetCooldownLength = kDefaultTargetCooldownLength;
  int requiredPlayerRange = kDefaultPlayerScanRange;

  // 运行时状态（不入 NBT；每刻从方块状态 `ominous` 属性同步）。
  bool ominous = false;
  // 对应 `TrialSpawnerStateData.dispensing`（瞬态缓存，不落盘）。
  bool dispensingLoaded = false;
  std::vector<DispensingItemEntry> dispensing;

  const TrialSpawnerConfig &activeConfig() const {
    return ominous ? ominousConfig : normalConfig;
  }
  // `Spawner.setEntityId`：写入 `spawn_data.entity.id`，其它子键保持不变。
  void setEntityId(std::string_view entityId);
  std::string entityId() const;
  // `TrialSpawner.overrideEntityToSpawn`：重置统计并把两份配置的
  // `spawn_potentials` 都换成单个指定实体。
  void overrideEntityToSpawn(std::string_view entityId);
  bool hasMobToSpawn() const;
};

// ---------------------------------------------------------------------------
// 17. VaultBlockEntity（`VaultBlockEntity.java` + vault 包）
//
// 26.1 的 Vault 由三块持久状态组成（`saveAdditional` 逐条对照）：
//   * `config`（`VaultConfig.CODEC`）：战利品表、激活/失活半径、钥匙物品、展示表覆盖；
//   * `shared_data`（`VaultSharedData.CODEC`）：展示物品、已连接玩家、连接粒子半径；
//   * `server_data`（`VaultServerData.CODEC`）：已奖励玩家（FIFO 上限 128）、
//     状态恢复时刻、待弹射物品、弹射总数。
// `getUpdateTag` **只写 `shared_data`**（`VaultBlockEntity.getUpdateTag`），
// 因此客户端同步绝不泄漏 `server_data`（奖励名单是服务端权威数据）。
// ---------------------------------------------------------------------------
enum class VaultState : std::uint8_t {
  Inactive = 0,
  Active = 1,
  Unlocking = 2,
  Ejecting = 3,
};

// 方块状态属性 `vault_state` 的规范名（`VaultState.getSerializedName`）。
std::string_view vaultStateName(VaultState state) noexcept;
VaultState vaultStateFromName(std::string_view name) noexcept;
// 从方块状态 `vault_state` 读取；缺失属性时按 `INACTIVE` 兜底。
VaultState vaultStateOf(const BlockState &state) noexcept;

using VaultUuid = std::array<std::int32_t, 4>;

// 对应 `VaultConfig`（26.1 record 的 5 个持久字段 + 两个未持久化的探测器）。
struct VaultConfig {
  static constexpr std::string_view kDefaultLootTable =
      "minecraft:chests/trial_chambers/reward";
  static constexpr double kDefaultActivationRange = 4.0;
  static constexpr double kDefaultDeactivationRange = 4.5;

  std::string lootTable{std::string(kDefaultLootTable)};
  double activationRange = kDefaultActivationRange;
  double deactivationRange = kDefaultDeactivationRange;
  // `ItemStack.lenientOptionalFieldOf("key_item")`：缺省 `minecraft:trial_key`。
  ItemStack keyItem{&Items::TRIAL_KEY, 1};
  std::optional<std::string> overrideLootTableToDisplay;

  // `VaultConfig.DEFAULT`。空 vault 的 config 与它相等时整块省略，保证空状态往返恒等。
  static VaultConfig defaults();
  static VaultConfig fromTag(const nbt::Tag &tag);
  // 规范化编码（字段顺序与 `VaultConfig.CODEC` 一致）。
  nbt::Tag toTag() const;
  bool operator==(const VaultConfig &other) const;
};

// 对应 `VaultSharedData`。
struct VaultSharedData {
  static constexpr double kDefaultConnectedParticlesRange = 4.5;

  ItemStack displayItem;
  // `UUIDUtil.CODEC_LINKED_SET`：保持插入顺序（`ObjectLinkedOpenHashSet`）。
  std::vector<VaultUuid> connectedPlayers;
  double connectedParticlesRange = kDefaultConnectedParticlesRange;

  static VaultSharedData fromTag(const nbt::Tag &tag);
  nbt::Tag toTag() const;
  bool isDefault() const;
  bool hasDisplayItem() const { return !displayItem.empty(); }
  bool hasConnectedPlayers() const { return !connectedPlayers.empty(); }
};

// 对应 `VaultServerData`。
struct VaultServerData {
  static constexpr int kMaxRewardPlayers = 128;

  std::vector<VaultUuid> rewardedPlayers;
  std::int64_t stateUpdatingResumesAt = 0;
  std::vector<ItemStack> itemsToEject;
  int totalEjectionsNeeded = 0;
  // transient（不落盘）：失败音效节流时间戳与脏标记。
  std::int64_t lastInsertFailTimestamp = 0;
  bool isDirty = false;

  static VaultServerData fromTag(const nbt::Tag &tag);
  nbt::Tag toTag() const;
  bool isDefault() const;
  bool hasRewardedPlayer(const VaultUuid &uuid) const;
  // `addToRewardedPlayers`：FIFO 上限 128，超出时淘汰最早奖励的玩家。
  void addToRewardedPlayer(const VaultUuid &uuid);
  void setItemsToEject(std::vector<ItemStack> items);
  ItemStack nextItemToEject() const;
  ItemStack popNextItemToEject();
  void markEjectionFinished() {
    totalEjectionsNeeded = 0;
    isDirty = true;
  }
  // `ejectionProgress()`：`1 - inverseLerp(remaining, 1, total)`。
  float ejectionProgress() const;
};

struct VaultBlockEntity final : BlockEntity {
  // 对齐 `VaultBlockEntity.Server.UNLOCKING_DELAY_TICKS`（14）与
  // `VaultState.DELAY_BEFORE_FIRST_EJECTION_TICKS` / `DELAY_BETWEEN_EJECTIONS_TICKS`（20）。
  static constexpr int kUnlockingDelayTicks = 14;
  static constexpr int kDelayBeforeFirstEjectionTicks = 20;
  static constexpr int kDelayBetweenEjectionsTicks = 20;
  static constexpr int kUpdateConnectedPlayersTickRate = 20;

  VaultBlockEntity() : BlockEntity(BlockEntityType::Vault) {}
  explicit VaultBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Vault, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Vault;
  }

  VaultConfig config = VaultConfig::defaults();
  VaultSharedData sharedData;
  VaultServerData serverData;

  const VaultConfig &getConfig() const { return config; }
  void setConfig(const VaultConfig &value) { config = value; }
  VaultSharedData &getSharedData() { return sharedData; }
  const VaultSharedData &getSharedData() const { return sharedData; }
  VaultServerData &getServerData() { return serverData; }
  const VaultServerData &getServerData() const { return serverData; }

  // 26.1 的 `config.keyItem()` 缺省是 `trial_key`；ominous vault 用
  // `ominous_trial_key` 作为同义缺省钥匙（见实现处说明）。
  ItemStack effectiveKeyItem(bool ominous) const;
};

// ---------------------------------------------------------------------------
// 24. StructureBlockEntity（`StructureBlockEntity.java` + `StructureBlock.java`）
//
// 源码对照要点：
//  * 19 个持久化字段全部无条件写出（`saveAdditional` 没有 storeNullable 分支）。
//    `mode` 在 NBT 里用 LEGACY_CODEC（枚举名，大写），方块状态属性则用小写值。
//  * `loadAdditional` 的缺省 mode 是 DATA；方块默认状态是 LOAD。构造函数跟随方块
//    状态的 mode，所以由 `StructureBlock` 放置时是 LOAD。
//  * `getUpdateTag` = `saveCustomOnly`，因此本类型参与客户端同步。
//  * Java 的 19 个字段之外的 NBT 仍由 `BlockEntity::extraNbt` 原样保留。
// ---------------------------------------------------------------------------
enum class StructureMode : std::uint8_t {
  Save = 0,
  Load = 1,
  Corner = 2,
  Data = 3,
};

enum class StructureMirror : std::uint8_t {
  None = 0,
  LeftRight = 1,
  FrontBack = 2,
};

enum class StructureRotation : std::uint8_t {
  None = 0,
  Clockwise90 = 1,
  Clockwise180 = 2,
  Counterclockwise90 = 3,
};

struct StructureBlockEntity final : BlockEntity {
  static constexpr int kMaxOffsetPerAxis = 48;
  static constexpr int kMaxSizePerAxis = 48;
  static constexpr int kScanCornerBlocksRange = 80;

  StructureBlockEntity() : BlockEntity(BlockEntityType::StructureBlock) {}
  explicit StructureBlockEntity(Pos pos, BlockState cachedState = {});

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::StructureBlock;
  }

  // `structureName == null` 在 Java 里序列化为空串；这里统一用空串表示。
  std::string structureName;
  std::string author;
  std::string metadata;
  Pos structurePos{0, 1, 0};
  Pos structureSize{0, 0, 0};
  StructureMirror mirror = StructureMirror::None;
  StructureRotation rotation = StructureRotation::None;
  StructureMode mode = StructureMode::Data;
  bool ignoreEntities = true;
  bool strict = false;
  bool powered = false;
  bool showAir = false;
  bool showBoundingBox = true;
  float integrity = 1.0F;
  std::int64_t seed = 0;

  // `StructureBlockEntity.detectSize`：扫描半径 80 内同名 CORNER 方块。
  bool detectSize(World &world, Pos pos);
  // `StructureBlockEntity.saveStructure`：写入内存表与（若已配置）磁盘 .nbt。
  bool saveStructure(World &world, Pos pos, bool saveToDisk = true);
  // `StructureBlockEntity.placeStructure` / `loadStructureInfo`。
  bool loadStructure(World &world, Pos pos, bool placeBlocks = true);
  // `StructureBlockEntity.placeStructureIfSameSize`：仅在 LOAD 模式且模板尺寸与
  // 当前 `structureSize` 一致时放置；尺寸不一致时仅更新 size/author 作为准备步骤。
  bool placeStructureIfSameSize(World &world, Pos pos);
  // `StructureBlockEntity.unloadStructure`：从运行时缓存中驱逐当前命名模板。
  void unloadStructure(World &world);
};

static_assert(!std::is_polymorphic_v<StructureBlockEntity>);

// 结构模板路径安全校验与世界磁盘持久化（<worldDir>/generated/<ns>/structures/<path>.nbt）。
std::optional<std::filesystem::path>
resolveStructureNbtPath(const std::filesystem::path &worldDir,
                        std::string_view structureId);
void setStructureStorageRoot(World &world,
                             std::optional<std::filesystem::path> root);
std::optional<std::filesystem::path>
structureStorageRoot(const World &world);

void setJigsawTemplatePoolRoot(World &world,
                               std::optional<std::filesystem::path> root);
std::optional<std::filesystem::path>
jigsawTemplatePoolRoot(const World &world);

void setTrialSpawnerConfigRoot(std::optional<std::filesystem::path> root);
std::optional<TrialSpawnerConfig>
resolveTrialSpawnerConfig(std::string_view configId);

struct StructureSaveOptions {
  std::string name;
  std::string author;
  Pos origin{};
  Pos size{};
  bool ignoreEntities = true;
  bool writeToDisk = true;
  std::vector<BlockRef> ignoreBlocks;
};

struct StructureLoadOptions {
  std::string name;
  Pos origin{};
  StructureMirror mirror = StructureMirror::None;
  StructureRotation rotation = StructureRotation::None;
  bool centeredRotation = false;
  bool ignoreEntities = true;
  bool placeBlocks = true;
  bool knownShape = false;
  bool applyWaterlogging = true;
  float integrity = 1.0F;
  std::int64_t seed = 0;
  int setBlockFlags = 2;
  std::string *outAuthor = nullptr;
  Pos *outSize = nullptr;
};

bool saveWorldStructureTemplate(World &world,
                                const StructureSaveOptions &opts);
bool loadWorldStructureTemplate(World &world,
                                const StructureLoadOptions &opts);

// ---------------------------------------------------------------------------
// 24b. JigsawBlockEntity（`JigsawBlockEntity.java` + `JigsawBlock.java`）
//
// `saveAdditional` **无条件**写出 7 个键（不是 storeNullable）：
//   name / target / pool（Identifier / ResourceKey 资源位置字符串）、
//   final_state（字符串）、joint（"rollable" / "aligned"）、
//   placement_priority / selection_priority（Int）。
// `loadAdditional` 的缺省值与 Java 一致：
//   name/target/pool = "minecraft:empty"、final_state = "minecraft:air"、
//   joint = `StructureTemplate.getDefaultJointType(state)`
//     （front 轴水平 -> ALIGNED，否则 ROLLABLE）、两个 priority = 0。
// `getUpdatePacket` + `getUpdateTag = saveCustomOnly`，因此 buildUpdateTag 复用
// saveAdditional，描述表标记 ClientSynced。
// ---------------------------------------------------------------------------
enum class JigsawJointType : std::uint8_t { Rollable = 0, Aligned = 1 };

std::string_view jigsawJointTypeName(JigsawJointType type) noexcept;
JigsawJointType jigsawJointTypeFromName(
    std::string_view name,
    JigsawJointType fallback = JigsawJointType::Rollable) noexcept;

// 解析 `final_state` 字符串（"minecraft:stone" 或
// "minecraft:oak_stairs[facing=north,half=top]"）。未注册的方块名回退
// `minecraft:air`（结构模板加载的宽松策略）。
BlockState blockStateFromString(std::string_view text);

struct JigsawBlockEntity final : BlockEntity {
  static constexpr std::string_view kEmptyId = "minecraft:empty";
  static constexpr std::string_view kDefaultFinalState = "minecraft:air";

  JigsawBlockEntity() : BlockEntity(BlockEntityType::Jigsaw) {}
  explicit JigsawBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Jigsaw, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Jigsaw;
  }

  std::string name{std::string(kEmptyId)};
  std::string target{std::string(kEmptyId)};
  std::string pool{std::string(kEmptyId)};
  std::string finalState{std::string(kDefaultFinalState)};
  JigsawJointType joint = JigsawJointType::Rollable;
  int placementPriority = 0;
  int selectionPriority = 0;

  // 对应 `JigsawBlock.getFrontFacing(state)`：orientation 字符串 "..._..." 的前半段。
  // 非 jigsaw 状态（测试里的 airState）没有 orientation 属性时回退 North。
  static Direction frontFacing(const BlockState &state) noexcept;
  // 对应 `StructureTemplate.getDefaultJointType(state)`。
  static JigsawJointType defaultJointType(const BlockState &state) noexcept;

  // 对应 `JigsawBlockEntity.generate(ServerLevel, levels, keepJigsaws)`。
  bool generate(World &world, Pos pos, int levels, bool keepJigsaws);
};

static_assert(!std::is_polymorphic_v<JigsawBlockEntity>);

// ---------------------------------------------------------------------------
// 25. CommandBlockEntity（`CommandBlockEntity.java` + `BaseCommandBlock.java`）
//
// 源码对照要点：
//  * `CommandBlockEntity.Mode` 的枚举顺序固定为 SEQUENCE/AUTO/REDSTONE，分别对应
//    链式 / 循环 / 脉冲。`AUTO` 不是"自动"，而是循环命令方块。
//  * `saveAdditional` 先写 `BaseCommandBlock.save` 的键，再写 powered/conditionMet/auto。
//    `CustomName` / `LastOutput` / `LastExecution` 是条件写出。
//  * Java 的 `CommandBlockEntity` **没有**覆写 `getUpdatePacket`/`getUpdateTag`，
//    因此描述表保持 `ClientSynced == false`、`buildUpdateTag == nullptr`。
//  * `powered` / `auto` / `conditionMet` 都不是构造参数，默认 false。
// ---------------------------------------------------------------------------
enum class CommandBlockMode : std::uint8_t {
  Sequence = 0, // 链式（Chain）
  Auto = 1,     // 循环（Repeating）
  Redstone = 2, // 脉冲（Impulse）
};

struct CommandBlockEntity final : BlockEntity {
  CommandBlockEntity() : BlockEntity(BlockEntityType::CommandBlock) {}
  explicit CommandBlockEntity(Pos pos, BlockState cachedState = {})
      : BlockEntity(BlockEntityType::CommandBlock, pos, cachedState) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::CommandBlock;
  }

  // --- BaseCommandBlock ---
  std::string command;
  int successCount = 0;
  std::optional<nbt::Tag> customName; // 原始 Component tag
  bool trackOutput = true;
  std::optional<nbt::Tag> lastOutput; // 原始 Component tag
  bool updateLastExecution = true;
  std::int64_t lastExecution = -1;
  // --- CommandBlockEntity ---
  bool powered = false;
  bool automatic = false; // NBT 键 `auto`
  bool conditionMet = false;

  // 对应 `getMode()`：由方块状态决定链式/循环/脉冲。
  CommandBlockMode mode(const World &world, Pos pos) const;
  // 对应 `isConditional()`：读 `CommandBlock.CONDITIONAL`。
  bool isConditional(const World &world, Pos pos) const;
  // 对应 `markConditionMet()`。
  bool markConditionMet(World &world, Pos pos);
  // 对应 `BaseCommandBlock.performCommand(ServerLevel)`。
  bool performCommand(World &world);
  // 对应 `setAutomatic()`：由 false -> true 且未通电时补排 1 刻（SEQUENCE 除外）。
  void setAutomatic(World &world, Pos pos, bool value);
  // Matches CommandBlockEntity.onModeSwitch() (CommandBlockEntity.java:107-127).
  void onModeSwitch(World &world, Pos pos);
};

static_assert(!std::is_polymorphic_v<DaylightDetectorBlockEntity>);
static_assert(!std::is_polymorphic_v<EnchantingTableBlockEntity>);
static_assert(!std::is_polymorphic_v<BeaconBlockEntity>);
static_assert(!std::is_polymorphic_v<EndPortalBlockEntity>);
static_assert(!std::is_polymorphic_v<SpawnerBlockEntity>);
static_assert(!std::is_polymorphic_v<CreakingHeartBlockEntity>);
static_assert(!std::is_polymorphic_v<ConduitBlockEntity>);
static_assert(!std::is_polymorphic_v<TrialSpawnerBlockEntity>);
static_assert(!std::is_polymorphic_v<VaultBlockEntity>);
static_assert(!std::is_polymorphic_v<CommandBlockEntity>);
static_assert(!std::is_polymorphic_v<StructureBlockEntity>);

// 世界侧强类型访问器（对应原版 `level.getBlockEntity(pos) instanceof X`）。
std::shared_ptr<SignBlockEntity> signEntityAt(const World &world, Pos pos);
std::shared_ptr<BannerBlockEntity> bannerEntityAt(const World &world, Pos pos);
std::shared_ptr<SkullBlockEntity> skullEntityAt(const World &world, Pos pos);
std::shared_ptr<CampfireBlockEntity> campfireEntityAt(const World &world, Pos pos);
std::shared_ptr<BeehiveBlockEntity> beehiveEntityAt(const World &world, Pos pos);
std::shared_ptr<LecternBlockEntity> lecternEntityAt(const World &world, Pos pos);
std::shared_ptr<JukeboxBlockEntity> jukeboxEntityAt(const World &world, Pos pos);
std::shared_ptr<DecoratedPotBlockEntity> decoratedPotEntityAt(const World &world,
                                                             Pos pos);
std::shared_ptr<ChiseledBookShelfBlockEntity>
chiseledBookshelfEntityAt(const World &world, Pos pos);
std::shared_ptr<ShelfBlockEntity> shelfEntityAt(const World &world, Pos pos);
std::shared_ptr<BrushableBlockEntity> brushableEntityAt(const World &world,
                                                       Pos pos);
std::shared_ptr<BellBlockEntity> bellEntityAt(const World &world, Pos pos);
std::shared_ptr<EnderChestBlockEntity> enderChestEntityAt(const World &world,
                                                          Pos pos);
std::shared_ptr<EndGatewayBlockEntity> endGatewayEntityAt(const World &world,
                                                          Pos pos);
std::shared_ptr<DaylightDetectorBlockEntity>
daylightDetectorEntityAt(const World &world, Pos pos);
std::shared_ptr<EnchantingTableBlockEntity>
enchantingTableEntityAt(const World &world, Pos pos);
std::shared_ptr<BeaconBlockEntity> beaconEntityAt(const World &world, Pos pos);
std::shared_ptr<EndPortalBlockEntity> endPortalEntityAt(const World &world,
                                                        Pos pos);
std::shared_ptr<SpawnerBlockEntity> spawnerEntityAt(const World &world, Pos pos);
std::shared_ptr<CreakingHeartBlockEntity>
creakingHeartEntityAt(const World &world, Pos pos);
std::shared_ptr<ConduitBlockEntity> conduitEntityAt(const World &world, Pos pos);
std::shared_ptr<TrialSpawnerBlockEntity>
trialSpawnerEntityAt(const World &world, Pos pos);
std::shared_ptr<VaultBlockEntity> vaultEntityAt(const World &world, Pos pos);
std::shared_ptr<CommandBlockEntity> commandBlockEntityAt(const World &world,
                                                         Pos pos);
std::shared_ptr<StructureBlockEntity> structureBlockEntityAt(const World &world,
                                                             Pos pos);
std::shared_ptr<JigsawBlockEntity> jigsawEntityAt(const World &world, Pos pos);

// 敲响钟（对应 `BellBlock.isProperHit` / `attemptToRing` / `onHit` / `onProjectileHit`）。
bool bellIsProperHit(const BlockState &state, Direction clickedFace,
                     double clickY);
bool bellAttemptToRing(World &world, Pos pos, const BlockState &state,
                       std::optional<Direction> direction,
                       Entity *ringingEntity = nullptr);
bool bellOnHit(World &world, const BlockState &state, const BlockHitResult &hit,
               Entity *player = nullptr, bool requireHitFromCorrectSide = true);
bool bellOnProjectileHit(World &world, const BlockState &state,
                         const BlockHitResult &hit, Projectile &projectile);

// 更新末影箱开启计数并发送 BlockEvent(1, openCount)。
void enderChestUpdateOpenCount(World &world, Pos pos, const BlockState &state,
                               int delta);

// 告示牌编辑权限、正反面朝向、纯文本校验与点击事件执行（SignBlock / SignBlockEntity）。
bool signIsFacingFront(Pos pos, const BlockState &state, Vec3 playerPos);
bool signIsFacingFront(const BlockState &state, float playerYaw);
bool signHasEditableText(const SignBlockEntity &sign, bool isFront,
                         bool filtered = false);
// Matches WallHangingSignBlock.shouldTryToChainAnotherHangingSign + WallHangingSignBlock.useItemOn PASS condition:
// returns true when using a hanging-sign item on a wall hanging sign should bypass empty-hand sign interaction and fall through to placement.
bool wallHangingSignShouldChain(const World &world, Pos pos,
                                const BlockState &state,
                                const Entity *player,
                                const ItemStack &heldItem,
                                Direction clickedFace,
                                bool textFilteringEnabled = false);
bool signCanPlayerEdit(const SignBlockEntity &sign, const Entity *player);
bool signHasClickCommands(const SignBlockEntity &sign, bool isFront,
                          bool filtered = false);
bool signExecuteClickCommandsIfPresent(World &world, SignBlockEntity &sign,
                                       Entity *player, Pos pos, bool isFront,
                                       bool filtered = false);

// 展示架与蜂箱显式手部交互入口（供会话层在副手/主手歧义场景精确传入 `isOffHand`）。
bool shelfUseItemOnHand(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx, bool isOffHand);
bool beehiveUseItemOnHand(World &world, Pos pos, const BlockState &state,
                          const BlockUseContext &ctx, bool isOffHand);

// 讲台书本状态重置与翻页红石 2-tick 脉冲（LecternBlock.resetBookState / signalPageChange）。
bool lecternResetBookState(World &world, Pos pos, const BlockState &state,
                           Entity *sourceEntity = nullptr, bool hasBook = false);
void lecternSignalPageChange(World &world, Pos pos, const BlockState &state);

// 驱动可疑方块计划刻（`BrushableBlock.tick`：执行重置回退与重力下落检查）。
void tickBrushableBlock(World &world, Pos pos);

// 把 Batch 5 的 13 种方块实体的 useItemOn / useWithoutItem 挂到方块行为表。
// 由 `bindInteractionBehaviours()` 在注册期调用（见 interaction_behaviours.cpp）。
void bindStorageBlockInteractions(Block &block);

// 把讲台 / 唱片机 / 雕纹书架 / 饰纹陶罐 / 蜂箱的模拟输出接到方块红石行为表。
// 由 `bindRedstoneBehaviours()` 在注册期调用（见 redstone/signal.cpp）。
void bindStorageAnalogOutput(Block &block);

namespace storage_detail {
void beehiveTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be);
int beehiveAnalogOutput(World &world, Pos pos, const BlockState &state,
                        const BlockEntity &be);
// `DaylightDetectorBlock.tickEntity`：每 20 刻重算 `power`。
void daylightDetectorTickServer(World &world, Pos pos, const BlockState &state,
                                BlockEntity &be);
// `CreakingHeartBlockEntity.serverTick`（含状态迁移、守护者生成/销毁与模拟输出）。
void creakingHeartTickServer(World &world, Pos pos, const BlockState &state,
                             BlockEntity &be);
// `ConduitBlockEntity.serverTick`（含 3x3x3 水体校验、5x5x5 框架、效果与狩猎）。
void conduitTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be);
// `CreakingHeartBlockEntity.preRemoveSideEffects`：拆除绑定的 Creaking。
void creakingHeartPreRemove(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be, bool dropItems);
// `CreakingHeartBlockEntity.getAnalogOutputSignal`。
int creakingHeartAnalogOutput(World &world, Pos pos, const BlockState &state,
                              const BlockEntity &be);
// `CreakingHeartBlockEntity.creakingHurt`：树脂脉冲与 `spreadResin`。
void creakingHeartHurt(World &world, Pos pos, CreakingHeartBlockEntity &heart);
} // namespace storage_detail

// 对应 `DaylightDetectorBlock.updateSignalStrength(state, level, pos)`：
// 由时间/天空光/天气/INVERTED 计算目标 power，变化时 `setBlock(pos, state, 3)`。
// 公开出来是因为 `useWithoutItem` 与 ticker 共用同一段逻辑（原版即如此）。
void daylightDetectorUpdateSignalStrength(World &world, Pos pos,
                                          const BlockState &state);
void unpackDecoratedPotLoot(World &world, Pos pos,
                            DecoratedPotBlockEntity &pot);

} // namespace tuff
