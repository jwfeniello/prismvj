// Advanced Output configuration (docs/cpp-port-plan.md, milestone 1F): a port
// of reference/output/output-model.js. Screens, slices, polygon slices and masks are
// normalized into allow-listed copies with clamped numbers and capped counts.
// Works on JSON values in the same shape as the JavaScript objects;
// tests/output-model.test.mjs runs against it through native/spec.
#pragma once

#include <stdexcept>
#include <string>

#include "protocol/json.h"

namespace prism::output {

// Thrown for structural problems. `kind` is the JavaScript error class the
// original throws: "TypeError" or "RangeError".
class ModelError : public std::runtime_error {
 public:
  ModelError(std::string kind, const std::string& message) : std::runtime_error(message), kind(std::move(kind)) {}
  std::string kind;
};

// OUTPUT_LIMITS, WARP_MODES, BLEND_MODES, POINT_MODES.
json::Value outputConstants();
std::string uid(const std::string& prefix);

// A null argument stands for an omitted one (JSON has no undefined).
json::Value normalizeWarp(const json::Value& raw);
json::Value identityWarpPoints(int cols, int rows);
json::Value normalizeOutputConfig(const json::Value& input, const json::Value& options);
json::Value createSlice(const json::Value& options, const json::Value& ctx);
json::Value createPolygonSlice(const json::Value& options, const json::Value& ctx);
json::Value shapePoints(const json::Value& shape, const json::Value& bounds);
json::Value createMask(const json::Value& options, const json::Value& ctx);
json::Value createScreen(const json::Value& options, const json::Value& ctx);
json::Value screenFromComposition(const json::Value& width, const json::Value& height);
json::Value createOutputConfig(const json::Value& ctx);
json::Value duplicateSlice(const json::Value& slice, const json::Value& ctx);
json::Value rectCorners(const json::Value& rect);
json::Value boundsOf(const json::Value& points);

}  // namespace prism::output
