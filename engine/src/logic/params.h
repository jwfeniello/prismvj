// Parameter addressing (a port of reference/params.js): a path names one
// controllable value,
//   composition/<key>             layer/<layerId>/<key>
//   group/<groupId>/<key>         clip/<clipId>/<key>
//   clip/<clipId>/source.<param>  effect/<effectId>/<param|opacity|enabled>
//   audiofx/<effectId>/<param|enabled>
// and action paths (no stored value) start with "action/". Resolving also
// gives the project.patch path of the value, so a write can go to the engine.
#pragma once

#include <optional>
#include <string>

#include "protocol/json.h"

namespace prism::logic {

struct ResolvedParam {
  std::string scope, key;
  json::Value* owner = nullptr;  // in the project passed in
  json::Value param;             // { key, label, type, min, max, ... }
  std::string ownerPatchPath;    // "" (the project), "layers/<id>", ".../effects/<id>", ...
  std::string valuePatchPath;    // where the value lives, for a "set" patch
};

std::optional<ResolvedParam> resolvePath(json::Value& project, const std::string& path);
json::Value readOwner(const std::string& scope, const json::Value& owner, const std::string& key);
double normalizedValue(const json::Value& param, const json::Value& value);
json::Value denormalizedValue(const json::Value& param, double normalized);
// "Owner › Label" for lists.
std::string describePath(json::Value& project, const std::string& path);

}  // namespace prism::logic
