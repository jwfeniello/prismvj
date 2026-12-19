#include "protocol/json.h"

#include <optional>

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace prism::json {

const Value* Value::find(std::string_view key) const {
  if (!isObject()) return nullptr;
  const auto& object = asObject();
  const auto it = object.find(key);
  return it == object.end() ? nullptr : &it->second;
}

namespace {

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  Value document() {
    Value value = parseValue(0);
    skipSpace();
    if (pos_ != text_.size()) fail("unexpected text after the value");
    return value;
  }

 private:
  [[noreturn]] void fail(const char* message) const {
    throw ParseError(std::string(message) + " at offset " + std::to_string(pos_));
  }

  void skipSpace() {
    while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\n' || text_[pos_] == '\r')) ++pos_;
  }

  bool consume(std::string_view word) {
    if (text_.substr(pos_, word.size()) != word) return false;
    pos_ += word.size();
    return true;
  }

  Value parseValue(int depth) {
    if (depth > kMaxDepth) fail("nesting is too deep");
    skipSpace();
    if (pos_ >= text_.size()) fail("unexpected end of input");
    const char c = text_[pos_];
    if (c == '{') return parseObject(depth);
    if (c == '[') return parseArray(depth);
    if (c == '"') return Value(parseString());
    if (consume("true")) return Value(true);
    if (consume("false")) return Value(false);
    if (consume("null")) return Value(nullptr);
    if (c == '-' || (c >= '0' && c <= '9')) return Value(parseNumber());
    fail("unexpected character");
  }

  Value parseObject(int depth) {
    ++pos_;
    Object object;
    skipSpace();
    if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return Value(std::move(object)); }
    while (true) {
      skipSpace();
      if (pos_ >= text_.size() || text_[pos_] != '"') fail("expected a member name");
      std::string key = parseString();
      skipSpace();
      if (pos_ >= text_.size() || text_[pos_] != ':') fail("expected ':'");
      ++pos_;
      object.insert_or_assign(std::move(key), parseValue(depth + 1));
      skipSpace();
      if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
      if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return Value(std::move(object)); }
      fail("expected ',' or '}'");
    }
  }

  Value parseArray(int depth) {
    ++pos_;
    Array array;
    skipSpace();
    if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return Value(std::move(array)); }
    while (true) {
      array.push_back(parseValue(depth + 1));
      skipSpace();
      if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
      if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return Value(std::move(array)); }
      fail("expected ',' or ']'");
    }
  }

  double parseNumber() {
    const std::size_t start = pos_;
    if (text_[pos_] == '-') ++pos_;
    if (pos_ >= text_.size()) fail("bad number");
    if (text_[pos_] == '0') ++pos_;
    else if (text_[pos_] >= '1' && text_[pos_] <= '9') { while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_; }
    else fail("bad number");
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      if (pos_ >= text_.size() || !std::isdigit(static_cast<unsigned char>(text_[pos_]))) fail("bad number");
      while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
      if (pos_ >= text_.size() || !std::isdigit(static_cast<unsigned char>(text_[pos_]))) fail("bad number");
      while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
    }
    double value = 0;
    const auto result = std::from_chars(text_.data() + start, text_.data() + pos_, value);
    if (result.ec != std::errc() || !std::isfinite(value)) fail("bad number");
    return value;
  }

  unsigned hex4() {
    if (pos_ + 4 > text_.size()) fail("bad \\u escape");
    unsigned code = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = text_[pos_++];
      code <<= 4;
      if (c >= '0' && c <= '9') code |= unsigned(c - '0');
      else if (c >= 'a' && c <= 'f') code |= unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') code |= unsigned(c - 'A' + 10);
      else fail("bad \\u escape");
    }
    return code;
  }

  static void appendUtf8(std::string& out, unsigned code) {
    if (code < 0x80) out += char(code);
    else if (code < 0x800) { out += char(0xC0 | code >> 6); out += char(0x80 | (code & 0x3F)); }
    else if (code < 0x10000) { out += char(0xE0 | code >> 12); out += char(0x80 | (code >> 6 & 0x3F)); out += char(0x80 | (code & 0x3F)); }
    else { out += char(0xF0 | code >> 18); out += char(0x80 | (code >> 12 & 0x3F)); out += char(0x80 | (code >> 6 & 0x3F)); out += char(0x80 | (code & 0x3F)); }
  }

  std::string parseString() {
    ++pos_;  // opening quote
    std::string out;
    while (true) {
      if (pos_ >= text_.size()) fail("unterminated string");
      const char c = text_[pos_++];
      if (c == '"') return out;
      if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
      if (c != '\\') { out += c; continue; }
      if (pos_ >= text_.size()) fail("unterminated string");
      switch (text_[pos_++]) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          unsigned code = hex4();
          if (code >= 0xD800 && code <= 0xDBFF) {
            if (!consume("\\u")) fail("unpaired surrogate");
            const unsigned low = hex4();
            if (low < 0xDC00 || low > 0xDFFF) fail("unpaired surrogate");
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
          } else if (code >= 0xDC00 && code <= 0xDFFF) {
            fail("unpaired surrogate");
          }
          appendUtf8(out, code);
          break;
        }
        default: fail("bad escape");
      }
    }
  }

  std::string_view text_;
  std::size_t pos_ = 0;
};

void writeString(std::string& out, const std::string& value) {
  out += '"';
  for (const char c : value) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char escape[8];
          std::snprintf(escape, sizeof escape, "\\u%04x", unsigned(static_cast<unsigned char>(c)));
          out += escape;
        } else {
          out += c;
        }
    }
  }
  out += '"';
}

void write(std::string& out, const Value& value) {
  if (value.isNull()) out += "null";
  else if (value.isBool()) out += value.asBool() ? "true" : "false";
  else if (value.isNumber()) {
    const double number = value.asNumber();
    if (!std::isfinite(number)) { out += "null"; return; }
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, number);
    out.append(buffer, result.ptr);
  } else if (value.isString()) writeString(out, value.asString());
  else if (value.isArray()) {
    out += '[';
    bool first = true;
    for (const auto& item : value.asArray()) { if (!first) out += ','; first = false; write(out, item); }
    out += ']';
  } else {
    out += '{';
    bool first = true;
    for (const auto& [key, item] : value.asObject()) {
      if (!first) out += ',';
      first = false;
      writeString(out, key);
      out += ':';
      write(out, item);
    }
    out += '}';
  }
}

}  // namespace

Value parse(std::string_view text) { return Parser(text).document(); }

std::string serialize(const Value& value) {
  std::string out;
  write(out, value);
  return out;
}

namespace {
bool setAt(const Value& node, std::vector<std::string_view>& segments, std::size_t index, Value& value, Value& out) {
  if (index == segments.size()) { out = std::move(value); return true; }
  const std::string_view segment = segments[index];
  const bool last = index + 1 == segments.size();
  if (node.isObject()) {
    Object copy = node.asObject();
    const auto found = copy.find(segment);
    if (found == copy.end() && !last) return false;
    Value child;
    if (!setAt(found != copy.end() ? found->second : Value(), segments, index + 1, value, child)) return false;
    copy[std::string(segment)] = std::move(child);
    out = Value(std::move(copy));
    return true;
  }
  if (node.isArray()) {
    Array copy = node.asArray();
    std::size_t at = copy.size();
    for (std::size_t i = 0; i < copy.size(); ++i) {
      const Value* id = copy[i].find("id");
      if (id && id->isString() && id->asString() == segment) { at = i; break; }
    }
    if (at == copy.size()) {
      std::size_t number = 0;
      bool digits = !segment.empty();
      for (const char c : segment) { if (c < '0' || c > '9') { digits = false; break; } number = number * 10 + static_cast<std::size_t>(c - '0'); }
      if (!digits || number >= copy.size()) return false;
      at = number;
    }
    Value child;
    if (!setAt(copy[at], segments, index + 1, value, child)) return false;
    copy[at] = std::move(child);
    out = Value(std::move(copy));
    return true;
  }
  return false;
}
}  // namespace

bool withPath(const Value& root, std::string_view path, Value value, Value& out) {
  std::vector<std::string_view> segments;
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = path.find('/', start);
    const std::string_view segment = path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
    if (segment.empty()) return false;
    segments.push_back(segment);
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  if (segments.empty()) return false;
  return setAt(root, segments, 0, value, out);
}

namespace {
std::vector<std::string_view> splitPath(std::string_view path) {
  std::vector<std::string_view> segments;
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = path.find('/', start);
    const std::string_view segment = path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
    if (segment.empty()) return {};
    segments.push_back(segment);
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  return segments;
}

// The element an array segment names: by "id", else by index.
std::optional<std::size_t> elementIndex(const Array& array, std::string_view segment) {
  for (std::size_t i = 0; i < array.size(); ++i) {
    const Value* id = array[i].find("id");
    if (id && id->isString() && id->asString() == segment) return i;
  }
  if (segment.empty()) return std::nullopt;
  std::size_t number = 0;
  for (const char c : segment) {
    if (c < '0' || c > '9') return std::nullopt;
    number = number * 10 + static_cast<std::size_t>(c - '0');
    if (number > array.size()) return std::nullopt;
  }
  return number < array.size() ? std::optional<std::size_t>(number) : std::nullopt;
}

// Replaces the node at segments[index..] with what `change` makes of it,
// copying only the containers on the way.
template <typename Change>
bool modifyAt(const Value& node, const std::vector<std::string_view>& segments, std::size_t index, const Change& change, Value& out) {
  if (index == segments.size()) return change(node, out);
  const std::string_view segment = segments[index];
  if (node.isObject()) {
    const auto found = node.asObject().find(segment);
    if (found == node.asObject().end()) return false;
    Value child;
    if (!modifyAt(found->second, segments, index + 1, change, child)) return false;
    Object copy = node.asObject();
    copy[std::string(segment)] = std::move(child);
    out = Value(std::move(copy));
    return true;
  }
  if (node.isArray()) {
    const auto at = elementIndex(node.asArray(), segment);
    if (!at) return false;
    Value child;
    if (!modifyAt(node.asArray()[*at], segments, index + 1, change, child)) return false;
    Array copy = node.asArray();
    copy[*at] = std::move(child);
    out = Value(std::move(copy));
    return true;
  }
  return false;
}

std::optional<std::size_t> indexField(const Value& op) {
  const Value* index = op.find("index");
  if (!index || !index->isNumber()) return std::nullopt;
  const double n = index->asNumber();
  if (!(n >= 0) || n > 1e15 || n != static_cast<double>(static_cast<std::size_t>(n))) return std::nullopt;
  return static_cast<std::size_t>(n);
}
}  // namespace

bool applyPatch(const Value& root, const Value& op, Value& out) {
  if (!op.isObject()) return false;
  const Value* kind = op.find("op");
  const Value* path = op.find("path");
  if (!kind || !kind->isString() || !path || !path->isString()) return false;
  const std::string& name = kind->asString();
  const Value* value = op.find("value");
  if (name == "set") return value && withPath(root, path->asString(), *value, out);
  std::vector<std::string_view> segments = splitPath(path->asString());
  if (segments.empty()) return false;
  if (name == "insert") {
    if (!value) return false;
    const Value* given = op.find("index");
    const auto index = indexField(op);
    if (given && !given->isNull() && !index) return false;
    return modifyAt(root, segments, 0, [&](const Value& target, Value& replaced) {
      if (!target.isArray()) return false;
      Array copy = target.asArray();
      const std::size_t at = index ? std::min(*index, copy.size()) : copy.size();
      copy.insert(copy.begin() + static_cast<std::ptrdiff_t>(at), *value);
      replaced = Value(std::move(copy));
      return true;
    }, out);
  }
  const std::string_view last = segments.back();
  segments.pop_back();
  if (name == "remove") {
    return modifyAt(root, segments, 0, [&](const Value& target, Value& replaced) {
      if (target.isObject()) {
        const auto found = target.asObject().find(last);
        if (found == target.asObject().end()) return false;
        Object copy = target.asObject();
        copy.erase(std::string(last));
        replaced = Value(std::move(copy));
        return true;
      }
      if (!target.isArray()) return false;
      const auto at = elementIndex(target.asArray(), last);
      if (!at) return false;
      Array copy = target.asArray();
      copy.erase(copy.begin() + static_cast<std::ptrdiff_t>(*at));
      replaced = Value(std::move(copy));
      return true;
    }, out);
  }
  if (name == "move") {
    const auto index = indexField(op);
    if (!index) return false;
    return modifyAt(root, segments, 0, [&](const Value& target, Value& replaced) {
      if (!target.isArray()) return false;
      const auto from = elementIndex(target.asArray(), last);
      if (!from) return false;
      Array copy = target.asArray();
      Value moving = std::move(copy[*from]);
      copy.erase(copy.begin() + static_cast<std::ptrdiff_t>(*from));
      copy.insert(copy.begin() + static_cast<std::ptrdiff_t>(std::min(*index, copy.size())), std::move(moving));
      replaced = Value(std::move(copy));
      return true;
    }, out);
  }
  return false;
}

}  // namespace prism::json
