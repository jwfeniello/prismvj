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

class QFormLayout;

namespace prism::ui {

class EffectStack : public QWidget {
  Q_OBJECT

 public:
  explicit EffectStack(ProjectState& state, QWidget* parent = nullptr, bool audio = false);
  void refresh();  // the stack of owner()

  QListWidget* list() const { return list_; }
  QWidget* params() const { return params_; }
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
  ProjectState& state_;
  const bool audio_;
  QListWidget* list_;
  QPushButton *add_, *remove_, *up_, *down_;
  QWidget* params_;
  QFormLayout* form_;
  bool updating_ = false;
};

}  // namespace prism::ui
