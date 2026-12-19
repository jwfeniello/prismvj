// Preferences kept with QSettings (organization PrismVJ, application
// prism-ui) and the dialog that edits them.
#pragma once

#include <QDialog>
#include <QString>

class QComboBox;
class QCheckBox;
class QSpinBox;
class QLineEdit;

#include "protocol/json.h"

namespace prism::ui {

struct Preferences {
  QString enginePath;           // empty: next to prism-ui or PRISM_ENGINE_PATH
  QString adapter = "hardware"; // or "software" (WARP)
  int monitorRate = 30;
  bool monitorTextures = true;  // shared GPU textures where possible, else the CPU ring
  bool oscInput = false;        // OSC control and shortcuts on oscPort
  int oscPort = 7000;
  bool dmxInput = false;        // DMX shortcuts from Art-Net or sACN
  QString dmxProtocol = "artnet";
  bool midiInput = false;       // MIDI shortcuts and feedback from every MIDI device
  bool midiClockSync = false;   // the composition BPM follows MIDI clock
  QString recordFormat = "h264";  // h264, prores or hap
  int recordFps = 60;
  QString recordFolder;           // recordings and snapshots; empty: Videos/PrismVJ
  QString mediaFolder() const;
  QString externalInput;        // audio input for External Audio Analysis ("": none)
  QString timecodeInput;        // audio input with SMPTE timecode (LTC)
  int timecodeChannel = 1;
  double timecodeFps = 0;       // 0: automatic
  bool audioOutput = true;      // the engine plays the mix (off by default in automated runs)

  static Preferences read();
  void write() const;
};

// File dialogs avoid the native ones when PRISM_UI_TEST is set, so automated
// runs never block on a system dialog (the startup.test.mjs rule).
bool nativeDialogsAllowed();

class PreferencesDialog : public QDialog {
  Q_OBJECT

 public:
  // audioInputs: [{ id, name }] (live.sources).
  explicit PreferencesDialog(const Preferences& preferences, QWidget* parent = nullptr, const json::Value& audioInputs = {});
  Preferences result() const;

 private:
  QLineEdit* enginePath_;
  QComboBox* adapter_;
  QComboBox* monitorRate_;
  QCheckBox* monitorTextures_;
  QCheckBox* oscInput_;
  QSpinBox* oscPort_;
  QCheckBox* dmxInput_;
  QCheckBox *midiInput_, *midiClock_, *audioOutput_;
  QComboBox* dmxProtocol_;
  QComboBox *recordFormat_, *recordFps_;
  QLineEdit* recordFolder_;
  QComboBox *externalInput_, *timecodeInput_, *timecodeFps_;
  QSpinBox* timecodeChannel_;
};

}  // namespace prism::ui
