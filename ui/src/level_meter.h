// A stereo level meter from -60 to 0 dB: the RMS as a bar, the peak as a line
// that falls 20 dB a second, red once it reached 0 dB.
#pragma once

#include <QElapsedTimer>
#include <QWidget>

namespace prism::ui {

class LevelMeter : public QWidget {
  Q_OBJECT

 public:
  explicit LevelMeter(QWidget* parent = nullptr);
  void setLevels(const float peak[2], const float rms[2]);
  void clear();
  double peakDb(int channel) const { return peak_[channel]; }
  QSize sizeHint() const override { return {120, 10}; }
  QSize minimumSizeHint() const override { return {40, 10}; }

 protected:
  void paintEvent(QPaintEvent*) override;

 private:
  QElapsedTimer clock_;
  double peak_[2], rms_[2];  // dB
};

}  // namespace prism::ui
