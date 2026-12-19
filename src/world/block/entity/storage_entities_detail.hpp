#pragma once
// Batch 5 内部头：把 13 种「存储型」方块实体的描述表回调暴露给
// `block_entity.cpp` 的 `constexpr kTypeDescs` 表。
//
// 存在的唯一原因是 `kTypeDescs` 必须是 `constexpr auto`（用编译期断言校验
// "表下标 == uint8_t(BlockEntityType)"），因此条目的函数指针必须能在常量表达式里出现；
// 而 `std::make_shared` / `nbt` 操作都不是 constexpr。把"取函数地址"与"函数体实现"分开，
// 就能同时满足两点：表是 constexpr 的，实现是普通运行期代码。
//
// 本头文件不属于公共 API，只在 `world/block/entity` 内部使用。
#include "tuff/world/block/entity/block_entity.hpp"

#include <memory>
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/item/item_stack.hpp"
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
struct BlockRef;
class Random;
class Entity;
class LivingEntity;
class ServerPlayer;
class Block;
struct BlockPlaceContext;
struct BlockUseContext;
struct DamageSource;
struct ExplosionHitContext;
LivingEntity *explosionBlockIndirectSource(World &world,
                                           const ExplosionHitContext &ctx);
void defaultExplosionDestroy(World &world, Pos pos, const BlockState &state,
                             const ExplosionHitContext &ctx);
} // namespace tuff

namespace tuff::storage_detail {

// `BlockEntityTypeDesc::CreateFn`
std::shared_ptr<BlockEntity> createSign(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createHangingSign(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createBanner(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createSkull(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createBed(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createCampfire(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createBeehive(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createLectern(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createJukebox(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createDecoratedPot(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createChiseledBookshelf(Pos pos,
                                                     const BlockState &state);
std::shared_ptr<BlockEntity> createShelf(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createBrushable(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createCopperGolemStatue(Pos pos,
                                                     const BlockState &state);
std::shared_ptr<BlockEntity> createBell(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createEnderChest(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createEndGateway(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createDaylightDetector(Pos pos,
                                                    const BlockState &state);
std::shared_ptr<BlockEntity> createEnchantingTable(Pos pos,
                                                   const BlockState &state);
std::shared_ptr<BlockEntity> createBeacon(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createEndPortal(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createSpawner(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createCreakingHeart(Pos pos,
                                                 const BlockState &state);
std::shared_ptr<BlockEntity> createConduit(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createTrialSpawner(Pos pos,
                                                const BlockState &state);
std::shared_ptr<BlockEntity> createVault(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createCommandBlock(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createStructureBlock(Pos pos,
                                                  const BlockState &state);
std::shared_ptr<BlockEntity> createJigsaw(Pos pos, const BlockState &state);

// `BlockEntityTypeDesc::SaveAdditionalFn` / `LoadAdditionalFn`
void signSave(const BlockEntity &be, nbt::Tag &out);
void signLoad(BlockEntity &be, const nbt::Tag &in);
void bannerSave(const BlockEntity &be, nbt::Tag &out);
void bannerLoad(BlockEntity &be, const nbt::Tag &in);
void skullSave(const BlockEntity &be, nbt::Tag &out);
void skullLoad(BlockEntity &be, const nbt::Tag &in);
void bedSave(const BlockEntity &be, nbt::Tag &out);
void bedLoad(BlockEntity &be, const nbt::Tag &in);
void campfireSave(const BlockEntity &be, nbt::Tag &out);
void campfireLoad(BlockEntity &be, const nbt::Tag &in);
void beehiveSave(const BlockEntity &be, nbt::Tag &out);
void beehiveLoad(BlockEntity &be, const nbt::Tag &in);
void lecternSave(const BlockEntity &be, nbt::Tag &out);
void lecternLoad(BlockEntity &be, const nbt::Tag &in);
void jukeboxSave(const BlockEntity &be, nbt::Tag &out);
void jukeboxLoad(BlockEntity &be, const nbt::Tag &in);
void decoratedPotSave(const BlockEntity &be, nbt::Tag &out);
void decoratedPotLoad(BlockEntity &be, const nbt::Tag &in);
void chiseledBookshelfSave(const BlockEntity &be, nbt::Tag &out);
void chiseledBookshelfLoad(BlockEntity &be, const nbt::Tag &in);
void shelfSave(const BlockEntity &be, nbt::Tag &out);
void shelfLoad(BlockEntity &be, const nbt::Tag &in);
void brushableSave(const BlockEntity &be, nbt::Tag &out);
void brushableLoad(BlockEntity &be, const nbt::Tag &in);
void copperGolemStatueSave(const BlockEntity &be, nbt::Tag &out);
void copperGolemStatueLoad(BlockEntity &be, const nbt::Tag &in);
void bellSave(const BlockEntity &be, nbt::Tag &out);
void bellLoad(BlockEntity &be, const nbt::Tag &in);
void enderChestSave(const BlockEntity &be, nbt::Tag &out);
void enderChestLoad(BlockEntity &be, const nbt::Tag &in);
void endGatewaySave(const BlockEntity &be, nbt::Tag &out);
void endGatewayLoad(BlockEntity &be, const nbt::Tag &in);
void daylightDetectorSave(const BlockEntity &be, nbt::Tag &out);
void daylightDetectorLoad(BlockEntity &be, const nbt::Tag &in);
void enchantingTableSave(const BlockEntity &be, nbt::Tag &out);
void enchantingTableLoad(BlockEntity &be, const nbt::Tag &in);
void beaconSave(const BlockEntity &be, nbt::Tag &out);
void beaconLoad(BlockEntity &be, const nbt::Tag &in);
// `getUpdateTag` = `saveCustomOnly`：本类型没有 metadata 键，直接复用 saveAdditional。
bool beaconBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
void endPortalSave(const BlockEntity &be, nbt::Tag &out);
void endPortalLoad(BlockEntity &be, const nbt::Tag &in);
void spawnerSave(const BlockEntity &be, nbt::Tag &out);
void spawnerLoad(BlockEntity &be, const nbt::Tag &in);
void creakingHeartSave(const BlockEntity &be, nbt::Tag &out);
void creakingHeartLoad(BlockEntity &be, const nbt::Tag &in);
void conduitSave(const BlockEntity &be, nbt::Tag &out);
void conduitLoad(BlockEntity &be, const nbt::Tag &in);
void trialSpawnerSave(const BlockEntity &be, nbt::Tag &out);
void trialSpawnerLoad(BlockEntity &be, const nbt::Tag &in);
// `getUpdateTag` = `saveCustomOnly`：本类型没有 metadata 键，直接复用 saveAdditional。
bool conduitBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
// `getUpdateTag` = `TrialSpawnerStateData.getUpdateTag(state)`：ACTIVE 时带
// `next_mob_spawns_at`，有 nextSpawnData 时带 `spawn_data`（不含其它持久字段）。
bool trialSpawnerBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
void vaultSave(const BlockEntity &be, nbt::Tag &out);
void vaultLoad(BlockEntity &be, const nbt::Tag &in);
void commandBlockSave(const BlockEntity &be, nbt::Tag &out);
void commandBlockLoad(BlockEntity &be, const nbt::Tag &in);
void structureBlockSave(const BlockEntity &be, nbt::Tag &out);
void structureBlockLoad(BlockEntity &be, const nbt::Tag &in);
// StructureBlockEntity.getUpdateTag = saveCustomOnly（无额外 metadata 键）。
bool structureBlockBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
void jigsawSave(const BlockEntity &be, nbt::Tag &out);
void jigsawLoad(BlockEntity &be, const nbt::Tag &in);
// JigsawBlockEntity.getUpdateTag = saveCustomOnly（7 个字段全部同步）。
bool jigsawBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
// StructureBlock.neighborChanged：上升沿触发 SAVE/LOAD（CORNER/DATA 无操作）。
void structureBlockNeighborChanged(World &world, Pos pos, const BlockState &state,
                                   const BlockRef &source, bool movedByPiston);
// CommandBlock.getAnalogOutputSignal：Math.min(successCount, 15)。
int commandBlockAnalogOutput(World &world, Pos pos, const BlockState &state,
                             const BlockEntity &be);
// `CommandBlock.neighborChanged` / `CommandBlock.tick` / 链式执行与比较器输出。
void commandBlockOnAttach(World &world, BlockEntity &be);
void commandBlockOnPlace(World &world, Pos pos, const BlockState &state,
                         const BlockState &oldState, bool movedByPiston);
void commandBlockNeighborChanged(World &world, Pos pos, const BlockState &state,
                                 const BlockRef &source, bool movedByPiston);
void commandBlockTick(World &world, Pos pos, const BlockState &state,
                      Random &random);
// `getUpdateTag`：只写 `shared_data`（`VaultBlockEntity.getUpdateTag`）。
bool vaultBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
// `VaultBlockEntity.Server.tick`：4 状态 FSM、连接玩家刷新与奖励弹射。
void vaultTickServer(World &world, Pos pos, const BlockState &state,
                     BlockEntity &be);

// `BlockEntityTypeDesc::PreRemoveSideEffectsFn`
void signPreRemove(World &world, Pos pos, const BlockState &state,
                   BlockEntity &be, bool dropItems);
void bannerPreRemove(World &world, Pos pos, const BlockState &state,
                     BlockEntity &be, bool dropItems);
void skullPreRemove(World &world, Pos pos, const BlockState &state,
                    BlockEntity &be, bool dropItems);
void bedPreRemove(World &world, Pos pos, const BlockState &state,
                  BlockEntity &be, bool dropItems);
void campfirePreRemove(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be, bool dropItems);
void beehivePreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems);
void lecternPreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems);
void jukeboxPreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems);
void decoratedPotPreRemove(World &world, Pos pos, const BlockState &state,
                           BlockEntity &be, bool dropItems);
void chiseledBookshelfPreRemove(World &world, Pos pos, const BlockState &state,
                                BlockEntity &be, bool dropItems);
void shelfPreRemove(World &world, Pos pos, const BlockState &state,
                    BlockEntity &be, bool dropItems);
void brushablePreRemove(World &world, Pos pos, const BlockState &state,
                        BlockEntity &be, bool dropItems);
void copperGolemStatuePreRemove(World &world, Pos pos, const BlockState &state,
                                BlockEntity &be, bool dropItems);
void bellPreRemove(World &world, Pos pos, const BlockState &state,
                   BlockEntity &be, bool dropItems);
void creakingHeartPreRemove(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be, bool dropItems);
// `BeaconBlockEntity.setRemoved`：光柱仍激活时播放 BEACON_DEACTIVATE。
void beaconPreRemove(World &world, Pos pos, const BlockState &state,
                     BlockEntity &be, bool dropItems);

// `BlockEntityTypeDesc::AnalogOutputFn`
int lecternAnalogOutput(World &world, Pos pos, const BlockState &state,
                        const BlockEntity &be);
int jukeboxAnalogOutput(World &world, Pos pos, const BlockState &state,
                        const BlockEntity &be);
int chiseledBookshelfAnalogOutput(World &world, Pos pos,
                                  const BlockState &state,
                                  const BlockEntity &be);
int decoratedPotAnalogOutput(World &world, Pos pos, const BlockState &state,
                             const BlockEntity &be);
int creakingHeartAnalogOutput(World &world, Pos pos, const BlockState &state,
                              const BlockEntity &be);

// `BlockEntityTypeDesc::TickServerFn`（营火：点燃时烹饪，熄灭时回退进度）
void campfireTickServer(World &world, Pos pos, const BlockState &state,
                        BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（唱片机：推进播放位置）
void jukeboxTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（钟：推进摇铃计时）
void bellTickServer(World &world, Pos pos, const BlockState &state,
                    BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（末地折跃门：推进 age 与传送冷却）
void endGatewayTickServer(World &world, Pos pos, const BlockState &state,
                          BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（阳光探测器：每 20 刻重算 POWER）
void daylightDetectorTickServer(World &world, Pos pos, const BlockState &state,
                                BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（刷怪笼：对应 `BaseSpawner.serverTick`）
void spawnerTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（嘎枝之心：`CreakingHeartBlockEntity.serverTick`）
void creakingHeartTickServer(World &world, Pos pos, const BlockState &state,
                             BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（潮涌核心：`ConduitBlockEntity.serverTick`）
void conduitTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（信标：`BeaconBlockEntity.tick`）。
void beaconTickServer(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be);
// `BlockEntityTypeDesc::TickServerFn`（试炼刷怪笼：`TrialSpawner.tickServer`）。
void trialSpawnerTickServer(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be);

// `BlockEntityTypeDesc::TriggerEventFn`
bool decoratedPotTriggerEvent(World &world, Pos pos, const BlockState &state,
                              BlockEntity &be, int type, int data);
bool bellTriggerEvent(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, int type, int data);
bool enderChestTriggerEvent(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be, int type, int data);
bool endGatewayTriggerEvent(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be, int type, int data);
bool spawnerTriggerEvent(World &world, Pos pos, const BlockState &state,
                         BlockEntity &be, int type, int data);


// Internal cross-TU helpers shared across storage_entities*.cpp
using Uuid4 = std::array<std::int32_t, 4>;

inline constexpr std::array<PropertyKind, 6> kBookshelfSlotProps{
    PropertyKind::Slot0Occupied, PropertyKind::Slot1Occupied,
    PropertyKind::Slot2Occupied, PropertyKind::Slot3Occupied,
    PropertyKind::Slot4Occupied, PropertyKind::Slot5Occupied,
};

struct LoadedSpawnerEntity {
  std::shared_ptr<Entity> entity;
  std::vector<std::shared_ptr<Entity>> owned;
  bool hasNoConfiguration = false;
};

bool tagHasText(const nbt::Tag &tag);
bool sameStack(const ItemStack &a, const ItemStack &b);
std::string dyeColorNameFromItem(std::string_view itemId);
const nbt::Tag *signLineClickEvent(const nbt::Tag &line);
bool isHiveFireBlock(const BlockState &state);
void applySpawnDataEquipment(World &world, Mob &mob,
                             const nbt::Tag &spawnData);
LoadedSpawnerEntity loadSpawnedEntity(World &world, const nbt::Tag &spawnData,
                                      std::string_view entityId, Vec3 spawnPos);

nbt::Tag encodeUuidList(const std::vector<Uuid4> &list);
std::vector<Uuid4> decodeUuidList(const nbt::Tag *tag);
std::optional<Vec3> spawnDataPosition(const nbt::Tag &spawnData);
const nbt::Tag *pickWeightedData(World &world, const nbt::Tag &list);
std::int64_t blockPosAsLong(Pos pos) noexcept;

void jukeboxApplyItemChange(World &world, Pos pos, const BlockState &state,
                            JukeboxBlockEntity &jukebox, ItemStack next,
                            bool emitGameEvent);
ServerPlayer *playerByUuid(World &world, const std::array<std::int32_t, 4> &uuid);
bool vaultUseItemOn(World &world, Pos pos, const BlockState &state,
                    const BlockUseContext &ctx);
void creakingHeartRemoveProtector(World &world, CreakingHeartBlockEntity &heart,
                                  const DamageSource *damageSource);
bool isCreakingHeartWorldActive(const World &world);
BlockState creakingHeartUpdateState(const BlockState &state, const World &world,
                                    Pos pos);
std::optional<BlockState>
creakingHeartGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx);
BlockState creakingHeartUpdateShape(World &world, Pos pos,
                                    const BlockState &state, Direction, Pos,
                                    const BlockState &);
void creakingHeartTick(World &world, Pos pos, const BlockState &state,
                       Random &);
void creakingHeartAffectNeighborsAfterRemoval(World &world, Pos pos,
                                              const BlockState &state, bool);
void creakingHeartPlayerWillDestroy(World &world, Pos pos,
                                    const BlockState &state, bool creative);
void creakingHeartOnExplosionHit(World &world, Pos pos, const BlockState &state,
                                 const ExplosionHitContext &ctx);

} // namespace tuff::storage_detail
