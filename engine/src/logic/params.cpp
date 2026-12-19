#include "logic/params.h"

#include <algorithm>
#include <cmath>

#include "logic/model.h"
#include "logic/registry.h"

namespace prism::logic {

namespace {
using json::Value;

std::string text(const Value* v) { return v && v->isString() ? v->asString() : std::string(); }
Value* field(Value& v, const char* key) { return v.isObject() ? const_cast<Value*>(v.find(key)) : nullptr; }
json::Array* arrayOf(Value* v) { return v ? json::mutableArray(*v) : nullptr; }

Value* byId(Value* list, const std::string& id, std::size_t* index = nullptr) {
  json::Array* items = arrayOf(list);
  if (!items) return nullptr;
  for (std::size_t i = 0; i < items->size(); ++i)
    if (text((*items)[i].find("id")) == id) { if (index) *index = i; return &(*items)[i]; }
  return nullptr;
}

// A clip anywhere in the project, with its patch path.
Value* findClip(Value& project, const std::string& clipId, std::string& path) {
  json::Array* layers = arrayOf(field(project, "layers"));
  if (!layers) return nullptr;
  for (Value& layer : *layers) {
    json::Object* decks = field(layer, "clips") ? json::mutableObject(*field(layer, "clips")) : nullptr;
    if (!decks) continue;
    for (auto& [deck, row] : *decks) {
      if (Value* clip = byId(&row, clipId)) {
        path = "layers/" + text(layer.find("id")) + "/clips/" + deck + "/" + clipId;
        return clip;
      }
    }
  }
  return nullptr;
}

// An effect on any owner (the composition, groups, layers, clips), with its patch path.
Value* findEffect(Value& project, const std::string& effectId, bool audio, std::string& path) {
  const char* list = audio ? "audioEffects" : "effects";
  auto in = [&](Value& owner, const std::string& ownerPath) -> Value* {
    if (Value* effect = byId(field(owner, list), effectId)) {
      path = (ownerPath.empty() ? std::string() : ownerPath + "/") + list + "/" + effectId;
      return effect;
    }
    return nullptr;
  };
  if (Value* found = in(project, "")) return found;
  if (json::Array* groups = arrayOf(field(project, "groups")))
    for (Value& group : *groups) if (Value* found = in(group, "groups/" + text(group.find("id")))) return found;
  json::Array* layers = arrayOf(field(project, "layers"));
  if (!layers) return nullptr;
  for (Value& layer : *layers) {
    const std::string layerPath = "layers/" + text(layer.find("id"));
    if (Value* found = in(layer, layerPath)) return found;
    json::Object* decks = field(layer, "clips") ? json::mutableObject(*field(layer, "clips")) : nullptr;
    if (!decks) continue;
    for (auto& [deck, row] : *decks)
      if (json::Array* clips = arrayOf(&row))
        for (Value& clip : *clips)
          if (clip.isObject())
            if (Value* found = in(clip, layerPath + "/clips/" + deck + "/" + text(clip.find("id")))) return found;
  }
  return nullptr;
}
}  // namespace

std::optional<ResolvedParam> resolvePath(Value& project, const std::string& path) {
  if (path.size() > 300) return std::nullopt;
  std::vector<std::string> parts;
  for (std::size_t start = 0;;) {
    const std::size_t end = path.find('/', start);
    parts.push_back(path.substr(start, end == std::string::npos ? std::string::npos : end - start));
    if (end == std::string::npos) break;
    start = end + 1;
  }
  ResolvedParam out;
  out.scope = parts[0];
  out.key = parts.back();
  if (out.scope == "composition" && parts.size() == 2) out.owner = &project;
  else if (parts.size() != 3) return std::nullopt;
  else if (out.scope == "layer") { out.owner = byId(field(project, "layers"), parts[1]); out.ownerPatchPath = "layers/" + parts[1]; }
  else if (out.scope == "group") { out.owner = byId(field(project, "groups"), parts[1]); out.ownerPatchPath = "groups/" + parts[1]; }
  else if (out.scope == "clip") out.owner = findClip(project, parts[1], out.ownerPatchPath);
  else if (out.scope == "effect" || out.scope == "audiofx") out.owner = findEffect(project, parts[1], out.scope == "audiofx", out.ownerPatchPath);
  if (!out.owner) return std::nullopt;
  out.param = ownerParam(out.scope, *out.owner, out.key);
  if (!out.param.isObject()) return std::nullopt;
  std::string valueKey = out.key;
  if ((out.scope == "effect" || out.scope == "audiofx") && out.key != "opacity" && out.key != "enabled") valueKey = "params/" + out.key;
  else if (out.scope == "clip" && out.key.rfind("source.", 0) == 0) valueKey = "params/" + out.key.substr(7);
  out.valuePatchPath = out.ownerPatchPath.empty() ? valueKey : out.ownerPatchPath + "/" + valueKey;
  return out;
}

Value readOwner(const std::string& scope, const Value& owner, const std::string& key) {
  const Value* found = nullptr;
  if ((scope == "effect" || scope == "audiofx") && key != "opacity" && key != "enabled") {
    const Value* params = owner.find("params");
    found = params ? params->find(key) : nullptr;
  } else if (scope == "clip" && key.rfind("source.", 0) == 0) {
    const Value* params = owner.find("params");
    found = params ? params->find(key.substr(7)) : nullptr;
  } else {
    found = owner.find(key);
  }
  return found ? *found : Value();
}

double normalizedValue(const Value& param, const Value& value) {
  const std::string type = text(param.find("type"));
  auto number = [](const Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; };
  if (type == "bool") return (value.isBool() ? value.asBool() : number(&value, 0) != 0) ? 1 : 0;
  if (type == "choice") {
    const Value* options = param.find("options");
    const double count = options && options->isArray() ? static_cast<double>(options->asArray().size()) : 1;
    return count > 1 ? number(&value, 0) / (count - 1) : 0;
  }
  const double min = number(param.find("min"), 0), max = number(param.find("max"), 1);
  return max > min ? std::clamp((number(&value, min) - min) / (max - min), 0.0, 1.0) : 0;
}

Value denormalizedValue(const Value& param, double normalized) {
  const double value = std::clamp(std::isfinite(normalized) ? normalized : 0.0, 0.0, 1.0);
  const std::string type = text(param.find("type"));
  auto number = [](const Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; };
  if (type == "bool") return value >= 0.5;
  if (type == "choice") {
    const Value* options = param.find("options");
    const double count = options && options->isArray() ? static_cast<double>(options->asArray().size()) : 1;
    return std::floor(value * std::max(0.0, count - 1) + 0.5);
  }
  const double min = number(param.find("min"), 0), max = number(param.find("max"), 1);
  const double result = min + (max - min) * value;
  return type == "int" ? std::floor(result + 0.5) : result;
}

std::string describePath(Value& project, const std::string& path) {
  const auto target = resolvePath(project, path);
  if (!target) return path;
  std::string owner = target->scope == "composition" ? "Composition" : text(target->owner->find("name"));
  if (target->scope == "effect" || target->scope == "audiofx") {
    const Value* definition = Registry::instance().definition(target->scope == "effect" ? Registry::Kind::Effect : Registry::Kind::AudioEffect,
                                                              text(target->owner->find("type")));
    owner = definition ? text(definition->find("name")) : text(target->owner->find("type"));
  }
  if (owner.empty()) owner = target->scope;
  const std::string label = text(target->param.find("label"));
  return owner + " \xE2\x80\xBA " + (label.empty() ? target->key : label);
}

}  // namespace prism::logic
