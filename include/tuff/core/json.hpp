#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

struct yyjson_doc;
struct yyjson_val;
struct yyjson_mut_doc;
struct yyjson_mut_val;

namespace tuff {

namespace detail {
const yyjson_val *jsonArrFirst(const yyjson_val *arr) noexcept;
const yyjson_val *jsonArrNext(const yyjson_val *cur) noexcept;
const yyjson_val *jsonObjFirst(const yyjson_val *obj) noexcept;
const yyjson_val *jsonObjNext(const yyjson_val *key) noexcept;
std::string_view jsonObjKey(const yyjson_val *key) noexcept;
const yyjson_val *jsonObjVal(const yyjson_val *key) noexcept;
void jsonDocFree(yyjson_doc *doc) noexcept;
void jsonMutDocFree(yyjson_mut_doc *doc) noexcept;
} // namespace detail

// Lightweight non-owning view of a parsed yyjson value (8 bytes).
class JsonVal {
public:
  constexpr JsonVal() noexcept = default;
  constexpr explicit JsonVal(const yyjson_val *val) noexcept : val_(val) {}

  constexpr explicit operator bool() const noexcept { return val_ != nullptr; }
  constexpr bool valid() const noexcept { return val_ != nullptr; }
  constexpr const yyjson_val *raw() const noexcept { return val_; }

  bool isNull() const noexcept;
  bool isBool() const noexcept;
  bool isNumber() const noexcept;
  bool isInt() const noexcept;
  bool isString() const noexcept;
  bool isArray() const noexcept;
  bool isObject() const noexcept;

  bool asBool(bool fallback = false) const noexcept;
  std::optional<std::int64_t> tryInt64() const noexcept;
  std::optional<std::int32_t> tryInt32() const noexcept;
  std::optional<double> tryDouble() const noexcept;
  std::int64_t asInt64(std::int64_t fallback = 0) const noexcept;
  int asInt(int fallback = 0) const noexcept;
  double asDouble(double fallback = 0.0) const noexcept;
  std::string_view asStringView() const noexcept;
  std::string asString() const;

  std::size_t size() const noexcept;
  bool empty() const noexcept { return size() == 0; }

  JsonVal operator[](std::string_view key) const noexcept;
  JsonVal find(std::string_view key) const noexcept { return (*this)[key]; }
  bool contains(std::string_view key) const noexcept {
    return static_cast<bool>((*this)[key]);
  }
  JsonVal at(std::size_t index) const noexcept;

  std::string serialize(bool pretty = false) const;

  class ArrayIterator {
  public:
    constexpr ArrayIterator() noexcept = default;
    constexpr ArrayIterator(const yyjson_val *cur, std::size_t left) noexcept
        : cur_(cur), left_(left) {}

    JsonVal operator*() const noexcept { return JsonVal(cur_); }
    ArrayIterator &operator++() noexcept {
      if (left_ > 0) {
        --left_;
        cur_ = left_ > 0 ? detail::jsonArrNext(cur_) : nullptr;
      }
      return *this;
    }
    bool operator!=(const ArrayIterator &o) const noexcept {
      return left_ != o.left_;
    }

  private:
    const yyjson_val *cur_ = nullptr;
    std::size_t left_ = 0;
  };

  class ArrayRange {
  public:
    explicit ArrayRange(const yyjson_val *arr, std::size_t n) noexcept
        : first_(n > 0 ? detail::jsonArrFirst(arr) : nullptr), count_(n) {}
    ArrayIterator begin() const noexcept { return ArrayIterator(first_, count_); }
    ArrayIterator end() const noexcept { return ArrayIterator(nullptr, 0); }

  private:
    const yyjson_val *first_ = nullptr;
    std::size_t count_ = 0;
  };

  class ObjectIterator {
  public:
    constexpr ObjectIterator() noexcept = default;
    constexpr ObjectIterator(const yyjson_val *key, std::size_t left) noexcept
        : key_(key), left_(left) {}

    std::pair<std::string_view, JsonVal> operator*() const noexcept {
      return {detail::jsonObjKey(key_), JsonVal(detail::jsonObjVal(key_))};
    }
    ObjectIterator &operator++() noexcept {
      if (left_ > 0) {
        --left_;
        key_ = left_ > 0 ? detail::jsonObjNext(key_) : nullptr;
      }
      return *this;
    }
    bool operator!=(const ObjectIterator &o) const noexcept {
      return left_ != o.left_;
    }

  private:
    const yyjson_val *key_ = nullptr;
    std::size_t left_ = 0;
  };

  class ObjectRange {
  public:
    explicit ObjectRange(const yyjson_val *obj, std::size_t n) noexcept
        : first_(n > 0 ? detail::jsonObjFirst(obj) : nullptr), count_(n) {}
    ObjectIterator begin() const noexcept {
      return ObjectIterator(first_, count_);
    }
    ObjectIterator end() const noexcept { return ObjectIterator(nullptr, 0); }

  private:
    const yyjson_val *first_ = nullptr;
    std::size_t count_ = 0;
  };

  ArrayRange items() const noexcept {
    return ArrayRange(val_, isArray() ? size() : 0);
  }
  ObjectRange entries() const noexcept {
    return ObjectRange(val_, isObject() ? size() : 0);
  }

private:
  const yyjson_val *val_ = nullptr;
};

// Move-only RAII owner of a parsed yyjson_doc.
class JsonDoc {
public:
  JsonDoc() noexcept = default;

  static JsonDoc parse(std::string_view text, std::string *outError = nullptr,
                       bool exactNumbers = false);

  explicit operator bool() const noexcept { return doc_ != nullptr; }
  bool ok() const noexcept { return doc_ != nullptr; }
  JsonVal root() const noexcept;

private:
  struct Deleter {
    void operator()(yyjson_doc *d) const noexcept { detail::jsonDocFree(d); }
  };
  explicit JsonDoc(yyjson_doc *doc) noexcept : doc_(doc) {}
  std::unique_ptr<yyjson_doc, Deleter> doc_;
};

// Lightweight handle to a mutable yyjson value owned by a JsonMutDoc.
class JsonMutVal {
public:
  constexpr JsonMutVal() noexcept = default;
  constexpr JsonMutVal(yyjson_mut_doc *doc, yyjson_mut_val *val) noexcept
      : doc_(doc), val_(val) {}

  constexpr explicit operator bool() const noexcept { return val_ != nullptr; }
  constexpr yyjson_mut_val *raw() const noexcept { return val_; }

  bool push(JsonMutVal v) noexcept;
  bool pushNull() noexcept;
  bool pushBool(bool v) noexcept;
  bool pushInt(std::int64_t v) noexcept;
  bool pushDouble(double v) noexcept;
  bool pushString(std::string_view s) noexcept;

  bool put(std::string_view key, JsonMutVal v) noexcept;
  bool putNull(std::string_view key) noexcept;
  bool putBool(std::string_view key, bool v) noexcept;
  bool putInt(std::string_view key, std::int64_t v) noexcept;
  bool putDouble(std::string_view key, double v) noexcept;
  bool putString(std::string_view key, std::string_view s) noexcept;

  std::string serialize(bool pretty = false) const;

private:
  yyjson_mut_doc *doc_ = nullptr;
  yyjson_mut_val *val_ = nullptr;
};

// Move-only RAII builder for constructing and serializing JSON documents.
class JsonMutDoc {
public:
  JsonMutDoc();

  JsonMutVal makeNull() noexcept;
  JsonMutVal makeBool(bool v) noexcept;
  JsonMutVal makeInt(std::int64_t v) noexcept;
  JsonMutVal makeDouble(double v) noexcept;
  JsonMutVal makeString(std::string_view s) noexcept;
  JsonMutVal makeArray() noexcept;
  JsonMutVal makeObject() noexcept;
  JsonMutVal copyFrom(JsonVal v) noexcept;

  void setRoot(JsonMutVal root) noexcept;
  std::string serialize(bool pretty = false) const;

private:
  struct Deleter {
    void operator()(yyjson_mut_doc *d) const noexcept {
      detail::jsonMutDocFree(d);
    }
  };
  std::unique_ptr<yyjson_mut_doc, Deleter> doc_;
};

} // namespace tuff
