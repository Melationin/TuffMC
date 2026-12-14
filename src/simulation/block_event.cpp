#include "tuff/simulation/block_event.hpp"
#include "tuff/simulation/block_event_queue.hpp"

#include <cstdint>

namespace tuff {

std::size_t BlockEventHash::operator()(const BlockEvent &event) const {
  const auto posHash =
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(event.pos.x)) *
       0x9E3779B97F4A7C15ull) ^
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(event.pos.y)) *
       0xC2B2AE3D27D4EB4Full) ^
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(event.pos.z)) *
       0x165667B19E3779F9ull);
  std::size_t hash =
      static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(event.block.block()));
  hash ^= static_cast<std::size_t>(posHash ^ (posHash >> 32));
  hash ^= static_cast<std::size_t>(event.type) * 0x9E3779B1u;
  hash ^= static_cast<std::size_t>(event.data) * 0x85EBCA6Bu;
  return hash;
}

} // namespace tuff
