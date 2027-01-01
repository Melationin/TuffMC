#pragma once
// 服务端指令系统接口：对齐 Mojang Brigadier 26.1 指令节点树、参数类型、
// redirect/fork 执行链、类型化 CommandContext 与流式构造器（Fluent Builder）。

#include "tuff/commands/command_arguments.hpp"
#include "tuff/core/tick_rate.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tuff {
namespace adv {
class AdvancementRegistry;
class PlayerAdvancements;
}
struct DataPackState;
class Entity;
class Scoreboard;
class ServerPlayer;
class ServerWorldSet;
struct TriggerStore;
class World;
class LocalPlayerMenu;
class WorldChunkManager;
class WorldClocks;
struct WorldGameRules;
enum class BuiltinWorldClock : std::uint8_t;
} // namespace tuff

namespace tuff::command {

class Dispatcher;

struct StopwatchEntry {
  std::int64_t creationTimeMs = 0;
  std::int64_t accumulatedElapsedMs = 0;

  double elapsedSeconds(std::int64_t nowMs) const noexcept {
    return static_cast<double>(accumulatedElapsedMs + (nowMs - creationTimeMs)) /
           1000.0;
  }
};

struct StopwatchStore {
  std::map<std::string, StopwatchEntry, std::less<>> entries;
  std::function<std::int64_t()> clockMs;

  std::int64_t nowMs() const {
    if (clockMs)
      return clockMs();
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  bool create(const std::string &id) {
    return entries.emplace(id, StopwatchEntry{nowMs(), 0}).second;
  }
  const StopwatchEntry *get(std::string_view id) const {
    auto it = entries.find(id);
    return it == entries.end() ? nullptr : &it->second;
  }
  bool restart(std::string_view id) {
    auto it = entries.find(id);
    if (it == entries.end())
      return false;
    it->second = StopwatchEntry{nowMs(), 0};
    return true;
  }
  bool remove(std::string_view id) {
    auto it = entries.find(id);
    if (it == entries.end())
      return false;
    entries.erase(it);
    return true;
  }
};

// 指令产生的一条聊天输出行。原版通过可翻译文本组件（translatable component）发送给客户端解析，
// 因此服务端仅需保存并传输翻译键及其参数列表。
struct Message {
  std::string key;
  std::vector<std::string> args;
  bool failure = false;
  // 对应 CommandSourceStack.sendSuccess(message, broadcast)：true 表示广播给所有有权限
  // 查看指令的玩家，false 表示仅发送给指令发起者。
  bool broadcast = false;
  // Optional rich player feedback. Console and command storage keep the text fallback.
  std::shared_ptr<const nbt::Tag> component{};
};

// 供内置指令访问与修改的服务端状态；由调用方在每个 tick 刷新耗时统计并注入跨维度/会话回调。
struct Context {
  TickRateManager *ticks = nullptr;
  World *world = nullptr;
  WorldClocks *worldClocks = nullptr;
  WorldGameRules *gameRules = nullptr;
  // 对应 ServerClockManager.modifyClock：仅广播发生变更的单一世界时钟。
  std::function<void(BuiltinWorldClock)> worldClockChanged;
  // 按完整注册键（含自定义世界时钟 ID）广播发生变更的单一世界时钟；若已绑定则优先于 worldClockChanged。
  std::function<void(std::string_view)> worldClockChangedById;
  std::function<void(Difficulty)> difficultyChanged;
  std::function<void()> gameRulesChanged;
  std::function<void(int clearTime, int rainTime, bool raining, bool thundering)>
      weatherChanged;
  std::function<int(std::string_view target, int mode)> setPlayerGameMode;
  std::int64_t averageTickTimeNanos = 0;
  // 对应 MinecraftServer.tickTimesNanos：长度为 100 的环形计时样本数组，启动时清零。
  std::array<std::int64_t, 100> tickTimes{};

  // Stage 1 扩展字段：多维度世界集合、区块管理器查询、种子、传送与聊天广播。
  ServerWorldSet *worlds = nullptr;
  std::function<WorldChunkManager *(World *)> chunkManagerForWorld;
  std::int64_t worldSeed = 0;
  // The destination is resolved; the mask preserves velocity on relative axes.
  std::function<void(Entity &, World &, Vec3, float, float, SwizzleMask)>
      teleportEntity;
  std::function<void(std::string_view message)> broadcastChat;
  std::function<void(int)> setDefaultGameMode;
  std::function<int()> getDefaultGameMode;
  std::function<void(Pos, float)> setWorldSpawn;
  // 26.1 SetWorldSpawnCommand 完整签名：传递维度 ID、坐标、yaw 与 pitch（优先于旧 2 参 setWorldSpawn）。
  std::function<void(Pos pos, std::string_view dimensionId, float yaw,
                     float pitch)>
      setWorldSpawnEx;
  const adv::AdvancementRegistry *advancementRegistry = nullptr;
  std::function<adv::PlayerAdvancements *(const ServerPlayer &)> playerAdvancements;
  DataPackState *dataPacks = nullptr;
  TriggerStore *triggers = nullptr;
  std::function<bool(const std::vector<std::string> &enabledPacks,
                     std::string *outError)>
      reloadCallback;
  Scoreboard *scoreboard = nullptr;
  const Dispatcher *dispatcher = nullptr;
  StopwatchStore *stopwatches = nullptr;
  std::function<void(int minutes)> setPlayerIdleTimeout;
  std::function<void(ServerPlayer &player, Entity *target)> setPlayerCamera;
  std::function<int(ServerPlayer &player, std::string_view recipeIdOrWildcard,
                    bool give)>
      modifyRecipes;

  struct WaypointIcon {
    std::optional<std::uint32_t> color;
    std::string style = "minecraft:default";

    bool hasData() const noexcept {
      return color.has_value() || style != "minecraft:default";
    }
  };

  std::function<int(const std::vector<int> &targetPlayerIds,
                    std::optional<std::string_view> soundId,
                    std::optional<std::uint8_t> source)>
      stopSound;
  std::function<int(const std::vector<int> &targetPlayerIds,
                    std::string_view hostname, int port)>
      transferPlayer;
  std::function<bool(Source &src, std::string_view query, bool byUuid)>
      fetchProfile;
  std::function<int(const std::vector<int> &targetPlayerIds,
                    std::string_view dialogSpec)>
      showDialog;
  std::function<int(const std::vector<int> &targetPlayerIds)> clearDialog;
  using WaypointIconMap =
      std::map<std::array<std::int32_t, 4>, WaypointIcon>;
  WaypointIconMap *waypointIcons = nullptr;
  // 当调用方未注入外部 waypointIcons 映射时，随 Context 生命周期共享存放路标样式（绝不使用进程级静态表），
  // 拷贝 Context（如 Dispatcher::run）时共享同一份存储，并在实体/世界销毁后按存活实体集合自动清理。
  std::shared_ptr<WaypointIconMap> ownedWaypointIcons =
      std::make_shared<WaypointIconMap>();
  std::function<void(Entity &waypointEntity, const WaypointIcon &icon)>
      waypointChanged;
  // Server policy for non-operator local players created by commands.
  std::function<bool(const World &, Pos)> spawnProtected;
  std::unique_ptr<LocalPlayerMenu> (*createLocalMenu)(World &, ServerPlayer &) = nullptr;
};

// 指令执行源（对应 CommandSourceStack 的权限、位置/朝向/锚点与输出收集）。
struct Source {
  // 权限等级：0 全员，2 游戏管理员，3 管理员，4 服主（对应 Commands.LEVEL_*）。
  int permissionLevel = 0;
  std::string name;
  World *world = nullptr;
  Vec3 position{0.0, 64.0, 0.0};
  std::function<void(int)> setGameMode;
  std::vector<Message> messages;

  Entity *entity = nullptr;
  float yaw = 0.0f;
  float pitch = 0.0f;
  bool anchorEyes = false;
  bool silent = false;
  bool hadFailure = false;
  std::function<void(bool success, int result)> resultCallback;
  struct ReturnFrame {
    bool returned = false;
    bool success = true;
    int value = 0;
  };
  std::shared_ptr<ReturnFrame> returnFrame;
  // 对应 ExecutionContext.commandQuota / forkLimit（max_command_sequence_length
  // 与 max_command_forks，在顶层命令入口捕获一次，跨函数调用与分叉共享）。
  struct ExecutionBudget {
    int remainingCommands = 65536;
    int forkLimit = 65536;
    bool exhausted = false;
  };
  std::shared_ptr<ExecutionBudget> executionBudget;
  // 对应 ChainModifiers.isReturn()：处于 `/return run` 链内时仅执行首个存活执行源并回写返回值。
  bool isReturnChain = false;

  void success(std::string key, std::vector<std::string> args = {},
               bool broadcast = false);
  void failure(std::string key, std::vector<std::string> args = {});

  Vec3 anchorPosition() const;
  Source withWorld(World *w) const;
  Source withPosition(Vec3 pos) const;
  Source withRotation(float newYaw, float newPitch) const;
  Source withEntity(Entity *e) const;
  Source withPermission(int level) const;
  Source withAnchor(bool eyes) const;
  Source withAnchor(EntityAnchor anchor) const;
  Source withSuppressedOutput(bool sup = true) const;
  Source withResultCallback(std::function<void(bool success, int result)> cb) const;
};

// 对应 CommandDispatcher.getCompletionSuggestions 的返回结果：调用方据此把替换范围和
// 候选字符串写入 ClientboundCommandSuggestions 协议包。
struct Completion {
  int start = 0;
  int length = 0;
  std::vector<std::string> texts;
};

/// 已解析指令参数的类型安全只读视图（对应 Brigadier `CommandContext`）。
class CommandContext {
public:
  bool has(std::string_view name) const noexcept;

  template <typename T> const T &get(std::string_view name) const {
    const auto it = values_.find(name);
    if (it == values_.end())
      throw std::out_of_range("missing command argument");
    return std::get<T>(it->second);
  }

  template <typename T> const T *find(std::string_view name) const noexcept {
    const auto it = values_.find(name);
    if (it == values_.end())
      return nullptr;
    return std::get_if<T>(&it->second);
  }

  bool getBool(std::string_view name) const;
  int getInt(std::string_view name) const;
  std::int64_t getLong(std::string_view name) const;
  float getFloat(std::string_view name) const;
  double getDouble(std::string_view name) const;
  const std::string &getString(std::string_view name) const;
  const Coordinates &getCoords(std::string_view name) const;
  const RotationCoord &getRotation(std::string_view name) const;
  const RelativeCoord &getAngle(std::string_view name) const;
  const EntitySelector &getSelector(std::string_view name) const;
  const BlockStateInput &getBlockState(std::string_view name) const;
  const BlockPredicateInput &getBlockPredicate(std::string_view name) const;
  const ItemInput &getItem(std::string_view name) const;
  const ItemPredicateInput &getItemPredicate(std::string_view name) const;
  const ParticleInput &getParticle(std::string_view name) const;
  const nbt::Tag &getNbt(std::string_view name) const;
  const NumberRange &getRange(std::string_view name) const;
  SwizzleMask getSwizzle(std::string_view name) const;
  EntityAnchor getAnchor(std::string_view name) const;
  GameMode getGameMode(std::string_view name) const;
  TemplateRotation getTemplateRotation(std::string_view name) const;
  TemplateMirror getTemplateMirror(std::string_view name) const;
  const UuidValue &getUuid(std::string_view name) const;
  const NbtPath &getNbtPath(std::string_view name) const;
  const ScoreHolderInput &getScoreHolder(std::string_view name) const;
  const ItemSlotInput &getItemSlot(std::string_view name) const;
  ScoreOperation getOperation(std::string_view name) const;

  std::string_view rawInput(std::string_view name) const noexcept;

  void set(std::string name, ArgumentValue value, std::string raw = {});
  void setNumericCompat(std::string name, double value);
  void setStringCompat(std::string name, std::string value);

  const std::map<std::string, ArgumentValue, std::less<>> &
  arguments() const noexcept {
    return values_;
  }
  const std::map<std::string, double> &legacyValues() const noexcept {
    return legacyValues_;
  }
  const std::map<std::string, std::string> &legacyStrings() const noexcept {
    return legacyStrings_;
  }

private:
  std::map<std::string, ArgumentValue, std::less<>> values_;
  std::map<std::string, std::string, std::less<>> raw_;
  std::map<std::string, double> legacyValues_;
  std::map<std::string, std::string> legacyStrings_;
};

// 指令语法树节点：区分根节点、字面量与参数，承载权限过滤、自定义补全、redirect/fork
// 以及执行回调，使本地解析执行与协议侧 ClientboundCommandsPacket 共用同一棵树。
struct Node {
  enum class Kind { Root, Literal, Argument };
  enum class ArgumentKind {
    Bool,
    Float,
    Double,
    Integer,
    Long,
    StringWord,
    StringQuotable,
    StringGreedy,
    EntitySingle,
    Entities,
    PlayerSingle,
    Players,
    BlockPos,
    ColumnPos,
    Vec3,
    Vec2,
    BlockState,
    BlockPredicate,
    ItemStack,
    ItemPredicate,
    Color,
    Message,
    NbtCompoundTag,
    NbtTag,
    Swizzle,
    Rotation,
    EntityAnchor,
    IntRange,
    FloatRange,
    Dimension,
    GameMode,
    Time,
    Identifier,
    Particle,
    Resource,
    ResourceOrTag,
    ResourceOrTagKey,
    ResourceKey,
    LootTable,
    Uuid,
    Angle,
    TemplateRotation,
    TemplateMirror,
    Component,
    Style,
    NbtPath,
    Objective,
    ObjectiveCriteria,
    Operation,
    ScoreboardSlot,
    ScoreHolderSingle,
    ScoreHolderMultiple,
    Team,
    ItemSlot,
    Function,
  };

  using RedirectModifier = std::function<std::vector<Source>(
      const Context &, const Source &, const CommandContext &)>;
  using TypedExecutor = std::function<int(const Context &, Source &,
                                          const CommandContext &)>;
  using SuggestsCallback = std::function<std::vector<std::string>(
      const Context *, const Source &, const CommandContext &)>;

  Kind kind = Kind::Root;
  std::string name;
  // 对应 CommandNode.getRequirement：仅当该条件返回 true 时，节点才对执行源可见/可达。
  std::function<bool(const Source &)> requirement;
  ArgumentKind argumentKind = ArgumentKind::Float;
  double minimum = 0.0;
  double maximum = 0.0;
  bool hasMinimum = false;
  bool hasMaximum = false;
  // 对应 ResourceArgument / ResourceOrTagArgument / ResourceKeyArgument 的注册表键。
  std::string resourceRegistry;
  std::map<std::string, int> resourceValues;
  // 固定示例建议与动态建议回调。
  std::vector<std::string> suggestions;
  std::function<std::vector<std::string>(
      const std::map<std::string, double> &)>
      dynamicSuggestions;
  SuggestsCallback suggestsCallback;
  std::string suggestionProviderId;

  // 对应 Brigadier CommandNode.redirect / isFork / redirectModifier。
  const Node *redirectTarget = nullptr;
  bool isFork = false;
  RedirectModifier redirectModifier;

  // 新版类型化执行回调（优先于旧版兼容回调调用）。
  TypedExecutor executesTyped;
  // 保留旧版回调以便 Stage 1 期间已有 10 条指令无需改动即可继续编译通过。
  std::function<int(const Context &, Source &,
                    const std::map<std::string, double> &)>
      executes;
  std::function<int(const Context &, Source &,
                    const std::map<std::string, double> &,
                    const std::map<std::string, std::string> &)>
      executesWithStrings;

  std::vector<std::unique_ptr<Node>> children;

  Node &addChild(std::unique_ptr<Node> child);

  bool executable() const {
    return static_cast<bool>(executesTyped) || static_cast<bool>(executes) ||
           static_cast<bool>(executesWithStrings);
  }
  bool restricted() const { return static_cast<bool>(requirement); }
};

class LiteralBuilder;
class ArgumentBuilder;

/// 流式指令节点构造器基类（CRTP，同时支持左值与右值链式调用）。
template <class Derived> class CommandBuilderBase {
public:
  Derived &require(std::function<bool(const Source &)> pred) & {
    node_->requirement = std::move(pred);
    return self();
  }
  Derived &&require(std::function<bool(const Source &)> pred) && {
    node_->requirement = std::move(pred);
    return std::move(self());
  }

  Derived &requiresPermission(int minLevel) & {
    node_->requirement = [minLevel](const Source &s) {
      return s.permissionLevel >= minLevel;
    };
    return self();
  }
  Derived &&requiresPermission(int minLevel) && {
    node_->requirement = [minLevel](const Source &s) {
      return s.permissionLevel >= minLevel;
    };
    return std::move(self());
  }

  Derived &executes(Node::TypedExecutor fn) & {
    node_->executesTyped = std::move(fn);
    return self();
  }
  Derived &&executes(Node::TypedExecutor fn) && {
    node_->executesTyped = std::move(fn);
    return std::move(self());
  }

  Derived &redirect(const Node *target, Node::RedirectModifier modifier = {}) & {
    node_->redirectTarget = target;
    node_->isFork = false;
    node_->redirectModifier = std::move(modifier);
    return self();
  }
  Derived &&redirect(const Node *target,
                     Node::RedirectModifier modifier = {}) && {
    node_->redirectTarget = target;
    node_->isFork = false;
    node_->redirectModifier = std::move(modifier);
    return std::move(self());
  }
  Derived &redirect(const Node &target, Node::RedirectModifier modifier = {}) & {
    return redirect(&target, std::move(modifier));
  }
  Derived &&redirect(const Node &target,
                     Node::RedirectModifier modifier = {}) && {
    return std::move(redirect(&target, std::move(modifier)));
  }

  Derived &fork(const Node *target, Node::RedirectModifier modifier) & {
    node_->redirectTarget = target;
    node_->isFork = true;
    node_->redirectModifier = std::move(modifier);
    return self();
  }
  Derived &&fork(const Node *target, Node::RedirectModifier modifier) && {
    node_->redirectTarget = target;
    node_->isFork = true;
    node_->redirectModifier = std::move(modifier);
    return std::move(self());
  }
  Derived &fork(const Node &target, Node::RedirectModifier modifier) & {
    return fork(&target, std::move(modifier));
  }
  Derived &&fork(const Node &target, Node::RedirectModifier modifier) && {
    return std::move(fork(&target, std::move(modifier)));
  }

  Derived &suggests(std::vector<std::string> fixed) & {
    node_->suggestions = std::move(fixed);
    return self();
  }
  Derived &&suggests(std::vector<std::string> fixed) && {
    node_->suggestions = std::move(fixed);
    return std::move(self());
  }

  Derived &suggests(Node::SuggestsCallback cb) & {
    node_->suggestsCallback = std::move(cb);
    return self();
  }
  Derived &&suggests(Node::SuggestsCallback cb) && {
    node_->suggestsCallback = std::move(cb);
    return std::move(self());
  }

  Derived &suggests(std::function<std::vector<std::string>(
                        const Source &, const CommandContext &)>
                        cb) & {
    node_->suggestsCallback =
        [fn = std::move(cb)](const Context *, const Source &src,
                             const CommandContext &ctx) {
          return fn(src, ctx);
        };
    return self();
  }
  Derived &&suggests(std::function<std::vector<std::string>(
                         const Source &, const CommandContext &)>
                         cb) && {
    node_->suggestsCallback =
        [fn = std::move(cb)](const Context *, const Source &src,
                             const CommandContext &ctx) {
          return fn(src, ctx);
        };
    return std::move(self());
  }

  Derived &suggestsProvider(std::string providerId) & {
    node_->suggestionProviderId = std::move(providerId);
    return self();
  }
  Derived &&suggestsProvider(std::string providerId) && {
    node_->suggestionProviderId = std::move(providerId);
    return std::move(self());
  }

  Derived &then(std::unique_ptr<Node> child) & {
    if (child)
      node_->addChild(std::move(child));
    return self();
  }
  Derived &&then(std::unique_ptr<Node> child) && {
    if (child)
      node_->addChild(std::move(child));
    return std::move(self());
  }

  Derived &then(LiteralBuilder child) &;
  Derived &&then(LiteralBuilder child) &&;
  Derived &then(ArgumentBuilder child) &;
  Derived &&then(ArgumentBuilder child) &&;

  std::unique_ptr<Node> build() { return std::move(node_); }
  Node &node() noexcept { return *node_; }
  const Node &node() const noexcept { return *node_; }

protected:
  explicit CommandBuilderBase(std::unique_ptr<Node> n) : node_(std::move(n)) {}
  Derived &self() noexcept { return static_cast<Derived &>(*this); }
  std::unique_ptr<Node> node_;
};

/// 字面量节点构造器。
class LiteralBuilder final : public CommandBuilderBase<LiteralBuilder> {
public:
  explicit LiteralBuilder(std::string name)
      : CommandBuilderBase(makeNode(std::move(name))) {}

private:
  static std::unique_ptr<Node> makeNode(std::string name) {
    auto n = std::make_unique<Node>();
    n->kind = Node::Kind::Literal;
    n->name = std::move(name);
    return n;
  }
};

/// 参数节点构造器，支持数值上下界与注册表键配置。
class ArgumentBuilder final : public CommandBuilderBase<ArgumentBuilder> {
public:
  ArgumentBuilder(std::string name, Node::ArgumentKind kind)
      : CommandBuilderBase(makeNode(std::move(name), kind)) {}

  ArgumentBuilder &min(double v) & {
    node_->minimum = v;
    node_->hasMinimum = true;
    return *this;
  }
  ArgumentBuilder &&min(double v) && {
    node_->minimum = v;
    node_->hasMinimum = true;
    return std::move(*this);
  }

  ArgumentBuilder &max(double v) & {
    node_->maximum = v;
    node_->hasMaximum = true;
    return *this;
  }
  ArgumentBuilder &&max(double v) && {
    node_->maximum = v;
    node_->hasMaximum = true;
    return std::move(*this);
  }

  ArgumentBuilder &bounds(double minV, double maxV) & {
    node_->minimum = minV;
    node_->maximum = maxV;
    node_->hasMinimum = true;
    node_->hasMaximum = true;
    return *this;
  }
  ArgumentBuilder &&bounds(double minV, double maxV) && {
    node_->minimum = minV;
    node_->maximum = maxV;
    node_->hasMinimum = true;
    node_->hasMaximum = true;
    return std::move(*this);
  }

  ArgumentBuilder &registry(std::string regName,
                            std::map<std::string, int> values = {}) & {
    node_->resourceRegistry = std::move(regName);
    node_->resourceValues = std::move(values);
    return *this;
  }
  ArgumentBuilder &&registry(std::string regName,
                             std::map<std::string, int> values = {}) && {
    node_->resourceRegistry = std::move(regName);
    node_->resourceValues = std::move(values);
    return std::move(*this);
  }

private:
  static std::unique_ptr<Node> makeNode(std::string name,
                                        Node::ArgumentKind kind) {
    auto n = std::make_unique<Node>();
    n->kind = Node::Kind::Argument;
    n->name = std::move(name);
    n->argumentKind = kind;
    return n;
  }
};

template <class Derived>
Derived &CommandBuilderBase<Derived>::then(LiteralBuilder child) & {
  return then(child.build());
}
template <class Derived>
Derived &&CommandBuilderBase<Derived>::then(LiteralBuilder child) && {
  return std::move(then(child.build()));
}
template <class Derived>
Derived &CommandBuilderBase<Derived>::then(ArgumentBuilder child) & {
  return then(child.build());
}
template <class Derived>
Derived &&CommandBuilderBase<Derived>::then(ArgumentBuilder child) && {
  return std::move(then(child.build()));
}

inline LiteralBuilder literal(std::string name) {
  return LiteralBuilder(std::move(name));
}
inline ArgumentBuilder argument(std::string name, Node::ArgumentKind kind) {
  return ArgumentBuilder(std::move(name), kind);
}

// 指令树管理与解析分发器：负责命令行匹配执行及 Tab 补全建议计算。
class Dispatcher {
public:
  Dispatcher();
  Node &root();
  const Node &root() const;
  Node &registerCommand(LiteralBuilder builder);
  Node &registerCommand(std::unique_ptr<Node> node);
  // 解析并执行不含前导斜杠的命令行；返回指令执行结果，若无节点接受该输入（未知/不完整指令
  // 或执行源未满足 requirement）则返回 -1。
  int run(std::string_view line, Source &, const Context &) const;
  // 对应 CommandDispatcher.getCompletionSuggestions：针对不含前导斜杠的部分命令行，
  // 返回最后一个词（可为空）的补全候选列表。
  Completion suggestions(std::string_view line, const Source &) const;

private:
  std::unique_ptr<Node> root_;
};

// 注册受支持的指令树。registerTimeCommand 为可选显式注册，因为旧版离线投影场景没有 WorldClocks 宿主。
void registerTickCommand(Dispatcher &);
void registerTimeCommand(Dispatcher &);
void registerDifficultyCommand(Dispatcher &);
void registerGameRuleCommand(Dispatcher &);
void registerGameModeCommand(Dispatcher &);
void registerSummonCommand(Dispatcher &);
void registerWeatherCommand(Dispatcher &);
void registerLootCommand(Dispatcher &);
void registerEnchantCommand(Dispatcher &);
void registerEffectCommand(Dispatcher &);

} // namespace tuff::command
