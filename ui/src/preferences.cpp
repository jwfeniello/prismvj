#include "preferences.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QDir>
#include <QPushButton>
#include <QStandardPaths>
#include <QSettings>
#include <QSpinBox>

#include <algorithm>

namespace prism::ui {

Preferences Preferences::read() {
  QSettings settings;
  Preferences out;
  out.enginePath = settings.value(QStringLiteral("engine/path")).toString();
  out.adapter = settings.value(QStringLiteral("engine/adapter"), out.adapter).toString();
  out.videoDecoder = settings.value(QStringLiteral("engine/videoDecoder"), out.videoDecoder).toString();
  if (out.videoDecoder != QLatin1String("cpu") && out.videoDecoder != QLatin1String("gpu")) out.videoDecoder = QStringLiteral("auto");
  out.monitorRate = settings.value(QStringLiteral("monitor/rate"), out.monitorRate).toInt();
  out.monitorTextures = settings.value(QStringLiteral("monitor/textures"), out.monitorTextures).toBool();
  out.oscInput = settings.value(QStringLiteral("osc/input"), out.oscInput).toBool();
  out.oscPort = settings.value(QStringLiteral("osc/port"), out.oscPort).toInt();
  out.dmxInput = settings.value(QStringLiteral("dmx/input"), out.dmxInput).toBool();
  out.dmxProtocol = settings.value(QStringLiteral("dmx/protocol"), out.dmxProtocol).toString() == QLatin1String("sacn") ? QStringLiteral("sacn") : QStringLiteral("artnet");
  out.midiInput = settings.value(QStringLiteral("midi/input"), out.midiInput).toBool();
  // Automated runs never open the sound device unless asked to.
  out.audioOutput = settings.value(QStringLiteral("audio/output"), qEnvironmentVariableIsEmpty("PRISM_UI_TEST")).toBool();
  out.outputDevice = settings.value(QStringLiteral("audio/outputDevice"), out.outputDevice).toString();
  if (out.outputDevice.isEmpty()) out.outputDevice = QStringLiteral("default");
  out.midiClockSync = settings.value(QStringLiteral("midi/clockSync"), out.midiClockSync).toBool();
  out.clipPanelFollowsTrigger = settings.value(QStringLiteral("view/clipPanelFollowsTrigger"), out.clipPanelFollowsTrigger).toBool();
  out.showAudioControls = settings.value(QStringLiteral("view/audioControls"), out.showAudioControls).toBool();
  out.showLayerTransport = settings.value(QStringLiteral("view/layerTransport"), out.showLayerTransport).toBool();
  out.showTransitions = settings.value(QStringLiteral("view/transitions"), out.showTransitions).toBool();
  out.externalInput = settings.value(QStringLiteral("audio/externalInput")).toString();
  out.timecodeInput = settings.value(QStringLiteral("timecode/input")).toString();
  out.timecodeChannel = std::clamp(settings.value(QStringLiteral("timecode/channel"), 1).toInt(), 1, 32);
  out.timecodeFps = settings.value(QStringLiteral("timecode/fps"), 0).toDouble();
  out.recordFormat = settings.value(QStringLiteral("record/format"), out.recordFormat).toString();
  if (out.recordFormat != QLatin1String("prores") && out.recordFormat != QLatin1String("hap")) out.recordFormat = QStringLiteral("h264");
  out.recordFps = std::clamp(settings.value(QStringLiteral("record/fps"), out.recordFps).toInt(), 1, 240);
  out.recordFolder = settings.value(QStringLiteral("record/folder")).toString();
  if (out.oscPort < 1024 || out.oscPort > 65535) out.oscPort = 7000;
  if (out.adapter != QLatin1String("software")) out.adapter = QStringLiteral("hardware");
  if (out.monitorRate < 1 || out.monitorRate > 120) out.monitorRate = 60;
  return out;
}

void Preferences::write() const {
  QSettings settings;
  settings.setValue(QStringLiteral("engine/path"), enginePath);
  settings.setValue(QStringLiteral("engine/adapter"), adapter);
  settings.setValue(QStringLiteral("engine/videoDecoder"), videoDecoder);
  settings.setValue(QStringLiteral("monitor/rate"), monitorRate);
  settings.setValue(QStringLiteral("monitor/textures"), monitorTextures);
  settings.setValue(QStringLiteral("osc/input"), oscInput);
  settings.setValue(QStringLiteral("osc/port"), oscPort);
  settings.setValue(QStringLiteral("dmx/input"), dmxInput);
  settings.setValue(QStringLiteral("dmx/protocol"), dmxProtocol);
  settings.setValue(QStringLiteral("midi/input"), midiInput);
  settings.setValue(QStringLiteral("audio/output"), audioOutput);
  settings.setValue(QStringLiteral("audio/outputDevice"), outputDevice);
  settings.setValue(QStringLiteral("midi/clockSync"), midiClockSync);
  settings.setValue(QStringLiteral("record/format"), recordFormat);
  settings.setValue(QStringLiteral("view/clipPanelFollowsTrigger"), clipPanelFollowsTrigger);
  settings.setValue(QStringLiteral("view/audioControls"), showAudioControls);
  settings.setValue(QStringLiteral("view/layerTransport"), showLayerTransport);
  settings.setValue(QStringLiteral("view/transitions"), showTransitions);
  settings.setValue(QStringLiteral("audio/externalInput"), externalInput);
  settings.setValue(QStringLiteral("timecode/input"), timecodeInput);
  settings.setValue(QStringLiteral("timecode/channel"), timecodeChannel);
  settings.setValue(QStringLiteral("timecode/fps"), timecodeFps);
  settings.setValue(QStringLiteral("record/fps"), recordFps);
  settings.setValue(QStringLiteral("record/folder"), recordFolder);
}

QString Preferences::mediaFolder() const {
  return recordFolder.isEmpty() ? QDir(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)).filePath(QStringLiteral("PrismVJ")) : recordFolder;
}

bool nativeDialogsAllowed() { return qEnvironmentVariableIsEmpty("PRISM_UI_TEST"); }

PreferencesDialog::PreferencesDialog(const Preferences& preferences, QWidget* parent, const json::Value& audioInputs, const json::Value& audioOutputs) : QDialog(parent) {
  setObjectName(QStringLiteral("preferences"));
  setWindowTitle(tr("Preferences"));
  auto* form = new QFormLayout(this);
  enginePath_ = new QLineEdit(preferences.enginePath, this);
  enginePath_->setPlaceholderText(tr("Next to prism-ui"));
  auto* browse = new QPushButton(tr("Browse…"), this);
  connect(browse, &QPushButton::clicked, this, [this] {
    QFileDialog::Options options;
    if (!nativeDialogsAllowed()) options |= QFileDialog::DontUseNativeDialog;
    const QString path = QFileDialog::getOpenFileName(this, tr("Engine"), enginePath_->text(), tr("prism-engine (prism-engine*)"), nullptr, options);
    if (!path.isEmpty()) enginePath_->setText(path);
  });
  auto* pathRow = new QHBoxLayout();
  pathRow->addWidget(enginePath_, 1);
  pathRow->addWidget(browse);
  adapter_ = new QComboBox(this);
  adapter_->addItem(tr("Hardware GPU"), QStringLiteral("hardware"));
  adapter_->addItem(tr("Software (WARP)"), QStringLiteral("software"));
  adapter_->setCurrentIndex(preferences.adapter == QLatin1String("software") ? 1 : 0);
  monitorRate_ = new QComboBox(this);
  for (const int rate : {15, 30, 60}) monitorRate_->addItem(tr("%1 fps").arg(rate), rate);
  monitorRate_->setCurrentIndex(std::max(0, monitorRate_->findData(preferences.monitorRate)));
  form->addRow(tr("Engine"), pathRow);
  form->addRow(tr("GPU"), adapter_);
  videoDecoder_ = new QComboBox(this);
  videoDecoder_->setObjectName(QStringLiteral("videoDecoder"));
  for (const auto& [label, value] : {std::pair{tr("Automatic"), "auto"}, {tr("CPU"), "cpu"}, {tr("Graphics card"), "gpu"}}) videoDecoder_->addItem(label, QLatin1String(value));
  videoDecoder_->setCurrentIndex(std::max(0, videoDecoder_->findData(preferences.videoDecoder)));
  videoDecoder_->setToolTip(tr("What decodes H.264, HEVC and other movies. HAP and DXV always play from the graphics card."));
  form->addRow(tr("Movie decoding"), videoDecoder_);
  form->addRow(tr("Monitor rate"), monitorRate_);
  monitorTextures_ = new QCheckBox(tr("Shared GPU textures (else a CPU copy)"), this);
  monitorTextures_->setChecked(preferences.monitorTextures);
  form->addRow(QString(), monitorTextures_);
  oscInput_ = new QCheckBox(tr("OSC input on port"), this);
  oscInput_->setChecked(preferences.oscInput);
  oscPort_ = new QSpinBox(this);
  oscPort_->setRange(1024, 65535);
  oscPort_->setValue(preferences.oscPort);
  form->addRow(oscInput_, oscPort_);
  dmxInput_ = new QCheckBox(tr("DMX input"), this);
  dmxInput_->setChecked(preferences.dmxInput);
  dmxProtocol_ = new QComboBox(this);
  dmxProtocol_->addItem(QStringLiteral("Art-Net"), QStringLiteral("artnet"));
  dmxProtocol_->addItem(QStringLiteral("sACN"), QStringLiteral("sacn"));
  dmxProtocol_->setCurrentIndex(preferences.dmxProtocol == QLatin1String("sacn") ? 1 : 0);
  form->addRow(dmxInput_, dmxProtocol_);
  const auto devices = [&](const QString& name, const QString& chosen, const json::Value& list, const QList<std::pair<QString, QString>>& first) {
    auto* box = new QComboBox(this);
    box->setObjectName(name);
    for (const auto& [label, id] : first) box->addItem(label, id);
    if (list.isArray())
      for (const json::Value& item : list.asArray()) {
        const json::Value *id = item.find("id"), *label = item.find("name");
        if (id && label) box->addItem(QString::fromStdString(label->asString()), QString::fromStdString(id->asString()));
      }
    if (box->findData(chosen) < 0) box->addItem(tr("Not connected now"), chosen);  // kept
    box->setCurrentIndex(box->findData(chosen));
    return box;
  };
  audioOutput_ = new QCheckBox(tr("Audio output"), this);
  audioOutput_->setChecked(preferences.audioOutput);
  outputDevice_ = devices(QStringLiteral("outputDevice"), preferences.outputDevice, audioOutputs, {{tr("Default output"), QStringLiteral("default")}});
  form->addRow(audioOutput_, outputDevice_);
  const auto inputs = [&](const QString& name, const QString& chosen) { return devices(name, chosen, audioInputs, {{tr("None"), QString()}, {tr("Default input"), QStringLiteral("default")}}); };
  externalInput_ = inputs(QStringLiteral("externalInput"), preferences.externalInput);
  externalInput_->setToolTip(tr("Only analysed, for \"External FFT\" animations; never played"));
  form->addRow(tr("External audio"), externalInput_);
  timecodeInput_ = inputs(QStringLiteral("timecodeInput"), preferences.timecodeInput);
  timecodeChannel_ = new QSpinBox(this);
  timecodeChannel_->setRange(1, 32);
  timecodeChannel_->setPrefix(tr("Channel "));
  timecodeChannel_->setValue(preferences.timecodeChannel);
  timecodeFps_ = new QComboBox(this);
  timecodeFps_->addItem(tr("Automatic rate"), 0.0);
  for (const double rate : {23.976, 24.0, 25.0, 29.97, 30.0}) timecodeFps_->addItem(tr("%1 fps").arg(rate), rate);
  timecodeFps_->setCurrentIndex(std::max(0, timecodeFps_->findData(preferences.timecodeFps)));
  auto* timecodeRow = new QHBoxLayout();
  timecodeRow->addWidget(timecodeInput_, 1);
  timecodeRow->addWidget(timecodeChannel_);
  timecodeRow->addWidget(timecodeFps_);
  form->addRow(tr("SMPTE timecode"), timecodeRow);
  midiInput_ = new QCheckBox(tr("MIDI input (shortcuts and feedback)"), this);
  midiInput_->setChecked(preferences.midiInput);
  form->addRow(QString(), midiInput_);
  midiClock_ = new QCheckBox(tr("Sync BPM to MIDI clock"), this);
  midiClock_->setChecked(preferences.midiClockSync);
  form->addRow(QString(), midiClock_);
  recordFormat_ = new QComboBox(this);
  recordFormat_->addItem(tr("H.264 (MP4)"), QStringLiteral("h264"));
  recordFormat_->addItem(tr("ProRes 422 HQ (MOV)"), QStringLiteral("prores"));
  recordFormat_->addItem(tr("HAP (MOV)"), QStringLiteral("hap"));
  recordFormat_->setCurrentIndex(std::max(0, recordFormat_->findData(preferences.recordFormat)));
  recordFps_ = new QComboBox(this);
  for (const int rate : {24, 25, 30, 50, 60}) recordFps_->addItem(tr("%1 fps").arg(rate), rate);
  if (recordFps_->findData(preferences.recordFps) < 0) recordFps_->addItem(tr("%1 fps").arg(preferences.recordFps), preferences.recordFps);
  recordFps_->setCurrentIndex(recordFps_->findData(preferences.recordFps));
  auto* recordRow = new QHBoxLayout();
  recordRow->addWidget(recordFormat_, 1);
  recordRow->addWidget(recordFps_);
  form->addRow(tr("Recording"), recordRow);
  recordFolder_ = new QLineEdit(preferences.recordFolder, this);
  recordFolder_->setPlaceholderText(QDir::toNativeSeparators(Preferences().mediaFolder()));
  auto* chooseFolder = new QPushButton(tr("Browse…"), this);
  connect(chooseFolder, &QPushButton::clicked, this, [this] {
    const QString path = QFileDialog::getExistingDirectory(this, tr("Recordings and snapshots"), recordFolder_->text());
    if (!path.isEmpty()) recordFolder_->setText(QDir::toNativeSeparators(path));
  });
  auto* folderRow = new QHBoxLayout();
  folderRow->addWidget(recordFolder_, 1);
  folderRow->addWidget(chooseFolder);
  form->addRow(tr("Save them in"), folderRow);
  const auto option = [&](const QString& label, const QString& name, bool on, const QString& title = {}) {
    auto* out = new QCheckBox(label, this);
    out->setObjectName(name);
    out->setChecked(on);
    form->addRow(title, out);
    return out;
  };
  follows_ = option(tr("Clip panel follows triggered clips"), QStringLiteral("clipPanelFollowsTrigger"), preferences.clipPanelFollowsTrigger, tr("Interface"));
  audioControls_ = option(tr("Show audio controls"), QStringLiteral("showAudioControls"), preferences.showAudioControls);
  layerTransport_ = option(tr("Show transport in each layer"), QStringLiteral("showLayerTransport"), preferences.showLayerTransport);
  transitions_ = option(tr("Show transition controls in each layer"), QStringLiteral("showTransitions"), preferences.showTransitions);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  form->addRow(buttons);
}

Preferences PreferencesDialog::result() const {
  Preferences out;
  out.enginePath = enginePath_->text().trimmed();
  out.adapter = adapter_->currentData().toString();
  out.videoDecoder = videoDecoder_->currentData().toString();
  out.monitorRate = monitorRate_->currentData().toInt();
  out.monitorTextures = monitorTextures_->isChecked();
  out.oscInput = oscInput_->isChecked();
  out.oscPort = oscPort_->value();
  out.dmxInput = dmxInput_->isChecked();
  out.dmxProtocol = dmxProtocol_->currentData().toString();
  out.midiInput = midiInput_->isChecked();
  out.audioOutput = audioOutput_->isChecked();
  out.outputDevice = outputDevice_->currentData().toString();
  out.midiClockSync = midiClock_->isChecked();
  out.clipPanelFollowsTrigger = follows_->isChecked();
  out.showAudioControls = audioControls_->isChecked();
  out.showLayerTransport = layerTransport_->isChecked();
  out.showTransitions = transitions_->isChecked();
  out.externalInput = externalInput_->currentData().toString();
  out.timecodeInput = timecodeInput_->currentData().toString();
  out.timecodeChannel = timecodeChannel_->value();
  out.timecodeFps = timecodeFps_->currentData().toDouble();
  out.recordFormat = recordFormat_->currentData().toString();
  out.recordFps = recordFps_->currentData().toInt();
  out.recordFolder = recordFolder_->text().trimmed();
  return out;
}

}  // namespace prism::ui
