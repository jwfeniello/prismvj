#include "midi_io.h"

#include <QMetaObject>
#include <QPointer>

#include <array>
#include <map>
#include <mutex>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#endif

namespace prism::ui {

namespace {
// Bytes in a channel or system message with this status byte.
std::size_t messageLength(std::uint8_t status) {
  if (status >= 0xf8) return 1;                       // real time: clock, start, stop
  if (status == 0xf1 || status == 0xf3) return 2;
  if (status == 0xf2) return 3;
  if (status >= 0xf0) return 1;
  const std::uint8_t kind = status & 0xf0;
  return kind == 0xc0 || kind == 0xd0 ? 2 : 3;
}
}  // namespace

#ifdef _WIN32
struct MidiIo::Platform {
  struct Input {
    HMIDIIN handle = nullptr;
    QString name;
    MidiIo* owner = nullptr;
    // Where the driver writes SysEx; handed back after each message.
    struct Buffer { MIDIHDR header{}; std::array<char, 1024> bytes{}; };
    std::array<Buffer, 2> buffers;
  };
  static void addBuffers(Input& input) {
    for (Input::Buffer& buffer : input.buffers) {
      if (!(buffer.header.dwFlags & MHDR_PREPARED)) {
        buffer.header = {};
        buffer.header.lpData = buffer.bytes.data();
        buffer.header.dwBufferLength = static_cast<DWORD>(buffer.bytes.size());
        if (midiInPrepareHeader(input.handle, &buffer.header, sizeof buffer.header) != MMSYSERR_NOERROR) continue;
      }
      if (!(buffer.header.dwFlags & MHDR_INQUEUE)) midiInAddBuffer(input.handle, &buffer.header, sizeof buffer.header);
    }
  }
  static void closeInput(Input& input) {
    midiInStop(input.handle);
    midiInReset(input.handle);  // returns the buffers
    for (Input::Buffer& buffer : input.buffers)
      if (buffer.header.dwFlags & MHDR_PREPARED) midiInUnprepareHeader(input.handle, &buffer.header, sizeof buffer.header);
    midiInClose(input.handle);
  }
  std::map<QString, std::unique_ptr<Input>> inputs;  // by name (numbered when two share one)
  std::map<QString, HMIDIOUT> outputs;

  static void CALLBACK onInput(HMIDIIN, UINT message, DWORD_PTR instance, DWORD_PTR param1, DWORD_PTR) {
    auto* input = reinterpret_cast<Input*>(instance);
    if (message == MIM_LONGDATA || message == MIM_LONGERROR) {
      const auto* header = reinterpret_cast<const MIDIHDR*>(param1);
      std::vector<std::uint8_t> bytes(header->lpData, header->lpData + header->dwBytesRecorded);
      if (message == MIM_LONGERROR) bytes.clear();
      QPointer<MidiIo> owner(input->owner);
      const QString name = input->name;
      // The buffer goes back from the GUI thread: not allowed in this callback.
      QMetaObject::invokeMethod(input->owner, [owner, bytes, name] {
        if (!owner) return;
        if (const auto found = owner->platform_->inputs.find(name); found != owner->platform_->inputs.end()) addBuffers(*found->second);
        if (bytes.size() > 1 && bytes.front() == 0xf0) emit owner->message(bytes, name);
      }, Qt::QueuedConnection);
      return;
    }
    if (message != MIM_DATA) return;
    const auto packed = static_cast<std::uint32_t>(param1);
    const std::uint8_t status = packed & 0xff;
    std::vector<std::uint8_t> bytes{status, static_cast<std::uint8_t>((packed >> 8) & 0x7f), static_cast<std::uint8_t>((packed >> 16) & 0x7f)};
    bytes.resize(messageLength(status));
    // winmm calls back on its own thread: deliver on the GUI thread.
    QPointer<MidiIo> owner(input->owner);
    const QString name = input->name;
    QMetaObject::invokeMethod(input->owner, [owner, bytes, name] { if (owner) emit owner->message(bytes, name); }, Qt::QueuedConnection);
  }
  static QStringList inputNames() {
    QStringList names;
    for (UINT i = 0; i < midiInGetNumDevs(); ++i) {
      MIDIINCAPSW caps{};
      names << (midiInGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR ? QString::fromWCharArray(caps.szPname) : QString());
    }
    return names;
  }
  static QStringList outputNames() {
    QStringList names;
    for (UINT i = 0; i < midiOutGetNumDevs(); ++i) {
      MIDIOUTCAPSW caps{};
      names << (midiOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR ? QString::fromWCharArray(caps.szPname) : QString());
    }
    return names;
  }
  static QString unique(const QStringList& names, int index) {
    const QString name = names[index];
    int earlier = 0;
    for (int i = 0; i < index; ++i) earlier += names[i] == name;
    return earlier ? QStringLiteral("%1 %2").arg(name).arg(earlier + 1) : name;
  }
  void close() {
    for (auto& [name, input] : inputs) closeInput(*input);
    inputs.clear();
    for (auto& [name, output] : outputs) midiOutClose(output);
    outputs.clear();
  }
  // Opens devices that appeared and closes those that went. True if anything changed.
  bool sync(MidiIo* owner) {
    bool changed = false;
    const QStringList inNames = inputNames(), outNames = outputNames();
    QStringList wantedIn, wantedOut;
    for (int i = 0; i < inNames.size(); ++i) wantedIn << unique(inNames, i);
    for (int i = 0; i < outNames.size(); ++i) wantedOut << unique(outNames, i);
    for (auto it = inputs.begin(); it != inputs.end();) {
      if (wantedIn.contains(it->first)) { ++it; continue; }
      closeInput(*it->second);
      it = inputs.erase(it);
      changed = true;
    }
    for (int i = 0; i < wantedIn.size(); ++i) {
      if (inputs.count(wantedIn[i])) continue;
      auto input = std::make_unique<Input>();
      input->name = wantedIn[i];
      input->owner = owner;
      if (midiInOpen(&input->handle, static_cast<UINT>(i), reinterpret_cast<DWORD_PTR>(&onInput), reinterpret_cast<DWORD_PTR>(input.get()), CALLBACK_FUNCTION) != MMSYSERR_NOERROR) continue;
      addBuffers(*input);
      midiInStart(input->handle);
      inputs[wantedIn[i]] = std::move(input);
      changed = true;
    }
    for (auto it = outputs.begin(); it != outputs.end();) {
      if (wantedOut.contains(it->first)) { ++it; continue; }
      midiOutClose(it->second);
      it = outputs.erase(it);
      changed = true;
    }
    for (int i = 0; i < wantedOut.size(); ++i) {
      if (outputs.count(wantedOut[i])) continue;
      HMIDIOUT handle = nullptr;
      if (midiOutOpen(&handle, static_cast<UINT>(i), 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) continue;
      outputs[wantedOut[i]] = handle;
      changed = true;
    }
    return changed;
  }
};
#else
struct MidiIo::Platform {};
#endif

MidiIo::MidiIo(QObject* parent) : QObject(parent), platform_(std::make_unique<Platform>()) {
  scan_.setInterval(2000);
  connect(&scan_, &QTimer::timeout, this, &MidiIo::rescan);
}

MidiIo::~MidiIo() { disable(); }

bool MidiIo::enable(QString* error) {
#ifdef _WIN32
  if (enabled_) return true;
  enabled_ = true;
  platform_->sync(this);
  scan_.start();
  emit devicesChanged();
  return true;
#else
  if (error) *error = tr("MIDI is not available on this platform yet.");
  return false;
#endif
}

void MidiIo::disable() {
  scan_.stop();
#ifdef _WIN32
  platform_->close();
#endif
  enabled_ = false;
}

void MidiIo::rescan() {
#ifdef _WIN32
  if (enabled_ && platform_->sync(this)) emit devicesChanged();
#endif
}

QStringList MidiIo::inputs() const {
  QStringList names;
#ifdef _WIN32
  for (const auto& [name, input] : platform_->inputs) names << name;
#endif
  return names;
}

QStringList MidiIo::outputs() const {
  QStringList names;
#ifdef _WIN32
  for (const auto& [name, output] : platform_->outputs) names << name;
#endif
  return names;
}

bool MidiIo::send(const QString& device, const std::vector<std::uint8_t>& bytes) {
  bool sent = false;
#ifdef _WIN32
  if (bytes.empty()) return false;
  for (const auto& [name, output] : platform_->outputs) {
    if (!device.isEmpty() && name != device) continue;
    if (bytes.size() <= 3 && bytes.front() != 0xf0) {
      DWORD packed = 0;
      for (std::size_t i = 0; i < bytes.size(); ++i) packed |= static_cast<DWORD>(bytes[i]) << (8 * i);
      sent = midiOutShortMsg(output, packed) == MMSYSERR_NOERROR || sent;
      continue;
    }
    std::vector<char> data(bytes.begin(), bytes.end());
    MIDIHDR header{};
    header.lpData = data.data();
    header.dwBufferLength = header.dwBytesRecorded = static_cast<DWORD>(data.size());
    if (midiOutPrepareHeader(output, &header, sizeof header) != MMSYSERR_NOERROR) continue;
    const bool taken = midiOutLongMsg(output, &header, sizeof header) == MMSYSERR_NOERROR;
    // The driver reads the buffer until it is done: a few milliseconds for the
    // messages sent here. One that never finishes is taken back.
    for (int wait = 0; taken && !(header.dwFlags & MHDR_DONE) && wait < 200; ++wait) Sleep(1);
    if (taken && !(header.dwFlags & MHDR_DONE)) midiOutReset(output);
    midiOutUnprepareHeader(output, &header, sizeof header);
    sent = taken || sent;
  }
#else
  (void)device;
  (void)bytes;
#endif
  return sent;
}

}  // namespace prism::ui
