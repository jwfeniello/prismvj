// An owner's video or audio effect stack (by default the selected layer's
// video effects): the effects in order with their enable boxes, buttons to add (through the effect browser), remove and
// reorder, and controls for the selected effect's opacity, blend and
// parameters (float, int, bool, choice, color and point, from the catalog).
#pragma once

#include <QListWidget>
#include <QPushButton>
#include <QWidget>

#include <functional>
#include <optional>

#include "project_state.h"

namespace prism::ui {

class Rows;
class SectionHead;

// The names of a stack. Dragging one moves it: the line shows where to.
class EffectList : public QListWidget {
  Q_OBJECT

 public:
  static constexpr const char* kMoveMime = "application/x-prism-effect-move";  // an effect's id
  explicit EffectList(QWidget* parent);

 signals:
  void moved(const QString& effectId, int row);  // row: where it ends up

 protected:
  void startDrag(Qt::DropActions) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dragMoveEvent(QDragMoveEvent* event) override;
  void dragLeaveEvent(QDragLeaveEvent*) override;
  void dropEvent(QDropEvent* event) override;
  void paintEvent(QPaintEvent* event) override;

 private:
  int rowOf(const QMimeData* mime) const;  // of the dragged effect, or -1: not from here
  int gapAt(const QPoint& at) const;       // 0: above the first
  int gap_ = -1;
};

class EffectStack : public QWidget {
  Q_OBJECT

 public:
  explicit EffectStack(ProjectState& state, QWidget* parent = nullptr, bool audio = false);
  void refresh();  // the stack of owner()

  QListWidget* list() const { return list_; }
  QWidget* params() const;
  // Adds an effect of this type (dropped here, or chosen in the browser).
  bool add(const QString& type, const QString& preset = {});
  // Gives the selected effect the values of a preset.
  void applyPreset(const QString& name);
  // Asks for the name of a new preset (tests answer for it).
  std::function<QString(const QString& suggestion)> askPresetName;
  bool audio() const { return audio_; }
  // Chooses the effect type when Add is clicked; the default opens the browser.
  std::function<QString()> chooseEffect;
  // The patch path of the effects' owner (default: the selected layer; "" is
  // the composition), or nothing when there is none.
  std::function<std::optional<std::string>()> owner;
  std::string selectedEffect() const;
  void selectEffect(const std::string& effectId);

 signals:
  void problem(const QString& message);

 private:
  void rebuildParams();
  void fillPresets();
  class QMenu* presets_ = nullptr;
  QPushButton* presetButton_ = nullptr;
  ProjectState& state_;
  const bool audio_;
  EffectList* list_;
  QPushButton *add_, *remove_, *up_, *down_;
  SectionHead* head_;
  Rows* params_;
  Rows* form_;
  bool updating_ = false;
};

}  // namespace prism::ui
