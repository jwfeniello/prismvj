#include "engine_connection.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QUuid>

namespace prism::ui {

namespace {
constexpr std::uint32_t kProtocolVersion = 0;
QString randomName(const char* kind) {
  return QStringLiteral("prismvj-ui-%1-%2-%3").arg(QLatin1String(kind)).arg(QCoreApplication::applicationPid()).arg(QUuid::createUuid().toString(QUuid::Id128));
}
}  // namespace

EngineConnection::EngineConnection(QObject* parent) : QObject(parent) {
  qRegisterMetaType<prism::json::Value>();
  connect(&socket_, &QLocalSocket::readyRead, this, &EngineConnection::readSocket);
  connect(&socket_, &QLocalSocket::disconnected, this, [this] {
    const bool was = greeted_;
    greeted_ = false;
    for (auto& [id, reply] : pending_) if (reply) reply(false, json::Value(), QStringLiteral("The engine went away."));
    pending_.clear();
    if (was) emit disconnected(QStringLiteral("The engine closed the connection."));
  });
}

EngineConnection::~EngineConnection() { stop(); }

bool EngineConnection::start(const Options& options, QString* error, int timeoutMs) {
  stop();
  auto fail = [&](const QString& message) {
    if (error) *error = message;
    stop();
    return false;
  };
  const QString pipe = randomName("pipe");
  framesName_ = randomName("frames");
  statusName_ = randomName("status");
  QStringList args{QStringLiteral("--pipe"), pipe, QStringLiteral("--frames"), framesName_, QStringLiteral("--status"), statusName_,
                   QStringLiteral("--parent"), QString::number(QCoreApplication::applicationPid())};
  if (options.hiddenOutputs || !qEnvironmentVariableIsEmpty("PRISM_UI_TEST")) args << QStringLiteral("--hidden-outputs");
  if (options.testMode) args << QStringLiteral("--test-mode");
  if (!options.adapter.isEmpty()) args << QStringLiteral("--adapter") << options.adapter;
  if (!options.videoDecoder.isEmpty()) args << QStringLiteral("--video-decoder") << options.videoDecoder;
  if (!options.shaderCache.isEmpty()) args << QStringLiteral("--shader-cache") << options.shaderCache;
  if (!options.catalog.isEmpty()) args << QStringLiteral("--catalog") << options.catalog;
  process_.setProgram(options.binary);
  process_.setArguments(args);
  process_.setProcessChannelMode(QProcess::SeparateChannels);
  QObject::disconnect(&process_, &QProcess::readyReadStandardError, this, nullptr);
  connect(&process_, &QProcess::readyReadStandardError, this, [this] {
    for (const QByteArray& line : process_.readAllStandardError().split('\n'))
      if (!line.trimmed().isEmpty()) qInfo().noquote() << "engine:" << QString::fromUtf8(line.trimmed());
  });
  process_.start();
  if (!process_.waitForStarted(timeoutMs)) return fail(QStringLiteral("Cannot start %1: %2").arg(options.binary, process_.errorString()));
  // The first line on stdout is "listening <address>" once the pipe exists.
  QDeadlineTimer deadline(timeoutMs);
  QByteArray line;
  while (!line.contains('\n')) {
    if (deadline.hasExpired() || process_.state() == QProcess::NotRunning)
      return fail(QStringLiteral("The engine did not start (exit code %1).").arg(process_.exitCode()));
    process_.waitForReadyRead(50);
    line += process_.readAllStandardOutput();
  }
  if (!line.startsWith("listening ")) return fail(QStringLiteral("Unexpected engine output: %1").arg(QString::fromUtf8(line).trimmed()));
  socket_.connectToServer(pipe);
  if (!socket_.waitForConnected(static_cast<int>(std::max<qint64>(1, deadline.remainingTime())))) return fail(QStringLiteral("Cannot connect to the engine: %1").arg(socket_.errorString()));
  write(protocol::Command::Hello, json::Object{{"protocol", static_cast<double>(kProtocolVersion)}, {"client", "prism-ui"}, {"app", PRISM_UI_VERSION}});
  while (!greeted_) {
    if (deadline.hasExpired() || socket_.state() != QLocalSocket::ConnectedState) return fail(QStringLiteral("The engine did not answer hello."));
    if (socket_.bytesAvailable() || socket_.waitForReadyRead(50)) readSocket();
  }
  return true;
}

void EngineConnection::stop() {
  greeted_ = false;
  if (socket_.state() != QLocalSocket::UnconnectedState) {
    socket_.abort();
  }
  if (process_.state() != QProcess::NotRunning) {
    // Closing the pipe lets the engine wait for another client; it exits with its parent.
    process_.kill();
    process_.waitForFinished(3000);
  }
  reader_ = protocol::FrameReader();
  pending_.clear();
}

void EngineConnection::write(protocol::Command command, const json::Value& body) {
  const auto bytes = protocol::encode(static_cast<std::uint16_t>(command), json::serialize(body));
  socket_.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size()));
  socket_.flush();
}

void EngineConnection::request(protocol::Command command, json::Value body, Reply reply) {
  json::Object object = body.isObject() ? body.asObject() : json::Object{};
  const long long id = nextId_++;
  object["id"] = static_cast<double>(id);
  pending_[id] = std::move(reply);
  write(command, object);
}

void EngineConnection::send(protocol::Command command, const json::Value& body) {
  if (greeted_) write(command, body);
}

json::Value EngineConnection::requestSync(protocol::Command command, json::Value body, QString* error, int timeoutMs) {
  bool done = false, ok = false;
  json::Value result;
  QString message;
  request(command, std::move(body), [&](bool success, const json::Value& value, const QString& problem) {
    done = true;
    ok = success;
    result = value;
    message = problem;
  });
  QElapsedTimer timer;
  timer.start();
  while (!done && timer.elapsed() < timeoutMs && socket_.state() == QLocalSocket::ConnectedState) {
    if (socket_.bytesAvailable() || socket_.waitForReadyRead(20)) readSocket();
    QCoreApplication::processEvents();
  }
  if (!done) message = QStringLiteral("The engine did not answer in time.");
  if (error) *error = ok ? QString() : message;
  return ok ? result : json::Value();
}

void EngineConnection::readSocket() {
  const QByteArray data = socket_.readAll();
  try {
    reader_.feed(reinterpret_cast<const std::uint8_t*>(data.constData()), static_cast<std::size_t>(data.size()));
    while (auto message = reader_.next()) {
      const json::Value body = json::parse(message->body);
      if (message->type == static_cast<std::uint16_t>(protocol::Event::Hello)) {
        hello_ = body;
        greeted_ = true;
        continue;
      }
      if (message->type == static_cast<std::uint16_t>(protocol::Event::Reply)) {
        const json::Value* id = body.find("id");
        const auto found = id && id->isNumber() ? pending_.find(static_cast<long long>(id->asNumber())) : pending_.end();
        if (found != pending_.end()) {
          Reply reply = std::move(found->second);
          pending_.erase(found);
          const json::Value* ok = body.find("ok");
          const json::Value* result = body.find("result");
          const json::Value* problem = body.find("error");
          if (reply)
            reply(ok && ok->isBool() && ok->asBool(), result ? *result : json::Value(),
                  problem && problem->isString() ? QString::fromStdString(problem->asString()) : QString());
        }
        continue;
      }
      emit event(message->type, body);
    }
  } catch (const std::exception& problem) {
    socket_.abort();
    emit disconnected(QStringLiteral("Bad data from the engine: %1").arg(QString::fromUtf8(problem.what())));
  }
}

}  // namespace prism::ui
