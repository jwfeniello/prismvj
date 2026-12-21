// Definition registry for the model (docs/cpp-port-plan.md, milestone 2A): the
// effects, audio effects, sources and blend modes of engine/catalog/fx-catalog.json
// (what reference/fx/registry.js and reference/blends.js hold after builtins.js runs),
// plus definitions registered at runtime (imported ISF shaders). Ports of
// normalizeParam(s), looseParams, isDefinitionId and normalizeBlend.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::logic {

class Registry {
 public:
  enum class Kind { Effect, AudioEffect, Source, Transition };
  // Throws std::runtime_error when the catalog cannot be read.
  static Registry& instance();
  void load(const std::string& catalogPath);
  bool loaded() const { return loaded_; }
  void define(Kind kind, const json::Value& definition);
  void remove(Kind kind, const std::string& id);
  // The definition object ({ id, params: [...] ... }), or null.
  const json::Value* definition(Kind kind, const std::string& id) const;
  // Every definition of a kind, by id (for browsers).
  const std::map<std::string, json::Value>& definitions(Kind kind) const {
    static const std::map<std::string, json::Value> none;
    const auto found = definitions_.find(kind);
    return found != definitions_.end() ? found->second : none;
  }

  const std::vector<std::string>& blendIds() const { return blendIds_; }
  const std::vector<std::string>& transitionIds() const { return transitionIds_; }
  // A clip transition: one of transitionIds() or an ISF transition ("isf:<id>"), else "normal".
  std::string transitionId(const json::Value* value) const;
  std::string normalizeBlend(const json::Value* value, const std::string& fallback = "normal") const;

 private:
  bool loaded_ = false;
  std::map<Kind, std::map<std::string, json::Value>> definitions_;
  std::vector<std::string> blendIds_, transitionIds_;
  std::map<std::string, std::string> aliases_;
};

bool isDefinitionId(const json::Value* value);
// normalizeParam(param, value) and normalizeParams(definition, values).
json::Value normalizeParam(const json::Value& param, const json::Value* value);
json::Object normalizeParams(const json::Value* definition, const json::Value* values);
json::Object looseParams(const json::Value* values);
json::Object normalizeDefinitionParams(const json::Value* definition, const json::Value* values);
// String.prototype.slice(0, max) on UTF-8 text, counted in UTF-16 units.
std::string sliceUtf16(const std::string& text, std::size_t max);

}  // namespace prism::logic
