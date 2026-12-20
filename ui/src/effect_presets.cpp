#include "effect_presets.h"

#include <QSettings>

namespace prism::ui {

namespace {
const QString kKey = QStringLiteral("effects/presets");
std::string keyOf(const QString& type, bool audio) { return (audio ? "audio:" : "") + type.toStdString(); }
bool named(const json::Value& preset, const QString& name) {
  const json::Value* own = preset.isObject() ? preset.find("name") : nullptr;
  return own && own->isString() && own->asString() == name.toStdString();
}
}  // namespace

EffectPresets& EffectPresets::instance() {
  static EffectPresets presets;
  return presets;
}

json::Object EffectPresets::all() const {
  try {
    const json::Value stored = json::parse(QSettings().value(kKey).toString().toStdString());
    if (stored.isObject()) return stored.asObject();
  } catch (const std::exception&) {}  // none yet, or unreadable
  return {};
}

void EffectPresets::write(const json::Object& all) {
  QSettings().setValue(kKey, QString::fromStdString(json::serialize(json::Value(all))));
  emit changed();
}

QStringList EffectPresets::names(const QString& type, bool audio) const {
  QStringList out;
  const json::Value presets = all();
  const json::Value* list = presets.find(keyOf(type, audio));
  if (list && list->isArray())
    for (const json::Value& preset : list->asArray())
      if (const json::Value* name = preset.isObject() ? preset.find("name") : nullptr; name && name->isString()) out << QString::fromStdString(name->asString());
  return out;
}

json::Value EffectPresets::find(const QString& type, bool audio, const QString& name) const {
  const json::Value presets = all();
  const json::Value* list = presets.find(keyOf(type, audio));
  if (list && list->isArray())
    for (const json::Value& preset : list->asArray()) if (named(preset, name)) return preset;
  return {};
}

void EffectPresets::save(const json::Value& effect, bool audio, const QString& name) {
  const json::Value* type = effect.find("type");
  const QString label = name.trimmed().left(80);
  if (!type || !type->isString() || label.isEmpty()) return;
  json::Object preset{{"name", label.toStdString()}};
  for (const char* key : {"params", "opacity", "blend"}) if (const json::Value* value = effect.find(key)) preset[key] = *value;
  json::Object presets = all();
  const std::string key = keyOf(QString::fromStdString(type->asString()), audio);
  json::Array kept;
  if (const json::Value old = presets[key]; old.isArray())
    for (const json::Value& item : old.asArray()) if (!named(item, label)) kept.push_back(item);
  kept.push_back(preset);
  if (kept.size() > 64) kept.erase(kept.begin());
  presets[key] = kept;
  write(presets);
}

void EffectPresets::remove(const QString& type, bool audio, const QString& name) {
  json::Object presets = all();
  const std::string key = keyOf(type, audio);
  json::Array kept;
  if (const json::Value old = presets[key]; old.isArray())
    for (const json::Value& item : old.asArray()) if (!named(item, name)) kept.push_back(item);
  presets[key] = kept;
  write(presets);
}

}  // namespace prism::ui
