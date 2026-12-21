// The strip under an animated parameter (reference/ui/animation-strip.js): its mode
// and curve, direction, play mode, length and speed, the in/out points, and a
// live view: the curve or envelope with the playhead, the meter of a
// dashboard dial, or the spectrum an Audio Analysis animation follows, where
// dragging chooses the frequency range. The "~" button opens the full editor
// (animation_editor.h) for everything else.
#pragma once

#include <QImage>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <string>
#include <vector>

#include "protocol/json.h"

class QToolButton;
class QVBoxLayout;

namespace prism::ui {

class EnvelopeEditor;
class CurvePreview;
class ProjectState;

// Two ends on a bar: dragging one sets it, Shift+drag moves both.
class InOutBar : public QWidget {
  Q_OBJECT
 public:
  explicit InOutBar(QWidget* parent = nullptr);
  void setRange(double lo, double hi);
  double lo() const { return lo_; }
  double hi() const { return hi_; }
  QSize sizeHint() const override { return {200, 14}; }

 signals:
  void changed(double lo, double hi);

 protected:
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent*) override { drag_ = 0; }

 private:
  void drag(double x);
  double lo_ = 0, hi_ = 1, start_ = 0, startLo_ = 0, startHi_ = 1;
  char drag_ = 0;  // i(n), o(ut), r(ange)
};

// The bands an Audio Analysis animation reads, with its range and level.
class SpectrumView : public QWidget {
  Q_OBJECT
 public:
  explicit SpectrumView(QWidget* parent = nullptr);
  void setRange(double lo, double hi);
  void setSpectrum(const std::vector<double>* bands, double level);  // null: no audio on this input
  bool hasAudio() const { return !bands_.empty(); }
  QSize sizeHint() const override { return {200, 54}; }

 signals:
  void rangeChanged(double lo, double hi);

 protected:
  void paintEvent(QPaintEvent*) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;

 private:
  std::vector<double> bands_;
  double lo_ = 0, hi_ = 1, level_ = 0, start_ = 0;
};

class AnimationStrip : public QWidget {
  Q_OBJECT
 public:
  explicit AnimationStrip(ProjectState& state, QWidget* parent = nullptr);
  // The parameter: the patch path of its owner, its key and its metadata.
  // The strip shows while the parameter is animated.
  void setTarget(const std::string& owner, const std::string& key, const json::Value& param, const QString& panel);
  // Follows the project: shows, hides or rebuilds itself when the animation
  // was changed elsewhere.
  void refresh();
  // Opens the full editor and stores its result.
  void edit();

  // The live view now: 0..1 (also what the timer calls).
  void updateLive();
  double position() const { return position_; }
  double level() const { return level_; }
  const QString& mode() const { return mode_; }

 signals:
  void animatedChanged(bool on);

 protected:
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  const json::Value* current() const;
  void rebuild();
  void change(const std::function<void(json::Object&)>& apply, bool structure = false);
  void changeFft(const std::function<void(json::Object&)>& apply, bool structure = false);

  ProjectState& state_;
  std::string owner_, key_, shown_;  // shown_: the animation as last drawn or edited here
  json::Value param_;
  QString panel_, mode_;
  QVBoxLayout* layout_;
  QWidget* body_ = nullptr;
  CurvePreview* curve_ = nullptr;
  EnvelopeEditor* envelope_ = nullptr;
  SpectrumView* spectrum_ = nullptr;
  class LevelBar* meter_ = nullptr;
  QTimer timer_;
  double position_ = 0, level_ = 0;
};

// A parameter's control with its "~" button and, below them, the strip.
class AnimatedRow : public QWidget {
  Q_OBJECT
 public:
  AnimatedRow(ProjectState& state, QWidget* control, const std::string& owner, const json::Value& param, const QString& panel, QWidget* parent = nullptr);
  AnimationStrip* strip() const { return strip_; }

 private:
  QToolButton* animate_;
  AnimationStrip* strip_;
};

}  // namespace prism::ui
