#include "tuff/world/entity/ai/control/jump_control.hpp"
#include "tuff/world/entity/mob_base.hpp"

namespace tuff {

JumpControl::JumpControl(Mob &mob) : mob_(mob) {}

void JumpControl::tick() {
  mob_.jumping = jump_;
  jump_ = false;
}

} // namespace tuff
