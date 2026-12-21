// The Advanced Output editor (milestone 3B), the Qt counterpart of
// the Electron app's output/editor.js: a screens list with their slices and masks, the
// Input Selection and Output Transformation stages with direct manipulation
// (output_stage.h), a properties panel, undo and redo, presets and
// import/export. The configuration is normalized by output::normalizeOutputConfig
// (the port of output-model.js) after every edit, so it is always valid; the
// window sends it to the project as project.advancedOutput.
#pragma once

#include <QDialog>
#include <QImage>
#include <QStringList>

#include <string>
#include <vector>

#include "output_stage.h"
#include "protocol/json.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QTabBar;
class QToolButton;
class QTreeWidget;
class QWidget;

namespace prism::ui {

class OutputEditor : public QDialog {
  Q_OBJECT
 public:
  explicit OutputEditor(QWidget* parent = nullptr);

  // The composition size, the project's layers and groups (slice sources) and
  // the displays (displays.query) the editor offers.
  struct Context {
    int compositionWidth = 1920, compositionHeight = 1080;
    std::vector<std::pair<std::string, QString>> sources;  // "layer:<id>" -> name
    json::Array displays;
  };
  void setContext(const Context& context);
  // Replaces the configuration being edited (normalized), keeping undo history.
  void setConfig(const json::Value& config);
  const json::Value& config() const { return config_; }
  // The composition behind the Input Selection stage.
  void setPreview(const QImage& image);
  // The mapped picture of a screen (output.preview), behind the Output
  // Transformation stage while that screen is selected.
  void setScreenPreview(const QString& screenId, const QImage& image);
  const QImage* screenPreview();  // of the selected screen, or null
  QString screenId(int index);
  // The displays on offer, when they change while the editor is open.
  void setDisplays(const json::Array& displays);

  // Selection: a screen alone, or one of its slices or masks.
  struct Selection {
    int screen = 0;
    QString kind = QStringLiteral("screen");  // screen, slice, mask
    int index = -1;
  };
  const Selection& selection() const { return selection_; }
  void select(int screen, const QString& kind, int index);
  // Several items of the current screen at once; the last one is the primary
  // one, selection(). An empty list selects the screen.
  std::vector<OutputItem> selectedItems() const;
  void selectItems(const std::vector<OutputItem>& items);
  void toggleItem(const OutputItem& item);

  // The editing operations (buttons, menus and tests).
  void addScreen();
  void addSlice();
  // points: an outline drawn on the stage, else a preset shape.
  void addPolygon(const json::Value& points = {});
  void addMask(const QString& shape = QStringLiteral("rect"), const json::Value& points = {});
  void duplicateSelection();
  void deleteSelection();
  void moveSelection(int delta);
  void matchSelection(bool outputToInput);
  void undo();
  void redo();
  bool canUndo() const { return !undo_.empty(); }
  // Presets in the settings, by name.
  void savePreset(const QString& name);
  bool loadPreset(const QString& name);
  void deletePreset(const QString& name);
  QStringList presets() const;
  bool exportFile(const QString& path, QString* error = nullptr) const;
  bool importFile(const QString& path, QString* error = nullptr);

  QString tab() const;  // "input" or "output"
  void setTab(const QString& tab);
  QString mode() const { return mode_; }  // "transform" or "points"
  void setMode(const QString& mode);
  bool snapping() const;
  void setSnapping(bool on);
  void setHint(const QString& text);
  OutputStage* stage() const { return stage_; }
  QTreeWidget* tree() const { return tree_; }
  QWidget* properties() const { return properties_; }
  QCheckBox* outputsOn() const { return outputsOn_; }

  // Edits from the stage and the properties: a snapshot for undo first, then
  // the change, then normalization and notification.
  void checkpoint();
  void changed(bool structure = false);
  json::Value& mutableConfig() { return config_; }
  json::Value* screenValue(int index);
  json::Value* selectedItem();
  json::Value* itemValue(const OutputItem& item);
  void refresh();  // rebuilds the list and the properties
  json::Value screenContext(int screen) const;  // { compositionWidth, compositionHeight, screenWidth, screenHeight }
  int compositionWidth() const { return context_.compositionWidth; }
  int compositionHeight() const { return context_.compositionHeight; }
  const QImage& preview() const { return preview_; }

 signals:
  void configChanged(const json::Value& config);
  void outputsToggled(bool on);
  void optionsChanged(const json::Value& options);  // output.options body

 private:
  void normalize();
  void rebuildTree();
  void rebuildProperties();
  void restore(const std::string& snapshot);
  void groupProperties();
  void applyShape(const std::string& shape);  // a preset outline for the selected mask or the slice's mask

  Context context_;
  json::Value config_;
  Selection selection_;
  std::vector<OutputItem> others_;  // selected besides selection_
  QString mode_ = QStringLiteral("transform");
  std::vector<std::string> undo_, redo_;
  QImage preview_, screenPreview_;
  QString previewScreen_;
  QTreeWidget* tree_ = nullptr;
  QTabBar* tabs_ = nullptr;
  OutputStage* stage_ = nullptr;
  QWidget* properties_ = nullptr;
  QFormLayout* form_ = nullptr;
  QWidget* page_ = nullptr;  // the current properties, replaced on each rebuild
  QComboBox* presetBox_ = nullptr;
  QCheckBox *outputsOn_ = nullptr, *testCard_ = nullptr, *identify_ = nullptr, *showFps_ = nullptr;
  QLabel* hint_ = nullptr;
  QToolButton *transformMode_ = nullptr, *pointsMode_ = nullptr, *snap_ = nullptr;
  bool rebuilding_ = false;
};

}  // namespace prism::ui
