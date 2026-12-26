// Qt UI tests for the stage 3A shell (docs/cpp-port-plan.md): the layout
// rules of tests/ui/reference-layout.spec.js and workspace.spec.js re-expressed
// against the widgets, the clip bank and inspector against the project and
// transport, and a live program monitor fed by a real engine
// (PRISM_ENGINE_PATH; skipped without it).
#include <QBuffer>
#include <QDataStream>
#include <QHeaderView>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTime>
#include <QRandomGenerator>
#include <QToolButton>
#include <QUdpSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrlQuery>
#include <QtTest>

#include <atomic>
#include <mutex>
#include <thread>

#include "animation_editor.h"
#include "animation_strip.h"
#include "controllers.h"
#include "param_control.h"
#include "property_panel.h"
#include "converter_panel.h"
#include "effect_browser.h"
#include "files_panel.h"
#include "isf_library.h"
#include "isf_library_dialog.h"
#include "logic/animation.h"
#include "logic/model.h"
#include "logic/osc.h"
#include "logic/prolink.h"
#include "protocol/base64.h"
#include "logic/registry.h"
#include "effect_presets.h"
#include "logic/playback.h"
#include "main_window.h"
#include "platform/clock.h"
#include "platform/shared_memory.h"
#pragma push_macro("slots")
#undef slots
#include "status/frame_ring_layout.h"
#pragma pop_macro("slots")
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#include <d3d11_1.h>
#endif
#include "rows.h"
#include "texture_monitor.h"
#include "theme.h"

using namespace prism;
using namespace prism::ui;

namespace {
QRect inCentral(QWidget* widget, QWidget* central) { return QRect(widget->mapTo(central, QPoint(0, 0)), widget->size()); }
QString str(const json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }

// The first row/column with a clip, and the first empty slot in that row.
struct Cells { int row = -1, clipColumn = -1, emptyColumn = -1; };
Cells findCells(ClipGrid* grid) {
  Cells cells;
  for (int row = 0; row < grid->rowCount() && cells.row < 0; ++row) {
    int clip = -1, empty = -1;
    for (int column = 0; column < grid->columnCount(); ++column) {
      if (grid->clipAt(row, column).empty()) { if (empty < 0) empty = column; }
      else if (clip < 0) clip = column;
    }
    if (clip >= 0 && empty >= 0) cells = {row, clip, empty};
  }
  return cells;
}
QPoint cellCenter(ClipGrid* grid, int row, int column) { return grid->slotRect(row, column).center(); }

// Pro DJ Link packets in the layouts of tests/prolink-fixtures.mjs.
QByteArray proLinkPacket(int type, int length) {
  QByteArray packet(length, '\0');
  const char header[] = {0x51, 0x73, 0x70, 0x74, 0x31, 0x57, 0x6d, 0x4a, 0x4f, 0x4c};
  std::memcpy(packet.data(), header, 10);
  packet[0x0a] = static_cast<char>(type);
  return packet;
}
void put32(QByteArray& p, int at, quint32 v) { for (int i = 0; i < 4; ++i) p[at + i] = static_cast<char>(v >> (24 - 8 * i)); }
void pitch(QByteArray& p, int at, double percent) {
  const auto value = static_cast<quint32>(std::lround(0x100000 + percent / 100 * 0x100000));
  p[at] = static_cast<char>(value >> 16); p[at + 1] = static_cast<char>(value >> 8); p[at + 2] = static_cast<char>(value);
}
QByteArray statusPacket(int device, quint32 beat, int bpm100) {
  QByteArray p = proLinkPacket(0x0a, 0xd4);
  std::memcpy(p.data() + 0x0b, "CDJ-3000", 8);
  p[0x21] = static_cast<char>(device); p[0x28] = static_cast<char>(device); p[0x29] = 3; p[0x2a] = 1;
  p[0x7b] = 0x03;                                   // playing
  p[0x89] = static_cast<char>(0x40 | 0x20 | 0x08);  // playing, master, on air
  p[0x92] = static_cast<char>(bpm100 >> 8); p[0x93] = static_cast<char>(bpm100);
  pitch(p, 0x99, 0);
  put32(p, 0xa0, beat);
  p[0xa6] = static_cast<char>(1 + (beat - 1) % 4);
  put32(p, 0xc8, 7);
  return p;
}
QByteArray beatPacket(int device, int bpm100, int beatInBar) {
  QByteArray p = proLinkPacket(0x28, 0x60);
  std::memcpy(p.data() + 0x0b, "CDJ-3000", 8);
  p[0x21] = static_cast<char>(device);
  put32(p, 0x24, 468);
  pitch(p, 0x55, 0);
  p[0x5a] = static_cast<char>(bpm100 >> 8); p[0x5b] = static_cast<char>(bpm100);
  p[0x5c] = static_cast<char>(beatInBar);
  return p;
}
}  // namespace

class UiTests : public QObject {
  Q_OBJECT

 private:
  QTemporaryDir settingsDir_;

 private slots:
  void initTestCase() {
    qputenv("PRISM_UI_TEST", "1");
    // Settings go to a scratch INI file, never the user's registry.
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir_.path());
    QCoreApplication::setOrganizationName(QStringLiteral("PrismVJ-tests"));
    QCoreApplication::setApplicationName(QStringLiteral("prism-ui-tests"));
    // The profile (the ISF Library folder) is scratch too.
    qputenv("PRISM_TEST_DATA", QDir(settingsDir_.path()).filePath(QStringLiteral("profile")).toUtf8());
    QString error;
    QVERIFY2(ProjectState::loadCatalog(QStringLiteral(PRISM_SOURCE_CATALOG), &error), qPrintable(error));
    theme::apply(*qApp);
  }

  // The reference layout (tests/ui/reference-layout.spec.js): the clip bank on
  // top, then the decks, the transport and, side by side, the monitors, the
  // composition or layer, the clip and the browser. Nothing overlaps.
  void layoutFollowsTheReference() {
    for (const QSize size : {QSize(1600, 1000), QSize(1360, 900), QSize(1920, 1080), QSize(1100, 650)}) {
      MainWindow window;
      window.resize(size);
      window.show();
      QVERIFY(QTest::qWaitForWindowExposed(&window));
      QWidget* central = window.centralWidget();
      const auto at = [&](QWidget* widget) { return inCentral(widget, central); };
      const QRect grid = at(window.clipGrid()), decks = at(window.deckRow()), transport = at(window.transportBar()), output = at(window.monitor()), preview = at(window.monitors()->preview()),
                  context = at(window.inspector()->contextPanel()), clip = at(window.inspector()->clipPanel()), browser = at(window.browser());
      const QString where = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
      QVERIFY2(grid.bottom() < decks.top() && decks.bottom() < transport.top() && transport.bottom() < output.top(), qPrintable(where));
      QVERIFY2(output.bottom() < preview.top(), qPrintable(where));
      QVERIFY2(output.right() < context.left() && preview.right() < context.left(), qPrintable(where));
      QVERIFY2(context.right() < clip.left() && clip.right() < browser.left(), qPrintable(where));
      QCOMPARE(context.top(), clip.top());
      QCOMPARE(context.top(), browser.top());
      for (const QRect& box : {grid, decks, transport, output, preview, context, clip, browser}) QVERIFY2(central->rect().contains(box), qPrintable(where));
      QVERIFY2(grid.height() >= ClipGrid::kTop + ClipGrid::kRow && output.width() >= 160 && output.height() >= 60 && preview.height() >= 60, qPrintable(where));
      QCOMPARE(grid.width(), central->width());
      QVERIFY(!window.mainSplitter()->childrenCollapsible() && !window.panelSplitter()->childrenCollapsible());
      QCOMPARE(window.mainSplitter()->count(), 2);  // toasts float above, they are not a pane
      // The panels scroll up and down only.
      auto* pane = window.findChild<QScrollArea*>(QStringLiteral("inspectorScroll"));
      QVERIFY2(pane && pane->widget()->width() <= pane->viewport()->width(), qPrintable(where));
    }
    // The measures of the reference: 88 px columns, 89 px layers.
    MainWindow window;
    ClipGrid* grid = window.clipGrid();
    QCOMPARE(grid->slotRect(0, 1).x() - grid->slotRect(0, 0).x(), 88);
    QCOMPARE(grid->slotRect(1, 0).y() - grid->slotRect(0, 0).y(), 89);
    QCOMPARE(grid->slotRect(0, 0).x(), 283);
    QCOMPARE(grid->columnRect(0).x(), 283);
  }

  // Every control of a layer's strip, the composition's row and a column head.
  void layerStripControls() {
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ClipGrid* grid = window.clipGrid();
    ProjectState& state = window.state();
    const std::string layerId = grid->layerAt(1);
    using Part = ClipGrid::Part;
    const auto click = [&](Part part) { QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(1, part).center()); };
    const auto value = [&](const char* key) { return state.layer(layerId)->find(key); };
    click(Part::Bypass);
    QVERIFY(value("bypass")->asBool());
    click(Part::Solo);
    QVERIFY(value("solo")->asBool());
    click(Part::Bypass);
    QVERIFY(!value("bypass")->asBool());
    click(Part::BusB);
    QCOMPARE(str(value("group")), QStringLiteral("B"));
    click(Part::BusB);
    QCOMPARE(str(value("group")), QStringLiteral("none"));
    // The faders: the middle is a half, the bottom is nothing, a double click is all.
    for (const auto& [part, key] : {std::pair{Part::Opacity, "opacity"}, {Part::Volume, "volume"}, {Part::Av, "av"}}) {
      const QRect track = grid->partRect(1, part);
      QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, track.center());
      QVERIFY2(std::abs(value(key)->asNumber() - 0.5) < 0.03, key);
      QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, QPoint(track.center().x(), track.bottom()));
      QCOMPARE(value(key)->asNumber(), 0.0);
      QTest::mouseDClick(grid->viewport(), Qt::LeftButton, {}, track.center());
      QCOMPARE(value(key)->asNumber(), 1.0);
    }
    // Ejecting, a column, and the picture of what plays.
    QSignalSpy cleared(grid, &ClipGrid::layerCleared);
    click(Part::Eject);
    QCOMPARE(cleared.count(), 1);
    state.transportFrame(1);
    QVERIFY(state.activeClip(layerId).empty());
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->columnRect(1).center());
    QCOMPARE(grid->activeColumn(), 1);
    state.transportFrame(2);
    QCOMPARE(state.activeClip(layerId), grid->clipAt(1, 1));
    // A clip's name selects it and leaves the layer playing what it plays.
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(1, Part::SlotName, 2).center());
    QCOMPARE(state.selectedClipId, grid->clipAt(1, 2));
    QCOMPARE(state.activeClip(layerId), grid->clipAt(1, 1));
    QCOMPARE(window.inspector()->clipName()->text(), grid->clipName(1, 2));
    // Clips move and are copied between slots.
    const std::string moved = grid->clipAt(1, 2);
    QVERIFY(state.moveClip(moved, layerId, 6, false).isEmpty());
    QCOMPARE(grid->clipAt(1, 6), moved);
    QVERIFY(grid->clipAt(1, 2).empty());
    QVERIFY(state.moveClip(moved, layerId, 7, true).isEmpty());
    QCOMPARE(grid->clipName(1, 7), grid->clipName(1, 6));
    QVERIFY(grid->clipAt(1, 7) != moved);
  }

  // Tempo, tapping, pausing, decks and columns from the bars; effects and
  // sources dropped from the browser.
  void barsAndDrops() {
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    TransportBar* bar = window.transportBar();
    const auto bpm = [&] { return state.project().find("bpm")->asNumber(); };
    bar->bpm()->setValue(128);
    QCOMPARE(bpm(), 128.0);
    for (int i = 0; i < 5; ++i) bar->tap(10 + i * 0.6);
    QCOMPARE(bpm(), 100.0);
    bar->pause()->click();
    QVERIFY(state.project().find("paused")->asBool());
    bar->pause()->click();
    QVERIFY(!state.project().find("paused")->asBool());
    state.commitHistory();
    QVERIFY(bar->undo()->isEnabled());
    window.deckRow()->crossfader()->setValue(250);
    QCOMPARE(state.project().find("crossfader")->asNumber(), 0.25);
    const int columns = state.columns();
    QVERIFY(state.insertColumn(0).isEmpty());
    QCOMPARE(window.clipGrid()->columnCount(), columns + 1);
    QVERIFY(window.clipGrid()->clipAt(0, 0).empty());
    QVERIFY(state.removeColumn(0).isEmpty());
    const auto deck = state.decks().front();
    QVERIFY(state.renameDeck(deck.first, QStringLiteral("Opening")).isEmpty());
    QCOMPARE(window.deckBar()->tabText(0), QStringLiteral("Opening"));
    QVERIFY(state.addDeck().isEmpty());
    const auto decks = state.decks();
    QVERIFY(state.removeDeck(decks.back().first).isEmpty());
    QCOMPARE(state.decks().size(), decks.size() - 1);
    // A source into an empty slot, an effect onto a clip and onto a layer.
    ClipGrid* grid = window.clipGrid();
    const auto drop = [&](const QPoint& at, const char* format, const QByteArray& what) {
      QMimeData data;
      data.setData(QLatin1String(format), what);
      QDragEnterEvent enter(at, Qt::CopyAction, &data, Qt::LeftButton, {});
      QCoreApplication::sendEvent(grid->viewport(), &enter);
      QDragMoveEvent move(at, Qt::CopyAction, &data, Qt::LeftButton, {});
      QCoreApplication::sendEvent(grid->viewport(), &move);
      QDropEvent release(QPointF(at), Qt::CopyAction, &data, Qt::LeftButton, {});
      QCoreApplication::sendEvent(grid->viewport(), &release);
    };
    drop(grid->slotRect(0, 6).center(), ClipGrid::kSourceMime, "gradient");
    QVERIFY(!grid->clipAt(0, 6).empty());
    const std::string layerId = grid->layerAt(0), clipId = grid->clipAt(0, 6);
    const auto effects = [&](const json::Value* owner) { return owner->find("effects")->asArray().size(); };
    const std::size_t before = effects(state.layer(layerId));
    drop(grid->slotRect(0, 6).center(), ClipGrid::kEffectMime, "video:threshold");
    QCOMPARE(effects(state.clip(layerId, clipId)), std::size_t(1));
    drop(grid->layerNameRect(0).center(), ClipGrid::kEffectMime, "video:threshold");
    QCOMPARE(effects(state.layer(layerId)), before + 1);
    // One chosen in the browser goes to the panel used last.
    emit window.browser()->videoEffects()->picked(QStringLiteral("threshold"), QString());
    QCOMPARE(effects(state.layer(layerId)), before + 2);
    // A preset: saved from an effect, listed under it, and added or applied with its values.
    EffectStack* stack = window.inspector()->effects();
    const std::string path = ProjectState::layerPath(layerId), changed = stack->selectedEffect();
    state.setEffectParam(path, changed, "threshold", 0.2);
    state.setEffectValue(path, changed, "opacity", 0.5);
    EffectPresets::instance().save(*state.effect(path, changed), false, QStringLiteral("Dark"));
    QCOMPARE(EffectPresets::instance().names(QStringLiteral("threshold"), false), QStringList{QStringLiteral("Dark")});
    QVERIFY(EffectPresets::instance().names(QStringLiteral("threshold"), true).isEmpty());
    QTreeWidget* tree = window.browser()->videoEffects()->tree();
    const auto listed = tree->findItems(QStringLiteral("Dark"), Qt::MatchExactly | Qt::MatchRecursive);
    QCOMPARE(listed.size(), 1);
    QCOMPARE(listed.first()->parent()->text(0), QStringLiteral("Threshold"));
    emit tree->itemDoubleClicked(listed.first(), 0);  // the dialog's way of choosing
    tree->setCurrentItem(listed.first());
    emit tree->itemDoubleClicked(listed.first(), 0);
    const std::string added = stack->selectedEffect();
    QVERIFY(added != changed);
    QCOMPARE(state.effect(path, added)->find("params")->find("threshold")->asNumber(), 0.2);
    QCOMPARE(state.effect(path, added)->find("opacity")->asNumber(), 0.5);
    EffectPresets::instance().remove(QStringLiteral("threshold"), false, QStringLiteral("Dark"));
    QVERIFY(tree->findItems(QStringLiteral("Dark"), Qt::MatchExactly | Qt::MatchRecursive).isEmpty());
  }

  // Ableton Link with a stand-in session: no test joins one on the network.
  void linkSharesTheTempo() {
    {
      // The library itself, off: nothing is sent.
      const auto real = LinkSession::create();
      real->enable(false);
      QVERIFY(!real->state(4).enabled);
    }
    struct Session : LinkSession {
      LinkState now;
      std::vector<double> tempos;
      bool available() const override { return true; }
      void enable(bool on) override { now.enabled = on; }
      void syncStartStop(bool) override {}
      LinkState state(double) override { return now; }
      void setTempo(double bpm) override { tempos.push_back(bpm); now.tempo = bpm; }
    };
    MainWindow window;
    auto owned = std::make_unique<Session>();
    Session* session = owned.get();
    window.setLink(std::move(owned));
    ProjectState& state = window.state();
    const auto bpm = [&] { return state.project().find("bpm")->asNumber(); };
    QVERIFY(!window.transportBar()->link()->isHidden());
    QVERIFY(!session->now.enabled);
    state.setCompositionValue("bpm", 126.0);
    // An empty session takes our tempo.
    window.enableLink(true);
    QCOMPARE(session->tempos, std::vector<double>{126.0});
    QVERIFY(window.transportBar()->link()->isChecked());
    // A peer changes it: we follow, without sending it back.
    session->now.peers = 2;
    session->now.tempo = 131.5;
    QTRY_COMPARE(bpm(), 131.5);
    QCOMPARE(session->tempos.size(), std::size_t(1));
    QCOMPARE(window.transportBar()->link()->text(), QStringLiteral("LINK 2"));
    // Ours goes to the session.
    window.transportBar()->bpm()->setValue(140);
    QCOMPARE(session->tempos.back(), 140.0);
    // The beat clock keeps the session's place in the bar.
    session->now.beat = 2.5;
    const auto apart = [&] { return std::abs(std::remainder(state.beat() - session->now.beat, 4)); };
    QTRY_VERIFY(apart() < 0.1);
    window.enableLink(false);
    QVERIFY(!window.transportBar()->link()->isChecked());
    session->now.tempo = 90;
    QTest::qWait(60);
    QCOMPARE(bpm(), 140.0);
  }

  // How long a MIDI note takes to the first engine frame that shows its clip
  // (docs/cpp-port-plan.md, section 7), only with PRISM_UI_LATENCY=1. The
  // frame then waits for the display: at most one refresh more.
  void latency() {
    if (!qEnvironmentVariableIsSet("PRISM_UI_LATENCY")) QSKIP("PRISM_UI_LATENCY is not set");
    MainWindow window;
    window.show();
    ProjectState& state = window.state();
    const std::string top = window.clipGrid()->layerAt(0);
    for (int row = 1; row < window.clipGrid()->rowCount(); ++row) state.setLayerValue(window.clipGrid()->layerAt(row), "bypass", true);
    state.setLayerValue(top, "blend", "normal");
    QString error;
    std::string clips[2];
    for (int i = 0; i < 2; ++i) {
      clips[i] = state.placeSource(top, 5 + i, "solid", &error);
      state.setClipValue(top, clips[i], "color", i ? "#00ff00" : "#ff0000");
      state.setShortcuts([&] { json::Array list = state.project().find("shortcuts")->asArray(); list.push_back(json::Object{{"id", "note-" + std::to_string(i)}, {"source", "midi"}, {"target", "action/clip/" + clips[i]}, {"targetMode", "fixed"}, {"mode", "trigger"}, {"input", json::Object{{"type", "note"}, {"number", 60 + i}, {"channel", 0}, {"device", ""}}},
                                                                                                                                     {"min", 0}, {"max", 1}, {"invert", false}, {"feedback", false}, {"value", 1}, {"group", ""}, {"enabled", true}}); return list; }());
    }
    EngineConnection::Options options;
    options.binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    options.adapter = qEnvironmentVariable("PRISM_ENGINE_ADAPTER", QStringLiteral("hardware"));
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    QVERIFY(window.engine().requestSync(protocol::Command::MonitorSubscribe, json::Object{{"view", "program"}, {"maxRate", 1000}, {"transport", "ring"}}, &error).isObject());
    for (const std::string& id : clips) { state.trigger(top, id, window.now()); QTest::qWait(600); }
    platform::SharedMemory ring = platform::SharedMemory::open(window.engine().framesName().toStdString(), ring::regionSize(1920 * 1080));
    std::vector<std::uint8_t> pixels(1920 * 1080 * 4);
    std::vector<double> times;
    for (int round = 0; round < 120; ++round) {
      const int next = round % 2;  // the other one plays
      QTest::qWait(90 + round * 7 % 23);  // anywhere between two frames
      const double pressed = platform::now();
      window.midi().inject({0x90, static_cast<std::uint8_t>(60 + next), 100}, QStringLiteral("test"));
      for (const double deadline = pressed + 1; platform::now() < deadline;) {
        QTest::qWait(1);
        ring::Snapshot snapshot;
        if (!ring::readNewest(ring.data(), pixels.data(), pixels.size(), snapshot) || snapshot.stamp < pressed) continue;
        const std::uint8_t* middle = pixels.data() + (static_cast<std::size_t>(snapshot.height) / 2 * snapshot.width + snapshot.width / 2) * 4;
        if (middle[next ? 1 : 0] > 200 && middle[next ? 0 : 1] < 50) { times.push_back((snapshot.stamp - pressed) * 1000); break; }
      }
    }
    QVERIFY2(times.size() > 100, qPrintable(QString::number(times.size())));
    std::sort(times.begin(), times.end());
    qInfo().noquote() << QStringLiteral("MIDI note to drawn frame: median %1 ms, 99% within %2 ms, %3 of %4 notes").arg(times[times.size() / 2], 0, 'f', 1).arg(times[times.size() * 99 / 100], 0, 'f', 1).arg(times.size()).arg(120);
    QVERIFY(times[times.size() / 2] < 34);
  }

  // The example opens with all it was saved with: a generator or an effect that
  // no longer exists would be left out.
  void exampleOpens() {
    const QString path = QFileInfo(QStringLiteral(PRISM_SOURCE_CATALOG)).dir().filePath(QStringLiteral("../../docs/examples/Neon Nights.prismvj"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const json::Value saved = json::parse(file.readAll().toStdString());
    MainWindow window(nullptr, false);
    QString error;
    QVERIFY2(window.openProject(path, &error), qPrintable(error));
    const json::Value opened = window.state().serialized();
    QCOMPARE(json::serialize(*opened.find("layers")), json::serialize(*saved.find("layers")));
    QCOMPARE(json::serialize(*opened.find("advancedOutput")), json::serialize(*saved.find("advancedOutput")));
    for (const json::Value* layer : window.state().layersTopDown())
      for (int column = 0; column < window.state().columns(); ++column)
        if (const json::Value* clip = window.state().clipAt(*layer, column)) {
          QVERIFY2(logic::Registry::instance().definition(logic::Registry::Kind::Source, clip->find("source")->asString()), qPrintable(str(clip->find("name"))));
          QVERIFY(str(clip->find("path")).isEmpty());  // no media files of its own
        }
  }

  // Takes the pictures of README.md, only when asked for:
  //   PRISM_UI_PICTURES=<folder> (and PRISM_FFMPEG_PATH, for the converter's)
  // They show docs/examples/Neon Nights.prismvj, made only of generators and
  // effects, movies recorded from it, and the online ISF library as it is.
  void pictures() {
    const QDir folder(qEnvironmentVariable("PRISM_UI_PICTURES"));
    if (!qEnvironmentVariableIsSet("PRISM_UI_PICTURES")) QSKIP("PRISM_UI_PICTURES is not set");
    QVERIFY(folder.mkpath(QStringLiteral(".")));
    const auto save = [&](const QImage& picture, const char* name) { return picture.convertToFormat(QImage::Format_RGB888).save(folder.filePath(QLatin1String(name))); };
    QTemporaryDir work;
    QString error;
    MainWindow window;
    window.resize(1600, 1040);
    window.show();
    window.mainSplitter()->setSizes({ClipGrid::kTop + 4 * ClipGrid::kRow + 61, 560});  // all four layers
    QVERIFY2(window.openProject(QFileInfo(QStringLiteral(PRISM_SOURCE_CATALOG)).dir().filePath(QStringLiteral("../../docs/examples/Neon Nights.prismvj")), &error), qPrintable(error));
    ProjectState& state = window.state();
    window.browser()->showEffects(false);
    EngineConnection::Options options;
    options.binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    options.adapter = qEnvironmentVariable("PRISM_ENGINE_ADAPTER", QStringLiteral("hardware"));
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    const auto layer = [&](int row) { return window.clipGrid()->layerAt(row); };  // the top one first
    const auto clip = [&](int row, int column) { return str(state.clipAt(*state.layer(layer(row)), column)->find("id")); };
    const auto select = [&](int row, int column) {  // as a click on its name does
      emit window.clipGrid()->layerSelected(QString::fromStdString(layer(row)));
      emit window.clipGrid()->clipSelected(QString::fromStdString(layer(row)), clip(row, column));
      window.inspector()->showTab(Inspector::Composition);
    };
    const auto play = [&](int column) {
      for (const json::Value* each : state.layersTopDown()) if (!state.clipAt(*each, column)) state.stopLayer(str(each->find("id")).toStdString());
      state.triggerColumn(column, window.now());
    };
    QTest::qWait(3000);  // shaders compiled, and the clip bank has its pictures

    // The looks of the example, as the outputs show them: three by two.
    const std::vector<int> shown{0, 1, 3, 4, 5, 7};
    constexpr QSize kLook(640, 360);
    constexpr int kGap = 8;
    QImage looks(kLook.width() * 3 + kGap * 2, kLook.height() * 2 + kGap, QImage::Format_RGB888);
    looks.fill(Qt::black);
    for (int column = 0; column < state.columns(); ++column) {
      play(column);
      QTest::qWait(2600);  // past the transition, and the feedback has built up
      const QString path = work.filePath(QStringLiteral("look-%1.png").arg(column + 1));
      window.engine().requestSync(protocol::Command::Snapshot, json::Object{{"path", QDir::toNativeSeparators(path).toStdString()}}, &error);
      QVERIFY2(error.isEmpty(), qPrintable(error));
      const QImage look(path);
      QCOMPARE(look.size(), QSize(1920, 1080));
      if (qEnvironmentVariableIsSet("PRISM_UI_PICTURES_ALL")) QVERIFY(save(look, qPrintable(QStringLiteral("look-%1.png").arg(column + 1))));
      const auto place = std::find(shown.begin(), shown.end(), column);
      if (place == shown.end()) continue;
      const int at = static_cast<int>(place - shown.begin());
      QPainter painter(&looks);
      painter.drawImage(QPoint(at % 3 * (kLook.width() + kGap), at / 3 * (kLook.height() + kGap)), look.scaled(kLook, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    }
    QVERIFY(looks.save(folder.filePath(QStringLiteral("looks.jpg")), nullptr, 90));

    // The window: a look playing, and a clip of another one in the preview.
    play(0);
    select(2, 1);
    QTest::qWait(3500);
    QVERIFY(save(window.grab().toImage(), "main.png"));

    // Effects on a clip, one of them moving with the beat.
    play(5);
    select(2, 5);
    window.inspector()->showTab(Inspector::Layer);
    QTest::qWait(500);
    for (const char* section : {"dashboard", "file", "playback", "cues", "picture", "launch", "autopilot", "transform", "media", "source"}) window.inspector()->clipProperties()->setSectionOpen(section, false);
    window.inspector()->clipEffects()->list()->setCurrentRow(0);
    QTest::qWait(200);
    QScrollBar* scroll = window.findChild<QScrollArea*>(QStringLiteral("clipScroll"))->verticalScrollBar();
    scroll->setValue(scroll->maximum());
    QTest::qWait(3000);
    QVERIFY(save(window.grab().toImage(), "effects.png"));

    // The three slices of the example's stage.
    play(6);
    window.showOutputEditor();
    OutputEditor* editor = window.outputEditor();
    editor->resize(1600, 960);
    editor->setTab(QStringLiteral("output"));
    editor->select(0, QStringLiteral("slice"), 0);
    QTRY_VERIFY_WITH_TIMEOUT(editor->screenPreview(), 10000);
    QTest::qWait(2500);
    QVERIFY(save(editor->grab().toImage(), "advanced-output.png"));
    editor->hide();

    // Recordings of the looks in the converter, and one with a clear background.
    if (const QString ffmpeg = ConverterPanel::findTool(QStringLiteral("ffmpeg")); !ffmpeg.isEmpty()) {
      QStringList movies;
      window.preferences().recordFolder = work.path();
      QSignalSpy recorded(&window, &MainWindow::recorded);
      for (auto [column, format, name] : {std::tuple{1, "prores", "Liquid.mov"}, {0, "h264", "Neon tunnel.mp4"}, {2, "h264", "Julia.mp4"}}) {
        play(column);
        window.preferences().recordFormat = QString::fromLatin1(format);
        QTest::qWait(1500);
        window.toggleRecording();
        QTest::qWait(4000);
        window.toggleRecording();
        QVERIFY(recorded.wait(20000));
        QVERIFY2(recorded.last()[1].toString().isEmpty(), qPrintable(recorded.last()[1].toString()));
        movies << work.filePath(QLatin1String(name));
        QVERIFY(QFile::rename(recorded.last()[0].toString(), movies.last()));
      }
      const QString still = work.filePath(QStringLiteral("flower.png"));
      movies.prepend(work.filePath(QStringLiteral("Flower loop.mov")));
      window.engine().requestSync(protocol::Command::Snapshot, json::Object{{"path", QDir::toNativeSeparators(still).toStdString()}, {"kind", "clip"}, {"clipId", clip(2, 1).toStdString()}, {"time", 1.0}}, &error);
      QVERIFY2(error.isEmpty(), qPrintable(error));
      QCOMPARE(QProcess::execute(ffmpeg, {QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-loop"), QStringLiteral("1"), QStringLiteral("-framerate"), QStringLiteral("30"), QStringLiteral("-i"), still,
                                          QStringLiteral("-t"), QStringLiteral("4"), QStringLiteral("-c:v"), QStringLiteral("prores_ks"), QStringLiteral("-profile:v"), QStringLiteral("4444"), QStringLiteral("-pix_fmt"), QStringLiteral("yuva444p10le"), movies.first()}), 0);
      ConverterPanel converter;
      converter.setWindowTitle(QStringLiteral("HAP Converter"));
      converter.resize(900, 640);
      converter.show();
      converter.addFiles(movies);
      QTRY_VERIFY_WITH_TIMEOUT(!converter.busy(), 30000);
      converter.convert();
      QTRY_VERIFY_WITH_TIMEOUT(!converter.busy(), 60000);
      converter.findChild<QTreeWidget*>()->setCurrentItem(converter.items()[1].row);
      converter.preview(1, 1.5);
      QTRY_VERIFY_WITH_TIMEOUT(!converter.previewImage().isNull(), 20000);
      QTest::qWait(500);
      QVERIFY(save(converter.grab().toImage(), "converter.png"));
    }

    // The most popular shaders of editor.isf.video today.
    IsfLibraryDialog library;
    library.setVisible(true);
    library.search();
    QTRY_VERIFY_WITH_TIMEOUT(!library.loading(), 30000);
    if (library.results()->count() > 5) {
      const auto pictured = [&] { for (int row = 0; row < 6; ++row) if (library.results()->item(row)->icon().isNull()) return false; return true; };
      QTRY_VERIFY_WITH_TIMEOUT(pictured(), 30000);
      QVERIFY(save(library.grab().toImage(), "isf-library.png"));
    }
  }

  // What an audience sees of a movie: which of its frames each engine frame
  // shows, while the interface does what it does in use. Only with
  // PRISM_UI_PACING=<movie>, 60 frames a second, whose picture is eight
  // stripes with the bits of the frame's number (docs/cpp-port-plan.md, section 7).
  void pacing() {
    if (!qEnvironmentVariableIsSet("PRISM_UI_PACING")) QSKIP("PRISM_UI_PACING is not set");
    MainWindow window;
    window.resize(1600, 960);
    window.show();
    ProjectState& state = window.state();
    state.setCompositionSize(640, 360);
    const std::string top = window.clipGrid()->layerAt(0);
    state.setLayerValue(top, "blend", "normal");
    state.setLayerValue(top, "opacity", 1.0);
    QString error;
    const std::string movie = QDir::toNativeSeparators(qEnvironmentVariable("PRISM_UI_PACING")).toStdString();
    const std::string clip = state.placeMedia(top, 5, "video", movie, "count", &error), other = state.placeMedia(top, 6, "video", movie, "other", &error);
    QVERIFY2(!clip.empty() && !other.empty(), qPrintable(error));
    for (const std::string& id : {clip, other}) state.setClipValue(top, id, "duration", 8);
    EngineConnection::Options options;
    options.binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    options.adapter = qEnvironmentVariable("PRISM_ENGINE_ADAPTER", QStringLiteral("hardware"));
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    QVERIFY(window.engine().requestSync(protocol::Command::MonitorSubscribe, json::Object{{"view", "program"}, {"maxRate", 1000}, {"transport", "ring"}}, &error).isObject());
    state.trigger(top, clip, window.now());
    QTest::qWait(4000);  // opened, decoded, and the clip bank has its pictures

    // Every engine frame, read by a thread of its own: this one is the interface.
    struct Seen { double stamp; int number; std::uint64_t frame; };
    std::vector<Seen> seen;
    std::mutex guard;
    std::atomic<bool> stop{false};
    const std::string frames = window.engine().framesName().toStdString();
    std::thread reader([&] {
      platform::SharedMemory ring = platform::SharedMemory::open(frames, ring::regionSize(1920 * 1080));
      std::vector<std::uint8_t> pixels(640 * 360 * 4);
      double last = 0;
      while (!stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        ring::Snapshot shot;
        if (!ring::readNewest(ring.data(), pixels.data(), pixels.size(), shot) || shot.stamp <= last) continue;
        last = shot.stamp;
        int number = 0;
        for (int bit = 0; bit < 8; ++bit)
          if (pixels[(static_cast<std::size_t>(shot.height / 2) * shot.width + shot.width * (2 * static_cast<std::size_t>(bit) + 1) / 16) * 4] > 128) number |= 1 << bit;
        std::lock_guard lock(guard);
        seen.push_back({shot.stamp, number, shot.frame});
      }
    });
    const auto closing = qScopeGuard([&] { stop = true; reader.join(); });
    QStringList failed;
    const auto measure = [&](const QString& name, int ms, const std::function<void(int)>& each) {
      QTest::qWait(300);
      { std::lock_guard lock(guard); seen.clear(); }
      QElapsedTimer clock;
      clock.start();
      for (int step = 0; clock.elapsed() < ms; ++step) each(step);
      std::vector<Seen> list;
      { std::lock_guard lock(guard); list = seen; }
      int wrong = 0, back = 0, counted = 0, late = 0;
      double worst = 0, longest = 0;
      for (std::size_t i = 1; i < list.size(); ++i) {
        const double gap = list[i].stamp - list[i - 1].stamp;
        const double off = std::remainder(list[i].number - list[i - 1].number - gap * 60, 256);
        longest = std::max(longest, gap * 1000);
        late += gap > 1.5 / 60;
        if (std::abs(off) > 24) { if (std::abs(off) < 40) continue; }  // the end of the movie: 480 is 224 past 256
        ++counted;
        const double step = std::remainder(list[i].number - list[i - 1].number, 256);
        back += step < 0;
        if (std::abs(off) > 0.75) ++wrong;
        worst = std::max(worst, std::abs(off));
      }
      const double share = counted ? 100.0 * wrong / counted : 100;
      qInfo().noquote() << QStringLiteral("%1: %2 frames, %3% not one step on (worst %4 frames off, %5 backwards), %6 late engine frames, longest gap %7 ms")
                               .arg(name, -34).arg(counted).arg(share, 0, 'f', 1).arg(worst, 0, 'f', 1).arg(back).arg(late).arg(longest, 0, 'f', 1);
      if (share > 2) failed << name;
    };
    const auto idle = [](int) { QTest::qWait(50); };
    measure(QStringLiteral("nothing else"), 6000, idle);
    measure(QStringLiteral("the interface busy 120 ms a second"), 6000, [](int) { QTest::qWait(880); QThread::msleep(120); });
    const auto select = [&](const std::string& id) { emit window.clipGrid()->clipSelected(QString::fromStdString(top), QString::fromStdString(id)); };
    select(clip);
    measure(QStringLiteral("the playing clip in the preview"), 6000, idle);
    select(other);
    measure(QStringLiteral("another movie in the preview"), 6000, idle);
    const auto effects = window.browser()->videoEffects()->tree()->findItems(QStringLiteral("*"), Qt::MatchWildcard | Qt::MatchRecursive);
    int at = 0;
    measure(QStringLiteral("effects clicked through"), 8000, [&](int) {
      emit window.browser()->videoEffects()->tree()->itemClicked(effects[at++ % effects.size()], 0);
      QTest::qWait(250);
    });
    std::vector<std::string> placed;
    measure(QStringLiteral("clips placed and edited"), 6000, [&](int step) {
      if (step % 4 == 0 && state.columns() > 7) { const std::string id = state.placeSource(window.clipGrid()->layerAt(1), 5 + step / 4 % 3, step % 8 ? "gradient" : "solid", &error); if (!id.empty()) placed.push_back(id); }
      state.setLayerValue(window.clipGrid()->layerAt(1), "opacity", 0.0);
      QTest::qWait(250);
    });
    QVERIFY2(failed.isEmpty(), qPrintable(failed.join(QStringLiteral("; "))));
  }

  // The pictures the monitor's shared textures hold when they are announced:
  // each one the frame it says it is, not what the texture held before, while
  // the graphics card is busy. Only with PRISM_UI_PACING, as pacing().
  void monitorPictures() {
#ifndef _WIN32
    QSKIP("Windows only");
#else
    if (!qEnvironmentVariableIsSet("PRISM_UI_PACING")) QSKIP("PRISM_UI_PACING is not set");
    MainWindow window;
    window.show();
    ProjectState& state = window.state();
    state.setCompositionSize(1920, 1080);
    QString error;
    const std::string top = window.clipGrid()->layerAt(0);
    state.setLayerValue(top, "blend", "normal");
    state.setLayerValue(top, "opacity", 1.0);
    // The layers under the movie are the load.
    for (int row = 1; row < window.clipGrid()->rowCount(); ++row)
      for (const char* effect : {"blur", "colorize", "blur"}) state.addEffect(ProjectState::layerPath(window.clipGrid()->layerAt(row)), effect, &error);
    const std::string clip = state.placeMedia(top, 5, "video", QDir::toNativeSeparators(qEnvironmentVariable("PRISM_UI_PACING")).toStdString(), "count", &error);
    QVERIFY2(!clip.empty(), qPrintable(error));
    state.setClipValue(top, clip, "duration", 8);
    EngineConnection::Options options;
    options.binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    options.adapter = QStringLiteral("hardware");
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    state.trigger(top, clip, window.now());
    QTest::qWait(3000);
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    ID3D11Device1* opener = nullptr;
    QVERIFY(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
    QVERIFY(SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&opener))));
    ID3D11Texture2D* staging = nullptr;
    struct Seen { double stamp; int number; double age; };
    std::vector<Seen> seen;
    const auto look = connect(&window.engine(), &EngineConnection::event, &window, [&](int type, const json::Value& body) {
      if (type != static_cast<int>(protocol::Event::MonitorFrame)) return;
      const HANDLE handle = reinterpret_cast<HANDLE>(std::strtoull(body.find("handle")->asString().c_str(), nullptr, 16));
      ID3D11Texture2D* shared = nullptr;
      D3D11_MAPPED_SUBRESOURCE mapped{};
      if (SUCCEEDED(opener->OpenSharedResource1(handle, IID_PPV_ARGS(&shared)))) {
        D3D11_TEXTURE2D_DESC desc{};
        shared->GetDesc(&desc);
        if (!staging) {
          desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
          device->CreateTexture2D(&desc, nullptr, &staging);
        }
        context->CopyResource(staging, shared);
        if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
          const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(mapped.RowPitch) * (desc.Height / 2);
          int number = 0;
          for (std::size_t bit = 0; bit < 8; ++bit) if (row[desc.Width * (2 * bit + 1) / 16 * 4] > 128) number |= 1 << bit;
          const double stamp = body.find("stamp")->asNumber();
          seen.push_back({stamp, number, platform::now() - stamp});
          context->Unmap(staging, 0);
        }
        shared->Release();
      }
      CloseHandle(handle);
      window.engine().send(protocol::Command::MonitorRelease, json::Object{{"slot", *body.find("slot")}});
    });
    QVERIFY(window.engine().requestSync(protocol::Command::MonitorSubscribe, json::Object{{"view", "program"}, {"maxRate", 60}, {"transport", "texture"}}, &error).isObject());
    QTest::qWait(6000);
    disconnect(look);
    window.engine().requestSync(protocol::Command::MonitorUnsubscribe, json::Object{{"view", "program"}}, &error);
    int old = 0, counted = 0;
    std::vector<double> ages;
    for (std::size_t i = 1; i < seen.size(); ++i) {
      const double off = std::remainder(seen[i].number - seen[i - 1].number - (seen[i].stamp - seen[i - 1].stamp) * 60, 256);
      if (std::abs(off) > 24 && std::abs(off) < 40) continue;  // the end of the movie
      ++counted;
      ages.push_back(seen[i].age * 1000);
      if (std::abs(off) > 0.75) ++old;
    }
    std::sort(ages.begin(), ages.end());
    EngineStatus status;
    const auto levels = status.open(window.engine().statusName(), &error) ? status.read() : std::nullopt;
    qInfo().noquote() << QStringLiteral("%1 pictures, %2 not the frame announced; read %3 ms after the frame began (99%: %4 ms); GPU %5 ms a frame")
                             .arg(counted).arg(old).arg(ages.empty() ? 0 : ages[ages.size() / 2], 0, 'f', 1).arg(ages.empty() ? 0 : ages[ages.size() * 99 / 100], 0, 'f', 1).arg(levels ? levels->gpuMs : 0, 0, 'f', 1);
    if (staging) staging->Release();
    opener->Release();
    context->Release();
    device->Release();
    QVERIFY(counted > 300);
    QCOMPARE(old, 0);
#endif
  }

  // How many of the engine's frames the two monitors show, and how long this
  // thread is ever away from them. With PRISM_UI_PACING, on a real window
  // system: the others have no shared textures.
  void monitorsKeepUp() {
    if (!qEnvironmentVariableIsSet("PRISM_UI_PACING")) QSKIP("PRISM_UI_PACING is not set");
    if (QGuiApplication::platformName() != QLatin1String("windows")) QSKIP("Shared textures need the windows platform");
    MainWindow window;
    window.resize(1600, 960);
    window.preferences().monitorRate = 60;
    window.show();
    ProjectState& state = window.state();
    state.setCompositionSize(1920, 1080);
    QString error;
    const std::string top = window.clipGrid()->layerAt(0);
    const std::string clip = state.placeMedia(top, 5, "video", QDir::toNativeSeparators(qEnvironmentVariable("PRISM_UI_PACING")).toStdString(), "count", &error);
    QVERIFY2(!clip.empty(), qPrintable(error));
    EngineConnection::Options options;
    options.binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    options.adapter = QStringLiteral("hardware");
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    QCOMPARE(window.monitorTransport(), QStringLiteral("texture"));
    state.trigger(top, clip, window.now());
    QTest::qWait(4000);
    int announced = 0;
    connect(&window.engine(), &EngineConnection::event, &window, [&](int type, const json::Value& body) { announced += type == static_cast<int>(protocol::Event::MonitorFrame) && str(body.find("view")) == QLatin1String("program"); });
    std::vector<double> shown;
    connect(window.monitor(), &FrameMonitor::frameShown, &window, [&] { shown.push_back(platform::now()); });
    // The refreshes of the display, as this process hears of them.
    std::mutex refreshMutex;
    std::vector<double> refreshes;
    std::atomic<bool> done{false};
    std::thread display([&] {
      ID3D11Device* device = nullptr;
      IDXGIDevice* dxgi = nullptr;
      IDXGIAdapter* adapter = nullptr;
      IDXGIOutput* output = nullptr;
      if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)) &&
          SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->EnumOutputs(0, &output)))
        while (!done && SUCCEEDED(output->WaitForVBlank())) { std::lock_guard lock(refreshMutex); refreshes.push_back(platform::now()); }
      for (IUnknown* object : std::initializer_list<IUnknown*>{output, adapter, dxgi, device}) if (object) object->Release();
    });
    const auto closed = qScopeGuard([&] { done = true; display.join(); });
    double beat = platform::now(), away = 0;
    int slow = 0;
    QTimer pulse;
    pulse.setTimerType(Qt::PreciseTimer);
    connect(&pulse, &QTimer::timeout, &window, [&] { const double at = platform::now(); away = std::max(away, at - beat); slow += at - beat > 0.025; beat = at; });
    pulse.start(1);
    const auto measure = [&](const char* name) {
      QTest::qWait(300);
      const TextureMonitor* preview = window.monitors()->preview()->textures();
      announced = 0; shown.clear(); away = 0; slow = 0; beat = platform::now();
      const std::uint64_t before = preview ? preview->framesShown() : 0;
      { std::lock_guard lock(refreshMutex); refreshes.clear(); }
      QElapsedTimer clock;
      clock.start();
      // Not QTest::qWait: it sleeps 10 ms at a time.
      QEventLoop loop;
      QTimer::singleShot(qEnvironmentVariableIntValue("PRISM_UI_PACING_MS") > 0 ? qEnvironmentVariableIntValue("PRISM_UI_PACING_MS") : 5000, &loop, &QEventLoop::quit);
      loop.exec();
      const double seconds = static_cast<double>(clock.elapsed()) / 1000;
      int uneven = 0;
      for (std::size_t i = 1; i < shown.size(); ++i) uneven += shown[i] - shown[i - 1] > 0.026;
      // Refreshes that show nothing new, and where in them the pictures come.
      int without = 0;
      std::vector<double> after;
      {
        std::lock_guard lock(refreshMutex);
        for (std::size_t i = 1; i < refreshes.size(); ++i) {
          const auto first = std::lower_bound(shown.begin(), shown.end(), refreshes[i - 1]);
          if (first == shown.end() || *first >= refreshes[i]) ++without;
          else after.push_back((*first - refreshes[i - 1]) * 1000);
        }
        std::sort(after.begin(), after.end());
        if (!after.empty()) qInfo().noquote() << QStringLiteral("  %1 of %2 refreshes without a new picture; pictures come %3 / %4 / %5 ms after one (5%, half, 95%)").arg(without).arg(refreshes.size()).arg(after[after.size() / 20], 0, 'f', 1).arg(after[after.size() / 2], 0, 'f', 1).arg(after[after.size() * 19 / 20], 0, 'f', 1);
      }
      qInfo().noquote() << QStringLiteral("%1: %2 frames a second announced, %3 shown (%4 gaps over a frame and a half), preview %5; this thread away %6 ms at most, %7 times over 25 ms")
                               .arg(QLatin1String(name), -28).arg(announced / seconds, 0, 'f', 1).arg(static_cast<double>(shown.size()) / seconds, 0, 'f', 1).arg(uneven)
                               .arg(preview ? static_cast<double>(preview->framesShown() - before) / seconds : 0, 0, 'f', 1).arg(away * 1000, 0, 'f', 1).arg(slow);
      return static_cast<double>(shown.size()) / seconds;
    };
    QVERIFY(measure("nothing selected") > 55);
    emit window.clipGrid()->clipSelected(QString::fromStdString(top), QString::fromStdString(clip));
    QVERIFY(measure("the playing clip selected") > 55);
    // Another size: the slots of the one before are still held.
    state.setCompositionSize(1280, 720);
    QVERIFY(measure("the composition resized") > 55);
    if (const QString shot = qEnvironmentVariable("PRISM_UI_SCREENSHOT"); !shot.isEmpty()) {
      QVERIFY(window.grab().save(shot));
      QVERIFY(window.monitors()->preview()->picture().save(QString(shot).replace(QStringLiteral(".png"), QStringLiteral("-preview.png"))));
      QVERIFY(window.monitor()->image().save(QString(shot).replace(QStringLiteral(".png"), QStringLiteral("-output.png"))));
    }
  }

  // The stability run of docs/ACCEPTANCE.md (V16), only when asked for:
  //   PRISM_UI_SOAK_MINUTES=120 PRISM_UI_SOAK_MEDIA=<folder with three movies> PRISM_UI_SOAK_LOG=<file.csv>
  // Three 1080p movies with sound (the master is at 0), two effects a layer
  // and one on the composition, an output and the preview; columns and decks
  // change, outputs close and open, files are put in again and pieces are
  // recorded. One line of the log a minute.
  void soak() {
#ifndef _WIN32
    QSKIP("Windows only");
#else
    const double minutes = qEnvironmentVariable("PRISM_UI_SOAK_MINUTES").toDouble();
    // Seconds from one recording to the next; 20 puts sixty starts into twenty minutes.
    const int recordEvery = qEnvironmentVariableIsSet("PRISM_UI_SOAK_RECORD_EVERY") ? std::max(20, qEnvironmentVariableIntValue("PRISM_UI_SOAK_RECORD_EVERY")) : 300;
    // PRISM_UI_SOAK_PACE=5: five of its seconds in one, to find what happens rarely.
    const int pace = std::clamp(qEnvironmentVariableIntValue("PRISM_UI_SOAK_PACE"), 1, 10);
    if (minutes <= 0) QSKIP("PRISM_UI_SOAK_MINUTES is not set");
    const QStringList movies = QDir(qEnvironmentVariable("PRISM_UI_SOAK_MEDIA")).entryList({QStringLiteral("*.mp4"), QStringLiteral("*.mov")}, QDir::Files);
    QVERIFY(movies.size() >= 3);
    const auto movie = [&](int i) { return QDir(qEnvironmentVariable("PRISM_UI_SOAK_MEDIA")).filePath(movies[i % movies.size()]); };
    QFile log(qEnvironmentVariable("PRISM_UI_SOAK_LOG"));
    QVERIFY(log.open(QIODevice::WriteOnly));
    // PRISM_UI_SOAK_SAMPLES=<file>: every sample with the time of day, to lay beside other measurements.
    QFile every(qEnvironmentVariable("PRISM_UI_SOAK_SAMPLES"));
    if (!every.fileName().isEmpty()) { QVERIFY(every.open(QIODevice::WriteOnly)); every.write("time,second,cpu,gpu,missed\n"); }
    QTemporaryDir recordings;
    MainWindow window;
    window.resize(1600, 960);
    window.show();
    ProjectState& state = window.state();
    state.setCompositionSize(1920, 1080);
    state.setOwnerValue("", "masterVolume", 0);
    window.preferences().recordFolder = recordings.path();
    window.preferences().recordFormat = QStringLiteral("h264");
    QString error;
    std::vector<std::string> layers;
    for (const json::Value* layer : state.layersTopDown()) layers.push_back(str(layer->find("id")).toStdString());
    for (std::size_t i = 0; i < layers.size(); ++i) {
      for (int column = 0; column < 3; ++column) QVERIFY2(!state.placeMedia(layers[i], column, "video", QDir::toNativeSeparators(movie(static_cast<int>(i) + column)).toStdString(), "movie", &error).empty(), qPrintable(error));
      QVERIFY(!state.addEffect(ProjectState::layerPath(layers[i]), "colorize", &error).empty());
      QVERIFY(!state.addEffect(ProjectState::layerPath(layers[i]), "blur", &error).empty());
      state.setLayerValue(layers[i], "opacity", 0.8);
    }
    QVERIFY(!state.addEffect("", "brightness-contrast", &error).empty() || !state.addEffect("", "colorize", &error).empty());
    EngineConnection::Options options;
    options.binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    options.adapter = qEnvironmentVariable("PRISM_ENGINE_ADAPTER", QStringLiteral("hardware"));
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    window.engine().requestSync(protocol::Command::AudioConfig, json::Object{{"outputDevice", "default"}}, &error);
    const bool sound = error.isEmpty();
    QTest::qWait(500);  // the master is at 0 before anything plays
    // The output: a display's window, never shown (--hidden-outputs).
    QTRY_VERIFY_WITH_TIMEOUT(!window.displays().empty(), 10000);
    window.showOutputEditor();
    OutputEditor* editor = window.outputEditor();
    json::Value config = editor->config();
    json::Object device = window.displays()[0].asObject();
    (*json::mutableObject((*json::mutableArray(*const_cast<json::Value*>(config.find("screens"))))[0]))["device"] =
        json::Object{{"type", "display"}, {"displayId", device["id"]}, {"width", device["width"]}, {"height", device["height"]}};
    state.setCompositionValue("advancedOutput", config);
    editor->hide();
    const auto outputs = [&](bool open) { window.engine().request(open ? protocol::Command::OutputOpen : protocol::Command::OutputClose, json::Object{{"screens", "all"}}); };
    outputs(true);
    const auto column = [&](int at) { for (const std::string& id : layers) if (const json::Value* clip = state.clipAt(*state.layer(id), at)) state.trigger(id, str(clip->find("id")).toStdString(), window.now()); };
    column(0);
    emit window.clipGrid()->clipSelected(QString::fromStdString(layers[0]), QString::fromStdString(str(state.clipAt(*state.layer(layers[0]), 0)->find("id")).toStdString()));

    EngineStatus status;
    QVERIFY2(status.open(window.engine().statusName(), &error), qPrintable(error));
    HANDLE engine = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, static_cast<DWORD>(window.engine().processId()));
    QVERIFY(engine);
    const auto closing = qScopeGuard([&] { CloseHandle(engine); });
    struct Use { double megabytes = 0; DWORD handles = 0; double seconds = 0; };
    const auto use = [](HANDLE process) {
      Use out;
      PROCESS_MEMORY_COUNTERS_EX memory{};
      GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof memory);
      out.megabytes = static_cast<double>(memory.PrivateUsage) / 1048576;
      GetProcessHandleCount(process, &out.handles);
      FILETIME created, exited, kernel, user;
      GetProcessTimes(process, &created, &exited, &kernel, &user);
      const auto seconds = [](const FILETIME& t) { return static_cast<double>((static_cast<quint64>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7; };
      out.seconds = seconds(kernel) + seconds(user);
      return out;
    };
    log.write("minute,fps,cpu p50,cpu p99,gpu p50,gpu p99,missed,engine MB,engine handles,engine cores,ui MB,ui handles,ui cores,problems\n");
    QElapsedTimer clock;
    clock.start();
    std::vector<double> cpu, gpu;
    double fps = 0;
    int samples = 0, second = 0, problems = 0;
    std::uint32_t missedBefore = 0, missedFirst = 0;
    std::vector<Use> engineUse, uiUse;
    Use engineLast = use(engine), uiLast = use(GetCurrentProcess());
    QSignalSpy events(&window.engine(), &EngineConnection::event);
    const auto percentile = [](std::vector<double> values, double at) { if (values.empty()) return 0.0; std::sort(values.begin(), values.end()); return values[std::min(values.size() - 1, static_cast<std::size_t>(at * static_cast<double>(values.size())))]; };
    while (clock.elapsed() < minutes * 60000) {
      for (int i = 0; i < 20 / pace; ++i) {
        QTest::qWait(50);
        if (const auto now = status.read()) { cpu.push_back(now->cpuMs); gpu.push_back(now->gpuMs); fps += now->fps; ++samples; if (!missedBefore && !second) missedBefore = now->missed;
          if (every.isOpen()) every.write(QStringLiteral("%1,%2,%3,%4,%5\n").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"))).arg(second).arg(now->cpuMs, 0, 'f', 2).arg(now->gpuMs, 0, 'f', 2).arg(now->missed).toUtf8()); }
      }
      ++second;
      QVERIFY2(window.engine().connected(), "the engine stopped");
      if (second % 10 == 0) column(second / 10 % 3);
      if (second % 75 == 0) { const auto decks = state.decks(); state.selectDeck(decks[static_cast<std::size_t>(second / 75) % decks.size()].first); }
      if (second % 120 == 0) outputs(false);
      if (second % 120 == 5) outputs(true);
      if (second % recordEvery == recordEvery / 10 || (second % recordEvery == recordEvery / 10 + 10 && window.recording())) window.toggleRecording();
      if (second % 300 == 100) for (const QString& file : QDir(recordings.path()).entryList(QDir::Files | QDir::Hidden)) QFile::remove(recordings.filePath(file));
      if (second % 180 == 90)  // another file into a clip that may be playing, and back the next time
        if (const json::Value* clip = state.clipAt(*state.layer(layers[0]), 1)) state.relink({{str(clip->find("id")).toStdString(), QDir::toNativeSeparators(movie(second / 180)).toStdString()}});
      if (second % 60) continue;
      for (const auto& event : events) if (event[0].toInt() == static_cast<int>(protocol::Event::Error)) { ++problems; qWarning().noquote() << "soak:" << QString::fromStdString(json::serialize(event[1].value<json::Value>())); }
      events.clear();
      const auto now = status.read();
      const std::uint32_t missed = now ? now->missed : 0;
      const Use engineNow = use(engine), uiNow = use(GetCurrentProcess());
      log.write(QStringLiteral("%1,%2,%3,%4,%5,%6,%7,%8,%9,%10,%11,%12,%13,%14\n").arg(second / 60).arg(samples ? fps / samples : 0, 0, 'f', 2).arg(percentile(cpu, 0.5), 0, 'f', 2).arg(percentile(cpu, 0.99), 0, 'f', 2)
                    .arg(percentile(gpu, 0.5), 0, 'f', 2).arg(percentile(gpu, 0.99), 0, 'f', 2).arg(missed - missedBefore).arg(engineNow.megabytes, 0, 'f', 0).arg(engineNow.handles).arg((engineNow.seconds - engineLast.seconds) / 60, 0, 'f', 2)
                    .arg(uiNow.megabytes, 0, 'f', 0).arg(uiNow.handles).arg((uiNow.seconds - uiLast.seconds) / 60, 0, 'f', 2).arg(problems).toUtf8());
      log.flush();
      engineUse.push_back(engineNow);
      uiUse.push_back(uiNow);
      engineLast = engineNow;
      uiLast = uiNow;
      missedBefore = missed;
      if (second == 60) missedFirst = missed;
      cpu.clear(); gpu.clear(); fps = 0; samples = 0;
    }
    if (sound) window.engine().requestSync(protocol::Command::AudioConfig, json::Object{{"outputDevice", json::Value()}}, &error);
    QCOMPARE(problems, 0);
    if (engineUse.size() < 30) return;  // a trial run
    // Flat after a warm-up of a quarter: the highest of the last quarter against the second.
    const auto highest = [](const std::vector<Use>& list, std::size_t quarter, auto field) { double most = 0; for (std::size_t i = quarter * list.size() / 4; i < (quarter + 1) * list.size() / 4; ++i) most = std::max(most, static_cast<double>(list[i].*field)); return most; };
    const auto middle = [](const std::vector<Use>& list, std::size_t quarter) {
      std::vector<DWORD> values;
      for (std::size_t i = quarter * list.size() / 4; i < (quarter + 1) * list.size() / 4; ++i) values.push_back(list[i].handles);
      std::sort(values.begin(), values.end());
      return static_cast<double>(values[values.size() / 2]);
    };
    for (const auto& [list, name] : {std::pair{&engineUse, "engine"}, {&uiUse, "interface"}}) {
      const double early = highest(*list, 1, &Use::megabytes), late = highest(*list, 3, &Use::megabytes);
      QVERIFY2(late < early * 1.1 + 50, qPrintable(QStringLiteral("%1 memory grew from %2 to %3 MB").arg(QLatin1String(name)).arg(early).arg(late)));
      // Handles hardly move: the middle value of each quarter, close enough to see one kept per recording.
      const double before = middle(*list, 1), after = middle(*list, 3);
      QVERIFY2(after <= before + 8, qPrintable(QStringLiteral("%1 handles grew from %2 to %3").arg(QLatin1String(name)).arg(before).arg(after)));
    }
    // Frames later than one and a half refreshes, after the first minute: none (docs/cpp-port-plan.md, section 7).
    QCOMPARE(missedBefore - missedFirst, 0u);
#endif
  }

  // tests/ui/editing.spec.js and persistent-clips.spec.js: the clipboard,
  // several clips at once, decks and columns while clips play, clips on every deck.
  // The engine moves clips on between the interface's messages, to where the
  // transport has them at the next.
  void clipsGoOnBetweenMessages() {
    const auto places = [](const json::Value& frame) {
      std::map<std::string, double> out;
      for (const json::Value& voice : frame.find("voices")->asArray()) out[str(voice.find("voiceId")).toStdString()] = voice.find("position")->asNumber();
      return out;
    };
    struct Case { const char* loop; double direction, in, out; };
    for (const Case& c : {Case{"loop", 1, 0, 1}, Case{"loop", -1, 0, 1}, Case{"pingpong", 1, 0.25, 0.75}, Case{"loop", 1, 0.1, 0.35}, Case{"once", 1, 0, 1}}) {
      MainWindow window;
      ProjectState& state = window.state();
      const json::Value* layer = state.layer(window.clipGrid()->layerAt(0));
      const std::string layerId = str(layer->find("id")).toStdString();
      std::string clipId;
      for (int column = 0; column < state.columns() && clipId.empty(); ++column) if (const json::Value* clip = state.clipAt(*layer, column)) clipId = str(clip->find("id")).toStdString();
      QVERIFY(!clipId.empty());
      state.setClipValue(layerId, clipId, "duration", 2);
      state.setClipValue(layerId, clipId, "loop", c.loop);
      state.setClipValue(layerId, clipId, "direction", c.direction);
      state.setClipValue(layerId, clipId, "inPoint", c.in);
      state.setClipValue(layerId, clipId, "outPoint", c.out);
      state.trigger(layerId, clipId, 100);
      json::Value sent = state.transportFrame(100);
      double at = 100, most = 0;
      for (int i = 0; i < 500; ++i) {
        const double step = (i % 7 + 1) * 0.004;  // unevenly, as messages come
        const json::Value moved = json::Object{{"voices", logic::advanceVoices(*sent.find("voices"), step)}};
        at += step;
        sent = state.transportFrame(at);
        const auto expected = places(sent), found = places(moved);
        for (const auto& [voice, position] : expected) if (const auto there = found.find(voice); there != found.end()) {
          // Over the end of a loop the two are as near each other as anywhere.
          const double span = c.out - c.in, off = std::abs(position - there->second);
          most = std::max(most, std::string(c.loop) == "loop" ? std::min(off, std::abs(span - off)) : off);
        }
      }
      QVERIFY2(most < 1e-6, qPrintable(QStringLiteral("%1 %2: %3").arg(QLatin1String(c.loop)).arg(c.direction).arg(most)));
    }
  }

  // Ten times a second only what moves is drawn again: the whole clip bank
  // took up to 10 ms of every monitor picture's 16.
  void playbackRedrawsOnlyWhatMoves() {
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    ClipGrid* grid = window.clipGrid();
    struct Painted : QObject {
      QRegion region;
      bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::Paint) region += static_cast<QPaintEvent*>(event)->region();
        return false;
      }
    } painted;
    const std::string layerId = grid->layerAt(0);
    state.trigger(layerId, grid->clipAt(0, 1), window.now());
    QTest::qWait(300);
    grid->viewport()->installEventFilter(&painted);
    const auto redrawn = [&] {
      painted.region = {};
      QTest::qWait(450);
      int pixels = 0;
      for (const QRect& part : painted.region) pixels += part.width() * part.height();
      return static_cast<double>(pixels) / (grid->viewport()->width() * grid->viewport()->height());
    };
    const double playing = redrawn();
    QVERIFY2(playing > 0 && playing < 0.05, qPrintable(QString::number(playing)));
    // A value from elsewhere, and another clip.
    QMetaObject::invokeMethod(&window, [&] { state.setLayerValue(layerId, "opacity", 0.4); }, Qt::QueuedConnection);
    QVERIFY(redrawn() > 0.9);
    QMetaObject::invokeMethod(&window, [&] { state.trigger(layerId, grid->clipAt(0, 0), window.now()); }, Qt::QueuedConnection);
    QVERIFY(redrawn() > 0.9);
    grid->viewport()->removeEventFilter(&painted);
  }

  void editingWhilePlaying() {
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    ClipGrid* grid = window.clipGrid();
    using Part = ClipGrid::Part;
    const std::string layerId = grid->layerAt(0);
    const auto name = [&](int column) { QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(0, Part::SlotName, column).center()); };
    // A playing clip is cut and pasted on another deck without starting again.
    const std::string playing = grid->clipAt(0, 1);
    state.trigger(layerId, playing, 10);
    state.transportFrame(10);
    state.transportFrame(12);
    const double before = *state.clipPosition(layerId, playing);
    QVERIFY(before > 0.1);
    name(1);
    window.copyClips(true);
    const auto decks = state.decks();
    state.selectDeck(decks[1].first);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(0, Part::SlotName, 6).center());
    QCOMPARE(window.selectedColumn(), 6);
    window.pasteClips();
    QCOMPARE(grid->clipAt(0, 6), playing);
    QCOMPARE(state.activeClip(layerId), playing);
    state.transportFrame(12);
    QVERIFY2(std::abs(*state.clipPosition(layerId, playing) - before) < 0.02, qPrintable(QString::number(*state.clipPosition(layerId, playing))));
    // Pasted again it is a copy of its own.
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(0, Part::SlotName, 7).center());
    window.pasteClips();
    QVERIFY(!grid->clipAt(0, 7).empty() && grid->clipAt(0, 7) != playing);
    state.selectDeck(decks[0].first);
    QVERIFY(grid->clipAt(0, 1).empty());
    // Shift selects a range, whose clips take an opacity together; nothing is triggered.
    name(0);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::ShiftModifier, grid->slotRect(0, 3).center());
    QCOMPARE(state.selectedClips.size(), std::size_t(3));
    QCOMPARE(state.activeClip(layerId), playing);
    auto* opacity = window.inspector()->clipProperties()->findChild<ValueBox*>(QStringLiteral("value:opacity"));
    opacity->setValue(0.5);
    for (const int column : {0, 2, 3}) QCOMPARE(state.clipAt(*state.layer(layerId), column)->find("opacity")->asNumber(), 0.5);
    // They are copied as a block, and only where the whole block fits.
    window.copyClips(false);
    const std::size_t toasts = static_cast<std::size_t>(window.toasts()->visibleMessages().size());
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(0, Part::SlotName, 6).center());
    window.pasteClips();
    QVERIFY(static_cast<std::size_t>(window.toasts()->visibleMessages().size()) > toasts && grid->clipAt(0, 6).empty());
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(0, Part::SlotName, 4).center());
    window.pasteClips();
    QCOMPARE(grid->clipName(0, 4), grid->clipName(0, 0));
    QCOMPARE(grid->clipName(0, 7), grid->clipName(0, 3));
    QCOMPARE(state.selectedClips.size(), std::size_t(3));
    state.removeClips();
    QVERIFY(grid->clipAt(0, 4).empty() && grid->clipAt(0, 6).empty() && grid->clipAt(0, 7).empty());
    // Decks and columns change around what plays.
    const std::string other = grid->layerAt(1), steady = grid->clipAt(1, 0);
    state.trigger(other, steady, 20);
    state.transportFrame(20);
    state.transportFrame(21);
    const double place = *state.clipPosition(other, steady);
    const auto still = [&] { state.transportFrame(21); return state.activeClip(other) == steady && std::abs(*state.clipPosition(other, steady) - place) < 0.02; };
    QVERIFY(state.addDeck().isEmpty() && still());
    const std::string added = state.decks().back().first;
    QVERIFY(state.moveDeck(added, 0).isEmpty() && still());
    QCOMPARE(state.decks().front().first, added);
    QVERIFY(state.removeDeck(added).isEmpty() && still());
    QVERIFY(state.insertColumn(0).isEmpty() && still());
    QCOMPARE(grid->clipAt(1, 1), steady);
    QVERIFY(state.removeColumn(0).isEmpty() && still());
    // A clip on every deck: shown there, over what the deck has, which can be taken out.
    QVERIFY(state.setPersistent(steady, true).isEmpty());
    state.selectDeck(decks[1].first);
    const std::string owner = grid->layerAt(1);
    QCOMPARE(grid->clipAt(1, 0), steady);
    const json::Value* covered = state.coveredAt(*state.layer(owner), 0);
    QVERIFY(covered);
    const std::string below = str(covered->find("id")).toStdString();
    QVERIFY(state.placeSource(owner, 0, "solid", nullptr).empty());  // covered: nothing goes there
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->slotRect(1, 0).topLeft() + QPoint(10, 10));  // its small picture
    QCOMPARE(state.selectedClipId, below);
    QVERIFY(state.moveClip(below, owner, 7, false).isEmpty());
    QCOMPARE(grid->clipAt(1, 7), below);
    QVERIFY(!state.coveredAt(*state.layer(owner), 0));
    // Its settings are reached from here, and it goes away everywhere.
    state.setClipValue(owner, steady, "name", "Everywhere");
    QCOMPARE(grid->clipName(1, 0), QStringLiteral("Everywhere"));
    state.removeClip(owner, 0);
    QVERIFY(grid->clipAt(1, 0).empty());
    state.selectDeck(decks[0].first);
    QVERIFY(grid->clipAt(1, 0).empty());
    // A locked layer keeps its clips.
    state.setLayerValue(owner, "locked", true);
    QVERIFY(state.placeSource(owner, 5, "solid", nullptr).empty());
    QVERIFY(!state.layer(owner)->find("clips")->find(decks[0].first)->asArray()[5].isObject());
  }

  // tests/ui/features-2.spec.js and performance.spec.js: sums in number fields,
  // clips that play while held, every clip's direction, the slot menu, effect clips.
  void smallerScenarios() {
    QCOMPARE(*ValueBox::evaluate(QStringLiteral("1920/3"), 0), 640.0);
    QCOMPARE(*ValueBox::evaluate(QStringLiteral("/2"), 50), 25.0);
    QCOMPARE(*ValueBox::evaluate(QStringLiteral("(1+2)*-3"), 0), -9.0);
    QVERIFY(!ValueBox::evaluate(QStringLiteral("2x"), 0) && !ValueBox::evaluate(QStringLiteral("1/0"), 0) && !ValueBox::evaluate(QString(), 0));
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    ClipGrid* grid = window.clipGrid();
    using Part = ClipGrid::Part;
    const std::string layerId = grid->layerAt(0);
    // Typed into a field; the arrows nudge, with Shift ten times as far.
    auto* scale = window.inspector()->layerProperties()->findChild<ValueBox*>(QStringLiteral("value:scale"));
    window.inspector()->showTab(Inspector::Layer);
    scale->setFocus();
    scale->selectAll();
    QTest::keyClicks(scale, QStringLiteral("300/2"));
    QTest::keyClick(scale, Qt::Key_Return);
    QCOMPARE(state.layer(layerId)->find("scale")->asNumber(), 1.5);
    QTest::keyClick(scale, Qt::Key_Up);
    const double step = state.layer(layerId)->find("scale")->asNumber() - 1.5;
    QVERIFY(step > 0);
    QTest::keyClick(scale, Qt::Key_Up, Qt::ShiftModifier);
    QVERIFY2(std::abs(state.layer(layerId)->find("scale")->asNumber() - 1.5 - 11 * step) < 1e-6, qPrintable(QStringLiteral("%1 after %2").arg(state.layer(layerId)->find("scale")->asNumber()).arg(step)));
    // Piano clips play while the mouse holds them.
    const std::string clipId = grid->clipAt(0, 2);
    state.setClipValue(layerId, clipId, "triggerStyle", "piano");
    QTest::mousePress(grid->viewport(), Qt::LeftButton, {}, grid->slotRect(0, 2).center());
    state.transportFrame(5);
    QCOMPARE(state.activeClip(layerId), clipId);
    QTest::mouseRelease(grid->viewport(), Qt::LeftButton, {}, grid->slotRect(0, 2).center());
    state.transportFrame(5.1);
    QVERIFY(state.activeClip(layerId) != clipId);
    // Clips that play on the selected layer go to the one selected before the click.
    const std::string target = grid->layerAt(2), sent = grid->clipAt(0, 3);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->layerNameRect(2).center());
    state.setClipValue(layerId, sent, "clipTarget", "selected");
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->slotRect(0, 3).center());
    state.transportFrame(6);
    QCOMPARE(state.activeClip(target), sent);
    // Every clip backwards; pinned, the next one too; pinned again, no more.
    state.trigger(layerId, grid->clipAt(0, 0), 7);
    state.transportFrame(7);
    const auto direction = [&](const std::string& id) { return state.resolve(state.clipPath(layerId, id))->find("direction")->asNumber(); };
    QVERIFY(state.setDirection("backward", true).isEmpty());
    QCOMPARE(direction(grid->clipAt(0, 0)), -1.0);
    QCOMPARE(str(state.project().find("directionPin")), QStringLiteral("backward"));
    state.trigger(layerId, grid->clipAt(0, 1), 8);
    state.transportFrame(8);
    QCOMPARE(direction(grid->clipAt(0, 1)), -1.0);
    QVERIFY(state.setDirection("backward", true).isEmpty());
    QVERIFY(state.project().find("directionPin")->isNull());
    // An empty slot's menu, and an effect dropped there.
    {
      std::unique_ptr<QMenu> menu(grid->cellMenu(0, 5));
      for (const char* item : {"importMedia", "importSequence", "quick:solid", "quick:gradient", "quick:text-animator", "effectClip", "addSource"}) QVERIFY2(menu->findChild<QAction*>(QLatin1String(item)), item);
      menu->findChild<QAction*>(QStringLiteral("quick:gradient"))->trigger();
    }
    QCOMPARE(str(state.clipAt(*state.layer(layerId), 5)->find("source")), QStringLiteral("gradient"));
    emit grid->effectDropped(QString::fromStdString(layerId), 6, QString(), QStringLiteral("threshold"), false);
    const json::Value* effectClip = state.clipAt(*state.layer(layerId), 6);
    QVERIFY(effectClip);
    QCOMPARE(str(effectClip->find("kind")), QStringLiteral("effect"));
    QCOMPARE(effectClip->find("effects")->asArray().size(), std::size_t(1));
    // An image sequence asks for its first picture and its speed.
    QTemporaryDir dir;
    for (int i = 1; i <= 3; ++i) { QImage picture(16, 16, QImage::Format_RGB32); picture.fill(Qt::red); QVERIFY(picture.save(dir.filePath(QStringLiteral("frame_%1.png").arg(i, 3, 10, QLatin1Char('0'))))); }
    window.chooseFiles = [&](const QString&, const QString&, bool) { return QStringList{dir.filePath(QStringLiteral("frame_001.png"))}; };
    window.chooseRate = [] { return 12.5; };
    emit grid->importRequested(QString::fromStdString(layerId), 7, true);
    QCOMPARE(state.clipAt(*state.layer(layerId), 7)->find("sequenceFps")->asNumber(), 12.5);
    {
      std::unique_ptr<QMenu> file(grid->cellMenu(0, 7)), generator(grid->cellMenu(0, 5));
      QVERIFY(file->findChild<QAction*>(QStringLiteral("reveal")) && !generator->findChild<QAction*>(QStringLiteral("reveal")));
    }
    // A mask, with its switches and place in the order; notes; all kept by the project file.
    PropertyPanel* layer = window.inspector()->layerProperties();
    layer->findChild<QPushButton*>(QStringLiteral("maskChoose"))->click();
    QCOMPARE(layer->findChild<QLabel*>(QStringLiteral("maskFile"))->text(), QStringLiteral("frame_001.png"));
    layer->findChild<QCheckBox*>(QStringLiteral("mask:invert"))->setChecked(true);
    auto* order = layer->findChild<QComboBox*>(QStringLiteral("param:renderOrder"));
    emit order->activated(2);
    window.inspector()->compositionProperties()->findChild<QPlainTextEdit*>(QStringLiteral("description"))->setPlainText(QStringLiteral("For the opening"));
    const json::Value saved = state.serialized();
    ProjectState opened;
    opened.load(saved);
    const json::Value* kept = opened.layer(state.selectedLayerId.toStdString());
    QVERIFY(kept->find("mask")->find("invert")->asBool() && kept->find("mask")->find("enabled")->asBool());
    QCOMPARE(json::serialize(*kept->find("renderOrder")), std::string(R"(["mask","effects","transform"])"));
    QCOMPARE(str(opened.project().find("description")), QStringLiteral("For the opening"));
    layer->findChild<QPushButton*>(QStringLiteral("maskRemove"))->click();
    QVERIFY(state.layer(state.selectedLayerId.toStdString())->find("mask")->isNull());
  }

  // Values read as the rows write them.
  void rowValues() {
    ValueBox box;
    box.setRange(0, 10);
    box.setDecimals(3);
    QCOMPARE(box.textFromValue(1), QStringLiteral("1"));
    QCOMPARE(box.textFromValue(2.5), QStringLiteral("2.5"));
    box.setPercent(true);
    QCOMPARE(box.textFromValue(1), QStringLiteral("100 %"));
    QCOMPARE(box.textFromValue(0.505), QStringLiteral("50.5 %"));
    QCOMPARE(box.valueFromText(QStringLiteral("25 %")), 0.25);
    QCOMPARE(box.valueFromText(QStringLiteral("150")), 1.5);
  }

  void splitterSizesAreRememberedAcrossWindows() {
    QList<int> sizes;
    {
      MainWindow window;
      window.resize(1360, 900);
      window.show();
      QVERIFY(QTest::qWaitForWindowExposed(&window));
      const int total = window.mainSplitter()->sizes().value(0) + window.mainSplitter()->sizes().value(1);
      window.mainSplitter()->setSizes({total / 2, total - total / 2});
      sizes = window.mainSplitter()->sizes();
      window.close();
    }
    MainWindow again;
    again.show();
    QVERIFY(QTest::qWaitForWindowExposed(&again));
    // The clip bank keeps its height, whatever the window has.
    QVERIFY2(std::abs(again.mainSplitter()->sizes().value(0) - sizes.value(0)) < 8, qPrintable(QStringLiteral("%1 vs %2").arg(again.mainSplitter()->sizes().value(0)).arg(sizes.value(0))));
    QVERIFY(std::abs(double(sizes.value(0)) / (sizes.value(0) + sizes.value(1)) - 0.5) < 0.03);
    QSettings().clear();
  }

  // The clip bank lists layers top-down with the selected deck's clips.
  void clipBankMirrorsTheProject() {
    MainWindow window;
    window.show();
    ClipGrid* grid = window.clipGrid();
    const auto layers = window.state().layersTopDown();
    QCOMPARE(grid->rowCount(), static_cast<int>(layers.size()));
    QCOMPARE(grid->columnCount(), window.state().columns());
    for (int row = 0; row < grid->rowCount(); ++row) {
      QCOMPARE(grid->layerName(row), str(layers[static_cast<std::size_t>(row)]->find("name")));
      for (int column = 0; column < grid->columnCount(); ++column) {
        const json::Value* clip = window.state().clipAt(*layers[static_cast<std::size_t>(row)], column);
        QCOMPARE(grid->clipName(row, column), clip ? str(clip->find("name")) : QString());
      }
    }
  }

  // Clicking a clip triggers it on that layer; an empty slot clears the layer.
  void clickingClipsTriggersAndClears() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ClipGrid* grid = window.clipGrid();
    const Cells cells = findCells(grid);
    QVERIFY2(cells.row >= 0, "the default project needs a layer with a clip and an empty slot");
    const std::string layerId = grid->layerAt(cells.row), clipId = grid->clipAt(cells.row, cells.clipColumn);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, cellCenter(grid, cells.row, cells.clipColumn));
    window.state().transportFrame(1.0);
    QCOMPARE(window.state().activeClip(layerId), clipId);
    grid->refreshPlayback();
    QCOMPARE(grid->slotState(cells.row, cells.clipColumn), QStringLiteral("playing"));
    QCOMPARE(window.state().selectedLayerId.toStdString(), layerId);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, cellCenter(grid, cells.row, cells.emptyColumn));
    window.state().transportFrame(2.0);
    QCOMPARE(window.state().activeClip(layerId), std::string());
    grid->refreshPlayback();
    QCOMPARE(grid->slotState(cells.row, cells.clipColumn), QStringLiteral("loaded"));
  }

  // The inspector shows the selected layer and writes its edits to the project.
  void inspectorEditsTheSelectedLayer() {
    MainWindow window;
    window.show();
    ClipGrid* grid = window.clipGrid();
    Inspector* inspector = window.inspector();
    const std::string layerId = grid->layerAt(1);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->layerNameRect(1).center());
    QCOMPARE(window.state().selectedLayerId.toStdString(), layerId);
    QSignalSpy changed(&window.state(), &ProjectState::edited);
    inspector->opacity()->setValue(250);
    const json::Value* layer = window.state().layer(layerId);
    QCOMPARE(layer->find("opacity")->asNumber(), 0.25);
    const int multiply = inspector->blend()->findData(QStringLiteral("multiply"));
    QVERIFY(multiply >= 0);
    inspector->blend()->setCurrentIndex(multiply);
    QCOMPARE(str(window.state().layer(layerId)->find("blend")), QStringLiteral("multiply"));
    inspector->bypass()->setChecked(true);
    QVERIFY(window.state().layer(layerId)->find("bypass")->asBool());
    inspector->name()->setText(QStringLiteral("Strobes"));
    QMetaObject::invokeMethod(inspector->name(), "editingFinished");
    QCOMPARE(str(window.state().layer(layerId)->find("name")), QStringLiteral("Strobes"));
    QVERIFY(changed.count() >= 4);
    // The edits wait as project.patch operations.
    const auto ops = window.state().takeOps();
    QVERIFY(ops.size() >= 4);
    QCOMPARE(str(ops.front().find("path")), QStringLiteral("layers/%1/opacity").arg(QString::fromStdString(layerId)));
    QCOMPARE(ops.front().find("value")->asNumber(), 0.25);
    // Another layer shows its own values.
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->layerNameRect(0).center());
    QVERIFY(inspector->opacity()->value() != 250 || window.state().layer(grid->layerAt(0))->find("opacity")->asNumber() == 0.25);
    QVERIFY(!inspector->bypass()->isChecked());
  }

  // Deck tabs: one per deck; switching shows that deck's clips and is a patch.
  void deckTabsSwitchTheClipBank() {
    MainWindow window;
    window.show();
    QTabBar* decks = window.deckBar();
    const auto list = window.state().decks();
    QCOMPARE(decks->count(), static_cast<int>(list.size()));
    QVERIFY(list.size() >= 2);
    QCOMPARE(decks->tabText(0), QString::fromStdString(list[0].second));
    QCOMPARE(decks->tabData(decks->currentIndex()).toString().toStdString(), window.state().selectedDeckId());
    window.state().takeOps();
    decks->setCurrentIndex(1);
    QCOMPARE(window.state().selectedDeckId(), list[1].first);
    // The grid shows the second deck's clips now.
    const auto layers = window.state().layersTopDown();
    for (int column = 0; column < window.clipGrid()->columnCount(); ++column) {
      const json::Value* clip = window.state().clipAt(*layers[0], column);
      QCOMPARE(window.clipGrid()->clipName(0, column), clip ? str(clip->find("name")) : QString());
    }
    const auto ops = window.state().takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("path")), QStringLiteral("selectedDeckId"));
    QCOMPARE(str(ops[0].find("value")), QString::fromStdString(list[1].first));
    // "+" adds a deck and its tab.
    window.findChild<QToolButton*>(QStringLiteral("addDeck"))->click();
    QCOMPARE(decks->count(), static_cast<int>(list.size()) + 1);
  }

  // The layer header menu adds, duplicates, moves and removes layers.
  void layerMenuEditsLayers() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    ClipGrid* grid = window.clipGrid();
    auto names = [&] { QStringList out; for (int row = 0; row < grid->rowCount(); ++row) out << grid->layerName(row); return out; };
    auto run = [&](int row, const char* action) {
      std::unique_ptr<QMenu> menu(grid->layerMenu(row));
      QAction* item = menu->findChild<QAction*>(QString::fromLatin1(action));
      QVERIFY2(item && item->isEnabled(), action);
      item->trigger();
    };
    const QStringList start = names();
    QCOMPARE(start.size(), 3);
    const std::uint64_t loads = window.projectLoads();
    run(0, "addAbove");
    QCOMPARE(grid->rowCount(), 4);
    QCOMPARE(names().mid(1), start);  // the new layer is the top row
    QCOMPARE(window.state().selectedLayerId.toStdString(), grid->layerAt(0));
    run(1, "moveUp");  // the old top layer goes back above the new one
    QCOMPARE(names().first(), start.first());
    run(3, "duplicate");
    QCOMPARE(grid->rowCount(), 5);
    run(0, "remove");
    QCOMPARE(grid->rowCount(), 4);
    QVERIFY(!names().contains(start.first()));
    {
      std::unique_ptr<QMenu> top(grid->layerMenu(0)), bottom(grid->layerMenu(grid->rowCount() - 1));
      QVERIFY(!top->findChild<QAction*>(QStringLiteral("moveUp"))->isEnabled());
      QVERIFY(!bottom->findChild<QAction*>(QStringLiteral("moveDown"))->isEnabled());
    }
    // Structural edits send the whole project (once the timer fires).
    QVERIFY(window.state().takeOps().empty());
    QTRY_VERIFY(window.projectLoads() >= loads);
    // The last layer cannot go: the menu disables it and the port refuses it.
    while (grid->rowCount() > 1) run(0, "remove");
    std::unique_ptr<QMenu> last(grid->layerMenu(0));
    QVERIFY(!last->findChild<QAction*>(QStringLiteral("remove"))->isEnabled());
    QVERIFY(!window.state().removeLayer(grid->layerAt(0)).isEmpty());
  }

  // The effect browser lists the catalog's video effects (legacy ones left out) and filters them.
  void effectBrowserListsAndFilters() {
    EffectBrowser browser;
    int expected = 0;
    for (const auto& [id, definition] : logic::Registry::instance().definitions(logic::Registry::Kind::Effect)) {
      const json::Value* legacy = definition.find("legacy");
      expected += legacy && legacy->isBool() && legacy->asBool() ? 0 : 1;
    }
    QVERIFY(expected > 50);
    QCOMPARE(browser.visibleEffects(), expected);
    browser.filter(QStringLiteral("blur"));
    QVERIFY(browser.visibleEffects() > 0 && browser.visibleEffects() < expected);
    browser.filter(QStringLiteral("threshold"));
    QCOMPARE(browser.visibleEffects(), 1);
    browser.filter(QStringLiteral("no effect is called this"));
    QCOMPARE(browser.visibleEffects(), 0);
    browser.filter(QString());
    QCOMPARE(browser.visibleEffects(), expected);
  }

  // The effect stack adds, edits, reorders and removes effects as patches.
  void effectStackEditsTheLayerEffects() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    EffectStack* stack = window.inspector()->effects();
    const std::string layerId = window.state().selectedLayerId.toStdString();
    QVERIFY(!layerId.empty());
    QCOMPARE(stack->list()->count(), 0);
    window.state().takeOps();
    QString next = QStringLiteral("threshold");
    stack->chooseEffect = [&] { return next; };  // instead of the browser dialog
    stack->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
    QCOMPARE(stack->list()->count(), 1);
    QCOMPARE(stack->list()->item(0)->text(), QStringLiteral("Threshold"));
    auto ops = window.state().takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("op")), QStringLiteral("insert"));
    QCOMPARE(str(ops[0].find("path")), QStringLiteral("layers/%1/effects").arg(QString::fromStdString(layerId)));
    const json::Value& inserted = *ops[0].find("value");
    QCOMPARE(str(inserted.find("type")), QStringLiteral("threshold"));
    QCOMPARE(inserted.find("params")->find("threshold")->asNumber(), 0.5);
    QCOMPARE(str(inserted.find("params")->find("high")), QStringLiteral("#ffffff"));
    const QString effectId = str(inserted.find("id"));
    // Its parameters: a slider for each float, a colour button for each colour.
    auto* threshold = stack->params()->findChild<QSlider*>(QStringLiteral("param:threshold"));
    QVERIFY(threshold && stack->params()->findChild<QPushButton*>(QStringLiteral("param:high")));
    threshold->setValue(750);
    ops = window.state().takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("path")), QStringLiteral("layers/%1/effects/%2/params/threshold").arg(QString::fromStdString(layerId), effectId));
    QCOMPARE(ops[0].find("value")->asNumber(), 0.75);
    QCOMPARE(window.state().effect(ProjectState::layerPath(layerId), effectId.toStdString())->find("params")->find("threshold")->asNumber(), 0.75);
    stack->list()->item(0)->setCheckState(Qt::Unchecked);
    ops = window.state().takeOps();
    QCOMPARE(str(ops.back().find("path")), QStringLiteral("layers/%1/effects/%2/enabled").arg(QString::fromStdString(layerId), effectId));
    QVERIFY(!ops.back().find("value")->asBool());
    // A second effect, then reorder and remove.
    next = QStringLiteral("colorize");
    stack->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
    QCOMPARE(stack->list()->count(), 2);
    QCOMPARE(stack->list()->currentRow(), 1);
    window.state().takeOps();
    stack->findChild<QPushButton*>(QStringLiteral("effectUp"))->click();
    QCOMPARE(stack->list()->item(0)->text(), str(logic::Registry::instance().definition(logic::Registry::Kind::Effect, "colorize")->find("name")));
    ops = window.state().takeOps();
    QCOMPARE(str(ops[0].find("op")), QStringLiteral("move"));
    QCOMPARE(ops[0].find("index")->asNumber(), 0.0);
    stack->list()->setCurrentRow(1);
    stack->findChild<QPushButton*>(QStringLiteral("effectRemove"))->click();
    QCOMPARE(stack->list()->count(), 1);
    ops = window.state().takeOps();
    QCOMPARE(str(ops[0].find("op")), QStringLiteral("remove"));
    QCOMPARE(str(ops[0].find("path")), QStringLiteral("layers/%1/effects/%2").arg(QString::fromStdString(layerId), effectId));
    // An unknown type is refused with a message.
    next = QStringLiteral("no-such-effect");
    QSignalSpy problems(stack, &EffectStack::problem);
    stack->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
    QCOMPARE(problems.count(), 1);
    QCOMPARE(stack->list()->count(), 1);
    // Another layer has its own (empty) stack.
    QTest::mouseClick(window.clipGrid()->viewport(), Qt::LeftButton, {}, window.clipGrid()->layerNameRect(2).center());
    QCOMPARE(stack->list()->count(), 0);
  }

  // tests/ui/features.spec.js: "only the grip reorders effects". Here the name
  // is the grip; its parameters are below the list.
  void effectsReorderByDragging() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    const std::string owner = ProjectState::layerPath(state.selectedLayerId.toStdString());
    EffectStack* stack = window.inspector()->effects();
    for (const char* type : {"hue-rotate", "blur", "threshold"}) QVERIFY(stack->add(QLatin1String(type)));
    const auto order = [&] { QStringList out; for (const json::Value& effect : state.ownerValue(owner)->find("effects")->asArray()) out << str(effect.find("type")); return out.join(QLatin1Char(' ')); };
    QListWidget* list = stack->list();
    const auto drag = [&](int from, int to, bool below, bool drop = true) {
      QMimeData mime;
      mime.setData(QLatin1String(EffectList::kMoveMime), list->item(from)->data(Qt::UserRole + 1).toString().toUtf8());
      const QRect target = list->visualItemRect(list->item(to));
      const QPoint at(target.center().x(), below ? target.bottom() - 1 : target.top() + 1);
      QDragEnterEvent enter(at, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(list->viewport(), &enter);
      QDragMoveEvent move(at, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(list->viewport(), &move);
      if (!enter.isAccepted() || !move.isAccepted()) return false;
      if (!drop) { QDragLeaveEvent leave; QApplication::sendEvent(list->viewport(), &leave); return true; }
      QDropEvent dropped(QPointF(at), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(list->viewport(), &dropped);
      return dropped.isAccepted();
    };
    state.takeOps();
    QVERIFY(drag(1, 0, false));  // blur above the first
    QCOMPARE(order(), QStringLiteral("blur hue-rotate threshold"));
    auto ops = state.takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("op")), QStringLiteral("move"));
    QCOMPARE(list->currentRow(), 0);  // the moved one is shown
    QVERIFY(drag(0, 2, true));  // below the last
    QCOMPARE(order(), QStringLiteral("hue-rotate threshold blur"));
    QCOMPARE(list->currentRow(), 2);
    QVERIFY(drag(0, 1, true));  // between the others
    QCOMPARE(order(), QStringLiteral("threshold hue-rotate blur"));
    state.takeOps();
    QVERIFY(drag(0, 0, true));  // where it is
    QVERIFY(drag(0, 2, true, false));  // let go outside
    QVERIFY(state.takeOps().empty());
    // Another stack's effect is refused; a new one goes on to the panel, which takes it.
    const auto enters = [&](const char* format, const char* what) {
      QMimeData mime;
      mime.setData(QLatin1String(format), what);
      QDragEnterEvent enter(QPoint(5, 5), Qt::MoveAction | Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(list->viewport(), &enter);
      return enter.isAccepted();
    };
    QVERIFY(!enters(EffectList::kMoveMime, "another"));
    QVERIFY(enters(ClipGrid::kEffectMime, "video:invert"));
    // A press on a parameter never moves an effect.
    auto* slider = stack->params()->findChild<QSlider*>(QStringLiteral("effectOpacity"));
    QVERIFY(slider);
    QTest::mousePress(slider, Qt::LeftButton, {}, QPoint(slider->width() - 3, slider->height() / 2));
    QTest::mouseMove(slider, QPoint(slider->width() / 3, slider->height() / 2));
    QTest::mouseRelease(slider, Qt::LeftButton, {}, QPoint(slider->width() / 3, slider->height() / 2));
    QCOMPARE(order(), QStringLiteral("threshold hue-rotate blur"));
  }

  // tests/ui/performance.spec.js: "preferences keep the inspector fixed while
  // triggering and survive reload", and what each setting shows and hides.
  void interfacePreferences() {
    const auto restore = qScopeGuard([before = Preferences::read()] { before.write(); });
    Preferences preferences;
    QVERIFY(preferences.clipPanelFollowsTrigger && preferences.showAudioControls && !preferences.showLayerTransport && !preferences.showTransitions);
    {
      PreferencesDialog dialog(preferences);
      for (const char* name : {"clipPanelFollowsTrigger", "showAudioControls", "showLayerTransport", "showTransitions"}) dialog.findChild<QCheckBox*>(QLatin1String(name))->toggle();
      preferences = dialog.result();
    }
    QVERIFY(!preferences.clipPanelFollowsTrigger && !preferences.showAudioControls && preferences.showLayerTransport && preferences.showTransitions);
    using Part = ClipGrid::Part;
    {
      MainWindow usual;  // as the program starts
      QCOMPARE(usual.clipGrid()->slotRect(0, 0).x(), ClipGrid::kFirst);
      QVERIFY(!usual.clipGrid()->partRect(0, Part::Volume).isEmpty() && usual.clipGrid()->partRect(0, Part::Pause).isEmpty());
    }
    preferences.write();  // and read by the next window
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    ClipGrid* grid = window.clipGrid();
    QCOMPARE(grid->slotRect(0, 0).x(), ClipGrid::kFirst + ClipGrid::kExtra);
    QVERIFY(grid->partRect(0, Part::Volume).isEmpty());
    QVERIFY(!grid->partRect(0, Part::Opacity).intersects(grid->partRect(0, Part::Av)));
    QVERIFY(!window.inspector()->layerAudio()->volume()->isVisible() && !window.masterMeter()->isVisible());
    const auto click = [&](Part part, double across = 0.5) {
      const QRect box = grid->partRect(0, part);
      QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, QPoint(box.x() + static_cast<int>(across * box.width()), box.center().y()));
    };
    const std::string layerId = grid->layerAt(0);
    // The clip panel stays on the clip that was selected.
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->partRect(0, Part::SlotName, 0).center());
    const std::string chosen = state.selectedClipId;
    QCOMPARE(chosen, grid->clipAt(0, 0));
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->slotRect(0, 1).center());
    const std::string playing = grid->clipAt(0, 1);
    QCOMPARE(state.activeClip(layerId), playing);
    QCOMPARE(state.selectedClipId, chosen);
    // The transport beside the strip.
    const auto value = [&](const char* key) { const json::Value* v = state.clip(layerId, playing)->find(key); return v ? json::serialize(*v) : std::string(); };
    click(Part::Pause);
    QCOMPARE(value("paused"), std::string("true"));
    click(Part::Backward);
    QCOMPARE(value("paused"), std::string("false"));
    QCOMPARE(value("direction"), std::string("-1"));
    click(Part::Forward);
    QCOMPARE(value("direction"), std::string("1"));
    click(Part::Pause);
    state.transportFrame(window.now());
    click(Part::Playhead, 0.25);
    QVERIFY2(std::abs(state.clipPosition(layerId, playing).value_or(-1) - 0.25) < 0.02, qPrintable(QString::number(state.clipPosition(layerId, playing).value_or(-1))));
    // The transition.
    click(Part::TransitionTime);
    const double seconds = state.layer(layerId)->find("transition")->asNumber();
    QVERIFY2(std::abs(seconds - 5) < 0.2, qPrintable(QString::number(seconds)));
    QTimer::singleShot(0, &window, [] { if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) { for (QAction* action : menu->actions()) if (action->data().toString() == QLatin1String("random")) { menu->setActiveAction(action); QTest::keyClick(menu, Qt::Key_Return); return; } menu->close(); } });
    click(Part::TransitionMode);
    QCOMPARE(str(state.layer(layerId)->find("transitionMode")), QStringLiteral("random"));
    window.grab();  // everything draws
    if (const QString shots = qEnvironmentVariable("PRISM_UI_SHOTS"); !shots.isEmpty()) window.grab().save(QDir(shots).filePath(QStringLiteral("layer-controls.png")));
  }

  // The HAP converter probes movies, finds real transparency, and encodes
  // opaque sources to HAP and transparent ones to HAP Alpha beside them.
  void converterEncodesHap() {
    const QString ffmpeg = ConverterPanel::findTool(QStringLiteral("ffmpeg")), ffprobe = ConverterPanel::findTool(QStringLiteral("ffprobe"));
    if (ffmpeg.isEmpty() || ffprobe.isEmpty()) QSKIP("ffmpeg and ffprobe not found (PRISM_FFMPEG_PATH)");
    QTemporaryDir dir;
    const QString opaque = dir.filePath(QStringLiteral("opaque.mp4")), clear = dir.filePath(QStringLiteral("clear.mov"));
    const auto make = [&](const QStringList& args) { QProcess process; process.start(ffmpeg, QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y")} + args); QVERIFY(process.waitForFinished(60000)); QCOMPARE(process.exitCode(), 0); };
    make({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=66x30:r=10:d=1"), QStringLiteral("-c:v"), QStringLiteral("libx264"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"), opaque});
    make({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("color=red@0.5:s=32x16:r=10:d=1,format=argb"), QStringLiteral("-c:v"), QStringLiteral("qtrle"), clear});
    ConverterPanel panel;
    QSignalSpy converted(&panel, &ConverterPanel::converted);
    panel.addFiles({opaque, clear, dir.filePath(QStringLiteral("missing.mp4"))});
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 30000);
    QCOMPARE(panel.items().size(), std::size_t(3));
    QCOMPARE(panel.items()[0].status, ConverterPanel::Status::Ready);
    QCOMPARE(QString::fromStdString(panel.items()[1].info.find("alpha")->asString()), QStringLiteral("used"));
    QCOMPARE(panel.items()[2].status, ConverterPanel::Status::Failed);
    panel.convert();
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 60000);
    QCOMPARE(converted.count(), 2);
    const auto codecOf = [&](const QString& file) {
      QProcess probe;
      probe.start(ffprobe, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"), QStringLiteral("v:0"), QStringLiteral("-show_entries"), QStringLiteral("stream=codec_name,codec_tag_string,width,height"), QStringLiteral("-of"), QStringLiteral("csv=p=0"), file});
      probe.waitForFinished(20000);
      return QString::fromLatin1(probe.readAllStandardOutput()).trimmed();
    };
    QCOMPARE(panel.items()[0].output, dir.filePath(QStringLiteral("opaque (HAP).mov")));
    QCOMPARE(codecOf(panel.items()[0].output), QStringLiteral("hap,Hap1,68,32"));  // padded to multiples of 4
    QCOMPARE(panel.items()[1].output, dir.filePath(QStringLiteral("clear (HAP Alpha).mov")));
    QCOMPARE(codecOf(panel.items()[1].output), QStringLiteral("hap,Hap5,32,16"));
    QVERIFY(QDir(dir.path()).entryList({QStringLiteral("*.part.mov")}, QDir::Files | QDir::Hidden).isEmpty());
    // Again: numbered names, never overwriting; a custom size in a subfolder.
    panel.setSettings(json::Object{{"format", "hap_q"}, {"size", json::Object{{"mode", "custom"}, {"width", 40}, {"height", 20}}}, {"output", json::Object{{"mode", "subfolder"}}}});
    panel.addFiles({opaque});
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 30000);
    panel.convert();
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 60000);
    QCOMPARE(panel.items()[3].output, dir.filePath(QStringLiteral("HAP Q/opaque.mov")));
    QCOMPARE(codecOf(panel.items()[3].output), QStringLiteral("hap,HapY,40,20"));
  }

  // Parts, sound, image sequences, folders and pictures of the source.
  void converterOptions() {
    const QString ffmpeg = ConverterPanel::findTool(QStringLiteral("ffmpeg")), ffprobe = ConverterPanel::findTool(QStringLiteral("ffprobe"));
    if (ffmpeg.isEmpty() || ffprobe.isEmpty()) QSKIP("ffmpeg and ffprobe not found (PRISM_FFMPEG_PATH)");
    QTemporaryDir dir;
    QDir(dir.path()).mkpath(QStringLiteral("set/Shot 100%"));
    const QString movie = dir.filePath(QStringLiteral("set/movie.mov"));
    const auto run = [&](const QString& tool, const QStringList& args) {
      QProcess process;
      process.start(tool, args);
      process.waitForFinished(60000);
      return QString::fromLatin1(process.readAllStandardOutput()).trimmed();
    };
    const QStringList quiet{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y")};
    // Red for two seconds, then blue, with a tone; and ten numbered pictures, the first five red.
    run(ffmpeg, quiet + QStringList{"-f", "lavfi", "-i", "color=red:s=64x32:r=10:d=2", "-f", "lavfi", "-i", "color=blue:s=64x32:r=10:d=2", "-f", "lavfi", "-i", "sine=duration=4:sample_rate=44100",
                                    "-filter_complex", "[0:v][1:v]concat=n=2:v=1[v]", "-map", "[v]", "-map", "2:a", "-c:v", "qtrle", "-c:a", "pcm_s16le", movie});
    run(ffmpeg, quiet + QStringList{"-f", "lavfi", "-i", "color=red:s=64x32:r=10:d=0.5", "-f", "lavfi", "-i", "color=blue:s=64x32:r=10:d=0.5", "-filter_complex", "[0:v][1:v]concat=n=2:v=1", "-start_number", "7",
                                    dir.filePath(QStringLiteral("set/Shot 100%%/frame_%03d.png"))});
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("set/Shot 100%/frame_016.png"))));

    ConverterPanel panel;
    panel.show();
    QSignalSpy messages(&panel, &ConverterPanel::message);
    panel.addFiles({dir.filePath(QStringLiteral("set"))});  // a folder: the sequence in its subfolder and the movie
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 30000);
    QCOMPARE(panel.items().size(), std::size_t(2));
    const std::size_t shot = panel.items()[0].sequence ? 0 : 1, film = 1 - shot;
    QVERIFY(panel.items()[shot].sequence);
    QCOMPARE(panel.items()[shot].sequence->start, std::uint64_t(7));
    QCOMPARE(panel.items()[shot].info.find("frames")->asNumber(), 10.0);
    QCOMPARE(panel.items()[shot].info.find("duration")->asNumber(), 0.4);  // at 25 fps
    panel.findChild<QDoubleSpinBox*>(QStringLiteral("sequenceFps"))->setValue(10);
    QCOMPARE(panel.items()[shot].info.find("duration")->asNumber(), 1.0);
    // Any frame stands for its sequence, and is not added twice.
    panel.addFiles({dir.filePath(QStringLiteral("set/Shot 100%/frame_010.png"))});
    QCOMPARE(panel.items().size(), std::size_t(2));
    // Pictures: red early, blue late.
    const auto colorAt = [&](std::size_t index, double seconds) {
      panel.preview(index, seconds);
      [&] { QTRY_VERIFY_WITH_TIMEOUT(!panel.findChild<QProcess*>() && !panel.previewImage().isNull(), 20000); }();
      return panel.previewImage().pixelColor(20, 20);
    };
    QVERIFY(colorAt(film, 0.5).red() > 200);
    QVERIFY(colorAt(film, 3).blue() > 200);
    QVERIFY(colorAt(shot, 0).red() > 200);
    QVERIFY(colorAt(shot, 1).blue() > 200);

    // One second across the change of colour, at 48 kHz and 24 bits.
    panel.setTrim(film, 1.5, 2.5);
    panel.setSettings(json::Object{{"format", "hap"}, {"audio", json::Object{{"enabled", true}, {"sampleRate", 48000}, {"bitDepth", 24}}}});
    panel.convert();
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 60000);
    QCOMPARE(panel.items()[film].status, ConverterPanel::Status::Done);
    QVERIFY2(panel.items()[shot].status == ConverterPanel::Status::Done, qPrintable(panel.items()[shot].error));
    const auto streams = [&](const QString& file) { return run(ffprobe, {"-v", "error", "-show_entries", "stream=codec_name,sample_rate,nb_frames,r_frame_rate", "-of", "csv=p=0", file}).replace(QLatin1String("\r"), QString()); };
    const QString trimmed = streams(panel.items()[film].output);
    QVERIFY2(trimmed.startsWith(QStringLiteral("hap,10/1,10")), qPrintable(trimmed));
    QVERIFY2(trimmed.contains(QStringLiteral("pcm_s24le,48000")), qPrintable(trimmed));
    QCOMPARE(panel.items()[shot].output, dir.filePath(QStringLiteral("set/Shot 100% (HAP).mov")));
    QCOMPARE(streams(panel.items()[shot].output), QStringLiteral("hap,10/1,10"));
    // Without sound.
    panel.setSettings(json::Object{{"audio", json::Object{{"enabled", false}}}});
    panel.addFiles({movie});
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 30000);
    panel.convert();
    QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 60000);
    QVERIFY(!streams(panel.items().back().output).contains(QStringLiteral("pcm")));
    QVERIFY(messages.isEmpty());
  }

  // The Pro DJ Link panel shows players from prolink.state snapshots.
  void prolinkPanelShowsSnapshots() {
    MainWindow window;
    ProLinkPanel* panel = window.prolinkPanel();
    QCOMPARE(window.browser()->tabs()->tabText(BrowserPanel::Control), QStringLiteral("Control"));  // where it is
    QVERIFY(window.browser()->isAncestorOf(panel));
    panel->applySnapshot(json::parse(R"({"running":true,"joined":true,"address":"10.0.0.5","number":5,
      "devices":[{"number":2,"name":"CDJ-3000","type":"cdj","ip":"10.0.0.2"},{"number":3,"name":"XDJ","type":"cdj","ip":"10.0.0.3"}],
      "players":[
        {"number":2,"name":"CDJ-3000","playing":true,"playState":"playing","onAir":true,"master":true,"sync":false,"trackId":1234,"slot":"usb","trackBpm":128,
         "pitch":2,"bpm":130.56,"beatInBar":1,"beat":33,"position":75.25,"precise":true,"length":300,"track":{"id":1234,"title":"Strobe","artist":"deadmau5"},"lookupError":null},
        {"number":3,"name":"XDJ","playing":false,"playState":"paused","onAir":false,"master":false,"sync":true,"trackId":99,"slot":"sd","trackBpm":null,
         "pitch":0,"bpm":null,"beatInBar":0,"beat":null,"position":0,"precise":false,"length":null,"track":null,"lookupError":"Track not found on the player."}]})"));
    QVERIFY(panel->joinBox()->isChecked());
    QVERIFY(!panel->numberBox()->isEnabled());
    QCOMPARE(panel->status()->text(), QStringLiteral("On the network at 10.0.0.5 · 2 device(s)"));
    QTableWidget* players = panel->players();
    QCOMPARE(players->rowCount(), 2);
    auto cell = [&](int row, int column) { return players->item(row, column)->text(); };
    QCOMPARE(cell(0, 0), QStringLiteral("2"));
    QCOMPARE(cell(0, 2), QStringLiteral("playing"));
    QCOMPARE(cell(0, 3), QStringLiteral("130.56"));
    QCOMPARE(cell(0, 4), QStringLiteral("2.00%"));
    QCOMPARE(cell(0, 5), QStringLiteral("33 (1/4)"));
    QCOMPARE(cell(0, 6), QStringLiteral("1:15.2"));
    QCOMPARE(cell(0, 7), QStringLiteral("deadmau5 – Strobe"));
    QCOMPARE(cell(0, 8), QStringLiteral("master, on air"));
    QCOMPARE(cell(1, 3), QStringLiteral("–"));
    QCOMPARE(cell(1, 6), QStringLiteral("0:00.0 ~"));  // estimated, not a CDJ-3000 position
    QCOMPARE(cell(1, 7), QStringLiteral("(Track not found on the player.)"));
    QCOMPARE(cell(1, 8), QStringLiteral("sync"));
    panel->applyBeat(json::parse(R"({"player":2,"beatInBar":3,"bpm":130.56,"master":true})"));
    QCOMPARE(panel->beat()->text(), QStringLiteral("● 3/4 · 130.6 BPM · master"));
    panel->applySnapshot(json::parse(R"({"running":false})"));
    QCOMPARE(players->rowCount(), 0);
    QVERIFY(!panel->joinBox()->isChecked() && panel->numberBox()->isEnabled());
    // Without an engine the panel explains instead of joining.
    QSignalSpy problems(panel, &ProLinkPanel::problem);
    panel->joinBox()->setChecked(true);
    QCOMPARE(problems.count(), 1);
    QVERIFY(!panel->joinBox()->isChecked());
  }

  // "When this song plays, play this clip in sync", and the master's tempo
  // (tests/prolink-desktop.test.mjs, followProLink in the Electron app's app.js).
  void prolinkDrivesTempoAndTriggers() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    ProjectState& state = window.state();
    ProLinkPanel* panel = window.prolinkPanel();
    QVERIFY(panel->tempoBox()->isChecked() && !panel->onAirBox()->isChecked());
    const std::string layerId = window.clipGrid()->layerAt(0), clipId = window.clipGrid()->clipAt(0, 1);
    state.setClipValue(layerId, clipId, "duration", 400);
    QTest::mouseClick(window.clipGrid()->viewport(), Qt::LeftButton, {}, window.clipGrid()->partRect(0, ClipGrid::Part::SlotName, 1).center());
    QCOMPARE(state.selectedClipId, clipId);
    state.stopLayer(layerId);
    double clock = 100;
    panel->now = [&] { return clock; };
    struct Player { bool playing = true, onAir = false, master = true; double position = 40, pitch = 0, bpm = 127.5; int track = 77; };
    const auto snapshot = [&](const Player& p) {
      panel->applySnapshot(json::Object{{"running", true}, {"joined", true}, {"address", "10.0.0.5"}, {"number", 5}, {"devices", json::Array{}},
        {"players", json::Array{json::Object{{"number", 2}, {"name", "CDJ"}, {"playing", p.playing}, {"playState", p.playing ? "playing" : "paused"}, {"onAir", p.onAir}, {"master", p.master}, {"trackId", p.track},
          {"pitch", p.pitch}, {"bpm", p.bpm}, {"position", p.position}, {"precise", true}, {"track", json::Object{{"title", "Strobe"}, {"artist", "deadmau5"}}}}}}});
    };
    const auto frame = [&](double seconds) { clock += seconds; state.transportFrame(clock); panel->follow().update(clock); };
    Player player;
    player.playing = false;
    snapshot(player);
    frame(0.016);
    QCOMPARE(state.project().find("bpm")->asNumber(), 127.5);
    // Map the track; the button takes the only player.
    panel->mapButton()->click();
    QCOMPARE(panel->triggers()->rowCount(), 1);
    QCOMPARE(panel->triggers()->item(0, 0)->text(), QStringLiteral("Strobe — deadmau5"));
    frame(0.016);
    QCOMPARE(state.activeClip(layerId), std::string());
    // It plays: the clip starts where the track is, and runs at its pitch.
    player.playing = true;
    player.pitch = 5;
    snapshot(player);
    frame(0.016);
    frame(0.016);
    frame(0.016);
    QCOMPARE(state.activeClip(layerId), clipId);
    const auto seconds = [&] { return state.clipPosition(layerId, clipId).value_or(-1) * 400; };
    QVERIFY2(std::abs(seconds() - 40) < 0.2, qPrintable(QString::number(seconds())));
    for (int i = 0; i < 50; ++i) frame(0.016);
    QVERIFY2(std::abs(seconds() - 40 - 0.848 * 1.05) < 0.06, qPrintable(QString::number(seconds())));
    // Paused: the picture stands where the track is.
    player.playing = false;
    player.position = 60;
    snapshot(player);
    for (int i = 0; i < 20; ++i) frame(0.016);
    QVERIFY2(std::abs(seconds() - 60) < 0.05, qPrintable(QString::number(seconds())));
    QCOMPARE(state.activeClip(layerId), clipId);
    // Another track: the clip stops with the one it belongs to.
    player.track = 78;
    panel->applySnapshot(json::parse(R"({"running":true,"players":[{"number":2,"playing":true,"trackId":78,"track":{"title":"Other","artist":""}}]})"));
    frame(0.016);
    QCOMPARE(state.activeClip(layerId), std::string());
    // With "on air" needed a playing track waits for its channel.
    panel->onAirBox()->setChecked(true);
    player = Player{};
    snapshot(player);
    frame(0.016);
    QCOMPARE(state.activeClip(layerId), std::string());
    player.onAir = true;
    snapshot(player);
    frame(0.016);
    frame(0.016);
    QCOMPARE(state.activeClip(layerId), clipId);
    panel->onAirBox()->setChecked(false);
    // The offset and the switches are edited in the table; the file keeps them.
    panel->triggers()->item(0, 4)->setText(QStringLiteral("1.5"));
    panel->triggers()->item(0, 3)->setCheckState(Qt::Unchecked);
    ProjectState opened;
    opened.load(state.serialized());
    const json::Value* rules = opened.project().find("trackTriggers");
    QVERIFY(rules && rules->isArray() && rules->asArray().size() == 1);
    QCOMPARE(rules->asArray()[0].find("offset")->asNumber(), 1.5);
    QVERIFY(!rules->asArray()[0].find("stopWithTrack")->asBool());
    // Without tempo follow the composition keeps its own; removing the trigger lets go.
    panel->tempoBox()->setChecked(false);
    state.setCompositionValue("bpm", 100);
    snapshot(player);
    frame(0.016);
    QCOMPARE(state.project().find("bpm")->asNumber(), 100.0);
    panel->tempoBox()->setChecked(true);
    panel->triggers()->setCurrentCell(0, 0);
    panel->findChild<QPushButton*>(QStringLiteral("prolinkTriggerRemove"))->click();
    QCOMPARE(panel->triggers()->rowCount(), 0);
    QCOMPARE(state.activeClip(layerId), clipId);  // plays on, by itself
    // The beat of the master sets the bar.
    panel->follow().beat(json::parse(R"({"player":2,"beatInBar":3,"bpm":100,"master":true})"), clock);
    state.transportFrame(clock);
    QVERIFY2(std::abs(std::fmod(state.beat(), 4) - 2) < 0.3, qPrintable(QString::number(state.beat())));
    panel->applySnapshot(json::parse(R"({"running":false})"));
  }

  // Shortcuts: a click chooses the target, every action runs, the options
  // change how one works, presets keep them all (features.spec.js, features-2.spec.js).
  void shortcutTargetsOptionsAndPresets() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    ShortcutsPanel* panel = window.shortcutsPanel();
    ClipGrid* grid = window.clipGrid();
    using Part = ClipGrid::Part;
    const std::string layerId = grid->layerAt(0), other = grid->layerAt(1);
    const auto key = [&](const char* code, bool down) { bool handled = false; for (const auto& action : state.handleKey(QLatin1String(code), false, false, false, down, false, &handled)) window.runAction(action.path, action.pressed); return handled; };
    const auto learn = [&](QWidget* widget, const QPoint& at, const char* code) {
      panel->source()->setCurrentIndex(panel->source()->findData(QStringLiteral("key")));
      panel->assignButton()->setChecked(true);
      QTest::mouseClick(widget, Qt::LeftButton, {}, at);
      QVERIFY(panel->capturing());
      QVERIFY(panel->capture(QLatin1String(code), false, false, false));
    };
    const auto target = [&](int row) { return str(state.project().find("shortcuts")->asArray()[static_cast<std::size_t>(row)].find("target")); };
    // A clip in the bank: clicked while learning it is chosen, not played.
    const std::string clipId = grid->clipAt(0, 2);
    state.stopLayer(layerId);
    learn(grid->viewport(), grid->slotRect(0, 2).center(), "KeyQ");
    QCOMPARE(target(0), QStringLiteral("action/clip/%1/trigger").arg(QString::fromStdString(clipId)));
    QCOMPARE(state.activeClip(layerId), std::string());
    QVERIFY(key("KeyQ", true));
    key("KeyQ", false);
    QCOMPARE(state.activeClip(layerId), clipId);
    QVERIFY(window.actionState("action/clip/" + clipId + "/trigger"));
    // A piano clip plays while the key is down.
    state.stopLayer(layerId);
    state.setClipValue(layerId, clipId, "triggerStyle", "piano");
    key("KeyQ", true);
    state.transportFrame(window.now());
    QCOMPARE(state.activeClip(layerId), clipId);
    key("KeyQ", false);
    state.transportFrame(window.now() + 0.1);
    QCOMPARE(state.activeClip(layerId), std::string());
    // A fader of the strip, then "the selected one" instead of this one.
    learn(grid->viewport(), grid->partRect(0, Part::Opacity).center(), "KeyW");
    QCOMPARE(target(1), QStringLiteral("layer/%1/opacity").arg(QString::fromStdString(layerId)));
    QCOMPARE(state.layer(layerId)->find("opacity")->asNumber(), 1.0);
    panel->table()->setCurrentCell(1, 0);
    const auto box = [&](const char* name) { return panel->findChild<QComboBox*>(QLatin1String(name)); };
    QVERIFY(!panel->options()->isHidden());
    box("shortcutTargetMode")->setCurrentIndex(1);
    box("shortcutOwnMode")->setCurrentIndex(box("shortcutOwnMode")->findData(QStringLiteral("toggle")));
    panel->findChild<QDoubleSpinBox*>(QStringLiteral("shortcutMin"))->setValue(0.25);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->layerNameRect(1).center());
    key("KeyW", true);
    QCOMPARE(state.layer(other)->find("opacity")->asNumber(), 0.25);
    QCOMPARE(state.layer(layerId)->find("opacity")->asNumber(), 1.0);
    // A parameter of an effect, by clicking its slider; the transport; a deck.
    QVERIFY(window.inspector()->effects()->add(QStringLiteral("threshold")));
    window.inspector()->showTab(Inspector::Layer);
    auto* slider = window.inspector()->effects()->params()->findChild<QSlider*>(QStringLiteral("param:threshold"));
    learn(slider, slider->rect().center(), "KeyE");
    QCOMPARE(target(2), QStringLiteral("effect/%1/threshold").arg(QString::fromStdString(window.inspector()->effects()->selectedEffect())));
    learn(window.transportBar()->pause(), window.transportBar()->pause()->rect().center(), "KeyR");
    QCOMPARE(target(3), QStringLiteral("composition/paused"));
    QVERIFY(!state.project().find("paused") || !state.project().find("paused")->asBool());
    learn(window.deckBar(), window.deckBar()->tabRect(1).center(), "KeyT");
    QVERIFY(target(4).startsWith(QStringLiteral("action/deck/")));
    const std::string deck = state.selectedDeckId();
    key("KeyT", true);
    QVERIFY(state.selectedDeckId() != deck);
    QVERIFY(window.actionState(target(4).toStdString()));
    state.selectDeck(deck);
    // The rest of the actions.
    for (const char* path : {"action/composition/next-column", "action/composition/previous-column", "action/composition/tap", "action/composition/resync", "action/composition/fade-a", "action/composition/fade-b"})
      QVERIFY2(panel->target()->findData(QLatin1String(path)) >= 0, path);
    window.runAction("action/composition/clear", true);
    window.runAction("action/composition/next-column", true);
    QCOMPARE(grid->activeColumn(), 0);
    window.runAction("action/composition/next-column", true);
    QCOMPARE(grid->activeColumn(), 1);
    window.runAction("action/composition/previous-column", true);
    QCOMPARE(grid->activeColumn(), 0);
    window.runAction("action/layer/" + layerId + "/next", true);
    QCOMPARE(state.activeClip(layerId), grid->clipAt(0, 1));
    window.runAction("action/layer/" + layerId + "/previous", true);
    QCOMPARE(state.activeClip(layerId), grid->clipAt(0, 0));
    // Presets, in every project.
    const std::string before = json::serialize(*state.project().find("shortcuts"));
    panel->askPresetName = [] { return QStringLiteral("Desk"); };
    panel->findChild<QPushButton*>(QStringLiteral("shortcutPresetSave"))->click();
    state.setShortcuts({});
    panel->refresh();
    QVERIFY(panel->options()->isHidden());
    panel->presetBox()->setCurrentIndex(panel->presetBox()->findData(QStringLiteral("Desk")));
    QCOMPARE(json::serialize(*state.project().find("shortcuts")), before);
    panel->findChild<QPushButton*>(QStringLiteral("shortcutPresetDelete"))->click();
    QVERIFY(panel->presets().isEmpty());
  }

  // DMX fixtures of the project, sent by the engine, and OSC feedback. Both
  // go to this computer only.
  void dmxAndOscOutput() {
    QUdpSocket lights, desk;
    QVERIFY(lights.bind(QHostAddress::LocalHost, 0) && desk.bind(QHostAddress::LocalHost, 0));
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    ProjectState& state = window.state();
    ControlOutputs* panel = window.controlOutputs();
    QVERIFY(!panel->dmxBox()->isChecked() && !panel->oscEnabled());
    QVERIFY(window.browser()->isAncestorOf(panel));
    state.setCompositionSize(64, 32);
    state.setCompositionValue("dmx", json::Object{{"host", "127.0.0.1"}, {"port", static_cast<int>(lights.localPort())}});
    panel->refresh();
    panel->addButton()->click();
    const auto fixture = [&] { return state.project().find("dmx")->find("fixtures")->asArray()[0]; };
    QCOMPARE(panel->fixtures()->count(), 1);
    QCOMPARE(fixture().find("rect")->find("width")->asNumber(), 64.0);
    const auto field = [&](const char* name) { return panel->findChild<QSpinBox*>(QStringLiteral("fixture:") + QLatin1String(name)); };
    field("columns")->setValue(2);
    field("startChannel")->setValue(4);
    field("universe")->setValue(7);
    panel->findChild<QComboBox*>(QStringLiteral("fixture:channels"))->setCurrentIndex(1);
    QCOMPARE(fixture().find("columns")->asNumber(), 2.0);
    QCOMPARE(str(fixture().find("channels")), QStringLiteral("grb"));
    ProjectState opened;
    opened.load(state.serialized());
    QCOMPARE(json::serialize(*opened.project().find("dmx")), json::serialize(*state.project().find("dmx")));
    // OSC: a shortcut's value goes back when it changes, and only then.
    state.setShortcuts(json::Array{json::Object{{"id", "s1"}, {"source", "osc"}, {"target", "composition/masterOpacity"}, {"mode", "value"}, {"input", json::Object{{"address", "/fader/1"}}}, {"feedback", true}, {"enabled", true}}});
    panel->oscPort()->setValue(desk.localPort());
    panel->oscBox()->setChecked(true);
    const auto heard = [&] { QByteArray out; while (desk.hasPendingDatagrams()) { out.resize(static_cast<qsizetype>(desk.pendingDatagramSize())); desk.readDatagram(out.data(), out.size()); } return out; };
    QByteArray packet;
    QTRY_VERIFY_WITH_TIMEOUT(desk.hasPendingDatagrams(), 3000);
    packet = heard();
    json::Value message = logic::parseOSC(reinterpret_cast<const std::uint8_t*>(packet.constData()), static_cast<std::size_t>(packet.size()));
    QCOMPARE(str(message.asArray()[0].find("address")), QStringLiteral("/fader/1"));
    QCOMPARE(message.asArray()[0].find("args")->asArray()[0].asNumber(), 1.0);
    QTest::qWait(200);
    QVERIFY(heard().isEmpty());
    state.setCompositionValue("masterOpacity", 0.5);
    QTRY_VERIFY_WITH_TIMEOUT(desk.hasPendingDatagrams(), 3000);
    packet = heard();
    message = logic::parseOSC(reinterpret_cast<const std::uint8_t*>(packet.constData()), static_cast<std::size_t>(packet.size()));
    QCOMPARE(message.asArray()[0].find("args")->asArray()[0].asNumber(), 0.5);
    if (const QString shots = qEnvironmentVariable("PRISM_UI_SHOTS"); !shots.isEmpty()) {
      window.browser()->showTab(BrowserPanel::Control);
      QTest::qWait(50);
      auto* controls = window.browser()->findChild<QScrollArea*>(QStringLiteral("controls"))->widget();
      window.shortcutsPanel()->refresh();
      window.shortcutsPanel()->table()->setCurrentCell(0, 0);
      QTest::qWait(50);
      controls->grab().save(QDir(shots).filePath(QStringLiteral("controls.png")));
    }
    panel->oscBox()->setChecked(false);
    // DMX without an engine explains; with one it arrives.
    panel->dmxBox()->setChecked(true);
    QVERIFY(!panel->dmxActive() && !panel->dmxBox()->isChecked());
    const QString binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    if (binary.isEmpty()) return;
    const std::string layerId = window.clipGrid()->layerAt(0);
    for (const json::Value* layer : state.layersTopDown()) state.stopLayer(str(layer->find("id")).toStdString());
    QString error;
    const std::string solid = state.placeSource(layerId, 0, "solid", &error);
    QVERIFY2(!solid.empty(), qPrintable(error));
    state.setClipValue(layerId, solid, "color", "#ff8000");
    state.setLayerValue(layerId, "blend", "normal");
    state.setCompositionValue("masterOpacity", 1);
    EngineConnection::Options options;
    options.binary = binary;
    options.adapter = qEnvironmentVariable("PRISM_ENGINE_ADAPTER", QStringLiteral("software"));
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    state.trigger(layerId, solid, window.now());
    panel->dmxBox()->setChecked(true);
    QVERIFY(panel->dmxActive());
    // Art-Net: universe at 14, data at 18; GRB twice from channel 4.
    QByteArray art;
    const auto orange = [&] {
      while (lights.hasPendingDatagrams()) { art.resize(static_cast<qsizetype>(lights.pendingDatagramSize())); lights.readDatagram(art.data(), art.size()); }
      const auto at = [&](int i) { return static_cast<int>(static_cast<std::uint8_t>(art[18 + 3 + i])); };
      return art.size() >= 18 + 9 && art.startsWith("Art-Net") && art[14] == 7 && std::abs(at(0) - 128) < 4 && at(1) > 250 && at(2) < 4 && at(4) > 250;
    };
    QTRY_VERIFY2_WITH_TIMEOUT(orange(), art.toHex(' ').constData(), 20000);
    panel->dmxBox()->setChecked(false);
    QTest::qWait(300);
    while (lights.hasPendingDatagrams()) { art.resize(static_cast<qsizetype>(lights.pendingDatagramSize())); lights.readDatagram(art.data(), art.size()); }
    QTest::qWait(1300);  // longer than its keep-alive
    QVERIFY(!lights.hasPendingDatagrams());
  }

  // The sound output is chosen in Preferences; one that is unplugged is kept.
  void outputDevicePreference() {
    Preferences preferences;
    QCOMPARE(preferences.outputDevice, QStringLiteral("default"));
    const json::Value outputs = json::Array{json::Object{{"id", "out-1"}, {"name", "Desk"}}};
    PreferencesDialog dialog(preferences, nullptr, {}, outputs);
    auto* box = dialog.findChild<QComboBox*>(QStringLiteral("outputDevice"));
    QVERIFY(box && box->count() == 2);
    box->setCurrentIndex(box->findText(QStringLiteral("Desk")));
    QCOMPARE(dialog.result().outputDevice, QStringLiteral("out-1"));
    PreferencesDialog later(dialog.result());
    QCOMPARE(later.result().outputDevice, QStringLiteral("out-1"));
  }

  // The slot menu puts generator sources into slots and removes clips, as patches.
  void slotMenuPlacesSourcesAndRemovesClips() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    ClipGrid* grid = window.clipGrid();
    const Cells cells = findCells(grid);
    QVERIFY(cells.row >= 0);
    const std::string layerId = grid->layerAt(cells.row);
    window.chooseSource = [] { return QStringLiteral("solid"); };
    window.state().takeOps();
    {
      std::unique_ptr<QMenu> menu(grid->cellMenu(cells.row, cells.emptyColumn));
      QCOMPARE(menu->findChild<QAction*>(QStringLiteral("addSource"))->text(), QStringLiteral("Add source…"));
      QVERIFY(!menu->findChild<QAction*>(QStringLiteral("removeClip"))->isEnabled());
      menu->findChild<QAction*>(QStringLiteral("addSource"))->trigger();
    }
    QCOMPARE(grid->clipName(cells.row, cells.emptyColumn), QStringLiteral("Solid Color"));
    const std::string clipId = grid->clipAt(cells.row, cells.emptyColumn);
    QVERIFY(!clipId.empty());
    auto ops = window.state().takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("path")), QStringLiteral("layers/%1/clips/%2/%3").arg(QString::fromStdString(layerId), QString::fromStdString(window.state().selectedDeckId())).arg(cells.emptyColumn));
    QCOMPARE(str(ops[0].find("value")->find("source")), QStringLiteral("solid"));
    QCOMPARE(str(ops[0].find("value")->find("kind")), QStringLiteral("source"));
    // It plays when clicked, and removing it stops the layer.
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, cellCenter(grid, cells.row, cells.emptyColumn));
    window.state().transportFrame(1.0);
    QCOMPARE(window.state().activeClip(layerId), clipId);
    {
      std::unique_ptr<QMenu> menu(grid->cellMenu(cells.row, cells.emptyColumn));
      QCOMPARE(menu->findChild<QAction*>(QStringLiteral("addSource"))->text(), QStringLiteral("Replace with source…"));
      menu->findChild<QAction*>(QStringLiteral("removeClip"))->trigger();
    }
    window.state().transportFrame(2.0);
    QCOMPARE(window.state().activeClip(layerId), std::string());
    QCOMPARE(grid->clipName(cells.row, cells.emptyColumn), QString());
    ops = window.state().takeOps();
    QVERIFY(ops.back().find("value")->isNull());
    // An unknown source is refused.
    QString error;
    QVERIFY(window.state().placeSource(layerId, cells.emptyColumn, "no-such-source", &error).empty());
    QVERIFY(!error.isEmpty());
  }

  // Clicking a clip selects it: the inspector's Clip section edits its name and its own effects.
  void clipSectionEditsTheSelectedClip() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    ClipGrid* grid = window.clipGrid();
    Inspector* inspector = window.inspector();
    QVERIFY(inspector->clipSection()->isHidden());
    const Cells cells = findCells(grid);
    const std::string layerId = grid->layerAt(cells.row), clipId = grid->clipAt(cells.row, cells.clipColumn);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, cellCenter(grid, cells.row, cells.clipColumn));
    QCOMPARE(window.state().selectedClipId, clipId);
    QVERIFY(!inspector->clipSection()->isHidden());
    QCOMPARE(inspector->clipName()->text(), grid->clipName(cells.row, cells.clipColumn));
    const QString clipPath = QString::fromStdString(window.state().clipPath(layerId, clipId));
    window.state().takeOps();
    // A clip effect goes under the clip, not the layer.
    inspector->clipEffects()->chooseEffect = [] { return QStringLiteral("threshold"); };
    inspector->clipEffects()->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
    QCOMPARE(inspector->clipEffects()->list()->count(), 1);
    QCOMPARE(inspector->effects()->list()->count(), 0);
    auto ops = window.state().takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("path")), clipPath + QStringLiteral("/effects"));
    QCOMPARE(window.state().clip(layerId, clipId)->find("effects")->asArray().size(), std::size_t(1));
    // Renaming: a patch on the clip, and the bank shows the new name.
    inspector->clipName()->setText(QStringLiteral("Big bars"));
    QMetaObject::invokeMethod(inspector->clipName(), "editingFinished");
    ops = window.state().takeOps();
    QCOMPARE(str(ops.back().find("path")), clipPath + QStringLiteral("/name"));
    QCOMPARE(grid->clipName(cells.row, cells.clipColumn), QStringLiteral("Big bars"));
    // An empty slot clears the selection; another deck too.
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, cellCenter(grid, cells.row, cells.emptyColumn));
    QVERIFY(window.state().selectedClipId.empty());
    QVERIFY(inspector->clipSection()->isHidden());
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, cellCenter(grid, cells.row, cells.clipColumn));
    QVERIFY(!inspector->clipSection()->isHidden());
    window.deckBar()->setCurrentIndex(1);
    QVERIFY(window.state().selectedClipId.empty());
    QVERIFY(inspector->clipSection()->isHidden());
  }

  // The files browser lists a folder's media and adds a file to the selected layer's first empty slot.
  void filesBrowserAddsMediaClips() {
    QTemporaryDir dir;
    QImage image(64, 36, QImage::Format_RGB32);
    image.fill(QColor(0x22, 0xaa, 0x44));
    QVERIFY(image.save(dir.filePath(QStringLiteral("green.png"))));
    QFile note(dir.filePath(QStringLiteral("notes.txt")));
    QVERIFY(note.open(QIODevice::WriteOnly));
    note.write("not media");
    note.close();
    QCOMPARE(FilesPanel::kindOf(QStringLiteral("a/b/clip.MOV")), QStringLiteral("video"));
    QCOMPARE(FilesPanel::kindOf(QStringLiteral("still.jpeg")), QStringLiteral("image"));
    QCOMPARE(FilesPanel::kindOf(QStringLiteral("notes.txt")), QString());

    MainWindow window;
    FilesPanel* files = window.filesPanel();
    files->setFolder(dir.path());
    auto listed = [&] {
      QStringList names;
      const QModelIndex root = files->view()->rootIndex();
      for (int row = 0; row < files->model()->rowCount(root); ++row) names << files->model()->fileName(files->model()->index(row, 0, root));
      return names;
    };
    QTRY_COMPARE(listed(), QStringList{QStringLiteral("green.png")});  // the text file is hidden
    const std::string layerId = window.state().selectedLayerId.toStdString();
    const int column = window.state().firstEmptySlot(layerId);
    QVERIFY(column >= 0);
    window.state().takeOps();
    window.addFile(dir.filePath(QStringLiteral("green.png")));
    const json::Value* clip = window.state().clipAt(*window.state().layer(layerId), column);
    QVERIFY(clip);
    QCOMPARE(str(clip->find("kind")), QStringLiteral("image"));
    QCOMPARE(str(clip->find("name")), QStringLiteral("green"));
    QCOMPARE(QDir::fromNativeSeparators(str(clip->find("path"))), dir.filePath(QStringLiteral("green.png")));
    const auto ops = window.state().takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("value")->find("kind")), QStringLiteral("image"));
    QCOMPARE(window.state().mediaClips().size(), std::size_t(1));
    QCOMPARE(window.state().firstEmptySlot(layerId), column + 1);
  }

  // Keyboard shortcuts: assigned in the Shortcuts panel, then driving parameters and actions as patches.
  void keyboardShortcutsDriveParametersAndActions() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ShortcutsPanel* panel = window.shortcutsPanel();
    // Keys arrive at the focus widget, as from the keyboard.
    auto target = [&] { QWidget* focus = QApplication::focusWidget(); return focus && focus->window() == &window ? focus : static_cast<QWidget*>(&window); };
    auto press = [&](Qt::Key key, Qt::KeyboardModifiers modifiers = {}) { QTest::keyPress(target(), key, modifiers); };
    auto release = [&](Qt::Key key, Qt::KeyboardModifiers modifiers = {}) { QTest::keyRelease(target(), key, modifiers); };
    auto click = [&](Qt::Key key, Qt::KeyboardModifiers modifiers = {}) { press(key, modifiers); release(key, modifiers); };
    auto assign = [&](const QString& path, const QString& mode, Qt::Key key, Qt::KeyboardModifiers modifiers = {}) {
      const int index = panel->target()->findData(path);
      QVERIFY2(index >= 0, qPrintable(path + QStringLiteral(" not in %1 targets, first %2").arg(panel->target()->count()).arg(panel->target()->itemData(0).toString())));
      panel->target()->setCurrentIndex(index);
      panel->mode()->setCurrentIndex(panel->mode()->findData(mode));
      panel->assignButton()->setChecked(true);
      click(key, modifiers);
      QVERIFY(!panel->capturing());
    };
    window.clipGrid()->setFocus();
    window.state().takeOps();
    // Blackout on B (toggle, the default for a switch).
    assign(QStringLiteral("composition/blackout"), QString(), Qt::Key_B);
    QCOMPARE(panel->table()->rowCount(), 1);
    QCOMPARE(panel->table()->item(0, 0)->text(), QStringLiteral("B"));
    QCOMPARE(panel->table()->item(0, 1)->text(), QStringLiteral("Composition › Blackout"));
    QCOMPARE(panel->table()->item(0, 2)->text(), QStringLiteral("toggle"));
    QCOMPARE(str(window.state().takeOps().back().find("path")), QStringLiteral("shortcuts"));
    click(Qt::Key_B);
    QVERIFY(window.state().project().find("blackout")->asBool());
    auto ops = window.state().takeOps();
    QCOMPARE(ops.size(), std::size_t(1));
    QCOMPARE(str(ops[0].find("path")), QStringLiteral("blackout"));
    click(Qt::Key_B);
    QVERIFY(!window.state().project().find("blackout")->asBool());
    // A held key: the layer's opacity is at max while down, min when up.
    const std::string layerId = window.state().selectedLayerId.toStdString();
    assign(QStringLiteral("layer/%1/opacity").arg(QString::fromStdString(layerId)), QStringLiteral("momentary"), Qt::Key_M);
    press(Qt::Key_M);
    QCOMPARE(window.state().layer(layerId)->find("opacity")->asNumber(), 1.0);
    release(Qt::Key_M);
    QCOMPARE(window.state().layer(layerId)->find("opacity")->asNumber(), 0.0);
    ops = window.state().takeOps();
    QCOMPARE(str(ops.back().find("path")), QStringLiteral("layers/%1/opacity").arg(QString::fromStdString(layerId)));
    QCOMPARE(window.inspector()->opacity()->value(), 0);  // the inspector follows
    // Shift+C triggers column 2; a plain C does nothing.
    assign(QStringLiteral("action/column/1"), QString(), Qt::Key_C, Qt::ShiftModifier);
    QCOMPARE(panel->table()->item(2, 0)->text(), QStringLiteral("Shift+C"));
    for (const json::Value* layer : window.state().layersTopDown()) window.state().stopLayer(str(layer->find("id")).toStdString());
    click(Qt::Key_C);
    window.state().transportFrame(1.0);
    for (const json::Value* layer : window.state().layersTopDown()) QCOMPARE(window.state().activeClip(str(layer->find("id")).toStdString()), std::string());
    click(Qt::Key_C, Qt::ShiftModifier);
    window.state().transportFrame(2.0);
    for (const json::Value* layer : window.state().layersTopDown()) {
      const json::Value* clip = window.state().clipAt(*layer, 1);
      if (clip) QCOMPARE(window.state().activeClip(str(layer->find("id")).toStdString()), clip->find("id")->asString());
    }
    // Typing into a text field is not a shortcut.
    window.inspector()->name()->setFocus();
    click(Qt::Key_B);
    QVERIFY(!window.state().project().find("blackout")->asBool());
    // Escape cancels assigning; the list is unchanged.
    window.clipGrid()->setFocus();
    panel->assignButton()->setChecked(true);
    click(Qt::Key_Escape);
    QVERIFY(!panel->capturing());
    QCOMPARE(panel->table()->rowCount(), 3);
  }

  // Sound: volume, pan and audio effects of a layer, its clip and the
  // composition go out as patches; audio effects have no opacity or blend,
  // and their parameters animate.
  void audioControlsAndEffects() {
    MainWindow window;
    window.show();
    Inspector* inspector = window.inspector();
    ProjectState& state = window.state();
    QTest::mouseClick(window.clipGrid()->viewport(), Qt::LeftButton, {}, window.clipGrid()->layerNameRect(0).center());
    const std::string layerId = state.selectedLayerId.toStdString(), layer = ProjectState::layerPath(layerId);
    const auto last = [&] { const auto ops = state.takeOps(); return ops.empty() ? json::Value() : ops.back(); };
    state.takeOps();
    inspector->layerAudio()->volume()->setValue(500);
    json::Value op = last();
    QCOMPARE(str(op.find("path")), QString::fromStdString(layer + "/volume"));
    QCOMPARE(op.find("value")->asNumber(), 0.5);
    inspector->layerAudio()->pan()->setValue(-50);
    QCOMPARE(last().find("value")->asNumber(), -0.5);
    inspector->compositionAudio()->volume()->setValue(2000);
    op = last();
    QCOMPARE(str(op.find("path")), QStringLiteral("masterVolume"));
    QCOMPARE(op.find("value")->asNumber(), 2.0);
    // Selecting another layer and back shows the stored values and sends nothing.
    const std::string other = window.clipGrid()->layerAt(0) == layerId ? window.clipGrid()->layerAt(1) : window.clipGrid()->layerAt(0);
    const auto select = [&](const std::string& id) {
      const int row = window.clipGrid()->layerAt(0) == id ? 0 : 1;
      QTest::mouseClick(window.clipGrid()->viewport(), Qt::LeftButton, {}, window.clipGrid()->layerNameRect(row).center());
    };
    select(other);
    QCOMPARE(inspector->layerAudio()->volume()->value(), 1000);
    select(layerId);
    QCOMPARE(inspector->layerAudio()->volume()->value(), 500);
    QCOMPARE(inspector->layerAudio()->pan()->value(), -50);
    QVERIFY(state.takeOps().empty());
    // The audio effect browser lists the 19 audio effects, without ISF import.
    EffectBrowser browser(nullptr, logic::Registry::Kind::AudioEffect);
    QCOMPARE(browser.visibleEffects(), 19);
    QVERIFY(browser.findChild<QPushButton*>(QStringLiteral("importIsf"))->isHidden() && browser.findChild<QPushButton*>(QStringLiteral("isfOnline"))->isHidden());
    // Adding one to the layer and one to the composition.
    for (EffectStack* stack : {inspector->layerAudio()->effects(), inspector->compositionAudio()->effects()}) {
      const std::string owner = stack == inspector->layerAudio()->effects() ? layer : "";
      stack->chooseEffect = [] { return QStringLiteral("delay"); };
      stack->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
      op = last();
      QCOMPARE(str(op.find("path")), QString::fromStdString(ProjectState::under(owner, "audioEffects")));
      QCOMPARE(str(op.find("value")->find("type")), QStringLiteral("delay"));
      QVERIFY(!op.find("value")->find("opacity"));
      QCOMPARE(stack->list()->count(), 1);
      QVERIFY(!stack->params()->findChild<QSlider*>(QStringLiteral("effectOpacity")));
      const std::string path = ProjectState::under(owner, "audioEffects/") + stack->selectedEffect();
      auto* sync = stack->params()->findChild<QCheckBox*>(QStringLiteral("param:sync"));
      QVERIFY(sync);
      sync->setChecked(true);
      op = last();
      QCOMPARE(str(op.find("path")), QString::fromStdString(path + "/params/sync"));
      QVERIFY(op.find("value")->asBool());
      // An animated parameter travels at its own path.
      const json::Value mode("timeline");
      const json::Value param = json::Object{{"key", "feedback"}, {"type", "float"}, {"min", 0}, {"max", 0.95}};
      state.setAnimation(path, "feedback", logic::createAnimation(&mode, &param));
      const json::Value body = state.transportFrame(30);
      QVERIFY(body.find("params")->find(path + "/params/feedback"));
      state.takeOps();
      stack->list()->item(0)->setCheckState(Qt::Unchecked);
      op = last();
      QCOMPARE(str(op.find("path")), QString::fromStdString(path + "/enabled"));
      stack->findChild<QPushButton*>(QStringLiteral("effectRemove"))->click();
      QCOMPARE(str(last().find("path")), QString::fromStdString(path));
      QCOMPARE(stack->list()->count(), 0);
    }
    // PRISM_UI_AUDIO_SCREENSHOT=<file.png>: the whole inspector, for review.
    if (const QString shot = qEnvironmentVariable("PRISM_UI_AUDIO_SCREENSHOT"); !shot.isEmpty()) {
      inspector->layerAudio()->effects()->chooseEffect = [] { return QStringLiteral("delay"); };
      inspector->layerAudio()->effects()->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
      QTest::qWait(100);
      QVERIFY(inspector->grab().save(shot));
    }
    // The composition's video effects, new here too.
    EffectStack* video = inspector->compositionEffects();
    video->chooseEffect = [] { return QStringLiteral("colorize"); };
    video->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
    op = last();
    QCOMPARE(str(op.find("path")), QStringLiteral("effects"));
    QCOMPARE(op.find("value")->find("opacity")->asNumber(), 1.0);
  }

  // Display outputs through a live engine (its windows stay hidden here): the
  // editor offers the engine's displays, "Outputs on" opens the window, edits
  // reach it through the project, and closing it is reported.
  void liveDisplayOutput() {
    const QString binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    if (binary.isEmpty() || !QFileInfo::exists(binary)) QSKIP("PRISM_ENGINE_PATH is not set");
    MainWindow window;
    window.show();
    EngineConnection::Options options;
    options.binary = binary;
    options.adapter = QStringLiteral("software");
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QString error;
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    const json::Value listed = window.engine().requestSync(protocol::Command::DisplaysQuery, json::Object{}, &error);
    QVERIFY(error.isEmpty() && listed.find("displays"));
    if (listed.find("displays")->asArray().empty()) QSKIP("no displays here");
    QTRY_COMPARE(window.displays().size(), listed.find("displays")->asArray().size());
    window.showOutputEditor();
    OutputEditor* editor = window.outputEditor();
    editor->select(0, QStringLiteral("screen"), -1);
    // The device list has every display, named with its size.
    const QString id = str(window.displays()[0].find("id"));
    // The device selector on the panel now showing (a rebuilt one replaces it).
    const auto selector = [&]() -> QComboBox* {
      QTest::qWait(50);
      for (QComboBox* box : editor->properties()->findChildren<QComboBox*>()) if (box->isVisible() && box->findData(QStringLiteral("virtual")) >= 0) return box;
      return nullptr;
    };
    QComboBox* device = selector();
    QVERIFY(device && device->findData(QStringLiteral("display:") + id) >= 0);
    device->setCurrentIndex(device->findData(QStringLiteral("display:") + id));
    emit device->activated(device->currentIndex());
    const json::Value* chosen = editor->config().find("screens")->asArray()[0].find("device");
    QCOMPARE(str(chosen->find("type")), QStringLiteral("display"));
    QCOMPARE(str(chosen->find("displayId")), id);
    QCOMPARE(chosen->find("width")->asNumber(), window.displays()[0].find("width")->asNumber());
    QSignalSpy events(&window.engine(), &EngineConnection::event);
    editor->outputsOn()->setChecked(true);
    QTest::qWait(500);
    QVERIFY2(window.toasts()->visibleMessages().isEmpty(), qPrintable(window.toasts()->visibleMessages().join(QLatin1Char('|'))));
    // The Output Transformation stage shows what the screen maps.
    editor->setTab(QStringLiteral("output"));
    QTRY_VERIFY_WITH_TIMEOUT(editor->screenPreview(), 10000);
    QVERIFY(editor->screenPreview()->width() > 100);
    // A second, virtual screen can be a slice's source.
    editor->addScreen();
    const QString virtualId = editor->screenId(1);
    QVERIFY(!editor->screenPreview());
    editor->select(0, QStringLiteral("slice"), 0);
    auto* source = [&]() -> QComboBox* { QTest::qWait(50); for (QComboBox* box : editor->properties()->findChildren<QComboBox*>(QStringLiteral("sliceSource"))) if (box->isVisible()) return box; return nullptr; }();
    QVERIFY(source && source->findData(QStringLiteral("screen:") + virtualId) >= 0);
    source->setCurrentIndex(source->findData(QStringLiteral("screen:") + virtualId));
    emit source->activated(source->currentIndex());
    QCOMPARE(str(editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("input")->find("source")), QStringLiteral("screen:") + virtualId);
    QTRY_VERIFY_WITH_TIMEOUT(editor->screenPreview(), 10000);
    editor->select(0, QStringLiteral("screen"), -1);
    // A display that goes away leaves the list.
    json::Array fewer;
    window.outputEditor()->setDisplays(fewer);
    device = selector();
    QVERIFY(device && device->findData(QStringLiteral("display:") + id) < 0);
    emit window.engine().event(static_cast<int>(protocol::Event::OutputClosed), json::Object{{"screenId", "x"}, {"reason", "user"}});
    QCOMPARE(window.toasts()->visibleMessages().size(), 1);
    editor->outputsOn()->setChecked(false);
  }

  // Meters and spectra from the status block; damaged blocks give nothing.
  void statusBlockLevels() {
    std::vector<std::uint8_t> block(status::kBlockSize, 0);
    const auto put = [&](std::size_t at, auto value) { std::memcpy(block.data() + at, &value, sizeof value); };
    const std::string tail = R"({"meters":["","layer-1"],"spectra":["layer|layer-1"]})";
    put(status::offset::magic, status::kMagic);
    put(status::offset::meters, std::uint32_t{2});
    put(status::offset::spectra, std::uint32_t{1});
    put(status::offset::tailOffset, static_cast<std::uint32_t>(status::spectrumAt(2, 1)));
    put(status::offset::tailLength, static_cast<std::uint32_t>(tail.size()));
    put(status::meterAt(1) + 4, 0.5f);
    put(status::meterAt(1) + 8, 0.25f);
    put(status::spectrumAt(2, 0) + 63 * 4, 0.75f);
    std::memcpy(block.data() + status::spectrumAt(2, 1), tail.data(), tail.size());
    const auto levels = EngineStatus::parse(block.data());
    QVERIFY(levels && levels->meters.size() == 2);
    QCOMPARE(levels->meters.at("layer-1").peak[1], 0.5f);
    QCOMPARE(levels->meters.at("layer-1").rms[0], 0.25f);
    QCOMPARE(levels->spectra.bands.at("layer|layer-1").size(), std::size_t(64));
    QCOMPARE(levels->spectra.bands.at("layer|layer-1")[63], 0.75);
    put(status::offset::spectra, std::uint32_t{9});  // more than the block holds before its tail
    QVERIFY(!EngineStatus::parse(block.data()));
    put(status::offset::spectra, std::uint32_t{1});
    put(status::offset::tailLength, std::uint32_t{status::kBlockSize});
    QVERIFY(!EngineStatus::parse(block.data()));
    put(status::offset::tailLength, std::uint32_t{5});  // cut JSON
    QVERIFY(!EngineStatus::parse(block.data()));
    // The meter: peaks show at once and fall slowly.
    LevelMeter meter;
    const float loud[2] = {1, 0.1f}, silence[2] = {0, 0};
    meter.setLevels(loud, loud);
    QVERIFY(std::abs(meter.peakDb(0)) < 0.01 && std::abs(meter.peakDb(1) + 20) < 0.01);
    QTest::qWait(100);
    meter.setLevels(silence, silence);
    QVERIFY2(meter.peakDb(0) < -1 && meter.peakDb(0) > -30, qPrintable(QString::number(meter.peakDb(0))));
    meter.clear();
    QCOMPARE(meter.peakDb(0), -60.0);
  }

  // A sound file through a live engine and the output device, the master at 0
  // so nothing is heard: the clip takes the file's length, the layer's meter
  // moves, and Audio Analysis of the layer drives its opacity.
  void liveSoundMovesMetersAndAnimations() {
    const QString binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    if (binary.isEmpty() || !QFileInfo::exists(binary)) QSKIP("PRISM_ENGINE_PATH is not set");
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("hum.wav"));
    {
      // Three seconds of a 100 Hz sine, 16-bit mono.
      const quint32 rate = 48000, samples = rate * 3;
      QByteArray wav;
      QDataStream out(&wav, QIODevice::WriteOnly);
      out.setByteOrder(QDataStream::LittleEndian);
      out.writeRawData("RIFF", 4); out << quint32(36 + samples * 2); out.writeRawData("WAVEfmt ", 8);
      out << quint32(16) << quint16(1) << quint16(1) << rate << quint32(rate * 2) << quint16(2) << quint16(16);
      out.writeRawData("data", 4); out << quint32(samples * 2);
      for (quint32 i = 0; i < samples; ++i) out << qint16(16000 * std::sin(2 * 3.14159265358979 * 100 * i / rate));
      QFile save(file);
      QVERIFY(save.open(QIODevice::WriteOnly) && save.write(wav) == wav.size());
    }
    QCOMPARE(FilesPanel::kindOf(file), QStringLiteral("audio"));
    MainWindow window;
    window.show();
    EngineConnection::Options options;
    options.binary = binary;
    options.adapter = QStringLiteral("software");
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QString error;
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    ProjectState& state = window.state();
    state.setOwnerValue("", "masterVolume", 0);
    const std::string layerId = state.selectedLayerId.toStdString(), owner = ProjectState::layerPath(layerId);
    const int column = state.firstEmptySlot(layerId);
    window.addFile(file);
    const json::Value* clip = state.clipAt(*state.layer(layerId), column);
    QVERIFY(clip);
    const std::string clipId = str(clip->find("id")).toStdString();
    const auto duration = [&] { return state.clipAt(*state.layer(layerId), column)->find("duration")->asNumber(); };
    for (int i = 0; i < 100 && std::abs(duration() - 3) > 0.01; ++i) {
      for (const QString& message : window.toasts()->visibleMessages()) if (message.contains(QStringLiteral("built without"))) QSKIP("engine built without FFmpeg");
      QTest::qWait(50);
    }
    QVERIFY2(std::abs(duration() - 3) < 0.01, qPrintable(QString::number(duration())));
    QTRY_COMPARE_WITH_TIMEOUT(window.clipGrid()->waveform(QString::fromStdString(clipId)).size(), 256, 10000);
    {
      // The same sound paired with a generator: its length, its waveform, and off again.
      const std::string first = window.clipGrid()->clipAt(0, 0);
      const auto own = [&] { return state.clip(layerId, first); };
      const double length = own()->find("duration")->asNumber();
      QTest::mouseClick(window.clipGrid()->viewport(), Qt::LeftButton, {}, window.clipGrid()->partRect(0, ClipGrid::Part::SlotName, 0).center());
      window.chooseFiles = [&](const QString&, const QString&, bool) { return QStringList{file}; };
      window.inspector()->clipProperties()->findChild<QPushButton*>(QStringLiteral("pairSound"))->click();
      QTRY_VERIFY_WITH_TIMEOUT(own()->find("audio")->isObject(), 10000);
      QVERIFY(std::abs(own()->find("duration")->asNumber() - 3) < 0.01 && own()->find("useAudio")->asBool());
      QCOMPARE(window.inspector()->clipProperties()->findChild<QLabel*>(QStringLiteral("pairedSound"))->text(), QStringLiteral("hum.wav"));
      QTRY_COMPARE_WITH_TIMEOUT(window.clipGrid()->waveform(QString::fromStdString(first)).size(), 256, 10000);
      window.inspector()->clipProperties()->findChild<QPushButton*>(QStringLiteral("unpairSound"))->click();
      QVERIFY(own()->find("audio")->isNull() && !own()->find("useAudio")->asBool());
      QCOMPARE(own()->find("duration")->asNumber(), length);
    }
    QVERIFY(static_cast<unsigned char>(window.clipGrid()->waveform(QString::fromStdString(clipId))[100]) > 240);
    QString audio;
    window.engine().requestSync(protocol::Command::AudioConfig, json::Object{{"outputDevice", "default"}}, &audio);
    if (!audio.isEmpty()) QSKIP(qPrintable(QStringLiteral("no audio output here: ") + audio));
    const auto off = qScopeGuard([&] { window.engine().requestSync(protocol::Command::AudioConfig, json::Object{{"outputDevice", json::Value()}}, &audio); });
    const json::Value fft("fft");
    const json::Value param = json::Object{{"key", "opacity"}, {"type", "float"}, {"min", 0}, {"max", 1}};
    json::Object animation = logic::createAnimation(&fft, &param).asObject();
    animation["fft"] = json::Object{{"source", "layer"}, {"lo", 0}, {"hi", 0.3}, {"gain", 2}, {"fall", 0.5}, {"response", "up"}};
    state.setAnimation(owner, "opacity", animation);
    const auto opacity = [&] { const json::Value* v = state.animatedParams().find(owner + "/opacity"); return v && v->isNumber() ? v->asNumber() : -1; };
    QTest::qWait(300);  // the master glides to 0 once the device runs: before any sound
    state.trigger(layerId, clipId, 0);
    QTRY_VERIFY_WITH_TIMEOUT(window.inspector()->layerAudio()->meter()->peakDb(0) > -12, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(opacity() > 0.3, 10000);
    QCOMPARE(window.masterMeter()->peakDb(0), -60.0);  // the master is down
    // PRISM_UI_METER_SCREENSHOT=<file.png>: the inspector with a moving meter, for review.
    if (const QString shot = qEnvironmentVariable("PRISM_UI_METER_SCREENSHOT"); !shot.isEmpty()) QVERIFY(window.grab().save(shot));
    // Silence again: the spectrum and the opacity fall.
    state.setOwnerValue(owner, "volume", 0);
    QTRY_VERIFY_WITH_TIMEOUT(opacity() >= 0 && opacity() < 0.02, 10000);
  }

  // The animation editor covers the strip's modes and fields: Clip Position
  // only for clip parameters, FFT sources by panel, an envelope edited with
  // the mouse, and sections shown per mode; an envelope then shapes the values.
  void animationEditorModesAndEnvelope() {
    const json::Value param = json::Object{{"key", "opacity"}, {"label", "Opacity"}, {"type", "float"}, {"min", 0}, {"max", 1}, {"default", 1}};
    {
      AnimationEditor layer(param, nullptr, nullptr, QStringLiteral("layer"));
      QCOMPARE(layer.mode()->findData(QStringLiteral("clip")), -1);
      QVERIFY(layer.fftSource()->findData(QStringLiteral("layer")) >= 0);
      QCOMPARE(layer.fftSource()->findData(QStringLiteral("clip")), -1);
      AnimationEditor clip(param, nullptr, nullptr, AnimationEditor::panelFor("layers/l/clips/d/c"));
      QVERIFY(clip.mode()->findData(QStringLiteral("clip")) >= 0);
      QVERIFY(clip.fftSource()->findData(QStringLiteral("clip")) >= 0);
      QCOMPARE(AnimationEditor::panelFor(""), QStringLiteral("composition"));
      QCOMPARE(AnimationEditor::panelFor("groups/g"), QStringLiteral("group"));
    }
    AnimationEditor editor(param, nullptr);
    editor.resize(420, 640);
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    // Sections per mode.
    editor.mode()->setCurrentIndex(editor.mode()->findData(QStringLiteral("fft")));
    QVERIFY(editor.fftGain()->isVisible() && !editor.inPoint()->isVisible() && !editor.shape()->isEnabled());
    editor.fftResponse()->setCurrentIndex(editor.fftResponse()->findData(QStringLiteral("speed+")));
    QVERIFY(editor.shape()->isEnabled());
    editor.mode()->setCurrentIndex(editor.mode()->findData(QStringLiteral("dashboard")));
    QVERIFY(editor.dial()->isVisible() && !editor.preview()->isVisible());
    editor.mode()->setCurrentIndex(editor.mode()->findData(QStringLiteral("bpm")));
    QVERIFY(editor.bpmSpeed()->isVisible() && !editor.speed()->isVisible());
    editor.mode()->setCurrentIndex(editor.mode()->findData(QStringLiteral("timeline")));
    QVERIFY(editor.speed()->isVisible() && !editor.envelope()->isVisible());
    // The envelope: a click adds a point, a drag stays between neighbours, a right click removes.
    editor.shape()->setCurrentIndex(editor.shape()->findData(QStringLiteral("envelope")));
    EnvelopeEditor* envelope = editor.envelope();
    QVERIFY(envelope->isVisible());
    QCOMPARE(envelope->points().size(), std::size_t(2));
    const auto at = [&](double x, double y) { return QPoint(2 + qRound(x * (envelope->width() - 4)), 2 + qRound((1 - y) * (envelope->height() - 4))); };
    QTest::mouseClick(envelope, Qt::LeftButton, {}, at(0.5, 1.0));
    QCOMPARE(envelope->points().size(), std::size_t(3));
    QVERIFY(std::abs(envelope->points()[1].first - 0.5) < 0.02 && envelope->points()[1].second > 0.98);
    QTest::mousePress(envelope, Qt::LeftButton, {}, at(0.5, 1.0));
    QMouseEvent move(QEvent::MouseMove, at(1.2, 0.5), envelope->mapToGlobal(at(1.2, 0.5)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(envelope, &move);
    QTest::mouseRelease(envelope, Qt::LeftButton, {}, at(1.0, 0.5));
    QCOMPARE(envelope->points()[1].first, 1.0);  // up to the last point, not past it
    QVERIFY(std::abs(envelope->points()[1].second - 0.5) < 0.02);
    QTest::mouseClick(envelope, Qt::RightButton, {}, at(1.0, 0.5));
    QCOMPARE(envelope->points().size(), std::size_t(2));
    QTest::mouseClick(envelope, Qt::RightButton, {}, at(0, 0));
    QCOMPARE(envelope->points().size(), std::size_t(2));  // never below two
    envelope->setPoints({{0, 0}, {0.5, 1}, {1, 0}});
    // PRISM_UI_EDITOR_SCREENSHOT=<file.png>: a picture of the editor, for review.
    if (const QString shot = qEnvironmentVariable("PRISM_UI_EDITOR_SCREENSHOT"); !shot.isEmpty()) QVERIFY(editor.grab().save(shot));
    editor.inPoint()->setValue(0.25);
    editor.outPoint()->setValue(0.2);  // pushes the in point below it
    QVERIFY(editor.inPoint()->value() < 0.2);
    editor.outPoint()->setValue(1);
    editor.inPoint()->setValue(0);
    editor.direction()->setCurrentIndex(editor.direction()->findData(-1));
    editor.phase()->setValue(0.25);
    editor.length()->setValue(2);
    const json::Value result = editor.animation();
    QCOMPARE(str(result.find("shape")), QStringLiteral("envelope"));
    QCOMPARE(result.find("points")->asArray().size(), std::size_t(3));
    QCOMPARE(result.find("direction")->asNumber(), -1.0);
    QCOMPARE(result.find("phase")->asNumber(), 0.25);
    QCOMPARE(result.find("duration")->asNumber(), 2.0);
    // Reopened, the fields come back.
    AnimationEditor again(param, &result);
    QCOMPARE(again.envelope()->points().size(), std::size_t(3));
    QCOMPARE(again.direction()->currentData().toInt(), -1);
    QCOMPARE(again.phase()->value(), 0.25);
    // The envelope shapes the values: a 0 -> 1 -> 0 tent over two seconds, forwards.
    MainWindow window;
    const std::string layerId = window.state().selectedLayerId.toStdString();
    json::Object tent = result.asObject();
    tent["direction"] = 1;
    tent["phase"] = 0;
    tent["loop"] = "loop";
    window.state().setAnimation(ProjectState::layerPath(layerId), "opacity", tent);
    const QString path = QStringLiteral("layers/%1/opacity").arg(QString::fromStdString(layerId));
    double low = 1, high = 0;
    for (int frame = 0; frame <= 20; ++frame) {
      const json::Value body = window.state().transportFrame(20 + frame * 0.1);
      const json::Value* value = body.find("params")->find(path.toStdString());
      QVERIFY(value && value->isNumber());
      low = std::min(low, value->asNumber());
      high = std::max(high, value->asNumber());
    }
    QVERIFY2(low < 0.15 && high > 0.85, qPrintable(QStringLiteral("%1 %2").arg(low).arg(high)));
  }

  // The crossfader's A and B buttons in each behaviour, clip label colours,
  // and clips that follow SMPTE timecode.
  void crossfaderButtonsLabelsAndTimecode() {
    MainWindow window;
    window.show();
    ProjectState& state = window.state();
    const auto fader = [&] { return state.project().find("crossfader")->asNumber(); };
    const auto behave = [&](const char* value) { state.setOwnerValue("", "crossfaderBehaviour", value); };
    auto* a = window.inspector()->compositionProperties()->findChild<QPushButton*>(QStringLiteral("crossfader:A"));
    auto* b = window.inspector()->compositionProperties()->findChild<QPushButton*>(QStringLiteral("crossfader:B"));
    QVERIFY(a && b);
    state.setOwnerValue("", "crossfader", 0.5);
    behave("jump");
    QTest::mouseClick(b, Qt::LeftButton);
    QCOMPARE(fader(), 1.0);
    QTest::mouseClick(a, Qt::LeftButton);
    QCOMPARE(fader(), 0.0);
    state.setOwnerValue("", "crossfader", 0.3);
    behave("jump-return");
    QTest::mouseClick(b, Qt::LeftButton);
    QCOMPARE(fader(), 1.0);
    QTest::mouseClick(b, Qt::LeftButton);
    QCOMPARE(fader(), 0.3);
    behave("cut");
    QTest::mousePress(a, Qt::LeftButton);
    QCOMPARE(fader(), 0.0);
    QTest::mouseRelease(a, Qt::LeftButton);
    QCOMPARE(fader(), 0.3);
    // A fade takes four beats: 0.8 s at 300 BPM; one undo step.
    behave("fade");
    state.setOwnerValue("", "bpm", 300);
    state.commitHistory();
    QTest::mouseClick(b, Qt::LeftButton);
    QTest::qWait(200);
    QVERIFY2(fader() > 0.32 && fader() < 0.95, qPrintable(QString::number(fader())));
    QTRY_COMPARE_WITH_TIMEOUT(fader(), 1.0, 3000);
    state.commitHistory();
    state.undo();
    QCOMPARE(fader(), 0.3);

    // A label colour tints the clip in the bank.
    const std::string layerId = state.selectedLayerId.toStdString();
    const std::string clipId = state.clipAt(*state.layer(layerId), 3)->find("id")->asString();
    const QColor plain = window.clipGrid()->slotColor(0, 3);
    state.setClipValue(layerId, clipId, "labelColor", "#ff0000");
    QVERIFY(window.clipGrid()->slotColor(0, 3).red() > plain.red() + 60);
    state.setClipValue(layerId, clipId, "labelColor", json::Value());
    QCOMPARE(window.clipGrid()->slotColor(0, 3), plain);

    // SMPTE: the offset is written as timecode; a playing clip goes where the code is.
    state.selectedClipId = clipId;
    window.inspector()->refreshClip();
    PropertyPanel* clip = window.inspector()->clipProperties();
    auto* mode = clip->findChild<QComboBox*>(QStringLiteral("clipTransport"));
    mode->setCurrentIndex(mode->findData(QStringLiteral("smpte")));
    emit mode->activated(mode->currentIndex());
    QTest::qWait(20);
    auto* offset = clip->findChild<QLineEdit*>(QStringLiteral("smpteOffset"));
    QVERIFY(offset);
    QCOMPARE(offset->text(), QStringLiteral("00:00:00:00"));
    offset->setText(QStringLiteral("01:00:00:00"));
    emit offset->editingFinished();
    const json::Value* stored = state.clip(layerId, clipId);
    QCOMPARE(stored->find("smpteOffset")->asNumber(), 3600.0);
    QSignalSpy problems(clip, &PropertyPanel::problem);
    offset->setText(QStringLiteral("soon"));
    emit offset->editingFinished();
    QCOMPARE(problems.count(), 1);
    state.setClipValue(layerId, clipId, "duration", 10);
    state.trigger(layerId, clipId, 5);
    state.transportFrame(5);
    state.followTimecode(3604);
    QCOMPARE(*state.clipPosition(layerId, clipId), 0.4);
    state.followTimecode(3604.02);  // within a frame: left to run
    QCOMPARE(*state.clipPosition(layerId, clipId), 0.4);
    state.setClipValue(layerId, clipId, "smpteEnd", "loop");
    state.followTimecode(3613);
    QVERIFY(std::abs(*state.clipPosition(layerId, clipId) - 0.3) < 1e-6);

    // The inputs are listed in Preferences, and one that is not there is kept.
    Preferences preferences;
    preferences.externalInput = QStringLiteral("gone");
    PreferencesDialog dialog(preferences, nullptr, json::Array{json::Object{{"id", "mic-1"}, {"name", "Desk"}}});
    auto* input = dialog.findChild<QComboBox*>(QStringLiteral("externalInput"));
    QVERIFY(input && input->findText(QStringLiteral("Desk")) >= 0);
    QCOMPARE(dialog.result().externalInput, QStringLiteral("gone"));
    input->setCurrentIndex(input->findText(QStringLiteral("Desk")));
    QCOMPARE(dialog.result().externalInput, QStringLiteral("mic-1"));
    QVERIFY(dialog.result().timecodeInput.isEmpty());  // nothing is opened unless chosen
  }

  // Undo and redo, the unsaved mark, saving, and the recovery copy.
  void undoSaveAndRecovery() {
    QTemporaryDir dir;
    MainWindow window;
    window.show();
    ProjectState& state = window.state();
    const std::string layerId = state.selectedLayerId.toStdString();
    const auto opacity = [&] { return state.layer(layerId)->find("opacity")->asNumber(); };
    QVERIFY(!state.canUndo() && !state.dirty() && !window.isWindowModified());
    // Playing something is not an edit.
    state.trigger(layerId, state.clipAt(*state.layer(layerId), 1)->find("id")->asString(), 1);
    state.transportFrame(1);
    QVERIFY(!state.canUndo() && !state.dirty());
    const std::string playing = state.activeClip(layerId);
    // A drag is one step.
    for (const double value : {0.9, 0.7, 0.5}) state.setLayerValue(layerId, "opacity", value);
    QVERIFY(state.dirty() && window.isWindowModified() && state.canUndo());
    state.commitHistory();
    state.setLayerValue(layerId, "opacity", 0.2);
    state.undo();  // also what has not settled yet
    QCOMPARE(opacity(), 0.5);
    state.undo();
    QCOMPARE(opacity(), 1.0);
    QVERIFY(!state.canUndo() && state.canRedo());
    QCOMPARE(state.activeClip(layerId), playing);  // playback goes on
    state.redo();
    QCOMPARE(opacity(), 0.5);
    // Structural edits are steps of their own; a new edit ends redoing.
    const std::size_t layers = state.layersTopDown().size();
    QVERIFY(state.addLayer(0).isEmpty());
    QVERIFY(state.removeLayer(layerId).isEmpty());
    state.undo();
    QVERIFY(state.layer(layerId));
    QCOMPARE(state.layersTopDown().size(), layers + 1);
    state.undo();
    QCOMPARE(state.layersTopDown().size(), layers);
    state.setLayerValue(layerId, "opacity", 0.4);
    QVERIFY(state.canRedo());  // until it settles
    state.commitHistory();
    QVERIFY(!state.canRedo());
    // Another deck is shown: undo neither counts nor changes it.
    QVERIFY(state.addDeck().isEmpty());
    const auto decks = state.decks();
    state.selectDeck(decks[1].first);
    state.commitHistory();
    state.setLayerValue(layerId, "opacity", 0.3);
    state.undo();
    QCOMPARE(state.selectedDeckId(), decks[1].first);
    QCOMPARE(opacity(), 0.4);
    // MIDI clock is not a step.
    state.commitHistory();
    state.setCompositionValue("bpm", 133);
    state.amendHistory();
    state.undo();
    QVERIFY(state.decks().size() < decks.size());  // the deck before it, not the tempo

    // Saving: the file is the project, and the mark goes.
    const QString file = dir.filePath(QStringLiteral("Show ü.prismvj"));
    QString error;
    QVERIFY2(window.saveProject(file, &error), qPrintable(error));
    QVERIFY(!state.dirty() && !window.isWindowModified());
    QVERIFY(window.windowTitle().contains(QStringLiteral("Show ü")));
    state.setLayerValue(layerId, "opacity", 0.11);
    QVERIFY(window.save());  // under the same name, without asking
    QFile saved(file);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QVERIFY(saved.readAll().contains("0.11"));
    saved.close();
    QVERIFY(!window.saveProject(dir.filePath(QStringLiteral("no such folder/x.prismvj")), &error));
    // Before unsaved work goes: cancel stays, discard goes, save writes it.
    state.setLayerValue(layerId, "opacity", 0.22);
    int asked = 0;
    window.askToSave = [&] { ++asked; return MainWindow::Choice::Cancel; };
    QVERIFY(!window.close());
    QVERIFY(window.isVisible() && state.dirty());
    window.askToSave = [&] { ++asked; return MainWindow::Choice::Save; };
    QVERIFY(window.confirmDiscard());
    QVERIFY(!state.dirty());
    QVERIFY(window.confirmDiscard());
    QCOMPARE(asked, 2);

    // The recovery copy: written while there is unsaved work, gone after saving.
    const QString recovery = dir.filePath(QStringLiteral("profile/recovery.prismvj"));
    window.enableRecovery(recovery);
    state.setLayerValue(layerId, "opacity", 0.33);
    QTRY_VERIFY(QFileInfo::exists(recovery));
    QVERIFY(QFile::copy(recovery, dir.filePath(QStringLiteral("kept"))));
    QVERIFY(window.save());
    QVERIFY(!QFileInfo::exists(recovery));
    // After a crash the next window offers it.
    QVERIFY(QFile::copy(dir.filePath(QStringLiteral("kept")), recovery));
    {
      MainWindow next;
      next.show();
      next.askToRecover = [] { return true; };
      next.enableRecovery(recovery);
      QCOMPARE(next.state().layer(layerId)->find("opacity")->asNumber(), 0.33);
      QVERIFY(next.state().dirty() && next.projectPath().isEmpty());
      next.askToSave = [] { return MainWindow::Choice::Discard; };
      QVERIFY(next.close());
      QVERIFY(!QFileInfo::exists(recovery));
    }
    QVERIFY(QFile::copy(dir.filePath(QStringLiteral("kept")), recovery));
    MainWindow refused;
    refused.show();
    refused.askToRecover = [] { return false; };
    refused.enableRecovery(recovery);
    QVERIFY(!refused.state().dirty() && !QFileInfo::exists(recovery));
  }

  // Missing media is found again by name, also when several files share it.
  void relinkFindsMissingMedia() {
    QTemporaryDir dir;
    const auto touch = [&](const QString& path) { QDir().mkpath(QFileInfo(dir.filePath(path)).absolutePath()); QFile file(dir.filePath(path)); return file.open(QIODevice::WriteOnly); };
    QVERIFY(touch(QStringLiteral("here/present.png")));
    QVERIFY(touch(QStringLiteral("new/loops/Glow.mov")));
    QVERIFY(touch(QStringLiteral("new/A/intro.mp4")));
    QVERIFY(touch(QStringLiteral("new/B/intro.mp4")));
    QVERIFY(touch(QStringLiteral("new/x/same.png")));
    QVERIFY(touch(QStringLiteral("new/y/same.png")));
    MainWindow window;
    ProjectState& state = window.state();
    const std::string layerId = state.selectedLayerId.toStdString();
    QString error;
    std::map<QString, std::string> ids;
    for (const auto& [file, kind] : {std::pair{"here/present.png", "image"}, {"old/loops/glow.mov", "video"}, {"old/B/intro.mp4", "video"}, {"old/z/same.png", "image"}, {"old/gone.mp4", "video"}}) {
      const int slot = state.firstEmptySlot(layerId);
      ids[QString::fromLatin1(file)] = state.placeMedia(layerId, slot, kind, QDir::toNativeSeparators(dir.filePath(QString::fromLatin1(file))).toStdString(), file, &error);
      if (slot < 0) QVERIFY2(false, qPrintable(error));
      if (state.firstEmptySlot(layerId) < 0) break;
    }
    state.commitHistory();
    const MainWindow::Relinked result = window.relinkFrom(dir.filePath(QStringLiteral("new")));
    const auto pathOf = [&](const char* file) { return QDir::fromNativeSeparators(str(state.clip(layerId, ids[QString::fromLatin1(file)])->find("path"))); };
    QCOMPARE(result.found, 2);
    QCOMPARE(pathOf("old/loops/glow.mov"), dir.filePath(QStringLiteral("new/loops/Glow.mov")));
    QCOMPARE(pathOf("old/B/intro.mp4"), dir.filePath(QStringLiteral("new/B/intro.mp4")));
    QCOMPARE(pathOf("here/present.png"), dir.filePath(QStringLiteral("here/present.png")));
    QCOMPARE(result.ambiguous, 1);
    QCOMPARE(pathOf("old/z/same.png"), dir.filePath(QStringLiteral("old/z/same.png")));
    // One undo step for all of them.
    state.commitHistory();
    state.undo();
    QCOMPARE(pathOf("old/loops/glow.mov"), dir.filePath(QStringLiteral("old/loops/glow.mov")));
  }

  // Recording and snapshots through a live engine, and closing the window
  // while it records.
  void liveRecordingAndSnapshot() {
    const QString binary = qEnvironmentVariable("PRISM_ENGINE_PATH"), ffprobe = ConverterPanel::findTool(QStringLiteral("ffprobe"));
    if (binary.isEmpty() || !QFileInfo::exists(binary) || ffprobe.isEmpty()) QSKIP("PRISM_ENGINE_PATH is not set, or ffprobe not found");
    QTemporaryDir dir;
    Preferences preferences = Preferences::read();
    preferences.recordFolder = dir.filePath(QStringLiteral("Takes"));
    preferences.recordFps = 25;
    preferences.write();
    MainWindow window;
    window.show();
    EngineConnection::Options options;
    options.binary = binary;
    options.adapter = QStringLiteral("software");
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QString error;
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(window.monitor()->framesShown() > 2, 20000);
    QSignalSpy recorded(&window, &MainWindow::recorded), snapshots(&window, &MainWindow::snapshotSaved);
    window.saveSnapshot();
    QTRY_COMPARE_WITH_TIMEOUT(snapshots.count(), 1, 10000);
    const QImage still(snapshots.first().first().toString());
    QCOMPARE(still.width(), static_cast<int>(window.state().project().find("width")->asNumber()));
    // It is a clip of the bottom layer now.
    const json::Value* bottomLayer = window.state().layersTopDown().back();
    const int taken = window.state().firstEmptySlot(str(bottomLayer->find("id")).toStdString()) - 1;
    QVERIFY(taken >= 0);
    QCOMPARE(str(window.state().clipAt(*bottomLayer, taken)->find("path")), snapshots.first().first().toString());
    const std::string shownLayer = window.state().selectedLayerId.toStdString();
    window.saveClipSnapshot(QString::fromStdString(window.state().clipAt(*window.state().layer(shownLayer), 1)->find("id")->asString()));
    QTRY_COMPARE_WITH_TIMEOUT(snapshots.count(), 2, 15000);
    QCOMPARE(QImage(snapshots.last().first().toString()).width(), still.width());
    // A screen capture clip offers the displays the engine sees (nothing is captured: it does not play).
    window.state().selectedClipId = window.state().placeSource(shownLayer, 6, "screen", &error);
    window.inspector()->refreshClip();
    QTRY_VERIFY_WITH_TIMEOUT(window.inspector()->clipProperties()->findChild<QComboBox*>(QStringLiteral("liveDevice")) &&
                             window.inspector()->clipProperties()->findChild<QComboBox*>(QStringLiteral("liveDevice"))->count() == 1 + static_cast<int>(window.displays().size()), 10000);
    window.recordAction()->trigger();
    QVERIFY(window.recording() && window.recordAction()->isChecked());
    QVERIFY(window.findChild<QLabel*>(QStringLiteral("recordingLabel"))->isVisible());
    QTest::qWait(1200);
    window.toggleRecording();
    QTRY_COMPARE_WITH_TIMEOUT(recorded.count(), 1, 20000);
    if (recorded.first()[1].toString().contains(QStringLiteral("built without FFmpeg"))) QSKIP("engine built without FFmpeg");
    QVERIFY2(recorded.first()[1].toString().isEmpty(), qPrintable(recorded.first()[1].toString()));
    QVERIFY(!window.recording() && !window.recordAction()->isChecked());
    const auto seconds = [&](const QString& file) {
      QProcess probe;
      probe.start(ffprobe, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-show_entries"), QStringLiteral("format=duration"), QStringLiteral("-of"), QStringLiteral("csv=p=0"), file});
      probe.waitForFinished(20000);
      return QString::fromLatin1(probe.readAllStandardOutput()).trimmed().toDouble();
    };
    const double length = seconds(recorded.first().first().toString());
    QVERIFY2(length > 0.6 && length < 4, qPrintable(QString::number(length)));
    // Closing completes the movie.
    window.toggleRecording();
    QTest::qWait(800);
    QVERIFY(window.close());
    QCOMPARE(recorded.count(), 2);
    QVERIFY2(recorded.last()[1].toString().isEmpty(), qPrintable(recorded.last()[1].toString()));
    QVERIFY(seconds(recorded.last().first().toString()) > 0.2);
    QVERIFY(QDir(dir.filePath(QStringLiteral("Takes"))).entryList({QStringLiteral("*.part")}, QDir::Files | QDir::Hidden).isEmpty());
  }

  // An APC40 through the window: set up when it appears, its pads and knobs
  // drive the project, its lights mirror the clip bank, and it can be off.
  void apcControllerDrivesTheClipBank() {
    MainWindow window;
    window.show();
    ProjectState& state = window.state();
    Controllers& controllers = window.controllers();
    std::vector<std::vector<std::uint8_t>> sent;
    controllers.output = [&](const QString& device, const std::vector<std::uint8_t>& bytes) { sent.push_back(bytes); return device == QStringLiteral("Akai APC40"); };
    controllers.setModelEnabled(QStringLiteral("apc40"), true);
    const QString name = QStringLiteral("Akai APC40");
    controllers.scan({QStringLiteral("Some keyboard"), name}, {QStringLiteral("Microsoft GS Wavetable Synth"), name});
    QCOMPARE(controllers.status().asArray().size(), std::size_t(1));
    QVERIFY(controllers.status().asArray()[0].find("hostMode")->asBool());
    QVERIFY(sent.size() > 2 && sent[0] == (std::vector<std::uint8_t>{0xf0, 0x7e, 0x00, 0x06, 0x01, 0xf7}) && sent[1][0] == 0xf0);
    // Its identity reply comes as SysEx and sets its device id.
    sent.clear();
    window.handleMidi({0xf0, 0x7e, 0x00, 0x06, 0x02, 0x47, 0x73, 0x00, 0x19, 0x00, 0x01, 0x00, 0x01, 0x05, 0x00, 0xf7}, name);
    QVERIFY(!sent.empty() && sent[0][0] == 0xf0 && sent[0][2] == 5);
    const auto light = [&](std::uint8_t status, std::uint8_t note) { int value = -1; for (const auto& m : sent) if (m.size() == 3 && m[0] == status && m[1] == note) value = m[2]; return value; };
    const auto press = [&](std::uint8_t channel, std::uint8_t note) { window.handleMidi({static_cast<std::uint8_t>(0x90 | channel), note, 127}, name); window.handleMidi({static_cast<std::uint8_t>(0x80 | channel), note, 127}, name); };

    // Pads: the top row is the top layer; green while it plays.
    const std::string top = state.layersTopDown().front()->find("id")->asString();
    for (const json::Value* layer : state.layersTopDown()) state.stopLayer(layer->find("id")->asString());
    controllers.sync();
    QCOMPARE(light(0x92, 0x35), 5);  // amber: a clip
    press(2, 0x35);
    const std::string third = state.clipAt(*state.layer(top), 2)->find("id")->asString();
    QCOMPARE(state.activeClip(top), third);
    sent.clear();
    controllers.sync();
    QCOMPARE(light(0x92, 0x35), 1);  // green: playing
    QVERIFY(sent.size() < 12);       // only what changed
    // Scene Launch clears the row's layer; the row under the grid triggers a column.
    press(0, 0x52);
    QCOMPARE(state.activeClip(top), std::string());
    press(1, 0x34);
    for (const json::Value* layer : state.layersTopDown()) QCOMPARE(state.activeClip(layer->find("id")->asString()), state.clipAt(*layer, 1)->find("id")->asString());
    // A layer that ignores columns keeps what it plays.
    state.setOwnerValue(ProjectState::layerPath(top), "ignoreColumn", true);
    press(0, 0x34);
    QCOMPARE(state.activeClip(top), state.clipAt(*state.layer(top), 1)->find("id")->asString());
    // Strip 1 is the bottom layer: its fader, Track Select, and Record Arm through the buses.
    const std::string bottom = state.layersTopDown().back()->find("id")->asString();
    window.handleMidi({0xb0, 0x07, 64}, name);
    QVERIFY(std::abs(state.layer(bottom)->find("opacity")->asNumber() - 64.0 / 127) < 1e-6);
    press(0, 0x33);
    QCOMPARE(state.selectedLayerId.toStdString(), bottom);
    for (const char* bus : {"A", "B", "none"}) { press(0, 0x30); QCOMPARE(state.layer(bottom)->find("group")->asString(), std::string(bus)); }
    // Solo, the crossfader, and a knob on a dial of the composition.
    press(0, 0x31);
    QVERIFY(state.layer(bottom)->find("solo")->asBool());
    window.handleMidi({0xb0, 0x0f, 127}, name);
    QCOMPARE(state.project().find("crossfader")->asNumber(), 1.0);
    state.assignDial("", "composition", 0, "speed");
    window.handleMidi({0xb0, 0x30, 127}, name);
    QCOMPARE(state.project().find("speed")->asNumber(), 4.0);
    // A learned shortcut goes first.
    state.setShortcuts(json::Array{json::Object{{"id", "s"}, {"source", "midi"}, {"target", "composition/masterOpacity"}, {"mode", "value"}, {"min", 0}, {"max", 1}, {"invert", false}, {"feedback", false}, {"targetMode", "fixed"},
                                                {"input", json::Object{{"type", "cc"}, {"channel", 0}, {"number", 15}, {"device", ""}}}}});
    window.handleMidi({0xb0, 0x0f, 0}, name);
    QCOMPARE(state.project().find("masterOpacity")->asNumber(), 0.0);
    QCOMPARE(state.project().find("crossfader")->asNumber(), 1.0);
    // The panel shows it; switched off, its lights go dark and it is ignored.
    ControllersPanel panel(controllers);
    panel.show();
    QTest::qWait(20);
    auto* on = panel.findChild<QCheckBox*>(QStringLiteral("controller:") + name);
    QVERIFY(on && on->isChecked());
    sent.clear();
    on->setChecked(false);
    QVERIFY(!sent.empty());
    QCOMPARE(light(0x92, 0x35), 0);
    QCOMPARE(light(0x90, 0x33), 0);
    state.stopLayer(bottom);
    press(0, 0x34);
    QCOMPARE(state.activeClip(bottom), std::string());
    controllers.setModelEnabled(QStringLiteral("apc40"), true);
    // Unplugged.
    controllers.scan({}, {});
    QVERIFY(controllers.status().asArray().empty());
  }

  // The inspector's settings for a clip, a layer, its group and the
  // composition: each edit is a patch, controls follow changes made elsewhere,
  // and the ones that only apply in some modes come and go.
  void inspectorSettings() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProjectState& state = window.state();
    Inspector* inspector = window.inspector();
    const std::string layerId = state.selectedLayerId.toStdString(), layerPath = ProjectState::layerPath(layerId);
    const auto lastOp = [&](const std::string& path) -> json::Value {
      json::Value found;
      for (const json::Value& op : state.takeOps()) if (op.find("path")->asString() == path) found = *op.find("value");
      return found;
    };
    const auto pick = [](QWidget* panel, const char* name, const QString& text) {
      auto* box = panel->findChild<QComboBox*>(QString::fromLatin1(name));
      if (!box) return false;
      const int at = box->findText(text);
      if (at < 0) return false;
      box->setCurrentIndex(at);
      emit box->activated(at);
      return true;
    };
    const auto value = [](QWidget* panel, const char* name) { return panel->findChild<QDoubleSpinBox*>(QString::fromLatin1(name)); };

    // Layer: transition, mask, bus, transform in pixels, a size of its own.
    PropertyPanel* layer = inspector->layerProperties();
    state.takeOps();
    value(layer, "value:transition")->setValue(2);
    QCOMPARE(lastOp(layerPath + "/transition").asNumber(), 2.0);
    QVERIFY(pick(layer, "param:transitionMode", QStringLiteral("Wipe Right")));
    QCOMPARE(lastOp(layerPath + "/transitionMode").asString(), std::string("wipe-right"));
    QVERIFY(pick(layer, "param:maskMode", QStringLiteral("Brightness")));
    QCOMPARE(lastOp(layerPath + "/maskMode").asString(), std::string("luma"));
    QVERIFY(pick(layer, "param:group", QStringLiteral("A")));
    QCOMPARE(lastOp(layerPath + "/group").asString(), std::string("A"));
    layer->setSectionOpen("transform", true);
    const double width = state.project().find("width")->asNumber();
    value(layer, "value:x")->setValue(64);
    QCOMPARE(lastOp(layerPath + "/x").asNumber(), 64 / width);
    auto* own = layer->findChild<QCheckBox*>(QStringLiteral("override:width"));
    auto* pixels = layer->findChild<QSpinBox*>(QStringLiteral("value:width"));
    QVERIFY(own && pixels && !pixels->isEnabled());
    own->setChecked(true);
    QVERIFY(pixels->isEnabled());
    QCOMPARE(state.layer(layerId)->find("width")->asNumber(), width);
    QVERIFY(state.layer(layerId)->find("widthEnabled")->asBool());
    // Values set elsewhere show up, without echoing back as edits.
    state.setOwnerValue(layerPath, "scale", 2.5);
    QCOMPARE(value(layer, "value:scale")->value(), 2.5);
    QCOMPARE(state.takeOps().size(), std::size_t(3));  // width, widthEnabled, scale
    // A dashboard dial turns its parameter, and follows it.
    QVERIFY(pick(layer, "dialTarget:3", QStringLiteral("Rotate Z")));
    auto* dial = layer->findChild<QSlider*>(QStringLiteral("dial:3"));
    QCOMPARE(dial->value(), 500);
    dial->setValue(750);
    QCOMPARE(state.layer(layerId)->find("rotation")->asNumber(), 90.0);
    QCOMPARE(value(layer, "value:rotation")->value(), 90.0);
    value(layer, "value:rotation")->setValue(0);
    QCOMPARE(dial->value(), 500);
    QVERIFY(pick(layer, "dialTarget:3", QStringLiteral("Assign…")));
    QVERIFY(!dial->isEnabled());

    // Clip: playing it moves the playhead; pausing, seeking, cues.
    const json::Value* first = state.clipAt(*state.layer(layerId), 0);
    const std::string clipId = first->find("id")->asString();
    state.selectedClipId = clipId;
    inspector->refreshClip();
    PropertyPanel* clip = inspector->clipProperties();
    const std::string clipPath = state.clipPath(layerId, clipId);
    QVERIFY(!state.clipPosition(layerId, clipId) || state.activeClip(layerId) == clipId);
    state.trigger(layerId, clipId, 50);
    state.transportFrame(50);
    state.transportFrame(51);
    const double duration = state.resolve(clipPath)->find("duration")->asNumber();
    QVERIFY2(std::abs(*state.clipPosition(layerId, clipId) - 1 / duration) < 0.01, qPrintable(QString::number(*state.clipPosition(layerId, clipId))));
    state.seek(layerId, 0.5);
    auto* playhead = clip->findChild<QSlider*>(QStringLiteral("clipPlayhead"));
    QTRY_COMPARE(playhead->value(), 5000);
    state.setCue(layerId, clipId, 4);
    QCOMPARE(state.resolve(clipPath)->find("cues")->asArray()[4].asNumber(), 0.5);
    state.seek(layerId, 0.1);
    state.cue(layerId, 4);
    QCOMPARE(*state.clipPosition(layerId, clipId), 0.5);
    clip->findChild<QToolButton*>(QStringLiteral("clipDirection:0"))->click();
    QVERIFY(state.resolve(clipPath)->find("paused")->asBool());
    state.transportFrame(52);
    QCOMPARE(*state.clipPosition(layerId, clipId), 0.5);
    clip->findChild<QToolButton*>(QStringLiteral("clipDirection:-1"))->click();
    QVERIFY(!state.resolve(clipPath)->find("paused")->asBool());
    state.transportFrame(52.5);
    QVERIFY(*state.clipPosition(layerId, clipId) < 0.5);
    // Length and BPM Sync: the beats guess, and the controls that go with it.
    value(clip, "clipLength")->setValue(4);
    QCOMPARE(state.resolve(clipPath)->find("duration")->asNumber(), 4.0);
    QVERIFY(pick(clip, "clipTransport", QStringLiteral("BPM Sync")));
    QCOMPARE(state.resolve(clipPath)->find("beats")->asNumber(), 8.0);  // 4 s at 120 BPM
    QTest::qWait(20);
    QVERIFY(value(clip, "value:beats"));
    QVERIFY(!clip->findChild<QDoubleSpinBox*>(QStringLiteral("clipLength")));
    QVERIFY(pick(clip, "clipTransport", QStringLiteral("Timeline")));
    QTest::qWait(20);
    QVERIFY(!value(clip, "value:randomInterval"));
    QVERIFY(pick(clip, "clipLoop", QStringLiteral("Random")));
    QTest::qWait(20);
    QVERIFY(value(clip, "value:randomInterval"));
    value(clip, "value:randomInterval")->setValue(2);
    QCOMPARE(state.resolve(clipPath)->find("randomInterval")->asNumber(), 2.0);
    value(clip, "value:randomInterval")->setValue(0);
    QVERIFY(state.resolve(clipPath)->find("randomInterval")->isNull());
    // In stays before out.
    value(clip, "value:outPoint")->setValue(0.5);
    value(clip, "value:inPoint")->setValue(0.8);
    QVERIFY(state.resolve(clipPath)->find("inPoint")->asNumber() < 0.5);
    QVERIFY(pick(clip, "param:quantize", QStringLiteral("1 bar")));
    QCOMPARE(state.resolve(clipPath)->find("quantize")->asNumber(), 4.0);

    // A generator's own parameters, also animated.
    QString error;
    const std::string generator = state.placeSource(layerId, 5, "gradient", &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    state.selectedClipId = generator;
    inspector->refreshClip();
    QTest::qWait(20);
    state.takeOps();
    value(clip, "value:angle")->setValue(45);
    QCOMPARE(lastOp(state.clipPath(layerId, generator) + "/params/angle").asNumber(), 45.0);
    AnimationEditor::testHook = [](AnimationEditor& editor) { return std::optional<json::Value>(editor.animation()); };
    clip->findChild<QToolButton*>(QStringLiteral("animate:source.angle"))->click();
    AnimationEditor::testHook = nullptr;
    QVERIFY(state.animation(state.clipPath(layerId, generator), "source.angle"));
    state.trigger(layerId, generator, 60);
    state.transportFrame(60);
    const json::Value frame = state.transportFrame(60.5);
    QVERIFY2(frame.find("params")->find(state.clipPath(layerId, generator) + "/params/angle"), json::serialize(*frame.find("params")).c_str());
    if (const QString shots = qEnvironmentVariable("PRISM_UI_SHOTS"); !shots.isEmpty()) {
      QTest::qWait(100);
      inspector->resize(330, inspector->sizeHint().height());
      inspector->grab().save(shots + QStringLiteral("/inspector.png"));
    }

    // On every deck: the next deck shows the clip too.
    QVERIFY(state.setPersistent(generator, true).isEmpty());
    QVERIFY(state.resolve(state.clipPath(layerId, generator))->find("persistent")->asBool());

    // Group and composition.
    QVERIFY(state.createGroup(layerId).isEmpty());
    inspector->refreshGroup();
    PropertyPanel* group = inspector->groupProperties();
    QVERIFY(!group->isHidden());
    state.takeOps();
    QVERIFY(pick(group, "param:blend", QStringLiteral("Multiply")));
    QCOMPARE(lastOp("groups/" + state.groupOf(layerId) + "/blend").asString(), std::string("multiply"));
    PropertyPanel* composition = inspector->compositionProperties();
    value(composition, "value:crossfader")->setValue(0.25);
    QCOMPARE(lastOp("crossfader").asNumber(), 0.25);
    QVERIFY(pick(composition, "param:crossfaderCurve", QStringLiteral("Linear")));
    QSignalSpy loads(&state, &ProjectState::projectChanged);
    QVERIFY(pick(composition, "compositionPreset", QStringLiteral("640 × 360")));
    QCOMPARE(loads.count(), 1);  // a new size is a new project for the engine
    QCOMPARE(state.project().find("width")->asNumber(), 640.0);
    QCOMPARE(state.project().find("crossfaderCurve")->asString(), std::string("linear"));
    // What it made is still a valid project.
    const json::Value saved = logic::serializeProject(state.project());
    QCOMPARE(saved.find("height")->asNumber(), 360.0);
  }

  // The strip under an animated parameter: it appears with the animation, its
  // playhead follows the frames, and its controls edit without restarting it.
  void animationStripFollowsAndEdits() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    Inspector* inspector = window.inspector();
    const std::string layerId = window.state().selectedLayerId.toStdString(), owner = ProjectState::layerPath(layerId);
    AnimationStrip* strip = inspector->opacityStrip();
    QVERIFY(strip->isHidden());
    AnimationEditor::testHook = [](AnimationEditor& editor) {
      editor.loop()->setCurrentIndex(editor.loop()->findData(QStringLiteral("loop")));
      editor.length()->setValue(2);
      return std::optional<json::Value>(editor.animation());
    };
    inspector->animateOpacity()->click();
    AnimationEditor::testHook = nullptr;
    QVERIFY(!strip->isHidden());
    QVERIFY(inspector->animateOpacity()->isChecked());
    const auto stored = [&](const char* key) { return window.state().animation(owner, "opacity")->find(key); };
    const auto run = [&](double from, double seconds) {
      for (double t = 0; t <= seconds + 1e-9; t += 0.05) window.state().transportFrame(from + t);
      strip->updateLive();
      return strip->position();
    };
    // Half a second into a cycle of two.
    run(100, 0);
    const double quarter = run(100, 0.5);
    QVERIFY2(std::abs(quarter - 0.25) < 0.03, qPrintable(QString::number(quarter)));
    auto* curve = strip->findChild<CurvePreview*>(QStringLiteral("stripCurve"));
    QVERIFY(curve);
    QCOMPARE(curve->playhead(), quarter);
    // Pausing keeps the place and the strip's widgets; so does a new speed.
    strip->findChild<QToolButton*>(QStringLiteral("stripDirection:0"))->click();
    QCOMPARE(stored("direction")->asNumber(), 0.0);
    QVERIFY(std::abs(run(100.55, 1) - quarter) < 0.03);
    QCOMPARE(strip->findChild<CurvePreview*>(QStringLiteral("stripCurve")), curve);
    strip->findChild<QSlider*>(QStringLiteral("stripSpeed"))->setValue(200);
    QCOMPARE(stored("speed")->asNumber(), 2.0);
    QVERIFY(std::abs(run(101.6, 0.1) - quarter) < 0.03);
    // In and out: dragging an end sets it, Shift moves both.
    auto* bar = strip->findChild<InOutBar*>();
    QVERIFY(bar && bar->width() > 50);
    const auto at = [&](double x) { return QPoint(static_cast<int>(x * bar->width()), 7); };
    QTest::mousePress(bar, Qt::LeftButton, {}, at(0.02));
    QMouseEvent move(QEvent::MouseMove, QPointF(at(0.25)), bar->mapToGlobal(QPointF(at(0.25))), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(bar, &move);
    QTest::mouseRelease(bar, Qt::LeftButton, {}, at(0.25));
    QVERIFY(std::abs(stored("inPoint")->asNumber() - 0.25) < 0.02);
    QCOMPARE(stored("outPoint")->asNumber(), 1.0);
    // An envelope replaces the curve, with the same playhead.
    auto* shape = strip->findChild<QComboBox*>(QStringLiteral("stripShape"));
    shape->setCurrentIndex(shape->findData(QStringLiteral("envelope")));
    emit shape->activated(shape->currentIndex());
    QTest::qWait(50);
    QCOMPARE(str(stored("shape")), QStringLiteral("envelope"));
    auto* envelope = strip->findChild<EnvelopeEditor*>();
    QVERIFY(envelope);
    const std::size_t points = stored("points")->asArray().size();
    QTest::mouseClick(envelope, Qt::LeftButton, {}, QPoint(envelope->width() / 3, envelope->height() / 3));
    QCOMPARE(stored("points")->asArray().size(), points + 1);
    QCOMPARE(strip->findChild<EnvelopeEditor*>(), envelope);

    // Audio Analysis: the spectrum, with the range chosen by dragging, and the level.
    json::Object audio = window.state().animation(owner, "opacity")->asObject();
    audio["mode"] = "fft";
    audio["fft"] = json::Object{{"source", "layer"}, {"lo", 0}, {"hi", 0.3}, {"response", "up"}, {"gain", 1}, {"fall", 0.5}};
    window.state().setAnimation(owner, "opacity", audio);
    QTest::qWait(50);
    auto* spectrum = strip->findChild<SpectrumView*>();
    QVERIFY(spectrum);
    strip->updateLive();
    QVERIFY(!spectrum->hasAudio());
    logic::Spectra spectra;
    std::vector<double> bands(64, 0.1);
    for (int i = 32; i < 48; ++i) bands[static_cast<std::size_t>(i)] = 0.9;
    spectra.bands["layer|" + layerId] = bands;
    window.state().setSpectra(spectra);
    run(110, 0.2);
    QVERIFY(spectrum->hasAudio());
    const double quiet = strip->level();
    QTest::mousePress(spectrum, Qt::LeftButton, {}, QPoint(spectrum->width() / 2, 10));
    QMouseEvent sweep(QEvent::MouseMove, QPointF(spectrum->width() * 0.75, 10), spectrum->mapToGlobal(QPointF(spectrum->width() * 0.75, 10)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(spectrum, &sweep);
    QVERIFY(std::abs(stored("fft")->find("lo")->asNumber() - 0.5) < 0.02 && std::abs(stored("fft")->find("hi")->asNumber() - 0.75) < 0.02);
    run(110.25, 1);
    QVERIFY2(strip->level() > quiet + 0.5, qPrintable(QString::number(strip->level())));
    QCOMPARE(strip->findChild<SpectrumView*>(), spectrum);

    // Effect parameters have one each, also switches and choices.
    QString problem;
    const std::string fx = window.state().addEffect(owner, "mirror", &problem);
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    inspector->effects()->refresh();
    inspector->effects()->selectEffect(fx);
    QVERIFY(!inspector->effects()->params()->findChildren<AnimatedRow*>().isEmpty());
    if (const QString shots = qEnvironmentVariable("PRISM_UI_SHOTS"); !shots.isEmpty()) { QTest::qWait(100); window.grab().save(shots + QStringLiteral("/strip.png")); }
    // Removed elsewhere (undo, a patch): the strip goes.
    window.state().setAnimation(owner, "opacity", json::Value());
    QVERIFY(strip->isHidden());
    QVERIFY(!inspector->animateOpacity()->isChecked());
  }

  // Animation: the "~" buttons store an animation; each frame its values go out as transport.frame params.
  void animationsDriveFrameParams() {
    MainWindow window;
    window.show();
    Inspector* inspector = window.inspector();
    const std::string layerId = window.state().selectedLayerId.toStdString(), owner = ProjectState::layerPath(layerId);
    const QString path = QStringLiteral("layers/%1/opacity").arg(QString::fromStdString(layerId));
    window.state().takeOps();
    AnimationEditor::testHook = [](AnimationEditor& editor) {
      editor.shape()->setCurrentIndex(editor.shape()->findData(QStringLiteral("ramp")));
      editor.loop()->setCurrentIndex(editor.loop()->findData(QStringLiteral("loop")));
      editor.length()->setValue(1);
      editor.minimum()->setValue(0.2);
      editor.maximum()->setValue(0.8);
      return std::optional<json::Value>(editor.animation());
    };
    inspector->animateOpacity()->click();
    QVERIFY(window.state().animation(owner, "opacity"));
    QVERIFY(inspector->animateOpacity()->isChecked());
    auto ops = window.state().takeOps();
    QCOMPARE(str(ops.back().find("path")), QStringLiteral("layers/%1/animations/opacity").arg(QString::fromStdString(layerId)));
    QCOMPARE(str(ops.back().find("value")->find("shape")), QStringLiteral("ramp"));
    // Values move between 0.2 and 0.8 over a second; the stored opacity stays.
    std::vector<double> values;
    for (int frame = 0; frame <= 8; ++frame) {
      const json::Value body = window.state().transportFrame(10 + frame * 0.1);
      const json::Value* value = body.find("params")->find(path.toStdString());
      QVERIFY2(value && value->isNumber(), qPrintable(QString::fromStdString(json::serialize(*body.find("params")))));
      values.push_back(value->asNumber());
      QVERIFY(value->asNumber() >= 0.2 - 1e-9 && value->asNumber() <= 0.8 + 1e-9);
    }
    QVERIFY(*std::max_element(values.begin(), values.end()) - *std::min_element(values.begin(), values.end()) > 0.3);
    QCOMPARE(window.state().layer(layerId)->find("opacity")->asNumber(), 1.0);
    // An effect parameter animates at its params path.
    QString problem;
    const std::string fx = window.state().addEffect(owner, "colorize", &problem);
    inspector->effects()->refresh();
    inspector->effects()->selectEffect(fx);
    auto* hue = inspector->effects()->params()->findChild<QToolButton*>(QStringLiteral("animate:hue"));
    QVERIFY(hue);
    hue->click();
    QVERIFY(hue->isChecked());
    const json::Value body = window.state().transportFrame(11);
    QVERIFY(body.find("params")->find(owner + "/effects/" + fx + "/params/hue"));
    // Removing: the hook returns null, as "Remove animation" does.
    AnimationEditor::testHook = [](AnimationEditor&) { return std::optional<json::Value>(json::Value()); };
    inspector->animateOpacity()->click();
    QVERIFY(!window.state().animation(owner, "opacity"));
    QVERIFY(!inspector->animateOpacity()->isChecked());
    QCOMPARE(str(window.state().takeOps().back().find("op")), QStringLiteral("remove"));
    QVERIFY(!window.state().transportFrame(12).find("params")->find(path.toStdString()));
    // Cancelling changes nothing.
    AnimationEditor::testHook = [](AnimationEditor&) { return std::optional<json::Value>(); };
    inspector->animateOpacity()->click();
    QVERIFY(!window.state().animation(owner, "opacity"));
    AnimationEditor::testHook = nullptr;
  }

  // Groups: made, joined and left from the layer menu; the Group section edits their opacity and effects.
  void groupsFromTheLayerMenu() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    ClipGrid* grid = window.clipGrid();
    Inspector* inspector = window.inspector();
    auto run = [&](int row, const char* action) {
      std::unique_ptr<QMenu> menu(grid->layerMenu(row));
      QAction* item = menu->findChild<QAction*>(QString::fromLatin1(action));
      QVERIFY2(item && item->isEnabled(), action);
      item->trigger();
    };
    const std::string top = grid->layerAt(0), second = grid->layerAt(1);
    auto rowOf = [&](const std::string& id) { for (int row = 0; row < grid->rowCount(); ++row) if (grid->layerAt(row) == id) return row; return -1; };
    const QString topName = str(window.state().layer(top)->find("name"));
    run(0, "groupCreate");
    const std::string group = window.state().groupOf(top);
    QVERIFY(!group.empty());
    QCOMPARE(grid->layerName(0), topName);
    { std::unique_ptr<QMenu> menu(grid->layerMenu(0)); QVERIFY(!menu->findChild<QAction*>(QStringLiteral("groupJoin"))->isEnabled()); }
    run(1, "groupJoin");  // the group of the row above
    QCOMPARE(window.state().groupOf(second), group);
    // The Group section of a grouped layer.
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, grid->layerNameRect(rowOf(second)).center());
    QVERIFY(!inspector->groupSection()->isHidden());
    window.state().takeOps();
    inspector->groupOpacity()->setValue(500);
    auto ops = window.state().takeOps();
    QCOMPARE(str(ops.back().find("path")), QStringLiteral("groups/%1/opacity").arg(QString::fromStdString(group)));
    QCOMPARE(window.state().group(group)->find("opacity")->asNumber(), 0.5);
    inspector->groupEffects()->chooseEffect = [] { return QStringLiteral("threshold"); };
    inspector->groupEffects()->findChild<QPushButton*>(QStringLiteral("effectAdd"))->click();
    ops = window.state().takeOps();
    QCOMPARE(str(ops.back().find("path")), QStringLiteral("groups/%1/effects").arg(QString::fromStdString(group)));
    // Leaving and ungrouping.
    run(rowOf(second), "groupLeave");
    QVERIFY(window.state().groupOf(second).empty());
    QVERIFY(inspector->groupSection()->isHidden());
    run(rowOf(top), "groupDissolve");
    QVERIFY(window.state().groupOf(top).empty());
    QVERIFY(!window.state().group(group));
    QCOMPARE(grid->layerName(rowOf(top)), topName);
  }

  // The stage tools: rotating and scaling, snapping, several items in one
  // frame, drawing, bezier handles, adding and removing points, slice masks,
  // zoom and the keyboard.
  void outputStageTools() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    window.showOutputEditor();
    OutputEditor* editor = window.outputEditor();
    QVERIFY(QTest::qWaitForWindowExposed(editor));
    OutputStage* stage = editor->stage();
    const auto drag = [&](QPointF from, QPointF to, Qt::KeyboardModifiers keys = {}, bool pressWithKeys = true) {
      QTest::mousePress(stage, Qt::LeftButton, pressWithKeys ? keys : Qt::KeyboardModifiers(), stage->toWidget(from).toPoint());
      QMouseEvent move(QEvent::MouseMove, stage->toWidget(to), stage->mapToGlobal(stage->toWidget(to)), Qt::NoButton, Qt::LeftButton, keys);
      QApplication::sendEvent(stage, &move);
      QTest::mouseRelease(stage, Qt::LeftButton, keys, stage->toWidget(to).toPoint());
    };
    const auto list = [&](const char* key) -> const json::Array& { return editor->config().find("screens")->asArray()[0].find(key)->asArray(); };
    const auto input = [&](std::size_t i) { return list("slices")[i].find("input"); };
    const auto n = [](const json::Value* value, const char* key) { return value->find(key)->asNumber(); };
    const auto handle = [&](const QString& kind, int index, const QString& part = {}) -> std::optional<OutputStage::Handle> {
      for (const auto& h : stage->handles()) if (h.kind == kind && h.index == index && h.part == part) return h;
      return std::nullopt;
    };
    const auto placeRect = [&](int i, double x, double y, double w, double hh) {
      (*json::mutableObject(*const_cast<json::Value*>(input(static_cast<std::size_t>(i)))))["rect"] = json::Object{{"x", x}, {"y", y}, {"width", w}, {"height", hh}};
      (*json::mutableObject(*const_cast<json::Value*>(input(static_cast<std::size_t>(i)))))["rotation"] = 0;
      editor->changed(true);
    };
    editor->select(0, QStringLiteral("slice"), 0);
    placeRect(0, 700, 400, 400, 200);
    const std::string before = json::serialize(editor->config());

    // Rotate: a quarter turn around the centre; the rectangle keeps its size.
    auto h = handle(QStringLiteral("rotate"), 0);
    QVERIFY(h);
    drag(h->at, {1300, 500});
    QVERIFY(std::abs(n(input(0), "rotation") - 90) < 0.5);
    QVERIFY(std::abs(n(input(0)->find("rect"), "width") - 400) < 0.01 && std::abs(n(input(0)->find("rect"), "x") - 700) < 0.01);
    // With Shift in steps of 15 degrees.
    h = handle(QStringLiteral("rotate"), 0);
    drag(h->at, {900 + 300 * std::cos(0.8), 500 + 300 * std::sin(0.8)}, Qt::ShiftModifier);
    QCOMPARE(n(input(0), "rotation"), 135.0);
    // Scaling in the rotated frame keeps the opposite corner where it is.
    const QPointF fixed = handle(QStringLiteral("scale"), 0)->at, corner = handle(QStringLiteral("scale"), 2)->at;
    drag(corner, corner + (corner - fixed) * 0.5);
    QVERIFY(QLineF(handle(QStringLiteral("scale"), 0)->at, fixed).length() < 0.01);
    QVERIFY(std::abs(n(input(0)->find("rect"), "width") - 600) < 6 && std::abs(n(input(0)->find("rect"), "height") - 300) < 6);
    // Every drag is one undo step.
    editor->undo();
    editor->undo();
    editor->undo();
    QCOMPARE(json::serialize(editor->config()), before);
    QCOMPARE(editor->selection().kind, QStringLiteral("slice"));

    // Snapping: near the left edge it lands on it; with Ctrl it does not.
    drag({900, 500}, {206, 500});
    QCOMPARE(n(input(0)->find("rect"), "x"), 0.0);
    QVERIFY(std::abs(n(input(0)->find("rect"), "y") - 400) < 4);
    drag({200, 500}, {212, 500}, Qt::ControlModifier);
    QVERIFY(n(input(0)->find("rect"), "x") > 5);
    // Shift held after the press keeps the direction.
    editor->setSnapping(false);
    placeRect(0, 100, 100, 400, 200);
    drag({300, 200}, {500, 240}, Qt::ShiftModifier, false);
    QVERIFY(std::abs(n(input(0)->find("rect"), "x") - 300) < 4);
    QCOMPARE(n(input(0)->find("rect"), "y"), 100.0);

    // Two slices: Shift+click and a dragged rectangle select both, one frame turns them together.
    editor->addSlice();
    placeRect(0, 1200, 100, 400, 200);
    placeRect(1, 200, 100, 400, 200);
    editor->select(0, QStringLiteral("screen"), -1);
    drag({20, 20}, {1800, 1000});
    QCOMPARE(editor->selectedItems().size(), std::size_t(2));
    QTest::mouseClick(stage, Qt::LeftButton, Qt::ShiftModifier, stage->toWidget({400, 200}).toPoint());
    QCOMPARE(editor->selectedItems().size(), std::size_t(1));
    QTest::mouseClick(stage, Qt::LeftButton, Qt::ShiftModifier, stage->toWidget({400, 200}).toPoint());
    QCOMPARE(editor->selectedItems().size(), std::size_t(2));
    auto frame = stage->selectionFrame();
    QVERIFY(frame && std::abs(frame->cx - 900) < 0.01 && std::abs(frame->cy - 200) < 0.01 && std::abs(frame->w - 1400) < 0.01);
    auto* rotation = editor->properties()->findChild<QDoubleSpinBox*>(QStringLiteral("groupRotation"));
    QVERIFY(rotation);
    rotation->setValue(90);
    // The right slice (centre 1400, 200) is now below the shared centre, both turned.
    QVERIFY(std::abs(n(input(0), "rotation") - 90) < 0.01 && std::abs(n(input(1), "rotation") - 90) < 0.01);
    QVERIFY(std::abs(n(input(0)->find("rect"), "x") + 200 - 900) < 0.01 && std::abs(n(input(0)->find("rect"), "y") + 100 - 700) < 0.01);
    // The frame stays turned with them, and dragging moves both.
    frame = stage->selectionFrame();
    QVERIFY(std::abs(frame->rot - 3.14159265 / 2) < 0.001 && std::abs(frame->w - 1400) < 0.1);
    editor->undo();
    QCOMPARE(n(input(0), "rotation"), 0.0);
    drag({400, 200}, {400, 500});
    QVERIFY(std::abs(n(input(0)->find("rect"), "y") - 400) < 4);
    QCOMPARE(n(input(0)->find("rect"), "y"), n(input(1)->find("rect"), "y"));
    editor->duplicateSelection();
    QCOMPARE(list("slices").size(), std::size_t(4));
    QCOMPARE(editor->selectedItems().size(), std::size_t(2));
    stage->setFocus();
    QTest::keyClick(stage, Qt::Key_Delete);
    QCOMPARE(list("slices").size(), std::size_t(2));

    // Drawing on the Input tab makes a polygon slice with those points.
    const auto click = [&](QPointF p) { QTest::mouseClick(stage, Qt::LeftButton, {}, stage->toWidget(p).toPoint()); };
    stage->startDrawing();
    for (const QPointF& p : {QPointF(300, 700), QPointF(800, 700), QPointF(800, 1000)}) click(p);
    QVERIFY(stage->drawing());
    click({300, 700});  // the first point closes it
    QVERIFY(!stage->drawing());
    QCOMPARE(list("slices").size(), std::size_t(3));
    QCOMPARE(str(list("slices")[0].find("type")), QStringLiteral("polygon"));
    QCOMPARE(input(0)->find("points")->asArray().size(), std::size_t(3));
    QVERIFY(std::abs(n(&input(0)->find("points")->asArray()[2], "y") - 1000) < 3);
    // A shape that crosses itself is refused; Escape gives up without closing the editor.
    stage->startDrawing();
    for (const QPointF& p : {QPointF(300, 300), QPointF(800, 800), QPointF(800, 300), QPointF(300, 800)}) click(p);
    QTest::keyClick(stage, Qt::Key_Return);
    QCOMPARE(list("slices").size(), std::size_t(3));
    stage->startDrawing();
    QTest::keyClick(stage, Qt::Key_Escape);
    QVERIFY(!stage->drawing() && editor->isVisible());

    // A double click adds a point on an edge, in the input and the output; on a point it removes it.
    editor->select(0, QStringLiteral("slice"), 0);
    editor->setMode(QStringLiteral("points"));
    const QPointF middle(550, 700);
    QTest::mouseDClick(stage, Qt::LeftButton, {}, stage->toWidget(middle).toPoint());
    QCOMPARE(input(0)->find("points")->asArray().size(), std::size_t(4));
    QCOMPARE(list("slices")[0].find("output")->find("points")->asArray().size(), std::size_t(4));
    QTest::mouseDClick(stage, Qt::LeftButton, {}, stage->toWidget(handle(QStringLiteral("ipoly"), 1)->at).toPoint());
    QCOMPARE(input(0)->find("points")->asArray().size(), std::size_t(3));
    // Arrows move the active point, then nothing else.
    click(handle(QStringLiteral("ipoly"), 2)->at);
    const double y2 = n(&input(0)->find("points")->asArray()[2], "y"), y0 = n(&input(0)->find("points")->asArray()[0], "y");
    QTest::keyClick(stage, Qt::Key_Up, Qt::ShiftModifier);
    QCOMPARE(n(&input(0)->find("points")->asArray()[2], "y"), y2 - 10);
    QCOMPARE(n(&input(0)->find("points")->asArray()[0], "y"), y0);

    // A slice mask: an ellipse with curved points; its handles mirror unless Alt is held.
    editor->select(0, QStringLiteral("slice"), 1);
    QTest::qWait(50);  // the new panel is laid out
    QPushButton* ellipse = nullptr;
    auto* sliceMask = [&]() -> QCheckBox* { for (auto* b : editor->properties()->findChildren<QCheckBox*>()) if (b->isVisible() && b->text() == QStringLiteral("Slice mask")) return b; return nullptr; }();
    QVERIFY(sliceMask);
    sliceMask->setChecked(true);
    QVERIFY(list("slices")[1].find("mask")->find("enabled")->asBool());  // it starts as a rectangle
    QCOMPARE(list("slices")[1].find("mask")->find("points")->asArray().size(), std::size_t(4));
    QTest::qWait(50);
    for (auto* b : editor->properties()->findChildren<QPushButton*>()) if (b->isVisible() && b->text() == QStringLiteral("Ellipse")) ellipse = b;
    QVERIFY(ellipse);
    ellipse->click();
    const auto maskPoint = [&](std::size_t i) -> const json::Value& { return list("slices")[1].find("mask")->find("points")->asArray()[i]; };
    QCOMPARE(str(list("slices")[1].find("mask")->find("mode")), QStringLiteral("bezier"));
    auto out = handle(QStringLiteral("smask"), 0, QStringLiteral("out"));
    QVERIFY(out);
    drag(out->at, out->at + QPointF(0, 60));
    QVERIFY(std::abs(n(maskPoint(0).find("out"), "y") - 60) < 0.01);
    QCOMPARE(n(maskPoint(0).find("in"), "y"), -n(maskPoint(0).find("out"), "y"));
    out = handle(QStringLiteral("smask"), 0, QStringLiteral("out"));
    drag(out->at, out->at + QPointF(0, 40), Qt::AltModifier);
    QVERIFY(std::abs(n(maskPoint(0).find("out"), "y") - 100) < 0.01);
    QVERIFY(std::abs(n(maskPoint(0).find("in"), "y") + 60) < 0.01);

    // A bezier warp: the active grid point shows its tangents.
    editor->setTab(QStringLiteral("output"));
    json::Value* warp = const_cast<json::Value*>(list("slices")[1].find("output")->find("warp"));
    (*json::mutableObject(*warp))["mode"] = "bezier";
    editor->changed(true);
    QVERIFY(!handle(QStringLiteral("warp"), 0, QStringLiteral("hu+")));
    click(handle(QStringLiteral("warp"), 0)->at);
    const auto tangent = handle(QStringLiteral("warp"), 0, QStringLiteral("hu+"));
    QVERIFY(tangent);
    drag(tangent->at, tangent->at + QPointF(0, 100));
    const json::Value& warped = list("slices")[1].find("output")->find("warp")->find("points")->asArray()[0];
    QVERIFY(warped.find("hu") && n(warped.find("hu"), "y") > 0);

    // Drawing on the Output tab makes a mask; the preset shapes replace its outline.
    stage->startDrawing();
    for (const QPointF& p : {QPointF(300, 300), QPointF(900, 300), QPointF(900, 700)}) click(p);
    QTest::keyClick(stage, Qt::Key_Return);
    QCOMPARE(list("masks").size(), std::size_t(1));
    QCOMPARE(list("masks")[0].find("points")->asArray().size(), std::size_t(3));
    QCOMPARE(editor->selection().kind, QStringLiteral("mask"));

    // The wheel zooms around the cursor; Fit goes back.
    const QPointF cursor = stage->toWidget({300, 300});
    const double unit = stage->toWidget({1, 0}).x() - stage->toWidget({0, 0}).x();
    QWheelEvent wheel(cursor, stage->mapToGlobal(cursor), {}, {0, 240}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(stage, &wheel);
    QVERIFY(std::abs((stage->toWidget({1, 0}).x() - stage->toWidget({0, 0}).x()) / unit - 1.15 * 1.15) < 0.001);
    QVERIFY(QLineF(stage->toWidget({300, 300}), cursor).length() < 0.01);
    stage->resetView();
    QVERIFY(QLineF(stage->toWidget({300, 300}), cursor).length() < 0.01);
    // It paints in every state without trouble.
    const QImage picture = stage->grab().toImage();
    QVERIFY(!picture.isNull());
    if (const QString shots = qEnvironmentVariable("PRISM_UI_SHOTS"); !shots.isEmpty()) {
      QTest::qWait(100);
      editor->grab().save(shots + QStringLiteral("/stage-mask.png"));
      editor->setTab(QStringLiteral("input"));
      editor->setMode(QStringLiteral("transform"));
      editor->selectItems({{QStringLiteral("slice"), 1}, {QStringLiteral("slice"), 2}});
      QTest::qWait(100);
      editor->grab().save(shots + QStringLiteral("/stage-group.png"));
    }
  }

  // The Advanced Output editor: mouse drags on the stage move input selections,
  // output corner pins and warp points; structure edits, undo/redo, presets
  // and files work; every edit reaches the project as advancedOutput.
  void outputEditorEditsTheSetup() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    window.showOutputEditor();
    OutputEditor* editor = window.outputEditor();
    QVERIFY(QTest::qWaitForWindowExposed(editor));
    OutputStage* stage = editor->stage();
    const auto slices = [&] { return editor->config().find("screens")->asArray()[0].find("slices")->asArray().size(); };
    QCOMPARE(slices(), std::size_t(1));
    const auto drag = [&](QPointF from, QPointF to) {
      QTest::mousePress(stage, Qt::LeftButton, {}, stage->toWidget(from).toPoint());
      QMouseEvent move(QEvent::MouseMove, stage->toWidget(to), stage->mapToGlobal(stage->toWidget(to)), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(stage, &move);
      QTest::mouseRelease(stage, Qt::LeftButton, {}, stage->toWidget(to).toPoint());
    };
    window.state().takeOps();
    // Output: drag the top-left corner pin of the slice.
    editor->select(0, QStringLiteral("slice"), 0);
    editor->setTab(QStringLiteral("output"));
    editor->setMode(QStringLiteral("points"));
    editor->setSnapping(false);
    auto handles = stage->handles();
    QCOMPARE(handles.size(), std::size_t(4));
    QCOMPARE(handles[0].kind, QStringLiteral("corner"));
    drag(handles[0].at, handles[0].at + QPointF(100, 50));
    const json::Value* corner = &editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("output")->find("corners")->asArray()[0];
    QCOMPARE(corner->find("x")->asNumber(), handles[0].at.x() + 100);
    QCOMPARE(corner->find("y")->asNumber(), handles[0].at.y() + 50);
    auto ops = window.state().takeOps();
    QVERIFY(!ops.empty());
    QCOMPARE(str(ops.back().find("path")), QStringLiteral("advancedOutput"));
    QCOMPARE(json::serialize(*ops.back().find("value")), json::serialize(editor->config()));
    // A click without a drag only selects: no undo step, no edit.
    QTest::mouseClick(stage, Qt::LeftButton, {}, stage->toWidget({960, 540}).toPoint());
    QVERIFY(window.state().takeOps().empty());
    // Undo and redo.
    editor->undo();
    QCOMPARE(editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("output")->find("corners")->asArray()[0].find("x")->asNumber(), handles[0].at.x());
    editor->redo();
    QCOMPARE(editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("output")->find("corners")->asArray()[0].find("x")->asNumber(), handles[0].at.x() + 100);
    // A grid warp: its points become handles inside the corner pin; dragging one moves it.
    json::Value* warp = const_cast<json::Value*>(editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("output")->find("warp"));
    editor->checkpoint();
    (*json::mutableObject(*warp))["mode"] = "grid";
    editor->changed(true);
    handles = stage->handles();
    QCOMPARE(handles.size(), std::size_t(8));
    QCOMPARE(handles[7].kind, QStringLiteral("warp"));
    drag(handles[7].at, handles[7].at - QPointF(200, 100));
    const json::Value& warped = editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("output")->find("warp")->find("points")->asArray()[3];
    QVERIFY(warped.find("x")->asNumber() < 0.95 && warped.find("y")->asNumber() < 0.95);
    // Input: drag the slice body, then its corner.
    editor->setTab(QStringLiteral("input"));
    const auto rect = [&] { return editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("input")->find("rect"); };
    drag({960, 540}, {1060, 590});
    // The press lands on a whole pixel: within one pixel at the stage scale.
    QVERIFY(std::abs(rect()->find("x")->asNumber() - 100) < 4 && std::abs(rect()->find("y")->asNumber() - 50) < 4);
    handles = stage->handles();
    QVERIFY(handles.empty());  // a plain rectangle has no points to edit
    editor->setMode(QStringLiteral("transform"));
    handles = stage->handles();
    QCOMPARE(handles[2].kind, QStringLiteral("scale"));
    drag(handles[2].at, {1500, 900});
    QCOMPARE(rect()->find("x")->asNumber() + rect()->find("width")->asNumber(), 1500.0);  // the bottom-right corner follows the drag
    QCOMPARE(rect()->find("y")->asNumber() + rect()->find("height")->asNumber(), 900.0);
    // Output = input: the corner pin follows the selection; the warp resets.
    editor->matchSelection(true);
    const json::Value& pin = editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("output")->find("corners")->asArray()[2];
    const double screenWidth = editor->screenContext(0).find("screenWidth")->asNumber();
    QCOMPARE(pin.find("x")->asNumber(), 1500.0 * screenWidth / editor->compositionWidth());  // composition pixels scaled to the screen
    // Structure: add, duplicate, move, delete; polygons and masks.
    editor->addSlice();
    QCOMPARE(slices(), std::size_t(2));
    editor->duplicateSelection();
    QCOMPARE(slices(), std::size_t(3));
    editor->moveSelection(1);
    QCOMPARE(editor->selection().index, 1);
    editor->deleteSelection();
    QCOMPARE(slices(), std::size_t(2));
    editor->addPolygon();
    QCOMPARE(str(editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("type")), QStringLiteral("polygon"));
    editor->setTab(QStringLiteral("output"));
    editor->setMode(QStringLiteral("points"));
    QCOMPARE(stage->handles().front().kind, QStringLiteral("opoly"));
    editor->addMask();
    QCOMPARE(editor->tab(), QStringLiteral("output"));
    handles = stage->handles();
    QCOMPARE(handles.front().kind, QStringLiteral("mask"));
    drag(handles.front().at, handles.front().at + QPointF(10, 10));
    QCOMPARE(editor->config().find("screens")->asArray()[0].find("masks")->asArray()[0].find("points")->asArray()[0].find("x")->asNumber(), handles.front().at.x() + 10);
    editor->addScreen();
    QCOMPARE(editor->config().find("screens")->asArray().size(), std::size_t(2));
    QCOMPARE(editor->selection().screen, 1);
    QVERIFY(editor->tree()->topLevelItemCount() == 2);
    // Presets and files.
    const std::string saved = json::serialize(editor->config());
    editor->savePreset(QStringLiteral("Stage left"));
    QVERIFY(editor->presets().contains(QStringLiteral("Stage left")));
    QTemporaryDir dir;
    QString error;
    QVERIFY2(editor->exportFile(dir.filePath(QStringLiteral("setup.json")), &error), qPrintable(error));
    editor->select(1, QStringLiteral("screen"), -1);
    editor->deleteSelection();
    QCOMPARE(editor->config().find("screens")->asArray().size(), std::size_t(1));
    QVERIFY(editor->loadPreset(QStringLiteral("Stage left")));
    QCOMPARE(editor->config().find("screens")->asArray().size(), std::size_t(2));
    editor->deleteSelection();
    QVERIFY2(editor->importFile(dir.filePath(QStringLiteral("setup.json")), &error), qPrintable(error));
    QCOMPARE(editor->config().find("screens")->asArray().size(), std::size_t(2));
    QFile broken(dir.filePath(QStringLiteral("broken.json")));
    QVERIFY(broken.open(QIODevice::WriteOnly));
    broken.write(R"({"version": 7, "screens": []})");
    broken.close();
    QVERIFY(!editor->importFile(dir.filePath(QStringLiteral("broken.json")), &error));
    QVERIFY(error.contains(QStringLiteral("version")));
    editor->deletePreset(QStringLiteral("Stage left"));
    QVERIFY(!editor->presets().contains(QStringLiteral("Stage left")));
    // A property edit rebuilds the panel from inside the field's own signal.
    editor->select(0, QStringLiteral("slice"), 0);
    auto* name = editor->properties()->findChild<QLineEdit*>();
    QVERIFY(name);
    name->setText(QStringLiteral("Left wall"));
    emit name->editingFinished();
    QTest::qWait(20);
    QCOMPARE(str(editor->config().find("screens")->asArray()[0].find("slices")->asArray()[0].find("name")), QStringLiteral("Left wall"));
    // The project carries the last setup.
    QCOMPARE(json::serialize(*window.state().project().find("advancedOutput")), json::serialize(editor->config()));
    // PRISM_UI_OUTPUT_SCREENSHOT=<file.png>: a picture of the editor, for review.
    if (const QString shot = qEnvironmentVariable("PRISM_UI_OUTPUT_SCREENSHOT"); !shot.isEmpty()) { editor->select(0, QStringLiteral("slice"), 1); QTest::qWait(100); QVERIFY(editor->grab().save(shot)); }
  }

  // MIDI: learning takes a cc or note press (not a note off), the control then
  // drives its target, feedback echoes changed values, and MIDI clock sets the BPM.
  void midiShortcutsFeedbackAndClock() {
    QSettings().setValue(QStringLiteral("midi/clockSync"), true);
    const auto reset = qScopeGuard([] { QSettings().remove(QStringLiteral("midi")); });
    MainWindow window;
    ShortcutsPanel* panel = window.shortcutsPanel();
    using Bytes = std::vector<std::uint8_t>;
    const auto midi = [&](Bytes bytes, const char* device = "Faders") { window.midi().inject(bytes, QString::fromLatin1(device)); };
    panel->source()->setCurrentIndex(panel->source()->findData(QStringLiteral("midi")));
    panel->target()->setCurrentIndex(panel->target()->findData(QStringLiteral("composition/masterOpacity")));
    panel->mode()->setCurrentIndex(panel->mode()->findData(QStringLiteral("value")));
    panel->assignButton()->setChecked(true);
    QCOMPARE(panel->learning(), QStringLiteral("midi"));
    QVERIFY(window.midi().enabled());  // learning MIDI turns it on
    midi({0x80, 40, 0});                // a note off is not assigned
    QVERIFY(panel->capturing());
    midi({0xb1, 7, 100});
    QVERIFY(!panel->capturing());
    QCOMPARE(panel->table()->item(0, 0)->text(), QStringLiteral("CC 7 · ch 2"));
    window.state().takeOps();
    window.state().midiFeedback();  // the first feedback pass sends the current value
    midi({0xb1, 7, 127});
    QCOMPARE(window.state().project().find("masterOpacity")->asNumber(), 1.0);
    QCOMPARE(str(window.state().takeOps().back().find("path")), QStringLiteral("masterOpacity"));
    midi({0xb0, 7, 0});  // another channel: nothing
    QCOMPARE(window.state().project().find("masterOpacity")->asNumber(), 1.0);
    // Feedback after a change from somewhere else, once.
    window.state().setCompositionValue("masterOpacity", 0.5);
    auto feedback = window.state().midiFeedback();
    QCOMPARE(feedback.size(), std::size_t(1));
    QCOMPARE(feedback[0].bytes, (Bytes{0xb1, 7, 64}));
    QVERIFY(window.state().midiFeedback().empty());
    // A note learned for the blackout toggle.
    panel->target()->setCurrentIndex(panel->target()->findData(QStringLiteral("composition/blackout")));
    panel->mode()->setCurrentIndex(panel->mode()->findData(QStringLiteral("toggle")));
    panel->assignButton()->setChecked(true);
    midi({0x90, 36, 90});
    QCOMPARE(panel->table()->item(1, 0)->text(), QStringLiteral("Note 36 · ch 1"));
    const bool before = window.state().project().find("blackout")->asBool();
    midi({0x90, 36, 90});
    midi({0x80, 36, 0});
    QCOMPARE(window.state().project().find("blackout")->asBool(), !before);
    // MIDI clock at 120 BPM: 24 pulses a beat, 49 for a tempo.
    midi({0xfa}, "Clock");
    for (int i = 0; i < 49; ++i) {
      QTest::qWait(i ? 20 : 0);
      QElapsedTimer pulse;
      pulse.start();
      while (pulse.nsecsElapsed() < (i ? 833'333 : 0)) {}  // 500 ms / 24 = 20.83 ms per pulse
      midi({0xf8}, "Clock");
    }
    const double bpm = window.state().project().find("bpm")->asNumber();
    QVERIFY2(bpm > 80 && bpm < 160, qPrintable(QString::number(bpm)));  // timer jitter on busy machines
  }

  // OSC and DMX: learned shortcuts drive parameters; other OSC goes to the Resolume address tree.
  void oscAndDmxInputs() {
    MainWindow window;
    window.show();
    ShortcutsPanel* panel = window.shortcutsPanel();
    auto osc = [&](const char* address, json::Array args) { window.handleOsc(json::Object{{"address", address}, {"args", args}}); };
    auto learn = [&](const char* source, const QString& target, const char* mode) {
      panel->source()->setCurrentIndex(panel->source()->findData(QString::fromLatin1(source)));
      panel->target()->setCurrentIndex(panel->target()->findData(target));
      panel->mode()->setCurrentIndex(panel->mode()->findData(QString::fromLatin1(mode)));
      panel->assignButton()->setChecked(true);
    };
    window.state().takeOps();
    // OSC learning: the next address is assigned; its values then drive the target.
    learn("osc", QStringLiteral("composition/masterOpacity"), "value");
    QCOMPARE(panel->learning(), QStringLiteral("osc"));
    osc("/fader/1", {0.5});
    QVERIFY(!panel->capturing());
    QCOMPARE(panel->table()->item(0, 0)->text(), QStringLiteral("/fader/1"));
    window.state().takeOps();
    osc("/fader/1", {0.25});
    QCOMPARE(window.state().project().find("masterOpacity")->asNumber(), 0.25);
    QCOMPARE(str(window.state().takeOps().back().find("path")), QStringLiteral("masterOpacity"));
    // Not a shortcut: the Resolume address tree. layer1 is the bottom layer.
    const std::string bottom = str(window.state().layersTopDown().back()->find("id")).toStdString();
    osc("/layer1/video/opacity/values", {0.3});
    QCOMPARE(window.state().layer(bottom)->find("opacity")->asNumber(), 0.3);
    for (const json::Value* layer : window.state().layersTopDown()) window.state().stopLayer(str(layer->find("id")).toStdString());
    osc("/track2/connect", {1});
    window.state().transportFrame(1.0);
    for (const json::Value* layer : window.state().layersTopDown())
      if (const json::Value* clip = window.state().clipAt(*layer, 1)) QCOMPARE(window.state().activeClip(str(layer->find("id")).toStdString()), clip->find("id")->asString());
    QVERIFY(window.oscMessages() >= 4);
    // DMX learning: the channel that moves is assigned; its value drives the layer's opacity.
    window.state().selectedLayerId = QString::fromStdString(bottom);
    panel->refreshTargets();
    learn("dmx", QStringLiteral("layer/%1/opacity").arg(QString::fromStdString(bottom)), "value");
    std::vector<std::uint8_t> universe(16, 0);
    auto dmx = [&] { window.handleDmx(json::Object{{"universe", 0}, {"data", protocol::base64Encode(universe.data(), universe.size())}}); };
    dmx();
    universe[2] = 200;
    dmx();
    QVERIFY(!panel->capturing());
    QCOMPARE(panel->table()->item(1, 0)->text(), QStringLiteral("Universe 0 · ch 3"));
    universe[2] = 255;
    dmx();
    QCOMPARE(window.state().layer(bottom)->find("opacity")->asNumber(), 1.0);
    universe[2] = 0;
    dmx();
    QCOMPARE(window.state().layer(bottom)->find("opacity")->asNumber(), 0.0);
  }

  // Toasts show each key once, like LiveEngine.onError.
  void toastsShowEachKeyOnce() {
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.toasts()->post(QStringLiteral("render:x"), QStringLiteral("Shader failed"));
    window.toasts()->post(QStringLiteral("render:x"), QStringLiteral("Shader failed"));
    window.toasts()->post(QStringLiteral("render:y"), QStringLiteral("Other problem"));
    QCOMPARE(window.toasts()->visibleMessages().size(), 2);
    const QRect toasts = window.toasts()->geometry();
    QVERIFY(window.centralWidget()->rect().contains(toasts));
    QVERIFY(toasts.right() >= window.centralWidget()->width() - 40);  // the top right corner
  }

  void projectsSaveAndOpen() {
    QTemporaryDir dir;
    MainWindow window;
    const std::string layerId = window.clipGrid()->layerAt(0);
    window.state().setLayerValue(layerId, "name", std::string("Saved layer"));
    QString error;
    const QString path = dir.filePath(QStringLiteral("show.prismvj"));
    QVERIFY2(window.saveProject(path, &error), qPrintable(error));
    window.newProject();
    QVERIFY(window.clipGrid()->layerName(0) != QStringLiteral("Saved layer"));
    QVERIFY2(window.openProject(path, &error), qPrintable(error));
    QCOMPARE(window.clipGrid()->layerName(0), QStringLiteral("Saved layer"));
    // The output setup, the DMX fixtures and the track triggers stay through
    // saving and opening, undo, and edits that rebuild the project.
    ProjectState& state = window.state();
    OutputEditor* editor = window.outputEditor();
    window.showOutputEditor();
    json::Value setup = editor->config();
    (*json::mutableObject((*json::mutableArray(*const_cast<json::Value*>(setup.find("screens"))))[0]))["name"] = "Left wall";
    state.setCompositionValue("advancedOutput", setup);
    state.setCompositionValue("dmx", json::parse(R"({"host":"127.0.0.1","lumiverses":[{"id":"L","universe":3}],"fixtures":[{"id":"bar","name":"Bar","lumiverseId":"L"}]})"));
    state.setCompositionValue("trackTriggers", json::Array{json::Object{{"id", "t"}, {"title", "Strobe"}, {"clipId", window.clipGrid()->clipAt(0, 0)}}});
    state.commitHistory();
    const auto kept = [](const ProjectState& project) {
      const json::Value &all = project.project(), *outputs = all.find("advancedOutput"), *dmx = all.find("dmx"), *triggers = all.find("trackTriggers");
      return outputs && str(outputs->find("screens")->asArray()[0].find("name")) == QLatin1String("Left wall") && dmx && dmx->find("fixtures")->asArray().size() == 1 &&
             triggers && triggers->asArray().size() == 1 && str(triggers->asArray()[0].find("title")) == QLatin1String("Strobe");
    };
    QVERIFY(kept(state));
    QVERIFY(state.addLayer(0).isEmpty());
    QVERIFY(kept(state));
    QVERIFY(state.serialized().find("advancedOutput"));  // what the engine is sent
    state.undo();
    QVERIFY(kept(state));
    QVERIFY2(window.saveProject(path, &error), qPrintable(error));
    window.newProject();
    QVERIFY(!kept(window.state()));
    QVERIFY2(window.openProject(path, &error), qPrintable(error));
    QVERIFY(kept(window.state()));
    QFile broken(dir.filePath(QStringLiteral("broken.prismvj")));
    QVERIFY(broken.open(QIODevice::WriteOnly));
    broken.write("{ not json");
    broken.close();
    QVERIFY(!window.openProject(broken.fileName(), &error));
    QVERIFY(error.contains(QStringLiteral("not a PrismVJ project")));
  }

  // ISF import (the browser's "Import from disk"): a folder's shaders, one
  // level deep, with their .vs and IMPORTED images, become effects and
  // sources; broken ones are reported; imports persist and reach the engine.
  void isfImportRegistersShaders() {
    QTemporaryDir dir;
    const auto write = [&](const QString& name, const QByteArray& text) {
      QDir().mkpath(QFileInfo(dir.filePath(name)).absolutePath());
      QFile file(dir.filePath(name));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(text);
    };
    write(QStringLiteral("Tint_Blue.fs"), R"(/*{ "CATEGORIES": ["Color"], "IMPORTED": [{ "NAME": "logo", "PATH": "logo.png" }, { "NAME": "far", "PATH": "../outside.png" }],
      "INPUTS": [{ "NAME": "inputImage", "TYPE": "image" }, { "NAME": "amount", "TYPE": "float", "DEFAULT": 0.5 }] }*/
      void main() { gl_FragColor = IMG_THIS_PIXEL(inputImage) * amount + IMG_NORM_PIXEL(logo, vec2(0.5)); })");
    QImage logo(4, 4, QImage::Format_RGBA8888);
    logo.fill(Qt::red);
    QVERIFY(logo.save(dir.filePath(QStringLiteral("logo.png"))));
    write(QStringLiteral("more/Waves.fs"), R"(/*{ "INPUTS": [{ "NAME": "speed", "TYPE": "float" }] }*/
      varying vec2 uv; void main() { gl_FragColor = vec4(uv, speed, 1.0); })");
    write(QStringLiteral("more/Waves.vs"), "varying vec2 uv; void main() { vv_vertShaderInit(); uv = isf_FragNormCoord; }");
    write(QStringLiteral("Fade.fs"), R"(/*{ "INPUTS": [{ "NAME": "startImage", "TYPE": "image" }, { "NAME": "endImage", "TYPE": "image" }] }*/
      void main() { gl_FragColor = mix(IMG_THIS_PIXEL(startImage), IMG_THIS_PIXEL(endImage), progress); })");
    write(QStringLiteral("Broken.fs"), "void main() {}");
    write(QStringLiteral(".hidden/Skip.fs"), "/*{}*/ void main() {}");

    EffectBrowser browser(nullptr, logic::Registry::Kind::Effect);
    const auto results = browser.importShaders({dir.path()});
    QCOMPARE(results.size(), std::size_t(4));
    const auto& registry = logic::Registry::instance();
    const json::Value* tint = registry.definition(logic::Registry::Kind::Effect, "isf:tint-blue");
    QVERIFY(tint);
    QCOMPARE(QString::fromStdString(tint->find("category")->asString()), QStringLiteral("Color"));
    const json::Value* assets = tint->find("isf")->find("assets");
    QVERIFY(assets && assets->isObject());
    QVERIFY(assets->find("logo.png") && assets->find("logo.png")->asString().rfind("data:image/png;base64,", 0) == 0);
    QVERIFY(!assets->find("../outside.png"));  // only images inside the shader's folder
    QVERIFY(registry.definition(logic::Registry::Kind::Source, "isf:waves"));
    QVERIFY(registry.definition(logic::Registry::Kind::Transition, "isf:fade"));
    QVERIFY(browser.status()->text().contains(QStringLiteral("Imported 3 shader(s).")));
    QVERIFY(browser.status()->text().contains(QStringLiteral("Broken.fs: Not an ISF shader")));
    QVERIFY(browser.status()->text().contains(QStringLiteral("Fade.fs is a transition")));
    QCOMPARE(browser.tree()->currentItem()->toolTip(0), QStringLiteral("isf:tint-blue"));
    QVERIFY(browser.removeButton()->isEnabled());
    QCOMPARE(QSettings().value(QStringLiteral("isf/sources")).toStringList(), QStringList{QFileInfo(dir.path()).absoluteFilePath()});
    const json::Value body = IsfLibrary::instance().defineBody();
    QCOMPARE(body.find("definitions")->asArray().size(), std::size_t(3));

    // A live engine gets them when it connects.
    const QString binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    if (!binary.isEmpty() && QFileInfo::exists(binary)) {
      MainWindow window;
      EngineConnection::Options options;
      options.binary = binary;
      options.adapter = QStringLiteral("software");
      options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
      QString error;
      QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
      QString problem;
      json::Value removed;
      // fx.define went out before project.load; fx.remove proves it arrived.
      json::Array ids;
      ids.push_back(std::string("isf:tint-blue"));
      ids.push_back(std::string("isf:waves"));
      removed = window.engine().requestSync(protocol::Command::FxRemove, json::Object{{"ids", ids}}, &problem);
      QVERIFY2(removed.find("removed") && removed.find("removed")->asArray().size() == 2, json::serialize(removed).c_str());
    }

    // Remove: the registry forgets it; the folder stays while others remain.
    browser.removeButton()->click();
    QVERIFY(!registry.definition(logic::Registry::Kind::Effect, "isf:tint-blue"));
    QVERIFY(!IsfLibrary::instance().imported(QStringLiteral("isf:tint-blue")));
    IsfLibrary::instance().remove(QStringLiteral("isf:waves"));
    IsfLibrary::instance().remove(QStringLiteral("isf:fade"));
    QVERIFY(QSettings().value(QStringLiteral("isf/sources")).toStringList().isEmpty());
  }

  // The online ISF library against a local stand-in for editor.isf.video and
  // Cloudinary: search with sort and category, thumbnails, type filter, paging,
  // installing (with a bundled image) into the browsers, and uninstalling.
  void isfOnlineSearchesAndInstalls() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QImage png(4, 4, QImage::Format_RGBA8888);
    png.fill(Qt::green);
    QByteArray pngBytes;
    { QBuffer buffer(&pngBytes); buffer.open(QIODevice::WriteOnly); png.save(&buffer, "PNG"); }
    const QByteArray effectId = "0123456789abcdef01234567", mixId = "fedcba9876543210fedcba98";
    const QByteArray fragment = R"(/*{ "CREDIT": "by someone", "INPUTS": [{ "NAME": "inputImage", "TYPE": "image" }], "IMPORTED": { "logo": { "PATH": "logo.png" } } }*/
void main() { gl_FragColor = IMG_THIS_PIXEL(inputImage) + IMG_NORM_PIXEL(logo, vec2(0.5)); })";
    QStringList requests;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
      QTcpSocket* socket = server.nextPendingConnection();
      connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
        const QByteArray head = socket->readAll();
        const QString target = QString::fromLatin1(head.split(' ').value(1));
        requests << target;
        const QUrl url(QStringLiteral("http://x") + target);
        QByteArray body, type = "application/json";
        int status = 200;
        json::Object shader{{"id", effectId.toStdString()}, {"title", "Glow Logo"}, {"username", "pixelartist"}, {"stars", json::Array{1, 2, 3}},
                            {"thumbnailCloudinaryId", "thumb1"}, {"rawFragmentSource", fragment.toStdString()}};
        json::Object mix{{"id", mixId.toStdString()}, {"title", "Wipe"}, {"rawFragmentSource", R"(/*{ "INPUTS": [{ "NAME": "startImage", "TYPE": "image" }, { "NAME": "endImage", "TYPE": "image" }] }*/ void main() {})"}};
        if (url.path() == QLatin1String("/api/search")) {
          const QUrlQuery query(url);
          const bool second = query.queryItemValue(QStringLiteral("from")) == QLatin1String("18");
          json::Array shaders;
          if (second) shaders.push_back(json::Object{{"_id", "aaaaaaaaaaaaaaaaaaaaaaaa"}, {"title", "Page Two"}, {"rawFragmentSource", "/*{}*/ void main() {}"}});
          else { shaders.push_back(shader); shaders.push_back(mix); shaders.push_back(json::Object{{"id", "../../etc"}, {"title", "Bad id"}}); }
          body = QByteArray::fromStdString(json::serialize(json::Object{{"shaders", shaders}, {"numberOfResults", 19}}));
        } else if (url.path() == QStringLiteral("/api/shaders/") + QString::fromLatin1(effectId)) {
          json::Object full = shader;
          full["images"] = json::Array{json::Object{{"name", "logo"}, {"cloudinaryId", "logoimg"}}, json::Object{{"name", "bad name"}, {"cloudinaryId", "x"}}};
          full["user"] = json::Object{{"username", "pixelartist"}};
          body = QByteArray::fromStdString(json::serialize(full));
        } else if (url.path() == QLatin1String("/img/c_fill,h_126,w_180/thumb1.jpg") || url.path() == QLatin1String("/img/logoimg")) {
          body = pngBytes;
          type = "image/png";
        } else {
          status = 404;
        }
        socket->write("HTTP/1.1 " + QByteArray::number(status) + (status == 200 ? " OK" : " Not Found") + "\r\nContent-Type: " + type + "\r\nContent-Length: " +
                      QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        socket->disconnectFromHost();
      });
    });
    const QString base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    qputenv("PRISM_ISF_API", (base + QStringLiteral("/api")).toUtf8());
    qputenv("PRISM_ISF_IMAGES", (base + QStringLiteral("/img")).toUtf8());
    const auto restore = qScopeGuard([] { qunsetenv("PRISM_ISF_API"); qunsetenv("PRISM_ISF_IMAGES"); });

    IsfLibraryDialog dialog;
    QSignalSpy installed(&dialog, &IsfLibraryDialog::installed);
    dialog.query()->setText(QStringLiteral("glow logo"));
    dialog.search();
    QTRY_VERIFY_WITH_TIMEOUT(!dialog.loading(), 10000);
    QCOMPARE(dialog.results()->count(), 2);  // the bad id is dropped
    QVERIFY(dialog.results()->item(0)->text().contains(QStringLiteral("[FX] Glow Logo")));
    QVERIFY(dialog.results()->item(0)->text().contains(QStringLiteral("pixelartist · ★ 3")));
    QVERIFY(dialog.results()->item(1)->text().contains(QStringLiteral("[MIX] Wipe")));
    QVERIFY(dialog.status()->text().contains(QStringLiteral("19 shader(s)")));
    const QUrlQuery sent(QUrl(QStringLiteral("http://x") + requests.first()));
    QCOMPARE(sent.queryItemValue(QStringLiteral("q"), QUrl::FullyDecoded), QStringLiteral("glow logo"));
    QCOMPARE(sent.queryItemValue(QStringLiteral("sort"), QUrl::FullyDecoded), QStringLiteral("Popularity \u2193"));
    QCOMPARE(sent.queryItemValue(QStringLiteral("from")), QStringLiteral("0"));
    QTRY_VERIFY_WITH_TIMEOUT(!dialog.results()->item(0)->icon().isNull(), 10000);  // the thumbnail
    dialog.kindFilter()->setCurrentIndex(dialog.kindFilter()->findData(QStringLiteral("effect")));
    QVERIFY(dialog.results()->item(1)->isHidden());
    dialog.kindFilter()->setCurrentIndex(0);
    dialog.search(false);  // "Load more"
    QTRY_VERIFY_WITH_TIMEOUT(!dialog.loading(), 10000);
    QCOMPARE(dialog.results()->count(), 3);

    dialog.install(0);
    QTRY_COMPARE_WITH_TIMEOUT(installed.count(), 1, 10000);
    QCOMPARE(installed.first().first().toString(), QStringLiteral("isf:web-0123456789abcdef01234567"));
    const json::Value* definition = logic::Registry::instance().definition(logic::Registry::Kind::Effect, "isf:web-0123456789abcdef01234567");
    QVERIFY(definition);
    QCOMPARE(QString::fromStdString(definition->find("credit")->asString()), QStringLiteral("by someone"));
    QCOMPARE(QString::fromStdString(definition->find("link")->asString()), QStringLiteral("https://editor.isf.video/shaders/0123456789abcdef01234567"));
    QVERIFY(definition->find("isf")->find("assets")->find("logo")->asString().rfind("data:image/png;base64,", 0) == 0);
    const QDir folder(QDir(IsfLibrary::instance().online().libraryDir()).filePath(QString::fromLatin1(effectId)));
    QVERIFY(folder.exists(QStringLiteral("shader.fs")) && folder.exists(QStringLiteral("logo.png")) && folder.exists(QStringLiteral("meta.json")));
    QVERIFY(dialog.results()->item(0)->text().contains(QStringLiteral("Installed")));
    // Installed shaders come back from the library folder.
    const auto library = IsfLibrary::instance().online().library();
    QCOMPARE(library.size(), std::size_t(1));
    QCOMPARE(library.front().name, QStringLiteral("Glow Logo"));
    // An unknown shader is a clear error; uninstalling removes the folder.
    QString error;
    bool done = false;
    IsfLibrary::instance().installOnline(QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbb"), [&](const IsfLibrary::Result& result) { error = result.error; done = true; });
    QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
    QCOMPARE(error, QStringLiteral("That shader is no longer on editor.isf.video."));
    IsfLibrary::instance().remove(QStringLiteral("isf:web-0123456789abcdef01234567"));
    QVERIFY(!folder.exists());
    QVERIFY(!logic::Registry::instance().definition(logic::Registry::Kind::Effect, "isf:web-0123456789abcdef01234567"));
  }

  // A real engine renders the default project (plasma sources) into the
  // program monitor; an opacity edit reaches the rendered frames.
  void liveMonitorShowsTheEngineOutput() {
    const QString binary = qEnvironmentVariable("PRISM_ENGINE_PATH");
    if (binary.isEmpty() || !QFileInfo::exists(binary)) QSKIP("PRISM_ENGINE_PATH is not set");
    MainWindow window;
    window.resize(1360, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    EngineConnection::Options options;
    options.binary = binary;
    options.adapter = qEnvironmentVariable("PRISM_ENGINE_ADAPTER", QStringLiteral("software"));
    options.shaderCache = qEnvironmentVariable("PRISM_ENGINE_SHADER_CACHE");
    options.catalog = QStringLiteral(PRISM_SOURCE_CATALOG);
    QString error;
    QVERIFY2(window.connectEngine(options, &error), qPrintable(error));
    QVERIFY(window.engine().connected());
    // On a real window system the frames come through shared GPU textures.
    const bool textures = QGuiApplication::platformName() == QLatin1String("windows") && options.adapter != QLatin1String("software");
    QCOMPARE(window.monitorTransport(), textures ? QStringLiteral("texture") : QStringLiteral("ring"));
    QTRY_VERIFY_WITH_TIMEOUT(window.monitor()->framesShown() >= 3, 30000);
    QImage frame = window.monitor()->image();
    QCOMPARE(frame.size(), QSize(1280, 720));
    auto brightness = [](const QImage& image) {
      qint64 sum = 0;
      for (int y = 0; y < image.height(); y += 16)
        for (int x = 0; x < image.width(); x += 16) { const QRgb p = image.pixel(x, y); sum += qRed(p) + qGreen(p) + qBlue(p); }
      return sum;
    };
    QVERIFY2(brightness(frame) > 0, "the default project plays generator clips");
    // The clip bank fills with pictures; the selected clip shows in the preview monitor.
    const QString first = QString::fromStdString(window.clipGrid()->clipAt(0, 0)), second = QString::fromStdString(window.clipGrid()->clipAt(0, 1));
    QTRY_VERIFY_WITH_TIMEOUT(window.clipGrid()->hasThumbnail(first) && window.clipGrid()->hasThumbnail(second), 30000);
    QCOMPARE(window.clipGrid()->thumbnail(first).size(), QSize(171, 96));
    QTest::mouseClick(window.clipGrid()->viewport(), Qt::LeftButton, {}, window.clipGrid()->partRect(0, ClipGrid::Part::SlotName, 1).center());
    QTRY_VERIFY_WITH_TIMEOUT(!window.monitors()->preview()->picture().isNull(), 10000);
    // An effect clicked in the browser shows over the composition, without being added.
    {
      const std::string project = json::serialize(window.state().serialized());
      QTreeWidget* tree = window.browser()->videoEffects()->tree();
      emit tree->itemClicked(tree->findItems(QStringLiteral("Black & White"), Qt::MatchExactly).first(), 0);
      QVERIFY(window.monitors()->preview()->picture().isNull());
      QTRY_VERIFY_WITH_TIMEOUT(!window.monitors()->preview()->picture().isNull(), 10000);
      QCOMPARE(json::serialize(window.state().serialized()), project);
      // No colour left of the blue plasma, once the shader is compiled.
      const auto grey = [&] {
        const QImage shown = window.monitors()->preview()->picture();
        int found = 0, all = 0;
        for (int y = 0; y < shown.height(); y += 8) for (int x = 0; x < shown.width(); x += 8) { const QRgb p = shown.pixel(x, y); ++all; found += std::abs(qRed(p) - qGreen(p)) < 24 && std::abs(qGreen(p) - qBlue(p)) < 24; }
        return found > all * 0.95;
      };
      QTRY_VERIFY_WITH_TIMEOUT(grey(), 20000);
      QTest::mouseClick(window.clipGrid()->viewport(), Qt::LeftButton, {}, window.clipGrid()->partRect(0, ClipGrid::Part::SlotName, 1).center());
    }
    // PRISM_UI_SCREENSHOT=<file.png>: a picture of the shell with live output, for review.
    if (const QString shot = qEnvironmentVariable("PRISM_UI_SCREENSHOT"); !shot.isEmpty()) {
      const QSize size = QSize(qEnvironmentVariable("PRISM_UI_SCREENSHOT_SIZE", QStringLiteral("1360x900")).section(QLatin1Char('x'), 0, 0).toInt(), qEnvironmentVariable("PRISM_UI_SCREENSHOT_SIZE", QStringLiteral("1360x900")).section(QLatin1Char('x'), 1, 1).toInt());
      window.resize(size);
      QTest::qWait(8000);  // every thumbnail
      QVERIFY(window.grab().save(shot));
      window.inspector()->showTab(Inspector::Composition);
      window.inspector()->compositionProperties()->setSectionOpen("dashboard", true);
      window.inspector()->clipProperties()->setSectionOpen("dashboard", true);
      QVERIFY(window.inspector()->clipEffects()->add(QStringLiteral("threshold")));
      window.browser()->showTab(BrowserPanel::Control);
      QTest::qWait(300);
      QVERIFY(window.grab().save(QString(shot).replace(QStringLiteral(".png"), QStringLiteral("-layer.png"))));
      window.inspector()->showTab(Inspector::Composition);
    }
    // Every layer at opacity 0: the output goes black once the engine has the new project.
    for (const json::Value* layer : window.state().layersTopDown()) window.state().setLayerValue(str(layer->find("id")).toStdString(), "opacity", 0.0);
    // They go out as a project.patch, not a new project.load.
    std::uint64_t loads = window.projectLoads();
    const std::uint64_t patches = window.patchesSent();
    QTRY_VERIFY_WITH_TIMEOUT(window.patchesSent() > patches, 2000);
    QTRY_VERIFY_WITH_TIMEOUT(brightness(window.monitor()->image()) == 0, 15000);
    QCOMPARE(window.projectLoads(), loads);

    // Pro DJ Link through the engine: fake player packets over UDP on local ports.
    ProLinkPanel* panel = window.prolinkPanel();
    const int base = 45000 + static_cast<int>(QRandomGenerator::global()->bounded(2000));
    panel->startOptions = json::parse(QStringLiteral(R"({"ports":{"announce":%1,"beat":%2,"status":%3,"db":1},"bindAddress":"127.0.0.1","lookups":false,
      "interfaces":[["test",[{"family":"IPv4","address":"127.0.0.1","netmask":"255.255.255.0","mac":"02:00:00:00:00:01","internal":false}]]]})")
                                          .arg(base).arg(base + 1).arg(base + 2).toStdString());
    panel->numberBox()->setValue(5);
    panel->joinBox()->setChecked(true);
    QTRY_VERIFY_WITH_TIMEOUT(panel->status()->text().contains(QStringLiteral("Waiting")), 5000);
    QUdpSocket player;
    QVERIFY(player.bind(QHostAddress::LocalHost, 0));
    const auto announce = logic::makeAnnounce(2, "CDJ-3000", {2, 0, 0, 0, 0, 2}, "127.0.0.1");
    player.writeDatagram(reinterpret_cast<const char*>(announce.data()), static_cast<qint64>(announce.size()), QHostAddress::LocalHost, static_cast<quint16>(base));
    QTRY_VERIFY_WITH_TIMEOUT(panel->status()->text().contains(QStringLiteral("On the network at 127.0.0.1")), 5000);
    player.writeDatagram(statusPacket(2, 33, 12800), QHostAddress::LocalHost, static_cast<quint16>(base + 2));
    QTRY_VERIFY_WITH_TIMEOUT(panel->players()->rowCount() == 1, 5000);
    QCOMPARE(panel->players()->item(0, 1)->text(), QStringLiteral("CDJ-3000"));
    QTRY_COMPARE_WITH_TIMEOUT(panel->players()->item(0, 3)->text(), QStringLiteral("128.00"), 5000);
    player.writeDatagram(beatPacket(2, 12800, 3), QHostAddress::LocalHost, static_cast<quint16>(base + 1));
    QTRY_VERIFY_WITH_TIMEOUT(panel->beat()->text().startsWith(QStringLiteral("● 3/4 · 128.0 BPM")), 5000);
    panel->joinBox()->setChecked(false);
    QTRY_COMPARE_WITH_TIMEOUT(panel->players()->rowCount(), 0, 5000);
    QCOMPARE(panel->status()->text(), QStringLiteral("Not on the network"));

    // Back to full opacity, then a threshold effect whose high colour is black
    // on every layer: the engine renders the inserted effects black.
    for (const json::Value* layer : window.state().layersTopDown()) window.state().setLayerValue(str(layer->find("id")).toStdString(), "opacity", 1.0);
    QTRY_VERIFY_WITH_TIMEOUT(brightness(window.monitor()->image()) > 0, 15000);
    // A Solid Color clip placed and triggered on the bottom layer, everything else stopped:
    // the engine renders its colour (#ff6a38).
    {
      for (const json::Value* layer : window.state().layersTopDown()) window.state().stopLayer(str(layer->find("id")).toStdString());
      const std::string bottom = str(window.state().layersTopDown().back()->find("id")).toStdString();
      QString problem;
      const std::string solid = window.state().placeSource(bottom, window.state().columns() - 1, "solid", &problem);
      QVERIFY2(!solid.empty(), qPrintable(problem));
      window.state().trigger(bottom, solid, 0);
      auto orange = [&] {
        const QImage image = window.monitor()->image();
        if (image.isNull()) return false;
        const QRgb p = image.pixel(image.width() / 2, image.height() / 2);
        return std::abs(qRed(p) - 0xff) <= 3 && std::abs(qGreen(p) - 0x6a) <= 3 && std::abs(qBlue(p) - 0x38) <= 3;
      };
      QTRY_VERIFY_WITH_TIMEOUT(orange(), 15000);
      // An animation holding the layer's opacity at 0.5: transport.frame params, half the colour.
      {
        const json::Value mode("timeline");
        const json::Value opacityParam = logic::ownerParam("layer", *window.state().layer(bottom), "opacity");
        json::Object half = logic::createAnimation(&mode, &opacityParam).asObject();
        half["min"] = 0.5;
        half["max"] = 0.5;
        window.state().setAnimation(ProjectState::layerPath(bottom), "opacity", half);
        auto dimmed = [&] {
          const QRgb p = window.monitor()->image().pixel(window.monitor()->image().width() / 2, window.monitor()->image().height() / 2);
          return std::abs(qRed(p) - 0x80) <= 4 && std::abs(qGreen(p) - 0x35) <= 4 && std::abs(qBlue(p) - 0x1c) <= 4;
        };
        QTRY_VERIFY_WITH_TIMEOUT(dimmed(), 15000);
        QCOMPARE(window.state().layer(bottom)->find("opacity")->asNumber(), 1.0);
        window.state().setAnimation(ProjectState::layerPath(bottom), "opacity", json::Value());
        QTRY_VERIFY_WITH_TIMEOUT(orange(), 15000);
        // In a group at opacity 0.5: half the colour again, through the engine's groups.
        QCOMPARE(window.state().createGroup(bottom), QString());
        const std::string group = window.state().groupOf(bottom);
        QVERIFY(!group.empty());
        window.state().setGroupValue(group, "opacity", 0.5);
        QTRY_VERIFY_WITH_TIMEOUT(dimmed(), 15000);
        QCOMPARE(window.state().ungroup(group), QString());
        QTRY_VERIFY_WITH_TIMEOUT(orange(), 15000);
        // Grouping is structural (two project.loads); patches again from here.
        QTest::qWait(200);
        loads = window.projectLoads();
      }
      // A clip effect on it (threshold to blue both ways): the engine renders it blue.
      const std::string path = window.state().clipPath(bottom, solid);
      const std::string fx = window.state().addEffect(path, "threshold", &problem);
      QVERIFY2(!fx.empty(), qPrintable(problem));
      window.state().setEffectParam(path, fx, "low", std::string("#0000ff"));
      window.state().setEffectParam(path, fx, "high", std::string("#0000ff"));
      auto blue = [&] {
        const QRgb p = window.monitor()->image().pixel(window.monitor()->image().width() / 2, window.monitor()->image().height() / 2);
        return qRed(p) <= 3 && qGreen(p) <= 3 && qBlue(p) >= 250;
      };
      QTRY_VERIFY_WITH_TIMEOUT(blue(), 15000);
      window.state().removeEffect(path, fx);
      QTRY_VERIFY_WITH_TIMEOUT(orange(), 15000);
      QCOMPARE(window.projectLoads(), loads);
      // A still image from the files browser: media.prepare, then the engine renders it.
      QTemporaryDir media;
      QImage still(320, 180, QImage::Format_RGB32);
      still.fill(QColor(0x22, 0xaa, 0x44));
      QVERIFY(still.save(media.filePath(QStringLiteral("green.png"))));
      window.state().selectedLayerId = QString::fromStdString(bottom);
      const int column = window.state().firstEmptySlot(bottom);
      window.addFile(media.filePath(QStringLiteral("green.png")));
      const json::Value* imageClip = window.state().clipAt(*window.state().layer(bottom), column);
      QVERIFY(imageClip);
      const QString imageId = str(imageClip->find("id"));
      QTRY_VERIFY_WITH_TIMEOUT(window.preparedMedia().contains(imageId), 15000);
      window.state().trigger(bottom, imageId.toStdString(), 0);
      auto green = [&] {
        const QRgb p = window.monitor()->image().pixel(window.monitor()->image().width() / 2, window.monitor()->image().height() / 2);
        return std::abs(qRed(p) - 0x22) <= 3 && std::abs(qGreen(p) - 0xaa) <= 3 && std::abs(qBlue(p) - 0x44) <= 3;
      };
      QTRY_VERIFY_WITH_TIMEOUT(green(), 15000);
      QCOMPARE(window.projectLoads(), loads);
      // OSC over UDP into the engine's osc.input: the composition fades out and back.
      {
        QString oscError;
        const json::Value input = window.engine().requestSync(protocol::Command::OscInput, json::Object{{"port", 0}, {"bindAddress", "127.0.0.1"}}, &oscError);
        QVERIFY2(oscError.isEmpty(), qPrintable(oscError));
        const auto port = static_cast<quint16>(input.find("port")->asNumber());
        QUdpSocket sender;
        auto send = [&](double value) {
          const auto packet = logic::encodeOSC(json::Value("/composition/video/fadeout/values"), json::Array{value});
          sender.writeDatagram(reinterpret_cast<const char*>(packet.data()), static_cast<qint64>(packet.size()), QHostAddress::LocalHost, port);
        };
        send(0);
        QTRY_VERIFY_WITH_TIMEOUT(brightness(window.monitor()->image()) == 0, 15000);
        send(1);
        QTRY_VERIFY_WITH_TIMEOUT(green(), 15000);
        QVERIFY(window.oscMessages() >= 2);
        window.engine().requestSync(protocol::Command::OscInput, json::Object{{"enabled", false}}, &oscError);
        QTest::qWait(200);
        loads = window.projectLoads();  // OSC control sends the project whole
      }
    }
    for (const json::Value* layer : window.state().layersTopDown()) {
      const std::string id = str(layer->find("id")).toStdString();
      QString problem;
      const std::string effect = window.state().addEffect(ProjectState::layerPath(id), "threshold", &problem);
      QVERIFY2(!effect.empty(), qPrintable(problem));
      window.state().setEffectParam(ProjectState::layerPath(id), effect, "high", std::string("#000000"));
    }
    QTRY_VERIFY_WITH_TIMEOUT(brightness(window.monitor()->image()) == 0, 15000);
    QCOMPARE(window.projectLoads(), loads);
    QVERIFY(window.toasts()->visibleMessages().isEmpty());
    // Texture slots come back: the engine published frames and rarely found all three held.
    QString stateError;
    const json::Value state = window.engine().requestSync(protocol::Command::TestState, json::Object{}, &stateError);
    if (window.monitorTransport() == QLatin1String("texture") && stateError.isEmpty() && state.find("monitor")) {
      const double frames = state.find("monitor")->find("frames")->asNumber(), skipped = state.find("monitor")->find("skipped")->asNumber();
      QVERIFY2(frames >= window.monitor()->framesShown() && skipped <= frames / 4, qPrintable(QStringLiteral("frames %1, skipped %2").arg(frames).arg(skipped)));
    }
  }
};

QTEST_MAIN(UiTests)
#include "ui_tests.moc"
