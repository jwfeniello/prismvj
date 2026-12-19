// Keyboard shortcuts (docs/cpp-port-plan.md, 3B): the list of project
// shortcuts, and assigning a new one: choose a target and a mode, press
// "Assign key", then the key (Escape cancels). The keys themselves reach
// logic::ShortcutEngine through MainWindow.
#pragma once

#include <QComboBox>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QWidget>

#include <map>
#include <vector>

#include "project_state.h"

namespace prism::ui {

// KeyboardEvent.code for a key ("KeyA", "Digit1", "Space", "ArrowUp", "F5"),
// from the physical key so Shift does not change it; "" when unknown.
QString keyCode(const QKeyEvent* event);

class ShortcutsPanel : public QWidget {
  Q_OBJECT

 public:
  explicit ShortcutsPanel(ProjectState& state, QWidget* parent = nullptr);
  void refresh();          // the table from project.shortcuts
  void refreshTargets();   // the target list (follows the selected layer)
  bool capturing() const { return capturing_; }
  // While capturing: assigns the key to the chosen target. True when used.
  bool capture(const QString& code, bool shift, bool ctrl, bool alt);
  // While learning OSC: the next message's address. True when used.
  bool captureOsc(const QString& address);
  // While learning MIDI: a note on, cc or pitch bend. True when used.
  bool captureMidi(const std::vector<std::uint8_t>& bytes);
  // While learning DMX: the first channel that moves by more than 8. True when used.
  bool captureDmx(int universe, const std::vector<std::uint8_t>& channels);
  QComboBox* source() const { return source_; }
  QString learning() const { return capturing_ ? source_->currentData().toString() : QString(); }

  QComboBox* target() const { return target_; }
  QComboBox* mode() const { return mode_; }
  QPushButton* assignButton() const { return assign_; }
  QTableWidget* table() const { return table_; }

 signals:
  // MIDI was chosen for learning: the window turns MIDI input on.
  void midiWanted();
  void message(const QString& text);

 private:
  ProjectState& state_;
  QComboBox* source_;
  QComboBox* target_;
  std::map<int, std::vector<std::uint8_t>> dmxLast_;
  void add(const json::Value& input);
  QComboBox* mode_;
  QPushButton* assign_;
  QPushButton* remove_;
  QLabel* hint_;
  QTableWidget* table_;
  bool capturing_ = false;
};

}  // namespace prism::ui
