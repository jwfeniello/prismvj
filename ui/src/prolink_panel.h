// The Pro DJ Link panel (docs/cpp-port-plan.md, 3B): joins the CDJ network
// through the engine (prolink.start / prolink.stop) and shows its players from
// prolink.state events, with a beat indicator from prolink.beat.
#pragma once

#include <QCheckBox>
#include <QLabel>
#include <QSpinBox>
#include <QTableWidget>
#include <QWidget>

#include "engine_connection.h"

namespace prism::ui {

class ProLinkPanel : public QWidget {
  Q_OBJECT

 public:
  ProLinkPanel(EngineConnection& engine, QWidget* parent = nullptr);

  // Shows a ProLink snapshot ({ running, joined, address, devices, players }).
  void applySnapshot(const json::Value& snapshot);
  void applyBeat(const json::Value& beat);
  // Joins or leaves; extra options (ports, bindAddress, interfaces) go into prolink.start.
  void setJoined(bool joined);
  json::Value startOptions = json::Object{};

  QCheckBox* joinBox() const { return join_; }
  QSpinBox* numberBox() const { return number_; }
  QTableWidget* players() const { return players_; }
  QLabel* status() const { return status_; }
  QLabel* beat() const { return beat_; }

 signals:
  void problem(const QString& key, const QString& message);

 private:
  EngineConnection& engine_;
  QCheckBox* join_;
  QSpinBox* number_;
  QLabel* status_;
  QLabel* beat_;
  QTableWidget* players_;
  bool updating_ = false;
};

}  // namespace prism::ui
