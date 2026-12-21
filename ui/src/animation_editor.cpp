#include "animation_editor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "logic/animation.h"

namespace prism::ui {

std::function<std::optional<json::Value>(AnimationEditor&)> AnimationEditor::testHook;

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double number(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }
const double kBpmSpeeds[] = {0, 0.125, 0.25, 0.5, 1, 2, 4, 8, 16};
// FFT_BANDS of reference/animation.js.
const std::pair<double, double> kBands[] = {{0, 0.3}, {0.3, 0.7}, {0.7, 1}};
QString speedLabel(double value) { return value == 0 ? QStringLiteral("0") : value < 1 ? QStringLiteral("1/%1").arg(std::lround(1 / value)) : QStringLiteral("%1×").arg(value); }
QDoubleSpinBox* spin(QWidget* parent, double min, double max, int decimals, double step) {
  auto* box = new QDoubleSpinBox(parent);
  box->setRange(min, max);
  box->setDecimals(decimals);
  box->setSingleStep(step);
  return box;
}
}  // namespace

// ---------------------------------------------------------------- envelope

EnvelopeEditor::EnvelopeEditor(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("envelope"));
  setMinimumHeight(64);
  setToolTip(tr("Click to add a point, drag to move, right-click to delete"));
  setMouseTracking(false);
}

void EnvelopeEditor::setPoints(Points points) {
  for (auto& [x, y] : points) { x = std::clamp(x, 0.0, 1.0); y = std::clamp(y, 0.0, 1.0); }
  std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  if (points.size() > 64) points.resize(64);
  points_ = points.size() >= 2 ? points : Points{{0, 0}, {1, 1}};
  update();
  emit changed();
}

QPointF EnvelopeEditor::toWidget(const std::pair<double, double>& point) const {
  return {2 + point.first * (width() - 4), 2 + (1 - point.second) * (height() - 4)};
}

std::pair<double, double> EnvelopeEditor::fromWidget(const QPointF& at) const {
  return {std::clamp((at.x() - 2) / std::max(1, width() - 4), 0.0, 1.0), std::clamp(1 - (at.y() - 2) / std::max(1, height() - 4), 0.0, 1.0)};
}

int EnvelopeEditor::nearest(const QPointF& at) const {
  for (std::size_t i = 0; i < points_.size(); ++i)
    if (QLineF(toWidget(points_[i]), at).length() < 8) return static_cast<int>(i);
  return -1;
}

void EnvelopeEditor::mousePressEvent(QMouseEvent* event) {
  const int index = nearest(event->position());
  if (event->button() == Qt::RightButton) {
    if (index >= 0 && points_.size() > 2) {
      points_.erase(points_.begin() + index);
      update();
      emit changed();
    }
    return;
  }
  if (index >= 0) { dragging_ = index; return; }
  if (points_.size() >= 64) return;
  const auto point = fromWidget(event->position());
  points_.push_back(point);
  std::stable_sort(points_.begin(), points_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  dragging_ = static_cast<int>(std::find(points_.begin(), points_.end(), point) - points_.begin());
  update();
  emit changed();
}

void EnvelopeEditor::mouseMoveEvent(QMouseEvent* event) {
  if (dragging_ < 0 || dragging_ >= static_cast<int>(points_.size())) return;
  auto point = fromWidget(event->position());
  // Between its neighbours, as bindEnvelope keeps it.
  const double lo = dragging_ > 0 ? points_[dragging_ - 1].first : 0, hi = dragging_ + 1 < static_cast<int>(points_.size()) ? points_[dragging_ + 1].first : 1;
  point.first = std::clamp(point.first, lo, hi);
  points_[dragging_] = point;
  update();
  emit changed();
}

void EnvelopeEditor::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.fillRect(rect(), palette().base());
  painter.setPen(QPen(palette().mid().color(), 1));
  painter.drawRect(rect().adjusted(0, 0, -1, -1));
  QPainterPath path;
  for (std::size_t i = 0; i < points_.size(); ++i) {
    const QPointF at = toWidget(points_[i]);
    if (i == 0) path.moveTo(at);
    else if (stepped_) { path.lineTo(at.x(), toWidget(points_[i - 1]).y()); path.lineTo(at); }
    else path.lineTo(at);
  }
  painter.setPen(QPen(palette().highlight().color(), 2));
  painter.drawPath(path);
  painter.setBrush(palette().highlight());
  for (const auto& point : points_) painter.drawEllipse(toWidget(point), 3.5, 3.5);
  if (playhead_ >= 0) painter.fillRect(QRectF(toWidget({playhead_, 0}).x() - 1, 0, 2, height()), palette().text());
}

// ---------------------------------------------------------------- preview

void CurvePreview::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.fillRect(rect(), palette().base());
  painter.setPen(QPen(palette().mid().color(), 1));
  painter.drawRect(rect().adjusted(0, 0, -1, -1));
  if (!animation_.isObject()) return;
  const double in = number(animation_.find("inPoint"), 0), out = number(animation_.find("outPoint"), 1);
  // The window between the in and out points.
  painter.fillRect(QRectF(in * width(), 0, (out - in) * width(), height()), palette().alternateBase());
  QPainterPath path;
  const int steps = std::max(2, width() - 4);
  for (int i = 0; i <= steps; ++i) {
    const double phase = static_cast<double>(i) / steps;
    const double y = std::clamp(logic::shapeValue(animation_, phase, 0), 0.0, 1.0);
    const QPointF at(2 + phase * (width() - 4), 2 + (1 - y) * (height() - 4));
    if (i == 0) path.moveTo(at); else path.lineTo(at);
  }
  painter.setPen(QPen(palette().highlight().color(), 2));
  painter.drawPath(path);
  if (playhead_ >= 0) painter.fillRect(QRectF(2 + playhead_ * (width() - 4) - 1, 0, 2, height()), palette().text());
}

// ---------------------------------------------------------------- editor

QString AnimationEditor::panelFor(const std::string& ownerPath) {
  if (ownerPath.find("/clips/") != std::string::npos) return QStringLiteral("clip");
  if (ownerPath.rfind("layers/", 0) == 0) return QStringLiteral("layer");
  if (ownerPath.rfind("groups/", 0) == 0) return QStringLiteral("group");
  return QStringLiteral("composition");
}

AnimationEditor::AnimationEditor(const json::Value& param, const json::Value* current, QWidget* parent, const QString& panel) : QDialog(parent), param_(param) {
  setObjectName(QStringLiteral("animationEditor"));
  setWindowTitle(tr("Animate %1").arg(text(param.find("label")).isEmpty() ? text(param.find("key")) : text(param.find("label"))));
  auto* layout = new QVBoxLayout(this);
  auto* head = new QFormLayout;
  layout->addLayout(head);
  mode_ = new QComboBox(this);
  mode_->addItem(tr("Timeline"), QStringLiteral("timeline"));
  mode_->addItem(tr("BPM Sync"), QStringLiteral("bpm"));
  if (panel == QLatin1String("clip")) mode_->addItem(tr("Clip Position"), QStringLiteral("clip"));
  mode_->addItem(tr("Audio Analysis"), QStringLiteral("fft"));
  mode_->addItem(tr("Dashboard"), QStringLiteral("dashboard"));
  head->addRow(tr("Mode"), mode_);
  shape_ = new QComboBox(this);
  for (auto [value, label] : {std::pair{"ramp", tr("Ramp")}, {"sine", tr("Sine")}, {"triangle", tr("Triangle")}, {"square", tr("Square")}, {"random", tr("Random")}, {"envelope", tr("Envelope")}})
    shape_->addItem(label, QString::fromLatin1(value));
  head->addRow(tr("Curve"), shape_);
  envelope_ = new EnvelopeEditor(this);
  head->addRow(QString(), envelope_);
  stepped_ = new QCheckBox(tr("Stepped"), this);
  invert_ = new QCheckBox(tr("Invert"), this);
  auto* flags = new QHBoxLayout;
  flags->addWidget(stepped_);
  flags->addWidget(invert_);
  flags->addStretch(1);
  head->addRow(QString(), flags);
  preview_ = new CurvePreview(this);
  preview_->setObjectName(QStringLiteral("curvePreview"));
  head->addRow(tr("Preview"), preview_);

  // Transport: direction, play mode, duration or beats, speed, in/out, phase.
  transport_ = new QWidget(this);
  auto* transport = new QFormLayout(transport_);
  transport->setContentsMargins(0, 0, 0, 0);
  direction_ = new QComboBox(transport_);
  direction_->addItem(tr("Forward"), 1);
  direction_->addItem(tr("Backward"), -1);
  direction_->addItem(tr("Paused"), 0);
  transport->addRow(tr("Direction"), direction_);
  loop_ = new QComboBox(transport_);
  for (auto [value, label] : {std::pair{"pingpong", tr("Bounce")}, {"loop", tr("Loop")}, {"once", tr("Play once")}, {"random", tr("Random")}})
    loop_->addItem(label, QString::fromLatin1(value));
  transport->addRow(tr("Play mode"), loop_);
  lengthRow_ = new QWidget(transport_);
  auto* lengthLayout = new QHBoxLayout(lengthRow_);
  lengthLayout->setContentsMargins(0, 0, 0, 0);
  length_ = spin(lengthRow_, 0.01, 86400, 3, 0.25);
  lengthLabel_ = new QLabel(lengthRow_);
  lengthLayout->addWidget(length_, 1);
  lengthLayout->addWidget(lengthLabel_);
  for (auto [label, factor] : {std::pair{QStringLiteral("÷2"), 0.5}, {QStringLiteral("×2"), 2.0}}) {
    auto* button = new QPushButton(label, lengthRow_);
    button->setMaximumWidth(36);
    connect(button, &QPushButton::clicked, this, [this, factor] { length_->setValue(length_->value() * factor); });
    lengthLayout->addWidget(button);
  }
  transport->addRow(tr("Length"), lengthRow_);
  speed_ = spin(transport_, 0, 16, 2, 0.05);
  bpmSpeed_ = new QComboBox(transport_);
  for (double value : kBpmSpeeds) bpmSpeed_->addItem(speedLabel(value), value);
  auto* speedRow = new QHBoxLayout;
  speedRow->addWidget(speed_, 1);
  speedRow->addWidget(bpmSpeed_, 1);
  transport->addRow(tr("Speed"), speedRow);
  in_ = spin(transport_, 0, 0.999, 3, 0.01);
  out_ = spin(transport_, 0.001, 1, 3, 0.01);
  auto* inOut = new QHBoxLayout;
  inOut->addWidget(in_);
  inOut->addWidget(new QLabel(QStringLiteral("–"), transport_));
  inOut->addWidget(out_);
  transport->addRow(tr("In / out"), inOut);
  phase_ = spin(transport_, 0, 1, 3, 0.05);
  transport->addRow(tr("Phase"), phase_);
  layout->addWidget(transport_);

  // Audio Analysis: source, band, response, gain and fall.
  fft_ = new QWidget(this);
  auto* fft = new QFormLayout(fft_);
  fft->setContentsMargins(0, 0, 0, 0);
  fftSource_ = new QComboBox(fft_);
  fftSource_->addItem(tr("External FFT"), QStringLiteral("external"));
  fftSource_->addItem(tr("Composition FFT"), QStringLiteral("composition"));
  if (panel == QLatin1String("group")) fftSource_->addItem(tr("Group FFT"), QStringLiteral("group"));
  if (panel == QLatin1String("layer") || panel == QLatin1String("clip")) fftSource_->addItem(tr("Layer FFT"), QStringLiteral("layer"));
  if (panel == QLatin1String("clip")) fftSource_->addItem(tr("Clip FFT"), QStringLiteral("clip"));
  fft->addRow(tr("Source"), fftSource_);
  fftBand_ = new QComboBox(fft_);
  fftBand_->addItem(tr("Low"), 0);
  fftBand_->addItem(tr("Middle"), 1);
  fftBand_->addItem(tr("High"), 2);
  fftBand_->addItem(tr("Custom"), -1);
  fft->addRow(tr("Band"), fftBand_);
  fftResponse_ = new QComboBox(fft_);
  for (auto [value, label] : {std::pair{"up", tr("Low to high")}, {"down", tr("High to low")}, {"speed+", tr("Audio drives speed forward")}, {"speed-", tr("Audio drives speed backward")}})
    fftResponse_->addItem(label, QString::fromLatin1(value));
  fft->addRow(tr("Response"), fftResponse_);
  fftGain_ = spin(fft_, 0, 16, 2, 0.05);
  fft->addRow(tr("Gain"), fftGain_);
  fftFall_ = spin(fft_, 0, 1, 2, 0.01);
  fft->addRow(tr("Fall"), fftFall_);
  auto* audioNote = new QLabel(tr("Follows what the engine plays, so Audio output must be on (Preferences)."), fft_);
  audioNote->setWordWrap(true);
  fft->addRow(audioNote);
  layout->addWidget(fft_);

  dashboard_ = new QWidget(this);
  auto* dashboard = new QFormLayout(dashboard_);
  dashboard->setContentsMargins(0, 0, 0, 0);
  dial_ = new QSpinBox(dashboard_);
  dial_->setRange(1, 8);
  dial_->setPrefix(tr("Dial "));
  dashboard->addRow(tr("Dashboard"), dial_);
  layout->addWidget(dashboard_);

  auto* range = new QFormLayout;
  const double low = number(param.find("min"), 0), high = number(param.find("max"), 1);
  min_ = spin(this, low, high, 3, (high - low) / 100);
  max_ = spin(this, low, high, 3, (high - low) / 100);
  range->addRow(tr("From"), min_);
  range->addRow(tr("To"), max_);
  layout->addLayout(range);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  QPushButton* remove = buttons->addButton(tr("Remove animation"), QDialogButtonBox::DestructiveRole);
  remove->setEnabled(current != nullptr);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(remove, &QPushButton::clicked, this, [this] { removed_ = true; accept(); });
  layout->addWidget(buttons);

  // Fields from the current animation, or the defaults createAnimation gives.
  const json::Value timeline("timeline");
  base_ = current ? *current : logic::createAnimation(&timeline, &param);
  const json::Value& start = base_;
  const auto select = [](QComboBox* box, const QVariant& value) { box->setCurrentIndex(std::max(0, box->findData(value))); };
  select(mode_, text(start.find("mode")));
  select(shape_, text(start.find("shape")));
  select(loop_, text(start.find("loop")));
  select(direction_, static_cast<int>(number(start.find("direction"), 1)));
  const bool bpm = text(start.find("mode")) == QLatin1String("bpm");
  length_->setValue(bpm ? number(start.find("beats"), 4) : number(start.find("duration"), 4));
  const double speed = number(start.find("speed"), 1);
  speed_->setValue(speed);
  const auto nearestSpeed = std::min_element(std::begin(kBpmSpeeds), std::end(kBpmSpeeds), [&](double a, double b) { return std::abs(a - speed) < std::abs(b - speed); });
  select(bpmSpeed_, *nearestSpeed);
  in_->setValue(number(start.find("inPoint"), 0));
  out_->setValue(number(start.find("outPoint"), 1));
  phase_->setValue(number(start.find("phase"), 0));
  min_->setValue(number(start.find("min"), low));
  max_->setValue(number(start.find("max"), high));
  invert_->setChecked(flag(start.find("invert")));
  stepped_->setChecked(flag(start.find("stepped")));
  EnvelopeEditor::Points points;
  if (const json::Value* list = start.find("points"); list && list->isArray())
    for (const json::Value& point : list->asArray())
      if (point.isArray() && point.asArray().size() == 2) points.push_back({number(&point.asArray()[0], 0), number(&point.asArray()[1], 0)});
  envelope_->setPoints(points);
  envelope_->setStepped(stepped_->isChecked());
  const json::Value* fftValue = start.find("fft");
  const json::Value none;
  const json::Value& fftSettings = fftValue ? *fftValue : none;
  select(fftSource_, text(fftSettings.find("source")).isEmpty() ? QStringLiteral("composition") : text(fftSettings.find("source")));
  const double lo = number(fftSettings.find("lo"), 0), hi = number(fftSettings.find("hi"), 0.3);
  int band = -1;
  for (int i = 0; i < 3; ++i) if (std::abs(kBands[i].first - lo) < 1e-3 && std::abs(kBands[i].second - hi) < 1e-3) band = i;
  select(fftBand_, band);
  select(fftResponse_, text(fftSettings.find("response")).isEmpty() ? QStringLiteral("up") : text(fftSettings.find("response")));
  fftGain_->setValue(number(fftSettings.find("gain"), 1));
  fftFall_->setValue(number(fftSettings.find("fall"), 0.5));
  dial_->setValue(static_cast<int>(number(start.find("dial"), 0)) + 1);

  // Anything that changes the curve redraws the preview.
  const auto changed = [this] { updateVisibility(); preview_->setAnimation(animation()); };
  for (QComboBox* box : {mode_, shape_, loop_, direction_, bpmSpeed_, fftSource_, fftBand_, fftResponse_}) connect(box, &QComboBox::currentIndexChanged, this, changed);
  for (QDoubleSpinBox* box : {length_, min_, max_, in_, out_, speed_, phase_, fftGain_, fftFall_}) connect(box, &QDoubleSpinBox::valueChanged, this, changed);
  connect(dial_, &QSpinBox::valueChanged, this, changed);
  for (QCheckBox* box : {invert_, stepped_}) connect(box, &QCheckBox::toggled, this, changed);
  connect(stepped_, &QCheckBox::toggled, envelope_, &EnvelopeEditor::setStepped);
  connect(envelope_, &EnvelopeEditor::changed, this, changed);
  // Keep in < out.
  connect(in_, &QDoubleSpinBox::valueChanged, this, [this](double value) { if (out_->value() <= value) out_->setValue(std::min(1.0, value + 0.001)); });
  connect(out_, &QDoubleSpinBox::valueChanged, this, [this](double value) { if (in_->value() >= value) in_->setValue(std::max(0.0, value - 0.001)); });
  changed();
}

void AnimationEditor::updateVisibility() {
  const QString mode = mode_->currentData().toString(), response = fftResponse_->currentData().toString();
  const bool bpm = mode == QLatin1String("bpm"), fft = mode == QLatin1String("fft"), dashboard = mode == QLatin1String("dashboard");
  const bool speedDriven = fft && (response == QLatin1String("speed+") || response == QLatin1String("speed-"));
  // The curve does not apply to Dashboard and the level responses of Audio Analysis.
  const bool curve = !dashboard && (!fft || speedDriven);
  shape_->setEnabled(curve);
  envelope_->setVisible(curve && shape_->currentData().toString() == QLatin1String("envelope"));
  preview_->setVisible(curve);
  transport_->setVisible(mode == QLatin1String("timeline") || bpm);
  fft_->setVisible(fft);
  dashboard_->setVisible(dashboard);
  lengthLabel_->setText(bpm ? tr("beats") : tr("s"));
  speed_->setVisible(!bpm);
  bpmSpeed_->setVisible(bpm);
}

json::Value AnimationEditor::animation() const {
  const QString mode = mode_->currentData().toString();
  json::Object out = base_.isObject() ? base_.asObject() : json::Object{};
  const json::Value modeValue(mode.toStdString());
  for (const auto& [key, value] : logic::createAnimation(&modeValue, &param_).asObject())
    if (!out.count(key)) out[key] = value;
  out["mode"] = mode.toStdString();
  out["shape"] = shape_->currentData().toString().toStdString();
  out["loop"] = loop_->currentData().toString().toStdString();
  out["direction"] = direction_->currentData().toInt();
  const bool bpm = mode == QLatin1String("bpm");
  out[bpm ? "beats" : "duration"] = length_->value();
  out["speed"] = bpm ? bpmSpeed_->currentData().toDouble() : speed_->value();
  out["inPoint"] = in_->value();
  out["outPoint"] = out_->value();
  out["phase"] = phase_->value();
  out["min"] = min_->value();
  out["max"] = max_->value();
  out["invert"] = invert_->isChecked();
  out["stepped"] = stepped_->isChecked();
  json::Array points;
  for (const auto& [x, y] : envelope_->points()) points.push_back(json::Array{x, y});
  out["points"] = points;
  json::Object fft = out.count("fft") && out["fft"].isObject() ? out["fft"].asObject() : json::Object{};
  fft["source"] = fftSource_->currentData().toString().toStdString();
  const int band = fftBand_->currentData().toInt();
  if (band >= 0) { fft["lo"] = kBands[band].first; fft["hi"] = kBands[band].second; }
  fft["response"] = fftResponse_->currentData().toString().toStdString();
  fft["gain"] = fftGain_->value();
  fft["fall"] = fftFall_->value();
  out["fft"] = fft;
  out["dial"] = dial_->value() - 1;
  return out;
}

std::optional<json::Value> AnimationEditor::edit(QWidget* parent, const json::Value& param, const json::Value* current, const QString& panel) {
  AnimationEditor editor(param, current, parent, panel);
  if (testHook) return testHook(editor);
  if (editor.exec() != QDialog::Accepted) return std::nullopt;
  if (editor.removed_) return json::Value();
  return editor.animation();
}

}  // namespace prism::ui
