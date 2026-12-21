// The built-in catalog (engine/catalog/fx-catalog.json), loaded at startup:
// the compositor's own passes, the blend shader and modes, and the shader
// sources with their parameters. The JavaScript modules remain the source of
// the file; scripts/export-catalog.mjs writes it.
#pragma once

#include <map>
#include <set>
#include <optional>
#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::core {

struct Param {
  std::string key, type, uniform;
  json::Value defaultValue;
  std::optional<double> min, max;
  std::size_t options = 0;  // choice: option count
};

struct EffectDefinition {
  std::string id, kind;  // "shader" or "isf"
  std::vector<std::string> passes;
  std::vector<Param> params;
  bool feedback = false;
  json::Value entry;  // the whole catalog entry (ISF definitions run from it)
};

struct SourceDefinition {
  std::string id, kind;  // kind: "shader", "isf", or an engine-provided kind
  std::string fragment;  // shader sources
  std::vector<Param> params;
  json::Value entry;
};

class Catalog {
 public:
  // Throws std::runtime_error if the file is missing or malformed.
  static Catalog load(const std::string& path);
  // Next to the executable, then in ../catalog (a developer build tree).
  static std::string defaultPath(const char* argv0);

  const std::string& vertexShader() const { return vertex_; }
  const std::string& blendFragment() const { return blend_; }
  const std::string& pass(const std::string& name) const;  // copy, transform, mask, channels, source, effect

  // The blend index the WebGL engine's blendIndex() returns: names are
  // matched without case or punctuation against supported ids and labels;
  // "alpha" is "normal"; anything else is "normal".
  int blendIndex(const std::string& name) const;
  const SourceDefinition* source(const std::string& id) const;
  const EffectDefinition* effect(const std::string& id) const;
  // An imported ISF transition (id "isf:..."), or null.
  const json::Value* transition(const std::string& id) const;
  // The parameters of an audio effect (reference/audio-fx.js), or null.
  const std::vector<Param>* audioEffect(const std::string& id) const;
  // fx.define: an imported ISF entry (logic::isf::catalogEntry) joins the
  // effects, sources or transitions by its isf.kind, replacing one with the same id.
  // Returns that kind; throws std::invalid_argument for anything else.
  std::string define(const json::Value& entry);
  // fx.remove: drops a runtime definition (built-ins stay). True if one went.
  bool remove(const std::string& id);
  // The legacy effect program's id for `type` (EFFECTS in reference/engine.js), or 0.
  int legacyEffect(const std::string& type) const;

 private:
  std::string vertex_, blend_;
  std::map<std::string, std::string> passes_;
  std::map<std::string, int> blendAliases_;
  int normalIndex_ = 0;
  std::map<std::string, SourceDefinition> sources_;
  std::map<std::string, EffectDefinition> effects_;
  std::map<std::string, std::vector<Param>> audioEffects_;
  std::map<std::string, int> legacyEffects_;
  std::map<std::string, json::Value> transitions_;
  std::set<std::string> defined_;  // ids added by define()
};

// normalizeParam() from reference/fx/shader-template.js, producing the uniform
// values bindParams() would set. Empty for text params.
std::vector<double> paramUniform(const Param& param, const json::Value* value);

}  // namespace prism::core
