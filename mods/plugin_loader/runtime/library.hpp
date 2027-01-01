#pragma once

#include "catalog.hpp"
#include <tuff_plugin/abi.h>

namespace tuff::plugin {

std::pair<size_t, size_t> residentImages();
bool supports(std::string_view capability) noexcept;

class Library {
public:
  explicit Library(const Package &p);
  Library(const Library &) = delete;
  Library &operator=(const Library &) = delete;

  const TpPlugin &descriptor() const noexcept { return descriptor_; }

private:
  // Own the validated metadata. Descriptor views point into these strings.
  std::string id_, version_;
  TpPlugin descriptor_{};
};

} // namespace tuff::plugin
