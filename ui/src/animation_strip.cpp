#include "animation_strip.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "animation_editor.h"
#include "project_state.h"

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
double number(const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; }
bool flag(const json::Value* v) { return v && v->isBool() && v->asBool(); }
bool is(const QString& value, const char* name) { return value == QLatin1String(name); }
const double kBpmSpeeds[] = {0, 0.125, 0.25, 0.5, 1, 2, 4, 8, 16};
const std::pair<double, double> kBands[] = {{0, 0.3}, {0.3, 0.7}, {0.7, 1}};  // FFT_BANDS
QString speedLabel(double value) { return value == 0 ? QStringLiteral("0") : value < 1 ? QStringLiteral("1/%1").arg(std::lround(1 / value)) : QStringLiteral("%1×").arg(value); }
QString fftLabel(const QString& source) {
  if (is(source, "external")) return AnimationStrip::tr("External FFT");
  if (is(source, "group")) return AnimationStrip::tr("Group FFT");
  if (is(source, "layer")) return AnimationStrip::tr("Layer FFT");
  if (is(source, "clip")) return AnimationStrip::tr("Clip FFT");
  return AnimationStrip::tr("Composition FFT");
}
}  // namespace

// A plain horizontal meter.
class LevelBar : public QWidget {
 public:
  explicit LevelBar(QWidget* parent) : QWidget(parent) { setMinimumSize(60, 10); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
  void setLevel(double level) { if (level != level_) { level_ = level; update(); } }
  QSize sizeHint() const override { return {80, 10}; }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.fillRect(rect(), palette().base());
    painter.fillRect(QRectF(0, 0, std::clamp(level_, 0.0, 1.0) * width(), height()), palette().highlight());
  }

 private:
  double level_ = 0;
};

// ---------------------------------------------------------------- in/out bar

InOutBar::InOutBar(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("inOutBar"));
  setFixedHeight(14);
  setToolTip(tr("Drag the ends to set in and out points; Shift-drag to move the range"));
}

void InOutBar::setRange(double lo, double hi) {
  lo_ = lo;
  hi_ = hi;
  update();
}

void InOutBar::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.fillRect(rect(), palette().base());
  const QRectF band(lo_ * width(), 2, (hi_ - lo_) * width(), height() - 4);
  QColor fill = palette().highlight().color();
  fill.setAlpha(90);
  painter.fillRect(band, fill);
  painter.fillRect(QRectF(band.left(), 0, 4, height()), palette().highlight());
  painter.fillRect(QRectF(band.right() - 4, 0, 4, height()), palette().highlight());
}

void InOutBar::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) return;
  start_ = std::clamp(event->position().x() / std::max(1, width()), 0.0, 1.0);
  startLo_ = lo_;
  startHi_ = hi_;
  drag_ = event->modifiers().testFlag(Qt::ShiftModifier) ? 'r' : std::abs(start_ - lo_) < std::abs(start_ - hi_) ? 'i' : 'o';
  if (drag_ != 'r') drag(start_);
}

void InOutBar::mouseMoveEvent(QMouseEvent* event) {
  if (drag_) drag(std::clamp(event->position().x() / std::max(1, width()), 0.0, 1.0));
}

void InOutBar::drag(double x) {
  if (drag_ == 'r') {
    const double size = startHi_ - startLo_;
    lo_ = std::clamp(startLo_ + x - start_, 0.0, 1 - size);
    hi_ = lo_ + size;
  } else if (drag_ == 'i') lo_ = std::max(0.0, std::min(x, hi_ - 0.001));
  else hi_ = std::min(1.0, std::max(x, lo_ + 0.001));
  update();
  emit changed(lo_, hi_);
}

// ---------------------------------------------------------------- spectrum

SpectrumView::SpectrumView(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("spectrum"));
  setMinimumHeight(48);
  setToolTip(tr("Drag to choose the frequency range"));
}

void SpectrumView::setRange(double lo, double hi) {
  lo_ = lo;
  hi_ = hi;
  update();
}

void SpectrumView::setSpectrum(const std::vector<double>* bands, double level) {
  if (bands) bands_ = *bands; else bands_.clear();
  level_ = level;
  update();
}

void SpectrumView::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.fillRect(rect(), palette().base());
  QColor range = palette().highlight().color();
  range.setAlpha(40);
  painter.fillRect(QRectF(lo_ * width(), 0, (hi_ - lo_) * width(), height()), range);
  if (bands_.empty()) {
    painter.setPen(palette().placeholderText().color());
    painter.drawText(rect().adjusted(8, 0, 0, 0), Qt::AlignVCenter, tr("No audio on this input"));
  }
  const double bar = bands_.empty() ? 0 : static_cast<double>(width()) / static_cast<double>(bands_.size());
  for (std::size_t i = 0; i < bands_.size(); ++i) {
    const double at = static_cast<double>(i) / static_cast<double>(bands_.size()), h = std::clamp(bands_[i], 0.0, 1.0) * height();
    painter.fillRect(QRectF(static_cast<double>(i) * bar, height() - h, std::max(1.0, bar - 1), h), at >= lo_ && at < hi_ ? palette().highlight() : palette().mid());
  }
  painter.fillRect(QRectF(0, height() - 3, std::clamp(level_, 0.0, 1.0) * width(), 3), palette().text());
}

void SpectrumView::mousePressEvent(QMouseEvent* event) {
  start_ = std::clamp(event->position().x() / std::max(1, width()), 0.0, 1.0);
}

void SpectrumView::mouseMoveEvent(QMouseEvent* event) {
  if (!(event->buttons() & Qt::LeftButton)) return;
  const double x = std::clamp(event->position().x() / std::max(1, width()), 0.0, 1.0);
  const double lo = std::min(start_, x), hi = std::max(start_, x);
  if (hi - lo < 0.01) return;
  setRange(lo, hi);
  emit rangeChanged(lo, hi);
}

// ---------------------------------------------------------------- strip

AnimationStrip::AnimationStrip(ProjectState& state, QWidget* parent) : QWidget(parent), state_(state) {
  setObjectName(QStringLiteral("animationStrip"));
  layout_ = new QVBoxLayout(this);
  layout_->setContentsMargins(0, 2, 0, 6);
  timer_.setInterval(33);
  connect(&timer_, &QTimer::timeout, this, &AnimationStrip::updateLive);
  connect(&state_, &ProjectState::edited, this, &AnimationStrip::refresh);
  hide();
}

const json::Value* AnimationStrip::current() const { return key_.empty() ? nullptr : state_.animation(owner_, key_); }

void AnimationStrip::setTarget(const std::string& owner, const std::string& key, const json::Value& param, const QString& panel) {
  if (owner != owner_ || key != key_) shown_.clear();
  owner_ = owner;
  key_ = key;
  param_ = param;
  panel_ = panel;
  refresh();
}

void AnimationStrip::refresh() {
  const json::Value* animation = current();
  const std::string now = animation ? json::serialize(*animation) : std::string();
  if (now == shown_) return;
  const bool was = !shown_.empty();
  shown_ = now;
  rebuild();
  setVisible(animation != nullptr);
  if (was != (animation != nullptr)) emit animatedChanged(animation != nullptr);
}

void AnimationStrip::edit() {
  const auto result = AnimationEditor::edit(this, param_, current(), panel_);
  if (result) state_.setAnimation(owner_, key_, *result);
  emit animatedChanged(current() != nullptr);
}

// An edit here keeps the widgets being used (unless the strip needs other
// ones) and the animation's position.
void AnimationStrip::change(const std::function<void(json::Object&)>& apply, bool structure) {
  const json::Value* animation = current();
  if (!animation || !animation->isObject()) return;
  json::Object next = animation->asObject();
  apply(next);
  const json::Value value(next);
  if (!structure) shown_ = json::serialize(value);
  state_.setAnimation(owner_, key_, value, false);
  if (curve_) curve_->setAnimation(value);
}

void AnimationStrip::changeFft(const std::function<void(json::Object&)>& apply, bool structure) {
  change([&](json::Object& animation) {
    json::Object fft = animation.count("fft") && animation["fft"].isObject() ? animation["fft"].asObject() : json::Object{};
    apply(fft);
    animation["fft"] = fft;
  }, structure);
}

void AnimationStrip::rebuild() {
  // The old body may hold the widget whose signal is running.
  if (body_) { layout_->removeWidget(body_); body_->hide(); body_->deleteLater(); }
  body_ = nullptr;
  curve_ = nullptr;
  envelope_ = nullptr;
  spectrum_ = nullptr;
  meter_ = nullptr;
  const json::Value* animation = current();
  mode_ = animation ? text(animation->find("mode")) : QString();
  if (!animation) return;
  body_ = new QWidget(this);
  layout_->addWidget(body_);
  auto* layout = new QVBoxLayout(body_);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(3);
  const json::Value* fft = animation->find("fft");
  const QString shape = text(animation->find("shape")), response = fft ? text(fft->find("response")) : QString();
  const bool bpm = is(mode_, "bpm"), transport = bpm || is(mode_, "timeline"), audio = is(mode_, "fft");
  const bool drivesSpeed = audio && response.startsWith(QLatin1String("speed"));
  const auto row = [&] {
    auto* line = new QHBoxLayout;
    line->setSpacing(3);
    layout->addLayout(line);
    return line;
  };
  const auto combo = [&](const char* name, const QString& tip) {
    auto* box = new QComboBox(body_);
    box->setObjectName(QString::fromLatin1(name));
    box->setToolTip(tip);
    return box;
  };

  // The mode, the curve and the way to everything else.
  auto* head = row();
  head->addWidget(new QLabel(is(mode_, "bpm") ? tr("BPM Sync") : is(mode_, "clip") ? tr("Clip Position") : is(mode_, "dashboard") ? tr("Dashboard")
                             : audio ? fftLabel(fft ? text(fft->find("source")) : QString()) : tr("Timeline"), body_));
  if (!is(mode_, "dashboard") && (!audio || drivesSpeed)) {
    auto* curves = combo("stripShape", tr("Curve"));
    for (auto [value, label] : {std::pair{"ramp", tr("Ramp")}, {"sine", tr("Sine")}, {"triangle", tr("Triangle")}, {"square", tr("Square")}, {"random", tr("Random")}, {"envelope", tr("Envelope")}})
      curves->addItem(label, QString::fromLatin1(value));
    curves->setCurrentIndex(std::max(0, curves->findData(shape)));
    connect(curves, &QComboBox::activated, this, [this, curves] { change([&](json::Object& a) { a["shape"] = curves->currentData().toString().toStdString(); }, true); });
    head->addWidget(curves);
  }
  head->addStretch(1);

  if (transport) {
    auto* controls = row();
    auto* group = new QButtonGroup(body_);
    for (auto [value, icon, tip] : {std::tuple{-1, QStringLiteral("◀"), tr("Backward")}, {0, QStringLiteral("Ⅱ"), tr("Pause")}, {1, QStringLiteral("▶"), tr("Forward")}}) {
      auto* button = new QToolButton(body_);
      button->setObjectName(QStringLiteral("stripDirection:%1").arg(value));
      button->setText(icon);
      button->setToolTip(tip);
      button->setCheckable(true);
      button->setChecked(static_cast<int>(number(animation->find("direction"), 1)) == value);
      group->addButton(button);
      connect(button, &QToolButton::clicked, this, [this, value = value] { change([&](json::Object& a) { a["direction"] = value; }); });
      controls->addWidget(button);
    }
    auto* loops = combo("stripLoop", tr("Play mode"));
    for (auto [value, label] : {std::pair{"pingpong", tr("Bounce")}, {"loop", tr("Loop")}, {"once", tr("Play once")}, {"random", tr("Random")}}) loops->addItem(label, QString::fromLatin1(value));
    loops->setCurrentIndex(std::max(0, loops->findData(text(animation->find("loop")))));
    connect(loops, &QComboBox::activated, this, [this, loops] { change([&](json::Object& a) { a["loop"] = loops->currentData().toString().toStdString(); }); });
    controls->addWidget(loops, 1);
    auto* length = new QDoubleSpinBox(body_);
    length->setObjectName(QStringLiteral("stripLength"));
    length->setRange(bpm ? 0.03125 : 0.01, bpm ? 4096 : 86400);
    length->setDecimals(bpm ? 5 : 3);
    length->setSingleStep(bpm ? 1 : 0.25);
    length->setSuffix(bpm ? tr(" beats") : tr(" s"));
    length->setKeyboardTracking(false);
    length->setValue(number(animation->find(bpm ? "beats" : "duration"), 4));
    connect(length, &QDoubleSpinBox::valueChanged, this, [this, bpm](double value) { change([&](json::Object& a) { a[bpm ? "beats" : "duration"] = value; }); });
    controls->addWidget(length, 1);
    if (bpm)
      for (auto [label, factor] : {std::pair{QStringLiteral("÷2"), 0.5}, {QStringLiteral("×2"), 2.0}}) {
        auto* button = new QToolButton(body_);
        button->setObjectName(factor < 1 ? QStringLiteral("stripHalf") : QStringLiteral("stripDouble"));
        button->setText(label);
        connect(button, &QToolButton::clicked, this, [length, factor = factor] { length->setValue(length->value() * factor); });
        controls->addWidget(button);
      }
  }

  // The live view.
  if (transport && is(shape, "envelope")) {
    envelope_ = new EnvelopeEditor(body_);
    EnvelopeEditor::Points points;
    if (const json::Value* list = animation->find("points"); list && list->isArray())
      for (const json::Value& point : list->asArray())
        if (point.isArray() && point.asArray().size() == 2) points.push_back({number(&point.asArray()[0], 0), number(&point.asArray()[1], 0)});
    envelope_->setStepped(flag(animation->find("stepped")));
    envelope_->setPoints(points);
    connect(envelope_, &EnvelopeEditor::changed, this, [this, editor = envelope_] {
      change([&](json::Object& a) {
        json::Array list;
        for (const auto& [x, y] : editor->points()) list.push_back(json::Array{x, y});
        a["points"] = list;
      });
    });
    layout->addWidget(envelope_);
  } else if (transport || is(mode_, "clip") || drivesSpeed) {
    curve_ = new CurvePreview(body_);
    curve_->setObjectName(QStringLiteral("stripCurve"));
    curve_->setAnimation(*animation);
    layout->addWidget(curve_);
  }
  if (transport) {
    auto* bar = new InOutBar(body_);
    bar->setRange(number(animation->find("inPoint"), 0), number(animation->find("outPoint"), 1));
    connect(bar, &InOutBar::changed, this, [this](double lo, double hi) { change([&](json::Object& a) { a["inPoint"] = lo; a["outPoint"] = hi; }); });
    layout->addWidget(bar);
    auto* speeds = row();
    speeds->addWidget(new QLabel(tr("Speed"), body_));
    const double speed = number(animation->find("speed"), 1);
    if (bpm) {
      auto* steps = combo("stripSpeed", tr("Speed"));
      for (double value : kBpmSpeeds) steps->addItem(speedLabel(value), value);
      const auto nearest = std::min_element(std::begin(kBpmSpeeds), std::end(kBpmSpeeds), [&](double a, double b) { return std::abs(a - speed) < std::abs(b - speed); });
      steps->setCurrentIndex(static_cast<int>(nearest - std::begin(kBpmSpeeds)));
      connect(steps, &QComboBox::activated, this, [this, steps] { change([&](json::Object& a) { a["speed"] = steps->currentData().toDouble(); }); });
      speeds->addWidget(steps, 1);
    } else {
      auto* slider = new QSlider(Qt::Horizontal, body_);
      slider->setObjectName(QStringLiteral("stripSpeed"));
      slider->setRange(0, 400);
      slider->setValue(static_cast<int>(std::lround(speed * 100)));
      auto* value = new QLabel(QString::number(speed, 'f', 2), body_);
      connect(slider, &QSlider::valueChanged, this, [this, value](int position) {
        value->setText(QString::number(position / 100.0, 'f', 2));
        change([&](json::Object& a) { a["speed"] = position / 100.0; });
      });
      speeds->addWidget(slider, 1);
      speeds->addWidget(value);
    }
  }
  if (is(mode_, "dashboard")) {
    auto* line = row();
    auto* dial = combo("stripDial", tr("Dashboard dial"));
    for (int i = 0; i < 8; ++i) dial->addItem(tr("Dial %1").arg(i + 1));
    dial->setCurrentIndex(std::clamp(static_cast<int>(number(animation->find("dial"), 0)), 0, 7));
    connect(dial, &QComboBox::activated, this, [this](int index) { change([&](json::Object& a) { a["dial"] = index; }); });
    line->addWidget(dial);
    meter_ = new LevelBar(body_);
    line->addWidget(meter_, 1);
  }
  if (audio && fft) {
    const double lo = number(fft->find("lo"), 0), hi = number(fft->find("hi"), 1);
    auto* line = row();
    auto* band = combo("stripBand", tr("Frequency band"));
    for (const QString& label : {tr("Low"), tr("Middle"), tr("High"), tr("Custom")}) band->addItem(label);
    int index = 3;
    for (int i = 0; i < 3; ++i) if (std::abs(kBands[i].first - lo) < 1e-3 && std::abs(kBands[i].second - hi) < 1e-3) index = i;
    band->setCurrentIndex(index);
    line->addWidget(band);
    auto* responses = combo("stripResponse", tr("Response"));
    for (auto [value, label] : {std::pair{"up", tr("Low to high")}, {"down", tr("High to low")}, {"speed+", tr("Speed forward")}, {"speed-", tr("Speed backward")}}) responses->addItem(label, QString::fromLatin1(value));
    responses->setCurrentIndex(std::max(0, responses->findData(response)));
    connect(responses, &QComboBox::activated, this, [this, responses] { changeFft([&](json::Object& f) { f["response"] = responses->currentData().toString().toStdString(); }, true); });
    line->addWidget(responses, 1);
    meter_ = new LevelBar(body_);
    line->addWidget(meter_, 1);
    spectrum_ = new SpectrumView(body_);
    spectrum_->setRange(lo, hi);
    connect(band, &QComboBox::activated, this, [this, view = spectrum_](int i) {
      if (i > 2) return;
      view->setRange(kBands[i].first, kBands[i].second);
      changeFft([&](json::Object& f) { f["lo"] = kBands[i].first; f["hi"] = kBands[i].second; });
    });
    connect(spectrum_, &SpectrumView::rangeChanged, this, [this, band](double from, double to) {
      band->setCurrentIndex(3);
      changeFft([&](json::Object& f) { f["lo"] = from; f["hi"] = to; });
    });
    layout->addWidget(spectrum_);
    auto* amounts = row();
    for (auto [label, key, max, steps] : {std::tuple{tr("Gain"), "gain", 16.0, 320}, {tr("Fall"), "fall", 1.0, 100}}) {
      amounts->addWidget(new QLabel(label, body_));
      auto* slider = new QSlider(Qt::Horizontal, body_);
      slider->setObjectName(QStringLiteral("strip:") + QString::fromLatin1(key));
      slider->setRange(0, steps);
      slider->setValue(static_cast<int>(std::lround(number(fft->find(key), 0) / max * steps)));
      const std::string field = key;
      connect(slider, &QSlider::valueChanged, this, [this, field, max = max, steps = steps](int position) { changeFft([&](json::Object& f) { f[field] = max * position / steps; }); });
      amounts->addWidget(slider, 1);
    }
  }
  updateLive();
}

void AnimationStrip::updateLive() {
  const json::Value* animation = current();
  if (!animation) return;
  position_ = std::clamp(state_.animationPosition(owner_, key_), 0.0, 1.0);
  level_ = state_.animationLevel(owner_, key_);
  if (curve_) curve_->setPlayhead(position_);
  if (envelope_) envelope_->setPlayhead(position_);
  const json::Value* fft = animation->find("fft");
  if (meter_) meter_->setLevel(is(mode_, "fft") ? level_ * number(fft ? fft->find("gain") : nullptr, 1) : position_);
  if (spectrum_ && fft) spectrum_->setSpectrum(state_.spectrumFor(owner_, text(fft->find("source")).toStdString()), level_);
}

void AnimationStrip::showEvent(QShowEvent* event) {
  timer_.start();
  QWidget::showEvent(event);
}

void AnimationStrip::hideEvent(QHideEvent* event) {
  timer_.stop();
  QWidget::hideEvent(event);
}

// ---------------------------------------------------------------- row

AnimatedRow::AnimatedRow(ProjectState& state, QWidget* control, const std::string& owner, const json::Value& param, const QString& panel, QWidget* parent) : QWidget(parent) {
  const std::string key = text(param.find("key")).toStdString();
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto* line = new QHBoxLayout;
  line->setSpacing(3);
  line->addWidget(control, 1);
  animate_ = new QToolButton(this);
  animate_->setAutoRaise(true);
  animate_->setFixedSize(17, 17);
  animate_->setObjectName(QStringLiteral("animate:") + QString::fromStdString(key));
  animate_->setText(QStringLiteral("~"));
  animate_->setToolTip(tr("Animate"));
  animate_->setCheckable(true);
  line->addWidget(animate_);
  layout->addLayout(line);
  strip_ = new AnimationStrip(state, this);
  layout->addWidget(strip_);
  connect(strip_, &AnimationStrip::animatedChanged, animate_, &QToolButton::setChecked);
  connect(animate_, &QToolButton::clicked, strip_, &AnimationStrip::edit);
  strip_->setTarget(owner, key, param, panel);
}

}  // namespace prism::ui
