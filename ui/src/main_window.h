// The main window of the stage 3A shell: the program monitor and the layer
// inspector side by side over the clip bank, in splitters whose sizes are
// remembered; toasts for engine errors; preferences and project files.
#pragma once

#include <QElapsedTimer>
#include <QDockWidget>
#include <QMainWindow>
#include <QSet>
#include <QSplitter>
#include <QTabBar>
#include <QTimer>

#include "clip_grid.h"
#include "engine_connection.h"
#include "engine_status.h"
#include "level_meter.h"
#include "frame_monitor.h"
#include "inspector.h"
#include <functional>
#include <optional>

#include "preferences.h"
#include "converter_panel.h"
#include "files_panel.h"
#include "logic/shortcuts.h"
#include "controllers.h"
#include "midi_io.h"
#include "output_editor.h"
#include "prolink_panel.h"
#include "shortcuts_panel.h"
#include "project_state.h"
#include "toasts.h"

class QAction;
class QLabel;

namespace prism::ui {

class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  // visible: the window will be shown (a hidden one cannot use shared textures).
  explicit MainWindow(QWidget* parent = nullptr, bool visible = true);
  ~MainWindow() override;

  // Starts the engine with these options and sends it the project.
  bool connectEngine(const EngineConnection::Options& options, QString* error);
  void newProject();
  bool openProject(const QString& path, QString* error);
  bool saveProject(const QString& path, QString* error);
  // Saves under the current name (asks for one first when there is none).
  bool save();
  bool saveAs();
  const QString& projectPath() const { return projectPath_; }
  // Before the project goes: saves it, drops it, or false to stay.
  bool confirmDiscard();
  enum class Choice { Save, Discard, Cancel };
  std::function<Choice()> askToSave;  // the default asks; hidden windows discard
  // Keeps unsaved work in `path` as it is edited, and offers what an earlier
  // run left there.
  void enableRecovery(const QString& path);
  std::function<bool()> askToRecover;

  // Records the program into the preferences' folder; the same again stops.
  void toggleRecording();
  bool recording() const { return !recordingPath_.isEmpty(); }
  QAction* recordAction() const { return record_; }
  void saveSnapshot();
  void saveClipSnapshot(const QString& clipId);
  // The crossfader's A and B buttons, as project.crossfaderBehaviour says.
  void crossfaderButton(char side, bool down);
  // Looks for missing media under `folder` by name; returns what it found.
  struct Relinked { int found = 0, ambiguous = 0, missing = 0; };
  Relinked relinkFrom(const QString& folder);

  ProjectState& state() { return state_; }
  EngineConnection& engine() { return engine_; }
  ClipGrid* clipGrid() const { return grid_; }
  QTabBar* deckBar() const { return decks_; }
  ProLinkPanel* prolinkPanel() const { return prolink_; }
  // Chooses a source for "Add source…"; the default opens the source browser.
  std::function<QString()> chooseSource;
  QDockWidget* prolinkDock() const { return prolinkDock_; }
  FilesPanel* filesPanel() const { return files_; }
  ShortcutsPanel* shortcutsPanel() const { return shortcuts_; }
  ConverterPanel* converterPanel() const { return converter_; }
  // An action path from a shortcut (action/column/<n>, action/clip/<id>,
  // action/layer/<id>/clear, action/deck/<id>, action/composition/clear).
  void runAction(const std::string& path, bool pressed);
  // Engine events from OSC and DMX inputs (osc.message, dmx.input).
  void handleOsc(const json::Value& message);
  void handleDmx(const json::Value& frame);
  // A MIDI message from a device: clock, learning, then shortcuts.
  void handleMidi(const std::vector<std::uint8_t>& bytes, const QString& device);
  MidiIo& midi() { return midi_; }
  Controllers& controllers() { return controllers_; }
  LevelMeter* masterMeter() const { return masterMeter_; }
  const json::Array& displays() const { return displays_; }
  // The Advanced Output editor (created on first use).
  OutputEditor* outputEditor();
  void showOutputEditor();
  // Turns MIDI on (Preferences, or learning a MIDI shortcut); false with a toast when it is unavailable.
  bool enableMidi();
  std::uint64_t oscMessages() const { return oscMessages_; }
  Preferences& preferences() { return preferences_; }
  // Media the engine has decoded: clip id -> path, and the ones it refused.
  const QHash<QString, QString>& preparedMedia() const { return prepared_; }
  void addFile(const QString& path);
  Inspector* inspector() const { return inspector_; }
  FrameMonitor* monitor() const { return monitor_; }
  Toasts* toasts() const { return toasts_; }
  QSplitter* mainSplitter() const { return vertical_; }
  QSplitter* topSplitter() const { return horizontal_; }
  std::uint64_t projectLoads() const { return projectLoads_; }
  std::uint64_t patchesSent() const { return patches_; }
  // "texture" or "ring": how program frames reach the monitor.
  QString monitorTransport() const { return monitorTransport_; }

 signals:
  void recorded(const QString& path, const QString& error);
  void snapshotSaved(const QString& path);

 protected:
  void closeEvent(QCloseEvent* event) override;

 private:
  void buildMenus();
  void sendProject();
  void defineShaders(const json::Value& body);
  void sendPatch();
  void tick();
  void selectLayer(const QString& layerId);
  void rebuildDecks();
  void report(const QString& error);
  void showPreferences();
  double now() const { return clock_.nsecsElapsed() / 1e9; }

  ProjectState state_;
  EngineConnection engine_;
  Preferences preferences_;
  MidiIo midi_;
  Controllers controllers_{state_, midi_, [this] { return now(); }};
  double ledsAt_ = 0;
  QString projectPath_, recoveryPath_, recordingPath_;
  QTimer recoveryTimer_;
  QAction *undo_ = nullptr, *redo_ = nullptr, *record_ = nullptr;
  QLabel* recordingLabel_ = nullptr;
  double recordingSince_ = 0;
  bool recordingStops_ = false, previewPending_ = false;
  struct Fade { double from = 0, to = 0, start = 0, seconds = 1; };
  std::optional<Fade> fade_;
  std::optional<double> crossfaderReturn_;
  char crossfaderHeld_ = 0;
  void setCrossfader(double value) { fade_.reset(); state_.setOwnerProperty("", "composition", "crossfader", value); }
  QLabel* timecodeLabel_ = nullptr;
  QAction *sendSpout_ = nullptr, *sendNdi_ = nullptr;
  void configureInputs();
  void configureShare();
  void setProjectPath(const QString& path);
  void writeRecovery();
  void dropRecovery();
  void recordingFinished(const json::Value& body);
  void requestScreenPreview();
  EngineStatus status_;
  LevelMeter* masterMeter_ = nullptr;  // in the status bar
  std::vector<std::pair<std::string, std::string>> subscribed_;  // spectrum.subscribe
  QSet<QString> placed_;  // clips whose length media.prepare has yet to say
  OutputEditor* outputEditor_ = nullptr;
  QTimer outputPreview_;
  bool outputsOn_ = false;
  json::Array displays_;  // displays.query, labelled with their size
  void setDisplays(const json::Value* list);
  logic::MidiClock midiClock_;
  QSplitter* vertical_ = nullptr;
  QSplitter* horizontal_ = nullptr;
  FrameMonitor* monitor_ = nullptr;
  Inspector* inspector_ = nullptr;
  ClipGrid* grid_ = nullptr;
  QTabBar* decks_ = nullptr;
  ProLinkPanel* prolink_ = nullptr;
  QDockWidget* prolinkDock_ = nullptr;
  FilesPanel* files_ = nullptr;
  ShortcutsPanel* shortcuts_ = nullptr;
  ConverterPanel* converter_ = nullptr;
  bool eventFilter(QObject* watched, QEvent* event) override;
  QHash<QString, QString> prepared_, preparing_;
  void prepareMedia();
  Toasts* toasts_ = nullptr;
  QTimer frameTimer_, playbackTimer_, loadTimer_;
  QElapsedTimer clock_;
  std::uint64_t projectLoads_ = 0, patches_ = 0;
  // The revision of the last project.load or project.patch sent.
  double revision_ = 0;
  QString monitorTransport_;
  std::uint64_t oscMessages_ = 0;
  bool texturesPossible_ = false;
};

}  // namespace prism::ui
