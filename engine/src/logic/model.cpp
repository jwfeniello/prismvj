#include "logic/model.h"

#include <map>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
#include <regex>
#include <set>
#include <vector>

#include "logic/registry.h"

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr int kLayers = 32, kDecks = 32, kColumns = 64, kClips = 4096, kEffects = 32, kMappings = 256, kCues = 6, kGroups = 16, kShortcuts = 1024;
const std::vector<std::string> kKinds{"video", "audio", "image", "source", "effect"};
const std::vector<std::string> kShortcutSources{"key", "midi", "osc", "dmx"};
const std::vector<std::string> kCurves{"overlap", "linear", "smooth", "cut"};
const std::vector<std::string> kBehaviours{"fade", "jump", "jump-return", "cut"};
const std::vector<std::string> kShortcutModes{"toggle", "momentary", "trigger", "value", "relative", "set"};
const std::vector<std::string> kDirections{"forward", "backward", "pause", "random"};
const std::vector<std::string> kTargets{"own", "selected", "free"};
const std::vector<std::string> kAuto{"off", "next", "previous", "random"};
const std::vector<double> kBeatLoops{0, 0.25, 0.5, 1, 2, 4};
const std::vector<double> kBpmSpeeds{0, 0.125, 0.25, 0.5, 1, 2, 4, 8, 16};

Registry& registry() { return Registry::instance(); }
const Value* get(const Value* v, const char* key) { return v && v->isObject() ? v->find(key) : nullptr; }
const Value* get(const Value& v, const char* key) { return v.isObject() ? v.find(key) : nullptr; }
bool record(const Value* v) { return v && v->isObject(); }
bool finite(const Value* v) { return v && v->isNumber() && std::isfinite(v->asNumber()); }
double number(const Value* v, double fallback, double min, double max) { return finite(v) ? std::min(max, std::max(min, v->asNumber())) : fallback; }
double jsRound(double value) { return std::floor(value + 0.5); }
std::string choice(const Value* v, const std::vector<std::string>& values, const std::string& fallback) {
  return v && v->isString() && std::find(values.begin(), values.end(), v->asString()) != values.end() ? v->asString() : fallback;
}
// choice() for numbers (Array.prototype.includes: SameValueZero).
double choiceNumber(const Value* v, const std::vector<double>& values, double fallback) {
  return v && v->isNumber() && std::find(values.begin(), values.end(), v->asNumber()) != values.end() ? v->asNumber() + 0.0 : fallback;
}
std::string str(const Value* v, const std::string& fallback = "", std::size_t max = 256) { return v && v->isString() ? sliceUtf16(v->asString(), max) : fallback; }
bool boolean(const Value* v, bool fallback = false) { return v && v->isBool() ? v->asBool() : fallback; }
bool truthy(const Value* v) {
  if (!v || v->isNull()) return false;
  if (v->isBool()) return v->asBool();
  if (v->isNumber()) return v->asNumber() != 0 && !std::isnan(v->asNumber());
  if (v->isString()) return !v->asString().empty();
  return true;
}
bool validId(const Value* v) {
  static const std::regex pattern("^[a-zA-Z0-9_-]{1,100}$");
  if (!v || !v->isString()) return false;
  const std::string& id = v->asString();
  return std::regex_match(id, pattern) && id != "__proto__" && id != "constructor" && id != "prototype";
}
std::string safeId(const Value* v, const std::string& prefix) { return validId(v) ? v->asString() : modelUid(prefix); }
// String(value) for property keys (own(object, key)).
std::string keyOf(const Value* v) {
  if (!v) return "undefined";
  if (v->isString()) return v->asString();
  if (v->isNull()) return "null";
  if (v->isBool()) return v->asBool() ? "true" : "false";
  if (v->isNumber()) return json::serialize(*v);
  return "[object Object]";
}

// array(): absent is the fallback; anything else must be an array within the limit.
const Array* array(const Value* v, const std::string& label, std::size_t max) {
  if (!v) return nullptr;
  if (!v->isArray()) throw ModelError("TypeError", label + " must be an array.");
  if (v->asArray().size() > max) throw ModelError("RangeError", label + " exceeds the limit of " + std::to_string(max) + ".");
  return &v->asArray();
}

Value param(const char* key, const char* label, double min, double max, std::optional<double> fallback = std::nullopt) {
  Object out{{"key", key}, {"label", label}, {"type", "float"}, {"min", min}, {"max", max}};
  if (fallback) out["default"] = *fallback;
  return out;
}
Value toggle(const char* key, const char* label) { return Object{{"key", key}, {"label", label}, {"type", "bool"}, {"min", 0}, {"max", 1}}; }
std::vector<Value> transformParams() {
  return {param("scale", "Scale", 0, 10, 1), param("x", "Position X", -1, 1, 0), param("y", "Position Y", -1, 1, 0), param("rotation", "Rotate Z", -180, 180, 0),
          param("rotationX", "Rotate X", -180, 180, 0), param("rotationY", "Rotate Y", -180, 180, 0), param("anchorX", "Anchor X", -4096, 4096, 0),
          param("anchorY", "Anchor Y", -4096, 4096, 0), param("anchorZ", "Anchor Z", -4096, 4096, 0)};
}
const std::map<std::string, std::vector<Value>>& propertyParams() {
  static const std::map<std::string, std::vector<Value>> table = [] {
    std::map<std::string, std::vector<Value>> t;
    auto with = [](std::vector<Value> head, const std::vector<Value>& tail, std::vector<Value> after) {
      head.insert(head.end(), tail.begin(), tail.end());
      head.insert(head.end(), after.begin(), after.end());
      return head;
    };
    const auto transform = transformParams();
    t["clip"] = with({param("opacity", "Opacity", 0, 1, 1), param("volume", "Volume", 0, 4, 1), param("pan", "Pan", -1, 1, 0), param("speed", "Speed", 0, 4, 1),
                      param("inPoint", "In point", 0, 0.999, 0), param("outPoint", "Out point", 0.001, 1, 1)},
                     transform, {toggle("paused", "Pause")});
    t["layer"] = with({param("opacity", "Video", 0, 1, 1), param("volume", "Audio", 0, 1, 1), param("av", "Master", 0, 1, 1), param("pan", "Pan", -1, 1, 0), param("transition", "Transition", 0, 10, 0)},
                      transform, {toggle("bypass", "Bypass"), toggle("solo", "Solo")});
    t["group"] = with({param("opacity", "Video", 0, 1, 1), param("volume", "Audio", 0, 1, 1), param("pan", "Pan", -1, 1, 0), param("speed", "Speed", 0, 4, 1)}, transform,
                      {toggle("bypass", "Bypass"), toggle("solo", "Solo")});
    std::vector<Value> compositionTransform;
    for (const Value& item : transform) {
      const std::string key = item.find("key")->asString();
      if (key.rfind("anchor", 0) == 0 || key == "x" || key == "y") continue;
      compositionTransform.push_back(item);
    }
    t["composition"] = with({param("masterOpacity", "Video", 0, 1, 1), param("masterVolume", "Audio", 0, 4, 1), param("av", "Master", 0, 1, 1), param("crossfader", "Crossfader", 0, 1, 0.5),
                             param("speed", "Speed", 0, 4, 1), param("bpm", "BPM", 20, 300, 120), param("pan", "Pan", -1, 1, 0)},
                            compositionTransform, {toggle("bypass", "Bypass"), toggle("blackout", "Blackout"), toggle("paused", "Pause")});
    return t;
  }();
  return table;
}
const std::map<std::string, std::vector<std::string>>& dashboardKeys() {
  static const std::map<std::string, std::vector<std::string>> table{
      {"clip", {"opacity", "volume", "speed", "scale", "rotation", "pan", "x", "y"}},
      {"layer", {"opacity", "volume", "transition", "scale", "rotation", "pan", "x", "y"}},
      {"group", {"opacity", "volume", "speed", "scale", "rotation", "pan", "x", "y"}},
      {"composition", {"masterOpacity", "masterVolume", "crossfader", "speed", "scale", "rotation", "pan", "bpm"}},
  };
  return table;
}
Value findParam(const Value* definition, const std::string& key) {
  const Value* params = get(definition, "params");
  if (params && params->isArray())
    for (const Value& item : params->asArray()) if (const Value* k = item.find("key"); k && k->isString() && k->asString() == key) return item;
  return Value();
}

Value mediaReference(const Value* v, const std::string& prefix) {
  if (!record(v)) return Value();
  return Object{{"id", safeId(get(v, "id"), prefix)}, {"path", str(get(v, "path"), "", 32768)}, {"url", str(get(v, "url"), "", 32768)}};
}
Value mask(const Value* v) {
  Value media = mediaReference(v, "mask");
  if (media.isNull()) return media;
  Object out = media.asObject();
  out["enabled"] = boolean(get(v, "enabled"), true);
  out["invert"] = boolean(get(v, "invert"));
  return out;
}
Value renderOrder(const Value* v) {
  const std::vector<std::string> stages{"effects", "mask", "transform"};
  std::vector<std::string> selected;
  if (v && v->isArray())
    for (const Value& item : v->asArray())
      if (item.isString() && std::find(stages.begin(), stages.end(), item.asString()) != stages.end() && std::find(selected.begin(), selected.end(), item.asString()) == selected.end())
        selected.push_back(item.asString());
  for (const auto& stage : stages) if (std::find(selected.begin(), selected.end(), stage) == selected.end()) selected.push_back(stage);
  Array out;
  for (const auto& s : selected) out.push_back(s);
  return out;
}
void transform3D(const Value* input, Object& out) {
  out["rotationX"] = number(get(input, "rotationX"), 0, -36000, 36000);
  out["rotationY"] = number(get(input, "rotationY"), 0, -36000, 36000);
  out["anchorX"] = number(get(input, "anchorX"), 0, -65536, 65536);
  out["anchorY"] = number(get(input, "anchorY"), 0, -65536, 65536);
  out["anchorZ"] = number(get(input, "anchorZ"), 0, -65536, 65536);
}
Value dimension(const Value* v) { return finite(v) && v->asNumber() >= 0 ? Value(std::min(65536.0, v->asNumber())) : Value(); }
Value favorites(const Value* v) {
  const Array defaults{"normal", "add", "screen"};
  const Array& list = v && v->isArray() ? v->asArray() : defaults;
  Array out;
  std::set<std::string> seen;
  for (const Value& item : list) {
    const std::string blend = registry().normalizeBlend(&item, "");
    const auto& ids = registry().blendIds();
    if (std::find(ids.begin(), ids.end(), blend) == ids.end() || !seen.insert(blend).second) continue;
    out.push_back(blend);
    if (out.size() == 3) break;
  }
  return out;
}

Value effects(const Value* value, bool audio) {
  const Array* list = array(value, audio ? "Audio effects" : "Effects", kEffects);
  Array out;
  if (!list) return out;
  for (const Value& item : *list) {
    if (!item.isObject() || !isDefinitionId(get(item, "type"))) continue;
    const std::string type = get(item, "type")->asString();
    const Value* definition = registry().definition(audio ? Registry::Kind::AudioEffect : Registry::Kind::Effect, type);
    if (!definition && type.rfind("isf:", 0) != 0) continue;
    Value values = record(get(item, "params")) ? *get(item, "params") : item.asObject().count("amount") ? Value(Object{{"amount", *get(item, "amount")}}) : Value(Object{});
    Object effect{{"id", safeId(get(item, "id"), "effect")}, {"type", type}, {"enabled", boolean(get(item, "enabled"), true)}};
    if (!audio) {
      effect["opacity"] = number(get(item, "opacity"), 1, 0, 1);
      effect["blend"] = registry().normalizeBlend(get(item, "blend"), "normal");
    }
    effect["params"] = normalizeDefinitionParams(definition, &values);
    effect["animations"] = normalizeAnimations(get(item, "animations"), audio ? "audiofx" : "effect", Value(effect));
    out.push_back(effect);
  }
  return out;
}

Value sourceParams(const std::string& source, const Value* values, const std::string& color) {
  const Value* definition = registry().definition(Registry::Kind::Source, source);
  Object input = record(values) ? values->asObject() : Object{};
  const Value colorParam = findParam(definition, "color");
  const Value* colorType = get(colorParam, "type");
  const Value* given = input.count("color") ? &input.at("color") : nullptr;
  if (!colorParam.isNull() && colorType && colorType->isString() && colorType->asString() == "color" && !(given && given->isString())) input["color"] = color;
  const Value inputValue(input);
  return normalizeDefinitionParams(definition, &inputValue);
}

using Unique = std::function<std::string(const Value*, const std::string&)>;

Value group(const Value& item, std::size_t index, const Unique& unique) {
  if (!item.isObject()) throw ModelError("TypeError", "Group " + std::to_string(index + 1) + " is invalid.");
  Object result{{"id", unique(get(item, "id"), "group")}};
  result["name"] = str(get(item, "name"), "Group " + std::to_string(index + 1));
  result["opacity"] = number(get(item, "opacity"), 1, 0, 1);
  result["volume"] = number(get(item, "volume"), 1, 0, 1);
  result["pan"] = number(get(item, "pan"), 0, -1, 1);
  result["speed"] = number(get(item, "speed"), 1, 0, 16);
  result["blend"] = registry().normalizeBlend(get(item, "blend"));
  result["bypass"] = boolean(get(item, "bypass"));
  result["solo"] = boolean(get(item, "solo"));
  result["crossfader"] = choice(get(item, "crossfader"), {"A", "B", "none"}, "none");
  result["ignoreColumn"] = boolean(get(item, "ignoreColumn"));
  result["locked"] = boolean(get(item, "locked"));
  result["collapsed"] = boolean(get(item, "collapsed"));
  result["scale"] = number(get(item, "scale"), 1, 0, 20);
  result["x"] = number(get(item, "x"), 0, -64, 64);
  result["y"] = number(get(item, "y"), 0, -64, 64);
  result["rotation"] = number(get(item, "rotation"), 0, -36000, 36000);
  transform3D(&item, result);
  result["mask"] = mask(get(item, "mask"));
  result["renderOrder"] = renderOrder(get(item, "renderOrder"));
  result["effects"] = effects(get(item, "effects"), false);
  result["audioEffects"] = effects(get(item, "audioEffects"), true);
  result["dashboard"] = normalizeDashboard(get(item, "dashboard"), "group");
  if (result["mask"].isObject()) {
    Object m = result["mask"].asObject();
    const Value id = m["id"];
    m["id"] = unique(&id, "mask");
    result["mask"] = m;
  }
  result["animations"] = normalizeAnimations(get(item, "animations"), "group", Value(result));
  return result;
}

Value shortcuts(const Value* value) {
  Array out;
  const Array* list = array(value, "Shortcuts", kShortcuts);
  if (!list) return out;
  for (const Value& item : *list) {
    if (!item.isObject() || !get(item, "source") || !get(item, "source")->isString() ||
        std::find(kShortcutSources.begin(), kShortcutSources.end(), get(item, "source")->asString()) == kShortcutSources.end() || !get(item, "target") || !get(item, "target")->isString())
      continue;
    const Value* input = record(get(item, "input")) ? get(item, "input") : nullptr;
    out.push_back(Object{
        {"id", safeId(get(item, "id"), "shortcut")}, {"source", *get(item, "source")}, {"target", str(get(item, "target"), "", 300)}, {"mode", choice(get(item, "mode"), kShortcutModes, "value")},
        {"input", Object{{"code", str(get(input, "code"), "", 64)}, {"shift", boolean(get(input, "shift"))}, {"ctrl", boolean(get(input, "ctrl"))}, {"alt", boolean(get(input, "alt"))},
                         {"type", choice(get(input, "type"), {"note", "cc", "pitch"}, "cc")}, {"channel", jsRound(number(get(input, "channel"), 0, 0, 15))},
                         {"number", jsRound(number(get(input, "number"), 0, 0, 127))}, {"device", str(get(input, "device"), "", 128)}, {"address", str(get(input, "address"), "", 256)},
                         {"universe", jsRound(number(get(input, "universe"), 0, 0, 32767))}, {"dmxChannel", jsRound(number(get(input, "dmxChannel"), 1, 1, 512))}}},
        {"min", number(get(item, "min"), 0, 0, 1)}, {"max", number(get(item, "max"), 1, 0, 1)}, {"invert", boolean(get(item, "invert"))}, {"feedback", boolean(get(item, "feedback"), true)},
        {"value", number(get(item, "value"), 1, 0, 1)}, {"group", str(get(item, "group"), "", 64)}, {"enabled", boolean(get(item, "enabled"), true)},
        {"targetMode", choice(get(item, "targetMode"), {"fixed", "selected"}, "fixed")}});
  }
  return out;
}

void stripURL(Value& media) {
  if (!media.isObject()) return;
  Object m = media.asObject();
  const std::string path = m.count("path") && m["path"].isString() ? m["path"].asString() : "";
  const std::string url = m.count("url") && m["url"].isString() ? m["url"].asString() : "";
  if (!path.empty() || url.rfind("blob:", 0) == 0) { m["url"] = ""; media = m; }
}
}  // namespace

std::string modelUid(const std::string& prefix) {
  static thread_local std::mt19937_64 random{std::random_device{}()};
  std::uniform_int_distribution<unsigned> byte(0, 255);
  unsigned char b[16];
  for (auto& v : b) v = static_cast<unsigned char>(byte(random));
  b[6] = static_cast<unsigned char>((b[6] & 0x0F) | 0x40);
  b[8] = static_cast<unsigned char>((b[8] & 0x3F) | 0x80);
  char text[37];
  std::snprintf(text, sizeof text, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
  return prefix + "-" + text;
}

Value modelConstants() {
  auto list = [](const std::vector<std::string>& values) { Array out; for (const auto& v : values) out.push_back(v); return out; };
  return Object{{"LIMITS", Object{{"layers", kLayers}, {"decks", kDecks}, {"columns", kColumns}, {"clips", kClips}, {"effects", kEffects}, {"mappings", kMappings}, {"cues", kCues},
                                  {"groups", kGroups}, {"shortcuts", kShortcuts}}},
                {"CROSSFADER_CURVES", list(kCurves)}, {"CROSSFADER_BEHAVIOURS", list(kBehaviours)}};
}

Value normalizeDashboard(const Value* value, const std::string& scope) {
  const auto table = dashboardKeys().find(scope);
  Array out;
  for (std::size_t index = 0; index < 8; ++index) {
    const Value* dial = value && value->isArray() && index < value->asArray().size() ? &value->asArray()[index] : nullptr;
    const Value* key = get(dial, "key");
    const bool known = table != dashboardKeys().end() && key && key->isString() && std::find(table->second.begin(), table->second.end(), key->asString()) != table->second.end();
    const Value* v = get(dial, "value");
    out.push_back(Object{{"key", known ? *key : Value()}, {"value", known && finite(v) ? std::max(0.0, std::min(1.0, v->asNumber())) : 0}});
  }
  return out;
}

Value ownerParam(const std::string& scope, const Value& owner, const std::string& key) {
  if (scope == "effect") {
    if (key == "opacity") return param("opacity", "Opacity", 0, 1, 1);
    if (key == "enabled") return toggle("enabled", "Enabled");
    const Value* type = get(owner, "type");
    return findParam(type && type->isString() ? registry().definition(Registry::Kind::Effect, type->asString()) : nullptr, key);
  }
  if (scope == "audiofx") {
    if (key == "enabled") return toggle("enabled", "Enabled");
    const Value* type = get(owner, "type");
    return findParam(type && type->isString() ? registry().definition(Registry::Kind::AudioEffect, type->asString()) : nullptr, key);
  }
  if (scope == "clip" && key.rfind("source.", 0) == 0) {
    const Value* source = get(owner, "source");
    return findParam(source && source->isString() ? registry().definition(Registry::Kind::Source, source->asString()) : nullptr, key.substr(7));
  }
  const auto table = propertyParams().find(scope);
  if (table != propertyParams().end())
    for (const Value& item : table->second) if (item.find("key")->asString() == key) return item;
  return Value();
}

Value normalizeAnimation(const Value& input, const Value& param) {
  const std::vector<std::string> modes{"timeline", "bpm", "clip", "fft", "dashboard"}, valueTypes{"float", "int", "bool", "choice"};
  if (!input.isObject() || choice(get(input, "mode"), modes, "").empty()) return Value();
  const std::string valueType = choice(get(input, "valueType"), valueTypes, choice(get(param, "type"), valueTypes, "float"));
  const Value* pmin = get(param, "min");
  const Value* pmax = get(param, "max");
  const double low = finite(pmin) ? pmin->asNumber() : -65536, high = finite(pmax) ? pmax->asNumber() : 65536;
  const Value* fftValue = get(input, "fft");
  const Value* fft = fftValue && (fftValue->isObject() || fftValue->isArray()) ? fftValue : nullptr;
  const Value* options = get(param, "options");
  const double optionCount = options && options->isArray() && !options->asArray().empty() ? static_cast<double>(options->asArray().size()) : 2;
  // envelope(points)
  Array points;
  if (const Value* raw = get(input, "points"); raw && raw->isArray()) {
    std::vector<std::pair<double, double>> list;
    for (const Value& point : raw->asArray()) {
      if (list.size() >= 64) break;
      if (!point.isArray() || point.asArray().size() != 2 || !finite(&point.asArray()[0]) || !finite(&point.asArray()[1])) continue;
      list.emplace_back(std::max(0.0, std::min(1.0, point.asArray()[0].asNumber())), std::max(0.0, std::min(1.0, point.asArray()[1].asNumber())));
    }
    std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (list.size() >= 2) for (const auto& [x, y] : list) points.push_back(Array{x, y});
  }
  if (points.empty()) points = Array{Array{0, 0}, Array{1, 1}};
  const Value* stepped = get(input, "stepped");
  return Object{{"mode", *get(input, "mode")}, {"valueType", valueType}, {"count", jsRound(number(get(input, "count"), optionCount, 1, 256))},
                {"min", number(get(input, "min"), finite(pmin) ? pmin->asNumber() : 0, low, high)}, {"max", number(get(input, "max"), finite(pmax) ? pmax->asNumber() : 1, low, high)},
                {"duration", number(get(input, "duration"), 4, 0.01, 86400)}, {"beats", number(get(input, "beats"), 4, 0.03125, 4096)}, {"speed", number(get(input, "speed"), 1, 0, 16)},
                {"direction", choiceNumber(get(input, "direction"), {-1, 0, 1}, 1)}, {"loop", choice(get(input, "loop"), {"loop", "pingpong", "once", "random"}, "pingpong")},
                {"shape", choice(get(input, "shape"), {"ramp", "sine", "triangle", "square", "random", "envelope"}, "ramp")},
                {"inPoint", number(get(input, "inPoint"), 0, 0, 0.999)}, {"outPoint", number(get(input, "outPoint"), 1, 0.001, 1)}, {"phase", number(get(input, "phase"), 0, 0, 1)},
                {"points", points}, {"stepped", valueType == "bool" || valueType == "choice" ? !(stepped && stepped->isBool() && !stepped->asBool()) : truthy(stepped)},
                {"dial", jsRound(number(get(input, "dial"), 0, 0, 7))}, {"invert", truthy(get(input, "invert"))},
                {"fft", Object{{"source", choice(get(fft, "source"), {"composition", "group", "layer", "clip", "external"}, "composition")}, {"lo", number(get(fft, "lo"), 0, 0, 1)},
                               {"hi", number(get(fft, "hi"), 0.3, 0, 1)}, {"gain", number(get(fft, "gain"), 1, 0, 16)}, {"fall", number(get(fft, "fall"), 0.5, 0, 1)},
                               {"response", choice(get(fft, "response"), {"up", "down", "speed+", "speed-"}, "up")}}}};
}

Value normalizeAnimations(const Value* input, const std::string& scope, const Value& owner) {
  static const std::regex pattern("^[a-zA-Z0-9_.:-]{1,80}$");
  Object out;
  if (!input || !input->isObject()) return out;
  std::size_t count = 0;
  for (const auto& [key, value] : input->asObject()) {
    if (count++ >= 128) break;
    if (!std::regex_match(key, pattern) || key == "__proto__" || key == "constructor" || key == "prototype") continue;
    const Value p = ownerParam(scope, owner, key);
    Value animation = normalizeAnimation(value, p.isNull() ? Value(Object{}) : p);
    if (!animation.isNull()) out[key] = animation;
  }
  return out;
}

Value createClip(const Value* kindValue, const Value* options) {
  const Value* input = record(options) ? options : nullptr;
  static const Value empty = Object{};
  if (!input) input = &empty;
  const std::string kind = choice(kindValue, kKinds, "source");
  const double inPoint = number(get(input, "inPoint"), 0, 0, 0.999999);
  const double outPoint = number(get(input, "outPoint"), 1, inPoint + 0.000001, 1);
  Value audio = mediaReference(get(input, "audio"), "audio");
  if (audio.isObject()) {
    Object a = audio.asObject();
    a["duration"] = number(get(get(input, "audio"), "duration"), 8, 0.01, 86400);
    audio = a;
  }
  const double duration = number(get(input, "duration"), kind == "source" || kind == "image" ? 5 : 8, 0.01, 86400);
  Array cues;
  if (const Array* list = array(get(input, "cues"), "Cue points", kCues)) {
    for (const Value& v : *list) cues.push_back(v.isNull() ? Value() : Value(number(&v, 0, 0, 1)));
  } else {
    cues = Array{0, 0.25, 0.5, 0.75, Value(), Value()};
  }
  while (cues.size() < static_cast<std::size_t>(kCues)) cues.push_back(Value());
  const std::string source = isDefinitionId(get(input, "source")) ? get(input, "source")->asString() : "plasma";
  static const std::regex hex("^#[0-9a-fA-F]{6}$");
  static const std::regex thumbnail("^data:image/(jpeg|png|webp);base64,[a-zA-Z0-9+/=]+$");
  const Value* colorValue = get(input, "color");
  const std::string color = colorValue && colorValue->isString() && std::regex_match(colorValue->asString(), hex) ? colorValue->asString() : "#ff6a38";
  const Value* label = get(input, "labelColor");
  const Value* sequence = get(input, "sequenceFps");
  const Value* thumb = get(input, "thumbnail");
  const Value* quantize = get(input, "quantize");
  const Value* randomInterval = get(input, "randomInterval");
  const Value* randomDistance = get(input, "randomDistance");
  const bool hasAudio = audio.isObject();
  Object clip{
      {"id", safeId(get(input, "id"), "clip")},
      {"name", str(get(input, "name"), kind == "source" ? "New source" : kind == "effect" ? "Effect clip" : "New clip")},
      {"kind", kind},
      {"path", str(get(input, "path"), "", 32768)},
      {"url", str(get(input, "url"), "", 32768)},
      {"source", source},
      {"params", kind == "source" ? sourceParams(source, get(input, "params"), color) : Value(Object{})},
      {"color", color},
      {"labelColor", label && label->isString() && std::regex_match(label->asString(), hex) ? *label : Value()},
      {"persistent", boolean(get(input, "persistent"))},
      {"dashboard", normalizeDashboard(get(input, "dashboard"), "clip")},
      {"duration", hasAudio ? *audio.find("duration") : Value(duration)},
      {"videoDuration", number(get(input, "videoDuration"), duration, 0.01, 86400)},
      {"audio", audio},
      {"useVideo", boolean(get(input, "useVideo"), kind != "audio")},
      {"useAudio", boolean(get(input, "useAudio"), kind == "video" || kind == "audio" || hasAudio)},
      {"fit", choice(get(input, "fit"), {"contain", "cover", "width", "height", "stretch", "original"}, "contain")},
      {"mask", mask(get(input, "mask"))},
      {"renderOrder", renderOrder(get(input, "renderOrder"))},
      {"width", dimension(get(input, "width"))},
      {"height", dimension(get(input, "height"))},
      {"nativeWidth", number(get(input, "nativeWidth"), 0, 0, 65536)},
      {"nativeHeight", number(get(input, "nativeHeight"), 0, 0, 65536)},
      {"red", boolean(get(input, "red"), true)},
      {"green", boolean(get(input, "green"), true)},
      {"blue", boolean(get(input, "blue"), true)},
      {"alpha", boolean(get(input, "alpha"), true)},
      {"hasAlpha", boolean(get(input, "hasAlpha"))},
      {"speed", number(get(input, "speed"), 1, 0, 16)},
      {"bpmSpeed", choiceNumber(get(input, "bpmSpeed"), kBpmSpeeds, 1)},
      {"stretch", number(get(input, "stretch"), 1, 0.0001, 10000)},
      {"direction", choiceNumber(get(input, "direction"), {-1, 0, 1}, 1)},
      {"loop", choice(get(input, "loop"), {"loop", "once", "once-clear", "pingpong", "random"}, "loop")},
      {"random", boolean(get(input, "random"))},
      {"beatSync", boolean(get(input, "beatSync"))},
      {"beats", number(get(input, "beats"), 16, 0.03125, 4096)},
      {"beatLoop", choiceNumber(get(input, "beatLoop"), kBeatLoops, 0)},
      {"paused", boolean(get(input, "paused"))},
      {"inPoint", inPoint},
      {"outPoint", outPoint},
      {"opacity", number(get(input, "opacity"), 1, 0, 1)},
      {"volume", number(get(input, "volume"), 1, 0, 4)},
      {"pan", number(get(input, "pan"), 0, -1, 1)},
      {"scale", number(get(input, "scale"), 1, 0, 20)},
      {"x", number(get(input, "x"), 0, -64, 64)},
      {"y", number(get(input, "y"), 0, -64, 64)},
      {"rotation", number(get(input, "rotation"), 0, -36000, 36000)},
      {"trigger", choice(get(input, "trigger"), {"restart", "continue", "relative", "piano"}, "restart")},
      {"sequenceFps", sequence && sequence->isNumber() && sequence->asNumber() > 0 && sequence->asNumber() <= 240 ? *sequence : Value()},
      {"reverseCopy", boolean(get(input, "reverseCopy"))},
      {"smpte", boolean(get(input, "smpte"))},
      {"smpteOffset", number(get(input, "smpteOffset"), 0, 0, 86400)},
      {"smpteEnd", choice(get(input, "smpteEnd"), {"hold", "loop", "stop"}, "hold")},
      {"randomInterval", !randomInterval || randomInterval->isNull() ? Value() : Value(number(randomInterval, 1, 0.01, 86400))},
      {"randomDistance", !randomDistance || randomDistance->isNull() ? Value() : Value(number(randomDistance, 1, 0, 86400))},
      {"thumbnail", thumb && thumb->isString() && thumb->asString().size() <= 131072 && std::regex_match(thumb->asString(), thumbnail) ? *thumb : Value("")},
      {"triggerStyle", choice(get(input, "triggerStyle"), {"inherit", "normal", "piano"}, "inherit")},
      {"clipTarget", choice(get(input, "clipTarget"), {"inherit", "own", "selected", "free"}, "inherit")},
      {"quantize", !quantize || quantize->isNull() ? Value() : Value(number(quantize, 0, 0, 128))},
      {"autoPilot", choice(get(input, "autoPilot"), {"inherit", "off", "next", "previous", "random"}, "inherit")},
      {"ignoreColumn", boolean(get(input, "ignoreColumn"))},
      {"cues", cues},
      {"effects", effects(get(input, "effects"), false)},
      {"audioEffects", effects(get(input, "audioEffects"), true)},
  };
  transform3D(input, clip);
  clip["animations"] = normalizeAnimations(get(input, "animations"), "clip", Value(clip));
  return clip;
}

Value createGroup(const Value* name) {
  Object g{{"id", modelUid("group")}, {"name", str(name, "Group")}, {"opacity", 1}, {"volume", 1}, {"pan", 0}, {"speed", 1}, {"blend", "normal"}, {"bypass", false}, {"solo", false},
           {"crossfader", "none"}, {"ignoreColumn", false}, {"locked", false}, {"collapsed", false}, {"scale", 1}, {"x", 0}, {"y", 0}, {"rotation", 0}, {"mask", Value()},
           {"renderOrder", renderOrder(nullptr)}, {"effects", Array{}}, {"audioEffects", Array{}}, {"dashboard", normalizeDashboard(nullptr, "group")}, {"animations", Object{}}};
  transform3D(nullptr, g);
  return g;
}

Value createLayer(const Value* name) {
  Object layer{{"id", modelUid("layer")}, {"name", str(name, "Layer")}, {"opacity", 1}, {"volume", 1}, {"av", 1}, {"pan", 0}, {"scale", 1}, {"x", 0}, {"y", 0}, {"rotation", 0},
               {"blend", "normal"}, {"group", "none"}, {"bypass", false}, {"solo", false}, {"dashboard", normalizeDashboard(nullptr, "layer")}, {"width", Value()}, {"height", Value()},
               {"widthEnabled", false}, {"heightEnabled", false}, {"blendFavorites", favorites(nullptr)}, {"transitionMode", "normal"}, {"ignoreColumn", false}, {"mask", Value()},
               {"renderOrder", renderOrder(nullptr)}, {"groupId", Value()}, {"maskMode", "none"}, {"locked", false}, {"transition", 0}, {"autoPilot", "off"}, {"clips", Object{}},
               {"activeClipId", Value()}, {"effects", Array{}}, {"audioEffects", Array{}}, {"animations", Object{}}};
  transform3D(nullptr, layer);
  return layer;
}

Value createProject() {
  const Array decks{Object{{"id", modelUid("deck")}, {"name", "Neon study"}}, Object{{"id", modelUid("deck")}, {"name", "After hours"}}};
  const Value names[3] = {Value("Foundation"), Value("Geometry"), Value("Atmosphere")};
  const char* sources[3][4] = {{"plasma", "solid", "noise", "rings"}, {"rings", "grid", "plasma", "solid"}, {"grid", "noise", "rings", "plasma"}};
  const char* colors[3] = {"#ff6a38", "#46d9c4", "#8c6cff"};
  Array layers;
  for (int i = 0; i < 3; ++i) {
    Object layer = createLayer(&names[i]).asObject();
    Object clips;
    std::string active;
    for (int d = 0; d < 2; ++d) {
      Array slots;
      for (int column = 0; column < 8; ++column) {
        if (column >= 4) { slots.push_back(Value()); continue; }
        std::string source = sources[i][(column + d) % 4];
        std::string name = source;
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
        name += " " + std::to_string(column + 1);
        const Value kind("source");
        const Value options(Object{{"name", name}, {"source", source}, {"color", colors[(i + d) % 3]}});
        Value clip = createClip(&kind, &options);
        if (d == 0 && column == 0) active = clip.find("id")->asString();
        slots.push_back(clip);
      }
      clips[decks[static_cast<std::size_t>(d)].find("id")->asString()] = slots;
    }
    layer["clips"] = clips;
    layer["activeClipId"] = active;
    if (i > 0) layer["blend"] = "screen";
    layers.push_back(layer);
  }
  Object project{{"version", 1}, {"id", modelUid("project")}, {"name", "Untitled performance"}, {"description", ""}, {"columns", 8}, {"width", 1280}, {"height", 720}, {"bpm", 120},
                 {"av", 1}, {"mask", Value()}, {"renderOrder", renderOrder(nullptr)}, {"dashboard", normalizeDashboard(nullptr, "composition")}, {"triggerStyle", "normal"},
                 {"clipTarget", "own"}, {"directionPin", Value()}, {"masterOpacity", 1}, {"masterVolume", 1}, {"pan", 0}, {"scale", 1}, {"x", 0}, {"y", 0}, {"rotation", 0},
                 {"crossfader", 0.5}, {"speed", 1}, {"paused", false}, {"blackout", false}, {"bypass", false}, {"quantize", 0}, {"selectedDeckId", *decks[0].find("id")},
                 {"decks", decks}, {"layers", layers}, {"groups", Array{}}, {"effects", Array{}}, {"audioEffects", Array{}}, {"animations", Object{}}, {"mappings", Array{}},
                 {"shortcuts", Array{}}, {"output", Object{}}};
  transform3D(nullptr, project);
  return project;
}

// Reject incompatible structure; normalize safe numeric and optional settings.
namespace {
using Extension = std::function<Value(const Value&, const Value&)>;
std::map<std::string, Extension>& extensions() {
  static std::map<std::string, Extension> all;
  return all;
}
}  // namespace

void registerProjectExtension(const std::string& key, Extension normalize) { extensions()[key] = std::move(normalize); }

Value validateProject(const Value& input) {
  if (!input.isObject()) throw ModelError("TypeError", "The project must be an object.");
  const Value* version = get(input, "version");
  if (!version || !version->isNumber() || version->asNumber() != 1) throw ModelError("TypeError", "Unsupported project version. Expected version 1.");
  const Array* rawDecks = array(get(input, "decks"), "Decks", kDecks);
  const Array* rawLayers = array(get(input, "layers"), "Layers", kLayers);
  static const Array none;
  if (!rawDecks) rawDecks = &none;
  if (!rawLayers) rawLayers = &none;
  if (rawDecks->empty()) throw ModelError("TypeError", "A project needs at least one deck.");
  if (rawLayers->empty()) throw ModelError("TypeError", "A project needs at least one layer.");
  const Array* rawGroupsList = array(get(input, "groups"), "Groups", kGroups);
  const Array& rawGroups = rawGroupsList ? *rawGroupsList : none;
  auto slotsOf = [](const Value& layer, const Value& deck) -> const Value* {
    const Value* clips = get(layer, "clips");
    if (!record(clips)) return nullptr;
    const std::string key = keyOf(get(deck, "id"));
    const auto& object = clips->asObject();
    const auto found = object.find(key);
    return found != object.end() ? &found->second : nullptr;
  };
  std::size_t inferred = 0;
  for (const Value& layer : *rawLayers)
    for (const Value& deck : *rawDecks)
      if (const Value* slots = slotsOf(layer, deck)) inferred = std::max(inferred, array(slots, "Clip slots", kColumns)->size());
  const double columnsValue = std::max(static_cast<double>(inferred), jsRound(number(get(input, "columns"), inferred ? static_cast<double>(inferred) : 8, 1, kColumns)));
  const auto columns = static_cast<std::size_t>(columnsValue);
  std::set<std::string> used;
  const Unique unique = [&used](const Value* value, const std::string& prefix) {
    const std::string id = safeId(value, prefix);
    if (used.count(id)) throw ModelError("TypeError", "Duplicate " + prefix + " identifier: " + id);
    used.insert(id);
    return id;
  };
  Array decks;
  for (std::size_t index = 0; index < rawDecks->size(); ++index) {
    const Value& item = (*rawDecks)[index];
    if (!item.isObject()) throw ModelError("TypeError", "Deck " + std::to_string(index + 1) + " is invalid.");
    decks.push_back(Object{{"id", unique(get(item, "id"), "deck")}, {"name", str(get(item, "name"), "Deck " + std::to_string(index + 1))}});
  }
  Array groups;
  for (std::size_t index = 0; index < rawGroups.size(); ++index) groups.push_back(group(rawGroups[index], index, unique));
  std::set<std::string> groupIds;
  for (const Value& g : groups) groupIds.insert(g.find("id")->asString());
  std::size_t clipCount = 0;
  Array layers;
  for (std::size_t index = 0; index < rawLayers->size(); ++index) {
    const Value& item = (*rawLayers)[index];
    const Value* clipsValue = get(item, "clips");
    if (!item.isObject() || (clipsValue && !clipsValue->isObject())) throw ModelError("TypeError", "Layer " + std::to_string(index + 1) + " is invalid.");
    const Value* transitionMode = get(item, "transitionMode");
    std::string transition;
    if (transitionMode && transitionMode->isString() && transitionMode->asString() == "random") transition = "random";
    else {
      const Value normalized(registry().normalizeBlend(transitionMode));
      transition = registry().transitionId(&normalized);
    }
    const Value* groupId = get(item, "groupId");
    Object layer{{"id", unique(get(item, "id"), "layer")}};
    layer["name"] = str(get(item, "name"), "Layer " + std::to_string(index + 1));
    layer["dashboard"] = normalizeDashboard(get(item, "dashboard"), "layer");
    layer["opacity"] = number(get(item, "opacity"), 1, 0, 1);
    layer["volume"] = number(get(item, "volume"), 1, 0, 1);
    layer["av"] = number(get(item, "av"), 1, 0, 1);
    layer["pan"] = number(get(item, "pan"), 0, -1, 1);
    layer["ignoreColumn"] = boolean(get(item, "ignoreColumn"));
    layer["mask"] = mask(get(item, "mask"));
    layer["renderOrder"] = renderOrder(get(item, "renderOrder"));
    layer["scale"] = number(get(item, "scale"), 1, 0, 20);
    layer["x"] = number(get(item, "x"), 0, -64, 64);
    layer["y"] = number(get(item, "y"), 0, -64, 64);
    layer["rotation"] = number(get(item, "rotation"), 0, -36000, 36000);
    transform3D(&item, layer);
    layer["blend"] = registry().normalizeBlend(get(item, "blend"));
    layer["width"] = dimension(get(item, "width"));
    layer["height"] = dimension(get(item, "height"));
    layer["widthEnabled"] = boolean(get(item, "widthEnabled"));
    layer["heightEnabled"] = boolean(get(item, "heightEnabled"));
    layer["blendFavorites"] = favorites(get(item, "blendFavorites"));
    layer["transitionMode"] = transition;
    layer["group"] = choice(get(item, "group"), {"A", "B", "none"}, "none");
    layer["bypass"] = boolean(get(item, "bypass"));
    layer["solo"] = boolean(get(item, "solo"));
    layer["transition"] = number(get(item, "transition"), 0, 0, 60);
    layer["autoPilot"] = choice(get(item, "autoPilot"), kAuto, "off");
    layer["groupId"] = groupId && groupId->isString() && groupIds.count(groupId->asString()) ? *groupId : Value();
    layer["maskMode"] = choice(get(item, "maskMode"), {"none", "luma", "alpha", "luma-invert", "alpha-invert"}, "none");
    layer["locked"] = boolean(get(item, "locked"));
    layer["activeClipId"] = Value();
    layer["effects"] = effects(get(item, "effects"), false);
    layer["audioEffects"] = effects(get(item, "audioEffects"), true);
    layer["animations"] = normalizeAnimations(get(item, "animations"), "layer", Value(layer));
    if (layer["mask"].isObject()) {
      Object m = layer["mask"].asObject();
      const Value id = m["id"];
      m["id"] = unique(&id, "mask");
      layer["mask"] = m;
    }
    Object clips;
    std::vector<Array> rows;
    for (std::size_t d = 0; d < decks.size(); ++d) {
      const Value* slots = clipsValue ? slotsOf(item, (*rawDecks)[d]) : nullptr;
      Array row;
      if (const Array* list = array(slots, "Clip slots", kColumns)) {
        for (const Value& raw : *list) {
          if (raw.isNull()) { row.push_back(Value()); continue; }
          if (!raw.isObject() || choice(get(raw, "kind"), kKinds, "").empty()) throw ModelError("TypeError", "A clip has an invalid kind or structure.");
          if (++clipCount > static_cast<std::size_t>(kClips)) throw ModelError("RangeError", "Project exceeds the limit of " + std::to_string(kClips) + " clips.");
          Object clip = createClip(get(raw, "kind"), &raw).asObject();
          clip["id"] = unique(get(raw, "id"), "clip");
          if (clip["audio"].isObject()) { Object a = clip["audio"].asObject(); const Value id = a["id"]; a["id"] = unique(&id, "audio"); clip["audio"] = a; }
          if (clip["mask"].isObject()) { Object m = clip["mask"].asObject(); const Value id = m["id"]; m["id"] = unique(&id, "mask"); clip["mask"] = m; }
          row.push_back(clip);
        }
      }
      while (row.size() < columns) row.push_back(Value());
      rows.push_back(std::move(row));
    }
    // One persistent clip per column across decks: the first deck's wins.
    for (std::size_t column = 0; column < columns; ++column) {
      bool seen = false;
      for (auto& row : rows) {
        if (column >= row.size() || !row[column].isObject()) continue;
        Object clip = row[column].asObject();
        if (clip["persistent"].isBool() && clip["persistent"].asBool()) {
          if (seen) { clip["persistent"] = false; row[column] = clip; }
          else seen = true;
        }
      }
    }
    for (std::size_t d = 0; d < decks.size(); ++d) clips[decks[d].find("id")->asString()] = rows[d];
    layer["clips"] = clips;
    layers.push_back(layer);
  }
  Array usedGroups;
  for (const Value& g : groups) {
    const std::string id = g.find("id")->asString();
    if (std::any_of(layers.begin(), layers.end(), [&](const Value& layer) { const Value* gid = layer.find("groupId"); return gid && gid->isString() && gid->asString() == id; })) usedGroups.push_back(g);
  }
  std::set<std::string> allClipIds;
  for (const Value& layer : layers)
    for (const auto& [deck, row] : layer.find("clips")->asObject()) { (void)deck; for (const Value& clip : row.asArray()) if (clip.isObject()) allClipIds.insert(clip.find("id")->asString()); }
  for (std::size_t index = 0; index < layers.size(); ++index) {
    const Value* active = get((*rawLayers)[index], "activeClipId");
    if (active && active->isString() && allClipIds.count(active->asString())) { Object l = layers[index].asObject(); l["activeClipId"] = *active; layers[index] = l; }
  }
  Value projectMask = mask(get(input, "mask"));
  if (projectMask.isObject()) { Object m = projectMask.asObject(); const Value id = m["id"]; m["id"] = unique(&id, "mask"); projectMask = m; }
  const Value* outputValue = get(input, "output");
  Array mappings;
  if (const Array* list = array(get(input, "mappings"), "Control mappings", kMappings))
    for (const Value& item : *list) {
      if (!item.isObject()) continue;
      Object mapping;
      for (const char* key : {"id", "type", "source", "target", "action", "key", "code", "address", "layerId", "clipId", "deckId", "parameter"})
        if (const Value* v = get(item, key); v && v->isString()) mapping[key] = sliceUtf16(v->asString(), 256);
      for (const char* key : {"channel", "number", "note", "controller", "column", "min", "max", "value"})
        if (const Value* v = get(item, key); finite(v)) mapping[key] = std::min(65536.0, std::max(-65536.0, v->asNumber()));
      if (const Value* v = get(item, "enabled"); v && v->isBool()) mapping["enabled"] = *v;
      mappings.push_back(mapping);
    }
  Object output;
  if (record(outputValue))
    for (const char* key : {"displayId", "fullscreen", "width", "height"})
      if (const Value* v = get(outputValue, key); v && (v->isBool() || v->isString() || finite(v))) output[key] = v->isString() ? Value(sliceUtf16(v->asString(), 256)) : *v;
  const Value* selected = get(input, "selectedDeckId");
  const bool selectedKnown = selected && selected->isString() && std::any_of(decks.begin(), decks.end(), [&](const Value& deck) { return deck.find("id")->asString() == selected->asString(); });
  Object result{{"version", 1},
                {"id", safeId(get(input, "id"), "project")},
                {"name", str(get(input, "name"), "Untitled performance")},
                {"description", str(get(input, "description"), "", 8192)},
                {"columns", columnsValue},
                {"triggerStyle", choice(get(input, "triggerStyle"), {"normal", "piano"}, "normal")},
                {"clipTarget", choice(get(input, "clipTarget"), kTargets, "own")},
                {"directionPin", get(input, "directionPin") && choice(get(input, "directionPin"), kDirections, "") != "" ? *get(input, "directionPin") : Value()},
                {"av", number(get(input, "av"), 1, 0, 1)},
                {"mask", projectMask},
                {"renderOrder", renderOrder(get(input, "renderOrder"))},
                {"dashboard", normalizeDashboard(get(input, "dashboard"), "composition")},
                {"width", jsRound(number(get(input, "width"), 1280, 64, 8192))},
                {"height", jsRound(number(get(input, "height"), 720, 64, 8192))},
                {"bpm", number(get(input, "bpm"), 120, 20, 999)},
                {"masterOpacity", number(get(input, "masterOpacity"), 1, 0, 1)},
                {"masterVolume", number(get(input, "masterVolume"), 1, 0, 4)},
                {"pan", number(get(input, "pan"), 0, -1, 1)},
                {"scale", number(get(input, "scale"), 1, 0, 20)},
                {"x", number(get(input, "x"), 0, -64, 64)},
                {"y", number(get(input, "y"), 0, -64, 64)},
                {"rotation", number(get(input, "rotation"), 0, -36000, 36000)},
                {"crossfader", number(get(input, "crossfader"), 0.5, 0, 1)},
                {"crossfaderBlend", registry().normalizeBlend(get(input, "crossfaderBlend"))},
                {"crossfaderCurve", choice(get(input, "crossfaderCurve"), kCurves, "overlap")},
                {"crossfaderBehaviour", choice(get(input, "crossfaderBehaviour"), kBehaviours, "fade")},
                {"speed", number(get(input, "speed"), 1, 0, 16)},
                {"paused", boolean(get(input, "paused"))},
                {"blackout", boolean(get(input, "blackout"))},
                {"bypass", boolean(get(input, "bypass"))},
                {"quantize", number(get(input, "quantize"), 0, 0, 128)},
                {"selectedDeckId", selectedKnown ? *selected : *decks[0].find("id")},
                {"decks", decks},
                {"layers", layers},
                {"groups", usedGroups},
                {"effects", effects(get(input, "effects"), false)},
                {"audioEffects", effects(get(input, "audioEffects"), true)},
                {"mappings", mappings},
                {"shortcuts", shortcuts(get(input, "shortcuts"))},
                {"output", output}};
  transform3D(&input, result);
  result["animations"] = normalizeAnimations(get(input, "animations"), "composition", Value(result));
  for (const auto& [key, normalize] : extensions()) {
    const Value* section = get(input, key.c_str());
    if (!section) continue;
    try {
      if (Value kept = normalize(*section, Value(result)); !kept.isNull()) result[key] = std::move(kept);
    } catch (const std::exception&) {}  // bad data is left out
  }
  return result;
}

Value serializeProject(const Value& project) {
  Object serialized = validateProject(project).asObject();
  stripURL(serialized["mask"]);
  Array layers = serialized["layers"].asArray();
  for (Value& layerValue : layers) {
    Object layer = layerValue.asObject();
    stripURL(layer["mask"]);
    Object clips = layer["clips"].asObject();
    for (auto& [deck, rowValue] : clips) {
      (void)deck;
      Array row = rowValue.asArray();
      for (Value& clipValue : row) {
        if (!clipValue.isObject()) continue;
        stripURL(clipValue);
        Object clip = clipValue.asObject();
        stripURL(clip["audio"]);
        stripURL(clip["mask"]);
        clipValue = clip;
      }
      rowValue = row;
    }
    layer["clips"] = clips;
    layerValue = layer;
  }
  serialized["layers"] = layers;
  return serialized;
}

// Gain of bus A or B at a crossfader position.
double crossfadeGain(const Value* groupValue, const Value* value, const Value* curveValue) {
  const double position = number(value, 0.5, 0, 1);
  const std::string group = groupValue && groupValue->isString() ? groupValue->asString() : "";
  if (group != "A" && group != "B") return 1;
  const double toward = group == "A" ? 1 - position : position;
  const std::string curve = curveValue && curveValue->isString() ? curveValue->asString() : "overlap";
  if (curve == "linear") return toward;
  if (curve == "smooth") return std::sin(toward * 3.14159265358979323846 / 2);
  if (curve == "cut") return toward >= 0.5 ? 1 : 0;
  return std::min(1.0, 2 * toward);
}

std::string effectiveTriggerStyle(const Value* project, const Value* clip) {
  const Value* style = get(clip, "triggerStyle");
  if (style && style->isString() && (style->asString() == "normal" || style->asString() == "piano")) return style->asString();
  const Value* trigger = get(clip, "trigger");
  if (trigger && trigger->isString() && trigger->asString() == "piano") return "piano";
  const Value* projectStyle = get(project, "triggerStyle");
  return projectStyle && projectStyle->isString() && projectStyle->asString() == "piano" ? "piano" : "normal";
}

Value propertyParamList(const std::string& scope) {
  Array out;
  const auto table = propertyParams().find(scope);
  if (table != propertyParams().end()) for (const Value& item : table->second) out.push_back(item);
  return out;
}

}  // namespace prism::logic
