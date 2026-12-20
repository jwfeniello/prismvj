// The Pro DJ Link panel (docs/cpp-port-plan.md, 3B): joins the CDJ network
// through the engine (prolink.start / prolink.stop) and shows its players from
// prolink.state events, with a beat indicator from prolink.beat.
#pragma once

#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QWidget>

#include <functional>

#include "engine_connection.h"
#include "prolink_follow.h"

namespace prism::ui {

// The engine's place on the network, its players, and the track triggers.
class ProLinkPanel : public QWidget {
  Q_OBJECT

 public:
  ProLinkPanel(EngineConnection& engine, ProjectState& state, QWidget* parent = nullptr);

  // Shows a ProLink snapshot ({ running, joined, address, devices, players }).
  void applySnapshot(const json::Value& snapshot);
  void applyBeat(const json::Value& beat);
  // Joins or leaves; extra options (ports, bindAddress, interfaces) go into prolink.start.
  void setJoined(bool joined);
  json::Value startOptions = json::Object{};
  // Joins when it was joined the last time (never in automated runs).
  void restore();

  // The composition follows the players (the window moves it every frame).
  ProLinkFollow& follow() { return follow_; }
  std::function<double()> now = [] { return 0.0; };
  // "When this player's track plays, play the selected clip."
  bool mapTrack(int number);
  void refreshTriggers();
  QCheckBox* tempoBox() const { return tempo_; }
  QCheckBox* onAirBox() const { return onAir_; }
  QPushButton* mapButton() const { return map_; }
  QTableWidget* triggers() const { return triggers_; }

  QCheckBox* joinBox() const { return join_; }
  QSpinBox* numberBox() const { return number_; }
  QTableWidget* players() const { return players_; }
  QLabel* status() const { return status_; }
  QLabel* beat() const { return beat_; }

 signals:
  void problem(const QString& key, const QString& message);
  void mapped(const QString& message);

 private:
  EngineConnection& engine_;
  QCheckBox* join_;
  QSpinBox* number_;
  QLabel* status_;
  QLabel* beat_;
  QTableWidget* players_;
  bool updating_ = false;
  void setTriggers(const json::Array& list);
  ProjectState& state_;
  ProLinkFollow follow_;
  QCheckBox *tempo_, *onAir_;
  QPushButton *map_, *remove_;
  QTableWidget* triggers_;
  json::Value snapshot_;
};

}  // namespace prism::ui
