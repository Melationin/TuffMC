#pragma once
// Internal declarations connecting sculk_entities.cpp to block_entity.cpp's registry table.

#include "redstone/world/block/entity/block_entity.hpp"

namespace redstone::sculk_detail {

std::shared_ptr<BlockEntity> createSculkSensor(Pos pos,
                                               const BlockState &state);
std::shared_ptr<BlockEntity> createCalibratedSculkSensor(
    Pos pos, const BlockState &state);
void sculkSensorSave(const BlockEntity &be, nbt::Tag &out);
void sculkSensorLoad(BlockEntity &be, const nbt::Tag &in);
void sculkSensorTickServer(World &world, Pos pos, const BlockState &state,
                           BlockEntity &be);
void sculkSensorOnAttach(World &world, BlockEntity &be);
void sculkSensorOnDetach(World &world, BlockEntity &be);
int sculkSensorAnalogOutput(World &world, Pos pos, const BlockState &state,
                            const BlockEntity &be);

std::shared_ptr<BlockEntity> createSculkShrieker(Pos pos,
                                                 const BlockState &state);
void sculkShriekerSave(const BlockEntity &be, nbt::Tag &out);
void sculkShriekerLoad(BlockEntity &be, const nbt::Tag &in);
void sculkShriekerPreRemove(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be, bool dropItems);
void sculkShriekerTickServer(World &world, Pos pos, const BlockState &state,
                             BlockEntity &be);
void sculkShriekerOnAttach(World &world, BlockEntity &be);
void sculkShriekerOnDetach(World &world, BlockEntity &be);

std::shared_ptr<BlockEntity> createSculkCatalyst(Pos pos,
                                                 const BlockState &state);
void sculkCatalystSave(const BlockEntity &be, nbt::Tag &out);
void sculkCatalystLoad(BlockEntity &be, const nbt::Tag &in);
void sculkCatalystTickServer(World &world, Pos pos, const BlockState &state,
                             BlockEntity &be);
void sculkCatalystOnAttach(World &world, BlockEntity &be);
void sculkCatalystOnDetach(World &world, BlockEntity &be);

} // namespace redstone::sculk_detail
