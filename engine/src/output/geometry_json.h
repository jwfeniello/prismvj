// JSON (in the shape of the JavaScript objects) to the typed geometry of
// output/geometry.h, read as loosely as JavaScript does: missing numbers are
// NaN, flags are truthy. Shared by the mapper and native/spec.
#pragma once

#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "output/geometry.h"
#include "protocol/json.h"

namespace prism::output::fromjson {

double num(const json::Value* value, double fallback = NAN);
double num(const json::Value& value, const char* key, double fallback = NAN);
bool truthy(const json::Value* value);
Point point(const json::Value& value);
std::optional<Point> optionalPoint(const json::Value* value);
std::vector<Point> points(const json::Value& value);
std::vector<PathPoint> pathPoints(const json::Value& value);
Rect rect(const json::Value& value);
std::vector<double> numbers(const json::Value& value);
Mat3 matrix(const json::Value& value);
std::optional<Warp> warp(const json::Value* value);
SliceInput sliceInput(const json::Value& value);
// sliceSignature(): the geometry fields as canonical JSON.
std::string signature(const json::Value& slice);
Slice slice(const json::Value& value);

}  // namespace prism::output::fromjson
