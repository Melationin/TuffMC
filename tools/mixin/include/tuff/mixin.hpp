#pragma once

namespace mx {
// A single synchronous handler borrows per-invocation storage. The generated
// code, not the handler, performs the return from the enclosing function.
class Callback {
public:
  struct State {
    bool cancelled = false;
  };
  explicit Callback(State &state) noexcept : state_(state) {}
  Callback(const Callback &) = delete;
  void cancel() noexcept { state_.cancelled = true; }
  bool cancelled() const noexcept { return state_.cancelled; }

private:
  State &state_;
};

template <typename T> class CallbackReturn {
public:
  struct State {
    bool cancelled = false;
    T value{};
  };
  explicit CallbackReturn(State &state) noexcept : state_(state) {}
  CallbackReturn(const CallbackReturn &) = delete;
  void cancel_with(T value) noexcept {
    state_.value = value;
    state_.cancelled = true;
  }
  bool cancelled() const noexcept { return state_.cancelled; }

private:
  State &state_;
};
} // namespace mx

// The regular compiler sees ordinary C++.
#if defined(TUFF_MIXIN_ANALYSIS) && defined(__clang__)
#define TUFF_MX_MARK(kind, ...) [[clang::annotate("tuff:" kind ":" #__VA_ARGS__)]]
#else
#define TUFF_MX_MARK(kind, ...)
#endif
#define TUFF_MIXIN(...) TUFF_MX_MARK("type", __VA_ARGS__)
#define TUFF_FILE(...) TUFF_MX_MARK("file", __VA_ARGS__)
#define TUFF_INJECT(...) TUFF_MX_MARK("inject", __VA_ARGS__)
#define TUFF_WRAP_OPERATION(...) TUFF_MX_MARK("wrap", __VA_ARGS__)
#define TUFF_MODIFY_RETURN_VALUE(...) TUFF_MX_MARK("modify_return", __VA_ARGS__)
// Discouraged exclusive edits. Recognized for conflict diagnostics only.
#define TUFF_REDIRECT(...) TUFF_MX_MARK("redirect", __VA_ARGS__)
#define TUFF_OVERWRITE(...) TUFF_MX_MARK("overwrite", __VA_ARGS__)
