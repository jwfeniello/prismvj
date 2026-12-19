// Controls for parameters described by the catalog or the model's parameter
// tables (float, int, bool, choice, color, point, text), shared by the effect
// stack and the property panels; and a box for blend and transition modes
// that also lists imported ISF transitions.
#pragma once

#include <QComboBox>
#include <QWidget>

#include <functional>

#include "protocol/json.h"

class QDoubleSpinBox;
class QSlider;

namespace prism::ui {

// A slider with its value beside it, both editable.
class NumberField : public QWidget {
  Q_OBJECT
 public:
  NumberField(double min, double max, int decimals, QWidget* parent = nullptr);
  double value() const;
  // Without changed(). A value outside the range is shown and kept as it is.
  void setValue(double value);
  void setSuffix(const QString& suffix);
  QSlider* slider() const { return slider_; }
  QDoubleSpinBox* box() const { return box_; }

 signals:
  void changed(double value);

 private:
  double min_, max_;
  QSlider* slider_;
  QDoubleSpinBox* box_;
};

struct ParamControl {
  QWidget* widget = nullptr;
  // Shows a value set elsewhere, without calling `change`.
  std::function<void(const json::Value&)> show;
};
// `param` is { key, label, type, min, max, options, default }; controls are
// named "param:<key>" (a float's slider too). Null for unknown types.
ParamControl makeParamControl(const json::Value& param, const json::Value& value, QWidget* parent, std::function<void(const json::Value&)> change);

// Blend modes, or with `transitions` the ones that can mix two clips and
// "random"; then the imported ISF transitions. A mode that is not known (its
// shader is not loaded) stays selected under its own name.
class BlendBox : public QComboBox {
  Q_OBJECT
 public:
  explicit BlendBox(bool transitions = false, QWidget* parent = nullptr);
  void setMode(const QString& id);
  static QString label(const QString& id);

 private:
  void populate();
  bool transitions_;
};

}  // namespace prism::ui
