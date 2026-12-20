// Keyboard shortcuts (docs/cpp-port-plan.md, 3B): the list of project
// shortcuts, and assigning a new one: choose a target and a mode, press
// "Assign key", then the key (Escape cancels). The keys themselves reach
// logic::ShortcutEngine through MainWindow.
#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QWidget>

#include <functional>
#include <map>
#include <vector>

#include "project_state.h"

namespace prism::ui {

// KeyboardEvent.code for a key ("KeyA", "Digit1", "Space", "ArrowUp", "F5"),
// from the physical key so Shift does not change it; "" when unknown.
QString keyCode(const QKeyEvent* event);

// Fills itself just before it opens: what can be assigned changes all the time.
class TargetBox : public QComboBox {
 public:
  using QComboBox::QComboBox;
  std::function<void()> fill;
  void showPopup() override { if (fill) fill(); QComboBox::showPopup(); }
};

class ShortcutsPanel : public QWidget {
  Q_OBJECT

 public:
  explicit ShortcutsPanel(ProjectState& state, QWidget* parent = nullptr);
  void refresh();          // the table from project.shortcuts
  // The target list: the composition, the decks and columns, and the selected
  // layer, its group and clip with their effects.
  void refreshTargets();
  // Chooses what the next input drives (a control that was clicked while learning).
  void setTarget(const QString& path);
  // The whole list kept under a name, for every project.
  QStringList presets() const;
  void savePreset(const QString& name);
  bool loadPreset(const QString& name);
  void deletePreset(const QString& name);
  std::function<QString()> askPresetName;
  QComboBox* presetBox() const { return presetBox_; }
  QWidget* options() const { return options_; }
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
  TargetBox* target_;
  std::map<int, std::vector<std::uint8_t>> dmxLast_;
  void add(const json::Value& input);
  QComboBox* mode_;
  QPushButton* assign_;
  QPushButton* remove_;
  QLabel* hint_;
  void showOptions();
  void change(const char* field, const json::Value& value);  // of the chosen shortcut
  QComboBox* presetBox_;
  QWidget* options_;
  QComboBox *targetMode_, *ownMode_;
  QDoubleSpinBox *min_, *max_;
  QCheckBox *invert_, *feedback_;
  bool updating_ = false;
  QTableWidget* table_;
  bool capturing_ = false;
};

}  // namespace prism::ui
