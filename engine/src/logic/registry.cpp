#include "logic/registry.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace prism::logic {

namespace {
using json::Array;
using json::Object;
using json::Value;

std::string blendKey(const std::string& text) {
  std::string out;
  for (unsigned char c : text) {
    const char lower = static_cast<char>(std::tolower(c));
    if ((lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9')) out += lower;
  }
  return out;
}
bool finite(const Value* v) { return v && v->isNumber() && std::isfinite(v->asNumber()); }
double jsRound(double value) { return std::floor(value + 0.5); }
}  // namespace

std::string sliceUtf16(const std::string& text, std::size_t max) {
  std::size_t units = 0, i = 0;
  while (i < text.size()) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    const std::size_t length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    const std::size_t width = length == 4 ? 2 : 1;
    if (units + width > max) break;
    units += width;
    i += length;
  }
  return text.substr(0, std::min(i, text.size()));
}

Registry& Registry::instance() {
  static Registry registry;
  return registry;
}

void Registry::load(const std::string& catalogPath) {
  std::ifstream file(catalogPath, std::ios::binary);
  if (!file) throw std::runtime_error("Cannot read the catalog " + catalogPath + ".");
  std::stringstream buffer;
  buffer << file.rdbuf();
  const Value catalog = json::parse(buffer.str());
  definitions_.clear();
  for (const auto& [key, kind] : {std::pair{"effects", Kind::Effect}, std::pair{"audioEffects", Kind::AudioEffect}, std::pair{"sources", Kind::Source}})
    if (const Value* list = catalog.find(key); list && list->isArray())
      for (const Value& definition : list->asArray()) define(kind, definition);
  blendIds_.clear();
  transitionIds_.clear();
  aliases_.clear();
  const Value* blends = catalog.find("blends");
  const Value* modes = blends ? blends->find("modes") : nullptr;
  if (modes && modes->isArray())
    for (const Value& mode : modes->asArray()) {
      const Value* supported = mode.find("supported");
      if (supported && supported->isBool() && !supported->asBool()) continue;
      const std::string id = mode.find("id")->asString();
      blendIds_.push_back(id);
      const Value* transition = mode.find("transition");
      if (!transition || !transition->isBool() || transition->asBool()) transitionIds_.push_back(id);
      const Value* label = mode.find("label");
      // new Map(entries): a later duplicate key wins.
      aliases_[blendKey(label && label->isString() ? label->asString() : id)] = id;
      std::string bare;
      for (char c : id) if (c != '-') bare += c;
      aliases_[bare] = id;
    }
  aliases_["alpha"] = "normal";
  loaded_ = true;
}

void Registry::define(Kind kind, const Value& definition) {
  const Value* id = definition.find("id");
  if (!isDefinitionId(id)) throw std::invalid_argument("Definitions need a valid id.");
  // register(): { category: 'Other', params: [], ...definition, name: name || id }
  Object out{{"category", "Other"}, {"params", Array{}}};
  for (const auto& [key, value] : definition.asObject()) out[key] = value;
  const Value* name = definition.find("name");
  out["name"] = name && name->isString() && !name->asString().empty() ? *name : *id;
  definitions_[kind][id->asString()] = Value(out);
}

void Registry::remove(Kind kind, const std::string& id) { definitions_[kind].erase(id); }

const Value* Registry::definition(Kind kind, const std::string& id) const {
  const auto table = definitions_.find(kind);
  if (table == definitions_.end()) return nullptr;
  const auto found = table->second.find(id);
  return found != table->second.end() ? &found->second : nullptr;
}

namespace {
bool isIsfBlend(const Value* value) {
  static const std::regex isf("^isf:[a-zA-Z0-9_:.-]{1,116}$");
  return value && value->isString() && std::regex_match(value->asString(), isf);
}
}  // namespace

std::string Registry::transitionId(const Value* value) const {
  if (isIsfBlend(value)) return value->asString();
  return value && value->isString() && std::find(transitionIds_.begin(), transitionIds_.end(), value->asString()) != transitionIds_.end() ? value->asString() : "normal";
}

std::string Registry::normalizeBlend(const Value* value, const std::string& fallback) const {
  if (isIsfBlend(value)) return value->asString();
  const std::string key = value && value->isString() ? blendKey(value->asString()) : "";
  if (const auto found = aliases_.find(key); found != aliases_.end()) return found->second;
  return std::find(blendIds_.begin(), blendIds_.end(), fallback) != blendIds_.end() ? fallback : "normal";
}

bool isDefinitionId(const Value* value) {
  static const std::regex pattern("^[a-zA-Z0-9_:.-]{1,120}$");
  if (!value || !value->isString()) return false;
  const std::string& id = value->asString();
  return std::regex_match(id, pattern) && id != "__proto__" && id != "constructor" && id != "prototype";
}

Value normalizeParam(const Value& param, const Value* value) {
  static const std::regex hex("^#[0-9a-fA-F]{6}([0-9a-fA-F]{2})?$");
  const Value* fallback = param.find("default");
  const Value* typeValue = param.find("type");
  const std::string type = typeValue && typeValue->isString() ? typeValue->asString() : "";
  const Value* minValue = param.find("min");
  const Value* maxValue = param.find("max");
  if (type == "text") {
    const Value* maxLength = param.find("maxLength");
    const double limit = maxLength && maxLength->isNumber() && maxLength->asNumber() ? maxLength->asNumber() : 4096;
    if (value && value->isString()) return sliceUtf16(value->asString(), static_cast<std::size_t>(std::max(0.0, limit)));
    return fallback && fallback->isString() ? *fallback : Value("");
  }
  if (type == "bool") {
    if (value && value->isBool()) return *value;
    const bool truthy = fallback && !fallback->isNull() && (fallback->isBool() ? fallback->asBool() : fallback->isNumber() ? fallback->asNumber() != 0 && !std::isnan(fallback->asNumber()) : fallback->isString() ? !fallback->asString().empty() : true);
    return truthy;
  }
  if (type == "color") {
    auto isHex = [&](const Value* v) { return v && v->isString() && std::regex_match(v->asString(), hex); };
    return isHex(value) ? *value : isHex(fallback) ? *fallback : Value("#ffffff");
  }
  if (type == "point") {
    auto pairOk = [](const Value* v) { return v && v->isArray() && v->asArray().size() == 2 && finite(&v->asArray()[0]) && finite(&v->asArray()[1]); };
    Array pair = pairOk(value) ? value->asArray() : fallback && fallback->isArray() ? fallback->asArray() : Array{0.5, 0.5};
    const double lo = minValue && !minValue->isNull() && minValue->isNumber() ? minValue->asNumber() : 0, hi = maxValue && !maxValue->isNull() && maxValue->isNumber() ? maxValue->asNumber() : 1;
    Array out;
    for (const Value& item : pair) out.push_back(std::min(hi, std::max(lo, item.isNumber() ? item.asNumber() : NAN)));
    return out;
  }
  if (type == "choice") {
    const Value* options = param.find("options");
    const double count = std::max(1.0, options && options->isArray() && !options->asArray().empty() ? static_cast<double>(options->asArray().size()) : 1.0);
    if (value && value->isNumber() && std::isfinite(value->asNumber()) && value->asNumber() == std::floor(value->asNumber()) && value->asNumber() >= 0 && value->asNumber() < count) return *value;
    double f = fallback && fallback->isNumber() ? fallback->asNumber() : fallback && fallback->isBool() ? (fallback->asBool() ? 1 : 0) : 0;
    if (std::isnan(f)) f = 0;
    return std::min(count - 1, std::max(0.0, jsRound(f)));
  }
  const double min = finite(minValue) ? minValue->asNumber() : 0, max = finite(maxValue) ? maxValue->asNumber() : 1;
  const double number = finite(value) ? value->asNumber() : finite(fallback) ? fallback->asNumber() : min;
  const double clamped = std::min(max, std::max(min, number));
  return type == "int" ? jsRound(clamped) : clamped;
}

Object normalizeParams(const Value* definition, const Value* values) {
  Object out;
  const Value* params = definition ? definition->find("params") : nullptr;
  if (!params || !params->isArray()) return out;
  const Value* input = values && values->isObject() ? values : nullptr;
  for (const Value& param : params->asArray()) {
    const Value* key = param.find("key");
    if (!key || !key->isString()) continue;
    out[key->asString()] = normalizeParam(param, input ? input->find(key->asString()) : nullptr);
  }
  return out;
}

// Values that survive for definitions not loaded in this session.
Object looseParams(const Value* values) {
  static const std::regex pattern("^[a-zA-Z0-9_]{1,64}$");
  Object out;
  if (!values || !values->isObject()) return out;
  // Object.entries().slice(0, 64): insertion order is not kept by the JSON
  // object, so the first 64 keys in sorted order stand in for it.
  std::size_t count = 0;
  for (const auto& [key, value] : values->asObject()) {
    if (count++ >= 64) break;
    if (!std::regex_match(key, pattern)) continue;
    if (value.isNumber() && std::isfinite(value.asNumber())) out[key] = std::min(1e6, std::max(-1e6, value.asNumber()));
    else if (value.isBool()) out[key] = value;
    else if (value.isString()) out[key] = sliceUtf16(value.asString(), 4096);
    else if (value.isArray() && value.asArray().size() == 2 && finite(&value.asArray()[0]) && finite(&value.asArray()[1])) out[key] = value;
  }
  return out;
}

Object normalizeDefinitionParams(const Value* definition, const Value* values) {
  Object out = looseParams(values);
  if (definition) for (auto& [key, value] : normalizeParams(definition, values)) out[key] = value;
  return out;
}

}  // namespace prism::logic
