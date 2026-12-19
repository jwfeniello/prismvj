#include "param_control.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>

#include <algorithm>
#include <cmath>

#include "isf_library.h"
#include "logic/registry.h"
#include "preferences.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double number(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
}  // namespace

// ---------------------------------------------------------------- number

NumberField::NumberField(double min, double max, int decimals, QWidget* parent) : QWidget(parent), min_(min), max_(max) {
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  slider_ = new QSlider(Qt::Horizontal, this);
  slider_->setRange(0, 1000);
  slider_->setMinimumWidth(50);
  box_ = new QDoubleSpinBox(this);
  box_->setRange(min, max);
  box_->setDecimals(decimals);
  box_->setSingleStep((max - min) / 100);
  box_->setKeyboardTracking(false);
  layout->addWidget(slider_, 1);
  layout->addWidget(box_);
  setFocusProxy(box_);
  connect(slider_, &QSlider::valueChanged, this, [this](int position) {
    const double value = min_ + (max_ - min_) * position / 1000.0;
    { const QSignalBlocker block(box_); box_->setValue(value); }
    emit changed(value);
  });
  connect(box_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
    { const QSignalBlocker block(slider_); slider_->setValue(max_ > min_ ? static_cast<int>(std::lround((value - min_) / (max_ - min_) * 1000)) : 0); }
    emit changed(value);
  });
}

double NumberField::value() const { return box_->value(); }

void NumberField::setValue(double value) {
  const QSignalBlocker blockBox(box_), blockSlider(slider_);
  box_->setRange(std::min(min_, value), std::max(max_, value));
  box_->setValue(value);
  slider_->setValue(max_ > min_ ? static_cast<int>(std::lround((value - min_) / (max_ - min_) * 1000)) : 0);
}

void NumberField::setSuffix(const QString& suffix) { box_->setSuffix(suffix); }

// ---------------------------------------------------------------- parameters

ParamControl makeParamControl(const json::Value& param, const json::Value& value, QWidget* parent, std::function<void(const json::Value&)> change) {
  const std::string type = text(param.find("type")).toStdString();
  const QString name = QStringLiteral("param:") + text(param.find("key"));
  const double min = number(param.find("min"), 0), max = number(param.find("max"), type == "int" ? 100 : 1);
  const json::Value* fallback = param.find("default");
  ParamControl out;
  if (type == "float") {
    const double range = max - min;
    auto* field = new NumberField(min, max, range <= 4 ? 3 : range <= 400 ? 2 : 1, parent);
    field->slider()->setObjectName(name);
    field->box()->setObjectName(QStringLiteral("value:") + text(param.find("key")));
    out = {field, [field, min](const json::Value& v) { field->setValue(number(&v, min)); }};
    out.show(value);
    QObject::connect(field, &NumberField::changed, field, [change](double v) { change(v); });
  } else if (type == "int") {
    auto* spin = new QSpinBox(parent);
    spin->setRange(static_cast<int>(min), static_cast<int>(max));
    spin->setKeyboardTracking(false);
    out = {spin, [spin](const json::Value& v) { const QSignalBlocker block(spin); spin->setValue(static_cast<int>(number(&v, 0))); }};
    out.show(value);
    QObject::connect(spin, &QSpinBox::valueChanged, spin, [change](int v) { change(v); });
  } else if (type == "bool") {
    auto* box = new QCheckBox(parent);
    out = {box, [box](const json::Value& v) { const QSignalBlocker block(box); box->setChecked(v.isBool() ? v.asBool() : number(&v, 0) != 0); }};
    out.show(value);
    QObject::connect(box, &QCheckBox::toggled, box, [change](bool on) { change(on); });
  } else if (type == "choice") {
    auto* combo = new QComboBox(parent);
    if (const json::Value* options = param.find("options"); options && options->isArray())
      for (const json::Value& option : options->asArray()) combo->addItem(text(&option));
    out = {combo, [combo](const json::Value& v) { const QSignalBlocker block(combo); combo->setCurrentIndex(std::clamp(static_cast<int>(number(&v, 0)), 0, std::max(0, combo->count() - 1))); }};
    out.show(value);
    QObject::connect(combo, &QComboBox::currentIndexChanged, combo, [change](int index) { change(index); });
  } else if (type == "color") {
    auto* button = new QPushButton(parent);
    out = {button, [button](const json::Value& v) { button->setText(text(&v)); button->setStyleSheet(QStringLiteral("background:%1").arg(text(&v))); }};
    out.show(value);
    QObject::connect(button, &QPushButton::clicked, button, [button, change, show = out.show] {
      QColorDialog::ColorDialogOptions options;
      if (!nativeDialogsAllowed()) options |= QColorDialog::DontUseNativeDialog;
      const QColor color = QColorDialog::getColor(QColor(button->text()), button, QObject::tr("Color"), options);
      if (!color.isValid()) return;
      show(color.name().toStdString());
      change(color.name().toStdString());
    });
  } else if (type == "point") {
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    QDoubleSpinBox* axes[2];
    for (QDoubleSpinBox*& axis : axes) {
      axis = new QDoubleSpinBox(row);
      axis->setRange(-10, 10);
      axis->setSingleStep(0.01);
      axis->setDecimals(3);
      layout->addWidget(axis);
    }
    out = {row, [x = axes[0], y = axes[1]](const json::Value& v) {
             const QSignalBlocker blockX(x), blockY(y);
             const json::Array point = v.isArray() ? v.asArray() : json::Array{0.5, 0.5};
             x->setValue(point.empty() ? 0.5 : number(&point[0], 0.5));
             y->setValue(point.size() < 2 ? 0.5 : number(&point[1], 0.5));
           }};
    out.show(value);
    for (QDoubleSpinBox* axis : axes) QObject::connect(axis, &QDoubleSpinBox::valueChanged, row, [change, x = axes[0], y = axes[1]] { change(json::Array{x->value(), y->value()}); });
  } else if (type == "text") {
    const int limit = static_cast<int>(number(param.find("maxLength"), 1000));
    if (limit > 1000) {
      // Longer texts (the text generator) take several lines.
      auto* edit = new QPlainTextEdit(parent);
      edit->setMaximumHeight(90);
      edit->setTabChangesFocus(true);
      out = {edit, [edit](const json::Value& v) { if (edit->toPlainText() != text(&v)) { const QSignalBlocker block(edit); edit->setPlainText(text(&v)); } }};
      out.show(value);
      QObject::connect(edit, &QPlainTextEdit::textChanged, edit, [edit, change, limit] { change(edit->toPlainText().left(limit).toStdString()); });
    } else {
      auto* edit = new QLineEdit(parent);
      edit->setMaxLength(limit);
      if (fallback) edit->setPlaceholderText(text(fallback));
      out = {edit, [edit](const json::Value& v) { if (!edit->hasFocus()) { const QSignalBlocker block(edit); edit->setText(text(&v)); } }};
      out.show(value);
      QObject::connect(edit, &QLineEdit::editingFinished, edit, [edit, change] { change(edit->text().toStdString()); });
    }
  }
  if (out.widget && out.widget->objectName().isEmpty() && type != "float") out.widget->setObjectName(name);
  return out;
}

// ---------------------------------------------------------------- blend modes

BlendBox::BlendBox(bool transitions, QWidget* parent) : QComboBox(parent), transitions_(transitions) {
  setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  setMinimumContentsLength(10);
  populate();
  connect(&IsfLibrary::instance(), &IsfLibrary::changed, this, [this] { const QString keep = currentData().toString(); populate(); setMode(keep); });
}

QString BlendBox::label(const QString& id) {
  if (id.startsWith(QLatin1String("isf:"))) {
    const json::Value* definition = logic::Registry::instance().definition(logic::Registry::Kind::Transition, id.toStdString());
    return definition ? tr("ISF: %1").arg(text(definition->find("name"))) : tr("%1 (not loaded)").arg(id.mid(4));
  }
  QString out = id;
  out.replace(QLatin1Char('-'), QLatin1Char(' '));
  if (!out.isEmpty()) out[0] = out[0].toUpper();
  return out;
}

void BlendBox::populate() {
  const QSignalBlocker block(this);
  clear();
  auto& registry = logic::Registry::instance();
  if (transitions_) addItem(tr("Random"), QStringLiteral("random"));
  for (const std::string& id : transitions_ ? registry.transitionIds() : registry.blendIds()) addItem(label(QString::fromStdString(id)), QString::fromStdString(id));
  for (const auto& [id, definition] : registry.definitions(logic::Registry::Kind::Transition)) addItem(label(QString::fromStdString(id)), QString::fromStdString(id));
}

void BlendBox::setMode(const QString& id) {
  const QSignalBlocker block(this);
  int at = findData(id);
  if (at < 0 && id.startsWith(QLatin1String("isf:"))) { addItem(label(id), id); at = count() - 1; }
  setCurrentIndex(at >= 0 ? at : std::max(0, findData(QStringLiteral("normal"))));
}

}  // namespace prism::ui
