#include "main_window.h"

#include "effect_browser.h"
#include "effect_presets.h"
#include "logic/params.h"
#include "logic/registry.h"
#include "param_control.h"
#include "rows.h"
#include "theme.h"

#include "property_panel.h"


#include "effect_browser.h"
#include "protocol/base64.h"
#include "texture_monitor.h"

#include <QAbstractSpinBox>
#include <QSaveFile>
#include <QMessageBox>
#include <QLabel>
#include <QEventLoop>
#include <QCoreApplication>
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
#include <QUrl>
#include <QDesktopServices>
#include <QProcess>
#include <QFileDialog>
#include <QInputDialog>
#include <QShortcut>
#include <QMenuBar>
#include <QTime>
#include <QSettings>
#include <QScrollArea>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>

namespace prism::ui {

namespace {
QString text(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
// { width, height, pixels } of output.preview and clip.preview: premultiplied, top row first.
QImage pictureOf(const json::Value& reply) {
  const json::Value *width = reply.find("width"), *height = reply.find("height"), *pixels = reply.find("pixels");
  if (!width || !height || !pixels || !pixels->isString()) return {};
  const std::vector<std::uint8_t> bytes = protocol::base64Decode(pixels->asString());
  const int w = static_cast<int>(width->asNumber()), h = static_cast<int>(height->asNumber());
  if (w < 1 || h < 1 || bytes.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return {};
  return QImage(bytes.data(), w, h, w * 4, QImage::Format_RGBA8888_Premultiplied).copy();
}
}  // namespace

MainWindow::MainWindow(QWidget* parent, bool visible) : QMainWindow(parent) {
  setObjectName(QStringLiteral("mainWindow"));
  setWindowTitle(QStringLiteral("PrismVJ"));
  preferences_ = Preferences::read();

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
  // Controls: shortcuts, MIDI controllers and Pro DJ Link, one under another.
  prolink_ = new ProLinkPanel(engine_, state_, this);
  prolink_->now = [this] { return now(); };
  connect(prolink_, &ProLinkPanel::mapped, this, [this](const QString& message) { toasts_->post(QStringLiteral("prolink:map"), message, 4000); });
  controlOutputs_ = new ControlOutputs(state_, this);
  connect(controlOutputs_, &ControlOutputs::dmxChanged, this, &MainWindow::configureDmx);
  connect(controlOutputs_, &ControlOutputs::oscChanged, this, [this] { state_.forgetOsc(); });
  files_ = new FilesPanel(this);
  shortcuts_ = new ShortcutsPanel(state_, this);
  auto* controls = new QScrollArea(this);
  controls->setObjectName(QStringLiteral("controls"));
  controls->setFrameShape(QFrame::NoFrame);
  controls->setWidgetResizable(true);
  controls->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto* controlsBody = new QWidget(controls);
  auto* controlsLayout = new QVBoxLayout(controlsBody);
  controlsLayout->setContentsMargins(0, 0, 0, 0);
  controlsLayout->setSpacing(0);
  for (const auto& [title, key, panel] : {std::tuple<QString, QString, QWidget*>{tr("Shortcuts"), QStringLiteral("shortcuts"), shortcuts_},
                                          {tr("MIDI controllers"), QStringLiteral("controllers"), new ControllersPanel(controllers_, this)},
                                          {tr("Pro DJ Link"), QStringLiteral("prolink"), prolink_},
                                          {tr("DMX and OSC output"), QStringLiteral("outputs"), controlOutputs_}}) {
    auto* head = new SectionHead(title, SectionHead::Tone::Plain, controlsBody);
    panel->setParent(controlsBody);
    panel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // as wide as the browser, no wider
    controlsLayout->addWidget(head);
    controlsLayout->addWidget(panel);
    head->control(panel, QStringLiteral("browser/") + key, true);
  }
  controlsLayout->addStretch(1);
  controls->setWidget(controlsBody);

  monitors_ = new MonitorPanel(monitor_, this);
  browser_ = new BrowserPanel(files_, controls, this);
  horizontal_ = new QSplitter(Qt::Horizontal, this);
  horizontal_->setObjectName(QStringLiteral("panelSplitter"));
  horizontal_->addWidget(monitors_);
  horizontal_->addWidget(inspector_);
  horizontal_->addWidget(browser_);
  horizontal_->setStretchFactor(0, 25);
  horizontal_->setStretchFactor(1, 58);
  horizontal_->setStretchFactor(2, 17);
  horizontal_->setChildrenCollapsible(false);
  vertical_ = new QSplitter(Qt::Vertical, this);
  vertical_->setObjectName(QStringLiteral("mainSplitter"));
  // The clip bank over the decks and the transport.
  auto* bank = new QWidget(this);
  bank->setObjectName(QStringLiteral("clipBank"));
  auto* bankLayout = new QVBoxLayout(bank);
  bankLayout->setContentsMargins(0, 0, 0, 0);
  bankLayout->setSpacing(0);
  deckRow_ = new DeckBar(state_, bank);
  transport_ = new TransportBar(state_, [this] { return now(); }, bank);
  bankLayout->addWidget(grid_, 1);
  bankLayout->addWidget(deckRow_);
  bankLayout->addWidget(transport_);
  vertical_->addWidget(bank);
  vertical_->addWidget(horizontal_);
  vertical_->setStretchFactor(0, 0);
  vertical_->setStretchFactor(1, 1);
  vertical_->setChildrenCollapsible(false);
  // Toasts float over the panes: a QSplitter would adopt them as a pane.
  auto* central = new QWidget(this);
  central->setObjectName(QStringLiteral("central"));
  auto* centralLayout = new QVBoxLayout(central);
  centralLayout->setContentsMargins(0, 2, 0, 2);
  QPalette black = central->palette();
  black.setColor(QPalette::Window, Qt::black);
  central->setPalette(black);
  central->setAutoFillBackground(true);
  centralLayout->addWidget(vertical_);
  setCentralWidget(central);
  toasts_ = new Toasts(central);
  connect(files_, &FilesPanel::fileChosen, this, &MainWindow::addFile);
  connect(shortcuts_, &ShortcutsPanel::message, this, [this](const QString& text) { toasts_->post(QStringLiteral("shortcut:") + text, text, 3000); });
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
  // A window of its own: the workspace keeps its layout.
  converterDock->setAllowedAreas(Qt::NoDockWidgetArea);
  converterDock->setFloating(true);
  converterDock->resize(560, 720);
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
  statusBar()->setSizeGripEnabled(false);
  QPalette bar = statusBar()->palette();
  bar.setColor(QPalette::Window, QColor(0x2a, 0x2a, 0x2a));
  statusBar()->setPalette(bar);
  statusBar()->setAutoFillBackground(true);
  versionLabel_ = new QLabel(QStringLiteral("  PrismVJ ") + QStringLiteral(PRISM_UI_VERSION), this);
  statusBar()->addWidget(versionLabel_);
  connect(statusBar(), &QStatusBar::messageChanged, versionLabel_, [this](const QString& message) { versionLabel_->setVisible(message.isEmpty()); });
  statusBar()->showMessage(tr("Engine not running"));
  masterMeter_ = new LevelMeter(this);
  masterMeter_->setObjectName(QStringLiteral("masterMeter"));
  masterMeter_->setToolTip(tr("Master level"));
  masterMeter_->setFixedWidth(120);
  recordingLabel_ = new QLabel(this);
  recordingLabel_->setObjectName(QStringLiteral("recordingLabel"));
  QPalette red = recordingLabel_->palette();
  red.setColor(QPalette::WindowText, QColor(0xff, 0x5a, 0x6a));
  recordingLabel_->setPalette(red);
  recordingLabel_->hide();
  statusBar()->addPermanentWidget(recordingLabel_);
  timecodeLabel_ = new QLabel(this);
  timecodeLabel_->setObjectName(QStringLiteral("timecodeLabel"));
  timecodeLabel_->hide();
  statusBar()->addPermanentWidget(timecodeLabel_);
  statusBar()->addPermanentWidget(masterMeter_);
  applyView();
  clockLabel_ = new QLabel(this);
  clockLabel_->setObjectName(QStringLiteral("clock"));
  clockLabel_->setContentsMargins(8, 0, 6, 0);
  statusBar()->addPermanentWidget(clockLabel_);
  setMinimumSize(1100, 650);
  resize(1600, 960);
  vertical_->setSizes({ClipGrid::kTop + 3 * ClipGrid::kRow + 61, 560});
  horizontal_->setSizes({400, 930, 270});
  inspector_->splitter()->setSizes({400, 530});
  QSettings settings;
  restoreGeometry(settings.value(QStringLiteral("window/geometry")).toByteArray());
  vertical_->restoreState(settings.value(QStringLiteral("window/bank")).toByteArray());
  horizontal_->restoreState(settings.value(QStringLiteral("window/panels")).toByteArray());
  inspector_->splitter()->restoreState(settings.value(QStringLiteral("window/inspectors")).toByteArray());
  monitors_->splitter()->restoreState(settings.value(QStringLiteral("window/monitors")).toByteArray());
  browser_->setHelpVisible(settings.value(QStringLiteral("window/help"), true).toBool());
  buildMenus();

  connect(&state_, &ProjectState::historyChanged, this, [this] { undo_->setEnabled(state_.canUndo()); redo_->setEnabled(state_.canRedo()); transport_->refresh(); });
  connect(&state_, &ProjectState::edited, this, [this] { transport_->refresh(); deckRow_->refresh(); });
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
  {
    connect(panel, &PropertyPanel::problem, this, &MainWindow::report);
    connect(panel, &PropertyPanel::maskRequested, this, [this](const QString& owner) {
      const QStringList files = chooseFiles(tr("Choose a mask"), tr("Pictures (*.png *.jpg *.jpeg *.webp *.bmp *.gif *.tif *.tiff)"), false);
      if (!files.isEmpty()) state_.setMask(owner.toStdString(), QDir::toNativeSeparators(files.first()).toStdString());
    });
  }
  connect(inspector_->clipProperties(), &PropertyPanel::soundRequested, this, [this](const QString& path) {
    const QStringList files = chooseFiles(tr("Pair a sound"), tr("Sounds (*.wav *.mp3 *.flac *.m4a *.aac *.aiff *.aif *.ogg *.oga)"), false);
    if (files.isEmpty()) return;
    if (!engine_.connected()) { report(tr("The engine is not running.")); return; }
    const QString file = QDir::toNativeSeparators(files.first());
    // The engine says how long it is.
    engine_.request(protocol::Command::MediaPrepare, json::Object{{"clip", json::Object{{"id", "sound-probe"}, {"kind", "audio"}, {"path", file.toStdString()}, {"name", "sound"}}}}, [this, file, path](bool ok, const json::Value& info, const QString& error) {
      const json::Value* duration = ok ? info.find("duration") : nullptr;
      if (!duration || !duration->isNumber() || duration->asNumber() <= 0) { report(tr("Pairing failed: %1").arg(ok ? tr("the file has no length") : error)); return; }
      state_.pairAudio(path.toStdString(), file.toStdString(), duration->asNumber());
    });
  });
  connect(inspector_->clipProperties(), &PropertyPanel::snapshotRequested, this, &MainWindow::saveClipSnapshot);
  connect(inspector_->compositionProperties(), &PropertyPanel::crossfaderButton, this, &MainWindow::crossfaderButton);
  inspector_->clipProperties()->findLiveSources = [this](std::function<void(const json::Value&)> found) {
    if (engine_.connected()) engine_.request(protocol::Command::LiveSources, json::Object{}, [found](bool ok, const json::Value& reply, const QString&) { if (ok) found(reply); });
  };
  inspector_->clipProperties()->waveform = [this](const QString& clipId) { return grid_->waveform(clipId); };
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
  connect(deckRow_->decks(), &QTabBar::currentChanged, this, [this](int index) {
    if (index >= 0) state_.selectDeck(deckRow_->decks()->tabData(index).toString().toStdString());
  });
  connect(deckRow_->decks(), &QTabBar::tabBarDoubleClicked, this, [this](int index) {
    if (index < 0) return;
    const QString id = deckRow_->decks()->tabData(index).toString(), name = askName(tr("Deck name"), deckRow_->decks()->tabText(index));
    if (!name.isEmpty()) report(state_.renameDeck(id.toStdString(), name));
  });
  connect(deckRow_, &DeckBar::deckMenu, this, &MainWindow::deckActions);
  connect(deckRow_, &DeckBar::sidePressed, this, &MainWindow::crossfaderButton);
  connect(deckRow_, &DeckBar::crossfaded, this, [this](double value) { setCrossfader(value); });
  connect(deckRow_, &DeckBar::columnStep, this, &MainWindow::stepColumn);
  setLink(LinkSession::create());
  connect(transport_->link(), &QPushButton::clicked, this, &MainWindow::enableLink);
  connect(transport_->link(), &QWidget::customContextMenuRequested, this, [this](const QPoint& at) {
    QMenu menu(this);
    QAction* both = menu.addAction(tr("Start and stop together"));
    both->setCheckable(true);
    both->setChecked(QSettings().value(QStringLiteral("link/startStop")).toBool());
    connect(both, &QAction::toggled, this, [this](bool on) { QSettings().setValue(QStringLiteral("link/startStop"), on); link_->syncStartStop(on); });
    menu.exec(transport_->link()->mapToGlobal(at));
  });
  connect(&state_, &ProjectState::edited, this, &MainWindow::linkTempoChanged);
  connect(transport_->output(), &QPushButton::clicked, this, &MainWindow::showOutputEditor);
  connect(transport_->record(), &QPushButton::clicked, this, &MainWindow::toggleRecording);
  // The clip bank.
  connect(grid_, &ClipGrid::columnPressed, this, &MainWindow::triggerColumn);
  connect(grid_, &ClipGrid::columnMenu, this, &MainWindow::columnActions);
  connect(grid_, &ClipGrid::revealRequested, this, [this](const QString& path) {
    const QFileInfo file(path);
    if (!file.exists()) { report(tr("%1 is not there any more.").arg(file.fileName())); return; }
    if (!nativeDialogsAllowed()) return;
#ifdef _WIN32
    QProcess explorer;  // "/select," takes the rest of the line as it is
    explorer.setProgram(QStringLiteral("explorer.exe"));
    explorer.setNativeArguments(QStringLiteral("/select,\"%1\"").arg(QDir::toNativeSeparators(file.absoluteFilePath())));
    explorer.startDetached();
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(file.absolutePath()));
#endif
  });
  connect(grid_, &ClipGrid::compositionCleared, this, [this] { runAction("action/composition/clear", true); });
  chooseFiles = [this](const QString& title, const QString& filter, bool several) {
    QFileDialog::Options options;
    if (!nativeDialogsAllowed()) options |= QFileDialog::DontUseNativeDialog;
    if (several) return QFileDialog::getOpenFileNames(this, title, QString(), filter, nullptr, options);
    const QString file = QFileDialog::getOpenFileName(this, title, QString(), filter, nullptr, options);
    return file.isEmpty() ? QStringList() : QStringList{file};
  };
  chooseRate = [this] {
    bool ok = false;
    const double fps = QInputDialog::getDouble(this, tr("Image sequence"), tr("Pictures a second"), 25, 0.1, 240, 2, &ok);
    return ok ? fps : 0.0;
  };
  const auto columnOf = [this](const QString& clipId) {
    const json::Value* layer = state_.layer(state_.selectedLayerId.toStdString());
    for (int column = 0; layer && column < state_.columns(); ++column)
      if (const json::Value* clip = state_.clipAt(*layer, column); clip && text(clip->find("id")) == clipId) return column;
    return -1;
  };
  connect(grid_, &ClipGrid::slotSelected, this, [this](const QString&, int column) { slot_ = column; state_.selectedClips.clear(); state_.selectedClipId.clear(); inspector_->refreshClip(); });
  connect(grid_, &ClipGrid::rangeSelected, this, [this](const QString& layerId, int column) {
    const int from = state_.selectedLayerId == layerId && slot_ >= 0 ? slot_ : column;
    selectLayer(layerId);
    state_.selectRange(layerId.toStdString(), from, column);
    if (state_.selectedClips.empty()) return;
    const json::Value* clip = state_.clipAt(*state_.layer(layerId.toStdString()), column);
    state_.selectedClipId = clip ? text(clip->find("id")).toStdString() : state_.selectedClips.back();
    clipScope_ = true;
    inspector_->refreshClip();
    grid_->refreshPlayback();
  });
  connect(grid_, &ClipGrid::clipReleased, this, [this](const QString& layerId, const QString& clipId) { state_.release(layerId.toStdString(), clipId.toStdString(), "mouse"); });
  connect(grid_, &ClipGrid::columnReleased, this, [this](int column) { state_.releaseColumn(column, "mouse"); });
  connect(grid_, &ClipGrid::importRequested, this, &MainWindow::importInto);
  connect(grid_, &ClipGrid::effectClipRequested, this, [this](const QString& layerId, int column) { QString error; if (state_.placeEffectClip(layerId.toStdString(), column, &error).empty()) report(error); });
  connect(grid_, &ClipGrid::clipSelected, this, [this, columnOf](const QString&, const QString& clipId) {
    state_.selectedClipId = clipId.toStdString();
    state_.selectedClips.clear();
    if (const int column = columnOf(clipId); column >= 0) slot_ = column;
    clipScope_ = true;
    inspector_->refreshClip();
    showPreviewOf(clipId);
  });
  connect(grid_, &ClipGrid::layerRename, this, [this](const QString& id) {
    const json::Value* layer = state_.layer(id.toStdString());
    const QString name = layer ? askName(tr("Layer name"), text(layer->find("name"))) : QString();
    if (!name.isEmpty()) { state_.setLayerValue(id.toStdString(), "name", name.toStdString()); inspector_->refresh(); }
  });
  connect(grid_, &ClipGrid::groupSelected, this, [this](const QString& id) {
    for (const json::Value* layer : state_.layersTopDown())
      if (text(layer->find("groupId")) == id) { if (QString::fromStdString(state_.groupOf(state_.selectedLayerId.toStdString())) != id) selectLayer(text(layer->find("id"))); break; }
    inspector_->showTab(Inspector::Group);
  });
  connect(grid_, &ClipGrid::groupCleared, this, [this](const QString& id) {
    for (const json::Value* layer : state_.layersTopDown()) if (text(layer->find("groupId")) == id) state_.stopLayer(text(layer->find("id")).toStdString());
  });
  connect(grid_, &ClipGrid::groupColumn, this, [this](const QString& id, int column) {
    for (const json::Value* layer : state_.layersTopDown())
      if (text(layer->find("groupId")) == id)
        if (const json::Value* clip = state_.clipAt(*layer, column)) state_.trigger(text(layer->find("id")).toStdString(), text(clip->find("id")).toStdString(), now());
  });
  connect(grid_, &ClipGrid::effectDropped, this, [this](const QString& layerId, int column, const QString& clipId, const QString& type, bool audio) {
    selectLayer(layerId);
    std::string target = clipId.toStdString();
    if (column >= 0 && target.empty()) {
      if (audio) return;  // an effect clip has pictures to work on, not sound
      QString error;
      target = state_.placeEffectClip(layerId.toStdString(), column, &error);
      if (target.empty()) { report(error); return; }
    }
    clipScope_ = !target.empty();
    if (clipScope_) { state_.selectedClipId = target; state_.selectedClips.clear(); inspector_->refreshClip(); }
    else inspector_->showTab(Inspector::Layer);
    addEffect(type.section(QLatin1Char('\n'), 0, 0), audio, type.section(QLatin1Char('\n'), 1));
  });
  connect(grid_, &ClipGrid::sourceDropped, this, [this](const QString& layerId, int column, const QString& source) {
    QString error;
    if (state_.placeSource(layerId.toStdString(), column, source.toStdString(), &error).empty()) report(error);
  });
  connect(grid_, &ClipGrid::filesDropped, this, [this](const QString& layerId, int column, const QStringList& paths) {
    for (const QString& path : paths) {
      const QString kind = FilesPanel::kindOf(path);
      if (kind.isEmpty()) { report(tr("%1 is not a picture, movie or sound PrismVJ knows.").arg(QFileInfo(path).fileName())); continue; }
      QString error;
      const std::string id = state_.placeMedia(layerId.toStdString(), column, kind.toStdString(), QDir::toNativeSeparators(path).toStdString(), QFileInfo(path).completeBaseName().toStdString(), &error);
      if (id.empty()) { report(error); return; }
      placed_.insert(QString::fromStdString(id));
      ++column;
    }
  });
  connect(grid_, &ClipGrid::clipDropped, this, [this](const QString& layerId, int column, const QString& clipId, bool copy) { report(state_.moveClip(clipId.toStdString(), layerId.toStdString(), column, copy)); });
  // The browser.
  for (EffectBrowser* list : {browser_->videoEffects(), browser_->audioEffects()})
    connect(list, &EffectBrowser::picked, this, [this, audio = list == browser_->audioEffects()](const QString& type, const QString& preset) { addEffect(type, audio, preset); });
  connect(browser_->videoEffects(), &EffectBrowser::looked, this, &MainWindow::showEffectPreview);
  connect(browser_->sources(), &EffectBrowser::picked, this, [this](const QString& source) {
    const std::string layerId = state_.selectedLayerId.toStdString();
    QString error;
    if (state_.placeSource(layerId, state_.firstEmptySlot(layerId), source.toStdString(), &error).empty()) report(error);
  });
  // "+" in an inspector shows the effects; the next one chosen goes there.
  for (EffectStack* stack : inspector_->stacks())
    stack->chooseEffect = [this, stack] {
      clipScope_ = stack == inspector_->clipEffects() || stack == inspector_->clipAudio()->effects();
      browser_->showEffects(stack->audio());
      return QString();
    };
  connect(deckRow_->addButton(), &QToolButton::clicked, this, [this] { report(state_.addDeck()); });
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
    // Clips that play on the selected layer go to the one selected before this.
    state_.trigger(layerId.toStdString(), clipId.toStdString(), now(), "mouse", state_.selectedLayerId.toStdString());
    if (!preferences_.clipPanelFollowsTrigger) { grid_->refreshPlayback(); return; }
    if (state_.selectedLayerId != layerId) { selectLayer(layerId); inspector_->showTab(Inspector::Layer); }
    state_.selectedClipId = clipId.toStdString();
    state_.selectedClips.clear();
    if (const json::Value* layer = state_.layer(layerId.toStdString()))
      for (int column = 0; column < state_.columns(); ++column) if (const json::Value* clip = state_.clipAt(*layer, column); clip && text(clip->find("id")) == clipId) slot_ = column;
    clipScope_ = true;
    inspector_->refreshClip();
    showPreviewOf(clipId);
  });
  connect(grid_, &ClipGrid::layerCleared, this, [this](const QString& layerId) {
    state_.stopLayer(layerId.toStdString());
    state_.selectedClipId.clear();
    inspector_->refreshClip();
  });
  connect(grid_, &ClipGrid::layerSelected, this, [this](const QString& id) {
    const bool same = state_.selectedLayerId == id;
    selectLayer(id);
    if (!same || inspector_->tabs()->currentIndex() != Inspector::Group) inspector_->showTab(Inspector::Layer);
    clipScope_ = false;
  });
  connect(&engine_, &EngineConnection::event, this, [this](int type, const json::Value& body) {
    if (type == static_cast<int>(protocol::Event::Error)) toasts_->post(text(body.find("key")), text(body.find("message")));
    else if (type == static_cast<int>(protocol::Event::ProjectResync)) sendProject();
    else if (type == static_cast<int>(protocol::Event::MonitorFrame) && monitor_->textures()) {
      // Each monitor has slots of its own.
      TextureMonitor *output = monitor_->textures(), *preview = monitors_->preview()->textures();
      if (text(body.find("view")) != QLatin1String("preview")) {
        // Both in one drawing of the window: a second one for each frame is one too many.
        // Drawing had to wait for the display: this picture is left out, and the next ones are in time again.
        const bool skipped = std::exchange(ahead_, false);
        outputShown_ = now();
        output->present(body, skipped);
        if (skipped) return;
        if (preview && preview->waiting()) preview->update();
        outputWaits_ = true;
        if (std::exchange(drawingHeld_, false)) QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest));
      } else if (preview) preview->present(body, now() - outputShown_ < 0.1);
    }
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
    pictureWaits_ = previewWaits_ = waveWaits_ = false;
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
  frameTimer_.setSingleShot(true);
  frameTimer_.setInterval(16);
  frameTimer_.setTimerType(Qt::PreciseTimer);
  connect(&frameTimer_, &QTimer::timeout, this, &MainWindow::tick);
  heldTimer_.setSingleShot(true);
  heldTimer_.setInterval(40);
  connect(&heldTimer_, &QTimer::timeout, this, [this] { if (std::exchange(drawingHeld_, false)) { outputWaits_ = true; QCoreApplication::postEvent(this, new QEvent(QEvent::UpdateRequest)); } });
  playbackTimer_.setInterval(100);
  connect(&playbackTimer_, &QTimer::timeout, grid_, &ClipGrid::followPlayback);
  connect(&state_, &ProjectState::edited, grid_, &ClipGrid::valuesChanged);
  connect(&playbackTimer_, &QTimer::timeout, this, [this] { clockLabel_->setText(QTime::currentTime().toString(QStringLiteral("HH:mm"))); });
  pictureTimer_.setInterval(120);
  connect(&pictureTimer_, &QTimer::timeout, this, &MainWindow::updatePictures);
  previewTimer_.setInterval(50);
  connect(&previewTimer_, &QTimer::timeout, this, &MainWindow::requestPreview);
  frameTimer_.start();
  playbackTimer_.start();
  pictureTimer_.start();
  previewTimer_.start();
  state_.reset();
}

MainWindow::~MainWindow() {
  if (midi_.enabled()) controllers_.blank();  // lights off
  frameTimer_.stop();
  playbackTimer_.stop();
  loadTimer_.stop();
  pictureTimer_.stop();
  previewTimer_.stop();
  engine_.stop();
  // The panes hold references to state_: delete them while it exists (QWidget's
  // destructor would delete them after the members, and closing the window
  // still sends them focus changes).
  delete takeCentralWidget();
}

void MainWindow::buildMenus() {
  QMenu* app = menuBar()->addMenu(QStringLiteral("PrismVJ"));
  app->addAction(tr("&Preferences…"), QKeySequence::Preferences, this, &MainWindow::showPreferences);
  app->addAction(tr("HAP &Converter…"), this, [this] { QWidget* window = converter_->window() == this ? converter_->parentWidget() : converter_->window(); window->show(); window->raise(); });
  app->addSeparator();
  app->addAction(tr("&Quit"), QKeySequence::Quit, this, &QWidget::close);

  QMenu* composition = menuBar()->addMenu(tr("Co&mposition"));
  composition->addAction(tr("&New"), QKeySequence::New, this, [this] { if (confirmDiscard()) newProject(); });
  composition->addAction(tr("&Open…"), QKeySequence::Open, this, [this] {
    QFileDialog::Options options;
    if (!nativeDialogsAllowed()) options |= QFileDialog::DontUseNativeDialog;
    const QString path = QFileDialog::getOpenFileName(this, tr("Open project"), QString(), tr("PrismVJ projects (*.prismvj *.json)"), nullptr, options);
    QString error;
    if (!path.isEmpty() && confirmDiscard() && !openProject(path, &error)) toasts_->post(QStringLiteral("open:") + error, error);
  });
  composition->addAction(tr("&Save"), QKeySequence::Save, this, [this] { save(); });
  composition->addAction(tr("Save &as…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S), this, [this] { saveAs(); });
  composition->addAction(tr("Find &missing media…"), this, [this] {
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Look for missing media in"));
    if (folder.isEmpty()) return;
    const Relinked result = relinkFrom(folder);
    toasts_->post(QStringLiteral("relink"), result.found + result.ambiguous + result.missing == 0 ? tr("No media is missing.")
                                                : tr("Found %1. Still missing: %2. Several candidates (use Replace on the clip): %3.").arg(result.found).arg(result.missing).arg(result.ambiguous), 8000);
  });
  composition->addSeparator();
  undo_ = composition->addAction(tr("&Undo"), QKeySequence::Undo, this, [this] { state_.undo(); });
  redo_ = composition->addAction(tr("&Redo"), QKeySequence::Redo, this, [this] { state_.redo(); });
  undo_->setEnabled(false);
  redo_->setEnabled(false);
  composition->addSeparator();
  composition->addAction(tr("Re&name…"), this, [this] {
    const QString name = askName(tr("Composition name"), text(state_.project().find("name")));
    if (!name.isEmpty()) { state_.setCompositionValue("name", name.toStdString()); inspector_->refresh(); }
  });
  composition->addAction(tr("&Clear all layers"), this, [this] { runAction("action/composition/clear", true); });

  // Every playing clip at once; pinned, also the ones started later.
  QMenu* directions = composition->addMenu(tr("Play every clip"));
  connect(directions, &QMenu::aboutToShow, this, [this, directions] {
    directions->clear();
    const QString pin = text(state_.project().find("directionPin"));
    for (const auto& [label, mode] : {std::pair{tr("Backwards"), "backward"}, {tr("Forwards"), "forward"}, {tr("Randomly"), "random"}})
      directions->addAction(label, this, [this, mode = mode] { report(state_.setDirection(mode, false)); });
    directions->addSeparator();
    for (const auto& [label, mode] : {std::pair{tr("Always backwards"), "backward"}, {tr("Always forwards"), "forward"}, {tr("Always randomly"), "random"}, {tr("Start paused"), "pause"}}) {
      QAction* action = directions->addAction(label, this, [this, mode = mode] { report(state_.setDirection(mode, true)); });
      action->setCheckable(true);
      action->setChecked(pin == QLatin1String(mode));
    }
  });
  // Clip keys work in the window, unless a text field has them.
  for (const auto& [keys, run] : {std::pair<QKeySequence, std::function<void()>>{QKeySequence::Cut, [this] { copyClips(true); }}, {QKeySequence::Copy, [this] { copyClips(false); }}, {QKeySequence::Paste, [this] { pasteClips(); }},
                                  {QKeySequence::Delete, [this] { state_.removeClips(); inspector_->refreshClip(); }}}) {
    auto* shortcut = new QShortcut(keys, grid_);
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(shortcut, &QShortcut::activated, this, run);
  }

  // Menus for what is selected are filled when they open.
  const auto filled = [this](const QString& title, std::function<void(QMenu*)> fill) {
    QMenu* menu = menuBar()->addMenu(title);
    connect(menu, &QMenu::aboutToShow, this, [menu, fill] { menu->clear(); fill(menu); });
    return menu;
  };
  const auto layerId = [this] { return state_.selectedLayerId.toStdString(); };
  filled(tr("&Deck"), [this](QMenu* menu) {
    menu->addAction(tr("New"), this, [this] { report(state_.addDeck()); });
    const std::string id = state_.selectedDeckId();
    menu->addAction(tr("Rename…"), this, [this, id] {
      QString now;
      for (const auto& [deck, name] : state_.decks()) if (deck == id) now = QString::fromStdString(name);
      const QString name = askName(tr("Deck name"), now);
      if (!name.isEmpty()) report(state_.renameDeck(id, name));
    });
    int at = 0;
    const auto decks = state_.decks();
    for (std::size_t i = 0; i < decks.size(); ++i) if (decks[i].first == id) at = static_cast<int>(i);
    menu->addAction(tr("Move left"), this, [this, id, at] { report(state_.moveDeck(id, at - 1)); })->setEnabled(at > 0);
    menu->addAction(tr("Move right"), this, [this, id, at] { report(state_.moveDeck(id, at + 1)); })->setEnabled(at + 1 < static_cast<int>(decks.size()));
    menu->addAction(tr("Remove"), this, [this, id] { report(state_.removeDeck(id)); })->setEnabled(decks.size() > 1);
  });
  filled(tr("&Group"), [this, layerId](QMenu* menu) {
    const std::string group = state_.groupOf(layerId());
    menu->addAction(tr("New from the selected layer"), this, [this, layerId] { report(state_.createGroup(layerId())); });
    menu->addAction(tr("Take the layer out"), this, [this, layerId] { report(state_.leaveGroup(layerId())); })->setEnabled(!group.empty());
    menu->addAction(tr("Ungroup"), this, [this, group] { report(state_.ungroup(group)); })->setEnabled(!group.empty());
  });
  filled(tr("&Layer"), [this, layerId](QMenu* menu) {
    const int index = state_.layerIndex(layerId()), count = static_cast<int>(state_.layersTopDown().size());
    menu->addAction(tr("New above"), this, [this, index] { report(state_.addLayer(index + 1)); });
    menu->addAction(tr("New below"), this, [this, index] { report(state_.addLayer(std::max(0, index))); });
    menu->addAction(tr("Duplicate"), this, [this, layerId] { report(state_.duplicateLayer(layerId())); });
    menu->addSeparator();
    menu->addAction(tr("Rename…"), this, [this] { emit grid_->layerRename(state_.selectedLayerId); });
    menu->addAction(tr("Move up"), this, [this, layerId, index] { report(state_.moveLayer(layerId(), index + 1)); })->setEnabled(index + 1 < count);
    menu->addAction(tr("Move down"), this, [this, layerId, index] { report(state_.moveLayer(layerId(), index - 1)); })->setEnabled(index > 0);
    menu->addSeparator();
    menu->addAction(tr("Clear"), this, [this, layerId] { state_.stopLayer(layerId()); });
    menu->addAction(tr("Remove its clips"), this, [this, layerId] { state_.stopLayer(layerId()); report(state_.clearLayerClips(layerId())); });
    menu->addAction(tr("Remove"), this, [this, layerId] { report(state_.removeLayer(layerId())); })->setEnabled(count > 1);
  });
  filled(tr("Col&umn"), [this](QMenu* menu) {
    const int at = column_ >= 0 && column_ < state_.columns() ? column_ : state_.columns() - 1;
    menu->addAction(tr("New"), this, [this] { report(state_.insertColumn(state_.columns())); });
    menu->addAction(tr("Insert before column %1").arg(at + 1), this, [this, at] { report(state_.insertColumn(at)); });
    menu->addAction(tr("Remove column %1").arg(at + 1), this, [this, at] { report(state_.removeColumn(at)); })->setEnabled(state_.columns() > 1);
  });
  filled(tr("Cli&p"), [this, layerId](QMenu* menu) {
    const std::string clip = state_.selectedClipId;
    const bool chosen = state_.clip(layerId(), clip) != nullptr;
    menu->addAction(tr("Trigger"), this, [this, layerId, clip] { state_.trigger(layerId(), clip, now()); })->setEnabled(chosen);
    menu->addAction(tr("Rename"), this, [this] { inspector_->clipName()->setFocus(); inspector_->clipName()->selectAll(); })->setEnabled(chosen);
    menu->addAction(tr("Save as a picture"), this, [this, clip] { saveClipSnapshot(QString::fromStdString(clip)); })->setEnabled(chosen);
    menu->addSeparator();
    menu->addAction(tr("Cut") + QStringLiteral("\tCtrl+X"), this, [this] { copyClips(true); })->setEnabled(chosen);
    menu->addAction(tr("Copy") + QStringLiteral("\tCtrl+C"), this, [this] { copyClips(false); })->setEnabled(chosen);
    menu->addAction(tr("Paste") + QStringLiteral("\tCtrl+V"), this, [this] { pasteClips(); })->setEnabled(state_.canPaste());
    menu->addSeparator();
    menu->addAction(tr("Remove"), this, [this, layerId, clip] {
      if (state_.selectedClips.size() > 1) { state_.removeClips(); inspector_->refreshClip(); return; }
      const json::Value* layer = state_.layer(layerId());
      for (int column = 0; layer && column < state_.columns(); ++column)
        if (const json::Value* item = state_.clipAt(*layer, column); item && text(item->find("id")).toStdString() == clip) { state_.removeClip(layerId(), column); return; }
    })->setEnabled(chosen);
  });
  inspector_->layerMenuButton()->setMenu(menuBar()->actions().at(4)->menu());
  inspector_->clipMenuButton()->setMenu(menuBar()->actions().at(6)->menu());
  inspector_->compositionMenuButton()->setMenu(composition);

  QMenu* outputMenu = menuBar()->addMenu(tr("&Output"));
  outputMenu->addAction(tr("&Advanced…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A), this, &MainWindow::showOutputEditor);
  outputMenu->addSeparator();
  record_ = outputMenu->addAction(tr("&Record"), QKeySequence(Qt::CTRL | Qt::Key_R), this, &MainWindow::toggleRecording);
  record_->setCheckable(true);
  connect(record_, &QAction::toggled, transport_->record(), &QPushButton::setChecked);
  outputMenu->addAction(tr("&Snapshot"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P), this, &MainWindow::saveSnapshot);
  outputMenu->addSeparator();
  for (auto [action, label, key] : {std::tuple{&sendSpout_, tr("Send the composition over S&pout"), "share/spout"}, {&sendNdi_, tr("Send the composition over &NDI®"), "share/ndi"}}) {
    *action = outputMenu->addAction(label);
    (*action)->setCheckable(true);
    (*action)->setChecked(QSettings().value(QLatin1String(key)).toBool());
    connect(*action, &QAction::toggled, this, [this, key = QString::fromLatin1(key)](bool on) { QSettings().setValue(key, on); configureShare(); });
  }
  monitors_->menuButton()->setMenu(outputMenu);

  QMenu* shortcutsMenu = menuBar()->addMenu(tr("&Shortcuts"));
  shortcutsMenu->addAction(tr("Keyboard, MIDI, OSC and DMX…"), this, [this] { browser_->showTab(BrowserPanel::Control); });

  QMenu* view = menuBar()->addMenu(tr("&View"));
  for (const auto& [label, tab] : {std::pair{tr("Files"), BrowserPanel::Files}, {tr("Effects"), BrowserPanel::Effects}, {tr("Sources"), BrowserPanel::Sources}, {tr("Control"), BrowserPanel::Control}})
    view->addAction(label, this, [this, tab = tab] { browser_->showTab(tab); });
  view->addSeparator();
  QAction* help = view->addAction(tr("Help"));
  help->setCheckable(true);
  help->setChecked(browser_->helpVisible());
  connect(help, &QAction::toggled, browser_, &BrowserPanel::setHelpVisible);
  connect(browser_, &BrowserPanel::helpClosed, help, [help] { help->setChecked(false); });
  view->addAction(tr("&Reset layout"), this, [this] {
    vertical_->setSizes({ClipGrid::kTop + 3 * ClipGrid::kRow + 61, vertical_->height() - (ClipGrid::kTop + 3 * ClipGrid::kRow + 61)});
    horizontal_->setSizes({horizontal_->width() * 25 / 100, horizontal_->width() * 58 / 100, horizontal_->width() * 17 / 100});
    inspector_->splitter()->setSizes({inspector_->width() * 43 / 100, inspector_->width() * 57 / 100});
    monitors_->splitter()->setSizes({monitors_->height() / 2, monitors_->height() / 2});
  });
}

// ---------------------------------------------------------------- columns, decks, effects

void MainWindow::copyClips(bool cut) {
  if (!state_.copyClips(cut)) report(tr("Select a clip to copy or cut."));
}

void MainWindow::pasteClips() {
  const std::string layerId = state_.selectedLayerId.toStdString();
  const int column = slot_ >= 0 ? slot_ : state_.firstEmptySlot(layerId);
  const QString error = state_.pasteClips(layerId, column);
  if (!error.isEmpty()) { report(error); return; }
  inspector_->refreshClip();
  grid_->refreshPlayback();
}

void MainWindow::importInto(const QString& layerId, int column, bool sequence) {
  const QString pictures = QStringLiteral("*.png *.jpg *.jpeg *.webp *.bmp *.tif *.tiff");
  if (!sequence) {
    const QStringList files = chooseFiles(tr("Import media"), tr("Pictures, movies and sounds (%1 *.gif *.mov *.mp4 *.m4v *.webm *.mkv *.avi *.wav *.mp3 *.flac *.m4a *.aac *.aiff *.aif *.ogg)").arg(pictures), true);
    if (!files.isEmpty()) emit grid_->filesDropped(layerId, column, files);
    return;
  }
  const QStringList files = chooseFiles(tr("The first picture of the sequence"), tr("Pictures (%1)").arg(pictures), false);
  const double fps = files.isEmpty() ? 0 : chooseRate();
  if (fps <= 0) return;
  QString error;
  const std::string id = state_.placeMedia(layerId.toStdString(), column, "video", QDir::toNativeSeparators(files.first()).toStdString(), QFileInfo(files.first()).completeBaseName().toStdString(), &error, fps);
  if (id.empty()) report(error);
  else placed_.insert(QString::fromStdString(id));
}

QString MainWindow::askName(const QString& title, const QString& now) {
  if (!isVisible() || !nativeDialogsAllowed()) return {};  // never a dialog in an automated run
  bool ok = false;
  const QString name = QInputDialog::getText(this, title, title, QLineEdit::Normal, now, &ok).trimmed().left(120);
  return ok ? name : QString();
}

void MainWindow::triggerColumn(int column) {
  column_ = column;
  grid_->setActiveColumn(column);
  state_.triggerColumn(column, now(), "mouse");
  grid_->refreshPlayback();
}

void MainWindow::stepColumn(int step) {
  const int count = state_.columns();
  if (count > 0) triggerColumn(((column_ < 0 ? (step > 0 ? -1 : count) : column_) + step + count) % count);
}

// The next clip of a layer's row, round the end (stepLayerClip).
void MainWindow::stepClip(const std::string& layerId, int step) {
  const json::Value* layer = state_.layer(layerId);
  if (!layer) return;
  std::vector<std::string> clips;
  for (int column = 0; column < state_.columns(); ++column) if (const json::Value* clip = state_.clipAt(*layer, column)) clips.push_back(text(clip->find("id")).toStdString());
  if (clips.empty()) return;
  const auto found = std::find(clips.begin(), clips.end(), state_.activeClip(layerId));
  const int count = static_cast<int>(clips.size()), at = found == clips.end() ? (step > 0 ? -1 : count) : static_cast<int>(found - clips.begin());
  state_.trigger(layerId, clips[static_cast<std::size_t>((at + step + count) % count)], now());
}

void MainWindow::columnActions(int column, const QPoint& at) {
  QMenu menu(this);
  menu.addAction(tr("Insert before"), this, [this, column] { report(state_.insertColumn(column)); });
  menu.addAction(tr("Insert after"), this, [this, column] { report(state_.insertColumn(column + 1)); });
  menu.addAction(tr("Remove"), this, [this, column] { report(state_.removeColumn(column)); })->setEnabled(state_.columns() > 1);
  menu.exec(at);
}

void MainWindow::deckActions(const QString& deckId, const QPoint& at) {
  QMenu menu(this);
  menu.addAction(tr("New"), this, [this] { report(state_.addDeck()); });
  menu.addAction(tr("Rename…"), this, [this, deckId] {
    QString now;
    for (const auto& [id, name] : state_.decks()) if (QString::fromStdString(id) == deckId) now = QString::fromStdString(name);
    const QString name = askName(tr("Deck name"), now);
    if (!name.isEmpty()) report(state_.renameDeck(deckId.toStdString(), name));
  });
  int place = 0;
  const auto decks = state_.decks();
  for (std::size_t i = 0; i < decks.size(); ++i) if (QString::fromStdString(decks[i].first) == deckId) place = static_cast<int>(i);
  menu.addAction(tr("Move left"), this, [this, deckId, place] { report(state_.moveDeck(deckId.toStdString(), place - 1)); })->setEnabled(place > 0);
  menu.addAction(tr("Move right"), this, [this, deckId, place] { report(state_.moveDeck(deckId.toStdString(), place + 1)); })->setEnabled(place + 1 < static_cast<int>(decks.size()));
  menu.addAction(tr("Remove"), this, [this, deckId] { report(state_.removeDeck(deckId.toStdString())); })->setEnabled(state_.decks().size() > 1);
  menu.exec(at);
}

bool MainWindow::addEffect(const QString& type, bool audio, const QString& preset) {
  const bool clip = clipScope_ && state_.clip(state_.selectedLayerId.toStdString(), state_.selectedClipId);
  const int tab = inspector_->tabs()->currentIndex();
  AudioControls* sound = clip ? inspector_->clipAudio() : tab == Inspector::Composition ? inspector_->compositionAudio() : tab == Inspector::Group ? inspector_->groupAudio() : inspector_->layerAudio();
  EffectStack* video = clip ? inspector_->clipEffects() : tab == Inspector::Composition ? inspector_->compositionEffects() : tab == Inspector::Group ? inspector_->groupEffects() : inspector_->effects();
  return (audio ? sound->effects() : video)->add(type, preset);
}

// ---------------------------------------------------------------- Ableton Link

void MainWindow::setLink(std::unique_ptr<LinkSession> session) {
  link_ = std::move(session);
  linkState_ = {};
  transport_->link()->setVisible(link_->available());
  // On again if it was on; automated runs never join the network by themselves.
  if (link_->available() && nativeDialogsAllowed() && QSettings().value(QStringLiteral("link/enabled")).toBool()) enableLink(true);
}

void MainWindow::enableLink(bool on) {
  link_->syncStartStop(QSettings().value(QStringLiteral("link/startStop")).toBool());
  link_->enable(on);
  QSettings().setValue(QStringLiteral("link/enabled"), on);
  const LinkState now = link_->state(4);
  // Joining takes the session's tempo; an empty session takes ours.
  const json::Value* bpm = state_.project().find("bpm");
  linkTempo_ = now.tempo;
  if (on && now.peers == 0 && bpm && bpm->isNumber()) { linkTempo_ = bpm->asNumber(); link_->setTempo(linkTempo_); }
  linkState_ = {};
  followLink();
}

void MainWindow::followLink() {
  const LinkState before = linkState_;
  linkState_ = link_->state(4);
  if (linkState_.enabled != before.enabled || linkState_.peers != before.peers) {
    transport_->link()->setChecked(linkState_.enabled);
    transport_->link()->setText(linkState_.enabled ? tr("LINK %1").arg(linkState_.peers) : tr("LINK"));
  }
  if (!linkState_.enabled) return;
  const json::Value* bpm = state_.project().find("bpm");
  if (bpm && bpm->isNumber() && std::abs(linkState_.tempo - bpm->asNumber()) > 0.005 && std::abs(linkState_.tempo - linkTempo_) > 0.0001) {
    linkTempo_ = linkState_.tempo;
    state_.setCompositionValue("bpm", std::clamp(std::round(linkState_.tempo * 1000) / 1000, 20.0, 300.0));
    state_.amendHistory();
  }
  state_.syncBeat(linkState_.beat, now());
  if (before.enabled && before.playing != linkState_.playing && QSettings().value(QStringLiteral("link/startStop")).toBool()) state_.setPaused(!linkState_.playing);
}

// Our own tempo edits go to the session, its own do not go back.
void MainWindow::linkTempoChanged() {
  const json::Value* bpm = state_.project().find("bpm");
  if (!linkState_.enabled || !bpm || !bpm->isNumber() || std::abs(bpm->asNumber() - linkTempo_) < 0.002) return;
  linkTempo_ = bpm->asNumber();
  link_->setTempo(linkTempo_);
}

// ---------------------------------------------------------------- pictures of clips

// What decides how a clip looks, or nothing for clips that must not be opened
// for a picture: cameras, screens and other programs only start when triggered.
QByteArray MainWindow::pictureSource(const json::Value& clip) const {
  const QString kind = text(clip.find("kind")), source = text(clip.find("source"));
  if (kind == QLatin1String("audio") || kind == QLatin1String("effect")) return {};
  if (kind == QLatin1String("source"))
    if (const json::Value* definition = logic::Registry::instance().definition(logic::Registry::Kind::Source, source.toStdString())) {
      const QString live = text(definition->find("kind"));
      for (const char* outside : {"capture", "screen", "spout", "ndi", "router"}) if (live == QLatin1String(outside)) return {};
    }
  for (const char* outside : {"capture", "screen", "spout", "ndi", "router"}) if (source == QLatin1String(outside)) return {};
  QByteArray out;
  for (const char* key : {"kind", "source", "path", "color", "params", "effects", "fit"}) {
    const json::Value* value = clip.find(key);
    out += value ? QByteArray::fromStdString(json::serialize(*value)) : QByteArray();
    out += '|';
  }
  return out;
}

// One picture at a time, for the clips of the deck that is shown.
void MainWindow::updateWaveforms() {
  if (waveWaits_ || !engine_.connected()) return;
  for (const json::Value* layer : state_.layersTopDown())
    for (int column = 0; column < state_.columns(); ++column) {
      const json::Value* clip = state_.clipAt(*layer, column);
      if (!clip) continue;
      const QString id = text(clip->find("id")), kind = text(clip->find("kind"));
      // A paired sound file, or the file's own sound.
      const json::Value* paired = clip->find("audio");
      QString path = paired && paired->isObject() ? text(paired->find("path")) : QString();
      if (path.isEmpty() && (kind == QLatin1String("audio") || kind == QLatin1String("video"))) path = text(clip->find("path"));
      if (path.isEmpty() || heard_.value(id) == path) continue;
      waveWaits_ = true;
      engine_.request(protocol::Command::AudioWaveform, json::Object{{"path", path.toStdString()}}, [this, id, path](bool ok, const json::Value& reply, const QString&) {
        waveWaits_ = false;
        if (ok && reply.find("pending")) return;  // asked again on the next round
        heard_[id] = path;
        const json::Value* peaks = ok ? reply.find("peaks") : nullptr;
        if (!peaks || !peaks->isString()) { grid_->setWaveform(id, {}); return; }  // no sound in it
        const std::vector<std::uint8_t> bytes = protocol::base64Decode(peaks->asString());
        grid_->setWaveform(id, QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())));
        inspector_->clipProperties()->update();
      });
      return;
    }
}

void MainWindow::updatePictures() {
  updateWaveforms();
  if (pictureWaits_ || !engine_.connected() || loadTimer_.isActive()) return;
  for (const json::Value* layer : state_.layersTopDown())
    for (int column = 0; column < state_.columns(); ++column) {
      const json::Value* clip = state_.clipAt(*layer, column);
      if (!clip) continue;
      const QString id = text(clip->find("id"));
      const QByteArray source = pictureSource(*clip);
      if (source.isEmpty() || pictured_.value(id) == source || pictureTries_.value(id) > 25) continue;
      const bool media = !text(clip->find("path")).isEmpty();
      if (media && !prepared_.contains(id)) continue;
      const auto number = [&](const char* key, double fallback) { const json::Value* v = clip->find(key); return v && v->isNumber() ? v->asNumber() : fallback; };
      // Where it plays, so that a playing movie is not sent elsewhere; else a little way in.
      const auto playing = state_.clipPosition(text(layer->find("id")).toStdString(), id.toStdString());
      const double time = (playing ? *playing : number("inPoint", 0) + 0.1 * (number("outPoint", 1) - number("inPoint", 0))) * number("duration", 1);
      pictureWaits_ = true;
      engine_.request(protocol::Command::ClipPreview, json::Object{{"clipId", id.toStdString()}, {"time", time}, {"width", 2 * ClipGrid::kSlot}, {"height", 2 * ClipGrid::kSlot * 9 / 16}},
                      [this, id, source](bool ok, const json::Value& reply, const QString&) {
                        pictureWaits_ = false;
                        const QImage picture = ok ? pictureOf(reply) : QImage();
                        if (picture.isNull()) { ++pictureTries_[id]; return; }
                        pictureTries_.remove(id);
                        pictured_[id] = source;
                        grid_->setThumbnail(id, picture);
                        if (id.toStdString() == state_.selectedClipId) inspector_->setClipPicture(picture);
                      });
      return;
    }
}

void MainWindow::showEffectPreview(const QString& type, const QString& preset) {
  const json::Value* definition = logic::Registry::instance().definition(logic::Registry::Kind::Effect, type.toStdString());
  if (!definition) return;
  json::Object params;
  if (const json::Value* list = definition->find("params"); list && list->isArray())
    for (const json::Value& param : list->asArray()) if (const json::Value* value = param.find("default")) params[text(param.find("key")).toStdString()] = *value;
  json::Object effect{{"id", "effect-preview"}, {"type", type.toStdString()}, {"enabled", true}, {"opacity", 1}, {"blend", "normal"}, {"params", params}};
  const json::Value stored = preset.isEmpty() ? json::Value() : EffectPresets::instance().find(type, false, preset);
  if (stored.isObject()) for (const char* key : {"params", "opacity", "blend"}) if (const json::Value* value = stored.find(key)) effect[key] = *value;
  showPreviewOf(QString());
  previewEffect_ = effect;
  requestPreview();
  monitors_->setPreviewName(tr("%1 over the composition").arg(text(definition->find("name"))));
}

void MainWindow::showPreviewOf(const QString& clipId) {
  previewEffect_ = json::Value();
  previewClip_ = clipId;
  previewSince_ = now();
  const json::Value* clip = state_.clip(state_.selectedLayerId.toStdString(), clipId.toStdString());
  monitors_->setPreviewName(clip ? text(clip->find("name")) : QString());
  monitors_->preview()->clear();
  previewAsked_.clear();
  requestPreview();
  inspector_->setClipPicture(grid_->thumbnail(clipId));
}

// The selected clip in the preview monitor: where it plays, or else playing
// for itself.
void MainWindow::requestPreview() {
  if (previewWaits_ || !engine_.connected()) return;
  if (monitors_->preview()->textures()) { subscribePreview(); return; }
  if (!monitors_->preview()->isVisible()) return;
  if (previewEffect_.isObject()) {
    previewWaits_ = true;
    const QSize size = monitors_->preview()->size().boundedTo({640, 360});
    engine_.request(protocol::Command::ClipPreview, json::Object{{"effect", previewEffect_}, {"width", size.width()}, {"height", size.height()}}, [this](bool ok, const json::Value& reply, const QString&) {
      previewWaits_ = false;
      if (ok && previewEffect_.isObject()) monitors_->preview()->setPicture(pictureOf(reply));
    });
    return;
  }
  if (previewClip_.isEmpty()) return;
  const std::string layerId = state_.selectedLayerId.toStdString(), id = previewClip_.toStdString();
  const json::Value* clip = state_.clip(layerId, id);
  if (!clip) { showPreviewOf(QString()); return; }
  if (pictureSource(*clip).isEmpty() && !state_.clipPosition(layerId, id)) return;
  const auto number = [&](const char* key, double fallback) { const json::Value* v = clip->find(key); return v && v->isNumber() ? v->asNumber() : fallback; };
  const double duration = std::max(0.01, number("duration", 1)), in = number("inPoint", 0), out = std::max(in + 0.001, number("outPoint", 1));
  const double time = state_.clipPosition(layerId, id).value_or(in + std::fmod((now() - previewSince_) / duration, out - in)) * duration;
  previewWaits_ = true;
  const QSize size = monitors_->preview()->size().boundedTo({640, 360});
  engine_.request(protocol::Command::ClipPreview, json::Object{{"clipId", id}, {"time", time}, {"width", size.width()}, {"height", size.height()}}, [this, clipId = previewClip_](bool ok, const json::Value& reply, const QString&) {
    previewWaits_ = false;
    if (ok && clipId == previewClip_) monitors_->preview()->setPicture(pictureOf(reply));
  });
}

// The preview monitor as the engine draws it, with each of its frames. It is
// told again only when something about it has changed.
void MainWindow::subscribePreview() {
  PreviewView* view = monitors_->preview();
  const auto side = [&](const char* key, int fallback) { const json::Value* v = state_.project().find(key); return v && v->isNumber() ? static_cast<int>(v->asNumber()) : fallback; };
  view->setShape({side("width", 1280), side("height", 720)});
  json::Object body{{"view", "preview"}};
  const bool shown = view->isVisible() && !isMinimized();
  if (shown) {
    const QSize size = view->pictureSize().boundedTo({1920, 1080});
    body["transport"] = "texture";
    body["maxRate"] = preferences_.monitorRate;
    body["width"] = std::max(16, size.width());
    body["height"] = std::max(16, size.height());
    body["check"] = 8 * view->devicePixelRatioF();
    if (previewEffect_.isObject()) body["effect"] = previewEffect_;
    else if (!previewClip_.isEmpty()) {
      const std::string layerId = state_.selectedLayerId.toStdString(), id = previewClip_.toStdString();
      const json::Value* clip = state_.clip(layerId, id);
      if (!clip) { showPreviewOf(QString()); return; }
      // A camera is not opened to look at it: it shows once it plays.
      body["clipId"] = id;
      body["idle"] = !pictureSource(*clip).isEmpty();
    }
  }
  const std::string asked = json::serialize(body);
  if (asked == previewAsked_) return;
  previewAsked_ = asked;
  engine_.request(shown ? protocol::Command::MonitorSubscribe : protocol::Command::MonitorUnsubscribe, body, [this](bool ok, const json::Value&, const QString& error) {
    if (!ok) toasts_->post(QStringLiteral("preview-monitor"), tr("Preview monitor: %1").arg(error));
  });
}

bool MainWindow::drawWindow(QEvent* request) {
  if (monitor_ && monitor_->textures() && !std::exchange(outputWaits_, false) && now() - outputShown_ < 0.03) {
    drawingHeld_ = true;
    heldTimer_.start();
    return true;
  }
  drawingHeld_ = false;
  const double begin = now();
  const bool done = QMainWindow::event(request);
  ahead_ = monitor_ && monitor_->textures() && now() - begin > 0.01;
  return done;
}

bool MainWindow::connectEngine(const EngineConnection::Options& options, QString* error) {
  statusBar()->showMessage(tr("Starting the engine…"));
  if (!engine_.start(options, error)) {
    statusBar()->showMessage(tr("Engine not running"));
    return false;
  }
  const json::Value& hello = engine_.hello();
  statusBar()->showMessage(tr("Engine %1 (%2 %3)").arg(text(hello.find("engine")), text(hello.find("backend")), text(hello.find("adapter"))), 6000);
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
    texture->release = [this](int slot) { engine_.send(protocol::Command::MonitorRelease, json::Object{{"view", "program"}, {"slot", slot}}); };
    monitors_->preview()->enableTextures()->release = [this](int slot) { engine_.send(protocol::Command::MonitorRelease, json::Object{{"view", "preview"}, {"slot", slot}}); };
  } else {
    monitor_->disableTextures();
    monitors_->preview()->disableTextures();
    if (!monitor_->open(engine_.framesName(), &problem)) toasts_->post(QStringLiteral("monitor-ring"), tr("Program monitor: %1").arg(problem));
  }
  subscribed_.clear();  // a new engine knows no subscriptions
  if (!status_.open(engine_.statusName(), &problem)) toasts_->post(QStringLiteral("engine-status"), tr("Level meters: %1").arg(problem));
  defineShaders(IsfLibrary::instance().defineBody());
  sendProject();
  prepared_.clear();
  pictured_.clear();
  pictureTries_.clear();
  pictureWaits_ = previewWaits_ = waveWaits_ = false;
  previewAsked_.clear();
  heard_.clear();
  prepareMedia();
  // The displays outputs can go to, now and when they change.
  engine_.request(protocol::Command::DisplaysQuery, json::Object{}, [this](bool ok, const json::Value& reply, const QString&) { if (ok) setDisplays(reply.find("displays")); });
  // A restarted engine opens the outputs that were on.
  if (outputsOn_) engine_.request(protocol::Command::OutputOpen, json::Object{{"screens", "all"}});
  // Audio output from Preferences.
  if (preferences_.audioOutput) configureAudioOutput();
  prolink_->restore();
  if (controlOutputs_->dmxActive()) configureDmx();  // a restarted engine goes on sending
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

void MainWindow::configureAudioOutput() {
  if (!engine_.connected()) return;
  engine_.request(protocol::Command::AudioConfig, json::Object{{"outputDevice", preferences_.audioOutput ? json::Value(preferences_.outputDevice.toStdString()) : json::Value()}}, [this](bool ok, const json::Value&, const QString& error) {
    if (!ok) toasts_->post(QStringLiteral("audio-output"), tr("Audio output: %1").arg(error));
  });
}

void MainWindow::configureDmx() {
  const json::Value request = controlOutputs_->dmxRequest();
  if (!engine_.connected()) {
    if (controlOutputs_->dmxActive()) { controlOutputs_->setDmxActive(false); toasts_->post(QStringLiteral("dmx-output"), tr("DMX output needs the engine.")); }
    return;
  }
  engine_.request(protocol::Command::DmxOutput, request, [this](bool ok, const json::Value&, const QString& error) {
    if (ok) return;
    controlOutputs_->setDmxActive(false);
    toasts_->post(QStringLiteral("dmx-output"), tr("DMX output: %1").arg(error));
  });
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

// Once for each engine frame, a little before it: a timer of our own would give
// some frames two states and others none, which shows in everything animated.
void MainWindow::scheduleTick(double frameTime) {
  constexpr double kFrame = 1.0 / 60, kLead = 0.005;
  const double at = platform::now();
  if (frameTime <= 0 || at - frameTime > 0.25) { frameTimer_.start(16); return; }  // no engine
  double next = frameTime + kFrame * std::ceil((at + kLead - frameTime) / kFrame);
  if (next < framed_ + kFrame / 2) next += kFrame;
  framed_ = next;
  frameTimer_.start(std::max(1, static_cast<int>(std::lround((next - kLead - at) * 1000))));
}

void MainWindow::tick() {
  double frameTime = 0;
  const auto again = qScopeGuard([&] { scheduleTick(frameTime); });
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
    for (const auto& message : state_.midiFeedback([this](const std::string& path) { return actionState(path); })) midi_.send(QString::fromStdString(message.device), message.bytes);
  if (midi_.enabled() && now() - ledsAt_ > 0.03) { ledsAt_ = now(); controllers_.sync(); }
  followLink();
  if (controlOutputs_->oscEnabled() && now() - oscSentAt_ > 0.05) {
    oscSentAt_ = now();
    controlOutputs_->sendOsc(state_.oscFeedback([this](const std::string& path) { return actionState(path); }));
  }
  if (!engine_.connected()) return;
  if (!loadTimer_.isActive()) sendPatch();
  // Levels of the engine's last frame: meters, and the spectra Audio Analysis reads.
  if (std::optional<Levels> levels = status_.read()) {
    frameTime = levels->time;
    const auto show = [&](LevelMeter* meter, const std::string& id) {
      const auto found = levels->meters.find(id);
      const Levels::Meter level = found != levels->meters.end() ? found->second : Levels::Meter{};
      meter->setLevels(level.peak, level.rms);
    };
    show(masterMeter_, "");
    if (const auto master = levels->meters.find(""); master != levels->meters.end()) grid_->setLevel(std::sqrt(std::max(master->second.peak[0], master->second.peak[1])));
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
  const double at = now();
  json::Value frame = state_.transportFrame(at);
  (*json::mutableObject(frame))["at"] = at + origin_;
  prolink_->follow().update(at);
  if (const json::Value* beat = frame.find("beat"); beat && beat->isNumber()) transport_->setBeat(beat->asNumber());
  engine_.send(protocol::Command::TransportFrame, frame);
  if (state_.spectrumRequests() != subscribed_) {
    subscribed_ = state_.spectrumRequests();
    json::Array sources;
    for (const auto& [source, id] : subscribed_) sources.push_back(json::Object{{"source", source}, {"id", id}});
    engine_.request(protocol::Command::SpectrumSubscribe, json::Object{{"sources", sources}});
  }
}

void MainWindow::selectLayer(const QString& layerId) {
  if (state_.selectedLayerId == layerId) return;
  state_.selectedClipId.clear();
  state_.selectedClips.clear();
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
    if (ok) addSnapshot(path);
    else toasts_->post(QStringLiteral("snapshot"), tr("Snapshot: %1").arg(error), 5000);
    if (ok) emit snapshotSaved(path);
  });
}

// Into the first empty slot of the bottom layer, as in the Electron app.
void MainWindow::addSnapshot(const QString& path) {
  const auto layers = state_.layersTopDown();
  const std::string bottom = layers.empty() ? std::string() : text(layers.back()->find("id")).toStdString();
  const int column = bottom.empty() ? -1 : state_.firstEmptySlot(bottom);
  QString error;
  const bool added = column >= 0 && !state_.placeMedia(bottom, column, "image", path.toStdString(), QFileInfo(path).completeBaseName().toStdString(), &error).empty();
  toasts_->forget(QStringLiteral("snapshot"));
  toasts_->post(QStringLiteral("snapshot"), added ? tr("Saved %1 and added it to the bottom layer").arg(path) : tr("Saved %1. The bottom layer has no free slot for it.").arg(path), 5000);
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
    if (ok) addSnapshot(path);
    else toasts_->post(QStringLiteral("snapshot"), tr("Snapshot: %1").arg(error), 5000);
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
  if (event->type() == QEvent::MouseButtonPress && inspector_)
    if (auto* pressed = qobject_cast<QWidget*>(watched)) {
      if (inspector_->clipPanel()->isAncestorOf(pressed)) clipScope_ = true;
      else if (inspector_->contextPanel()->isAncestorOf(pressed)) clipScope_ = false;
    }
  // While a shortcut is learned a click chooses what it drives, and does nothing else.
  if ((event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick) && shortcuts_ && shortcuts_->capturing())
    if (auto* pressed = qobject_cast<QWidget*>(watched); pressed && pressed->window() == this)
      if (const QString path = shortcutTarget(pressed, static_cast<QMouseEvent*>(event)->position().toPoint()); !path.isEmpty()) {
        if (event->type() == QEvent::MouseButtonPress) shortcuts_->setTarget(path);
        return true;
      }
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

bool MainWindow::actionState(const std::string& path) {
  const QStringList parts = QString::fromStdString(path).split(QLatin1Char('/'));
  if (parts.size() < 3) return false;
  const std::string id = parts[2].toStdString();
  if (parts[1] == QLatin1String("deck")) return state_.selectedDeckId() == id;
  if (parts[1] != QLatin1String("clip")) return false;
  for (const json::Value* layer : state_.layersTopDown()) if (state_.activeClip(text(layer->find("id")).toStdString()) == id) return true;
  return false;
}

QString MainWindow::shortcutTarget(QWidget* widget, const QPoint& at) const {
  if (grid_->viewport() == widget) return grid_->shortcutAt(at);
  if (deckRow_->decks() == widget) {
    const int tab = deckRow_->decks()->tabAt(at);
    return tab < 0 ? QString() : QStringLiteral("action/deck/") + deckRow_->decks()->tabData(tab).toString();
  }
  const QString clip = QString::fromStdString(state_.selectedClipId), group = QString::fromStdString(state_.groupOf(state_.selectedLayerId.toStdString()));
  for (QWidget* part = widget; part && part != this; part = part->parentWidget()) {
    const QString name = part->objectName();
    for (const auto& [object, path] : {std::pair{"crossfader", "composition/crossfader"}, {"bpm", "composition/bpm"}, {"pause", "composition/paused"}, {"blackout", "composition/blackout"},
                                       {"tap", "action/composition/tap"}, {"resync", "action/composition/resync"}})
      if (name == QLatin1String(object)) return QLatin1String(path);
    QString key = name.startsWith(QLatin1String("param:")) || name.startsWith(QLatin1String("value:")) ? name.mid(6) : QString();
    for (const auto& [object, property] : {std::pair{"layerOpacity", "opacity"}, {"groupOpacity", "opacity"}, {"effectOpacity", "opacity"}, {"layerBypass", "bypass"}, {"layerSolo", "solo"}, {"volume", "volume"}, {"pan", "pan"}})
      if (name == QLatin1String(object)) key = QLatin1String(property);
    if (key.isEmpty()) continue;
    for (QWidget* owner = part->parentWidget(); owner && owner != this; owner = owner->parentWidget()) {
      QString path;
      if (const auto* stack = qobject_cast<EffectStack*>(owner)) path = QStringLiteral("%1/%2/%3").arg(stack->audio() ? QStringLiteral("audiofx") : QStringLiteral("effect"), QString::fromStdString(stack->selectedEffect()), key);
      else if (owner->objectName() == QLatin1String("compositionSection")) path = QStringLiteral("composition/") + (key == QLatin1String("volume") ? QStringLiteral("masterVolume") : key);
      else if (owner->objectName() == QLatin1String("layerSection")) path = QStringLiteral("layer/%1/%2").arg(state_.selectedLayerId, key);
      else if (owner->objectName() == QLatin1String("groupSection")) path = QStringLiteral("group/%1/%2").arg(group, key);
      else if (owner->objectName() == QLatin1String("clipSection")) path = QStringLiteral("clip/%1/%2").arg(clip, key);
      else continue;
      json::Value project = state_.project();
      return logic::resolvePath(project, path.toStdString()) ? path : QString();
    }
  }
  return {};
}

// runAction of the Electron app's app.js. `pressed` ends what plays only while held.
void MainWindow::runAction(const std::string& path, bool pressed) {
  const QStringList parts = QString::fromStdString(path).split(QLatin1Char('/'));
  if (parts.size() < 3 || parts[0] != QLatin1String("action")) return;
  const QString kind = parts[1], what = parts.value(3);
  const std::string id = parts[2].toStdString(), holder = "shortcut:" + path;
  if (kind == QLatin1String("column")) {
    const int column = parts[2].toInt();
    if (!pressed) { state_.releaseColumn(column, holder); return; }
    column_ = column;
    grid_->setActiveColumn(column);
    state_.triggerColumn(column, now(), holder);
  } else if (kind == QLatin1String("clip")) {
    const std::string layerId = ProLinkFollow::layerOf(state_, id);
    if (layerId.empty()) return;
    if (pressed) state_.trigger(layerId, id, now(), holder, state_.selectedLayerId.toStdString());
    else state_.release(layerId, id, holder);
  } else if (!pressed) {
    return;
  } else if (kind == QLatin1String("layer")) {
    if (what == QLatin1String("clear")) state_.stopLayer(id);
    else if (what == QLatin1String("next")) stepClip(id, 1);
    else if (what == QLatin1String("previous")) stepClip(id, -1);
  } else if (kind == QLatin1String("group") && what == QLatin1String("clear")) {
    for (const json::Value* layer : state_.layersTopDown()) if (text(layer->find("groupId")) == parts[2]) state_.stopLayer(text(layer->find("id")).toStdString());
  } else if (kind == QLatin1String("deck")) {
    state_.selectDeck(id);
    rebuildDecks();
  } else if (kind == QLatin1String("composition")) {
    if (id == "clear") { for (const json::Value* layer : state_.layersTopDown()) state_.stopLayer(text(layer->find("id")).toStdString()); }
    else if (id == "tap") transport_->tap(now());
    else if (id == "resync") state_.resync(now());
    else if (id == "fade-a" || id == "fade-b") { const char side = id == "fade-a" ? 'A' : 'B'; crossfaderButton(side, true); crossfaderButton(side, false); }
    else if (id == "next-column") stepColumn(1);
    else if (id == "previous-column") stepColumn(-1);
  }
  grid_->refreshPlayback();
}

void MainWindow::rebuildDecks() {
  deckRow_->rebuild();
  deckRow_->refresh();
  transport_->refresh();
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

void MainWindow::applyView() {
  grid_->setView({preferences_.showAudioControls, preferences_.showLayerTransport, preferences_.showTransitions});
  for (AudioControls* audio : {inspector_->layerAudio(), inspector_->groupAudio(), inspector_->clipAudio(), inspector_->compositionAudio()}) audio->setControlsShown(preferences_.showAudioControls);
  masterMeter_->setVisible(preferences_.showAudioControls);
}

void MainWindow::showPreferences() {
  json::Value inputs, outputs;
  if (engine_.connected()) {
    QString problem;
    const json::Value sources = engine_.requestSync(protocol::Command::LiveSources, json::Object{}, &problem, 5000);
    if (const json::Value* list = sources.find("audioInputs")) inputs = *list;
    if (const json::Value* list = sources.find("audioOutputs")) outputs = *list;
  }
  PreferencesDialog dialog(preferences_, this, inputs, outputs);
  if (dialog.exec() != QDialog::Accepted) return;
  preferences_ = dialog.result();
  preferences_.write();
  applyView();
  midiClock_.enabled = preferences_.midiClockSync;
  configureAudioOutput();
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
  settings.setValue(QStringLiteral("window/bank"), vertical_->saveState());
  settings.setValue(QStringLiteral("window/panels"), horizontal_->saveState());
  settings.setValue(QStringLiteral("window/inspectors"), inspector_->splitter()->saveState());
  settings.setValue(QStringLiteral("window/monitors"), monitors_->splitter()->saveState());
  settings.setValue(QStringLiteral("window/help"), browser_->helpVisible());
  frameTimer_.stop();
  engine_.stop();
  event->accept();
}

}  // namespace prism::ui
