#include "core/catalog.h"

#include <optional>
#include <regex>
#include <stdexcept>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace prism::core {

namespace {
std::string normalizeName(const std::string& value) {
  std::string out;
  for (const unsigned char c : value) if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
  return out;
}

const json::Value& member(const json::Value& object, const char* key) {
  const json::Value* value = object.find(key);
  if (!value) throw std::runtime_error(std::string("Catalog entry has no \"") + key + "\".");
  return *value;
}

std::string text(const json::Value& object, const char* key) {
  const json::Value& value = member(object, key);
  if (!value.isString()) throw std::runtime_error(std::string("Catalog field \"") + key + "\" must be a string.");
  return value.asString();
}

bool isHexColor(const std::string& value) {
  if (value.size() != 7 && value.size() != 9) return false;
  if (value[0] != '#') return false;
  return std::all_of(value.begin() + 1, value.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}
}  // namespace

std::string Catalog::defaultPath(const char* argv0) {
  namespace fs = std::filesystem;
  const fs::path exe = fs::absolute(fs::path(argv0 ? argv0 : "")).parent_path();
  for (const fs::path& candidate : {exe / "fx-catalog.json", exe / ".." / "catalog" / "fx-catalog.json"}) {
    if (fs::exists(candidate)) return candidate.string();
  }
  return (exe / "fx-catalog.json").string();
}

namespace {
std::vector<Param> readParams(const json::Value& entry) {
  std::vector<Param> list;
  const json::Value* params = entry.find("params");
  if (!params || !params->isArray()) return list;
  for (const auto& item : params->asArray()) {
    Param param;
    param.key = text(item, "key");
    param.type = text(item, "type");
    if (const json::Value* uniform = item.find("uniform"); uniform && uniform->isString()) param.uniform = uniform->asString();
    if (const json::Value* value = item.find("default")) param.defaultValue = *value;
    if (const json::Value* value = item.find("min"); value && value->isNumber()) param.min = value->asNumber();
    if (const json::Value* value = item.find("max"); value && value->isNumber()) param.max = value->asNumber();
    if (const json::Value* options = item.find("options"); options && options->isArray()) param.options = options->asArray().size();
    list.push_back(std::move(param));
  }
  return list;
}

EffectDefinition effectOf(const json::Value& entry) {
  EffectDefinition effect;
  effect.id = text(entry, "id");
  effect.kind = text(entry, "kind");
  if (const json::Value* passes = entry.find("passes"); passes && passes->isArray()) {
    for (const auto& pass : passes->asArray()) if (pass.isString()) effect.passes.push_back(pass.asString());
  }
  if (const json::Value* feedback = entry.find("feedback"); feedback && feedback->isBool()) effect.feedback = feedback->asBool();
  effect.params = readParams(entry);
  effect.entry = entry;
  return effect;
}

SourceDefinition sourceOf(const json::Value& entry) {
  SourceDefinition source;
  source.id = text(entry, "id");
  source.kind = text(entry, "kind");
  if (source.kind == "shader") source.fragment = text(entry, "fragment");
  source.params = readParams(entry);
  source.entry = entry;
  return source;
}
}  // namespace

Catalog Catalog::load(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("Cannot read the catalog " + path + ".");
  std::stringstream buffer;
  buffer << file.rdbuf();
  const json::Value root = json::parse(buffer.str());
  Catalog catalog;
  catalog.vertex_ = text(root, "vertexShader");
  const json::Value& blends = member(root, "blends");
  catalog.blend_ = text(blends, "fragment");
  for (const auto& [name, value] : member(root, "compositor").asObject()) {
    if (value.isString()) catalog.passes_[name] = value.asString();
  }
  // The HAP/DXV plane combiner (reference/gpu-video/gl.js).
  if (const json::Value* video = root.find("gpuVideo"); video && video->find("fragment")) catalog.passes_["gpuVideo"] = text(*video, "fragment");
  for (const auto& mode : member(blends, "modes").asArray()) {
    const json::Value* supported = mode.find("supported");
    const int index = static_cast<int>(member(mode, "index").asNumber());
    const std::string id = text(mode, "id");
    if (id == "normal") catalog.normalIndex_ = index;
    if (!supported || !supported->isBool() || !supported->asBool()) continue;
    // Same order as reference/blends.js: label first, then id; later entries win.
    catalog.blendAliases_[normalizeName(text(mode, "label"))] = index;
    catalog.blendAliases_[normalizeName(id)] = index;
  }
  catalog.blendAliases_["alpha"] = catalog.normalIndex_;
  for (const auto& entry : member(root, "effects").asArray()) {
    EffectDefinition effect = effectOf(entry);
    catalog.effects_[effect.id] = std::move(effect);
  }
  if (const json::Value* legacy = member(root, "compositor").find("legacyEffects"); legacy && legacy->isObject()) {
    for (const auto& [name, value] : legacy->asObject()) if (value.isNumber()) catalog.legacyEffects_[name] = static_cast<int>(value.asNumber());
  }
  if (const json::Value* list = root.find("audioEffects"); list && list->isArray())
    for (const auto& entry : list->asArray()) catalog.audioEffects_[text(entry, "id")] = readParams(entry);
  for (const auto& entry : member(root, "sources").asArray()) {
    SourceDefinition source = sourceOf(entry);
    catalog.sources_[source.id] = std::move(source);
  }
  return catalog;
}

std::string Catalog::define(const json::Value& entry) {
  static const std::regex id("^isf:[a-zA-Z0-9_:.-]{1,116}$");
  const std::string name = entry.isObject() ? text(entry, "id") : "";
  if (!std::regex_match(name, id)) throw std::invalid_argument("Imported definitions need an isf: id.");
  if (text(entry, "kind") != "isf") throw std::invalid_argument(name + ": only ISF definitions can be imported.");
  const json::Value* isf = entry.find("isf");
  const json::Value* program = isf && isf->isObject() ? isf->find("program") : nullptr;
  if (!program || !program->isObject() || !program->find("fragment") || !program->find("vertex")) throw std::invalid_argument(name + ": the ISF program is missing.");
  const std::string kind = text(*isf, "kind");
  if (kind != "effect" && kind != "source" && kind != "transition") throw std::invalid_argument(name + ": unknown ISF kind \"" + kind + "\".");
  // The same id may have been another kind before.
  std::optional<EffectDefinition> effect;
  std::optional<SourceDefinition> source;
  if (kind == "effect") effect = effectOf(entry);
  if (kind == "source") source = sourceOf(entry);
  effects_.erase(name);
  sources_.erase(name);
  transitions_.erase(name);
  if (effect) effects_[name] = std::move(*effect);
  else if (source) sources_[name] = std::move(*source);
  else transitions_[name] = entry;
  defined_.insert(name);
  return kind;
}

bool Catalog::remove(const std::string& id) {
  if (!defined_.erase(id)) return false;
  effects_.erase(id);
  sources_.erase(id);
  transitions_.erase(id);
  return true;
}

const json::Value* Catalog::transition(const std::string& id) const {
  const auto found = transitions_.find(id);
  return found != transitions_.end() ? &found->second : nullptr;
}

const std::vector<Param>* Catalog::audioEffect(const std::string& id) const {
  const auto found = audioEffects_.find(id);
  return found != audioEffects_.end() ? &found->second : nullptr;
}

const std::string& Catalog::pass(const std::string& name) const {
  const auto found = passes_.find(name);
  if (found == passes_.end()) throw std::runtime_error("The catalog has no compositor pass \"" + name + "\".");
  return found->second;
}

int Catalog::blendIndex(const std::string& name) const {
  const auto found = blendAliases_.find(normalizeName(name));
  return found != blendAliases_.end() ? found->second : normalIndex_;
}

const EffectDefinition* Catalog::effect(const std::string& id) const {
  const auto found = effects_.find(id);
  return found != effects_.end() ? &found->second : nullptr;
}

int Catalog::legacyEffect(const std::string& type) const {
  const auto found = legacyEffects_.find(type);
  return found != legacyEffects_.end() ? found->second : 0;
}

const SourceDefinition* Catalog::source(const std::string& id) const {
  const auto found = sources_.find(id);
  return found != sources_.end() ? &found->second : nullptr;
}

std::vector<double> paramUniform(const Param& param, const json::Value* value) {
  const json::Value& fallback = param.defaultValue;
  if (param.type == "text") return {};
  if (param.type == "bool") {
    const bool on = value && value->isBool() ? value->asBool() : (fallback.isBool() ? fallback.asBool() : false);
    return {on ? 1.0 : 0.0};
  }
  if (param.type == "color") {
    std::string hex = value && value->isString() && isHexColor(value->asString()) ? value->asString()
                      : fallback.isString() && isHexColor(fallback.asString()) ? fallback.asString() : "#ffffff";
    hex = hex.substr(1);
    std::vector<double> rgba;
    for (std::size_t i = 0; i < 4; ++i) rgba.push_back(i * 2 < hex.size() ? std::stoi(hex.substr(i * 2, 2), nullptr, 16) / 255.0 : 1.0);
    return rgba;
  }
  if (param.type == "point") {
    std::vector<double> pair{0.5, 0.5};
    auto valid = [](const json::Value* item) {
      return item && item->isArray() && item->asArray().size() == 2 && item->asArray()[0].isNumber() && item->asArray()[1].isNumber();
    };
    if (valid(value)) pair = {value->asArray()[0].asNumber(), value->asArray()[1].asNumber()};
    else if (fallback.isArray() && fallback.asArray().size() == 2) pair = {fallback.asArray()[0].asNumber(), fallback.asArray()[1].asNumber()};
    for (double& item : pair) item = std::min(param.max.value_or(1.0), std::max(param.min.value_or(0.0), item));
    return pair;
  }
  if (param.type == "choice") {
    const double count = static_cast<double>(std::max<std::size_t>(1, param.options));
    if (value && value->isNumber() && std::floor(value->asNumber()) == value->asNumber() && value->asNumber() >= 0 && value->asNumber() < count) return {value->asNumber()};
    const double start = fallback.isNumber() ? std::round(fallback.asNumber()) : 0.0;
    return {std::min(count - 1, std::max(0.0, start))};
  }
  const double min = param.min.value_or(0.0), max = param.max.value_or(1.0);
  const double number = value && value->isNumber() ? value->asNumber() : fallback.isNumber() ? fallback.asNumber() : min;
  const double clamped = std::min(max, std::max(min, number));
  // Math.round in JavaScript rounds halves up.
  return {param.type == "int" ? std::floor(clamped + 0.5) : clamped};
}

}  // namespace prism::core
