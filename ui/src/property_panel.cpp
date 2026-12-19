#include "property_panel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "animation_editor.h"
#include "animation_strip.h"
#include "logic/animation.h"
#include "logic/model.h"
#include "logic/registry.h"
#include "logic/smpte.h"
#include "param_control.h"

namespace prism::ui {

namespace {
using json::Object;
using json::Value;
QString text(const Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double num(const Value* v, double fallback = 0) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const Value* v, bool fallback = false) { return v && v->isBool() ? v->asBool() : fallback; }
bool is(const Value* v, const char* name) { return v && v->isString() && v->asString() == name; }
bool generated(const Value& clip) { return is(clip.find("kind"), "source") || is(clip.find("kind"), "image") || is(clip.find("kind"), "effect"); }
// playDuration(): how long in to out lasts at speed 1.
double playDuration(const Value& clip) {
  const double duration = num(clip.find("duration"), 5), stretch = num(clip.find("stretch"), 1);
  return generated(clip) ? duration : (num(clip.find("outPoint"), 1) - num(clip.find("inPoint"))) * duration / (stretch ? stretch : 1);
}
}  // namespace

PropertyPanel::PropertyPanel(ProjectState& state, const std::string& scope, Owner owner, QWidget* parent) : QWidget(parent), state_(state), scope_(scope), owner_(std::move(owner)) {
  setObjectName(QString::fromStdString(scope) + QStringLiteral("Properties"));
  layout_ = new QVBoxLayout(this);
  layout_->setContentsMargins(0, 4, 0, 0);
  timer_.setInterval(50);
  connect(&timer_, &QTimer::timeout, this, &PropertyPanel::updatePlayhead);
  connect(&state_, &ProjectState::edited, this, &PropertyPanel::refresh);
  refresh();
}

// What decides which controls there are.
QString PropertyPanel::signature(const Value* owner) const {
  if (!owner) return {};
  QString out = QString::fromStdString(path_) + QLatin1Char('|') + text(owner->find("id"));
  if (scope_ == "clip")
    for (const char* key : {"kind", "source"}) out += QLatin1Char('|') + text(owner->find(key));
  for (const char* key : {"beatSync", "smpte", "random"}) out += QLatin1Char(flag(owner->find(key)) ? '1' : '0');
  out += is(owner->find("loop"), "random") ? QLatin1Char('r') : QLatin1Char('-');
  // Positions are shown in pixels.
  return out + QStringLiteral("|%1x%2").arg(num(state_.project().find("width"))).arg(num(state_.project().find("height")));
}

void PropertyPanel::refresh() {
  const auto path = owner_();
  const Value* owner = path ? state_.ownerValue(*path) : nullptr;
  if (owner && !owner->isObject()) owner = nullptr;  // no project yet
  path_ = path.value_or(std::string());
  const QString now = signature(owner);
  setVisible(owner != nullptr);
  if (now != shown_) {
    shown_ = now;
    // The old controls may hold the one whose signal is running.
    if (body_) { layout_->removeWidget(body_); body_->hide(); body_->deleteLater(); }
    body_ = nullptr;
    playhead_ = nullptr;
    updates_.clear();
    timer_.stop();
    if (owner) rebuild(*owner);
  }
  if (!owner) return;
  for (const auto& update : updates_) update(*owner);
}

void PropertyPanel::set(const std::string& key, const Value& value) { state_.setOwnerProperty(path_, scope_, key, value); }

// ---------------------------------------------------------------- rows

void PropertyPanel::section(const QString& title, const std::string& key, bool open) {
  const QString setting = QStringLiteral("inspector/%1/%2").arg(QString::fromStdString(scope_), QString::fromStdString(key));
  open = QSettings().value(setting, open).toBool();
  auto* head = new QToolButton(body_);
  head->setObjectName(QStringLiteral("section:") + QString::fromStdString(key));
  head->setText(title);
  head->setCheckable(true);
  head->setChecked(open);
  head->setAutoRaise(true);
  head->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  head->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
  auto* content = new QWidget(body_);
  content->setVisible(open);
  form_ = new QFormLayout(content);
  form_->setContentsMargins(8, 0, 0, 4);
  bodyLayout_->addWidget(head);
  bodyLayout_->addWidget(content);
  connect(head, &QToolButton::toggled, content, [head, content, setting](bool on) {
    head->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    content->setVisible(on);
    QSettings().setValue(setting, on);
  });
}

void PropertyPanel::setSectionOpen(const std::string& key, bool open) {
  if (!body_) return;
  if (auto* head = body_->findChild<QToolButton*>(QStringLiteral("section:") + QString::fromStdString(key))) head->setChecked(open);
}

void PropertyPanel::row(const QString& label, QWidget* control) { form_->addRow(label, control); }

// A number from the parameter tables, shown times `unit`, with its "~".
void PropertyPanel::number(const std::string& key, const QString& label, double unit, const QString& suffix, int decimals) {
  const Value* owner = state_.ownerValue(path_);
  const Value param = logic::ownerParam(scope_, *owner, key);
  if (param.isNull()) return;
  const double min = num(param.find("min")) * unit, max = num(param.find("max"), 1) * unit, range = max - min;
  const double fallback = num(param.find("default"), key == "masterOpacity" ? 1 : 0);
  auto* field = new NumberField(min, max, decimals >= 0 ? decimals : range <= 4 ? 3 : range <= 400 ? 2 : 0, form_->parentWidget());
  field->slider()->setObjectName(QStringLiteral("param:") + QString::fromStdString(key));
  field->box()->setObjectName(QStringLiteral("value:") + QString::fromStdString(key));
  if (!suffix.isEmpty()) field->setSuffix(suffix);
  updates_.push_back([field, key, unit, fallback](const Value& o) { field->setValue(num(o.find(key), fallback) * unit); });
  connect(field, &NumberField::changed, this, [this, key, unit](double value) {
    double next = value / unit;
    // In stays before out.
    const Value* now = state_.ownerValue(path_);
    if (now && key == "inPoint") next = std::min(next, num(now->find("outPoint"), 1) - 0.001);
    if (now && key == "outPoint") next = std::max(next, num(now->find("inPoint")) + 0.001);
    set(key, next);
  });
  const QString title = label.isEmpty() ? text(param.find("label")) : label;
  row(title, new AnimatedRow(state_, field, path_, param, QString::fromStdString(scope_), form_->parentWidget()));
}

void PropertyPanel::toggle(const std::string& key, const QString& label, bool fallback) {
  auto* box = new QCheckBox(label, form_->parentWidget());
  box->setObjectName(QStringLiteral("param:") + QString::fromStdString(key));
  updates_.push_back([box, key, fallback](const Value& o) { const QSignalBlocker block(box); box->setChecked(flag(o.find(key), fallback)); });
  connect(box, &QCheckBox::toggled, this, [this, key](bool on) { set(key, on); });
  row(QString(), box);
}

void PropertyPanel::choice(const std::string& key, const QString& label, const Choices& choices, const Value& fallback) {
  auto* box = new QComboBox(form_->parentWidget());
  box->setObjectName(QStringLiteral("param:") + QString::fromStdString(key));
  std::vector<std::string> ids;
  for (const auto& [value, name] : choices) { box->addItem(name); ids.push_back(json::serialize(value)); }
  updates_.push_back([box, key, ids, fallback = json::serialize(fallback)](const Value& o) {
    const Value* value = o.find(key);
    auto at = std::find(ids.begin(), ids.end(), value ? json::serialize(*value) : fallback);
    if (at == ids.end()) at = std::find(ids.begin(), ids.end(), fallback);
    const QSignalBlocker block(box);
    box->setCurrentIndex(at == ids.end() ? 0 : static_cast<int>(at - ids.begin()));
  });
  connect(box, &QComboBox::activated, this, [this, key, choices](int index) { set(key, choices[static_cast<std::size_t>(index)].first); });
  row(label, box);
}

void PropertyPanel::blend(const std::string& key, const QString& label, bool transitions) {
  auto* box = new BlendBox(transitions, form_->parentWidget());
  box->setObjectName(QStringLiteral("param:") + QString::fromStdString(key));
  updates_.push_back([box, key](const Value& o) { box->setMode(text(o.find(key)).isEmpty() ? QStringLiteral("normal") : text(o.find(key))); });
  connect(box, &QComboBox::activated, this, [this, box, key] { set(key, box->currentData().toString().toStdString()); });
  row(label, box);
}

// Width and height in pixels instead of the media's (or composition's) own.
// Layers have a switch each; a clip without an override has null.
void PropertyPanel::dimensions(bool flags) {
  for (const auto& [key, label, native, whole] : {std::tuple{"width", tr("Width"), "nativeWidth", "width"}, {"height", tr("Height"), "nativeHeight", "height"}}) {
    auto* holder = new QWidget(form_->parentWidget());
    auto* layout = new QHBoxLayout(holder);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* on = new QCheckBox(holder);
    on->setObjectName(QStringLiteral("override:") + QLatin1String(key));
    on->setToolTip(tr("Set the size in pixels instead of using its own"));
    auto* size = new QSpinBox(holder);
    size->setObjectName(QStringLiteral("value:") + QLatin1String(key));
    size->setRange(0, 8192);
    size->setSuffix(tr(" px"));
    size->setKeyboardTracking(false);
    layout->addWidget(on);
    layout->addWidget(size, 1);
    const std::string name = key, enabled = name + "Enabled", nativeKey = native, wholeKey = whole;
    updates_.push_back([this, on, size, name, enabled, nativeKey, wholeKey, flags](const Value& o) {
      const Value* value = o.find(name);
      const bool active = flags ? flag(o.find(enabled)) : value && value->isNumber();
      const double own = num(o.find(nativeKey)) > 0 ? num(o.find(nativeKey)) : num(state_.project().find(wholeKey));
      const QSignalBlocker blockOn(on), blockSize(size);
      on->setChecked(active);
      size->setEnabled(active);
      size->setValue(static_cast<int>(std::lround(num(value, own))));
    });
    connect(on, &QCheckBox::toggled, this, [this, size, name, enabled, flags](bool active) {
      if (flags) {
        if (active) set(name, size->value());
        set(enabled, active);
      } else set(name, active ? Value(size->value()) : Value());
    });
    connect(size, &QSpinBox::valueChanged, this, [this, name](int value) { set(name, value); });
    row(label, holder);
  }
}

void PropertyPanel::transform(bool position) {
  section(tr("Transform"), "transform", false);
  if (scope_ == "clip" || scope_ == "layer") dimensions(scope_ == "layer");
  number("scale");
  if (position) {
    number("x", tr("Position X"), num(state_.project().find("width"), 1920), tr(" px"), 0);
    number("y", tr("Position Y"), num(state_.project().find("height"), 1080), tr(" px"), 0);
  }
  for (const char* key : {"rotationX", "rotationY", "rotation"}) number(key, {}, 1, QStringLiteral("°"), 1);
  if (position)
    for (const char* key : {"anchorX", "anchorY", "anchorZ"}) number(key, {}, 1, {}, 0);
}

// Eight dials, each turning one parameter; "Dashboard" animations follow them.
void PropertyPanel::dashboard() {
  section(tr("Dashboard"), "dashboard", false);
  std::vector<std::pair<std::string, QString>> keys;
  const Value* owner = state_.ownerValue(path_);
  const Value params = logic::propertyParamList(scope_);
  if (params.isArray())
    for (const Value& param : params.asArray()) {
      // Only what assignDashboard() accepts for this scope.
      Value trial = json::parse(json::serialize(*owner));
      if (logic::assignDashboard(trial, scope_, Value(0), *param.find("key"))) keys.push_back({param.find("key")->asString(), text(param.find("label"))});
    }
  for (int index = 0; index < 8; ++index) {
    auto* holder = new QWidget(form_->parentWidget());
    auto* layout = new QHBoxLayout(holder);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* target = new QComboBox(holder);
    target->setObjectName(QStringLiteral("dialTarget:%1").arg(index + 1));
    target->addItem(tr("Nothing"), QString());
    for (const auto& [key, label] : keys) target->addItem(label, QString::fromStdString(key));
    auto* dial = new QSlider(Qt::Horizontal, holder);
    dial->setObjectName(QStringLiteral("dial:%1").arg(index + 1));
    dial->setRange(0, 1000);
    layout->addWidget(target);
    layout->addWidget(dial, 1);
    updates_.push_back([target, dial, index](const Value& o) {
      const Value* dials = o.find("dashboard");
      const Value* item = dials && dials->isArray() && index < static_cast<int>(dials->asArray().size()) ? &dials->asArray()[static_cast<std::size_t>(index)] : nullptr;
      const QString key = item && item->isObject() ? text(item->find("key")) : QString();
      const QSignalBlocker blockTarget(target), blockDial(dial);
      target->setCurrentIndex(std::max(0, target->findData(key)));
      dial->setEnabled(!key.isEmpty());
      dial->setValue(static_cast<int>(std::lround(num(item && item->isObject() ? item->find("value") : nullptr) * 1000)));
    });
    connect(target, &QComboBox::activated, this, [this, target, index] { state_.assignDial(path_, scope_, index, target->currentData().toString().toStdString()); });
    connect(dial, &QSlider::valueChanged, this, [this, index](int value) { state_.turnDial(path_, scope_, index, value / 1000.0); });
    row(tr("Dial %1").arg(index + 1), holder);
  }
}

// ---------------------------------------------------------------- scopes

void PropertyPanel::rebuild(const Value& owner) {
  body_ = new QWidget(this);
  layout_->addWidget(body_);
  bodyLayout_ = new QVBoxLayout(body_);
  bodyLayout_->setContentsMargins(0, 0, 0, 0);
  bodyLayout_->setSpacing(2);
  const Choices buses{{"none", tr("None")}, {"A", QStringLiteral("A")}, {"B", QStringLiteral("B")}};
  const Choices pilots{{"off", tr("Off")}, {"next", tr("Next clip")}, {"previous", tr("Previous clip")}, {"random", tr("Random clip")}};
  const Choices snaps{{0, tr("Immediate")}, {0.25, tr("1/4 beat")}, {1, tr("1 beat")}, {4, tr("1 bar")}, {8, tr("2 bars")}};
  if (scope_ == "clip") {
    clipPlayback(owner);
    section(tr("Launch"), "launch", false);
    const auto inherit = [this](Choices list) { list.insert(list.begin(), {"inherit", tr("As the composition")}); return list; };
    choice("trigger", tr("Triggered again"), {{"restart", tr("From the start")}, {"continue", tr("Where it was")}, {"relative", tr("At the other clip's position")}, {"piano", tr("While held")}}, "restart");
    choice("triggerStyle", tr("Trigger style"), inherit({{"normal", tr("Normal")}, {"piano", tr("Piano")}}), "inherit");
    choice("clipTarget", tr("Plays on"), inherit({{"own", tr("Its own layer")}, {"selected", tr("The selected layer")}, {"free", tr("A free layer")}}), "inherit");
    Choices quantize = snaps;
    quantize.insert(quantize.begin(), {Value(), tr("As the composition")});
    choice("quantize", tr("Beat snap"), quantize, Value());
    Choices autoPilot = pilots;
    autoPilot.insert(autoPilot.begin(), {"inherit", tr("As the layer")});
    choice("autoPilot", tr("Autopilot"), autoPilot, "inherit");
    toggle("ignoreColumn", tr("Ignore column triggers"));
    auto* persistent = new QCheckBox(tr("On every deck"), form_->parentWidget());
    persistent->setObjectName(QStringLiteral("param:persistent"));
    persistent->setToolTip(tr("Shows this clip in the same layer and column on every deck"));
    updates_.push_back([persistent](const Value& o) { const QSignalBlocker block(persistent); persistent->setChecked(flag(o.find("persistent"))); });
    connect(persistent, &QCheckBox::toggled, this, [this](bool on) {
      const QString error = state_.setPersistent(state_.selectedClipId, on);
      if (!error.isEmpty()) emit problem(error);
    });
    row(QString(), persistent);
    auto* label = new QWidget(form_->parentWidget());
    auto* labelLine = new QHBoxLayout(label);
    labelLine->setContentsMargins(0, 0, 0, 0);
    const Value labelParam = Object{{"key", "labelColor"}, {"type", "color"}};
    const ParamControl colour = makeParamControl(labelParam, Value("#8affd7"), label, [this](const Value& value) { state_.setOwnerValue(path_, "labelColor", value); emit state_.slotsChanged(); });
    auto* none = new QToolButton(label);
    none->setObjectName(QStringLiteral("labelColorNone"));
    none->setText(tr("None"));
    connect(none, &QToolButton::clicked, this, [this] { state_.setOwnerValue(path_, "labelColor", Value()); emit state_.slotsChanged(); });
    updates_.push_back([show = colour.show, none](const Value& o) {
      const bool has = o.find("labelColor") && o.find("labelColor")->isString();
      show(has ? *o.find("labelColor") : Value(""));
      none->setEnabled(has);
    });
    labelLine->addWidget(colour.widget, 1);
    labelLine->addWidget(none);
    row(tr("Label colour"), label);
    if (!is(owner.find("kind"), "audio")) {
      section(tr("Picture"), "picture", true);
      number("opacity");
      if (is(owner.find("kind"), "image") || is(owner.find("kind"), "video"))
        choice("fit", tr("Fit"), {{"contain", tr("Whole picture")}, {"cover", tr("Fill")}, {"width", tr("Full width")}, {"height", tr("Full height")}, {"stretch", tr("Stretch")}, {"original", tr("Original size")}}, "contain");
      auto* snapshot = new QPushButton(tr("Save as a picture"), form_->parentWidget());
      snapshot->setObjectName(QStringLiteral("clipSnapshot"));
      snapshot->setAutoDefault(false);
      connect(snapshot, &QPushButton::clicked, this, [this, id = text(owner.find("id"))] { emit snapshotRequested(id); });
      row(QString(), snapshot);
      for (const auto& [key, label] : {std::pair{"red", tr("Red channel")}, {"green", tr("Green channel")}, {"blue", tr("Blue channel")}, {"alpha", tr("Transparency")}}) toggle(key, label, true);
      if (is(owner.find("kind"), "source")) clipSource(owner);
      transform(true);
    }
  } else if (scope_ == "layer") {
    section(tr("Mixing"), "mixing", true);
    number("av", tr("Master"));
    choice("group", tr("Crossfader"), buses, "none");
    choice("maskMode", tr("Mask mode"), {{"none", tr("None")}, {"luma", tr("Brightness")}, {"alpha", tr("Transparency")}, {"luma-invert", tr("Brightness, inverted")}, {"alpha-invert", tr("Transparency, inverted")}}, "none");
    number("transition", tr("Transition"), 1, tr(" s"), 2);
    blend("transitionMode", tr("Transition mode"), true);
    choice("autoPilot", tr("Autopilot"), pilots, "off");
    toggle("locked", tr("Lock content"));
    toggle("ignoreColumn", tr("Ignore column triggers"));
    transform(true);
  } else if (scope_ == "group") {
    section(tr("Mixing"), "mixing", true);
    blend("blend", tr("Blend"));
    choice("crossfader", tr("Crossfader"), buses, "none");
    number("speed", {}, 1, QStringLiteral("×"), 2);
    toggle("bypass", tr("Bypass"));
    toggle("solo", tr("Solo"));
    toggle("locked", tr("Lock content"));
    toggle("ignoreColumn", tr("Ignore column triggers"));
    transform(true);
  } else {
    section(tr("Mixing"), "mixing", true);
    number("masterOpacity", tr("Video"));
    number("av", tr("Master"));
    number("crossfader");
    auto* sides = new QWidget(form_->parentWidget());
    auto* sidesLine = new QHBoxLayout(sides);
    sidesLine->setContentsMargins(0, 0, 0, 0);
    for (const char side : {'A', 'B'}) {
      auto* button = new QPushButton(QString(QLatin1Char(side)), sides);
      button->setObjectName(QStringLiteral("crossfader:") + QLatin1Char(side));
      button->setAutoDefault(false);
      connect(button, &QPushButton::pressed, this, [this, side] { emit crossfaderButton(side, true); });
      connect(button, &QPushButton::released, this, [this, side] { emit crossfaderButton(side, false); });
      sidesLine->addWidget(button);
    }
    row(QString(), sides);
    choice("crossfaderBehaviour", tr("Buttons"), {{"fade", tr("Fade (4 beats)")}, {"jump", tr("Jump")}, {"jump-return", tr("Jump and return")}, {"cut", tr("Cut while held")}}, "fade");
    blend("crossfaderBlend", tr("Bus blend"));
    choice("crossfaderCurve", tr("Curve"), {{"overlap", tr("Overlap")}, {"linear", tr("Linear")}, {"smooth", tr("Smooth")}, {"cut", tr("Cut")}}, "overlap");
    toggle("bypass", tr("Bypass effects"));
    toggle("blackout", tr("Blackout"));
    section(tr("Playback"), "playback", false);
    number("speed", {}, 1, QStringLiteral("×"), 2);
    number("bpm", tr("Tempo"), 1, tr(" BPM"), 2);
    choice("quantize", tr("Beat snap"), snaps, 0);
    choice("triggerStyle", tr("Trigger style"), {{"normal", tr("Normal")}, {"piano", tr("Piano")}}, "normal");
    choice("clipTarget", tr("Clips play on"), {{"own", tr("Their own layer")}, {"selected", tr("The selected layer")}, {"free", tr("A free layer")}}, "own");
    section(tr("Size"), "size", false);
    auto* holder = new QWidget(form_->parentWidget());
    auto* line = new QHBoxLayout(holder);
    line->setContentsMargins(0, 0, 0, 0);
    QSpinBox* sizes[2];
    for (int i = 0; i < 2; ++i) {
      sizes[i] = new QSpinBox(holder);
      sizes[i]->setObjectName(i ? QStringLiteral("compositionHeight") : QStringLiteral("compositionWidth"));
      sizes[i]->setRange(64, 8192);
      line->addWidget(sizes[i], 1);
    }
    auto* apply = new QPushButton(tr("Apply"), holder);
    apply->setObjectName(QStringLiteral("compositionResize"));
    apply->setAutoDefault(false);
    line->addWidget(apply);
    updates_.push_back([width = sizes[0], height = sizes[1]](const Value& o) {
      if (!width->hasFocus()) width->setValue(static_cast<int>(num(o.find("width"), 1920)));
      if (!height->hasFocus()) height->setValue(static_cast<int>(num(o.find("height"), 1080)));
    });
    connect(apply, &QPushButton::clicked, this, [this, width = sizes[0], height = sizes[1]] { state_.setCompositionSize(width->value(), height->value()); });
    auto* preset = new QComboBox(form_->parentWidget());
    preset->setObjectName(QStringLiteral("compositionPreset"));
    for (const auto& [width, height] : {std::pair{640, 360}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}}) preset->addItem(QStringLiteral("%1 × %2").arg(width).arg(height), QSize(width, height));
    preset->setPlaceholderText(tr("Custom"));
    updates_.push_back([preset](const Value& o) {
      const QSignalBlocker block(preset);
      preset->setCurrentIndex(preset->findData(QSize(static_cast<int>(num(o.find("width"))), static_cast<int>(num(o.find("height"))))));
    });
    connect(preset, &QComboBox::activated, this, [this, preset] { const QSize size = preset->currentData().toSize(); state_.setCompositionSize(size.width(), size.height()); });
    row(tr("Preset"), preset);
    row(tr("Pixels"), holder);
    transform(false);
  }
  dashboard();
}

void PropertyPanel::clipPlayback(const Value& clip) {
  if (const QString file = text(clip.find("path")); !file.isEmpty()) {
    section(tr("File"), "file", false);
    auto* name = new QLabel(form_->parentWidget());
    name->setObjectName(QStringLiteral("clipFile"));
    name->setWordWrap(true);
    updates_.push_back([name](const Value& o) {
      const QString path = text(o.find("path"));
      if (name->toolTip() == QDir::toNativeSeparators(path)) return;
      name->setText(QFileInfo::exists(path) ? QFileInfo(path).fileName() : tr("%1 (missing)").arg(QFileInfo(path).fileName()));
      name->setToolTip(QDir::toNativeSeparators(path));
    });
    form_->addRow(name);
    auto* replace = new QPushButton(tr("Replace…"), form_->parentWidget());
    replace->setObjectName(QStringLiteral("clipRelink"));
    replace->setAutoDefault(false);
    connect(replace, &QPushButton::clicked, this, [this, id = text(clip.find("id"))] { emit relinkRequested(id); });
    form_->addRow(replace);
  }
  section(tr("Playback"), "playback", true);
  const std::string layerId = state_.selectedLayerId.toStdString(), clipId = text(clip.find("id")).toStdString();
  const bool bpm = flag(clip.find("beatSync")), smpte = flag(clip.find("smpte"));
  // The playhead, while the clip plays; dragging it seeks.
  playhead_ = new QSlider(Qt::Horizontal, form_->parentWidget());
  playhead_->setObjectName(QStringLiteral("clipPlayhead"));
  playhead_->setRange(0, 10000);
  connect(playhead_, &QSlider::sliderMoved, this, [this, layerId](int position) { state_.seek(layerId, position / 10000.0); });
  form_->addRow(playhead_);
  auto* range = new InOutBar(form_->parentWidget());
  range->setObjectName(QStringLiteral("clipInOut"));
  updates_.push_back([range](const Value& o) { range->setRange(num(o.find("inPoint")), num(o.find("outPoint"), 1)); });
  connect(range, &InOutBar::changed, this, [this](double lo, double hi) { set("inPoint", lo); set("outPoint", hi); });
  form_->addRow(range);

  auto* mode = new QComboBox(form_->parentWidget());
  mode->setObjectName(QStringLiteral("clipTransport"));
  mode->addItem(tr("Timeline"), QStringLiteral("timeline"));
  mode->addItem(tr("BPM Sync"), QStringLiteral("bpm"));
  mode->addItem(tr("SMPTE timecode"), QStringLiteral("smpte"));
  mode->setCurrentIndex(smpte ? 2 : bpm ? 1 : 0);
  connect(mode, &QComboBox::activated, this, [this, mode] {
    const QString value = mode->currentData().toString();
    const Value* now = state_.ownerValue(path_);
    if (!now) return;
    if (value == QLatin1String("bpm") && !flag(now->find("beatSync"))) {
      // The length in beats, to the nearest power of two, as Resolume guesses it.
      const double beats = std::log2(std::max(0.01, playDuration(*now)) * num(state_.project().find("bpm"), 120) / 60);
      set("beats", std::pow(2, std::clamp(std::round(beats), -2.0, 10.0)));
    }
    if (flag(state_.ownerValue(path_)->find("smpte")) != (value == QLatin1String("smpte"))) set("smpte", value == QLatin1String("smpte"));
    set("beatSync", value == QLatin1String("bpm"));
  });
  row(tr("Transport"), mode);

  if (smpte) {
    // The timecode at which its first frame plays, and what happens after its end.
    auto* offset = new QLineEdit(form_->parentWidget());
    offset->setObjectName(QStringLiteral("smpteOffset"));
    offset->setToolTip(tr("The timecode of the clip's first frame, like 01:00:00:00"));
    updates_.push_back([this, offset](const Value& o) {
      if (!offset->hasFocus()) offset->setText(QString::fromStdString(logic::formatTimecode(logic::secondsToTimecode(num(o.find("smpteOffset")), timecodeFps, false))));
    });
    connect(offset, &QLineEdit::editingFinished, this, [this, offset] {
      const std::string written = offset->text().trimmed().toStdString();
      if (const auto parsed = logic::parseTimecode(written, timecodeFps, written.find(';') != std::string::npos)) {
        const double seconds = logic::timecodeToSeconds(*parsed);
        const Value* now = state_.ownerValue(path_);
        if (now && std::abs(num(now->find("smpteOffset")) - seconds) > 1e-6) set("smpteOffset", seconds);
      } else emit problem(tr("Use a timecode like 01:00:00:00."));
    });
    row(tr("Starts at"), offset);
    choice("smpteEnd", tr("After its end"), {{"hold", tr("Hold the last frame")}, {"loop", tr("Loop")}, {"stop", tr("Stop")}}, "hold");
  }
  auto* controls = new QWidget(form_->parentWidget());
  auto* line = new QHBoxLayout(controls);
  line->setContentsMargins(0, 0, 0, 0);
  for (const auto& [value, icon, tip] : {std::tuple{-1, QStringLiteral("◀"), tr("Play backward")}, {0, QStringLiteral("Ⅱ"), tr("Pause")}, {1, QStringLiteral("▶"), tr("Play forward")}}) {
    auto* button = new QToolButton(controls);
    button->setObjectName(QStringLiteral("clipDirection:%1").arg(value));
    button->setText(icon);
    button->setToolTip(tip);
    button->setCheckable(true);
    updates_.push_back([button, value = value](const Value& o) {
      const bool paused = flag(o.find("paused"));
      const QSignalBlocker block(button);
      button->setChecked(value == 0 ? paused : !paused && num(o.find("direction"), 1) == value);
    });
    connect(button, &QToolButton::clicked, this, [this, value = value] {
      const Value* now = state_.ownerValue(path_);
      if (!now) return;
      if (value == 0) { set("paused", !flag(now->find("paused"))); return; }
      set("direction", value);
      set("paused", false);
    });
    line->addWidget(button);
  }
  auto* restart = new QToolButton(controls);
  restart->setObjectName(QStringLiteral("clipRestart"));
  restart->setText(QStringLiteral("↻"));
  restart->setToolTip(tr("Back to the in point"));
  connect(restart, &QToolButton::clicked, this, [this, layerId] { state_.seek(layerId, 0); });
  line->addWidget(restart);
  line->addStretch(1);
  row(QString(), controls);

  auto* loop = new QComboBox(form_->parentWidget());
  loop->setObjectName(QStringLiteral("clipLoop"));
  for (const auto& [value, label] : {std::pair{"loop", tr("Loop")}, {"pingpong", tr("Ping pong")}, {"random", tr("Random")}, {"once-clear", tr("Play once and eject")}, {"once", tr("Play once and hold")}}) loop->addItem(label, QString::fromLatin1(value));
  updates_.push_back([loop](const Value& o) { const QSignalBlocker block(loop); loop->setCurrentIndex(std::max(0, loop->findData(flag(o.find("random")) ? QStringLiteral("random") : text(o.find("loop"))))); });
  connect(loop, &QComboBox::activated, this, [this, loop] {
    const std::string value = loop->currentData().toString().toStdString();
    const Value* now = state_.ownerValue(path_);
    if (now && flag(now->find("random"))) set("random", false);
    set("loop", value);
  });
  row(tr("Play mode"), loop);
  if (flag(clip.find("random")) || is(clip.find("loop"), "random"))
    for (const auto& [key, label, min] : {std::tuple{"randomInterval", tr("Jump every"), 0.01}, {"randomDistance", tr("Up to"), 0.0}}) {
      auto* box = new QDoubleSpinBox(form_->parentWidget());
      box->setObjectName(QStringLiteral("value:") + QLatin1String(key));
      box->setRange(min - 0.01, 86400);
      box->setSpecialValueText(tr("Automatic"));  // the lowest value stands for null
      box->setSuffix(bpm ? tr(" beats") : tr(" s"));
      box->setKeyboardTracking(false);
      const std::string name = key;
      updates_.push_back([box, name](const Value& o) { const QSignalBlocker block(box); box->setValue(num(o.find(name), box->minimum())); });
      connect(box, &QDoubleSpinBox::valueChanged, this, [this, box, name](double value) { set(name, value <= box->minimum() ? Value() : Value(value)); });
      row(label, box);
    }

  if (bpm) {
    auto* beats = new QWidget(form_->parentWidget());
    auto* beatLine = new QHBoxLayout(beats);
    beatLine->setContentsMargins(0, 0, 0, 0);
    auto* box = new QDoubleSpinBox(beats);
    box->setObjectName(QStringLiteral("value:beats"));
    box->setRange(0.03125, 4096);
    box->setDecimals(5);
    box->setKeyboardTracking(false);
    updates_.push_back([box](const Value& o) { const QSignalBlocker block(box); box->setValue(num(o.find("beats"), 16)); });
    connect(box, &QDoubleSpinBox::valueChanged, this, [this](double value) { set("beats", value); });
    beatLine->addWidget(box, 1);
    for (const auto& [label, factor] : {std::pair{QStringLiteral("÷2"), 0.5}, {QStringLiteral("×2"), 2.0}}) {
      auto* button = new QToolButton(beats);
      button->setText(label);
      connect(button, &QToolButton::clicked, this, [box, factor = factor] { box->setValue(box->value() * factor); });
      beatLine->addWidget(button);
    }
    row(tr("Beats"), beats);
    choice("bpmSpeed", tr("Speed"), {{0, QStringLiteral("0")}, {0.125, QStringLiteral("1/8")}, {0.25, QStringLiteral("1/4")}, {0.5, QStringLiteral("1/2")}, {1, QStringLiteral("1×")}, {2, QStringLiteral("2×")}, {4, QStringLiteral("4×")}, {8, QStringLiteral("8×")}, {16, QStringLiteral("16×")}}, 1);
  } else {
    number("speed", {}, 1, QStringLiteral("×"), 2);
    auto* length = new QDoubleSpinBox(form_->parentWidget());
    length->setObjectName(QStringLiteral("clipLength"));
    length->setRange(0.01, 86400);
    length->setDecimals(2);
    length->setSuffix(tr(" s"));
    length->setKeyboardTracking(false);
    length->setToolTip(tr("How long it lasts from in to out at speed 1"));
    updates_.push_back([length](const Value& o) { const QSignalBlocker block(length); length->setValue(playDuration(o)); });
    connect(length, &QDoubleSpinBox::valueChanged, this, [this](double seconds) {
      const Value* now = state_.ownerValue(path_);
      if (!now) return;
      if (generated(*now)) set("duration", seconds);
      else set("stretch", (num(now->find("outPoint"), 1) - num(now->find("inPoint"))) * num(now->find("duration"), 8) / seconds);
    });
    row(tr("Length"), length);
  }
  number("inPoint");
  number("outPoint");
  choice("beatLoop", tr("BeatLoopr"), {{0, tr("Off")}, {4, tr("4 beats")}, {2, tr("2 beats")}, {1, tr("1 beat")}, {0.5, tr("1/2 beat")}, {0.25, tr("1/4 beat")}}, 0);
  // Cue points: a click goes there, Shift+click sets one at the playhead.
  auto* cues = new QWidget(form_->parentWidget());
  auto* cueLine = new QHBoxLayout(cues);
  cueLine->setContentsMargins(0, 0, 0, 0);
  for (int index = 0; index < 6; ++index) {
    auto* button = new QToolButton(cues);
    button->setObjectName(QStringLiteral("cue:%1").arg(index + 1));
    button->setText(QString::number(index + 1));
    updates_.push_back([button, index](const Value& o) {
      const Value* list = o.find("cues");
      const Value* at = list && list->isArray() && index < static_cast<int>(list->asArray().size()) ? &list->asArray()[static_cast<std::size_t>(index)] : nullptr;
      const bool known = at && at->isNumber();
      button->setToolTip(known ? tr("Cue at %1% (Shift+click sets it here)").arg(at->asNumber() * 100, 0, 'f', 1) : tr("Shift+click sets a cue at the playhead"));
      QFont font = button->font();
      font.setBold(known);
      button->setFont(font);
    });
    connect(button, &QToolButton::clicked, this, [this, layerId, clipId, index] {
      if (QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier)) state_.setCue(layerId, clipId, index);
      else state_.cue(layerId, index);
    });
    cueLine->addWidget(button);
  }
  cueLine->addStretch(1);
  row(tr("Cues"), cues);
  timer_.start();
  updatePlayhead();
}

// The generator's own parameters; its colour is the clip's colour.
void PropertyPanel::clipSource(const Value& clip) {
  const Value* definition = logic::Registry::instance().definition(logic::Registry::Kind::Source, text(clip.find("source")).toStdString());
  const Value* params = definition ? definition->find("params") : nullptr;
  section(definition ? text(definition->find("name")) : tr("Generator"), "source", true);
  const auto colour = [this] {
    const Value param = Object{{"key", "color"}, {"label", tr("Color").toStdString()}, {"type", "color"}};
    const ParamControl control = makeParamControl(param, Value("#ff6a38"), form_->parentWidget(), [this](const Value& value) { set("color", value); });
    updates_.push_back([show = control.show](const Value& o) { if (const Value* value = o.find("color")) show(*value); });
    row(tr("Color"), control.widget);
  };
  bool hasColour = false;
  if (params && params->isArray())
    for (const Value& param : params->asArray()) {
      const std::string key = text(param.find("key")).toStdString(), type = text(param.find("type")).toStdString();
      if (key == "color" && type == "color") { colour(); hasColour = true; continue; }
      const std::string live = text(definition->find("kind")).toStdString();
      if (type == "text" && (live == "capture" || live == "screen" || live == "spout" || live == "ndi")) { row(text(param.find("label")), liveDevice(live, key)); continue; }
      const Value fallback = param.find("default") ? *param.find("default") : Value();
      const ParamControl control = makeParamControl(param, fallback, form_->parentWidget(), [this, key](const Value& value) { state_.setSourceParam(path_, key, value); });
      if (!control.widget) continue;
      updates_.push_back([show = control.show, key, fallback](const Value& o) {
        const Value* values = o.find("params");
        const Value* value = values && values->isObject() ? values->find(key) : nullptr;
        show(value ? *value : fallback);
      });
      QWidget* shown = control.widget;
      if (type == "float" || type == "int" || type == "bool" || type == "choice") {
        Object animated = param.asObject();
        animated["key"] = "source." + key;
        shown = new AnimatedRow(state_, control.widget, path_, animated, QStringLiteral("clip"), form_->parentWidget());
      }
      row(text(param.find("label")).isEmpty() ? QString::fromStdString(key) : text(param.find("label")), shown);
    }
  if (!hasColour) colour();
}

// What a live clip shows, chosen from what is there now (or typed).
QWidget* PropertyPanel::liveDevice(const std::string& kind, const std::string& key) {
  auto* holder = new QWidget(form_->parentWidget());
  auto* line = new QHBoxLayout(holder);
  line->setContentsMargins(0, 0, 0, 0);
  auto* box = new QComboBox(holder);
  box->setObjectName(QStringLiteral("liveDevice"));
  box->setMinimumContentsLength(10);
  box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  auto* find = new QToolButton(holder);
  find->setText(QStringLiteral("⟳"));
  find->setToolTip(tr("Look again"));
  line->addWidget(box, 1);
  line->addWidget(find);
  const auto chosen = [this, key] {
    const Value* clip = state_.ownerValue(path_);
    const Value* params = clip ? clip->find("params") : nullptr;
    return params && params->isObject() ? text(params->find(key)) : QString();
  };
  const auto show = [box, chosen, kind](const Value& found) {
    const QSignalBlocker block(box);
    const QString now = chosen();
    box->clear();
    if (kind != "ndi") box->addItem(kind == "capture" ? tr("First camera") : kind == "screen" ? tr("Main display") : tr("Active sender"), QString());
    const Value* list = found.isObject() ? found.find(kind == "capture" ? "cameras" : kind == "screen" ? "displays" : kind) : nullptr;
    if (list && list->isArray())
      for (const Value& item : list->asArray()) {
        if (item.isString()) box->addItem(text(&item), text(&item));
        else box->addItem(text(item.find(kind == "screen" ? "label" : "name")), text(item.find("id")));
      }
    if (box->findData(now) < 0) box->addItem(now.isEmpty() ? tr("Choose a source") : tr("%1 (not there now)").arg(now), now);
    box->setCurrentIndex(box->findData(now));
    const Value* problem = found.isObject() ? found.find("ndiError") : nullptr;
    box->setToolTip(kind == "ndi" ? text(problem) : QString());
  };
  show(Value());
  const auto look = [this, guard = QPointer<QComboBox>(box), show] { if (findLiveSources) findLiveSources([guard, show](const Value& found) { if (guard) show(found); }); };
  connect(find, &QToolButton::clicked, this, look);
  connect(box, &QComboBox::activated, this, [this, box, key] { state_.setSourceParam(path_, key, box->currentData().toString().toStdString()); });
  look();
  return holder;
}

void PropertyPanel::updatePlayhead() {
  if (!playhead_ || !playhead_->isVisible()) return;
  const Value* clip = state_.ownerValue(path_);
  const auto position = clip ? state_.clipPosition(state_.selectedLayerId.toStdString(), text(clip->find("id")).toStdString()) : std::nullopt;
  playhead_->setEnabled(position.has_value());
  if (!playhead_->isSliderDown()) playhead_->setValue(static_cast<int>(std::lround(position.value_or(0) * 10000)));
}

}  // namespace prism::ui
