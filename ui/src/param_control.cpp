#include "param_control.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QRegularExpression>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>

#include <algorithm>
#include <cmath>
#include <map>

#include "isf_library.h"
#include "logic/registry.h"
#include "preferences.h"
#include "theme.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double number(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
}  // namespace

// ---------------------------------------------------------------- number

ValueBox::ValueBox(QWidget* parent) : QDoubleSpinBox(parent) {
  setButtonSymbols(QAbstractSpinBox::NoButtons);
  setFrame(false);
}

void ValueBox::keyPressEvent(QKeyEvent* event) {
  if ((event->key() == Qt::Key_Up || event->key() == Qt::Key_Down) && event->modifiers().testFlag(Qt::ShiftModifier)) {
    stepBy(event->key() == Qt::Key_Up ? 10 : -10);
    return;
  }
  QDoubleSpinBox::keyPressEvent(event);
}

QString ValueBox::textFromValue(double value) const {
  QString out = QString::number(percent_ ? value * 100 : value, 'f', percent_ ? std::max(0, std::min(decimals(), 4) - 2) : decimals());
  if (out.contains(QLatin1Char('.'))) {
    while (out.endsWith(QLatin1Char('0'))) out.chop(1);
    if (out.endsWith(QLatin1Char('.'))) out.chop(1);
  }
  if (out == QLatin1String("-0")) out = QStringLiteral("0");
  return percent_ ? out + QStringLiteral(" %") : out;
}

// evaluateExpression() of the Electron app's expression.js.
std::optional<double> ValueBox::evaluate(const QString& written, double current) {
  QString text = written.trimmed();
  text.replace(QLatin1Char(','), QLatin1Char('.'));
  if (!text.isEmpty() && QStringLiteral("*/+").contains(text[0])) text.prepend(QString::number(current, 'g', 15));
  static const QRegularExpression allowed(QStringLiteral("^[-+*/().\\d\\seE]+$"));
  if (!allowed.match(text).hasMatch()) return std::nullopt;
  struct Parser {
    const QString& s;
    qsizetype i = 0;
    bool failed = false;
    void skip() { while (i < s.size() && s[i].isSpace()) ++i; }
    QChar next() { skip(); return i < s.size() ? s[i] : QChar(); }
    double atom() {
      const QChar c = next();
      if (c == QLatin1Char('(')) { ++i; const double v = sum(); if (next() != QLatin1Char(')')) failed = true; ++i; return v; }
      if (c == QLatin1Char('-')) { ++i; return -atom(); }
      if (c == QLatin1Char('+')) { ++i; return atom(); }
      static const QRegularExpression number(QStringLiteral("\\G(\\d+\\.?\\d*|\\.\\d+)([eE][-+]?\\d+)?"));
      const auto match = number.match(s, i);
      if (!match.hasMatch()) { failed = true; return 0; }
      i += match.capturedLength();
      return match.captured().toDouble();
    }
    double product() { double v = atom(); while (!failed) { const QChar op = next(); if (op != QLatin1Char('*') && op != QLatin1Char('/')) break; ++i; const double r = atom(); v = op == QLatin1Char('*') ? v * r : v / r; } return v; }
    double sum() { double v = product(); while (!failed) { const QChar op = next(); if (op != QLatin1Char('+') && op != QLatin1Char('-')) break; ++i; const double r = product(); v = op == QLatin1Char('+') ? v + r : v - r; } return v; }
  } parser{text};
  const double value = parser.sum();
  parser.skip();
  if (parser.failed || parser.i != text.size() || !std::isfinite(value)) return std::nullopt;
  return value;
}

double ValueBox::valueFromText(const QString& written) const {
  QString text = written;
  if (!suffix().isEmpty() && text.endsWith(suffix())) text.chop(suffix().size());
  text.remove(QLatin1Char('%'));
  const auto value = evaluate(text, percent_ ? this->value() * 100 : this->value());
  return !value ? this->value() : std::clamp(percent_ ? *value / 100 : *value, minimum(), maximum());
}

QValidator::State ValueBox::validate(QString& written, int&) const {
  QString text = written;
  if (!suffix().isEmpty() && text.endsWith(suffix())) text.chop(suffix().size());
  text.remove(QLatin1Char('%'));
  return evaluate(text, value()) ? QValidator::Acceptable : QValidator::Intermediate;
}

NumberField::NumberField(double min, double max, int decimals, QWidget* parent) : QWidget(parent), min_(min), max_(max) {
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(4);
  slider_ = new QSlider(Qt::Horizontal, this);
  slider_->setRange(0, 1000);
  slider_->setMinimumWidth(40);
  box_ = new ValueBox(this);
  box_->setFixedWidth(52);
  box_->setFixedHeight(17);
  box_->setRange(min, max);
  box_->setDecimals(decimals);
  box_->setSingleStep((max - min) / 100);
  box_->setKeyboardTracking(false);
  layout->addWidget(box_);
  layout->addWidget(slider_, 1);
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
void NumberField::setAudio() { theme::markAudio(slider_); }

void NumberField::setStepper(double step) {
  slider_->hide();
  box_->setFixedWidth(96);
  box_->setButtonSymbols(QAbstractSpinBox::UpDownArrows);
  box_->setSingleStep(step);
  static_cast<QHBoxLayout*>(layout())->addStretch(1);
}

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
    // The style fills it with the colour; the text is for reading it out.
    button->setFixedHeight(17);
    out = {button, [button](const json::Value& v) { button->setText(text(&v)); button->setToolTip(text(&v)); button->setProperty("swatch", QColor(text(&v))); button->update(); }};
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
  // Names that are not just the id (reference/blends.js).
  static const std::map<std::string, const char*> kNames{{"normal", "Alpha"}, {"50-add", "50 Add"}, {"50-lighten", "50 Lighten"}, {"difference-invert", "Difference I"}, {"hard-light", "HardLight"}, {"lorez", "LoRez"}, {"luma-alpha", "Luma is Alpha"}, {"luma-key", "Luma Key"}, {"luma-key-invert", "Luma Key I"}, {"metamix", "MetaMix"}, {"multitask", "MultiTask"}, {"rgb", "RGB"}, {"rotate-x", "Rotate X"}, {"rotate-y", "Rotate Y"}, {"shift-rgb", "Shift RGB"}, {"soft-light", "SoftLight"}, {"time-switcher", "TimeSwitcher"}, {"wipe-down", "Wipe Down"}, {"wipe-ellipse", "Wipe Ellipse"}, {"wipe-left", "Wipe Left"}, {"wipe-right", "Wipe Right"}, {"wipe-up", "Wipe Up"}, {"zoom-in", "Zoom In"}, {"zoom-out", "Zoom Out"}, {"overlay", "Overlay (legacy)"}};
  if (const auto named = kNames.find(id.toStdString()); named != kNames.end()) return QString::fromUtf8(named->second);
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
