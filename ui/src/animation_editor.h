// The animation editor (docs/cpp-port-plan.md, 3B), what the Electron app's
// animation strip (reference/ui/animation-strip.js) shows for one parameter:
// Timeline, BPM Sync, Clip Position (clip parameters), Audio Analysis and
// Dashboard modes; the curve (ramp, sine, triangle, square, random, or an
// envelope of points edited by clicking and dragging); direction, play mode,
// duration or beats, speed, in/out points, phase and the output range. A
// preview draws the curve between the in and out points. Built on
// logic::createAnimation and logic::shapeValue.
#pragma once

#include <QDialog>
#include <QWidget>

#include <functional>
#include <optional>
#include <vector>

#include "protocol/json.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;
class QStackedWidget;
class QLabel;

namespace prism::ui {

// The envelope's points (x and y in 0..1, sorted by x, 2 to 64 of them):
// a click adds one, dragging moves it between its neighbours, a right click
// removes it (never below two).
class EnvelopeEditor : public QWidget {
  Q_OBJECT
 public:
  explicit EnvelopeEditor(QWidget* parent = nullptr);
  using Points = std::vector<std::pair<double, double>>;
  const Points& points() const { return points_; }
  void setPoints(Points points);
  void setStepped(bool stepped) { stepped_ = stepped; update(); }
  void setPlayhead(double position) { if (position != playhead_) { playhead_ = position; update(); } }  // below 0: none
  QSize sizeHint() const override { return {320, 80}; }

 signals:
  void changed();

 protected:
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent*) override { dragging_ = -1; }

 private:
  QPointF toWidget(const std::pair<double, double>& point) const;
  std::pair<double, double> fromWidget(const QPointF& at) const;
  int nearest(const QPointF& at) const;
  Points points_{{0, 0}, {1, 1}};
  bool stepped_ = false;
  double playhead_ = -1;
  int dragging_ = -1;
};

// The curve over one cycle, between the in and out points (logic::shapeValue).
class CurvePreview : public QWidget {
  Q_OBJECT
 public:
  explicit CurvePreview(QWidget* parent = nullptr) : QWidget(parent) { setMinimumHeight(56); }
  void setAnimation(const json::Value& animation) { animation_ = animation; update(); }
  void setPlayhead(double position) { if (position != playhead_) { playhead_ = position; update(); } }  // below 0: none
  double playhead() const { return playhead_; }
  QSize sizeHint() const override { return {320, 56}; }

 protected:
  void paintEvent(QPaintEvent*) override;

 private:
  json::Value animation_;
  double playhead_ = -1;
};

class AnimationEditor : public QDialog {
  Q_OBJECT

 public:
  // panel: where the parameter lives ("composition", "group", "layer", "clip"),
  // which decides the Clip Position mode and the FFT sources.
  AnimationEditor(const json::Value& param, const json::Value* current, QWidget* parent = nullptr, const QString& panel = QStringLiteral("layer"));
  json::Value animation() const;  // from the fields

  // The animation to store, null to remove it, or nothing when cancelled.
  static std::optional<json::Value> edit(QWidget* parent, const json::Value& param, const json::Value* current, const QString& panel = QStringLiteral("layer"));
  // The panel for an owner patch path ("", "groups/<id>", "layers/<id>", ".../clips/<deck>/<id>").
  static QString panelFor(const std::string& ownerPath);
  // Tests replace the dialog: given the editor (fields filled from `current`),
  // return the result edit() should give.
  static std::function<std::optional<json::Value>(AnimationEditor&)> testHook;

  QComboBox* mode() const { return mode_; }
  QComboBox* shape() const { return shape_; }
  QComboBox* loop() const { return loop_; }
  QComboBox* direction() const { return direction_; }
  QDoubleSpinBox* length() const { return length_; }
  QDoubleSpinBox* minimum() const { return min_; }
  QDoubleSpinBox* maximum() const { return max_; }
  QDoubleSpinBox* inPoint() const { return in_; }
  QDoubleSpinBox* outPoint() const { return out_; }
  QDoubleSpinBox* speed() const { return speed_; }
  QComboBox* bpmSpeed() const { return bpmSpeed_; }
  QDoubleSpinBox* phase() const { return phase_; }
  QCheckBox* stepped() const { return stepped_; }
  EnvelopeEditor* envelope() const { return envelope_; }
  QComboBox* fftSource() const { return fftSource_; }
  QComboBox* fftBand() const { return fftBand_; }
  QComboBox* fftResponse() const { return fftResponse_; }
  QDoubleSpinBox* fftGain() const { return fftGain_; }
  QDoubleSpinBox* fftFall() const { return fftFall_; }
  QSpinBox* dial() const { return dial_; }
  CurvePreview* preview() const { return preview_; }

 private:
  void updateVisibility();

  json::Value param_;
  json::Value base_;  // the animation being edited (fields not shown are kept)
  QComboBox *mode_, *shape_, *loop_, *direction_, *bpmSpeed_, *fftSource_, *fftBand_, *fftResponse_;
  QDoubleSpinBox *length_, *min_, *max_, *in_, *out_, *speed_, *phase_, *fftGain_, *fftFall_;
  QSpinBox* dial_;
  QCheckBox *invert_, *stepped_;
  EnvelopeEditor* envelope_;
  CurvePreview* preview_;
  QWidget *transport_, *fft_, *dashboard_, *lengthRow_;
  QLabel* lengthLabel_;
  bool removed_ = false;
};

}  // namespace prism::ui
