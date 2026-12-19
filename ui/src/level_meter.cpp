#include "level_meter.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace prism::ui {

namespace {
constexpr double kFloor = -60, kFall = 20;  // dB, dB a second
double decibels(double level) { return level > 0.001 ? 20 * std::log10(level) : kFloor; }
}  // namespace

LevelMeter::LevelMeter(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("levelMeter"));
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  clear();
}

void LevelMeter::clear() {
  for (int c = 0; c < 2; ++c) peak_[c] = rms_[c] = kFloor;
  clock_.invalidate();
  update();
}

void LevelMeter::setLevels(const float peak[2], const float rms[2]) {
  const double fall = clock_.isValid() ? kFall * clock_.restart() / 1000.0 : (clock_.start(), 0);
  bool changed = false;
  for (int c = 0; c < 2; ++c) {
    const double p = std::max({decibels(peak[c]), peak_[c] - fall, kFloor}), r = std::max({decibels(rms[c]), rms_[c] - 2 * fall, kFloor});
    changed = changed || p != peak_[c] || r != rms_[c];
    peak_[c] = p;
    rms_[c] = r;
  }
  if (changed) update();
}

void LevelMeter::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  const double bar = (height() - 2) / 2.0;
  for (int c = 0; c < 2; ++c) {
    const QRectF track(0, c * (bar + 2), width(), bar);
    painter.fillRect(track, palette().color(QPalette::Mid));
    const auto x = [&](double db) { return std::clamp((db - kFloor) / -kFloor, 0.0, 1.0) * width(); };
    // Green to -12 dB, amber to -3, red above.
    const struct { double from, to; QColor color; } zones[] = {{kFloor, -12, QColor(0x3f, 0xb8, 0x6a)}, {-12, -3, QColor(0xe0, 0xa8, 0x30)}, {-3, 0, QColor(0xe0, 0x4a, 0x3a)}};
    for (const auto& zone : zones)
      if (rms_[c] > zone.from) painter.fillRect(QRectF(x(zone.from), track.top(), x(std::min(rms_[c], zone.to)) - x(zone.from), bar), zone.color);
    if (peak_[c] > kFloor) painter.fillRect(QRectF(std::max(0.0, x(peak_[c]) - 2), track.top(), 2, bar), peak_[c] >= -0.1 ? zones[2].color : palette().color(QPalette::WindowText));
  }
}

}  // namespace prism::ui
