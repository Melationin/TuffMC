#pragma once
/// @file command_arguments.hpp
/// @brief 原版 26.1 Brigadier 参数类型、SNBT 解析器、方块/物品谓词与实体选择器。

#include "tuff/commands/string_reader.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/property.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/level_effects.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace tuff {
class BlockEntity;
class Entity;
class Item;
class ServerPlayer;
class World;
} // namespace tuff

namespace tuff::command {

struct Context;
struct Source;

/// 单个相对/绝对坐标分量（对应 `WorldCoordinate`）。
struct RelativeCoord {
  double value = 0.0;
  bool relative = false;

  double resolve(double origin) const noexcept {
    return relative ? (origin + value) : value;
  }
  bool operator==(const RelativeCoord &) const = default;
};

/// 三维坐标参数（支持绝对坐标、`~` 相对坐标与 `^` 局部朝向坐标）。
struct Coordinates {
  bool local = false;
  RelativeCoord x;
  RelativeCoord y;
  RelativeCoord z;

  Vec3 resolve(const Source &src) const;
  Pos resolveBlockPos(const Source &src) const;
  bool operator==(const Coordinates &) const = default;
};

/// 二维朝向旋转参数（`yRot xRot`，对应 `RotationArgument`）。
struct RotationCoord {
  RelativeCoord yRot;
  RelativeCoord xRot;

  /// 返回 `{yaw, pitch}`（单位：度）。
  std::pair<float, float> resolve(const Source &src) const;
  bool operator==(const RotationCoord &) const = default;
};

/// 闭区间或半开数值范围（`5`、`5..`、`..5`、`1..5`，对应 `MinMaxBounds`）。
struct NumberRange {
  std::optional<double> min;
  std::optional<double> max;
  bool isInt = false;

  bool matches(double v) const noexcept;
  bool matchesSqr(double vSqr) const noexcept;
  bool isAny() const noexcept { return !min.has_value() && !max.has_value(); }
  bool operator==(const NumberRange &) const = default;
};

/// 坐标轴混洗掩码（`x`/`y`/`z` 位掩码 `0x1`/`0x2`/`0x4`，对应 `SwizzleArgument`）。
struct SwizzleMask {
  std::uint8_t mask = 0;

  static constexpr std::uint8_t kX = 0x1;
  static constexpr std::uint8_t kY = 0x2;
  static constexpr std::uint8_t kZ = 0x4;

  bool hasX() const noexcept { return (mask & kX) != 0; }
  bool hasY() const noexcept { return (mask & kY) != 0; }
  bool hasZ() const noexcept { return (mask & kZ) != 0; }
  bool operator==(const SwizzleMask &) const = default;
};

/// 实体锚点（对应 `EntityAnchorArgument.Anchor`）。
enum class EntityAnchor : std::uint8_t {
  Feet = 0,
  Eyes = 1,
};

/// 游戏模式（对应 `GameModeArgument` / `GameType`）。
enum class GameMode : std::uint8_t {
  Survival = 0,
  Creative = 1,
  Adventure = 2,
  Spectator = 3,
};

using TemplateRotation = tuff::Rotation;
using TemplateMirror = tuff::Mirror;

/// UUID 参数解析结果（保留规范字符串与 4 个大端 int32 字）。
struct UuidValue {
  std::array<std::int32_t, 4> words{};
  std::string canonical;

  bool operator==(const UuidValue &) const = default;
};

/// 方块状态输入（`block_id[k=v,...]{nbt}`，对应 `BlockInput`）。
struct BlockStateInput {
  BlockState state;
  std::set<std::string> specifiedProperties;
  std::optional<nbt::Tag> nbt;

  /// 将解析出的方块状态（及可选方块实体 NBT）写入世界。
  bool place(World &world, Pos pos, int flags = 2) const;
};

/// 方块谓词输入（`block_id` / `#block_tag` + 可选 `[k=v,...]` + `{nbt}`）。
struct BlockPredicateInput {
  bool isTag = false;
  std::string id;
  std::optional<BlockState> state;
  std::map<std::string, std::string> properties;
  std::optional<nbt::Tag> nbt;

  bool matches(const World &world, Pos pos) const;
  bool matches(const BlockState &actual,
               const BlockEntity *blockEntity = nullptr,
               const World *world = nullptr) const;
};

/// 物品输入（`item_id[components]`，对应 `ItemInput`）。
struct ItemInput {
  const Item *item = nullptr;
  ItemStack stack;
  std::set<std::string> removedComponents;

  ItemStack createStack(int count = 1) const;
};

/// 物品谓词输入（`*`、`item_id`、`#item_tag`，对应 `ItemPredicateArgument`）。
struct ItemPredicateInput {
  enum class Kind : std::uint8_t { Any, Item, Tag };
  Kind kind = Kind::Any;
  std::string id;
  const Item *item = nullptr;
  std::optional<nbt::Tag> componentsPredicate;

  bool matches(const ItemStack &stack) const;
};

/// 粒子规格输入（支持简单与带参数粒子，对应 `ParticleArgument`）。
struct ParticleInput {
  std::string particleId;
  ParticlePayload payload = SimpleParticlePayload{};
};

/// 实体选择器排序方式（对应 `EntitySelector` 的四种排序策略）。
enum class SelectorSort : std::uint8_t {
  Nearest = 0,
  Furthest = 1,
  Random = 2,
  Arbitrary = 3,
};

/// 原版实体选择器（对应 `EntitySelector` / `EntitySelectorParser`）。
struct EntitySelector {
  int maxResults = 1;
  bool includesEntities = false;
  bool worldLimited = false;
  bool currentEntity = false;
  bool usesSelector = false;
  bool aliveOnly = false;
  bool playersOnlyType = false;
  SelectorSort sort = SelectorSort::Arbitrary;

  std::optional<std::string> playerName;
  std::optional<std::array<std::int32_t, 4>> entityUuid;

  std::optional<double> x;
  std::optional<double> y;
  std::optional<double> z;
  std::optional<double> deltaX;
  std::optional<double> deltaY;
  std::optional<double> deltaZ;
  std::optional<NumberRange> distance;
  std::optional<NumberRange> level;
  std::optional<NumberRange> rotX;
  std::optional<NumberRange> rotY;

  struct StringFilter {
    std::string value;
    bool inverted = false;
  };
  struct TypeFilter {
    std::string id;
    bool isTag = false;
    bool inverted = false;
  };
  struct GameModeFilter {
    GameMode mode = GameMode::Survival;
    bool inverted = false;
  };
  struct NbtFilter {
    nbt::Tag compound;
    bool inverted = false;
  };
  struct ScoreFilter {
    std::string objective;
    NumberRange range;
  };
  struct AdvancementFilter {
    std::string id;
    std::optional<bool> done;
    std::vector<std::pair<std::string, bool>> criteria;
  };

  std::vector<StringFilter> nameFilters;
  std::vector<StringFilter> tagFilters;
  std::vector<StringFilter> teamFilters;
  std::vector<TypeFilter> typeFilters;
  std::vector<GameModeFilter> gameModeFilters;
  std::vector<NbtFilter> nbtFilters;
  std::vector<ScoreFilter> scoreFilters;
  std::vector<AdvancementFilter> advancementFilters;
  std::vector<std::pair<std::string, bool>> predicates;

  bool isSingle() const noexcept { return maxResults == 1; }
  bool isSelfSelector() const noexcept { return currentEntity; }

  std::vector<Entity *> findEntities(const Context &ctx,
                                     const Source &src) const;
  Entity *findSingleEntity(const Context &ctx, const Source &src,
                           CommandSyntaxError *err = nullptr) const;
  std::vector<ServerPlayer *> findPlayers(const Context &ctx,
                                          const Source &src) const;
  ServerPlayer *findSinglePlayer(const Context &ctx, const Source &src,
                                 CommandSyntaxError *err = nullptr) const;
};

/// NBT 路径（对应原版 `NbtPathArgument.NbtPath`），支持 `a.b`、`[i]`、`[]`、`[{...}]`、`k{...}`、`{...}` 与数组元素访问。
struct NbtPath {
  struct Segment {
    enum class Kind : std::uint8_t {
      CompoundChild,
      AllElements,
      IndexedElement,
      MatchElement,
      MatchObject,
      MatchRootObject,
    };
    Kind kind = Kind::CompoundChild;
    std::string name;
    int index = 0;
    nbt::Tag pattern;
  };

  std::vector<Segment> segments;
  std::string raw;

  std::vector<const nbt::Tag *> get(const nbt::Tag &root) const;
  std::vector<nbt::Tag> evaluate(const nbt::Tag &root) const;
  std::vector<nbt::Tag *> getMutable(nbt::Tag &root) const;
  std::vector<nbt::Tag *> getOrCreate(nbt::Tag &root,
                                      const nbt::Tag &defaultLeaf) const;
  int set(nbt::Tag &root, const nbt::Tag &value) const;
  int insert(int index, nbt::Tag &root,
             const std::vector<nbt::Tag> &values,
             std::string *outError = nullptr) const;
  int remove(nbt::Tag &root) const;
  int countMatching(const nbt::Tag &root) const;
};

/// 计分板持有者参数（对应原版 `ScoreHolderArgument`），支持 `*`、假玩家名与实体选择器。
struct ScoreHolderInput {
  bool isWildcard = false;
  std::string literalName;
  std::optional<EntitySelector> selector;

  std::vector<std::string> resolve(
      const Context &ctx, const Source &src,
      const std::function<std::vector<std::string>()> &wildcardSupplier = {})
      const;
};

/// 物品栏槽位标识（对应原版 `SlotArgument` / `SlotRanges` 单个槽位）。
struct ItemSlotInput {
  enum class Kind : std::uint8_t {
    Container,
    Hotbar,
    Inventory,
    Armor,
    Weapon,
    EnderChest,
    Contents,
    Saddle,
  };
  Kind kind = Kind::Container;
  int index = 0;
  EquipmentSlot equipmentSlot = EquipmentSlot::MainHand;
  std::string canonical;
};

/// 计分板运算符（对应原版 `OperationArgument`）。
enum class ScoreOperation : std::uint8_t {
  Assign,
  Add,
  Subtract,
  Multiply,
  Divide,
  Modulo,
  Min,
  Max,
  Swap,
};

/// 所有参数解析值的类型安全变体容器。
using ArgumentValue = std::variant<
    std::monostate, bool, int, std::int64_t, float, double, std::string,
    Coordinates, RotationCoord, RelativeCoord, NumberRange, EntitySelector,
    BlockStateInput, BlockPredicateInput, ItemInput, ItemPredicateInput,
    ParticleInput, nbt::Tag, SwizzleMask, EntityAnchor, GameMode,
    TemplateRotation, TemplateMirror, UuidValue, NbtPath, ScoreHolderInput,
    ItemSlotInput, ScoreOperation>;

// ---------------------------------------------------------------------------
// 原版参数解析函数（均遵循 Brigadier 游标契约：失败时恢复游标并写入 CommandSyntaxError）。
// ---------------------------------------------------------------------------

std::optional<RelativeCoord> parseWorldCoordinate(StringReader &reader,
                                                  bool isDouble, bool center,
                                                  CommandSyntaxError *err = nullptr);
std::optional<Coordinates> parseBlockPos(StringReader &reader,
                                         CommandSyntaxError *err = nullptr);
std::optional<Coordinates> parseColumnPos(StringReader &reader,
                                          CommandSyntaxError *err = nullptr);
std::optional<Coordinates> parseVec3(StringReader &reader,
                                     bool centerIntegers = true,
                                     CommandSyntaxError *err = nullptr);
std::optional<Coordinates> parseVec2(StringReader &reader,
                                     bool centerIntegers = true,
                                     CommandSyntaxError *err = nullptr);
std::optional<RotationCoord> parseRotation(StringReader &reader,
                                           CommandSyntaxError *err = nullptr);
std::optional<RelativeCoord> parseAngle(StringReader &reader,
                                        CommandSyntaxError *err = nullptr);

std::optional<NumberRange> parseIntRange(StringReader &reader,
                                         CommandSyntaxError *err = nullptr);
std::optional<NumberRange> parseFloatRange(StringReader &reader,
                                           CommandSyntaxError *err = nullptr);

std::optional<EntitySelector>
parseEntitySelector(StringReader &reader, bool singleOnly, bool playersOnly,
                    CommandSyntaxError *err = nullptr);

std::optional<BlockStateInput>
parseBlockStateInput(StringReader &reader, bool allowNbt = true,
                     CommandSyntaxError *err = nullptr);
std::optional<BlockPredicateInput>
parseBlockPredicateInput(StringReader &reader,
                         CommandSyntaxError *err = nullptr);

std::optional<ItemInput> parseItemInput(StringReader &reader,
                                        CommandSyntaxError *err = nullptr);
std::optional<ItemPredicateInput>
parseItemPredicateInput(StringReader &reader,
                        CommandSyntaxError *err = nullptr);

std::optional<ParticleInput>
parseParticleInput(StringReader &reader, CommandSyntaxError *err = nullptr);

std::optional<nbt::Tag> parseSnbtCompound(StringReader &reader,
                                          CommandSyntaxError *err = nullptr);
std::optional<nbt::Tag> parseSnbtTag(StringReader &reader,
                                     CommandSyntaxError *err = nullptr);

/// 对齐原版 `NbtUtils.compareNbt(expected, actual, partialListMatches)`。
bool compareNbt(const nbt::Tag &expected, const nbt::Tag &actual,
                bool partialListMatches = true);

std::optional<SwizzleMask> parseSwizzle(StringReader &reader,
                                        CommandSyntaxError *err = nullptr);
std::optional<EntityAnchor> parseEntityAnchor(StringReader &reader,
                                              CommandSyntaxError *err = nullptr);
std::optional<GameMode> parseGameMode(StringReader &reader,
                                      CommandSyntaxError *err = nullptr);
std::optional<TemplateRotation>
parseTemplateRotation(StringReader &reader, CommandSyntaxError *err = nullptr);
std::optional<TemplateMirror>
parseTemplateMirror(StringReader &reader, CommandSyntaxError *err = nullptr);
std::optional<UuidValue> parseUuid(StringReader &reader,
                                   CommandSyntaxError *err = nullptr);
std::optional<std::string> parseColor(StringReader &reader,
                                      CommandSyntaxError *err = nullptr);
std::optional<int> parseTimeDuration(StringReader &reader, int minTicks = 0,
                                     CommandSyntaxError *err = nullptr);
std::optional<NbtPath> parseNbtPath(StringReader &reader,
                                    CommandSyntaxError *err = nullptr);
std::optional<ScoreHolderInput>
parseScoreHolder(StringReader &reader, bool allowMultiple,
                 CommandSyntaxError *err = nullptr);
std::optional<ItemSlotInput> parseItemSlot(StringReader &reader,
                                           CommandSyntaxError *err = nullptr);
std::optional<ScoreOperation>
parseScoreOperation(StringReader &reader, CommandSyntaxError *err = nullptr);
std::string stringifyNbt(const nbt::Tag &tag);

/// 供 Tab 补全与校验复用的标准颜色名与模板枚举候选表。
const std::vector<std::string> &vanillaColorNames();
const std::vector<std::string> &vanillaParticleNames();
bool isKnownEntityTypeTag(std::string_view tagId, std::string_view entityTypeId);

} // namespace tuff::command
