// Qt UI tests for the stage 3A shell (docs/cpp-port-plan.md): the layout
// rules of tests/ui/reference-layout.spec.js and workspace.spec.js re-expressed
// against the widgets, the clip bank and inspector against the project and
// transport, and a live program monitor fed by a real engine
// (PRISM_ENGINE_PATH; skipped without it).
#include <QBuffer>
#include <QDataStream>
#include <QHeaderView>
#include <QScrollArea>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QRandomGenerator>
#include <QToolButton>
#include <QUdpSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrlQuery>
#include <QtTest>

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
#include "main_window.h"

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
QPoint cellCenter(ClipGrid* grid, int row, int column) { return grid->visualItemRect(grid->item(row, column)).center(); }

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
  }

  // reference-layout / workspace: the monitor and inspector sit side by side
  // above the clip bank, nothing overlaps, and the minimum size keeps every pane.
  void layoutKeepsMonitorInspectorAndClipBankApart() {
    for (const QSize size : {QSize(1360, 900), QSize(1920, 1080), QSize(800, 500)}) {
      MainWindow window;
      window.resize(size);
      window.show();
      QVERIFY(QTest::qWaitForWindowExposed(&window));
      QWidget* central = window.centralWidget();
      // The inspector's visible pane: its content scrolls behind it, vertically only.
      auto* pane = window.findChild<QScrollArea*>(QStringLiteral("inspectorScroll"));
      QVERIFY(pane && window.inspector()->width() <= pane->viewport()->width());
      const QRect monitor = inCentral(window.monitor(), central), inspector = inCentral(pane, central), grid = inCentral(window.clipGrid(), central);
      const QString where = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
      QVERIFY2(window.monitor()->isVisible() && window.inspector()->isVisible() && window.clipGrid()->isVisible(), qPrintable(where));
      QVERIFY2(monitor.width() >= 160 && monitor.height() >= 90, qPrintable(where));
      QVERIFY2(inspector.width() >= 220, qPrintable(where));
      QVERIFY2(grid.height() >= 120, qPrintable(where));
      QVERIFY2(!monitor.intersects(inspector) && !monitor.intersects(grid) && !inspector.intersects(grid), qPrintable(where));
      QVERIFY2(monitor.right() < inspector.left(), qPrintable(where));
      QVERIFY2(monitor.bottom() < grid.top() && inspector.bottom() < grid.top(), qPrintable(where));
      QVERIFY2(central->rect().contains(monitor) && central->rect().contains(inspector) && central->rect().contains(grid), qPrintable(where));
      QVERIFY(!window.mainSplitter()->childrenCollapsible() && !window.topSplitter()->childrenCollapsible());
      QCOMPARE(window.mainSplitter()->count(), 2);  // toasts float above, they are not a pane
    }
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
    // The split is kept as a proportion: the new window may be a different height.
    auto share = [](const QList<int>& s) { return double(s.value(0)) / std::max(1, s.value(0) + s.value(1)); };
    QVERIFY2(std::abs(share(again.mainSplitter()->sizes()) - share(sizes)) < 0.03,
             qPrintable(QStringLiteral("%1 vs %2").arg(share(again.mainSplitter()->sizes())).arg(share(sizes))));
    QVERIFY(std::abs(share(sizes) - 0.5) < 0.03);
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
      QCOMPARE(grid->verticalHeaderItem(row)->text(), str(layers[static_cast<std::size_t>(row)]->find("name")));
      for (int column = 0; column < grid->columnCount(); ++column) {
        const json::Value* clip = window.state().clipAt(*layers[static_cast<std::size_t>(row)], column);
        QCOMPARE(grid->item(row, column)->text(), clip ? str(clip->find("name")) : QString());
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
    QCOMPARE(grid->item(cells.row, cells.clipColumn)->data(Qt::AccessibleDescriptionRole).toString(), QStringLiteral("playing"));
    QCOMPARE(window.state().selectedLayerId.toStdString(), layerId);
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, {}, cellCenter(grid, cells.row, cells.emptyColumn));
    window.state().transportFrame(2.0);
    QCOMPARE(window.state().activeClip(layerId), std::string());
    grid->refreshPlayback();
    QCOMPARE(grid->item(cells.row, cells.clipColumn)->data(Qt::AccessibleDescriptionRole).toString(), QStringLiteral("loaded"));
  }

  // The inspector shows the selected layer and writes its edits to the project.
  void inspectorEditsTheSelectedLayer() {
    MainWindow window;
    window.show();
    ClipGrid* grid = window.clipGrid();
    Inspector* inspector = window.inspector();
    const std::string layerId = grid->layerAt(1);
    QTest::mouseClick(grid->verticalHeader()->viewport(), Qt::LeftButton, {}, QPoint(10, grid->verticalHeader()->sectionViewportPosition(1) + 10));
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
    QTest::mouseClick(grid->verticalHeader()->viewport(), Qt::LeftButton, {}, QPoint(10, grid->verticalHeader()->sectionViewportPosition(0) + 10));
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
      QCOMPARE(window.clipGrid()->item(0, column)->text(), clip ? str(clip->find("name")) : QString());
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
    auto names = [&] { QStringList out; for (int row = 0; row < grid->rowCount(); ++row) out << grid->verticalHeaderItem(row)->text(); return out; };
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
    QTest::mouseClick(window.clipGrid()->verticalHeader()->viewport(), Qt::LeftButton, {},
                      QPoint(10, window.clipGrid()->verticalHeader()->sectionViewportPosition(2) + 10));
    QCOMPARE(stack->list()->count(), 0);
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
    QVERIFY(!window.prolinkDock()->isVisible());  // until the View menu shows it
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
    QCOMPARE(grid->item(cells.row, cells.emptyColumn)->text(), QStringLiteral("Solid Color"));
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
    QCOMPARE(grid->item(cells.row, cells.emptyColumn)->text(), QString());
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
    QCOMPARE(inspector->clipName()->text(), grid->item(cells.row, cells.clipColumn)->text());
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
    QCOMPARE(grid->item(cells.row, cells.clipColumn)->text(), QStringLiteral("Big bars"));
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
    QTest::mouseClick(window.clipGrid()->verticalHeader()->viewport(), Qt::LeftButton, {}, QPoint(10, window.clipGrid()->verticalHeader()->sectionViewportPosition(0) + 10));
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
      QTest::mouseClick(window.clipGrid()->verticalHeader()->viewport(), Qt::LeftButton, {}, QPoint(10, window.clipGrid()->verticalHeader()->sectionViewportPosition(row) + 10));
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
    const QColor plain = window.clipGrid()->item(0, 3)->background().color();
    state.setClipValue(layerId, clipId, "labelColor", "#ff0000");
    QVERIFY(window.clipGrid()->item(0, 3)->background().color().red() > plain.red() + 60);
    state.setClipValue(layerId, clipId, "labelColor", json::Value());
    QCOMPARE(window.clipGrid()->item(0, 3)->background().color(), plain);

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
    QVERIFY(pick(layer, "param:transitionMode", QStringLiteral("Wipe right")));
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
    QVERIFY(pick(layer, "dialTarget:3", QStringLiteral("Nothing")));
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
    QCOMPARE(grid->verticalHeaderItem(0)->text(), QStringLiteral("Group 1 › ") + topName);
    { std::unique_ptr<QMenu> menu(grid->layerMenu(0)); QVERIFY(!menu->findChild<QAction*>(QStringLiteral("groupJoin"))->isEnabled()); }
    run(1, "groupJoin");  // the group of the row above
    QCOMPARE(window.state().groupOf(second), group);
    // The Group section of a grouped layer.
    QTest::mouseClick(grid->verticalHeader()->viewport(), Qt::LeftButton, {}, QPoint(10, grid->verticalHeader()->sectionViewportPosition(rowOf(second)) + 10));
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
    QCOMPARE(grid->verticalHeaderItem(rowOf(top))->text(), topName);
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
    drag({900, 500}, {210, 500});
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
    QVERIFY(window.clipGrid()->verticalHeaderItem(0)->text() != QStringLiteral("Saved layer"));
    QVERIFY2(window.openProject(path, &error), qPrintable(error));
    QCOMPARE(window.clipGrid()->verticalHeaderItem(0)->text(), QStringLiteral("Saved layer"));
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
    // PRISM_UI_SCREENSHOT=<file.png>: a picture of the shell with live output, for review.
    if (const QString shot = qEnvironmentVariable("PRISM_UI_SCREENSHOT"); !shot.isEmpty()) {
      QTest::qWait(500);
      QVERIFY(window.grab().save(shot));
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
