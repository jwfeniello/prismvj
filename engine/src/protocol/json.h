// A small JSON value with a strict parser and a serializer, enough for the
// control protocol until the engine takes nlohmann/json from vcpkg. Input
// comes from another process, so the parser bounds nesting depth and rejects
// anything that is not RFC 8259 JSON.
#pragma once

#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace prism::json {

struct Value;
using Array = std::vector<Value>;
using Object = std::map<std::string, Value, std::less<>>;

struct Value {
  std::variant<std::nullptr_t, bool, double, std::string, std::shared_ptr<Array>, std::shared_ptr<Object>> data = nullptr;

  Value() = default;
  Value(std::nullptr_t) {}
  Value(bool value) : data(value) {}
  Value(double value) : data(value) {}
  Value(int value) : data(double(value)) {}
  Value(unsigned value) : data(double(value)) {}
  Value(long long value) : data(double(value)) {}
  Value(const char* value) : data(std::string(value)) {}
  Value(std::string value) : data(std::move(value)) {}
  Value(Array value) : data(std::make_shared<Array>(std::move(value))) {}
  Value(Object value) : data(std::make_shared<Object>(std::move(value))) {}

  bool isNull() const { return std::holds_alternative<std::nullptr_t>(data); }
  bool isBool() const { return std::holds_alternative<bool>(data); }
  bool isNumber() const { return std::holds_alternative<double>(data); }
  bool isString() const { return std::holds_alternative<std::string>(data); }
  bool isArray() const { return std::holds_alternative<std::shared_ptr<Array>>(data); }
  bool isObject() const { return std::holds_alternative<std::shared_ptr<Object>>(data); }

  bool asBool() const { return std::get<bool>(data); }
  double asNumber() const { return std::get<double>(data); }
  const std::string& asString() const { return std::get<std::string>(data); }
  const Array& asArray() const { return *std::get<std::shared_ptr<Array>>(data); }
  const Object& asObject() const { return *std::get<std::shared_ptr<Object>>(data); }

  // Member of an object, or nullptr if this is not an object or lacks the key.
  const Value* find(std::string_view key) const;
};

struct ParseError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

inline constexpr int kMaxDepth = 64;

Value parse(std::string_view text);
std::string serialize(const Value& value);

// In-place access to a value's own array or object storage, for code that
// owns a freshly parsed document (copies share storage, so mutate only values
// nothing else refers to). Null when the value is not of that type.
inline Object* mutableObject(Value& value) { auto* p = std::get_if<std::shared_ptr<Object>>(&value.data); return p ? p->get() : nullptr; }
inline Array* mutableArray(Value& value) { auto* p = std::get_if<std::shared_ptr<Array>>(&value.data); return p ? p->get() : nullptr; }

// Copy-on-write update for transport.frame params and project patches: returns
// a value equal to `root` with the element at `path` (segments separated by
// '/') set to `value`. Only the objects and arrays along the path are copied;
// everything else is shared with `root`. An array segment names an element by
// its "id", or by index if no element has that id. Returns false and leaves
// `out` untouched if a segment names nothing (missing object keys are added
// at the last segment only).
bool withPath(const Value& root, std::string_view path, Value value, Value& out);

// One project.patch operation (docs/engine-protocol.md, "Patch operations"),
// copy-on-write like withPath:
//   { op: "set", path, value }       the element or key at path becomes value
//   { op: "insert", path, index?, value }  path names an array; value goes at
//                                    index (clamped; at the end without one)
//   { op: "remove", path }            the element (by id) or key at path goes
//   { op: "move", path, index }       the element at path moves to index in its array
// False (and `out` untouched) when the operation is malformed or names nothing.
bool applyPatch(const Value& root, const Value& op, Value& out);

}  // namespace prism::json
