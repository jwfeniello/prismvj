#include "logic/isf_parse.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>

namespace prism::logic::isf {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr std::size_t kText = 512 * 1024, kHeader = 64 * 1024, kInputs = 64, kPasses = 16, kValues = 256, kImages = 12, kExpression = 256;
const double kPointReference[2] = {640, 480};

const std::set<std::string> kBuiltins{"RENDERSIZE", "TIME", "TIMEDELTA", "FRAMEINDEX", "DATE", "PASSINDEX", "isf_FragNormCoord", "vv_FragNormCoord"};
const std::set<std::string> kReserved{"sample", "input", "output", "filter", "smooth", "flat", "layout", "centroid", "active", "common",
  "partition", "half", "fixed", "patch", "resource", "union", "enum", "class", "template", "this", "inline", "noinline", "public",
  "static", "extern", "external", "interface", "long", "short", "double", "unsigned", "superp", "namespace", "using", "sizeof",
  "cast", "goto", "asm", "volatile", "coherent", "restrict", "readonly", "writeonly", "noperspective", "subroutine", "buffer",
  "shared", "packed", "uint", "switch", "case", "default", "sampler3D", "samplerCube"};
const std::set<std::string> kEs3Functions{"round", "roundEven", "trunc", "inverse", "transpose", "determinant", "outerProduct", "isnan",
  "isinf", "sinh", "cosh", "tanh", "asinh", "acosh", "atanh", "modf", "textureSize", "texelFetch", "textureOffset",
  "textureProj", "textureLod", "textureGrad", "floatBitsToInt", "intBitsToFloat", "packHalf2x16", "unpackHalf2x16",
  "radians", "degrees", "sign", "mod", "fract", "smoothstep", "step", "mix", "clamp", "saturate", "length", "distance", "normalize",
  "reflect", "refract", "faceforward", "cross", "dot", "atan", "pow", "exp", "log", "exp2", "log2", "inversesqrt", "matrixCompMult"};
const std::set<std::string> kTypes{"void", "float", "int", "bool", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4", "bvec2", "bvec3",
  "bvec4", "mat2", "mat3", "mat4", "highp", "mediump", "lowp"};
const std::set<std::string> kQualifiers{"uniform", "varying", "attribute", "const", "highp", "mediump", "lowp", "in", "out", "flat", "smooth", "invariant", "centroid"};
const std::map<std::string, std::string> kGlsl1{{"texture2D", "texture"}, {"texture2DLod", "textureLod"}, {"texture2DProj", "textureProj"},
  {"texture2DProjLod", "textureProjLod"}, {"textureCube", "texture"}, {"textureCubeLod", "textureLod"}, {"texture2DLodEXT", "textureLod"},
  {"texture2DGradEXT", "textureGrad"}, {"texture2DRect", "IMG_PIXEL"}};
const char* const kImageSources[] = {"None", "This input", "Below this layer", "Bundled image"};

// ------------------------------------------------------------ JavaScript helpers
const Value* get(const Value* value, std::string_view key) { return value && value->isObject() ? value->find(key) : nullptr; }
const Value* get(const Value& value, std::string_view key) { return get(&value, key); }
bool nullish(const Value* value) { return !value || value->isNull(); }
bool finite(const Value* value) { return value && value->isNumber() && std::isfinite(value->asNumber()); }
bool isString(const Value* value) { return value && value->isString(); }
const std::string& str(const Value* value) {
  static const std::string none;
  return isString(value) ? value->asString() : none;
}
double clamp(double value, double min, double max) { return std::min(max, std::max(min, value)); }
double bound(double value) { return clamp(value, -1e6, 1e6); }
double jsRound(double value) { return std::floor(value + 0.5); }
bool truthy(const Value* value) {
  if (!value) return false;
  if (value->isBool()) return value->asBool();
  if (finite(value)) return value->asNumber() > 0;
  return isString(value) && (value->asString() == "true" || value->asString() == "1");
}
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
std::string trim(const std::string& text) {
  std::size_t a = 0, b = text.size();
  while (a < b && isSpace(text[a])) ++a;
  while (b > a && isSpace(text[b - 1])) --b;
  return text.substr(a, b - a);
}
// String.prototype.slice(0, n) on UTF-8: n UTF-16 units (astral characters count two).
std::string slice(const std::string& text, std::size_t units) {
  std::size_t at = 0, used = 0;
  while (at < text.size()) {
    const auto lead = static_cast<unsigned char>(text[at]);
    const std::size_t length = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    const std::size_t cost = length == 4 ? 2 : 1;
    if (used + cost > units) break;
    used += cost;
    at += length;
  }
  return text.substr(0, std::min(at, text.size()));
}
// String(number).
std::string numberText(double value) {
  if (std::isnan(value)) return "NaN";
  if (std::isinf(value)) return value > 0 ? "Infinity" : "-Infinity";
  if (value == 0) return "0";
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
  std::string text(buffer, result.ptr);
  // JavaScript writes exponents only from 1e21 up and below 1e-6, as 1e+21.
  const auto e = text.find('e');
  if (e != std::string::npos) {
    const int exponent = std::stoi(text.substr(e + 1));
    if (exponent >= -7 && exponent < 21) {
      char fixed[400];
      const auto plain = std::to_chars(fixed, fixed + sizeof fixed, value, std::chars_format::fixed);
      return std::string(fixed, plain.ptr);
    }
    return text.substr(0, e) + "e" + (exponent > 0 ? "+" : "-") + std::to_string(std::abs(exponent));
  }
  return text;
}
// String(value), for messages.
std::string jsString(const Value* value) {
  if (!value) return "undefined";
  if (value->isNull()) return "null";
  if (value->isBool()) return value->asBool() ? "true" : "false";
  if (value->isNumber()) return numberText(value->asNumber());
  if (value->isString()) return value->asString();
  if (value->isArray()) {
    std::string out;
    bool first = true;
    for (const Value& item : value->asArray()) {
      out += (first ? "" : ",") + (item.isNull() ? std::string() : jsString(&item));
      first = false;
    }
    return out;
  }
  return "[object Object]";
}
std::string quoted(const std::string& text) { return json::serialize(Value(text)); }

using Warn = std::function<void(const std::string&)>;

// ------------------------------------------------------------ header
std::size_t skipString(const std::string& raw, std::size_t i) {
  std::size_t j = i + 1;
  while (j < raw.size() && raw[j] != '"') j += raw[j] == '\\' ? 2 : 1;
  return j;
}
std::string stripComments(const std::string& raw) {
  std::string out;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '"') {
      const std::size_t j = skipString(raw, i);
      out += raw.substr(i, j + 1 - i);
      i = j;
    } else if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '/') {
      while (i < raw.size() && raw[i] != '\n') ++i;
      out += '\n';
    } else if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '*') {
      const auto end = raw.find("*/", i + 2);
      i = end == std::string::npos ? raw.size() : end + 1;
      out += ' ';
    } else {
      out += c;
    }
  }
  return out;
}
std::string stripTrailingCommas(const std::string& raw) {
  std::string out;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '"') {
      const std::size_t j = skipString(raw, i);
      out += raw.substr(i, j + 1 - i);
      i = j;
    } else if (c == ',') {
      std::size_t j = i + 1;
      while (j < raw.size() && isSpace(raw[j])) ++j;
      if (j >= raw.size() || (raw[j] != '}' && raw[j] != ']')) out += c;
    } else {
      out += c;
    }
  }
  return out;
}
long long findHeader(const std::string& text) {
  std::size_t i = 0;
  while (i < text.size()) {
    if (isSpace(text[i])) { ++i; continue; }
    if (text.compare(i, 3, "\xEF\xBB\xBF") == 0) { i += 3; continue; }
    if (text.compare(i, 2, "//") == 0) {
      const auto end = text.find('\n', i);
      i = end == std::string::npos ? text.size() : end + 1;
      continue;
    }
    if (text.compare(i, 2, "/*") == 0) {
      std::size_t j = i + 2;
      while (j < text.size() && isSpace(text[j])) ++j;
      if (j < text.size() && text[j] == '{') return static_cast<long long>(i);
      const auto end = text.find("*/", i + 2);
      if (end == std::string::npos) return -1;
      i = end + 2;
      continue;
    }
    return -1;
  }
  return -1;
}

// ------------------------------------------------------------ size expressions
const std::map<std::string, int> kSizeFunctions{{"floor", 1}, {"ceil", 1}, {"round", 1}, {"abs", 1}, {"sqrt", 1}, {"sin", 1}, {"cos", 1}, {"max", 2}, {"min", 2}, {"pow", 2}, {"clamp", 3}};

class SizeParser {
 public:
  SizeParser(const std::string& source, const std::set<std::string>& variables) : source_(source), variables_(variables) {
    static const std::regex token(R"(\$?[A-Za-z_][A-Za-z0-9_]*|\d+\.?\d*(?:[eE][+-]?\d+)?|\.\d+(?:[eE][+-]?\d+)?|&&|\|\||[<>=!]=|[-+*/%(),?:<>]|\S)");
    for (auto it = std::sregex_iterator(source.begin(), source.end(), token); it != std::sregex_iterator(); ++it) tokens_.push_back(it->str());
  }
  Value run() {
    Value tree = ternary();
    if (i_ != tokens_.size()) fail();
    return tree;
  }

 private:
  const std::string* peek() const { return i_ < tokens_.size() ? &tokens_[i_] : nullptr; }
  const std::string* take() { const std::string* token = peek(); ++i_; return token; }
  [[noreturn]] void fail() const { throw std::runtime_error("Invalid pass size expression \"" + source_ + "\"."); }
  void expect(const char* wanted) { const std::string* token = take(); if (!token || *token != wanted) fail(); }
  bool peekIs(const char* text) const { return peek() && *peek() == text; }
  Value primary() {
    const std::string* token = take();
    if (!token) fail();
    if (*token == "(") { Value node = ternary(); expect(")"); return node; }
    if (*token == "-") return Object{{"op", "neg"}, {"a", primary()}};
    if (*token == "+") return primary();
    if (std::isdigit(static_cast<unsigned char>((*token)[0])) || (*token)[0] == '.') {
      double n = NAN;
      try { std::size_t used = 0; n = std::stod(*token, &used); if (used != token->size()) n = NAN; } catch (...) {}
      return Object{{"n", n}};
    }
    if ((*token)[0] == '$') {
      const std::string name = token->substr(1);
      if (!variables_.count(name)) throw std::runtime_error("Pass size uses unknown variable " + *token + ".");
      return Object{{"v", name}};
    }
    if (const auto found = kSizeFunctions.find(*token); found != kSizeFunctions.end()) {
      const std::string name = *token;
      expect("(");
      Array args{ternary()};
      while (peekIs(",")) { take(); args.push_back(ternary()); }
      expect(")");
      if (static_cast<int>(args.size()) != found->second) throw std::runtime_error(name + "() takes " + std::to_string(found->second) + " argument(s) in a pass size.");
      return Object{{"f", name}, {"args", args}};
    }
    fail();
  }
  template <typename Next>
  Value binary(Next next, std::initializer_list<const char*> ops) {
    Value a = (this->*next)();
    while (peek() && std::any_of(ops.begin(), ops.end(), [&](const char* op) { return *peek() == op; })) {
      const std::string op = *take();
      Value b = (this->*next)();
      a = Object{{"op", op}, {"a", a}, {"b", b}};
    }
    return a;
  }
  Value product() { return binary(&SizeParser::primary, {"*", "/", "%"}); }
  Value sum() { return binary(&SizeParser::product, {"+", "-"}); }
  Value compare() { return binary(&SizeParser::sum, {"<", ">", "<=", ">=", "==", "!="}); }
  Value logic() { return binary(&SizeParser::compare, {"&&", "||"}); }
  Value ternary() {
    Value c = logic();
    if (!peekIs("?")) return c;
    take();
    Value a = ternary();
    expect(":");
    Value b = ternary();
    return Object{{"op", "?"}, {"c", c}, {"a", a}, {"b", b}};
  }

  const std::string& source_;
  const std::set<std::string>& variables_;
  std::vector<std::string> tokens_;
  std::size_t i_ = 0;
};

Value parseSizeExpression(const Value& source, const std::set<std::string>& variables) {
  if (finite(&source)) return Object{{"n", source.asNumber()}};
  if (!source.isString() || trim(source.asString()).empty() || source.asString().size() > kExpression) throw std::runtime_error("Invalid pass size expression.");
  return SizeParser(source.asString(), variables).run();
}

// ------------------------------------------------------------ inputs
std::optional<std::pair<double, double>> pairOf(const Value* value) {
  if (!value || !value->isArray() || value->asArray().size() < 2 || !finite(&value->asArray()[0]) || !finite(&value->asArray()[1])) return std::nullopt;
  return std::pair{bound(value->asArray()[0].asNumber()), bound(value->asArray()[1].asNumber())};
}
std::string hexByte(const Value* value) {
  const int byte = static_cast<int>(jsRound(clamp(finite(value) ? value->asNumber() : 1, 0, 1) * 255));
  static const char* digits = "0123456789abcdef";
  return {digits[byte >> 4], digits[byte & 15]};
}
void checkName(const Value* value, const std::string& what) {
  static const std::regex pattern("^[A-Za-z_][A-Za-z0-9_]{0,63}$");
  const std::string name = isString(value) ? value->asString() : "";
  if (!isString(value) || !std::regex_match(name, pattern) || name.rfind("gl_", 0) == 0 || name.rfind("isf_", 0) == 0 || name.rfind('_', 0) == 0)
    throw std::runtime_error("Invalid ISF " + what + " name " + quoted(slice(jsString(value), 40)) + ".");
  if (kBuiltins.count(name)) throw std::runtime_error("ISF " + what + " name \"" + name + "\" clashes with an ISF built-in.");
}

Value longInput(const Value& input, const std::string& name, const std::string& label) {
  std::vector<double> values;
  const Value* list = get(input, "VALUES");
  const Value* labels = get(input, "LABELS");
  const Value* defaultValue = get(input, "DEFAULT");
  if (list && list->isArray()) {
    const Array& raw = list->asArray();
    if (raw.empty() || raw.size() > kValues || !std::all_of(raw.begin(), raw.end(), [](const Value& v) { return finite(&v); }))
      throw std::runtime_error("ISF long input \"" + name + "\" has invalid VALUES.");
    for (const Value& v : raw) values.push_back(clamp(std::trunc(v.asNumber()), -2147483647, 2147483647));
  } else {
    const double labelCount = labels && labels->isArray() ? static_cast<double>(labels->asArray().size()) : 0;
    const double min = finite(get(input, "MIN")) ? std::trunc(get(input, "MIN")->asNumber()) : 0;
    const double max = finite(get(input, "MAX")) ? std::trunc(get(input, "MAX")->asNumber())
                       : labelCount ? min + labelCount - 1
                                    : std::max(min + 1, finite(defaultValue) ? std::trunc(defaultValue->asNumber()) : 0.0);
    if (max < min || max - min >= kValues) throw std::runtime_error("ISF long input \"" + name + "\" has an invalid MIN/MAX range.");
    for (double v = min; v <= max; ++v) values.push_back(v);
  }
  Array options, isfValues;
  for (std::size_t index = 0; index < values.size(); ++index) {
    const Value* item = labels && labels->isArray() && index < labels->asArray().size() ? &labels->asArray()[index] : nullptr;
    options.push_back(isString(item) || finite(item) ? slice(jsString(item), 64) : numberText(values[index]));
    isfValues.push_back(values[index]);
  }
  const double wanted = finite(defaultValue) ? std::trunc(defaultValue->asNumber()) : values[0];
  const auto found = std::find(values.begin(), values.end(), wanted);
  return Object{{"key", name}, {"label", label}, {"type", "choice"}, {"options", options},
                {"default", found == values.end() ? 0.0 : static_cast<double>(found - values.begin())}, {"isfValues", isfValues}};
}

Value pointInput(const Value& input, const std::string& name, const std::string& label, const Warn& warn) {
  const auto def = pairOf(get(input, "DEFAULT")), min = pairOf(get(input, "MIN")), max = pairOf(get(input, "MAX"));
  if (max && max->first <= 1 && max->second <= 1) {
    // Authored with normalized coordinates (MAX <= 1): passed through unchanged.
    const double lo = min ? std::min(min->first, min->second) : 0, hi = std::max({max->first, max->second, lo});
    const Array value = def ? Array{clamp(def->first, lo, hi), clamp(def->second, lo, hi)} : Array{(lo + hi) / 2, (lo + hi) / 2};
    return Object{{"key", name}, {"label", label}, {"type", "point"}, {"min", lo}, {"max", hi}, {"default", value}, {"isfPoint", "normalized"}};
  }
  const bool pixels = max && max->first > 1 && max->second > 1;
  const double rx = pixels ? max->first : kPointReference[0], ry = pixels ? max->second : kPointReference[1];
  if (def && !pixels && (def->first || def->second)) warn("point2D \"" + name + "\" default assumed relative to a 640x480 canvas.");
  const double lo = min ? clamp(std::min(min->first / rx, min->second / ry), -1, 0) : 0;
  const Array value = def ? Array{clamp(def->first / rx, lo, 1), clamp(def->second / ry, lo, 1)} : Array{0.5, 0.5};
  return Object{{"key", name}, {"label", label}, {"type", "point"}, {"min", lo}, {"max", 1}, {"default", value}, {"isfPoint", "pixels"}};
}

struct Inputs {
  Array params, uniforms, images;
  std::set<std::string> names;
};

Inputs readInputs(const Value& header, const Warn& warn) {
  static const Value empty{Array{}};
  const Value* raw = get(header, "INPUTS");
  if (nullish(raw)) raw = &empty;
  if (!raw->isArray()) throw std::runtime_error("ISF INPUTS must be an array.");
  if (raw->asArray().size() > kInputs) throw std::runtime_error("ISF shader has too many inputs (limit 64).");
  Inputs out;
  const bool transition = kindOf(header) == "transition";
  for (const Value& input : raw->asArray()) {
    if (!input.isObject()) throw std::runtime_error("ISF inputs must be objects.");
    const Value* nameValue = get(input, "NAME");
    const Value* typeValue = get(input, "TYPE");
    checkName(nameValue, "input");
    const std::string name = nameValue->asString();
    if (out.names.count(name)) throw std::runtime_error("Duplicate ISF input \"" + name + "\".");
    out.names.insert(name);
    const Value* labelValue = get(input, "LABEL");
    const std::string label = isString(labelValue) && !trim(labelValue->asString()).empty() ? slice(trim(labelValue->asString()), 64) : name;
    const std::string type = isString(typeValue) ? typeValue->asString() : "";
    const Value* defaultValue = get(input, "DEFAULT");
    if (type == "float") {
      // A transition's progress is driven by the mix, not shown as a control.
      if (name == "progress" && transition) { out.uniforms.push_back(Object{{"name", name}, {"type", "float"}, {"role", "progress"}}); continue; }
      const double fallback = finite(defaultValue) ? bound(defaultValue->asNumber()) : 0;
      const double lo = finite(get(input, "MIN")) ? bound(get(input, "MIN")->asNumber()) : std::min(0.0, fallback);
      const double hi = finite(get(input, "MAX")) ? bound(get(input, "MAX")->asNumber()) : std::max({lo + 1, fallback, 1.0});
      const double min = std::min(lo, hi), max = std::max(lo, hi);
      out.params.push_back(Object{{"key", name}, {"label", label}, {"type", "float"}, {"min", min}, {"max", max},
                                  {"default", clamp(finite(defaultValue) ? bound(defaultValue->asNumber()) : min, min, max)}});
      out.uniforms.push_back(Object{{"name", name}, {"type", "float"}, {"key", name}});
    } else if (type == "bool") {
      out.params.push_back(Object{{"key", name}, {"label", label}, {"type", "bool"}, {"default", truthy(defaultValue)}});
      out.uniforms.push_back(Object{{"name", name}, {"type", "bool"}, {"key", name}});
    } else if (type == "event") {
      out.params.push_back(Object{{"key", name}, {"label", label}, {"type", "bool"}, {"default", false}, {"momentary", true}});
      out.uniforms.push_back(Object{{"name", name}, {"type", "bool"}, {"key", name}});
    } else if (type == "long") {
      Value param = longInput(input, name, label);
      out.uniforms.push_back(Object{{"name", name}, {"type", "long"}, {"key", name}, {"values", *param.find("isfValues")}});
      out.params.push_back(std::move(param));
    } else if (type == "color") {
      bool usable = defaultValue && defaultValue->isArray() && defaultValue->asArray().size() >= 3;
      if (usable) {
        const Array& rgba = defaultValue->asArray();
        usable = std::all_of(rgba.begin(), rgba.begin() + std::min<std::size_t>(4, rgba.size()), [](const Value& v) { return finite(&v); });
      }
      std::string hex = "#";
      for (std::size_t index = 0; index < 4; ++index) {
        const Value* channel = usable && index < defaultValue->asArray().size() ? &defaultValue->asArray()[index] : nullptr;
        hex += hexByte(channel);
      }
      out.params.push_back(Object{{"key", name}, {"label", label}, {"type", "color"}, {"default", hex}});
      out.uniforms.push_back(Object{{"name", name}, {"type", "color"}, {"key", name}});
    } else if (type == "point2D") {
      Value param = pointInput(input, name, label, warn);
      out.uniforms.push_back(Object{{"name", name}, {"type", "point"}, {"key", name}, {"mode", *param.find("isfPoint")}});
      out.params.push_back(std::move(param));
    } else if (type == "image") {
      if (name == "inputImage") out.images.push_back(Object{{"name", name}, {"role", "input"}});
      else if (name == "startImage" && transition) out.images.push_back(Object{{"name", name}, {"role", "start"}});
      else if (name == "endImage" && transition) out.images.push_back(Object{{"name", name}, {"role", "end"}});
      else {
        Array options;
        for (const char* option : kImageSources) options.push_back(option);
        out.params.push_back(Object{{"key", name}, {"label", label}, {"type", "choice"}, {"options", options}, {"default", 1}, {"isfImage", true}});
        out.images.push_back(Object{{"name", name}, {"role", "param"}, {"key", name}});
      }
    } else if (type == "audio" || type == "audioFFT") {
      const double count = finite(get(input, "MAX")) ? clamp(std::trunc(get(input, "MAX")->asNumber()), 4, 4096) : 256;
      out.images.push_back(Object{{"name", name}, {"role", type == "audio" ? "wave" : "fft"}, {"count", count}});
    } else {
      throw std::runtime_error("Unsupported ISF input type " + quoted(slice(jsString(typeValue), 20)) + " for \"" + name + "\".");
    }
  }
  return out;
}

Array readPasses(const Value& header, const std::set<std::string>& names, const Warn& warn) {
  static const Value single{Array{Object{}}};
  static const Value none{Object{}};
  const Value* raw = get(header, "PASSES");
  if (nullish(raw)) raw = &single;
  if (!raw->isArray()) throw std::runtime_error("ISF PASSES must be an array.");
  if (raw->asArray().empty()) raw = &single;
  if (raw->asArray().size() > kPasses) throw std::runtime_error("ISF shader has too many passes (limit 16).");
  // ISF v1 declared persistence in PERSISTENT_BUFFERS (array of names or object).
  const Value* legacy = get(header, "PERSISTENT_BUFFERS");
  const Value* legacyObject = legacy && legacy->isObject() ? legacy : nullptr;
  std::set<std::string> legacyNames;
  if (legacy && legacy->isArray())
    for (const Value& item : legacy->asArray()) if (item.isString()) legacyNames.insert(item.asString());
  if (legacyObject)
    for (const auto& entry : legacyObject->asObject()) legacyNames.insert(entry.first);
  std::set<std::string> variables{"WIDTH", "HEIGHT"};
  variables.insert(names.begin(), names.end());
  Array out;
  int index = 0;
  for (const Value& pass : raw->asArray()) {
    if (!pass.isObject()) throw std::runtime_error("ISF passes must be objects.");
    const Value* targetValue = get(pass, "TARGET");
    const bool hasTarget = !(nullish(targetValue) || (isString(targetValue) && targetValue->asString().empty()));
    std::string target;
    if (hasTarget) {
      checkName(targetValue, "pass target");
      target = targetValue->asString();
      if (names.count(target)) throw std::runtime_error("ISF pass target \"" + target + "\" clashes with an input.");
    }
    const Value* entryValue = hasTarget && legacyObject ? get(legacyObject, target) : nullptr;
    const Value& entry = entryValue && entryValue->isObject() ? *entryValue : none;
    const auto size = [&](const Value* value, const char* axis) -> Value {
      if (nullish(value) || (isString(value) && value->asString().empty())) return nullptr;
      try {
        return parseSizeExpression(*value, variables);
      } catch (const std::exception& problem) {
        warn("Pass " + std::to_string(index + 1) + " " + axis + ": " + problem.what() + " It renders at full size.");
        return nullptr;
      }
    };
    const Value* width = get(pass, "WIDTH");
    const Value* height = get(pass, "HEIGHT");
    out.push_back(Object{{"target", hasTarget ? Value(target) : Value()},
                         {"persistent", hasTarget && (truthy(get(pass, "PERSISTENT")) || legacyNames.count(target) > 0)},
                         {"float", truthy(get(pass, "FLOAT")) || truthy(get(entry, "FLOAT"))},
                         {"width", size(nullish(width) ? get(entry, "WIDTH") : width, "WIDTH")},
                         {"height", size(nullish(height) ? get(entry, "HEIGHT") : height, "HEIGHT")}});
    ++index;
  }
  return out;
}

// ------------------------------------------------------------ tokens
enum class T { Ws, Comment, Id, Num, Punct };
struct Token {
  T type;
  std::string text;
};
using Tokens = std::vector<Token>;

bool idStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool idChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool hexDigit(char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }

// The TOKEN regex of isf.js: whitespace, comments, identifiers, numbers, one character.
Tokens tokenize(const std::string& code) {
  Tokens tokens;
  std::size_t i = 0;
  const std::size_t n = code.size();
  while (i < n) {
    const std::size_t start = i;
    const char c = code[i];
    T type = T::Punct;
    if (isSpace(c)) {
      while (i < n && isSpace(code[i])) ++i;
      type = T::Ws;
    } else if (c == '/' && i + 1 < n && code[i + 1] == '/') {
      while (i < n && code[i] != '\n') ++i;
      type = T::Comment;
    } else if (c == '/' && i + 1 < n && code[i + 1] == '*') {
      const auto end = code.find("*/", i + 2);
      i = end == std::string::npos ? n : end + 2;
      type = T::Comment;
    } else if (idStart(c)) {
      while (i < n && idChar(code[i])) ++i;
      type = T::Id;
    } else if (c == '0' && i + 2 < n && (code[i + 1] == 'x' || code[i + 1] == 'X') && hexDigit(code[i + 2])) {
      i += 2;
      while (i < n && hexDigit(code[i])) ++i;
      if (i < n && (code[i] == 'u' || code[i] == 'U')) ++i;
      type = T::Num;
    } else if (digit(c) || (c == '.' && i + 1 < n && digit(code[i + 1]))) {
      if (digit(c)) {
        while (i < n && digit(code[i])) ++i;
        if (i < n && code[i] == '.') { ++i; while (i < n && digit(code[i])) ++i; }
      } else {
        ++i;
        while (i < n && digit(code[i])) ++i;
      }
      if (i < n && (code[i] == 'e' || code[i] == 'E')) {
        std::size_t j = i + 1;
        if (j < n && (code[j] == '+' || code[j] == '-')) ++j;
        if (j < n && digit(code[j])) { i = j; while (i < n && digit(code[i])) ++i; }
      }
      if (i < n && std::string_view("fFuU").find(code[i]) != std::string_view::npos) ++i;
      type = T::Num;
    } else {
      ++i;
    }
    tokens.push_back({type, code.substr(start, i - start)});
  }
  return tokens;
}

bool significant(const Token& token) { return token.type != T::Ws && token.type != T::Comment; }
long count(const Tokens& tokens) { return static_cast<long>(tokens.size()); }
long nextSig(const Tokens& tokens, long index) {
  for (long j = index + 1; j < count(tokens); ++j) if (significant(tokens[j])) return j;
  return -1;
}
long prevSig(const Tokens& tokens, long index) {
  for (long j = index - 1; j >= 0; --j) if (significant(tokens[j])) return j;
  return -1;
}
const std::string& textAt(const Tokens& tokens, long index) {
  static const std::string none;
  return index >= 0 && index < count(tokens) ? tokens[index].text : none;
}
bool isPunct(const Token& token, const char* text) { return token.type == T::Punct && token.text == text; }

void checkBalance(const Tokens& tokens) {
  std::vector<char> stack;
  for (const Token& token : tokens) {
    if (token.type != T::Punct) continue;
    const char c = token.text[0];
    if (c == '(') stack.push_back(')');
    else if (c == '[') stack.push_back(']');
    else if (c == '{') stack.push_back('}');
    else if (c == ')' || c == ']' || c == '}') {
      const char top = stack.empty() ? 0 : stack.back();
      if (!stack.empty()) stack.pop_back();
      if (top != c) throw std::runtime_error("Unbalanced brackets in ISF shader.");
    }
  }
  if (!stack.empty()) throw std::runtime_error("Unbalanced brackets in ISF shader.");
}

// Drop #version and #extension lines: the runtime supplies its own header.
Tokens stripDirectives(const Tokens& tokens) {
  Tokens out;
  for (long i = 0; i < count(tokens); ++i) {
    const std::string directive = tokens[i].text == "#" ? textAt(tokens, nextSig(tokens, i)) : "";
    if (directive == "version" || directive == "extension") {
      while (i + 1 < count(tokens) && !(tokens[i + 1].type == T::Ws && tokens[i + 1].text.find('\n') != std::string::npos)) ++i;
      continue;
    }
    out.push_back(tokens[i]);
  }
  return out;
}

struct Context {
  std::set<std::string> known;
  bool hasVertex = false;
  Warn warn;
  std::set<std::string> overrides;
};

std::string joinNames(const std::vector<std::string>& names) {
  std::string out;
  for (const std::string& name : names) out += (out.empty() ? "" : ", ") + name;
  return out;
}

// Removes declarations the runtime provides (built-ins, inputs, buffers) and
// turns varyings into in/out. Custom uniforms are kept (they read as zero).
Tokens rewriteDeclarations(const Tokens& tokens, Context& ctx, const std::string& stage) {
  Tokens out;
  for (long i = 0; i < count(tokens); ++i) {
    const Token& token = tokens[i];
    if (token.type == T::Id && (token.text == "uniform" || token.text == "varying" || token.text == "attribute") && textAt(tokens, prevSig(tokens, i)) != ".") {
      long end = i;
      while (end < count(tokens) && tokens[end].text != ";") ++end;
      if (end >= count(tokens)) throw std::runtime_error("Unterminated " + token.text + " declaration in ISF shader.");
      std::vector<std::string> ids;
      for (long k = i; k < end; ++k) if (tokens[k].type == T::Id && !kQualifiers.count(tokens[k].text)) ids.push_back(tokens[k].text);
      if (ids.size() < 2) throw std::runtime_error("Malformed " + token.text + " declaration in ISF shader.");
      const std::vector<std::string> names(ids.begin() + 1, ids.end());
      if (token.text == "uniform") {
        std::vector<std::string> unknown;
        for (const std::string& name : names) if (!ctx.known.count(name)) unknown.push_back(name);
        if (unknown.empty()) { i = end; continue; }
        ctx.warn("Custom uniform " + joinNames(unknown) + " is not set by ISF and reads as zero.");
        out.push_back(token);
        continue;
      }
      if (token.text == "attribute") {
        if (stage == "vertex") ctx.warn("Vertex attributes are not supplied; isf_vertShaderInit() sets the position.");
        i = end;
        continue;
      }
      std::vector<std::string> custom;
      for (const std::string& name : names) if (!kBuiltins.count(name)) custom.push_back(name);
      if (custom.empty()) { i = end; continue; }
      if (stage == "fragment" && !ctx.hasVertex) {
        // No vertex shader sets it: the declaration stays as a plain global.
        ctx.warn("Varying " + joinNames(custom) + " has no vertex shader to set it and reads as zero.");
        continue;
      }
      out.push_back({T::Id, stage == "vertex" ? "out" : "in"});
      continue;
    }
    out.push_back(token);
  }
  return out;
}

// User definitions of functions that GLSL ES 3.00 made built-in must be renamed.
std::set<std::string> builtinOverrides(const Tokens& tokens) {
  std::set<std::string> names;
  for (long i = 0; i < count(tokens); ++i)
    if (tokens[i].type == T::Id && kEs3Functions.count(tokens[i].text) && textAt(tokens, nextSig(tokens, i)) == "(" && kTypes.count(textAt(tokens, prevSig(tokens, i))))
      names.insert(tokens[i].text);
  return names;
}

std::string translate(const Tokens& tokens, const std::function<std::string(const std::string&)>& rename, const std::string& stage) {
  std::string out;
  for (long i = 0; i < count(tokens); ++i) {
    const Token& token = tokens[i];
    if (token.type != T::Id) { out += token.text; continue; }
    const std::string& name = token.text;
    if (textAt(tokens, prevSig(tokens, i)) == ".") { out += name; continue; }  // swizzles and struct members
    const bool call = textAt(tokens, nextSig(tokens, i)) == "(";
    if (name == "gl_FragData" && stage == "fragment") {
      const long a = nextSig(tokens, i), b = nextSig(tokens, a), c = nextSig(tokens, b);
      if (textAt(tokens, a) != "[" || textAt(tokens, b) != "0" || textAt(tokens, c) != "]") throw std::runtime_error("gl_FragData with multiple render targets is not supported.");
      out += "isf_FragColor";
      i = c;
      continue;
    }
    if (name == "gl_FragColor" && stage == "fragment") { out += "isf_FragColor"; continue; }
    if (name == "vv_FragNormCoord") { out += "isf_FragNormCoord"; continue; }
    if (const auto found = kGlsl1.find(name); call && found != kGlsl1.end()) { out += found->second; continue; }
    // A variable called "texture" would hide the ES3 texture() function.
    if (name == "texture") { out += call ? name : "isf_u_texture"; continue; }
    out += rename(name);
  }
  return out;
}

const char* const kVertexInit =
    "void isf_vertShaderInit() {\n"
    "  vec2 isf_p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "  isf_FragNormCoord = isf_p;\n"
    "  gl_Position = vec4(isf_p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

std::string preamble(const std::string& stage, const Array& uniforms, const std::vector<std::string>& samplers) {
  static const std::map<std::string, std::string> types{{"float", "float"}, {"bool", "bool"}, {"long", "int"}, {"color", "vec4"}, {"point", "vec2"}};
  std::vector<std::string> lines{"#version 300 es", "precision highp float;", "precision highp int;", "precision highp sampler2D;",
                                 "uniform int PASSINDEX;", "uniform vec2 RENDERSIZE;", "uniform float TIME;", "uniform float TIMEDELTA;", "uniform vec4 DATE;", "uniform int FRAMEINDEX;"};
  for (const Value& uniform : uniforms) {
    const auto type = types.find(str(get(uniform, "type")));
    lines.push_back("uniform " + (type != types.end() ? type->second : std::string("undefined")) + " " + str(get(uniform, "glsl")) + ";");
  }
  for (const std::string& name : samplers) {
    lines.push_back("uniform sampler2D " + name + ";");
    lines.push_back("uniform vec2 _" + name + "_imgSize;");
  }
  for (const char* line : {"#define IMG_SIZE(img) vec2(textureSize(img, 0))", "#define IMG_NORM_PIXEL(img, c) texture(img, c)",
                           "#define IMG_PIXEL(img, c) texture(img, (c) / vec2(textureSize(img, 0)))", "#define IMG_THIS_PIXEL(img) texture(img, isf_FragNormCoord)",
                           "#define IMG_THIS_NORM_PIXEL(img) texture(img, isf_FragNormCoord)", "#define IMG_NORM_PIXEL_2D(img, s, c) texture(img, c)",
                           "#define IMG_PIXEL_2D(img, s, c) texture(img, (c) / (s))", "#define IMG_THIS_PIXEL_2D(img, s) texture(img, isf_FragNormCoord)",
                           "#define IMG_THIS_NORM_PIXEL_2D(img, s) texture(img, isf_FragNormCoord)", "#define IMG_NORM_PIXEL_RECT(img, s, c) texture(img, c)",
                           "#define IMG_PIXEL_RECT(img, s, c) texture(img, (c) / (s))", "#define IMG_THIS_PIXEL_RECT(img, s) texture(img, isf_FragNormCoord)",
                           "#define ISF_PRISMVJ 1"})
    lines.push_back(line);
  if (stage == "vertex") {
    lines.push_back("out vec2 isf_FragNormCoord;");
    lines.push_back(kVertexInit);
    lines.push_back("#define vv_vertShaderInit isf_vertShaderInit");
  } else {
    lines.push_back("in vec2 isf_FragNormCoord;");
    lines.push_back("out vec4 isf_FragColor;");
  }
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) out += (i ? "\n" : "") + lines[i];
  return out + "\n";
}

bool declarationStart(const std::string& text) { return kTypes.count(text) || text == "mat2x2" || text == "mat3x3" || text == "mat4x4"; }
std::string joined(const Tokens& tokens, std::size_t from, std::size_t to, bool onlySignificant) {
  std::string out;
  for (std::size_t k = from; k < to && k < tokens.size(); ++k) if (!onlySignificant || significant(tokens[k])) out += tokens[k].text;
  return out;
}

// GLSL ES only allows constant global initializers; desktop ISF shaders often
// write "vec2 center = RENDERSIZE * 0.5;". Such globals are declared without
// the initializer and assigned at the top of main(), which runs first.
Tokens hoistGlobals(const Tokens& tokens) {
  std::vector<std::string> assignments;
  Tokens out;
  int depth = 0;
  const long total = count(tokens);
  for (long i = 0; i < total; ++i) {
    const Token& token = tokens[i];
    if (isPunct(token, "{")) ++depth;
    if (isPunct(token, "}")) --depth;
    const long prev = prevSig(tokens, i);
    const bool lineStart = i == 0 || tokens[i - 1].text.find('\n') != std::string::npos || textAt(tokens, prev) == ";" || textAt(tokens, prev) == "}" || prev < 0;
    if (depth == 0 && token.type == T::Id && declarationStart(token.text) && lineStart && textAt(tokens, prev) != "#") {
      long end = i;
      int nest = 0;
      bool isFunction = false;
      for (; end < total; ++end) {
        const std::string text = tokens[end].type == T::Punct ? tokens[end].text : "";
        if (text == "(" || text == "[") {
          if (text == "(" && nest == 0 && std::none_of(tokens.begin() + i, tokens.begin() + end, [](const Token& t) { return t.text == "="; })) { isFunction = true; break; }
          ++nest;
        } else if (text == ")" || text == "]") {
          --nest;
        } else if (text == ";" && nest == 0) {
          break;
        } else if (text == "{" && nest == 0) {
          isFunction = true;
          break;
        }
      }
      const Tokens statement(tokens.begin() + i, tokens.begin() + std::min(end, total));
      if (!isFunction && end < total && std::any_of(statement.begin(), statement.end(), [](const Token& t) { return isPunct(t, "="); })) {
        // Split top-level declarators: "float a = 1.0, b = x;".
        std::vector<Tokens> parts(1);
        int level = 0;
        for (const Token& item : statement) {
          if (item.type == T::Punct && (item.text == "(" || item.text == "[")) ++level;
          if (item.type == T::Punct && (item.text == ")" || item.text == "]")) --level;
          if (isPunct(item, ",") && level == 0) { parts.emplace_back(); continue; }
          parts.back().push_back(item);
        }
        std::vector<std::string> declared;
        std::string type;
        for (std::size_t index = 0; index < parts.size(); ++index) {
          const Tokens& part = parts[index];
          long equals = -1;
          for (std::size_t k = 0; k < part.size(); ++k) if (isPunct(part[k], "=")) { equals = static_cast<long>(k); break; }
          const std::size_t headEnd = equals < 0 ? part.size() : static_cast<std::size_t>(equals);
          if (index == 0) {
            Tokens names;
            for (std::size_t k = 0; k < headEnd; ++k) if (significant(part[k])) names.push_back(part[k]);
            long nameIndex = -1;
            for (std::size_t k = 1; k < names.size(); ++k)
              if (names[k].type == T::Id && !kQualifiers.count(names[k].text) && !declarationStart(names[k].text)) { nameIndex = static_cast<long>(k); break; }
            // slice(0, -1) and slice(-1) when no name was found.
            const std::size_t split = nameIndex >= 0 ? static_cast<std::size_t>(nameIndex) : names.empty() ? 0 : names.size() - 1;
            type.clear();
            for (std::size_t k = 0; k < split; ++k) type += (k ? " " : "") + names[k].text;
            declared.push_back(joined(names, split, names.size(), false));
          } else {
            declared.push_back(joined(part, 0, headEnd, true));
          }
          std::string target = declared.back();
          if (const auto bracket = target.find('['); bracket != std::string::npos) target = target.substr(0, bracket);
          if (equals >= 0) assignments.push_back(target + " = " + trim(joined(part, static_cast<std::size_t>(equals) + 1, part.size(), false)) + ";");
        }
        const Tokens replaced = tokenize(type + " " + joinNames(declared) + ";");
        out.insert(out.end(), replaced.begin(), replaced.end());
        i = end;
        continue;
      }
    }
    out.push_back(token);
  }
  if (assignments.empty()) return tokens;
  // Insert after main's opening brace.
  for (long i = 0; i < count(out); ++i) {
    if (out[i].type == T::Id && out[i].text == "main" && textAt(out, nextSig(out, i)) == "(") {
      long close = -1;
      for (long k = i + 1; k < count(out); ++k) if (out[k].text == ")") { close = k; break; }
      const long brace = nextSig(out, close);
      if (textAt(out, brace) != "{") continue;
      std::string text = "\n  ";
      for (std::size_t k = 0; k < assignments.size(); ++k) text += (k ? "\n  " : "") + assignments[k];
      const Tokens inserted = tokenize(text + "\n");
      out.insert(out.begin() + brace + 1, inserted.begin(), inserted.end());
      return out;
    }
  }
  return tokens;
}

Tokens prepareStage(const std::string& code, const std::string& stage, Context& ctx) {
  Tokens tokens = stripDirectives(tokenize(code));
  checkBalance(tokens);
  tokens = hoistGlobals(rewriteDeclarations(tokens, ctx, stage));
  bool hasMain = false;
  for (long i = 0; i < count(tokens) && !hasMain; ++i) hasMain = tokens[i].type == T::Id && tokens[i].text == "main" && textAt(tokens, nextSig(tokens, i)) == "(";
  if (!hasMain) throw std::runtime_error("ISF " + stage + " shader has no main() function.");
  for (const std::string& name : builtinOverrides(tokens)) ctx.overrides.insert(name);
  return tokens;
}

std::string baseName(const std::string& fileName) {
  std::string name = slice(fileName, 512);
  if (const auto slash = name.find_last_of("\\/"); slash != std::string::npos) name = name.substr(slash + 1);
  static const std::regex extension(R"(\.(fs|frag|glsl|isf|txt)$)", std::regex::icase);
  return std::regex_replace(name, extension, "");
}

// /\bword\b/.test(text)
bool hasWord(const std::string& text, const std::string& word) {
  for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
    const bool before = at == 0 || !idChar(text[at - 1]);
    const bool after = at + word.size() >= text.size() || !idChar(text[at + word.size()]);
    if (before && after) return true;
  }
  return false;
}

Object withGlsl(const Value& item, const std::function<std::string(const std::string&)>& rename) {
  Object out = item.asObject();
  out["glsl"] = rename(str(get(item, "name")));
  return out;
}
}  // namespace

Value parseSizeExpression(const Value& source, const std::vector<std::string>& variables) {
  return parseSizeExpression(source, std::set<std::string>(variables.begin(), variables.end()));
}

std::string kindOf(const Value& header) {
  std::set<std::string> names;
  if (const Value* inputs = get(header, "INPUTS"); inputs && inputs->isArray())
    for (const Value& input : inputs->asArray())
      if (const Value* name = get(input, "NAME"); isString(name)) names.insert(name->asString());
  if (names.count("startImage") && names.count("endImage")) return "transition";
  return names.count("inputImage") ? "effect" : "source";
}

Value parse(const std::string& text, const Options& options) {
  if (text.size() > kText) throw std::runtime_error("ISF shader is too large (limit 512 KB).");
  if (options.vertex.size() > kText) throw std::runtime_error("ISF vertex shader is invalid or too large.");
  if (text.find('\0') != std::string::npos || options.vertex.find('\0') != std::string::npos) throw std::runtime_error("ISF shader contains binary data.");
  std::vector<std::string> warnings;
  const Warn warn = [&](const std::string& message) {
    if (warnings.size() < 64 && std::find(warnings.begin(), warnings.end(), message) == warnings.end()) warnings.push_back(message);
  };
  // splitHeader(): the first /* */ comment whose text starts with "{".
  const long long start = findHeader(text);
  if (start < 0) throw std::runtime_error("Not an ISF shader: missing the leading /*{ JSON }*/ header.");
  const auto headerStart = static_cast<std::size_t>(start);
  const auto end = text.find("*/", headerStart + 2);
  if (end == std::string::npos) throw std::runtime_error("ISF header comment is not closed.");
  const std::string raw = text.substr(headerStart + 2, end - headerStart - 2);
  if (raw.size() > kHeader) throw std::runtime_error("ISF JSON header is too large.");
  Value header;
  try {
    header = json::parse(stripTrailingCommas(stripComments(raw)));
  } catch (const std::exception& problem) {
    throw std::runtime_error(std::string("Invalid ISF JSON header: ") + problem.what());
  }
  if (!header.isObject()) throw std::runtime_error("ISF JSON header must be an object.");
  const std::string body = text.substr(0, headerStart) + text.substr(end + 2);

  Inputs inputs = readInputs(header, warn);
  const Array passes = readPasses(header, inputs.names, warn);
  std::string kind = kindOf(header);
  if (kind == "source" && hasWord(body, "inputImage")) {
    kind = "effect";
    inputs.images.push_back(Object{{"name", "inputImage"}, {"role", "input"}});
    warn("inputImage is used without being declared; it is treated as the effect input.");
  }
  if (kind == "transition" && std::none_of(inputs.uniforms.begin(), inputs.uniforms.end(), [](const Value& u) { return str(get(u, "role")) == "progress"; })) {
    if (inputs.names.count("progress")) throw std::runtime_error("A transition's \"progress\" input must be a float.");
    inputs.uniforms.push_back(Object{{"name", "progress"}, {"type", "float"}, {"role", "progress"}});
    warn("Transition has no \"progress\" input; one is supplied.");
  }
  // importedImages()
  {
    const Value* imported = get(header, "IMPORTED");
    std::vector<std::optional<Value>> names;  // the NAME (absent: undefined), or the object key
    std::vector<const Value*> items;
    if (imported && imported->isArray()) {
      for (const Value& item : imported->asArray()) {
        const Value* name = get(item, "NAME");
        names.push_back(name ? std::optional(*name) : std::nullopt);
        items.push_back(&item);
      }
    } else if (imported && imported->isObject()) {
      for (const auto& [key, item] : imported->asObject()) {
        names.push_back(Value(key));
        items.push_back(&item);
      }
    }
    for (std::size_t k = 0; k < names.size() && k < kImages; ++k) {
      checkName(names[k] ? &*names[k] : nullptr, "imported image");
      const std::string name = names[k]->asString();
      const Value* path = get(items[k], "PATH");
      if (inputs.names.count(name)) throw std::runtime_error("Imported image \"" + name + "\" clashes with an input.");
      inputs.images.push_back(Object{{"name", name}, {"role", "imported"}, {"path", isString(path) ? slice(path->asString(), 512) : ""}});
    }
  }
  {
    std::vector<std::string> targets;
    for (const Value& pass : passes)
      if (const Value* target = get(pass, "target"); isString(target) && std::find(targets.begin(), targets.end(), target->asString()) == targets.end())
        targets.push_back(target->asString());
    for (const std::string& name : targets) {
      if (std::any_of(inputs.images.begin(), inputs.images.end(), [&](const Value& image) { return str(get(image, "name")) == name; }))
        throw std::runtime_error("ISF pass target \"" + name + "\" clashes with an image.");
      inputs.images.push_back(Object{{"name", name}, {"role", "buffer"}});
    }
  }
  if (inputs.images.size() > kImages) throw std::runtime_error("ISF shader uses too many images and buffers (limit 12).");

  Context ctx;
  ctx.known = kBuiltins;
  ctx.known.insert(inputs.names.begin(), inputs.names.end());
  for (const Value& image : inputs.images) ctx.known.insert(str(get(image, "name")));
  static const std::regex mainCall(R"(\bmain\s*\()");
  ctx.hasVertex = std::regex_search(options.vertex, mainCall);
  ctx.warn = warn;
  // Built-in overrides found in either stage are renamed in both.
  const Tokens fragmentTokens = prepareStage(body, "fragment", ctx);
  std::optional<Tokens> vertexTokens;
  if (ctx.hasVertex) vertexTokens = prepareStage(options.vertex, "vertex", ctx);
  const std::function<std::string(const std::string&)> rename = [&](const std::string& name) {
    return kReserved.count(name) || ctx.overrides.count(name) ? "isf_u_" + name : name;
  };
  Array uniforms, images;
  std::vector<std::string> samplers;
  for (const Value& uniform : inputs.uniforms) uniforms.push_back(withGlsl(uniform, rename));
  for (const Value& image : inputs.images) {
    Object out = withGlsl(image, rename);
    samplers.push_back(out["glsl"].asString());
    images.push_back(out);
  }
  const Object program{{"fragment", preamble("fragment", uniforms, samplers) + translate(fragmentTokens, rename, "fragment")},
                       {"vertex", preamble("vertex", uniforms, samplers) + (vertexTokens ? translate(*vertexTokens, rename, "vertex") : "void main() {\n  isf_vertShaderInit();\n}\n")}};

  const std::string base = baseName(options.fileName);
  std::string slug;
  for (char c : base) {
    const char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if ((lower >= 'a' && lower <= 'z') || digit(lower)) slug += lower;
    else if (slug.empty() || slug.back() != '-') slug += '-';
  }
  while (!slug.empty() && slug.front() == '-') slug.erase(slug.begin());
  while (!slug.empty() && slug.back() == '-') slug.pop_back();
  slug = slug.substr(0, 100);
  if (slug.empty()) slug = "shader";
  Array categories;
  if (const Value* list = get(header, "CATEGORIES"); list && list->isArray())
    for (const Value& item : list->asArray())
      if (item.isString() && !trim(item.asString()).empty() && categories.size() < 8) categories.push_back(slice(trim(item.asString()), 40));
  const std::string name = slice(trim(std::regex_replace(base, std::regex("_+"), " ")), 80);
  Object isfObject{{"kind", kind}, {"program", program}, {"passes", passes}, {"uniforms", uniforms}, {"images", images},
                   {"assets", options.assets.isObject() ? options.assets : Value()}};
  Object definition{{"id", options.id.empty() ? "isf:" + slug : options.id}, {"name", name.empty() ? "ISF Shader" : name},
                    {"category", categories.empty() ? Value("ISF") : categories[0]}, {"categories", categories}, {"params", inputs.params}, {"isf", isfObject}};
  if (const Value* description = get(header, "DESCRIPTION"); isString(description) && !trim(description->asString()).empty())
    definition["description"] = slice(trim(description->asString()), 500);
  const Value* creditValue = get(header, "CREDIT");
  const std::string credit = isString(creditValue) ? slice(trim(creditValue->asString()), 200) : "";
  if (!credit.empty() || !options.author.empty()) definition["credit"] = slice(!credit.empty() ? credit : options.author, 200);
  static const std::regex link("^https://editor\\.isf\\.video/shaders/[a-f0-9]{24}$");
  if (std::regex_match(options.link, link)) definition["link"] = options.link;
  Array warningList;
  for (const std::string& message : warnings) warningList.push_back(message);
  return Object{{"definition", definition}, {"kind", kind}, {"warnings", warningList}};
}

Value catalogEntry(const Value& definition) {
  Object entry{{"id", *get(definition, "id")}, {"name", *get(definition, "name")}, {"category", *get(definition, "category")}, {"kind", "isf"}};
  if (const Value* description = get(definition, "description")) entry["description"] = *description;
  Array params;
  if (const Value* list = get(definition, "params"); list && list->isArray())
    for (const Value& param : list->asArray()) {
      Object out = param.asObject();
      std::string uniform = "p_";
      for (char c : str(get(param, "key"))) uniform += idChar(c) ? c : '_';
      out["uniform"] = str(get(param, "type")) == "text" ? Value() : Value(uniform);
      params.push_back(out);
    }
  entry["params"] = params;
  Object isfOut;
  if (const Value* isf = get(definition, "isf"))
    for (const char* key : {"kind", "program", "passes", "uniforms", "images", "assets"})
      if (const Value* value = get(isf, key)) isfOut[key] = *value;
  entry["isf"] = isfOut;
  return entry;
}

}  // namespace prism::logic::isf
