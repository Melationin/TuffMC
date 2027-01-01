#pragma once
#include "../bridge/action.hpp"
#include "tuff/network/wire.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace tuff::plugin {
// One draft per invocation, not per event. Borrowed TpEvent strings stay
// valid until the listener has returned, even across multiple modify calls.
class Edits {
  Action &action_;
  const TpEvent &event_;
  uint32_t fields_{}, flags_{};
  double value_{};
  std::array<double,3> destination_{};
  std::string text_, data_;
public:
  Edits(Action &action, const TpEvent &event) : action_(action), event_(event) {}

  TpStatus stage(const TpEdit &patch) {
    auto fields = patch.fields;
    if (!fields) return TP_INVALID;
    if (fields & ~event_.editable) return TP_DENIED;
    if (fields & TP_EDIT_VALUE) {
      if (!std::isfinite(patch.value) || patch.value < action_.minValue ||
          patch.value > action_.maxValue) return TP_INVALID;
    }
    if (fields & TP_EDIT_DESTINATION) {
      for (double v : patch.destination)
        if (!std::isfinite(v) || std::abs(v) > 30000000.) return TP_INVALID;
    }
    // Construct before modifying the pending draft. Invalid patches are atomic.
    std::string text, data;
    if (fields & TP_EDIT_TEXT) {
      if (patch.text.size > 4096 || (patch.text.size && !patch.text.data)) return TP_INVALID;
      if (patch.text.size) text.assign(patch.text.data, patch.text.size);
      if (text.find(char(0)) != text.npos) return TP_INVALID;
      if (event_.kind == TP_CHAT || event_.kind == TP_COMMAND) {
        if (text.empty() || std::any_of(text.begin(), text.end(), [](unsigned char c) {
              return c < 0x20 || c == 0x7f;
            })) return TP_INVALID;
        // Use the same UTF-8 and UTF-16 unit validation as network input.
        try {
          net::Writer encoded;
          encoded.string(text);
          (void)net::Reader(encoded.data).string(event_.kind == TP_CHAT ? 256 : 4096);
        } catch (const net::ProtocolError &) {
          return TP_INVALID;
        }
      }
    }
    if (fields & TP_EDIT_DATA) {
      if (patch.data.size > 32767 || (patch.data.size && !patch.data.data)) return TP_INVALID;
      if (patch.data.size) data.assign(patch.data.data, patch.data.size);
    }
    if (fields & TP_EDIT_TEXT) text_.swap(text);
    if (fields & TP_EDIT_DATA) data_.swap(data);
    if (fields & TP_EDIT_FLAGS) flags_ = patch.flags;
    if (fields & TP_EDIT_VALUE) value_ = patch.value;
    if (fields & TP_EDIT_DESTINATION) std::copy_n(patch.destination, 3, destination_.begin());
    fields_ |= fields;
    return TP_OK;
  }
  void commit() noexcept {
    if (fields_ & TP_EDIT_TEXT) action_.text.swap(text_);
    if (fields_ & TP_EDIT_DATA) action_.data.swap(data_);
    if (fields_ & TP_EDIT_FLAGS) action_.flags = flags_;
    if (fields_ & TP_EDIT_VALUE) action_.value = value_;
    if (fields_ & TP_EDIT_DESTINATION) action_.destination = destination_;
  }
};
} // namespace tuff::plugin
