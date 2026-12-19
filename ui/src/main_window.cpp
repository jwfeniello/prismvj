#include "main_window.h"

#include "property_panel.h"


#include "effect_browser.h"
#include "protocol/base64.h"
#include "texture_monitor.h"

#include <QAbstractSpinBox>
#include <QSaveFile>
#include <QMessageBox>
#include <QLabel>
#include <QEventLoop>
#include <QDirIterator>
#include <QDateTime>
#include <QApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLineEdit>

#include <QAction>
#include <QCloseEvent>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QMenuBar>
#include <QSettings>
#include <QScrollArea>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
}  // namespace

MainWindow::MainWindow(QWidget* parent, bool visible) : QMainWindow(parent) {
  setObjectName(QStringLiteral("mainWindow"));
  setWindowTitle(QStringLiteral("PrismVJ"));
  preferences_ = Preferences::read();
  clock_.start();

  monitor_ = new FrameMonitor(tr("Output"), this);
  // Shared GPU textures need Windows and a real window system (Qt's RHI on
  // D3D11); the widget that shows them must exist before the window is shown.
#ifdef _WIN32
  texturesPossible_ = visible && preferences_.monitorTextures && QGuiApplication::platformName() == QLatin1String("windows");
#else
  (void)visible;
#endif
  if (texturesPossible_) monitor_->enableTextures();
  inspector_ = new Inspector(state_, this);
  grid_ = new ClipGrid(state_, this);
  horizontal_ = new QSplitter(Qt::Horizontal, this);
  horizontal_->setObjectName(QStringLiteral("topSplitter"));
  horizontal_->addWidget(monitor_);
  // The inspector scrolls when an effect has many parameters.
  auto* inspectorScroll = new QScrollArea(this);
  inspectorScroll->setObjectName(QStringLiteral("inspectorScroll"));
  inspectorScroll->setWidgetResizable(true);
  inspectorScroll->setFrameShape(QFrame::NoFrame);
  inspectorScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  inspectorScroll->setMinimumWidth(inspector_->minimumWidth() + 16);
  inspectorScroll->setWidget(inspector_);
  horizontal_->addWidget(inspectorScroll);
  horizontal_->setStretchFactor(0, 3);
  horizontal_->setStretchFactor(1, 1);
  horizontal_->setChildrenCollapsible(false);
  vertical_ = new QSplitter(Qt::Vertical, this);
  vertical_->setObjectName(QStringLiteral("mainSplitter"));
  // The clip bank: deck tabs (and a button for a new deck) over the grid.
  auto* bank = new QWidget(this);
  bank->setObjectName(QStringLiteral("clipBank"));
  auto* bankLayout = new QVBoxLayout(bank);
  bankLayout->setContentsMargins(0, 0, 0, 0);
  bankLayout->setSpacing(0);
  auto* deckRow = new QHBoxLayout();
  decks_ = new QTabBar(bank);
  decks_->setObjectName(QStringLiteral("deckBar"));
  decks_->setExpanding(false);
  decks_->setDocumentMode(true);
  auto* addDeck = new QToolButton(bank);
  addDeck->setObjectName(QStringLiteral("addDeck"));
  addDeck->setText(QStringLiteral("+"));
  addDeck->setToolTip(tr("New deck"));
  deckRow->addWidget(decks_);
  deckRow->addWidget(addDeck);
  deckRow->addStretch(1);
  bankLayout->addLayout(deckRow);
  bankLayout->addWidget(grid_, 1);
  vertical_->addWidget(horizontal_);
  vertical_->addWidget(bank);
  vertical_->setStretchFactor(0, 3);
  vertical_->setStretchFactor(1, 2);
  vertical_->setChildrenCollapsible(false);
  // Toasts float over the panes: a QSplitter would adopt them as a pane.
  auto* central = new QWidget(this);
  central->setObjectName(QStringLiteral("central"));
  auto* centralLayout = new QVBoxLayout(central);
  centralLayout->setContentsMargins(0, 0, 0, 0);
  centralLayout->addWidget(vertical_);
  setCentralWidget(central);
  toasts_ = new Toasts(central);
  // Docks: hidden until the View menu shows them.
  prolink_ = new ProLinkPanel(engine_, this);
  prolinkDock_ = new QDockWidget(tr("Pro DJ Link"), this);
  prolinkDock_->setObjectName(QStringLiteral("prolinkDock"));
  prolinkDock_->setWidget(prolink_);
  addDockWidget(Qt::RightDockWidgetArea, prolinkDock_);
  prolinkDock_->hide();
  files_ = new FilesPanel(this);
  auto* filesDock = new QDockWidget(tr("Files"), this);
  filesDock->setObjectName(QStringLiteral("filesDock"));
  filesDock->setWidget(files_);
  addDockWidget(Qt::LeftDockWidgetArea, filesDock);
  filesDock->hide();
  connect(files_, &FilesPanel::fileChosen, this, &MainWindow::addFile);
  shortcuts_ = new ShortcutsPanel(state_, this);
  auto* shortcutsDock = new QDockWidget(tr("Shortcuts"), this);
  shortcutsDock->setObjectName(QStringLiteral("shortcutsDock"));
  shortcutsDock->setWidget(shortcuts_);
  addDockWidget(Qt::RightDockWidgetArea, shortcutsDock);
  shortcutsDock->hide();
  connect(shortcuts_, &ShortcutsPanel::message, this, [this](const QString& text) { toasts_->post(QStringLiteral("shortcut:") + text, text, 3000); });
  auto* controllersDock = new QDockWidget(tr("Controllers"), this);
  controllersDock->setObjectName(QStringLiteral("controllersDock"));
  controllersDock->setWidget(new ControllersPanel(controllers_, this));
  addDockWidget(Qt::RightDockWidgetArea, controllersDock);
  controllersDock->hide();
  connect(&controllers_, &Controllers::layerSelected, this, &MainWindow::selectLayer);
  connect(&controllers_, &Controllers::clipSelected, this, [this](const QString& layerId, const QString& clipId) {
    selectLayer(layerId);
    state_.selectedClipId = clipId.toStdString();
    inspector_->refreshClip();
  });
  connect(&controllers_, &Controllers::deckSelected, this, [this](const QString& deckId) { state_.selectDeck(deckId.toStdString()); rebuildDecks(); });
  converter_ = new ConverterPanel(this);
  auto* converterDock = new QDockWidget(tr("HAP Converter"), this);
  converterDock->setObjectName(QStringLiteral("converterDock"));
  converterDock->setWidget(converter_);
  addDockWidget(Qt::RightDockWidgetArea, converterDock);
  converterDock->hide();
  connect(converter_, &ConverterPanel::message, this, [this](const QString& text) { toasts_->post(QStringLiteral("converter:") + text, text, 4000); });
  connect(converter_, &ConverterPanel::converted, this, [this](const QString& path) { toasts_->post(QStringLiteral("converted:") + path, tr("Converted %1").arg(QFileInfo(path).fileName()), 4000); });
  connect(&IsfLibrary::instance(), &IsfLibrary::changed, this, [this](const json::Value& defined, const QStringList& removed) {
    defineShaders(defined);
    if (!removed.isEmpty() && engine_.connected()) {
      json::Array ids;
      for (const QString& id : removed) ids.push_back(id.toStdString());
      engine_.request(protocol::Command::FxRemove, json::Object{{"ids", ids}});
    }
    if (!removed.isEmpty()) loadTimer_.start();
  });
  connect(&midi_, &MidiIo::message, this, &MainWindow::handleMidi);
  connect(shortcuts_, &ShortcutsPanel::midiWanted, this, [this] { enableMidi(); });
  midiClock_.enabled = preferences_.midiClockSync;
  if (preferences_.midiInput || preferences_.midiClockSync) enableMidi();
  // Shaders imported in earlier sessions; the engine gets them once it is up.
  for (const IsfLibrary::Result& result : IsfLibrary::instance().restore())
    if (!result.error.isEmpty()) toasts_->post(QStringLiteral("isf:") + result.path, tr("ISF %1: %2").arg(QFileInfo(result.path).fileName(), result.error));
  qApp->installEventFilter(this);
  connect(prolink_, &ProLinkPanel::problem, this, [this](const QString& key, const QString& message) { toasts_->post(key, message); });
  statusBar()->showMessage(tr("Engine not running"));
  masterMeter_ = new LevelMeter(this);
  masterMeter_->setObjectName(QStringLiteral("masterMeter"));
  masterMeter_->setToolTip(tr("Master level"));
  masterMeter_->setFixedWidth(160);
  recordingLabel_ = new QLabel(this);
  recordingLabel_->setObjectName(QStringLiteral("recordingLabel"));
  recordingLabel_->setStyleSheet(QStringLiteral("color:#d03030;font-weight:bold"));
  recordingLabel_->hide();
  statusBar()->addPermanentWidget(recordingLabel_);
  timecodeLabel_ = new QLabel(this);
  timecodeLabel_->setObjectName(QStringLiteral("timecodeLabel"));
  timecodeLabel_->hide();
  statusBar()->addPermanentWidget(timecodeLabel_);
  statusBar()->addPermanentWidget(masterMeter_);
  setMinimumSize(800, 500);
  resize(1360, 900);
  QSettings settings;
  restoreGeometry(settings.value(QStringLiteral("window/geometry")).toByteArray());
  vertical_->restoreState(settings.value(QStringLiteral("window/main")).toByteArray());
  horizontal_->restoreState(settings.value(QStringLiteral("window/top")).toByteArray());
  buildMenus();

  connect(&state_, &ProjectState::historyChanged, this, [this] { undo_->setEnabled(state_.canUndo()); redo_->setEnabled(state_.canRedo()); });
  connect(&state_, &ProjectState::dirtyChanged, this, &QWidget::setWindowModified);
  recoveryTimer_.setSingleShot(true);
  recoveryTimer_.setInterval(800);
  connect(&recoveryTimer_, &QTimer::timeout, this, &MainWindow::writeRecovery);
  for (const auto signal : {&ProjectState::edited, &ProjectState::projectChanged})
    connect(&state_, signal, this, [this] { if (!recoveryPath_.isEmpty() && state_.dirty()) recoveryTimer_.start(); });
  controllers_.isRecording = [this] { return recording(); };
  connect(&controllers_, &Controllers::recordToggled, this, &MainWindow::toggleRecording);
  connect(inspector_->clipProperties(), &PropertyPanel::relinkRequested, this, [this](const QString& clipId) {
    QFileDialog::Options options;
    if (!nativeDialogsAllowed()) options |= QFileDialog::DontUseNativeDialog;
    const QString path = QFileDialog::getOpenFileName(this, tr("Replace the clip's file"), QString(), QString(), nullptr, options);
    if (!path.isEmpty()) state_.relink({{clipId.toStdString(), QDir::toNativeSeparators(path).toStdString()}});
  });
  for (PropertyPanel* panel : {inspector_->clipProperties(), inspector_->layerProperties(), inspector_->groupProperties(), inspector_->compositionProperties()})
    connect(panel, &PropertyPanel::problem, this, &MainWindow::report);
  connect(inspector_->clipProperties(), &PropertyPanel::snapshotRequested, this, &MainWindow::saveClipSnapshot);
  connect(inspector_->compositionProperties(), &PropertyPanel::crossfaderButton, this, &MainWindow::crossfaderButton);
  inspector_->clipProperties()->findLiveSources = [this](std::function<void(const json::Value&)> found) {
    if (engine_.connected()) engine_.request(protocol::Command::LiveSources, json::Object{}, [found](bool ok, const json::Value& reply, const QString&) { if (ok) found(reply); });
  };
  setProjectPath(QString());
  connect(&state_, &ProjectState::structureChanged, this, [this] {
    rebuildDecks();
    shortcuts_->refreshTargets();
    shortcuts_->refresh();
    grid_->rebuild();
    inspector_->refresh();
    inspector_->effects()->refresh();
    inspector_->layerAudio()->effects()->refresh();
    inspector_->refreshComposition();
    inspector_->refreshClip();
    inspector_->refreshGroup();
  });
  connect(&state_, &ProjectState::deckChanged, inspector_, &Inspector::refreshClip);
  for (EffectStack* stack : inspector_->stacks()) connect(stack, &EffectStack::problem, this, [this](const QString& message) { report(message); });
  connect(&state_, &ProjectState::deckChanged, grid_, &ClipGrid::rebuild);
  connect(decks_, &QTabBar::currentChanged, this, [this](int index) {
    if (index >= 0) state_.selectDeck(decks_->tabData(index).toString().toStdString());
  });
  connect(addDeck, &QToolButton::clicked, this, [this] { report(state_.addDeck()); });
  connect(grid_, &ClipGrid::layerAdd, this, [this](int index) { report(state_.addLayer(index)); });
  connect(grid_, &ClipGrid::layerDuplicate, this, [this](const QString& id) { report(state_.duplicateLayer(id.toStdString())); });
  connect(grid_, &ClipGrid::layerMove, this, [this](const QString& id, int index) { report(state_.moveLayer(id.toStdString(), index)); });
  connect(grid_, &ClipGrid::layerRemove, this, [this](const QString& id) { report(state_.removeLayer(id.toStdString())); });
  connect(&state_, &ProjectState::slotsChanged, grid_, &ClipGrid::rebuild);
  connect(grid_, &ClipGrid::groupCreate, this, [this](const QString& id) { report(state_.createGroup(id.toStdString())); });
  connect(grid_, &ClipGrid::groupJoin, this, [this](const QString& id, const QString& group) { report(state_.joinGroup(id.toStdString(), group.toStdString())); });
  connect(grid_, &ClipGrid::groupLeave, this, [this](const QString& id) { report(state_.leaveGroup(id.toStdString())); });
  connect(grid_, &ClipGrid::groupDissolve, this, [this](const QString& group) { report(state_.ungroup(group.toStdString())); });
  connect(&state_, &ProjectState::slotsChanged, this, &MainWindow::prepareMedia);
  connect(&state_, &ProjectState::projectChanged, this, &MainWindow::prepareMedia);
  chooseSource = [this] {
    EffectBrowser browser(this, logic::Registry::Kind::Source);
    return browser.exec() == QDialog::Accepted ? browser.chosen() : QString();
  };
  connect(grid_, &ClipGrid::sourceRequested, this, [this](const QString& layerId, int column) {
    const QString source = chooseSource ? chooseSource() : QString();
    if (source.isEmpty()) return;
    QString error;
    if (state_.placeSource(layerId.toStdString(), column, source.toStdString(), &error).empty()) report(error);
  });
  connect(grid_, &ClipGrid::clipRemove, this, [this](const QString& layerId, int column) { state_.removeClip(layerId.toStdString(), column); });
  connect(&state_, &ProjectState::projectChanged, this, [this] { loadTimer_.start(); });
  connect(&state_, &ProjectState::edited, inspector_, &Inspector::refresh);
  connect(&state_, &ProjectState::playbackChanged, grid_, &ClipGrid::refreshPlayback);
  connect(grid_, &ClipGrid::clipTriggered, this, [this](const QString& layerId, const QString& clipId) {
    state_.trigger(layerId.toStdString(), clipId.toStdString(), now());
    state_.selectedClipId = clipId.toStdString();
    inspector_->refreshClip();
  });
  connect(grid_, &ClipGrid::layerCleared, this, [this](const QString& layerId) {
    state_.stopLayer(layerId.toStdString());
    state_.selectedClipId.clear();
    inspector_->refreshClip();
  });
  connect(grid_, &ClipGrid::layerSelected, this, &MainWindow::selectLayer);
  connect(&engine_, &EngineConnection::event, this, [this](int type, const json::Value& body) {
    if (type == static_cast<int>(protocol::Event::Error)) toasts_->post(text(body.find("key")), text(body.find("message")));
    else if (type == static_cast<int>(protocol::Event::ProjectResync)) sendProject();
    else if (type == static_cast<int>(protocol::Event::MonitorFrame) && monitor_->textures()) monitor_->textures()->present(body);
    else if (type == static_cast<int>(protocol::Event::OscMessage)) handleOsc(body);
    else if (type == static_cast<int>(protocol::Event::DmxInput)) handleDmx(body);
    else if (type == static_cast<int>(protocol::Event::DisplaysChanged)) setDisplays(body.find("displays"));
    else if (type == static_cast<int>(protocol::Event::RecordFinished)) recordingFinished(body);
    else if (type == static_cast<int>(protocol::Event::OutputClosed)) {
      // Escape or the close button in an output window.
      toasts_->post(QStringLiteral("output-closed"), tr("An output window was closed. Turn \"Outputs on\" off and on to open it again."), 6000);
    }
  });
  connect(&engine_, &EngineConnection::disconnected, this, [this](const QString& reason) {
    statusBar()->showMessage(reason);
    toasts_->post(QStringLiteral("engine-disconnected"), reason);
    status_.close();
    masterMeter_->clear();
    previewPending_ = false;
    if (recording()) {
      const QFileInfo target(recordingPath_);
      recordingFinished(json::Object{{"error", tr("The engine stopped. What it recorded is in %1.").arg(QDir::toNativeSeparators(target.dir().filePath(QStringLiteral(".%1.part").arg(target.fileName())))).toStdString()}});
    }
  });

  // project.load for a new project (at most every 40 ms); edits go out as one
  // project.patch per display frame, before its transport.frame.
  loadTimer_.setSingleShot(true);
  loadTimer_.setInterval(40);
  connect(&loadTimer_, &QTimer::timeout, this, &MainWindow::sendProject);
  frameTimer_.setInterval(16);
  frameTimer_.setTimerType(Qt::PreciseTimer);
  connect(&frameTimer_, &QTimer::timeout, this, &MainWindow::tick);
  playbackTimer_.setInterval(100);
  connect(&playbackTimer_, &QTimer::timeout, grid_, &ClipGrid::refreshPlayback);
  frameTimer_.start();
  playbackTimer_.start();
  state_.reset();
}

MainWindow::~MainWindow() {
  if (midi_.enabled()) controllers_.blank();  // lights off
  frameTimer_.stop();
  playbackTimer_.stop();
  loadTimer_.stop();
  engine_.stop();
  // The panes hold references to state_: delete them while it exists (QWidget's
  // destructor would delete them after the members, and closing the window
  // still sends them focus changes).
  delete takeCentralWidget();
}

void MainWindow::buildMenus() {
  QMenu* file = menuBar()->addMenu(tr("&File"));
  file->addAction(tr("&New project"), QKeySequence::New, this, [this] { if (confirmDiscard()) newProject(); });
  file->addAction(tr("&Open project…"), QKeySequence::Open, this, [this] {
    QFileDialog::Options options;
    if (!nativeDialogsAllowed()) options |= QFileDialog::DontUseNativeDialog;
    const QString path = QFileDialog::getOpenFileName(this, tr("Open project"), QString(), tr("PrismVJ projects (*.prismvj *.json)"), nullptr, options);
    QString error;
    if (!path.isEmpty() && confirmDiscard() && !openProject(path, &error)) toasts_->post(QStringLiteral("open:") + error, error);
  });
  file->addAction(tr("&Save"), QKeySequence::Save, this, [this] { save(); });
  file->addAction(tr("Save project &as…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S), this, [this] { saveAs(); });
  file->addAction(tr("Find &missing media…"), this, [this] {
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Look for missing media in"));
    if (folder.isEmpty()) return;
    const Relinked result = relinkFrom(folder);
    toasts_->post(QStringLiteral("relink"), result.found + result.ambiguous + result.missing == 0 ? tr("No media is missing.")
                                                : tr("Found %1. Still missing: %2. Several candidates (use Replace on the clip): %3.").arg(result.found).arg(result.missing).arg(result.ambiguous), 8000);
  });
  file->addSeparator();
  file->addAction(tr("&Quit"), QKeySequence::Quit, this, &QWidget::close);
  QMenu* edit = menuBar()->addMenu(tr("&Edit"));
  undo_ = edit->addAction(tr("&Undo"), QKeySequence::Undo, this, [this] { state_.undo(); });
  redo_ = edit->addAction(tr("&Redo"), QKeySequence::Redo, this, [this] { state_.redo(); });
  undo_->setEnabled(false);
  redo_->setEnabled(false);
  edit->addSeparator();
  edit->addAction(tr("&Preferences…"), QKeySequence::Preferences, this, &MainWindow::showPreferences);
  QMenu* outputMenu = menuBar()->addMenu(tr("&Output"));
  outputMenu->addAction(tr("&Advanced Output…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A), this, &MainWindow::showOutputEditor);
  outputMenu->addSeparator();
  record_ = outputMenu->addAction(tr("&Record"), QKeySequence(Qt::CTRL | Qt::Key_R), this, &MainWindow::toggleRecording);
  record_->setCheckable(true);
  outputMenu->addAction(tr("Save a &snapshot"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P), this, &MainWindow::saveSnapshot);
  outputMenu->addSeparator();
  for (auto [action, label, key] : {std::tuple{&sendSpout_, tr("Send the composition over S&pout"), "share/spout"}, {&sendNdi_, tr("Send the composition over &NDI®"), "share/ndi"}}) {
    *action = outputMenu->addAction(label);
    (*action)->setCheckable(true);
    (*action)->setChecked(QSettings().value(QLatin1String(key)).toBool());
    connect(*action, &QAction::toggled, this, [this, key = QString::fromLatin1(key)](bool on) { QSettings().setValue(key, on); configureShare(); });
  }
  QMenu* view = menuBar()->addMenu(tr("&View"));
  view->addAction(findChild<QDockWidget*>(QStringLiteral("filesDock"))->toggleViewAction());
  view->addAction(prolinkDock_->toggleViewAction());
  view->addAction(findChild<QDockWidget*>(QStringLiteral("shortcutsDock"))->toggleViewAction());
  view->addAction(findChild<QDockWidget*>(QStringLiteral("converterDock"))->toggleViewAction());
  view->addAction(findChild<QDockWidget*>(QStringLiteral("controllersDock"))->toggleViewAction());
  view->addAction(tr("&Reset layout"), this, [this] {
    vertical_->setSizes({vertical_->height() * 3 / 5, vertical_->height() * 2 / 5});
    horizontal_->setSizes({horizontal_->width() * 3 / 4, horizontal_->width() / 4});
  });
}

bool MainWindow::connectEngine(const EngineConnection::Options& options, QString* error) {
  statusBar()->showMessage(tr("Starting the engine…"));
  if (!engine_.start(options, error)) {
    statusBar()->showMessage(tr("Engine not running"));
    return false;
  }
  const json::Value& hello = engine_.hello();
  statusBar()->showMessage(tr("Engine %1 (%2 %3)").arg(text(hello.find("engine")), text(hello.find("backend")), text(hello.find("adapter"))));
  QString problem;
  // A WARP engine's textures live on another adapter than Qt's device: use the ring then.
  const bool textures = texturesPossible_ && options.adapter != QLatin1String("software");
  const json::Value subscribed = engine_.requestSync(protocol::Command::MonitorSubscribe,
                                                     json::Object{{"view", "program"}, {"maxRate", preferences_.monitorRate}, {"transport", textures ? "texture" : "ring"}}, &problem);
  const json::Value* transport = subscribed.find("transport");
  monitorTransport_ = transport && transport->isString() ? QString::fromStdString(transport->asString()) : QStringLiteral("ring");
  if (!problem.isEmpty()) toasts_->post(QStringLiteral("monitor:") + problem, tr("Program monitor: %1").arg(problem));
  if (monitorTransport_ == QLatin1String("texture")) {
    TextureMonitor* texture = monitor_->enableTextures();
    texture->release = [this](int slot) { engine_.send(protocol::Command::MonitorRelease, json::Object{{"slot", slot}}); };
  } else {
    monitor_->disableTextures();
    if (!monitor_->open(engine_.framesName(), &problem)) toasts_->post(QStringLiteral("monitor-ring"), tr("Program monitor: %1").arg(problem));
  }
  subscribed_.clear();  // a new engine knows no subscriptions
  if (!status_.open(engine_.statusName(), &problem)) toasts_->post(QStringLiteral("engine-status"), tr("Level meters: %1").arg(problem));
  defineShaders(IsfLibrary::instance().defineBody());
  sendProject();
  prepared_.clear();
  prepareMedia();
  // The displays outputs can go to, now and when they change.
  engine_.request(protocol::Command::DisplaysQuery, json::Object{}, [this](bool ok, const json::Value& reply, const QString&) { if (ok) setDisplays(reply.find("displays")); });
  // A restarted engine opens the outputs that were on.
  if (outputsOn_) engine_.request(protocol::Command::OutputOpen, json::Object{{"screens", "all"}});
  // Audio output from Preferences.
  if (preferences_.audioOutput)
    engine_.request(protocol::Command::AudioConfig, json::Object{{"outputDevice", "default"}}, [this](bool ok, const json::Value&, const QString& error) {
      if (!ok) toasts_->post(QStringLiteral("audio-output"), tr("Audio output: %1").arg(error));
    });
  configureInputs();
  if (sendSpout_->isChecked() || sendNdi_->isChecked()) configureShare();
  // OSC and DMX inputs from Preferences.
  if (preferences_.oscInput) {
    engine_.request(protocol::Command::OscInput, json::Object{{"port", preferences_.oscPort}}, [this](bool ok, const json::Value&, const QString& error) {
      if (!ok) toasts_->post(QStringLiteral("osc-input"), error);
    });
  }
  if (preferences_.dmxInput) {
    engine_.request(protocol::Command::DmxInput, json::Object{{"protocol", preferences_.dmxProtocol.toStdString()}}, [this](bool ok, const json::Value&, const QString& error) {
      if (!ok) toasts_->post(QStringLiteral("dmx-input"), error);
    });
  }
  return true;
}

// Imported ISF shaders go to the engine before any project that uses them.
void MainWindow::defineShaders(const json::Value& body) {
  const json::Value* definitions = body.find("definitions");
  if (!engine_.connected() || !definitions || definitions->asArray().empty()) return;
  engine_.request(protocol::Command::FxDefine, body, [this](bool ok, const json::Value& reply, const QString& error) {
    if (!ok) { toasts_->post(QStringLiteral("fx.define:") + error, tr("The engine refused the imported shaders: %1").arg(error)); return; }
    const json::Value* refused = reply.find("refused");
    if (refused && refused->isArray())
      for (const json::Value& item : refused->asArray()) {
        const QString id = text(item.find("id")), message = text(item.find("error"));
        toasts_->post(QStringLiteral("fx.define:") + id, tr("Shader %1: %2").arg(id, message));
      }
  });
}

void MainWindow::sendProject() {
  if (!engine_.connected()) return;
  ++projectLoads_;
  state_.takeOps();  // the whole project goes out
  revision_ += 1;
  engine_.request(protocol::Command::ProjectLoad, json::Object{{"project", state_.serialized()}, {"revision", revision_}}, [this](bool ok, const json::Value&, const QString& error) {
    if (!ok) toasts_->post(QStringLiteral("project.load:") + error, tr("The engine refused the project: %1").arg(error));
  });
}

// media.prepare for every image and movie clip the engine has not decoded yet
// (LiveEngine.prepare); errors become toasts.
void MainWindow::prepareMedia() {
  if (!engine_.connected()) return;
  for (const json::Value& clip : state_.mediaClips()) {
    const QString id = QString::fromStdString(clip.find("id")->asString()), path = QString::fromStdString(clip.find("path")->asString());
    if (prepared_.value(id) == path || preparing_.value(id) == path) continue;
    preparing_[id] = path;
    engine_.request(protocol::Command::MediaPrepare, json::Object{{"clip", clip}}, [this, id, path](bool ok, const json::Value& info, const QString& error) {
      preparing_.remove(id);
      if (ok) {
        prepared_[id] = path;
        // A clip just placed takes the file's length; a loaded project keeps its own.
        if (placed_.remove(id)) state_.setMediaInfo(id.toStdString(), info);
      }
      else toasts_->post(QStringLiteral("media:") + path, tr("Cannot open %1: %2").arg(QFileInfo(path).fileName(), error));
    });
  }
}

void MainWindow::addFile(const QString& path) {
  const std::string layerId = state_.selectedLayerId.toStdString();
  QString error;
  const std::string id = state_.placeMedia(layerId, state_.firstEmptySlot(layerId), FilesPanel::kindOf(path).toStdString(), QDir::toNativeSeparators(path).toStdString(),
                                           QFileInfo(path).completeBaseName().toStdString(), &error);
  if (id.empty()) report(error);
  else placed_.insert(QString::fromStdString(id));
}

void MainWindow::sendPatch() {
  std::vector<json::Value> ops = state_.takeOps();
  if (ops.empty() || !engine_.connected()) return;
  json::Array list(std::make_move_iterator(ops.begin()), std::make_move_iterator(ops.end()));
  const double base = revision_;
  revision_ += 1;
  ++patches_;
  // A refused patch comes with a project.resync event, which sends project.load.
  engine_.request(protocol::Command::ProjectPatch, json::Object{{"base", base}, {"revision", revision_}, {"ops", list}});
}

void MainWindow::tick() {
  if (fade_) {
    const Fade fade = *fade_;
    const double amount = std::min(1.0, (now() - fade.start) / fade.seconds);
    state_.setOwnerProperty("", "composition", "crossfader", fade.from + (fade.to - fade.from) * amount);
    if (amount >= 1) fade_.reset();
  }
  if (recording() && !recordingStops_) {
    const int seconds = static_cast<int>(now() - recordingSince_);
    recordingLabel_->setText(QStringLiteral("● %1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0')));
  }
  // MIDI feedback: values that changed go back to the controllers.
  if (midi_.enabled())
    for (const auto& message : state_.midiFeedback()) midi_.send(QString::fromStdString(message.device), message.bytes);
  if (midi_.enabled() && now() - ledsAt_ > 0.03) { ledsAt_ = now(); controllers_.sync(); }
  if (!engine_.connected()) return;
  if (!loadTimer_.isActive()) sendPatch();
  // Levels of the engine's last frame: meters, and the spectra Audio Analysis reads.
  if (std::optional<Levels> levels = status_.read()) {
    const auto show = [&](LevelMeter* meter, const std::string& id) {
      const auto found = levels->meters.find(id);
      const Levels::Meter level = found != levels->meters.end() ? found->second : Levels::Meter{};
      meter->setLevels(level.peak, level.rms);
    };
    show(masterMeter_, "");
    show(inspector_->compositionAudio()->meter(), "");
    show(inspector_->layerAudio()->meter(), state_.selectedLayerId.toStdString());
    state_.setSpectra(std::move(levels->spectra));
    timecodeLabel_->setVisible(levels->timecode.has_value());
    if (levels->timecode) {
      timecodeLabel_->setText(levels->timecode->locked ? tr("TC %1").arg(levels->timecode->label) : tr("TC —"));
      inspector_->clipProperties()->timecodeFps = levels->timecode->fps;
      if (levels->timecode->locked) state_.followTimecode(levels->timecode->seconds);
    }
  }
  engine_.send(protocol::Command::TransportFrame, state_.transportFrame(now()));
  if (state_.spectrumRequests() != subscribed_) {
    subscribed_ = state_.spectrumRequests();
    json::Array sources;
    for (const auto& [source, id] : subscribed_) sources.push_back(json::Object{{"source", source}, {"id", id}});
    engine_.request(protocol::Command::SpectrumSubscribe, json::Object{{"sources", sources}});
  }
}

void MainWindow::selectLayer(const QString& layerId) {
  if (state_.selectedLayerId != layerId) state_.selectedClipId.clear();
  state_.selectedLayerId = layerId;
  inspector_->refresh();
  inspector_->effects()->refresh();
    inspector_->layerAudio()->effects()->refresh();
    inspector_->refreshComposition();
  inspector_->refreshClip();
  inspector_->refreshGroup();
  shortcuts_->refreshTargets();
}

void MainWindow::newProject() {
  state_.reset();
  setProjectPath(QString());
  dropRecovery();
}

void MainWindow::setProjectPath(const QString& path) {
  projectPath_ = path;
  setWindowTitle(tr("%1[*] - PrismVJ").arg(path.isEmpty() ? tr("Untitled") : QFileInfo(path).completeBaseName()));
  setWindowModified(state_.dirty());
}

bool MainWindow::save() {
  if (projectPath_.isEmpty()) return saveAs();
  QString error;
  if (saveProject(projectPath_, &error)) {
    statusBar()->showMessage(tr("Saved %1").arg(QDir::toNativeSeparators(projectPath_)), 4000);
    return true;
  }
  toasts_->post(QStringLiteral("save:") + error, tr("Not saved: %1").arg(error));
  return false;
}

bool MainWindow::saveAs() {
  QFileDialog::Options options;
  if (!nativeDialogsAllowed()) options |= QFileDialog::DontUseNativeDialog;
  QString path = QFileDialog::getSaveFileName(this, tr("Save project"), projectPath_.isEmpty() ? QStringLiteral("project.prismvj") : projectPath_, tr("PrismVJ projects (*.prismvj *.json)"), nullptr, options);
  if (path.isEmpty()) return false;
  if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".prismvj");
  QString error;
  if (saveProject(path, &error)) return true;
  toasts_->post(QStringLiteral("save:") + error, tr("Not saved: %1").arg(error));
  return false;
}

bool MainWindow::confirmDiscard() {
  if (!state_.dirty()) return true;
  Choice choice = Choice::Discard;
  if (askToSave) choice = askToSave();
  else if (isVisible() && nativeDialogsAllowed()) {
    const auto answer = QMessageBox::question(this, tr("PrismVJ"), tr("Save the changes to this project?"), QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    choice = answer == QMessageBox::Save ? Choice::Save : answer == QMessageBox::Discard ? Choice::Discard : Choice::Cancel;
  }
  return choice == Choice::Save ? save() : choice == Choice::Discard;
}

// ---------------------------------------------------------------- recovery

void MainWindow::enableRecovery(const QString& path) {
  recoveryPath_ = path;
  QFile file(path);
  if (!file.exists() || !file.open(QIODevice::ReadOnly)) return;
  const std::string kept = file.readAll().toStdString();
  file.close();
  const bool yes = askToRecover ? askToRecover()
                                : isVisible() && nativeDialogsAllowed() &&
                                      QMessageBox::question(this, tr("PrismVJ"), tr("PrismVJ did not close properly. Open the project as it was then?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes;
  if (!yes) { dropRecovery(); return; }
  try {
    state_.load(json::parse(kept));
    setProjectPath(QString());
    state_.setDirty(true);
  } catch (const std::exception& problem) {
    toasts_->post(QStringLiteral("recovery"), tr("The recovered project cannot be read: %1").arg(QString::fromUtf8(problem.what())));
  }
}

void MainWindow::writeRecovery() {
  if (recoveryPath_.isEmpty() || !state_.dirty()) return;
  QDir().mkpath(QFileInfo(recoveryPath_).absolutePath());
  QSaveFile file(recoveryPath_);
  const std::string body = json::serialize(state_.serialized());
  if (!file.open(QIODevice::WriteOnly) || file.write(body.data(), static_cast<qint64>(body.size())) != static_cast<qint64>(body.size()) || !file.commit())
    toasts_->post(QStringLiteral("recovery"), tr("The recovery copy could not be written: %1").arg(file.errorString()));
}

void MainWindow::dropRecovery() {
  recoveryTimer_.stop();
  if (!recoveryPath_.isEmpty()) QFile::remove(recoveryPath_);
}

// ---------------------------------------------------------------- recording and snapshots

void MainWindow::toggleRecording() {
  record_->setChecked(recording());
  if (!engine_.connected()) { toasts_->post(QStringLiteral("record"), tr("The engine is not running."), 3000); return; }
  if (recording()) {
    if (recordingStops_) return;
    recordingStops_ = true;
    recordingLabel_->setText(tr("Saving…"));
    engine_.request(protocol::Command::RecordStop, json::Object{}, [this](bool ok, const json::Value&, const QString& error) { if (!ok) recordingFinished(json::Object{{"error", error.toStdString()}}); });
    return;
  }
  const QDir folder(preferences_.mediaFolder());
  QDir().mkpath(folder.absolutePath());
  const QString name = QStringLiteral("PrismVJ %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")));
  const QString extension = preferences_.recordFormat == QLatin1String("h264") ? QStringLiteral(".mp4") : QStringLiteral(".mov");
  QString path = folder.filePath(name + extension);
  for (int n = 2; QFileInfo::exists(path); ++n) path = folder.filePath(QStringLiteral("%1 %2%3").arg(name).arg(n).arg(extension));
  path = QDir::toNativeSeparators(path);
  recordingPath_ = path;
  recordingStops_ = false;
  recordingSince_ = now();
  record_->setChecked(true);
  recordingLabel_->setText(QStringLiteral("● 0:00"));
  recordingLabel_->show();
  engine_.request(protocol::Command::RecordStart, json::Object{{"path", path.toStdString()}, {"format", preferences_.recordFormat.toStdString()}, {"fps", preferences_.recordFps}},
                  [this](bool ok, const json::Value&, const QString& error) { if (!ok) recordingFinished(json::Object{{"error", tr("It did not start: %1").arg(error).toStdString()}}); });
}

void MainWindow::recordingFinished(const json::Value& body) {
  if (!recording()) return;
  const QString path = recordingPath_, error = text(body.find("error"));
  recordingPath_.clear();
  recordingStops_ = false;
  record_->setChecked(false);
  recordingLabel_->hide();
  const json::Value* dropped = body.find("dropped");
  const double lost = dropped && dropped->isNumber() ? dropped->asNumber() : 0;
  if (!error.isEmpty()) toasts_->post(QStringLiteral("record"), tr("Recording: %1").arg(error), 10000);
  else if (lost > 0) toasts_->post(QStringLiteral("recorded"), tr("Recorded %1. %2 frames were skipped because encoding could not keep up.").arg(path).arg(lost), 10000);
  else toasts_->post(QStringLiteral("recorded"), tr("Recorded %1").arg(path), 6000);
  emit recorded(path, error);
}

void MainWindow::saveSnapshot() {
  if (!engine_.connected()) { toasts_->post(QStringLiteral("snapshot"), tr("The engine is not running."), 3000); return; }
  const QString path = QDir::toNativeSeparators(QDir(preferences_.mediaFolder()).filePath(QStringLiteral("PrismVJ %1.png").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss-zzz")))));
  engine_.request(protocol::Command::Snapshot, json::Object{{"path", path.toStdString()}}, [this, path](bool ok, const json::Value&, const QString& error) {
    toasts_->post(QStringLiteral("snapshot"), ok ? tr("Saved %1").arg(path) : tr("Snapshot: %1").arg(error), 5000);
    if (ok) emit snapshotSaved(path);
  });
}

void MainWindow::saveClipSnapshot(const QString& clipId) {
  if (!engine_.connected()) { toasts_->post(QStringLiteral("snapshot"), tr("The engine is not running."), 3000); return; }
  const std::string layerId = state_.selectedLayerId.toStdString(), id = clipId.toStdString();
  const json::Value* clip = state_.clip(layerId, id);
  if (!clip) return;
  const auto number = [&](const char* key, double fallback) { const json::Value* v = clip->find(key); return v && v->isNumber() ? v->asNumber() : fallback; };
  const double time = state_.clipPosition(layerId, id).value_or(number("inPoint", 0)) * number("duration", 1);
  const QString path = QDir::toNativeSeparators(QDir(preferences_.mediaFolder()).filePath(QStringLiteral("PrismVJ clip %1.png").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss-zzz")))));
  sendPatch();
  engine_.request(protocol::Command::Snapshot, json::Object{{"path", path.toStdString()}, {"kind", "clip"}, {"clipId", id}, {"time", time}}, [this, path](bool ok, const json::Value&, const QString& error) {
    toasts_->post(QStringLiteral("snapshot"), ok ? tr("Saved %1").arg(path) : tr("Snapshot: %1").arg(error), 5000);
    if (ok) emit snapshotSaved(path);
  });
}

// ---------------------------------------------------------------- crossfader buttons, inputs, senders

void MainWindow::crossfaderButton(char side, bool down) {
  const double target = side == 'A' ? 0 : 1;
  const json::Value *mode = state_.project().find("crossfaderBehaviour"), *current = state_.project().find("crossfader"), *bpm = state_.project().find("bpm");
  const std::string behaviour = mode && mode->isString() ? mode->asString() : "fade";
  const double value = current && current->isNumber() ? current->asNumber() : 0.5;
  if (!down) {
    if (behaviour == "cut" && crossfaderHeld_ == side && crossfaderReturn_) { setCrossfader(*crossfaderReturn_); crossfaderReturn_.reset(); }
    crossfaderHeld_ = 0;
    return;
  }
  if (crossfaderHeld_ == side) return;
  crossfaderHeld_ = side;
  if (behaviour == "fade") fade_ = Fade{value, target, now(), 4 * 60 / std::max(20.0, bpm && bpm->isNumber() ? bpm->asNumber() : 120)};
  else if (behaviour == "jump") setCrossfader(target);
  else if (behaviour == "jump-return" && std::abs(value - target) < 1e-6 && crossfaderReturn_) { setCrossfader(*crossfaderReturn_); crossfaderReturn_.reset(); }
  else { crossfaderReturn_ = value; setCrossfader(target); }
}

// The audio inputs of Preferences; none is open unless one is chosen there.
void MainWindow::configureInputs() {
  if (!engine_.connected()) return;
  const auto ask = [this](const char* key, const json::Value& value) {
    engine_.request(protocol::Command::AudioConfig, json::Object{{key, value}}, [this](bool ok, const json::Value&, const QString& error) { if (!ok) toasts_->post(QStringLiteral("input:") + error, error); });
  };
  ask("externalInput", preferences_.externalInput.isEmpty() ? json::Value() : json::Value(preferences_.externalInput.toStdString()));
  ask("timecodeInput", preferences_.timecodeInput.isEmpty() ? json::Value()
                                                             : json::Value(json::Object{{"device", preferences_.timecodeInput.toStdString()}, {"channel", preferences_.timecodeChannel - 1},
                                                                                        {"fps", preferences_.timecodeFps > 0 ? json::Value(preferences_.timecodeFps) : json::Value("auto")}}));
}

// The composition as a Spout and an NDI source named PrismVJ.
void MainWindow::configureShare() {
  if (!engine_.connected()) return;
  for (auto [action, key] : {std::pair{sendSpout_, "spout"}, {sendNdi_, "ndi"}})
    engine_.request(protocol::Command::ShareConfig, json::Object{{key, json::Object{{"enabled", action->isChecked()}, {"name", "PrismVJ"}}}}, [this, action = action](bool ok, const json::Value&, const QString& error) {
      if (ok) return;
      toasts_->post(QStringLiteral("share:") + error, error);
      action->setChecked(false);
    });
}

// ---------------------------------------------------------------- missing media

MainWindow::Relinked MainWindow::relinkFrom(const QString& folder) {
  Relinked out;
  std::map<QString, QStringList> wanted;  // lower-case name -> files found with it
  std::vector<std::pair<std::string, QString>> missing;
  for (const json::Value& clip : state_.mediaClips()) {
    const QString path = QDir::fromNativeSeparators(text(clip.find("path")));
    if (QFileInfo::exists(path)) continue;
    missing.push_back({clip.find("id")->asString(), path});
    wanted[QFileInfo(path).fileName().toLower()];
  }
  if (missing.empty()) return out;
  QDirIterator files(folder, QDir::Files, QDirIterator::Subdirectories);
  for (int seen = 0; files.hasNext() && seen < 200000; ++seen) {
    files.next();
    if (const auto found = wanted.find(files.fileName().toLower()); found != wanted.end()) found->second << files.filePath();
  }
  // Several files with the name: the one in the most similar folders, if one stands out.
  const auto common = [](const QString& a, const QString& b) {
    const QStringList one = a.toLower().split(QLatin1Char('/')), two = b.toLower().split(QLatin1Char('/'));
    int n = 0;
    while (n < one.size() && n < two.size() && one[one.size() - 1 - n] == two[two.size() - 1 - n]) ++n;
    return n;
  };
  std::map<std::string, std::string> paths;
  for (const auto& [id, path] : missing) {
    const QStringList& found = wanted[QFileInfo(path).fileName().toLower()];
    int best = 0, count = 0;
    QString chosen;
    for (const QString& candidate : found) {
      const int score = common(candidate, path);
      if (score > best) { best = score; count = 1; chosen = candidate; }
      else if (score == best) ++count;
    }
    if (found.isEmpty()) ++out.missing;
    else if (count > 1) ++out.ambiguous;
    else { paths[id] = QDir::toNativeSeparators(chosen).toStdString(); ++out.found; }
  }
  state_.relink(paths);
  return out;
}

// output.preview for the stage of the output editor, one at a time.
void MainWindow::requestScreenPreview() {
  if (previewPending_ || !engine_.connected()) return;
  const QString id = outputEditor_->screenId(outputEditor_->selection().screen);
  if (id.isEmpty()) return;
  previewPending_ = true;
  sendPatch();  // the screen as it is edited right now
  engine_.request(protocol::Command::OutputPreview,
                  json::Object{{"screen", id.toStdString()}, {"width", std::clamp(outputEditor_->stage()->width(), 160, 960)}, {"height", std::clamp(outputEditor_->stage()->height(), 90, 540)}},
                  [this, id](bool ok, const json::Value& reply, const QString&) {
                    previewPending_ = false;
                    if (!ok || !outputEditor_) return;
                    const json::Value *width = reply.find("width"), *height = reply.find("height"), *pixels = reply.find("pixels");
                    if (!width || !height || !pixels || !pixels->isString()) return;
                    const std::vector<std::uint8_t> bytes = protocol::base64Decode(pixels->asString());
                    const int w = static_cast<int>(width->asNumber()), h = static_cast<int>(height->asNumber());
                    if (w < 1 || h < 1 || bytes.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return;
                    outputEditor_->setScreenPreview(id, QImage(bytes.data(), w, h, w * 4, QImage::Format_RGBX8888).copy());
                  });
}

// Keys go to the shortcut panel while it assigns one, else to the project's
// shortcuts; never while typing in a text or number field.
bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
  if (event->type() != QEvent::KeyPress && event->type() != QEvent::KeyRelease) return QMainWindow::eventFilter(watched, event);
  if (!isActiveWindow() && !qEnvironmentVariableIsSet("PRISM_UI_TEST")) return false;
  auto* key = static_cast<QKeyEvent*>(event);
  QWidget* focus = QApplication::focusWidget();
  if (qobject_cast<QLineEdit*>(focus) || qobject_cast<QAbstractSpinBox*>(focus)) return false;
  // Once per key: the filter sees the event again for each parent it is
  // offered to, so take it for the focus widget of this window (or the
  // window itself when nothing has focus).
  auto* target = qobject_cast<QWidget*>(watched);
  if (!target || target->window() != this || target != (focus ? focus : this)) return false;
  const bool down = event->type() == QEvent::KeyPress;
  const QString code = key->key() == Qt::Key_Escape ? QStringLiteral("Escape") : keyCode(key);
  const bool shift = key->modifiers() & Qt::ShiftModifier, ctrl = key->modifiers() & Qt::ControlModifier, alt = key->modifiers() & Qt::AltModifier;
  if (shortcuts_->capturing()) return down ? shortcuts_->capture(code, shift, ctrl, alt) : true;
  if (code.isEmpty()) return false;
  bool handled = false;
  for (const auto& action : state_.handleKey(code, shift, ctrl, alt, down, key->isAutoRepeat(), &handled)) runAction(action.path, action.pressed);
  if (handled) inspector_->refresh();
  return handled;
}

// OSC: learning a shortcut, else the OSC shortcuts, else the Resolume address tree.
void MainWindow::handleOsc(const json::Value& message) {
  ++oscMessages_;
  const json::Value* address = message.find("address");
  if (!address || !address->isString()) return;
  if (shortcuts_->captureOsc(QString::fromStdString(address->asString()))) return;
  const json::Value* args = message.find("args");
  bool handled = false;
  for (const auto& action : state_.handleOsc(address->asString(), args ? *args : json::Value(json::Array{}), &handled)) runAction(action.path, action.pressed);
  if (handled) { inspector_->refresh(); return; }
  std::string layer, clip;
  if (state_.applyOscControl(message, now(), &layer, &clip)) {
    if (!layer.empty()) selectLayer(QString::fromStdString(layer));
    if (!clip.empty()) { state_.selectedClipId = clip; inspector_->refreshClip(); }
    grid_->refreshPlayback();
  }
}

// DMX: learning a shortcut, else the DMX shortcuts.
OutputEditor* MainWindow::outputEditor() {
  if (outputEditor_) return outputEditor_;
  outputEditor_ = new OutputEditor(this);
  // Edits go to the project (a patch), which open outputs follow.
  connect(outputEditor_, &OutputEditor::configChanged, this, [this](const json::Value& config) {
    state_.setCompositionValue("advancedOutput", config);
  });
  connect(outputEditor_, &OutputEditor::outputsToggled, this, [this](bool on) {
    outputsOn_ = on;
    if (!engine_.connected()) return;
    sendPatch();
    engine_.request(on ? protocol::Command::OutputOpen : protocol::Command::OutputClose, json::Object{{"screens", "all"}}, [this](bool ok, const json::Value&, const QString& error) {
      if (!ok) toasts_->post(QStringLiteral("output:") + error, tr("Outputs: %1").arg(error));
    });
  });
  connect(outputEditor_, &OutputEditor::optionsChanged, this, [this](const json::Value& options) {
    if (engine_.connected()) engine_.request(protocol::Command::OutputOptions, options);
  });
  // The program monitor behind the Input Selection stage.
  outputPreview_.setInterval(250);
  connect(&outputPreview_, &QTimer::timeout, this, [this] {
    if (!outputEditor_->isVisible()) { outputPreview_.stop(); return; }
    const bool input = outputEditor_->tab() == QLatin1String("input");
    outputPreview_.setInterval(input ? 250 : 100);
    if (input) outputEditor_->setPreview(monitor_->image());
    else requestScreenPreview();
  });
  return outputEditor_;
}

void MainWindow::setDisplays(const json::Value* list) {
  displays_.clear();
  if (list && list->isArray())
    for (const json::Value& item : list->asArray()) {
      if (!item.isObject()) continue;
      json::Object display = item.asObject();
      const auto size = [&](const char* key) { const json::Value* v = item.find(key); return v && v->isNumber() ? static_cast<int>(v->asNumber()) : 0; };
      display["label"] = tr("%1 (%2×%3)").arg(text(item.find("label"))).arg(size("width")).arg(size("height")).toStdString();
      displays_.push_back(display);
    }
  if (outputEditor_) outputEditor_->setDisplays(displays_);
}

void MainWindow::showOutputEditor() {
  OutputEditor* editor = outputEditor();
  OutputEditor::Context context;
  const json::Value& project = state_.project();
  const json::Value* width = project.find("width");
  const json::Value* height = project.find("height");
  context.compositionWidth = width && width->isNumber() ? static_cast<int>(width->asNumber()) : 1920;
  context.compositionHeight = height && height->isNumber() ? static_cast<int>(height->asNumber()) : 1080;
  for (const char* kind : {"layers", "groups"})
    if (const json::Value* list = project.find(kind); list && list->isArray())
      for (const json::Value& item : list->asArray()) {
        const std::string prefix = kind == std::string("layers") ? "layer:" : "group:";
        const QString name = text(item.find("name")).isEmpty() ? QString::fromStdString(text(item.find("id")).toStdString()) : text(item.find("name"));
        context.sources.push_back({prefix + text(item.find("id")).toStdString(), (prefix == "layer:" ? tr("Layer: ") : tr("Group: ")) + name});
      }
  const json::Value* config = project.find("advancedOutput");
  editor->setConfig(config ? *config : json::Value());
  context.displays = displays_;
  editor->setContext(context);
  editor->show();
  editor->raise();
  outputPreview_.start();
}

bool MainWindow::enableMidi() {
  QString error;
  if (midi_.enable(&error)) return true;
  toasts_->post(QStringLiteral("midi"), tr("MIDI unavailable: %1").arg(error));
  return false;
}

void MainWindow::handleMidi(const std::vector<std::uint8_t>& bytes, const QString& device) {
  if (bytes.empty()) return;
  const std::uint8_t status = bytes[0];
  if (status == 0xf8 || status == 0xfa || status == 0xfc) {
    bool started = false;
    if (const auto bpm = midiClock_.handle(status, now() * 1000, &started)) {
      const json::Value* current = state_.project().find("bpm");
      if (!current || !current->isNumber() || current->asNumber() != *bpm) { state_.setCompositionValue("bpm", *bpm); state_.amendHistory(); }
    }
    return;
  }
  // SysEx answers controllers; learned shortcuts go before the built-in mappings.
  if (status == 0xf0) { controllers_.handle(bytes, device); return; }
  if (shortcuts_->captureMidi(bytes)) return;
  bool handled = false;
  for (const auto& action : state_.handleMidi(bytes, device.toStdString(), &handled)) runAction(action.path, action.pressed);
  if (!handled) handled = controllers_.handle(bytes, device);
  if (handled) inspector_->refresh();
}

void MainWindow::handleDmx(const json::Value& frame) {
  const json::Value* universe = frame.find("universe");
  const json::Value* encoded = frame.find("data");
  if (!universe || !universe->isNumber() || !encoded || !encoded->isString()) return;
  const std::vector<std::uint8_t> bytes = protocol::base64Decode(encoded->asString());
  if (shortcuts_->captureDmx(static_cast<int>(universe->asNumber()), bytes)) return;
  for (const auto& action : state_.handleDmx(static_cast<int>(universe->asNumber()), bytes)) runAction(action.path, action.pressed);
  inspector_->refresh();
}

void MainWindow::runAction(const std::string& path, bool pressed) {
  const QStringList parts = QString::fromStdString(path).split(QLatin1Char('/'));
  if (parts.size() < 2 || parts[0] != QLatin1String("action") || !pressed) return;
  const QString kind = parts[1];
  if (kind == QLatin1String("column") && parts.size() == 3) {
    state_.triggerColumn(parts[2].toInt(), now());
  } else if (kind == QLatin1String("clip") && parts.size() == 3) {
    for (const json::Value* layer : state_.layersTopDown())
      for (int column = 0; column < state_.columns(); ++column)
        if (const json::Value* clip = state_.clipAt(*layer, column); clip && QString::fromStdString(clip->find("id")->asString()) == parts[2])
          state_.trigger(layer->find("id")->asString(), clip->find("id")->asString(), now());
  } else if (kind == QLatin1String("layer") && parts.size() == 4 && parts[3] == QLatin1String("clear")) {
    state_.stopLayer(parts[2].toStdString());
  } else if (kind == QLatin1String("deck") && parts.size() == 3) {
    state_.selectDeck(parts[2].toStdString());
    rebuildDecks();
  } else if (kind == QLatin1String("composition") && parts.size() == 3 && parts[2] == QLatin1String("clear")) {
    for (const json::Value* layer : state_.layersTopDown()) state_.stopLayer(layer->find("id")->asString());
  }
  grid_->refreshPlayback();
}

void MainWindow::rebuildDecks() {
  const QSignalBlocker blocker(decks_);
  while (decks_->count()) decks_->removeTab(0);
  for (const auto& [id, name] : state_.decks()) {
    const int index = decks_->addTab(QString::fromStdString(name));
    decks_->setTabData(index, QString::fromStdString(id));
    if (id == state_.selectedDeckId()) decks_->setCurrentIndex(index);
  }
}

void MainWindow::report(const QString& error) {
  if (!error.isEmpty()) toasts_->post(QStringLiteral("edit:") + error, error, 4000);
}

bool MainWindow::openProject(const QString& path, QString* error) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    if (error) *error = file.errorString();
    return false;
  }
  try {
    state_.load(json::parse(file.readAll().toStdString()));
  } catch (const std::exception& problem) {
    if (error) *error = tr("%1 is not a PrismVJ project: %2").arg(path, QString::fromUtf8(problem.what()));
    return false;
  }
  setProjectPath(QFileInfo(path).absoluteFilePath());
  dropRecovery();
  return true;
}

bool MainWindow::saveProject(const QString& path, QString* error) {
  // Written beside it and renamed, so a full disk never costs the old file.
  QSaveFile file(path);
  const std::string body = json::serialize(state_.serialized());
  if (!file.open(QIODevice::WriteOnly) || file.write(body.data(), static_cast<qint64>(body.size())) != static_cast<qint64>(body.size()) || !file.commit()) {
    if (error) *error = file.errorString();
    return false;
  }
  state_.setDirty(false);
  setProjectPath(QFileInfo(path).absoluteFilePath());
  dropRecovery();
  return true;
}

void MainWindow::showPreferences() {
  json::Value inputs;
  if (engine_.connected()) {
    QString problem;
    const json::Value sources = engine_.requestSync(protocol::Command::LiveSources, json::Object{}, &problem, 5000);
    if (const json::Value* list = sources.find("audioInputs")) inputs = *list;
  }
  PreferencesDialog dialog(preferences_, this, inputs);
  if (dialog.exec() != QDialog::Accepted) return;
  preferences_ = dialog.result();
  preferences_.write();
  midiClock_.enabled = preferences_.midiClockSync;
  if (engine_.connected()) engine_.request(protocol::Command::AudioConfig, json::Object{{"outputDevice", preferences_.audioOutput ? json::Value("default") : json::Value()}});
  configureInputs();
  if (preferences_.midiInput || preferences_.midiClockSync) enableMidi();
  else if (midi_.enabled() && shortcuts_->learning() != QLatin1String("midi")) { controllers_.blank(); midi_.disable(); }
  toasts_->post(QStringLiteral("preferences-restart"), tr("Engine settings apply the next time PrismVJ starts."));
}

void MainWindow::closeEvent(QCloseEvent* event) {
  if (!confirmDiscard()) { event->ignore(); return; }
  if (recording() && engine_.connected()) {
    // Complete the movie first; the engine ends with this window.
    QEventLoop wait;
    QTimer::singleShot(20000, &wait, &QEventLoop::quit);
    connect(this, &MainWindow::recorded, &wait, &QEventLoop::quit);
    toggleRecording();
    if (recording()) wait.exec(QEventLoop::ExcludeUserInputEvents);
  }
  state_.setDirty(false);
  dropRecovery();
  QSettings settings;
  settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
  settings.setValue(QStringLiteral("window/main"), vertical_->saveState());
  settings.setValue(QStringLiteral("window/top"), horizontal_->saveState());
  frameTimer_.stop();
  engine_.stop();
  event->accept();
}

}  // namespace prism::ui
