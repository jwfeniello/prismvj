// Controllers with a built-in mapping (milestone 3B): the Akai APC40 (first
// generation) and APC20, found by name, put in their host mode and mapped as
// createControllers() in the Electron app's app.js does, with their LEDs mirroring the clip
// bank. The protocol and the mapping are logic::ApcManager (the port of
// reference/controllers/manager.js); this is its host in the Qt UI. MIDI shortcuts
// the user learned go first.
#pragma once

#include <QSet>
#include <QWidget>

#include <functional>
#include <map>
#include <vector>

#include "logic/apc_manager.h"
#include "midi_io.h"
#include "project_state.h"

class QVBoxLayout;

namespace prism::ui {

class Controllers : public QObject, private logic::ApcHost {
  Q_OBJECT
 public:
  Controllers(ProjectState& state, MidiIo& midi, std::function<double()> now, QObject* parent = nullptr);

  // Looks for controllers among these ports (MidiIo's, when they change).
  void scan(const QStringList& inputs, const QStringList& outputs);
  // A message from `device`; true when a mapping used it.
  bool handle(const std::vector<std::uint8_t>& bytes, const QString& device);
  // Sends the LEDs that changed.
  void sync();
  // LEDs off (before closing, or when MIDI is turned off).
  void blank() { manager_.blank(); }
  // [{ key, name, model, connected, hostMode, enabled, window }]
  json::Value status() { return manager_.status(); }
  void scroll(const QString& key, int rows, int columns);
  bool modelEnabled(const QString& model) const { return !disabled_.contains(model); }
  void setModelEnabled(const QString& model, bool on);  // remembered

  // Where messages go (tests replace it); false when they cannot be sent.
  std::function<bool(const QString& device, const std::vector<std::uint8_t>& bytes)> output;
  std::function<bool()> isRecording;  // for the Record light

 signals:
  void changed();  // devices, their windows or host mode
  void layerSelected(const QString& layerId);
  void clipSelected(const QString& layerId, const QString& clipId);
  void deckSelected(const QString& deckId);
  void recordToggled();

 private:
  const json::Value& project() override { return state_.project(); }
  json::Value clipsOf(const json::Value& layer) override;
  json::Value layerState(const std::string& layerId) override { return state_.layerState(layerId); }
  json::Value selection() override;
  json::Value findClip(const json::Value& clipId) override;
  bool recording() override { return isRecording && isRecording(); }
  bool isEnabled(const std::string& modelId) override { return modelEnabled(QString::fromStdString(modelId)); }
  void action(const std::string& name, json::Array args) override;
  void devicesChanged() override { emit changed(); }
  bool send(int outputUid, const std::vector<double>& message) override;
  std::string nowText() override;
  void setParam(const std::string& path, double normalized);
  void tap();

  ProjectState& state_;
  MidiIo& midi_;
  std::function<double()> now_;
  QSet<QString> disabled_;
  std::map<QString, int> uids_;
  std::vector<double> taps_;
  int lastColumn_ = -1;
  logic::ApcManager manager_{*this};
};

// The connected controllers: on or off, host mode, and the part of the clip
// bank each one shows, with buttons to scroll it.
class ControllersPanel : public QWidget {
  Q_OBJECT
 public:
  explicit ControllersPanel(Controllers& controllers, QWidget* parent = nullptr);
  void refresh();

 private:
  Controllers& controllers_;
  QVBoxLayout* layout_;
  QWidget* list_ = nullptr;
};

}  // namespace prism::ui
