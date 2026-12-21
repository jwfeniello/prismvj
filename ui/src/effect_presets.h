// Presets of effects: their parameters, opacity and blend mode under a name,
// kept in the settings. They set values once and do not stay linked, as in
// the Electron app (reference/ui/param-controls.js).
#pragma once

#include <QObject>
#include <QStringList>

#include "protocol/json.h"

namespace prism::ui {

class EffectPresets : public QObject {
  Q_OBJECT
 public:
  static EffectPresets& instance();
  QStringList names(const QString& type, bool audio) const;
  // { name, params, opacity, blend }, or null.
  json::Value find(const QString& type, bool audio, const QString& name) const;
  // From an effect as the project has it; replaces one of the same name.
  void save(const json::Value& effect, bool audio, const QString& name);
  void remove(const QString& type, bool audio, const QString& name);

 signals:
  void changed();

 private:
  json::Object all() const;
  void write(const json::Object& all);
};

}  // namespace prism::ui
