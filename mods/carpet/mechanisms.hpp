#pragma once

#ifdef TUFF_CARPET
#include <string>

namespace tuff {
class World;
class BlockState;
struct Pos;

namespace carpet {
inline std::string chainStone = "false";
inline std::string renewableCoral = "false";
inline int updateSuppressionBlock = -1;

bool growCoral(World &world, Pos origin, const BlockState &state, int variant);
} // namespace carpet
} // namespace tuff
#endif
