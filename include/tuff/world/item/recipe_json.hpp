#pragma once
#include <tuff/core/json.hpp>
#include <tuff/core/nbt.hpp>
#include <optional>

namespace tuff {
std::optional<nbt::Tag> recipeJsonToNbt(JsonVal node);
}
