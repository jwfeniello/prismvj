#include "audio/audio_input.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

#include "audio/audio_track.h"
#include "platform/multimedia_thread.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#endif

namespace prism::audio {

void AudioInput::setListener(Listener listener) {
  std::lock_guard lock(mutex_);
  listener_ = std::move(listener);
}

void AudioInput::readTap(std::array<float, kTapFrames>& out) const {
  std::lock_guard lock(mutex_);
  for (std::size_t i = 0; i < kTapFrames; ++i) out[i] = tap_[(at_ + i) % kTapFrames];
}

void AudioInput::deliver(const float* samples, std::size_t frames, int channels) {
  if (channels < 1) return;
  std::lock_guard lock(mutex_);
  for (std::size_t i = 0; i < frames; ++i) {
    float sum = 0;
    for (int channel = 0; channel < channels; ++channel) sum += samples[i * static_cast<std::size_t>(channels) + static_cast<std::size_t>(channel)];
    tap_[at_] = sum / static_cast<float>(channels);
    at_ = (at_ + 1) % kTapFrames;
  }
  if (listener_) listener_(samples, frames, channels);
}

#ifdef _WIN32
namespace {
// PKEY_Device_FriendlyName (its header's definitions live in audio_output.cpp).
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
template <typename T>
struct Com {
  T* p = nullptr;
  ~Com() { if (p) p->Release(); }
  T** put() { return &p; }
  T* operator->() const { return p; }
};
std::string narrow(const wchar_t* text) {
  if (!text) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string out(size > 0 ? static_cast<std::size_t>(size - 1) : 0, '\0');
  if (size > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
  return out;
}
std::wstring widen(const std::string& text) {
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  std::wstring out(size > 0 ? static_cast<std::size_t>(size - 1) : 0, L'\0');
  if (size > 1) MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), size);
  return out;
}
std::string nameOf(IMMDevice* device) {
  Com<IPropertyStore> properties;
  std::string name;
  if (FAILED(device->OpenPropertyStore(STGM_READ, properties.put()))) return name;
  PROPVARIANT value;
  PropVariantInit(&value);
  if (SUCCEEDED(properties->GetValue(kFriendlyName, &value)) && value.vt == VT_LPWSTR) name = narrow(value.pwszVal);
  PropVariantClear(&value);
  return name;
}
std::string code(const char* what, HRESULT result) {
  char text[128];
  std::snprintf(text, sizeof text, "%s (0x%08lx).", what, static_cast<unsigned long>(result));
  return text;
}
struct Apartment {
  HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};
}  // namespace

std::vector<std::pair<std::string, std::string>> AudioInput::devices() {
  std::vector<std::pair<std::string, std::string>> out;
  Apartment apartment;
  Com<IMMDeviceEnumerator> enumerator;
  Com<IMMDeviceCollection> list;
  UINT count = 0;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()))) ||
      FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, list.put())) || FAILED(list->GetCount(&count)))
    return out;
  for (UINT i = 0; i < count; ++i) {
    Com<IMMDevice> device;
    LPWSTR id = nullptr;
    if (FAILED(list->Item(i, device.put())) || FAILED(device->GetId(&id))) continue;
    out.emplace_back(narrow(id), nameOf(device.p));
    CoTaskMemFree(id);
  }
  return out;
}

void AudioInput::run(std::string wanted, std::string* error, std::atomic<int>* ready) {
  const auto fail = [&](const std::string& message) { if (error) *error = message; ready->store(-1); };
  Apartment apartment;
  Com<IMMDeviceEnumerator> enumerator;
  Com<IMMDevice> device;
  Com<IAudioClient> client;
  Com<IAudioCaptureClient> capture;
  HRESULT result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()));
  if (FAILED(result)) return fail(code("Sound devices are not available", result));
  result = wanted == "default" ? enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, device.put()) : enumerator->GetDevice(widen(wanted).c_str(), device.put());
  if (FAILED(result)) return fail(wanted == "default" ? "There is no audio input device." : "That audio input is not connected.");
  name_ = nameOf(device.p);
  if (FAILED(result = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put())))) return fail(code("The audio input does not open", result));
  // As many channels as the device has (timecode may be on any), at 48 kHz float.
  WAVEFORMATEX* mix = nullptr;
  int channels = 2;
  if (SUCCEEDED(client->GetMixFormat(&mix)) && mix) { channels = std::clamp<int>(mix->nChannels, 1, 32); CoTaskMemFree(mix); }
  WAVEFORMATEXTENSIBLE format{};
  format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  format.Format.nChannels = static_cast<WORD>(channels);
  format.Format.nSamplesPerSec = kSampleRate;
  format.Format.wBitsPerSample = 32;
  format.Format.nBlockAlign = static_cast<WORD>(channels * 4);
  format.Format.nAvgBytesPerSec = kSampleRate * static_cast<DWORD>(channels) * 4;
  format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  format.Samples.wValidBitsPerSample = 32;
  format.dwChannelMask = channels == 1 ? SPEAKER_FRONT_CENTER : channels == 2 ? SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT : 0;
  format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
  if (FAILED(result = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 200'000, 0,
                                         reinterpret_cast<WAVEFORMATEX*>(&format), nullptr)))
    return fail(result == E_ACCESSDENIED ? "Windows does not let this app use the microphone (Settings, Privacy, Microphone)." : code("The audio input does not start", result));
  const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  struct Close { HANDLE handle; ~Close() { CloseHandle(handle); } } close{event};
  if (FAILED(result = client->SetEventHandle(event)) || FAILED(result = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(capture.put()))) || FAILED(result = client->Start()))
    return fail(code("The audio input does not start", result));
  const platform::MultimediaThread multimedia;
  ready->store(1);
  std::vector<float> silence;
  bool lost = false;
  while (!stop_ && !lost) {
    if (WaitForSingleObject(event, 200) != WAIT_OBJECT_0) continue;
    UINT32 packet = 0;
    while (!lost) {
      if (FAILED(capture->GetNextPacketSize(&packet))) { lost = true; break; }
      if (!packet) break;
      BYTE* data = nullptr;
      UINT32 frames = 0;
      DWORD flags = 0;
      if (FAILED(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) { lost = true; break; }
      if (flags & AUDCLNT_BUFFERFLAGS_SILENT) { silence.assign(static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels), 0.0f); deliver(silence.data(), frames, channels); }
      else deliver(reinterpret_cast<const float*>(data), frames, channels);
      capture->ReleaseBuffer(frames);
    }
  }
  client->Stop();
}

bool AudioInput::start(const std::string& device, std::string* error) {
  stop();
  stop_ = false;
  device_ = device;
  std::atomic<int> ready{0};
  std::string problem;
  thread_ = std::thread([this, device, &problem, &ready] { run(device, &problem, &ready); running_ = false; });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (ready == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  if (ready != 1) {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (error) *error = problem.empty() ? "The audio input did not start." : problem;
    device_.clear();
    return false;
  }
  running_ = true;
  return true;
}

void AudioInput::stop() {
  stop_ = true;
  if (thread_.joinable()) thread_.join();
  running_ = false;
  device_.clear();
  std::lock_guard lock(mutex_);
  tap_.fill(0);
}
#else
std::vector<std::pair<std::string, std::string>> AudioInput::devices() { return {}; }
void AudioInput::run(std::string, std::string*, std::atomic<int>*) {}
bool AudioInput::start(const std::string&, std::string* error) {
  if (error) *error = "Audio input is not available on this platform yet.";
  return false;
}
void AudioInput::stop() {}
#endif

}  // namespace prism::audio
