// The project model (docs/cpp-port-plan.md, milestone 2A): a port of the data
// half of reference/model.js (createClip/Layer/Group/Project, validateProject,
// serializeProject, crossfadeGain, effectiveTriggerStyle) with the helpers it
// relies on from dashboard.js, animation.js and params.js. Projects are JSON
// values in the same shape as the JavaScript objects; structural problems
// throw ModelError with the JavaScript error class.
#pragma once

#include <stdexcept>
#include <functional>
#include <string>

#include "protocol/json.h"

namespace prism::logic {

class ModelError : public std::runtime_error {
 public:
  ModelError(std::string kind, const std::string& message) : std::runtime_error(message), kind(std::move(kind)) {}
  std::string kind;  // "TypeError" or "RangeError"
};

json::Value modelConstants();  // LIMITS, CROSSFADER_CURVES, CROSSFADER_BEHAVIOURS
std::string modelUid(const std::string& prefix);

json::Value normalizeDashboard(const json::Value* value, const std::string& scope);
// ownerParam(scope, owner, key): parameter metadata, or null.
json::Value ownerParam(const std::string& scope, const json::Value& owner, const std::string& key);
// The property parameters of a scope (composition, layer, group, clip), in order.
json::Value propertyParamList(const std::string& scope);
json::Value normalizeAnimation(const json::Value& input, const json::Value& param);
json::Value normalizeAnimations(const json::Value* input, const std::string& scope, const json::Value& owner);

json::Value createClip(const json::Value* kind, const json::Value* options);
json::Value createGroup(const json::Value* name);
json::Value createLayer(const json::Value* name);
json::Value createProject();
// Project sections of other modules (advanced output, DMX, track triggers):
// validateProject keeps only what is registered here. The normalizer gets the
// section and the validated project; null, or throwing, leaves the section out.
// Register before the first project is loaded.
void registerProjectExtension(const std::string& key, std::function<json::Value(const json::Value& value, const json::Value& project)> normalize);
json::Value validateProject(const json::Value& input);
json::Value serializeProject(const json::Value& project);
double crossfadeGain(const json::Value* group, const json::Value* value, const json::Value* curve);
std::string effectiveTriggerStyle(const json::Value* project, const json::Value* clip);

}  // namespace prism::logic
