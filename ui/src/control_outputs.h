// What goes out to lights and controllers, in the Control tab: DMX from
// fixtures that sample the composition (project.dmx, sent by the engine's
// dmx.output), and OSC feedback, the values of OSC shortcuts sent back.
#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QUdpSocket>
#include <QWidget>

#include "project_state.h"

namespace prism::ui {

class Rows;

class ControlOutputs : public QWidget {
  Q_OBJECT

 public:
  explicit ControlOutputs(ProjectState& state, QWidget* parent = nullptr);
  void refresh();  // from project.dmx

  // DMX is only ever turned on by hand: opening a project sends nothing.
  QCheckBox* dmxBox() const { return dmx_; }
  bool dmxActive() const { return dmxActive_; }
  void setDmxActive(bool on);
  // The dmx.output body for now.
  json::Value dmxRequest() const;
  QListWidget* fixtures() const { return fixtures_; }
  QPushButton* addButton() const { return add_; }

  // Sends OSC messages ({ address, args }) when feedback is on; how many went.
  int sendOsc(const std::vector<json::Value>& messages);
  bool oscEnabled() const { return osc_->isChecked(); }
  QCheckBox* oscBox() const { return osc_; }
  QLineEdit* oscHost() const { return oscHost_; }
  QSpinBox* oscPort() const { return oscPort_; }

 signals:
  void dmxChanged();  // send dmxRequest() to the engine
  void oscChanged();  // another address: everything goes out again

 private:
  json::Value config() const;
  void save(json::Object next);
  void setFixture(const char* key, const json::Value& value);
  void showFixture();
  ProjectState& state_;
  QCheckBox *dmx_, *osc_;
  QComboBox* protocol_;
  QLineEdit *host_, *oscHost_;
  QSpinBox* oscPort_;
  QListWidget* fixtures_;
  QPushButton *add_, *remove_;
  Rows* fields_;
  QUdpSocket socket_;
  bool dmxActive_ = false, updating_ = false;
};

}  // namespace prism::ui
