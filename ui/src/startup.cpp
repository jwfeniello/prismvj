#include "startup.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QRegularExpression>
#include <QStandardPaths>

#include <cstdio>

namespace prism::ui {

namespace {
QFile* logFile = nullptr;
QMutex logMutex;

void writeLog(QtMsgType type, const QMessageLogContext&, const QString& message) {
  static const char* levels[] = {"debug", "warning", "critical", "fatal", "info"};
  const QByteArray line = QStringLiteral("%1 %2 %3\n")
                              .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), QLatin1String(levels[std::min<int>(type, 4)]), message)
                              .toUtf8();
  {
    QMutexLocker lock(&logMutex);
    if (logFile) {
      logFile->write(line);
      logFile->flush();
    }
  }
  std::fputs(line.constData(), stderr);
}
}  // namespace

bool isAutomatedLaunch(const QProcessEnvironment& env, const QStringList& arguments) {
  const QString ci = env.value(QStringLiteral("CI")).toLower();
  if (env.value(QStringLiteral("PRISM_HEADLESS")) == QLatin1String("1") || !env.value(QStringLiteral("PRISM_TEST_DATA")).isEmpty() ||
      !env.value(QStringLiteral("NODE_TEST_CONTEXT")).isEmpty() || (!ci.isEmpty() && ci != QLatin1String("0") && ci != QLatin1String("false")))
    return true;
  static const QRegularExpression debugging(QStringLiteral("^--(?:inspect(?:-brk)?|remote-debugging-(?:port|pipe)|headless)(?:=|$)"));
  for (const QString& argument : arguments)
    if (debugging.match(argument).hasMatch()) return true;
  return false;
}

QString profileDirectory(const QProcessEnvironment& env) {
  const QString testData = env.value(QStringLiteral("PRISM_TEST_DATA"));
  if (!testData.isEmpty()) return QDir(testData).absolutePath();
  const QString chosen = env.value(QStringLiteral("PRISM_PROFILE"));
  if (!chosen.isEmpty()) return QDir(chosen).absolutePath();
  return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
}

QString installLog(const QString& profile) {
  QDir dir(profile);
  dir.mkpath(QStringLiteral("logs"));
  const QString path = dir.filePath(QStringLiteral("logs/prism-ui.log"));
  auto* file = new QFile(path);
  if (file->open(QIODevice::Append | QIODevice::Text)) {
    QMutexLocker lock(&logMutex);
    logFile = file;
  } else {
    delete file;
  }
  qInstallMessageHandler(writeLog);
  return path;
}

}  // namespace prism::ui
