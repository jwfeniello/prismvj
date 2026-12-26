// The fixed parts of the main window around the clip bank and the inspectors:
// the bar with the crossfader and the decks, the transport bar, the monitor
// panel and the browser panel with its help box.
#pragma once

#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QSplitter>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QWidget>

#include <functional>
#include <vector>

#include "project_state.h"

class QComboBox;
class QStackedWidget;

namespace prism::ui {

class EffectBrowser;
class FilesPanel;
class FrameMonitor;
class TextureMonitor;
class ValueBox;

// A, the crossfader, B, the previous and next column, and the decks.
class DeckBar : public QWidget {
  Q_OBJECT
 public:
  explicit DeckBar(ProjectState& state, QWidget* parent = nullptr);
  QTabBar* decks() const { return decks_; }
  QToolButton* addButton() const { return add_; }
  QSlider* crossfader() const { return crossfader_; }
  void refresh();
  // The decks of the project, the selected one lit.
  void rebuild();

 signals:
  void sidePressed(char side, bool down);
  void crossfaded(double value);
  void columnStep(int step);
  void deckMenu(const QString& deckId, const QPoint& at);

 private:
  ProjectState& state_;
  QSlider* crossfader_;
  QTabBar* decks_;
  QToolButton* add_;
};

// Four squares, one lit per beat of the bar.
class BeatLight : public QWidget {
  Q_OBJECT
 public:
  explicit BeatLight(QWidget* parent = nullptr);
  void setBeat(double beat);

 protected:
  void paintEvent(QPaintEvent*) override;

 private:
  int quarter_ = 0;
};

// Tempo, tapping, pause, undo, beat snap, blackout, output and recording.
class TransportBar : public QWidget {
  Q_OBJECT
 public:
  TransportBar(ProjectState& state, std::function<double()> now, QWidget* parent = nullptr);
  void refresh();
  void setBeat(double beat) { light_->setBeat(beat); }
  // Another tap: the tempo of the last few.
  void tap(double at);
  ValueBox* bpm() const { return bpm_; }
  QPushButton* undo() const { return undo_; }
  QPushButton* redo() const { return redo_; }
  QPushButton* output() const { return output_; }
  QPushButton* record() const { return record_; }
  QPushButton* pause() const { return pause_; }
  QPushButton* link() const { return link_; }  // Ableton Link; hidden without it

 private:
  QPushButton* button(const QString& label, const QString& tip, const char* name);
  double tempo() const;
  void setTempo(double bpm);
  ProjectState& state_;
  std::function<double()> now_;
  BeatLight* light_;
  ValueBox* bpm_;
  QComboBox* snap_;
  QPushButton *link_, *pause_, *undo_, *redo_, *blackout_, *output_, *record_;
  std::vector<double> taps_;
  double nudged_ = 0;  // the tempo before a nudge
};

// A picture over a checkerboard: the selected clip, before it plays.
class PreviewView : public QWidget {
  Q_OBJECT
 public:
  explicit PreviewView(QWidget* parent = nullptr);
  void setPicture(const QImage& picture) { picture_ = picture; update(); }
  // What is shown; with textures, what the engine sent since clear().
  QImage picture() const;
  // Pictures from the engine's preview view, drawn over their checkerboard, in
  // place of setPicture(). Before the window is first shown.
  TextureMonitor* enableTextures();
  void disableTextures();
  TextureMonitor* textures() const { return texture_; }
  void clear();
  // Where a picture of the composition's shape goes, in pixels of the screen.
  QSize pictureSize() const;
  void setShape(const QSize& composition);

 protected:
  void paintEvent(QPaintEvent*) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  QRect box() const;
  QImage picture_;
  QSize shape_{16, 9};
  TextureMonitor* texture_ = nullptr;
  std::uint64_t cleared_ = 0;  // frames the texture had shown then
};

// The output monitor over the preview monitor.
class MonitorPanel : public QWidget {
  Q_OBJECT
 public:
  explicit MonitorPanel(FrameMonitor* program, QWidget* parent = nullptr);
  PreviewView* preview() const { return preview_; }
  QSplitter* splitter() const { return split_; }
  QToolButton* menuButton() const { return menu_; }
  void setPreviewName(const QString& name);

 private:
  QSplitter* split_;
  PreviewView* preview_;
  QLabel* previewName_;
  QToolButton* menu_;
};

// Files, effects (video and audio), sources and controls, over a box that
// explains what is under the pointer.
class BrowserPanel : public QWidget {
  Q_OBJECT
 public:
  enum Tab { Files, Effects, Sources, Control };
  BrowserPanel(FilesPanel* files, QWidget* controls, QWidget* parent = nullptr);
  QTabBar* tabs() const { return tabs_; }
  void showTab(Tab tab) { tabs_->setCurrentIndex(tab); }
  void showEffects(bool audio);
  EffectBrowser* videoEffects() const { return video_; }
  EffectBrowser* audioEffects() const { return audio_; }
  EffectBrowser* sources() const { return sources_; }
  void setHelpVisible(bool visible);
  bool helpVisible() const { return help_->isVisibleTo(const_cast<BrowserPanel*>(this)); }
  // What the box says now; empty text leaves it.
  void explain(const QString& title, const QString& text);

 signals:
  void helpClosed();

 private:
  QTabBar* tabs_;
  QStackedWidget *pages_, *kinds_;
  QPushButton *videoKind_, *audioKind_;
  EffectBrowser *video_, *audio_, *sources_;
  QWidget* help_;
  QLabel *helpTitle_, *helpText_;
  QTimer hover_;
};

}  // namespace prism::ui
