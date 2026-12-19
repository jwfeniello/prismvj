#include "audio_controls.h"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>

#include <cmath>

namespace prism::ui {

AudioControls::AudioControls(ProjectState& state, Owner owner, QWidget* parent, const std::string& volumeKey, double maximum)
    : QWidget(parent), state_(state), owner_(std::move(owner)), volumeKey_(volumeKey) {
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 4, 0, 0);
  auto* form = new QFormLayout();
  const auto slider = [&](const QString& name, int low, int high, QLabel*& value, const QString& title) {
    auto* out = new QSlider(Qt::Horizontal, this);
    out->setObjectName(name);
    out->setRange(low, high);
    value = new QLabel(this);
    value->setMinimumWidth(fontMetrics().horizontalAdvance(QStringLiteral("-60.0 dB")));
    auto* row = new QHBoxLayout();
    row->addWidget(out, 1);
    row->addWidget(value);
    form->addRow(title, row);
    return out;
  };
  volume_ = slider(QStringLiteral("volume"), 0, static_cast<int>(std::lround(maximum * 1000)), volumeValue_, tr("Volume"));
  pan_ = slider(QStringLiteral("pan"), -100, 100, panValue_, tr("Pan"));
  layout->addLayout(form);
  meter_ = new LevelMeter(this);
  meter_->hide();
  layout->addWidget(meter_);
  effects_ = new EffectStack(state_, this, true);
  effects_->owner = owner_;
  layout->addWidget(effects_);
  const auto send = [this](const std::string& key, double value) {
    label();
    if (updating_) return;
    if (const auto path = owner_()) state_.setOwnerValue(*path, key, value);
  };
  connect(volume_, &QSlider::valueChanged, this, [this, send](int value) { send(volumeKey_, value / 1000.0); });
  connect(pan_, &QSlider::valueChanged, this, [send](int value) { send("pan", value / 100.0); });
  refresh();
  effects_->refresh();
}

LevelMeter* AudioControls::meter() {
  meter_->setVisible(true);
  return meter_;
}

void AudioControls::label() {
  const double gain = volume_->value() / 1000.0;
  volumeValue_->setText(gain > 0 ? tr("%1 dB").arg(20 * std::log10(gain), 0, 'f', 1) : tr("-∞ dB"));
  const int pan = pan_->value();
  panValue_->setText(pan == 0 ? tr("C") : pan < 0 ? tr("L %1").arg(-pan) : tr("R %1").arg(pan));
}

void AudioControls::refresh() {
  updating_ = true;
  const auto path = owner_();
  const json::Value* owner = path ? state_.ownerValue(*path) : nullptr;
  const auto number = [&](const std::string& key, double fallback) {
    const json::Value* v = owner ? owner->find(key) : nullptr;
    return v && v->isNumber() ? v->asNumber() : fallback;
  };
  volume_->setValue(static_cast<int>(std::lround(number(volumeKey_, 1) * 1000)));
  pan_->setValue(static_cast<int>(std::lround(number("pan", 0) * 100)));
  label();
  updating_ = false;
}

}  // namespace prism::ui
