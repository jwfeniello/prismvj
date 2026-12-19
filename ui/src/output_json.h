// Small helpers for editing the advancedOutput JSON in place, shared by the
// output editor and its stage.
#pragma once

#include <QColor>
#include <QPointF>
#include <QString>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "output/geometry.h"
#include "protocol/json.h"

namespace prism::ui::outputjson {

inline const char* const kColors[] = {"#84ffd4", "#ff8a5c", "#7ab8ff", "#ffd45c", "#d38cff", "#5cffa1", "#ff6fa8", "#5ce1ff"};
inline constexpr int kMaxPoints = 64;  // OUTPUT_LIMITS.points

inline json::Value* member(json::Value* value, std::string_view key) {
  json::Object* object = value ? json::mutableObject(*value) : nullptr;
  if (!object) return nullptr;
  const auto found = object->find(key);
  return found != object->end() ? &found->second : nullptr;
}
inline json::Value* element(json::Value* value, int index) {
  json::Array* array = value ? json::mutableArray(*value) : nullptr;
  return array && index >= 0 && index < static_cast<int>(array->size()) ? &(*array)[static_cast<std::size_t>(index)] : nullptr;
}
inline int count(const json::Value* value) { return value && value->isArray() ? static_cast<int>(value->asArray().size()) : 0; }
inline double num(const json::Value* value, double fallback = 0) { return value && value->isNumber() ? value->asNumber() : fallback; }
inline QString str(const json::Value* value) { return value && value->isString() ? QString::fromStdString(value->asString()) : QString(); }
inline bool flag(const json::Value* value) { return value && value->isBool() && value->asBool(); }
inline void set(json::Value* object, const std::string& key, json::Value value) {
  if (json::Object* o = object ? json::mutableObject(*object) : nullptr) (*o)[key] = std::move(value);
}
inline void setPoint(json::Value* point, double x, double y) {
  set(point, "x", x);
  set(point, "y", y);
}
inline json::Value pointValue(const QPointF& p) { return json::Object{{"x", p.x()}, {"y", p.y()}}; }
inline QPointF pointOf(const json::Value& point) { return {num(point.find("x")), num(point.find("y"))}; }
// A deep copy that shares nothing with `value`.
inline json::Value fresh(const json::Value& value) { return json::parse(json::serialize(value)); }
inline std::vector<output::Point> points(const json::Value* list) {
  std::vector<output::Point> out;
  if (list && list->isArray())
    for (const json::Value& p : list->asArray()) out.push_back({num(p.find("x")), num(p.find("y"))});
  return out;
}

}  // namespace prism::ui::outputjson
