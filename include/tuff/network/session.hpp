#pragma once
// 原生协议 775 会话状态机与协议数据定义：管理握手、登录、配置、游戏阶段流转，
// 玩家库存/容器同步、区块与光照增量推送、实体追踪及指令下发，与底层 Socket I/O 完全解耦。
#include "parallel_hashmap/phmap.h"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/player_menu_state.hpp"
#include "tuff/world/entity/player_game_mode.hpp"
#include "tuff/network/crypto.hpp"
#include "tuff/network/wire.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <thread>

namespace tuff {
class AbstractVillager;
class WorldClocks;
struct WorldClockState;
struct MapItemSavedData;
struct StonecutterRecipe;
enum class BuiltinWorldClock : std::uint8_t;
}
#ifdef TUFF_SERVUX
namespace tuff::servux { struct Job; struct LitematicaLink; }
#endif
namespace tuff::net {
struct MenuClickContext;
struct InboundPacket;
class InboundStream;
class SessionProgression;
using ::tuff::StationMenuKind;
// 由固定版本的原版编解码器导出的不可变协议数据（对齐 26.1 / 协议 775）。
// 所有网络注册表 ID 均严格来自该导出数据，绝不从本模拟器较小的内置注册表中推断。
struct ProtocolData {
  struct PlayPacketIds {
    int blockUpdate = -1;
    int sectionBlocksUpdate = -1;
    int blockDestruction = -1;
    int blockEvent = -1;
    int levelEvent = -1;
    int sound = -1;
    int soundEntity = -1;
    int levelParticles = -1;
    int blockEntityData = -1;
    int explode = -1;
    int forgetLevelChunk = -1;
    int chunkBatchStart = -1;
    int chunkBatchFinished = -1;
    int levelChunkWithLight = -1;
    int lightUpdate = -1;
    int setChunkCacheCenter = -1;
    int bundleDelimiter = -1;
    int addEntity = -1;
    int removeEntities = -1;
    int setEntityData = -1;
    int setEquipment = -1;
    int setPassengers = -1;
    int setEntityMotion = -1;
    int entityPositionSync = -1;
    int moveEntityPosRot = -1;
    int moveEntityPos = -1;
    int moveEntityRot = -1;
    int rotateHead = -1;
    int entityEvent = -1;
    int hurtAnimation = -1;
    int animate = -1;
    int takeItemEntity = -1;
    int playerInfoUpdate = -1;
    int playerInfoRemove = -1;
    int keepAlive = -1;
    int pongResponse = -1;
    int blockChangedAck = -1;
    int setHeldSlot = -1;
    int setChunkCacheRadius = -1;
    int playerAbilities = -1;
    int moveVehicle = -1;
    int commandSuggestions = -1;
    int setTime = -1;
    int setHealth = -1;
    int cooldown = -1;
    int gameEvent = -1;
    int disguisedChat = -1;
    int systemChat = -1;
    int mapItemData = -1;
    int openBook = -1;
    int playerPosition = -1;
    int containerSetSlot = -1;
    int containerSetContent = -1;
    int containerSetData = -1;
    int setExperience = -1;
    int updateMobEffect = -1;
    int removeMobEffect = -1;
    int tickingState = -1;
    int tickingStep = -1;
    int changeDifficulty = -1;
    int setPlayerInventory = -1;
    int setCamera = -1;
  };
  explicit ProtocolData(const std::filesystem::path &directory);
  Registry registry;
  std::vector<Bytes> configuration;
  phmap::flat_hash_map<std::string, int> packetIds, blockIds;
  phmap::flat_hash_map<std::string, int> explosionEffectIds;
  phmap::flat_hash_map<std::string, int> dimensionTypeIds;
  PlayPacketIds playClientbound;
  int statusPongResponse = -1, configurationKeepAlive = -1;
  std::vector<std::string> playServerbound, configServerbound;
  int dimensionId = 0;
  int chatTypeChatId = 0;
  // 来自 registry_ids.tsv 的官方 26.1 world_clock 注册表 ID，顺序固定为 overworld、the_end；
  // 两者均存在于本 ProtocolData 实际向客户端下发的 configuration 数据包中。
  std::array<int, 2> worldClockIds{{-1, -1}};
  // configuration 阶段向客户端下发的全部 world_clock 注册表项（含内置与自定义 datapack 时钟）。
  phmap::flat_hash_map<std::string, int> worldClockIdsByName;
  int packet(std::string_view phase, std::string_view flow,
             std::string_view name) const;
  int dimensionTypeId(std::string_view id) const;
};
inline std::uint64_t packChunkPosKey(int x, int z) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
         static_cast<std::uint32_t>(z);
}
inline std::pair<int, int> unpackChunkPosKey(std::uint64_t k) noexcept {
  return {static_cast<int>(static_cast<std::int32_t>(k >> 32)),
          static_cast<int>(static_cast<std::int32_t>(k & 0xffffffffu))};
}
using Uuid = std::array<std::uint8_t, 16>;
Uuid offlineUuid(std::string_view name);
// 把实体持久化 UUID（4 个 int32：msb 高/低、lsb 高/低）展开成协议的 16 字节大端形式。
// 原版 `UUIDUtil.STREAM_CODEC` 就是按这个顺序写 4 个 int；`add_entity` 必须使用
// 实体的真实持久化 UUID（玩家仍使用离线 UUID）。
inline Uuid uuidFromWords(const std::array<std::int32_t, 4> &words) {
  Uuid out{};
  for (std::size_t i = 0; i < 4; ++i) {
    const std::uint32_t word = static_cast<std::uint32_t>(words[i]);
    out[i * 4 + 0] = static_cast<std::uint8_t>(word >> 24);
    out[i * 4 + 1] = static_cast<std::uint8_t>(word >> 16);
    out[i * 4 + 2] = static_cast<std::uint8_t>(word >> 8);
    out[i * 4 + 3] = static_cast<std::uint8_t>(word);
  }
  return out;
}
// 客户端连接所处的协议生命周期阶段。
enum class Phase { Handshake, Status, Login, Configuration, Play, Closed };
// 协议层区块视野上限仍固定为 10；服务端加载票源视距则在 TicketSourceManager 中独立校验（2..32）。
inline constexpr int maxViewDistance = 10;
class Session;
// 单个协议会话的初始化配置（出生点、预置区块、玩家实体 ID、视距、维度与初始状态开关）。
struct ServerOptions {
  Vec3 spawn{8.5, 66, 8.5};
  std::vector<std::pair<int, int>> chunks;
  int playerId = 1000000;
  // 客户端可见视距与服务端加载票源覆盖范围相互独立。
  int viewDistance = 3;
  int simulationDistance = 10;
  int ticketViewDistance = 3;
  bool allowFlight = false;
  // 该玩家在 Commands.hasPermission 中对应的指令权限等级。当前原生服务端尚未接入 op 列表，
  // 因此玩家默认无管理员权限；本地控制台会单独构造服主级（owner）权限源。
  int commandPermissionLevel = 0;
  int maxPlayers = 20;
  std::string motd = "Tuff — Minecraft 26.1 C++20 Server";
  std::string dimensionId = "minecraft:overworld";
  std::string dimensionTypeId = "minecraft:overworld";
  std::vector<std::string> availableDimensions;
  std::int64_t hashedSeed = 0;
  bool isFlat = true;
  int seaLevel = 63;
  // 可选开关：是否在 World::entities 中生成权威 ServerPlayer 实体。
  // 默认关闭，避免影响只关注离线区块编辑的测试对实体 ID 的占用预期。
  bool spawnPlayerEntity = false;
  // 是否在玩家加入时向快捷栏 0..8 注入红石测试方块（默认关闭以对齐原版）。
  bool grantDebugRedstoneKit = false;
  // 关闭发送队列字节/包数背压限制与区块分批吞吐上限（适合高视距本地联机调试）。
  bool unlimitedNetwork = false;
  // 区块就绪时立即下发客户端（即使光照尚未收敛），光照完成后再对仍可见区块补发 light_update。
  bool sendChunksBeforeLightReady = true;
  // 协议 775 zlib 压缩阈值（字节）；< 0 表示禁用压缩（默认 -1 以兼容离线单测与无压缩链路）。
  int compressionThreshold = -1;
  // 是否启用在线正版登录验证与 AES-128-CFB8 链路加密。
  bool onlineMode = false;
  // 控制在线验证是否走异步工作线程；std::nullopt 表示默认 Mojang HTTP 走异步、自定义 mock 回调保留同步。
  std::optional<bool> asyncOnlineAuth;
  // 是否启用跨会话 Tab/聊天/重登踢出同步；std::nullopt 时跟随 spawnPlayerEntity。
  std::optional<bool> trackPeers;
  // KeepAlive 发送与超时挂钟阈值（毫秒）。
  int keepAliveIntervalMs = 15000;
  int keepAliveTimeoutMs = 15000;
  // 在线模式使用的服务端 RSA-1024 密钥对；若为 nullptr 且启用 onlineMode，Session 将按需生成。
  std::shared_ptr<const crypto::RsaKeyPair> rsaKeyPair;
  // 可注入的正版会话校验回调（默认调用 Mojang sessionserver hasJoined）。
  crypto::AuthVerifierFn authVerifier;
  // 管理员指令 broadcast=true 反馈跨会话转发回调。
  std::function<void(std::string_view senderName,
                     const command::Message &message)>
      onCommandBroadcast;
  // Status JSON 在线人数查询回调；为空时自动统计关联对等会话数。
  std::function<int()> onlineCount;
  // 可注入的当前活跃会话集合提供器，用于跨会话 Tab 列表、聊天与重登踢出同步。
  std::function<std::vector<Session *>()> peerSessions;
  // 玩家公屏聊天广播回调；为空时默认向所有关联会话发送 disguised_chat。
  std::function<void(std::string_view senderName, std::string_view message)>
      chatBroadcast;
  // 系统消息跨会话广播回调（如加入/退出提示）。
  std::function<void(const nbt::Tag &component, bool overlay)>
      systemChatBroadcast;
  // 登录完成前门禁回调（如封禁/白名单/满员检查）；返回 false 表示回调已断开该会话。
  std::function<bool(Session &)> onBeforeLoginComplete;
  // 会话进入 Play 阶段后的生命周期钩子。
  std::function<void(Session &)> onSessionJoin;
  // 会话离开 Play 阶段或断开连接时的生命周期钩子。
  std::function<void(Session &)> onSessionLeave;
  // 重复 UUID 检查回调；返回 false 表示拒绝新登录，默认逻辑会踢出旧会话并允许新会话登录。
  std::function<bool(const Uuid &uuid, Session *joiningSession)>
      onCheckDuplicateUuid;
  // 极限模式开关（S5B-P1-10：死亡重生切换旁观者模式并关闭旁观者区块生成）。
  bool hardcore = false;
  // 握手 intention=3 转移连接开关（S5A-P1-1：对应 server.properties accepts-transfers）。
  bool acceptsTransfers = false;
  // 出生点保护半径（S5A-P1-13 / S5B-P1-11：>0 且 OP 列表非空时对非 OP 生效）。
  int spawnProtectionRadius = 0;
  std::function<bool()> hasOperators;
  std::function<bool(const Session &)> isOperatorSession;
};
// 按 OutPacket 描述将包体编码/压缩并（按需在更新 txCipher 后）加密追加写入 dst。
void appendEncodedOutPacket(Bytes &dst, OutPacket &packet,
                            std::optional<crypto::Aes128Cfb8> &txCipher);
// Shared menu state and authoritative actions. A local menu has no Session,
// socket, registry or simulated packet stream. Session owns the wire adapter.
std::unique_ptr<LocalPlayerMenu> createLocalMenu(World &, ServerPlayer &);
struct MenuClick;
class MenuController {
protected:
  MenuController(World &world, Session *client, Vec3 position,
                 std::shared_ptr<PlayerMenuState> menus = {})
      : menuState_(menus ? std::move(menus) : std::make_shared<PlayerMenuState>()),
        world_(&world), lastReportedPos_(position), client_(client) {}
  Session *client() const noexcept { return client_; }
  bool closed() const noexcept { return phase_ == Phase::Closed; }
  bool hasChunk(Pos) const;
  bool isWithinBlockInteractionRange(Pos, double) const;
  ServerPlayerGameMode &actions();
  void send(std::string_view, Writer &&);
  void stack(Writer &, const ItemStack &) const;
  void writeExactComponents(Writer &, const ItemStack &) const;
  void sendExperience();
  void sendSyncedPacket(const Bytes &);
  void setSlot(int, ItemStack);
  void dropFromHand(const ItemStack &stack);
  void applyClick(const MenuClick &);
  void clickContainer(const MenuClick &);
  void clickEnderOrLectern(const MenuClick &);
  void clickVehicle(const MenuClick &);
  void pressButton(int cid, int buttonId);
  void setCrafterSlot(int slot, int cid, bool enabled);
  void renameAnvil(const std::string &rawName);
  void configureBeacon(std::optional<int>, std::optional<int>);
  void syncHeldEquipment();
  ItemStack returnItemToInventory(ItemStack stack);
  void sendPlayerInventoryContent();
  void openContainerScreen(Pos, const BlockState &);
  void openEnderChestScreen(Pos pos);
  void openLecternScreen(Pos pos);
  void closeOpenContainer(bool sendPacket);
  void closeEnderOrLecternContainer(bool sendPacket);
  void closeAnyOpenContainer(bool sendPacket);
  void syncOpenContainer();
  void syncEnderOrLecternContainer();
  void syncAnyOpenContainer();
  void sendContainerContent();
  void sendEnderOrLecternContent();
  void sendLecternMenuData(bool force = false);
  void handleLecternButtonClick(int buttonId);
  void sendEnchantmentMenuData();
  void sendBrewingStandMenuData(bool force = false);
  void sendBeaconMenuData(bool force = false);
  void sendFurnaceMenuData(bool force = false);
  void sendAnvilMenuData();
  void sendStonecutterMenuData();
  void sendSmithingMenuData();
  void sendLoomMenuData();
  void sendCrafterMenuData(bool force = false);
  void updateEnchantmentMenuSlots();
  void updateCraftingOutput();
  void updateAnvilResult();
  void updateGrindstoneResult();
  void updateStonecutterSlots(bool inputChanged);
  void updateSmithingResult();
  void updateLoomSlots();
  void setupLoomResultSlot(std::string_view patternId);
  void updateCartographyResult();
  void updateOpenStationAfterMutation(bool slot0ItemChanged);
  bool canTakeStationResult(int slotNum) const;
  void takeStationResult(MenuClickContext &ctx);
  void handleStationResultPickup(MenuClickContext &ctx, int buttonNum);
  void handleStationResultSwap(MenuClickContext &ctx, int invIdx);
  void handleStationResultThrow(MenuClickContext &ctx);
  void handleStationResultQuickMove(MenuClickContext &ctx);
  AbstractVillager *findOpenMerchant() const;
  void openMerchantScreen(AbstractVillager &merchant);
  void sendMerchantOffers(AbstractVillager &merchant);
  void updateMerchantSellItem();
  void selectTrade(int tradeIndex);
  int activeMenuSlotCount() const noexcept;
  ItemStack activeMenuSlotItem(int slotId) const;
  ItemStack getMenuSlot(const MenuClickContext &ctx, int menuSlot) const;
  void setMenuSlot(MenuClickContext &ctx, int menuSlot, const ItemStack &val);
  bool canPlaceInMenuSlot(const MenuClickContext &ctx, int menuSlot,
                          const ItemStack &st) const;
  bool canTakeFromMenuSlot(const MenuClickContext &ctx, int menuSlot) const;
  int menuSlotMaxStack(const MenuClickContext &ctx, int menuSlot,
                       const ItemStack &st) const;
  void insertMenuRange(MenuClickContext &ctx, ItemStack &moving, int startSlot,
                       int endExclusive, bool reverse = false);
  int spaceForMenuStackInRange(const MenuClickContext &ctx, const ItemStack &st,
                               int startSlot, int endExclusive) const;
  void closePlayerInventoryMenu();
  std::optional<ItemStack> performOneCraft(MenuClickContext &ctx);
  void handleCraftingPickupOutput(MenuClickContext &ctx, int buttonNum);
  void handleCraftingSwapOutput(MenuClickContext &ctx, int invIdx);
  void handleCraftingThrowOutput(MenuClickContext &ctx);
  void handlePlayerInvQuickMove(MenuClickContext &ctx, int slotNum,
                                ItemStack &moving);
  void handleCraftingMenuQuickMove(MenuClickContext &ctx, int slotNum,
                                   ItemStack &moving);
  void handleStationQuickMove(MenuClickContext &ctx, int slotNum,
                              ItemStack &moving);
  void awardFurnaceXpOnOutputTake(int furnaceSlot2Before,
                                  const MenuClickContext &ctx);
  std::optional<ItemStack> performOneMerchantTrade();
  void handleMerchantPickupOutput(int buttonNum);
  void handleMerchantQuickMove(MenuClickContext &ctx, int slotNum,
                               ItemStack &moving);
  void handleMerchantSwapOutput(int invIdx);
  void handleMerchantThrowOutput();
  void handleMenuPickupClick(MenuClickContext &ctx, int slotNum, int buttonNum);
  void handleMenuQuickMoveClick(MenuClickContext &ctx, int slotNum);
  void handleMenuSwapClick(MenuClickContext &ctx, int slotNum, int buttonNum);
  void handleMenuCloneClick(MenuClickContext &ctx, int slotNum);
  void handleMenuThrowClick(MenuClickContext &ctx, int slotNum, int buttonNum);
  void handleMenuQuickCraftClick(MenuClickContext &ctx, int slotNum,
                                 int buttonNum);
  void handleMenuPickupAllClick(MenuClickContext &ctx, int slotNum,
                                int buttonNum);
  void closeCurrentContainer(bool notifyClient);
  Entity *findOpenVehicle() const;
  bool openVehicleInventory(std::shared_ptr<Entity> vehicle);
  void sendVehicleInventoryContent();
  void syncVehicleInventoryContainer();
  void closeVehicleInventoryContainer(bool notifyClient);
  using OpenContainer = PlayerMenuState::OpenContainer;
  // Bind once. The adapter also covers login, disconnect and packet-only
  // sessions. A local adapter can borrow an existing player's live menu.
  const std::shared_ptr<PlayerMenuState> menuState_;
  decltype(PlayerMenuState::openContainer) &openContainer_ = menuState_->openContainer;
  decltype(PlayerMenuState::carriedItem) &carriedItem_ = menuState_->carriedItem;
  decltype(PlayerMenuState::bundleSelectedItems) &bundleSelectedItems_ = menuState_->bundleSelectedItems;
  decltype(PlayerMenuState::craftingGrid) &craftingGrid_ = menuState_->craftingGrid;
  decltype(PlayerMenuState::craftingOutput) &craftingOutput_ = menuState_->craftingOutput;
  decltype(PlayerMenuState::unreturnedOverflowItems) &unreturnedOverflowItems_ = menuState_->unreturnedOverflowItems;
  decltype(PlayerMenuState::invQuickCraftMode) &invQuickCraftMode_ = menuState_->invQuickCraftMode;
  decltype(PlayerMenuState::invQuickCraftEvent) &invQuickCraftEvent_ = menuState_->invQuickCraftEvent;
  decltype(PlayerMenuState::invQuickCraftSlots) &invQuickCraftSlots_ = menuState_->invQuickCraftSlots;
  decltype(PlayerMenuState::playerContainer) &playerContainer_ = menuState_->playerContainer;
  std::array<ItemStack, 27> enderChestFallback_{};
  bool syncingPlayerEquipment_ = false;
  int nextContainerId_ = 1;
  int invStateId_ = 0;
  World *world_;
  bool detachingFromWorld_ = false;
  std::shared_ptr<ServerPlayer> playerEntity_;
  Phase phase_ = Phase::Handshake;
  // Before joining (and in packet-only tests) there is no world player.
  // Transfer these slots once on attach. Live menus always use the entity.
  using Slots = std::array<ItemStack, 41>;
  std::unique_ptr<Slots> pendingSlots_ = std::make_unique<Slots>();
  int pendingMode_ = 1, pendingSelection_ = 0;
  Vec3 lastReportedPos_;
  Slots &playerInventory() noexcept {
    return playerEntity_ ? playerEntity_->inventory : *pendingSlots_;
  }
  const Slots &playerInventory() const noexcept {
    return playerEntity_ ? playerEntity_->inventory : *pendingSlots_;
  }
  void selectPlayerSlot(int slot) {
    if (playerEntity_)
      playerEntity_->setSelectedSlot(slot);
    else
      pendingSelection_ = slot;
  }
  int playerSelectedSlot() const noexcept {
    return playerEntity_ ? playerEntity_->selectedSlot : pendingSelection_;
  }
  Vec3 playerPos() const noexcept {
    return playerEntity_ ? playerEntity_->position : lastReportedPos_;
  }
  int playerMode() const noexcept {
    return playerEntity_ ? playerEntity_->effectiveGameMode() : pendingMode_;
  }
  SessionProgression *progression_ = nullptr;
private:
  Session *client_;
};

// 单条连接的确定性协议状态机，与底层 Socket I/O 完全解耦，便于独立单测与无锁主循环推进。
// 所有成员调用以及 World::tick 均在服务端主线程上串行执行。
class Session : private MenuController {
  friend class MenuController;
public:
  Session(World &, const ProtocolData &, ServerOptions);
  ~Session();
  // Embedded callers use the same codec synchronously. The dedicated server
  // supplies already decoded packets and only handles game state here.
  void receive(std::span<const std::uint8_t> bytes);
  void dispatch(const InboundPacket &);
  struct ReceiveSettings {
    Phase phase;
    int compressionThreshold;
    std::optional<std::array<std::uint8_t, 16>> enableEncryption;
  };
  std::optional<ReceiveSettings> takeReceiveSettings();
  void tick();
  // 若当前世界尚无活跃的玩家实体，则按 options_.playerId 为本会话挂载一个权威 ServerPlayer 实体。
  void attachPlayerEntity();
  // 在主/世界线程上幂等、可重入地解除本会话与世界的所有绑定（关闭打开容器、移除玩家实体、作废区块生成令牌）。
  void detachFromWorld();
  bool isWorldDetached() const noexcept { return worldDetached_; }
  std::thread::id worldThreadId() const noexcept { return worldThreadId_; }
  std::shared_ptr<ServerPlayer> playerEntity() const noexcept {
    return playerEntity_;
  }
  void sendTakeItemEntity(int collectorId, int targetId, int amount);
  void sendEntityEvent(int entityId, std::uint8_t eventId,
                       EntityEventScope scope = EntityEventScope::TrackingAndSelf);
  void sendReducedDebugInfo(bool reduced);
  void sendHurtAnimation(int entityId, float hurtDir);
  void sendAnimate(int entityId, std::uint8_t action);
  void sendCooldown(std::string_view itemId, int durationTicks);
  void sendSetHealth();
  void sendSetEntityLink(int leasheeId, int holderId);
  void sendDirtyAttributes(const LivingEntity &entity);
  void sendDamageEvent(int entityId, const DamageSource &source);
  void sendDamageEvent(int entityId, int sourceTypeId, int sourceCauseId,
                       int sourceDirectId, std::optional<Vec3> sourcePos);
  void sendStopSound(std::optional<std::string_view> soundId,
                     std::optional<std::uint8_t> source);
  void sendBossEventRaw(const Bytes &framedPacket);
  void sendSyncedPacket(const Bytes &framedPacket);
  void sendSetCamera(int entityId);
  void setLeaveHandler(std::function<void(Session &)> handler) {
    options_.onSessionLeave = std::move(handler);
  }
  void setProgression(SessionProgression *progression);
  SessionProgression *progression() const noexcept { return progression_; }
  void sendMapItemData(int mapId, const MapItemSavedData &data);
  // 仅用于受管加载票世界（ticketed-world）：该指针在 Session 生命周期内归服务端所有。
  // 离线投影会话保持不设置，从而沿用旧版空的 set_time 映射语义。
  void setWorldClockSource(const WorldClocks &, bool advanceTime);
  // 对应 ServerClockManager.modifyClock：仅发送发生变更的那一条世界时钟记录。
  void sendWorldClockUpdate(BuiltinWorldClock);
  void sendWorldClockUpdate(std::string_view clockId);
  // 发送完整时间同步包（`ClientboundSetTimePacket`），单世界无 WorldClocks 时仅同步 `gameTime`。
  void sendSetTime();
  // 在游戏阶段（Play）向客户端同步当前世界的方块标签快照。
  void sendBlockTagUpdate();
  // 在 World::tick 的区块与实体广播阶段调用，统一推送实体增量同步包。
  void broadcastEntities();
  // All viewers must belong to one world. The batch lives for one broadcast.
  static void broadcastEntities(std::span<Session *const> viewers);
  void entityAdded(const Entity &);
  static void broadcastEntityAdded(const Entity &, std::span<Session *const>);
  void entityRemoved(int entityId);
  // 在单刻计时完成后调用；发包耗时本身不计入该刻的挂钟持续时间统计。
  void sendTickTime(double milliseconds, std::int64_t tick, std::size_t samples = 1);
  void blockUpdate(Pos, const BlockState &);
  void flushBlockUpdates();
  void blockEvent(const BlockEvent &);
  void levelEvent(const LevelEventBroadcast &event, bool sameDimension = true);
  void playSound(const SoundBroadcast &event);
  void playEntitySound(const EntitySoundBroadcast &event);
  void sendParticles(const ParticleBroadcast &event);
  void sendBlockEntityData(Pos pos, int typeId, const Bytes &networkNbt);
  void blockEntityUpdated(const BlockEntity &be);
  void explosion(Vec3 center, float radius, int blockCount);
  void explosion(Vec3 center, float radius, int blockCount,
                 std::optional<Vec3> playerKnockback);
  void sendBlockDestruction(int breakerEntityId, Pos pos, int progress);
  void fallingBlockLanded(int entityId, Pos, const BlockState &);
  // 光照工作线程向主线程投递的快照发布回调：首次发送区块会等待协议就绪的光照快照；
  // 后续更新则在本回调返回后由不可变快照异步编码，不阻塞主线程。
  void lightPublished(std::shared_ptr<const LightChunkSnapshot> snapshot);
  // 显式世界区块生命周期通知：区别于玩家视野边缘变化，可在服务端主线程回调中安全调用。
  void lightChunkLifecycle(int chunkX, int chunkZ, bool loaded);
  // 可选启用的受管世界区块驻留钩子（旧版会话从不安装）。
  // 变为驻留的区块才对网络可见；真正的受管移除会立即作废待发送队列及区块代际令牌。
  void setManagedResidencyProvider(
      std::function<bool(int, int)>,
      std::function<std::vector<std::pair<int, int>>()> ,
      bool syncImmediately = true);
  void managedChunkResidency(int chunkX, int chunkZ, bool resident);
  bool hasManagedChunk(int chunkX, int chunkZ) const;
  // 绑定指令树与运行时上下文：两者的宿主都在服务端主循环中，生命周期覆盖所有会话。
  void attachCommands(const command::Dispatcher *, const command::Context *);
  void sendCommands();
#ifdef TUFF_CARPET
  void syncCarpetSettings(int view, int simulation);
  void sendCarpetFooter(const nbt::Tag &footer);
#endif
  const std::string &currentDimensionId() const noexcept {
    return currentDimensionId_;
  }
  const std::string &currentDimensionTypeId() const noexcept {
    return currentDimensionTypeId_;
  }
  World &world() noexcept { return *world_; }
  const World &world() const noexcept { return *world_; }
  // 发送 ClientboundRespawnPacket 并将客户端区块、实体与光照跟踪状态重置到 targetWorld
  //（保留玩家实体 ID，应用跨维位置/旋转/速度并同步难度与玩家能力）。
  void switchDimension(World &targetWorld, const DimensionStem &stem,
                       Vec3 spawnPos, float yaw = 0, float pitch = 0,
                       Vec3 deltaMovement = {}, int deltaFlags = 0);
  struct RespawnDimensionTarget {
    World *world = nullptr;
    const DimensionStem *stem = nullptr;
    std::function<void(Vec3)> transferPlayerTicket;
  };
  void setRespawnDimensionResolver(
      std::function<std::optional<RespawnDimensionTarget>(std::string_view)>
          resolver) {
    respawnDimensionResolver_ = std::move(resolver);
  }
  // 发送 ClientboundTickingStatePacket / ClientboundTickingStepPacket 同步服务端 tick 速率/步进状态。
  void sendTickingState(const TickRateManager &);
  void sendTickingStep(const TickRateManager &);
  void sendDifficulty(Difficulty difficulty, bool locked = false);
  void sendGameEvent(std::uint8_t event, float param);
  void setGameMode(int mode);
  void publishRestoredInventory();
  int gameMode() const noexcept { return playerMode(); }
  bool canUseGameMasterBlocks() const noexcept;
  // 发送单条指令反馈消息（ClientboundSystemChatPacket）。
  void sendCommandMessage(const command::Message &);
  // 发送纯文本系统聊天消息（用于 /say 广播等）。
  void sendSystemChat(std::string_view text);
  // 发送玩家公屏聊天消息（ClientboundDisguisedChatPacket）。
  void sendDisguisedChat(std::string_view senderName, std::string_view message);
  // 发送富文本 NBT 组件聊天/actionbar 消息（用于 /tellraw、/title actionbar 等）。
  void sendSystemComponent(const nbt::Tag &component, bool overlay = false);
  // 发送标题控制数据包（clear/reset/title/subtitle/actionbar/times）。
  void sendTitle(const TitleBroadcast &title);
  // 服务端主动传送当前玩家到指定坐标与朝向并同步 player_position。
  void teleportPlayer(Vec3 pos, float yaw, float pitch, int deltaFlags = 0);
  // 非阻塞轮询异步 Mojang 在线正版验证结果；已由 tick() 自动调用，亦可外部显式驱动。
  void pollAsyncLogin();
  // 主动断开会话并向客户端发送断连包。
  void disconnect(const std::string &);
  void setCommandPermissionLevel(int level);
  int commandPermissionLevel() const noexcept {
    return options_.commandPermissionLevel;
  }
  const Uuid &uuid() const noexcept { return uuid_; }
  const std::vector<crypto::AuthProfileProperty> &
  loginProperties() const noexcept {
    return loginProperties_;
  }
  int latencyMs() const noexcept { return latencyMs_; }
  int effectiveViewDistance() const noexcept { return effectiveViewDistance_; }
  bool textFilteringEnabled() const noexcept { return textFilteringEnabled_; }
  bool isTransfer() const noexcept { return isTransfer_; }
  bool isCameraSelf() const noexcept {
    return cameraEntityId_ == 0 || cameraEntityId_ == options_.playerId;
  }
  void sendPlayerInfoUpdateFor(const Session &target, std::uint8_t actions);
  void sendPlayerInfoRemoveFor(const Uuid &targetUuid);
  std::vector<Bytes> takeOutput();
  // 排空尚未组帧的 OutPacket 工作项，交由网络写线程编码发送。
  std::vector<OutPacket> takeOutputItems();
  std::size_t pendingOutputCount() const noexcept { return output_.size(); }
  bool hasPendingOutput() const noexcept { return !output_.empty(); }
  Phase phase() const { return phase_; }
  bool closed() const { return phase_ == Phase::Closed; }
  bool closedByBackpressure() const noexcept { return backpressureClosed_; }
  const std::string &error() const { return error_; }
  Vec3 playerPosition() const { return playerPos(); }
  int playerId() const { return options_.playerId; }
  const std::string &username() const { return username_; }
  const std::array<ItemStack, 41> &inventory() const { return playerInventory(); }
  int openContainerId() const {
    return openContainer_ ? openContainer_->containerId : 0;
  }
  const ItemStack &carriedItem() const { return carriedItem_; }
  const std::array<ItemStack, 4> &craftingGrid() const noexcept {
    return craftingGrid_;
  }
  const ItemStack &craftingOutput() const noexcept { return craftingOutput_; }
  const std::vector<ItemStack> &unreturnedOverflowItems() const noexcept {
    return unreturnedOverflowItems_;
  }
  /// 返回因背包已满且当前区块未加载而未能归还/掉落的游标、2x2 合成格与临时菜单剩余物品。
  std::vector<ItemStack> unreturnedMenuItems() const;
  /// 在玩家重连且区块已加载后重新尝试归还/掉落上次未落盘掉落的临时菜单物品。
  void restoreUnreturnedMenuItems(const std::vector<ItemStack> &items);
  std::function<void(std::string_view)> diagnostic;
  std::function<void(std::string_view senderName,
                     const command::Message &message)>
      onCommandBroadcast;

private:
  // The world broadcast owns each send baseline through its visible pairings.
  // The last viewer leaving releases it without a global world/ID registry.
  struct TrackingState;
  struct TrackedEntity {
    std::shared_ptr<TrackingState> state;
    std::uint64_t lastSeenGeneration = 0;
  };
  using Audience = std::span<Session *const>;
  struct WorldTrackingBatch;
  void handle(const InboundPacket &);
  void handleLoginKey(const InboundPacket &);
  void finishOnlineLogin(const std::optional<crypto::AuthProfile> &profile);
  void completeLogin();
  void handleClientInformation(const InboundPacket &);
  bool keepConnectionAlive();
  void handleKeepAlive(const InboundPacket &);
  void resetMovePosition();
  bool updateAwaitingTeleport();
  bool isEntityVisibleToViewer(const Entity &e) const;
  void handleChatPacket(const InboundPacket &);
  void handleSignedChatCommandPacket(const InboundPacket &);
  void handleChatAckPacket(const InboundPacket &);
  bool shouldTrackPeers() const noexcept;
  std::vector<Session *> collectPeerSessions() const;
  Session *findPeerByEntityId(int entityId) const;
  void registerPeerSession();
  void unregisterPeerSession();
  void broadcastPeerJoin();
  void broadcastPeerLeave();
  void broadcastPeerPlayerInfoUpdate(std::uint8_t actions);
  int activeCompressionThreshold() const noexcept {
    return txCompressionActive_ ? options_.compressionThreshold : -1;
  }
  void play(const InboundPacket &);
  void join();
  void finishJoin();
  void finishRespawn();
  void resetDimensionViewState();
  void writeCommonPlayerSpawnInfo(Writer &, const std::string &dimId,
                                    int dimTypeRegistryId,
                                    std::int64_t hashedSeed, bool isFlat,
                                    int seaLevel) const;
  void writeWorldClock(Writer &, BuiltinWorldClock) const;
  void writeWorldClock(Writer &, int holderId,
                       const WorldClockState &state) const;
  void send(std::string_view name, const Writer &payload = {});
  void send(std::string_view name, Writer &&payload);
  void packet(int id, const Writer &payload = {});
  void packet(int id, Writer &&payload);
  void scalarPacket(int id, ScalarPayload payload);
  void enqueue(OutPacket packet);
  void queue(Bytes bytes);
  void queueDeferred(std::function<Bytes()> producer,
                     std::size_t retainedBytes,
                     std::function<bool()> stillValid = {});
  void acknowledge(int sequence);
  void sendBlockUpdate(Pos);
  void setSlot(int slot, ItemStack stack);
  ServerPlayerGameMode &actions();
  void encodeItemComponents(
      const ItemStack &, std::vector<std::pair<int, Writer>> &encoded) const;
  void writeExactComponents(Writer &, const ItemStack &) const;
  void writeComponentPatch(Writer &, const ItemStack &) const;
  void stack(Writer &, const ItemStack &) const;
  void syncEntities();
  bool seesCandidate(const Entity &, std::uint64_t chunk, int trackingChunks) const;
  void finishTracking();
  void trackingPacket(Audience, int id, Writer &&);
  void trackingFrame(Audience, const Bytes &);
  void sendEntitySpawn(const Entity &, TrackingState &, Audience);
  void sendEntityChanges(const Entity &, TrackingState &, Audience);
  void sendEntityDataValues(int entityId, std::span<const EntityDataEntry> entries,
                            Audience recipients = {});
  void sendEntityEquipment(const LivingEntity &, TrackingState &, Audience);
  void sendPassengers(const Entity &, TrackingState &, Audience);
  // 仅刷新可用区块集合；Play 阶段的视野数据包必须由 join() 在强制登录包之后发送，
  // 绝不能在配置完成阶段提前触发。
  void syncManagedResidency();
  void refreshChunkView(bool force = false);
  void sendChunkBatch();
  bool chunkVisible(std::pair<int, int>) const;
  bool isChunkOnTrackedBorder(int chunkX, int chunkZ) const;
  void queuePendingChunk(std::pair<int, int>);
  void expireChunk(std::pair<int, int>);
  bool hasChunk(Pos) const;
  void positionPacket(Writer &, Vec3 pos, Vec3 motion, float yaw, float pitch,
                      int relativeFlags = 0);
  void sendTeleportPosition(int relativeFlags);
  bool canInteract(Pos) const;
  bool isUnderSpawnProtection(Pos pos) const;
  void sendSpawnProtectionMessage(Pos pos);
  bool isWithinBlockInteractionRange(Pos pos, double buffer) const;
  void clearBlockDestructionProgress();
  void useItemOn(const InboundPacket &);
  void useItem(const InboundPacket &);
  void playerInteract(const InboundPacket &);
  void playerAction(const InboundPacket &);
  void creativeSlot(const InboundPacket &);
  void handleEnderOrLecternContainerClose(const InboundPacket &in);
  void handleSignUpdatePacket(const InboundPacket &in);
  void tryOpenSignEditorAfterUse(Pos pos, const BlockState &state);
  void sendSignEditorPacket(Pos pos, bool isFrontText);
  void sendExperience();
  void sendMobEffectUpdate(int entityId, const MobEffectInstance &effect,
                           bool blend = false);
  void sendMobEffectRemove(int entityId, MobEffectId id);
  void syncPlayerMobEffects();
  void syncSelfEntityData();
  void sendOverlayTranslation(std::string_view key);
  void tryPickItem(const ItemStack &wanted);
  void cancelActiveUse();
  void setLivingUseFlags(bool active, bool offHand);
  void handlePlayerDied(const DamageSource &source);
  void performRespawn();
  void switchOrRespawnDimension(World &targetWorld, const DimensionStem &stem,
                                Vec3 spawnPos, float yaw, float pitch,
                                Vec3 deltaMovement, std::uint8_t dataToKeep,
                                int deltaFlags = 0);
  void handleSetBeaconPacket(const InboundPacket &in);
  void handleSetCommandBlockPacket(const InboundPacket &in);
  void handleSetStructureBlockPacket(const InboundPacket &in);
  void handleSetJigsawBlockPacket(const InboundPacket &in);
  void handleJigsawGeneratePacket(const InboundPacket &in);
  void handleSetTestBlockPacket(const InboundPacket &in);
  void handleTestInstanceBlockActionPacket(const InboundPacket &in);
  void handleTeleportToEntityPacket(const InboundPacket &in);
  void handleSetCommandMinecartPacket(const InboundPacket &in);
  bool noBlocksAroundPlayer() const;
  void sendUpdateRecipes();
  void renameItem(const InboundPacket &);
  void containerClick(const InboundPacket &);
  void containerButtonClick(const InboundPacket &);
  void containerSlotStateChanged(const InboundPacket &);
  void containerClose(const InboundPacket &);
  void handlePlaceRecipe(const InboundPacket &);
  void registerAdminBroadcast();
  void unregisterAdminBroadcast();
  void handleVehicleInventoryContainerClose(const InboundPacket &in);
  void assertWorldThread(const char *context) const noexcept;
  void detachPlayerEntity();
  int executePlayerCommand(std::string_view line, command::Source &source);
  void runCommand(std::string_view line);
#ifdef TUFF_CARPET
  void sendCarpetPayload(const nbt::Tag &data);
  void handleCarpetPayload(std::string_view channel, Reader &in);
  std::uint64_t carpetRevision_ = 0, commandRevision_ = 0;
#endif
#ifdef TUFF_SERVUX
  friend class ServuxConnection;
  void syncServux(bool join = false);
  bool servuxPlacementEnabled();
  void handleServuxPayload(std::string_view channel, Reader &in);
  struct ServuxState {
    std::shared_ptr<servux::Job> job;
    std::shared_ptr<servux::LitematicaLink> litematica;
    std::uint64_t revision = 0;
    unsigned subscriptions = 0, modern = 0, budget = 0;
    unsigned bulkBudget = 0, structureLimit = 0;
    std::uint64_t nextRecipes = 0, nextStructures = 0;
    std::string dimension;
    int rain = -1, thunder = -1, clear = -1;
    Pos spawn{};
    std::string spawnDimension;
    int chunkX = 0, chunkZ = 0;
  } servux_;
#endif
  void sendSuggestions(int requestId, std::string_view line);
  World *homeWorld_;
  const ProtocolData &data_;
  ServerOptions options_;
  std::thread::id worldThreadId_;
  bool worldDetached_ = false;
  bool backpressureClosed_ = false;
  bool transferringDimension_ = false;
  bool peerRegistered_ = false;
  bool joinedPeerNotified_ = false;
  bool leaveHookNotified_ = false;
  struct UuidHash {
    std::size_t operator()(const Uuid &u) const noexcept {
      std::size_t h = 14695981039346656037ull;
      for (std::uint8_t b : u) {
        h ^= b;
        h *= 1099511628211ull;
      }
      return h;
    }
  };
  phmap::flat_hash_map<int, Uuid> knownPlayerInfo_;
  phmap::flat_hash_set<Uuid, UuidHash> knownTabUuids_;
  std::string currentDimensionId_;
  std::string currentDimensionTypeId_;
  const command::Dispatcher *commands_ = nullptr;
  const command::Context *commandContext_ = nullptr;
  const WorldClocks *worldClocks_ = nullptr;
  bool advanceTime_ = true;
  enum class LoginState { Hello, Key, Verifying, Finished };
  LoginState loginState_ = LoginState::Hello;
  std::optional<crypto::AsyncAuthRequest> asyncAuth_;
  bool awaitingKnownPacks_ = false, finishSent_ = false,
       teleportPending_ = true;
  bool isTransfer_ = false;
  int loginTicks_ = 0;
  int playTickCount_ = 0;
  Vec3 firstGoodPos_{};
  Vec3 lastGoodPos_{};
  int receivedMovePackets_ = 0;
  int knownMovePackets_ = 0;
  std::optional<Vec3> awaitingTeleportPos_;
  int awaitingTeleportFlags_ = 0;
  int awaitingTeleportTime_ = 0;
  int cameraEntityId_ = 0;
  struct LastDeathLocation {
    std::string dimensionId;
    Pos pos{};
  };
  std::optional<LastDeathLocation> lastDeathLocation_;
  bool rxCompressionActive_ = false, txCompressionActive_ = false,
       encryptionEnabled_ = false;
  std::array<std::uint8_t, 4> challenge_{};
  std::shared_ptr<const crypto::RsaKeyPair> rsaKeyPair_;
  std::vector<crypto::AuthProfileProperty> loginProperties_;
  std::optional<crypto::Aes128Cfb8> txCipher_;
  std::optional<std::array<std::uint8_t, 16>> pendingRxKey_;
  bool pendingShift_ = false;
  bool playerShift() const noexcept {
    return playerEntity_ ? playerEntity_->isShiftKeyDown() : pendingShift_;
  }
  int effectiveViewDistance_ = 3;
  std::string clientLanguage_ = "en_us";
  int clientViewDistance_ = 3;
  int chatVisibility_ = 0;
  bool chatColors_ = true;
  std::uint8_t playerModelCustomisation_ = 0;
  int playerMainHand_ = 1;
  bool textFilteringEnabled_ = false;
  bool allowsListing_ = true;
  int particleStatus_ = 0;
  int latencyMs_ = 0;
  bool hasLatencySample_ = false;
  std::uint64_t configuredBlockTagRevision_ = 0;
  std::unique_ptr<InboundStream> embeddedInput_;
  std::vector<OutPacket> output_;
  std::size_t outputBytes_ = 0;
  std::string username_, error_;
  Uuid uuid_{};
  Vec3 respawnMotion_{};
  float pendingYaw_ = 0, pendingPitch_ = 0;
  float &playerYaw() noexcept { return playerEntity_ ? playerEntity_->yaw : pendingYaw_; }
  float &playerPitch() noexcept { return playerEntity_ ? playerEntity_->pitch : pendingPitch_; }
  float playerYaw() const noexcept { return playerEntity_ ? playerEntity_->yaw : pendingYaw_; }
  float playerPitch() const noexcept { return playerEntity_ ? playerEntity_->pitch : pendingPitch_; }
  struct ActiveItemUse {
    int handSlot = -1;
    std::int64_t startTick = 0;
    std::string itemId;
    int useDurationTicks = 0;
    bool isConsumable = false;
    Pos targetBlockPos{};
    Direction targetBlockFace = Direction::Up;
    bool hasTargetBlock = false;
  };
  std::optional<ActiveItemUse> activeUse_;
  std::uint64_t lastSelfDataRevision_ = 0;
  float lastSentHealth_ = -1.0f;
  int lastSentFoodLevel_ = -1;
  float lastSentSaturation_ = -1.0f;
  bool hasSentHealth_ = false;
  bool wasSleeping_ = false;
  std::function<std::optional<RespawnDimensionTarget>(std::string_view)>
      respawnDimensionResolver_;
  std::unique_ptr<ServerPlayerGameMode> protocolGameMode_;
  phmap::flat_hash_map<int, TrackedEntity> trackedEntities_;
  std::vector<Entity *> entityScanScratch_;
  std::vector<int> removedEntityIdsScratch_;
  struct ChangedBlock {
    std::uint64_t section;
    std::uint32_t order;
    std::uint16_t local;
  };
  std::vector<ChangedBlock> changedBlocks_;
  phmap::flat_hash_set<std::uint64_t> availableChunks_, sentChunks_;
  std::deque<std::pair<int, int>> pendingChunks_;
  phmap::flat_hash_set<std::uint64_t> awaitingLightChunks_;
  std::function<bool(int, int)> managedResidency_;
  std::function<std::vector<std::pair<int, int>>()> managedChunks_;
  phmap::flat_hash_set<std::uint64_t> managedPendingResidency_;
  phmap::flat_hash_map<std::uint64_t, std::shared_ptr<std::atomic<bool>>>
      chunkGenerations_;
  // 独立维护的逐层（方块光/天空光）增量基准：仅保存层版本号、区块尺寸以及
  // 光照工作线程提供的脏区段元数据；页内容变为可变后绝不在主线程做字节级差分。
  phmap::flat_hash_map<std::uint64_t, LightLayerVersion> sentChunkBlockLight_;
  phmap::flat_hash_map<std::uint64_t, LightLayerVersion> sentChunkSkyLight_;
  std::optional<std::pair<int, int>> chunkCenter_;
  bool inSendChunkBatch_ = false;
  bool joinPositionPending_ = false;
  bool respawning_ = false;
  int pendingTeleportId_ = 1;
  float desiredChunksPerTick_ = 9.0f;
  float batchQuota_ = 0.0f;
  int unacknowledgedBatches_ = 0;
  int maxUnacknowledgedBatches_ = 1;
  std::int64_t lastChunkQuotaTick_ = -1;
  int dropSpam_ = 0;
  bool clientIsFloating_ = false;
  int aboveGroundTickCount_ = 0;
  std::int64_t connectionTicks_ = 0, keepAliveSent_ = 0;
  std::chrono::steady_clock::time_point keepAliveLastWall_{};
  std::chrono::steady_clock::time_point keepAliveSentWall_{};
  std::uint64_t syncGeneration_ = 0;
  std::optional<std::int64_t> keepAlive_;
};
} // namespace tuff::net
