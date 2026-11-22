#include "redstone/world/entity/ai/control/jump_control.hpp"
#include "redstone/world/entity/mob.hpp"

namespace redstone {

JumpControl::JumpControl(Mob &mob) : mob_(mob) {}

void JumpControl::tick() {
  mob_.jumping = jump_;
  jump_ = false;
}

} // namespace redstone
