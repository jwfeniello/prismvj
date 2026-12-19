#include "output/geometry_json.h"

#include <cmath>

namespace prism::output::fromjson {

namespace {
using json::Array;
using json::Object;
using json::Value;
namespace out = prism::output;
const Value kNull;
}  // namespace

double num(const Value* value, double fallback) { return value && value->isNumber() ? value->asNumber() : fallback; }
double num(const Value& value, const char* key, double fallback) { return num(value.find(key), fallback); }
bool truthy(const Value* value) {
  if (!value || value->isNull()) return false;
  if (value->isBool()) return value->asBool();
  if (value->isNumber()) return value->asNumber() != 0 && !std::isnan(value->asNumber());
  if (value->isString()) return !value->asString().empty();
  return true;
}
out::Point point(const Value& value) { return {num(value, "x"), num(value, "y")}; }
std::optional<out::Point> optionalPoint(const Value* value) {
  if (!value || !value->isObject()) return std::nullopt;
  return point(*value);
}
std::vector<out::Point> points(const Value& value) {
  std::vector<out::Point> result;
  if (value.isArray()) for (const Value& item : value.asArray()) result.push_back(point(item));
  return result;
}
std::vector<out::PathPoint> pathPoints(const Value& value) {
  std::vector<out::PathPoint> result;
  if (value.isArray())
    for (const Value& item : value.asArray()) result.push_back({num(item, "x"), num(item, "y"), optionalPoint(item.find("in")), optionalPoint(item.find("out"))});
  return result;
}
out::Rect rect(const Value& value) { return {num(value, "x"), num(value, "y"), num(value, "width"), num(value, "height")}; }
std::vector<double> numbers(const Value& value) {
  std::vector<double> result;
  if (value.isArray()) for (const Value& item : value.asArray()) result.push_back(num(&item));
  return result;
}
out::Mat3 matrix(const Value& value) {
  out::Mat3 m{};
  const auto list = numbers(value);
  for (std::size_t i = 0; i < 9; ++i) m[i] = i < list.size() ? list[i] : NAN;
  return m;
}
std::optional<out::Warp> warp(const Value* value) {
  if (!value || !value->isObject()) return std::nullopt;
  out::Warp w;
  const Value* mode = value->find("mode");
  w.mode = mode && mode->isString() ? mode->asString() : "";
  w.cols = static_cast<int>(num(*value, "cols", 2));
  w.rows = static_cast<int>(num(*value, "rows", 2));
  if (const Value* list = value->find("points"); list && list->isArray())
    for (const Value& item : list->asArray()) w.points.push_back({num(item, "x"), num(item, "y"), optionalPoint(item.find("hu")), optionalPoint(item.find("hv"))});
  return w;
}
out::SliceInput sliceInput(const Value& value) {
  out::SliceInput input;
  if (const Value* r = value.find("rect"); r && r->isObject()) input.rect = rect(*r);
  input.rotation = num(value, "rotation", 0);
  if (std::isnan(input.rotation)) input.rotation = 0;  // rotation || 0
  input.flipH = truthy(value.find("flipH"));
  input.flipV = truthy(value.find("flipV"));
  if (const Value* list = value.find("points")) input.points = points(*list);
  return input;
}
// sliceSignature(): the geometry fields only. The JavaScript version is a
// JSON.stringify in property order; this is canonical JSON (sorted keys). Both
// serve as cache keys that change exactly when the geometry does.
std::string signature(const Value& slice) {
  const Value& input = slice.find("input") ? *slice.find("input") : kNull;
  const Value& output = slice.find("output") ? *slice.find("output") : kNull;
  auto get = [](const Value& value, const char* key) { const Value* found = value.find(key); return found ? *found : kNull; };
  return prism::json::serialize(Array{get(slice, "type"), get(input, "rect"), get(input, "rotation"), get(input, "flipH"), get(input, "flipV"), get(input, "points"),
                                      get(output, "corners"), get(output, "points"), get(output, "warp")});
}
out::Slice slice(const Value& value) {
  out::Slice s;
  if (const Value* type = value.find("type"); type && type->isString()) s.type = type->asString();
  if (const Value* input = value.find("input"); input && input->isObject()) s.input = sliceInput(*input);
  if (const Value* output = value.find("output"); output && output->isObject()) {
    if (const Value* corners = output->find("corners")) s.corners = points(*corners);
    if (const Value* list = output->find("points")) s.outPoints = points(*list);
    s.warp = warp(output->find("warp"));
  }
  s.signature = signature(value);
  return s;
}

}  // namespace prism::output::fromjson
