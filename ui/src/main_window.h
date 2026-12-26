// The main window: the clip bank with the deck and transport bars on top;
// below them the monitors, the inspectors and the browser side by side, in
// splitters whose sizes are remembered; toasts for engine errors; preferences
// and project files.
#pragma once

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
#include "link_session.h"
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
#include "control_outputs.h"
#include "prolink_panel.h"
#include "shortcuts_panel.h"
#include "project_state.h"
#include "toasts.h"
#include "workspace.h"
#include "platform/clock.h"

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
  // Clips: cut or copy the selected ones, paste them at the selected slot.
  void copyClips(bool cut);
  void pasteClips();
  int selectedColumn() const { return slot_; }
  // Files for a slot, a mask or a paired sound; the defaults ask.
  std::function<QStringList(const QString& title, const QString& filter, bool several)> chooseFiles;
  std::function<double()> chooseRate;  // of an image sequence
  // The crossfader's A and B buttons, as project.crossfaderBehaviour says.
  void crossfaderButton(char side, bool down);
  // Looks for missing media under `folder` by name; returns what it found.
  struct Relinked { int found = 0, ambiguous = 0, missing = 0; };
  Relinked relinkFrom(const QString& folder);

  ProjectState& state() { return state_; }
  double now() const { return platform::now() - origin_; }  // the clock of the transport
  EngineConnection& engine() { return engine_; }
  ClipGrid* clipGrid() const { return grid_; }
  QTabBar* deckBar() const { return deckRow_->decks(); }
  TransportBar* transportBar() const { return transport_; }
  DeckBar* deckRow() const { return deckRow_; }
  BrowserPanel* browser() const { return browser_; }
  MonitorPanel* monitors() const { return monitors_; }
  ProLinkPanel* prolinkPanel() const { return prolink_; }
  // Chooses a source for "Add source…"; the default opens the source browser.
  std::function<QString()> chooseSource;
  FilesPanel* filesPanel() const { return files_; }
  ShortcutsPanel* shortcutsPanel() const { return shortcuts_; }
  ControlOutputs* controlOutputs() const { return controlOutputs_; }
  // What a shortcut on this control drives, or "" (a click while one is learned).
  QString shortcutTarget(QWidget* widget, const QPoint& at) const;
  ConverterPanel* converterPanel() const { return converter_; }
  // An action path from a shortcut (action/column/<n>, action/clip/<id>,
  // action/layer/<id>/clear, action/deck/<id>, action/composition/clear, …).
  void runAction(const std::string& path, bool pressed);
  // Whether the clip or deck of an action is on, for feedback.
  bool actionState(const std::string& path);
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
  QSplitter* panelSplitter() const { return horizontal_; }
  // Adds an effect to the panel used last: the clip, or what the tabs show.
  bool addEffect(const QString& type, bool audio, const QString& preset = {});
  // Ableton Link. setLink replaces the session (tests never join a real one).
  void setLink(std::unique_ptr<LinkSession> session);
  void enableLink(bool on);
  // Pictures of clips are asked for as they are needed.
  void updatePictures();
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
  void stepColumn(int step);
  void stepClip(const std::string& layerId, int step);
  void configureDmx();
  void configureAudioOutput();
  double oscSentAt_ = 0;
  ControlOutputs* controlOutputs_ = nullptr;
  void applyView();  // the interface settings of the preferences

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
  DeckBar* deckRow_ = nullptr;
  TransportBar* transport_ = nullptr;
  MonitorPanel* monitors_ = nullptr;
  BrowserPanel* browser_ = nullptr;
  QLabel *clockLabel_ = nullptr, *versionLabel_ = nullptr;
  std::unique_ptr<LinkSession> link_;
  LinkState linkState_;
  double linkTempo_ = 0;  // the tempo last taken from, or given to, the session
  void followLink();
  void linkTempoChanged();
  bool clipScope_ = true;  // the clip panel was used last
  // What a clip's picture was made from, to make it again when that changed.
  QHash<QString, QByteArray> pictured_;
  QHash<QString, int> pictureTries_;
  bool pictureWaits_ = false, previewWaits_ = false, waveWaits_ = false;
  QHash<QString, QString> heard_;  // clip id -> the file whose waveform it shows
  void updateWaveforms();
  QTimer pictureTimer_, previewTimer_;
  QString previewClip_;
  double previewSince_ = 0;
  int column_ = -1, slot_ = -1;
  void importInto(const QString& layerId, int column, bool sequence);
  void addSnapshot(const QString& path);
  void triggerColumn(int column);
  void columnActions(int column, const QPoint& at);
  void deckActions(const QString& deckId, const QPoint& at);
  void showPreviewOf(const QString& clipId);
  void showEffectPreview(const QString& type, const QString& preset);
  json::Value previewEffect_;  // over the composition, instead of a clip
  void requestPreview();
  void subscribePreview();
  double outputShown_ = -1;  // when the output monitor last got a frame
  // With a live monitor the window is drawn once for each of its frames, with
  // all else that has changed: every further drawing would have to wait for
  // the display, and this thread with it.
  bool outputWaits_ = false, drawingHeld_ = false, ahead_ = false;
  QTimer heldTimer_;  // no frame came
  bool drawWindow(QEvent* request);
  std::string previewAsked_;  // the monitor.subscribe of the preview the engine has
  QString askName(const QString& title, const QString& now);
  QByteArray pictureSource(const json::Value& clip) const;
  ProLinkPanel* prolink_ = nullptr;
  FilesPanel* files_ = nullptr;
  ShortcutsPanel* shortcuts_ = nullptr;
  ConverterPanel* converter_ = nullptr;
  bool eventFilter(QObject* watched, QEvent* event) override;
  bool event(QEvent* event) override { return event->type() == QEvent::UpdateRequest ? drawWindow(event) : QMainWindow::event(event); }
  QHash<QString, QString> prepared_, preparing_;
  void prepareMedia();
  Toasts* toasts_ = nullptr;
  QTimer frameTimer_, playbackTimer_, loadTimer_;
  double origin_ = platform::now();  // of now(), on the clock the engine reads too
  double framed_ = -1;               // the engine frame the last tick was for
  void scheduleTick(double frameTime);
  std::uint64_t projectLoads_ = 0, patches_ = 0;
  // The revision of the last project.load or project.patch sent.
  double revision_ = 0;
  QString monitorTransport_;
  std::uint64_t oscMessages_ = 0;
  bool texturesPossible_ = false;
};

}  // namespace prism::ui
