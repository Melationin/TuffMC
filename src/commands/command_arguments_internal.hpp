#pragma once
#include "tuff/commands/command_arguments.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tuff::command::arg_detail {

std::optional<std::array<std::int32_t, 4>> parseUuidString(std::string_view s,
                                                           std::string &canon);
std::optional<std::int32_t> parseRgbColorTag(const nbt::Tag &tag);
std::optional<std::int32_t> parseArgbColorTag(const nbt::Tag &tag);
double tagAsDouble(const nbt::Tag &t, double fallback = 0.0) noexcept;
std::optional<BlockState> parseBlockStateFromNbt(const nbt::Tag &tag);

} // namespace tuff::command::arg_detail
