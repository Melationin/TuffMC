#pragma once

// These declarations only describe a plan. The regular compiler sees ordinary C++.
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
