// The UI's side of the control pipe (docs/engine-protocol.md): starts
// prism-engine, says hello, sends commands and turns replies and events into
// callbacks and signals. Everything runs on the UI thread.
#pragma once

#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QString>

#include <functional>
#include <map>

#include "protocol/frame.h"
#include "protocol/json.h"

namespace prism::ui {

class EngineConnection : public QObject {
  Q_OBJECT

 public:
  struct Options {
    bool hiddenOutputs = false;  // output windows are never shown (automated runs)
    QString binary;       // prism-engine(.exe)
    QString adapter;      // "hardware" (default) or "software" (WARP)
    QString videoDecoder; // "auto" (default), "cpu" or "gpu"
    QString shaderCache;  // optional directory
    QString catalog;      // optional fx-catalog.json
    bool testMode = false;
  };
  using Reply = std::function<void(bool ok, const json::Value& result, const QString& error)>;

  explicit EngineConnection(QObject* parent = nullptr);
  ~EngineConnection() override;

  // Starts the engine and waits for its hello (at most `timeoutMs`).
  bool start(const Options& options, QString* error, int timeoutMs = 20000);
  void stop();
  bool connected() const { return greeted_; }
  qint64 processId() const { return process_.processId(); }
  const json::Value& hello() const { return hello_; }
  // Names of the shared-memory regions the engine writes.
  const QString& framesName() const { return framesName_; }
  const QString& statusName() const { return statusName_; }

  // A command with an id; `reply` runs when the engine answers.
  void request(protocol::Command command, json::Value body, Reply reply = {});
  // A command without an answer (transport.frame).
  void send(protocol::Command command, const json::Value& body);
  // request() that waits for the answer, for tests and startup.
  json::Value requestSync(protocol::Command command, json::Value body, QString* error, int timeoutMs = 10000);

 signals:
  // Events that are not replies: error, dmx.input, prolink.state, ...
  void event(int type, const prism::json::Value& body);
  void disconnected(const QString& reason);

 private:
  void readSocket();
  void write(protocol::Command command, const json::Value& body);

  QProcess process_;
  QLocalSocket socket_;
  protocol::FrameReader reader_;
  std::map<long long, Reply> pending_;
  long long nextId_ = 1;
  bool greeted_ = false;
  json::Value hello_;
  QString framesName_, statusName_;
};

}  // namespace prism::ui

Q_DECLARE_METATYPE(prism::json::Value)
