// prism-ui: the Qt 6 shell (docs/cpp-port-plan.md, stage 3).
//
//   prism-ui [--engine <prism-engine>] [--adapter hardware|software] [--catalog <fx-catalog.json>]
//            [--profile <folder>] [--headless] [--smoke-test] [project.prismvj]
//
// Automated launches (see startup.h) keep the window hidden and never show a
// dialog: problems go to <profile>/logs/prism-ui.log and the exit code.
// --smoke-test starts the engine, waits for live program frames and exits
// 0 (with a JSON line on stdout) or 2; the packaged build is checked with it.
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QSettings>
#include <QTimer>

#include <cstdio>

#include "main_window.h"
#include "preferences.h"
#include "project_state.h"
#include "startup.h"
#include "theme.h"

namespace {
QString firstExisting(const QStringList& candidates) {
  for (const QString& path : candidates)
    if (!path.isEmpty() && QFileInfo::exists(path)) return QFileInfo(path).absoluteFilePath();
  return {};
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QApplication::setOrganizationName(QStringLiteral("PrismVJ"));
  QApplication::setApplicationName(QStringLiteral("prism-ui"));
  QApplication::setApplicationVersion(QStringLiteral(PRISM_UI_VERSION));

  prism::ui::theme::apply(app);

  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addVersionOption();
  QCommandLineOption engineOption(QStringLiteral("engine"), QStringLiteral("Path of prism-engine."), QStringLiteral("path"));
  QCommandLineOption adapterOption(QStringLiteral("adapter"), QStringLiteral("hardware or software (WARP)."), QStringLiteral("adapter"));
  QCommandLineOption catalogOption(QStringLiteral("catalog"), QStringLiteral("Path of fx-catalog.json."), QStringLiteral("path"));
  QCommandLineOption headlessOption(QStringLiteral("headless"), QStringLiteral("Keep the window hidden."));
  QCommandLineOption profileOption(QStringLiteral("profile"), QStringLiteral("Keep settings, logs and the ISF library in <folder> (the launcher's profile beside the project)."), QStringLiteral("folder"));
  QCommandLineOption smokeOption(QStringLiteral("smoke-test"), QStringLiteral("Start the engine, wait for live frames and exit."));
  parser.addOptions({engineOption, adapterOption, catalogOption, headlessOption, smokeOption, profileOption});
  parser.addPositionalArgument(QStringLiteral("project"), QStringLiteral("A project to open."));
  parser.process(app);

  // --profile: the profile folder for everything below (PRISM_PROFILE, which
  // unlike PRISM_TEST_DATA is not an automated launch).
  if (parser.isSet(profileOption)) qputenv("PRISM_PROFILE", QFileInfo(parser.value(profileOption)).absoluteFilePath().toUtf8());
  const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  const bool automated = prism::ui::isAutomatedLaunch(env, QCoreApplication::arguments());
  const QString log = prism::ui::installLog(prism::ui::profileDirectory(env));
  // Test runs (and a chosen profile) keep their settings with their data, away from the user's.
  if (!env.value(QStringLiteral("PRISM_TEST_DATA")).isEmpty() || !env.value(QStringLiteral("PRISM_PROFILE")).isEmpty()) {
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, prism::ui::profileDirectory(env));
  }
  if (automated) qputenv("PRISM_UI_TEST", "1");  // no native file dialogs either
  qInfo().noquote() << "prism-ui" << PRISM_UI_VERSION << (automated ? "(automated launch)" : "") << "log:" << log;
  auto fatal = [&](const QString& message) {
    qCritical().noquote() << message;
    if (!automated) QMessageBox::critical(nullptr, QStringLiteral("PrismVJ"), message);
    return 1;
  };

  const QString here = QCoreApplication::applicationDirPath();
  const prism::ui::Preferences preferences = prism::ui::Preferences::read();
  const QString catalog = parser.isSet(catalogOption)
                              ? firstExisting({parser.value(catalogOption)})
                              : firstExisting({qEnvironmentVariable("PRISM_CATALOG"), here + QStringLiteral("/catalog/fx-catalog.json"), QStringLiteral(PRISM_SOURCE_CATALOG)});
  QString error;
  if (catalog.isEmpty()) return fatal(QStringLiteral("Cannot find the effect catalog (fx-catalog.json)."));
  if (!prism::ui::ProjectState::loadCatalog(catalog, &error)) return fatal(QStringLiteral("Cannot load the effect catalog: %1").arg(error));
#ifdef _WIN32
  const QString exe = QStringLiteral("prism-engine.exe");
#else
  const QString exe = QStringLiteral("prism-engine");
#endif
  prism::ui::EngineConnection::Options options;
  options.binary = parser.isSet(engineOption) ? firstExisting({parser.value(engineOption)})
                                              : firstExisting({qEnvironmentVariable("PRISM_ENGINE_PATH"), preferences.enginePath, here + QLatin1Char('/') + exe});
  options.adapter = parser.isSet(adapterOption) ? parser.value(adapterOption) : preferences.adapter;
  options.videoDecoder = preferences.videoDecoder;
  options.catalog = catalog;

  const bool visible = !automated && !parser.isSet(headlessOption);
  prism::ui::MainWindow window(nullptr, visible);
  if (visible) window.show();
  if (!parser.positionalArguments().isEmpty() && !window.openProject(parser.positionalArguments().first(), &error)) {
    qWarning().noquote() << error;
    window.toasts()->post(QStringLiteral("open"), error);
  }
  // What an earlier run left when it did not close properly.
  if (visible) window.enableRecovery(QDir(prism::ui::profileDirectory(env)).filePath(QStringLiteral("recovery.prismvj")));
  if (options.binary.isEmpty()) {
    if (parser.isSet(smokeOption)) return fatal(QStringLiteral("prism-engine was not found."));
    window.toasts()->post(QStringLiteral("engine-missing"), QStringLiteral("prism-engine was not found. Set its path in Preferences."));
  } else if (!window.connectEngine(options, &error)) {
    if (parser.isSet(smokeOption)) return fatal(error);
    qWarning().noquote() << error;
    window.toasts()->post(QStringLiteral("engine-start"), error);
  }
  if (parser.isSet(smokeOption)) {
    // Live frames within 30 s, then a summary line and exit.
    auto* poll = new QTimer(&window);
    QElapsedTimer waited;
    waited.start();
    QObject::connect(poll, &QTimer::timeout, &window, [&] {
      const bool done = window.monitor()->framesShown() >= 3;
      if (!done && waited.elapsed() < 30000) return;
      const prism::json::Value& hello = window.engine().hello();
      auto text = [&](const char* key) { const prism::json::Value* v = hello.find(key); return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); };
      const QJsonObject result{{QStringLiteral("ok"), done}, {QStringLiteral("frames"), static_cast<qint64>(window.monitor()->framesShown())},
                               {QStringLiteral("width"), window.monitor()->image().width()}, {QStringLiteral("height"), window.monitor()->image().height()},
                               {QStringLiteral("engine"), text("engine")}, {QStringLiteral("backend"), text("backend")}, {QStringLiteral("adapter"), text("adapter")},
                               {QStringLiteral("enginePath"), options.binary}, {QStringLiteral("log"), log}};
      const QByteArray line = QJsonDocument(result).toJson(QJsonDocument::Compact);
      qInfo().noquote() << "smoke-test:" << QString::fromUtf8(line);
      std::fprintf(stdout, "%s\n", line.constData());
      std::fflush(stdout);
      QCoreApplication::exit(done ? 0 : 2);
    });
    poll->start(100);
  }
  return QApplication::exec();
}
