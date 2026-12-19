// MIDI in and out for shortcuts, feedback and clock (milestone 3B), what Web
// MIDI gives the Electron renderer: every input device is opened and its
// messages arrive on the GUI thread with the device name; feedback goes to
// outputs by name (all of them for ""). Windows uses winmm (no extra
// library); other platforms report MIDI as unavailable for now. Devices are
// checked every two seconds, as Web MIDI's statechange would announce them.
#pragma once

#include <QObject>
#include <QStringList>
#include <QTimer>

#include <cstdint>
#include <memory>
#include <vector>

namespace prism::ui {

class MidiIo : public QObject {
  Q_OBJECT
 public:
  explicit MidiIo(QObject* parent = nullptr);
  ~MidiIo() override;

  // Opens all inputs and outputs; false (with a reason) when MIDI is unavailable.
  bool enable(QString* error = nullptr);
  void disable();
  bool enabled() const { return enabled_; }
  QStringList inputs() const;
  QStringList outputs() const;
  // A message, short or SysEx, to the outputs named `device` (all for "").
  // False when none of them took it.
  bool send(const QString& device, const std::vector<std::uint8_t>& bytes);
  // Delivers a message as if a device had sent it (tests, and a loopback).
  void inject(const std::vector<std::uint8_t>& bytes, const QString& device) { emit message(bytes, device); }

 signals:
  void message(const std::vector<std::uint8_t>& bytes, const QString& device);
  void devicesChanged();

 private:
  void rescan();
  struct Platform;
  std::unique_ptr<Platform> platform_;
  QTimer scan_;
  bool enabled_ = false;
};

}  // namespace prism::ui
