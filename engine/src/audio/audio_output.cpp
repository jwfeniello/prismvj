#include "audio/audio_output.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include "audio/audio_track.h"
#include "platform/multimedia_thread.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// The GUIDs and property keys used here are defined in this file.
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#endif

namespace prism::audio {

#ifdef _WIN32
namespace {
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
  std::string out(size > 0 ? size - 1 : 0, '\0');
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
  if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR) name = narrow(value.pwszVal);
  PropVariantClear(&value);
  return name;
}
std::string hresult(const char* what, HRESULT code) {
  char text[96];
  std::snprintf(text, sizeof text, "%s failed (0x%08lx).", what, static_cast<unsigned long>(code));
  return text;
}
}  // namespace

std::vector<std::pair<std::string, std::string>> AudioOutput::devices() {
  std::vector<std::pair<std::string, std::string>> out;
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    Com<IMMDeviceEnumerator> enumerator;
    Com<IMMDeviceCollection> list;
    UINT count = 0;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()))) &&
        SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, list.put())))
      list->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
      Com<IMMDevice> device;
      LPWSTR id = nullptr;
      if (FAILED(list->Item(i, device.put())) || FAILED(device->GetId(&id))) continue;
      out.emplace_back(narrow(id), nameOf(device.p));
      CoTaskMemFree(id);
    }
  }
  if (SUCCEEDED(com)) CoUninitialize();
  return out;
}

void AudioOutput::run(const std::string& wanted, Render render, int bufferFrames, std::string* error, std::atomic<int>* ready) {
  const auto fail = [&](const std::string& message) { if (error) *error = message; ready->store(-1); };
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  struct Uninit { bool on; ~Uninit() { if (on) CoUninitialize(); } } uninit{SUCCEEDED(com)};
  Com<IMMDeviceEnumerator> devices;
  Com<IMMDevice> device;
  Com<IAudioClient> client;
  Com<IAudioRenderClient> output;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(devices.put()));
  if (FAILED(hr)) return fail(hresult("Creating the device enumerator", hr));
  hr = wanted == "default" ? devices->GetDefaultAudioEndpoint(eRender, eConsole, device.put()) : devices->GetDevice(widen(wanted).c_str(), device.put());
  DWORD state = 0;
  if (SUCCEEDED(hr) && wanted != "default" && (FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE)) hr = E_FAIL;
  if (FAILED(hr)) return fail(wanted == "default" ? "There is no audio output device." : "That audio output is not connected.");
  name_ = nameOf(device.p);
  if (FAILED(hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put())))) return fail(hresult("Opening the audio device", hr));
  WAVEFORMATEXTENSIBLE format{};
  format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  format.Format.nChannels = 2;
  format.Format.nSamplesPerSec = kSampleRate;
  format.Format.wBitsPerSample = 32;
  format.Format.nBlockAlign = 8;
  format.Format.nAvgBytesPerSec = kSampleRate * 8;
  format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  format.Samples.wValidBitsPerSample = 32;
  format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
  format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
  // The buffer the mix runs ahead by (100-ns units); the system converts the format.
  const REFERENCE_TIME duration = static_cast<REFERENCE_TIME>(10'000'000.0 * std::max(128, bufferFrames) / kSampleRate);
  hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                          duration, 0, reinterpret_cast<WAVEFORMATEX*>(&format), nullptr);
  if (FAILED(hr)) return fail(hresult("Starting the audio stream", hr));
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  struct Close { HANDLE h; ~Close() { if (h) CloseHandle(h); } } closeEvent{event};
  UINT32 capacity = 0;
  if (FAILED(hr = client->SetEventHandle(event)) || FAILED(hr = client->GetBufferSize(&capacity)) ||
      FAILED(hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(output.put()))))
    return fail(hresult("Preparing the audio stream", hr));
  REFERENCE_TIME streamLatency = 0;
  client->GetStreamLatency(&streamLatency);
  latency_ = static_cast<double>(capacity) / kSampleRate + streamLatency / 1e7;
  std::vector<float> scratch;
  const auto fill = [&](UINT32 frames) {
    BYTE* data = nullptr;
    if (frames == 0 || FAILED(output->GetBuffer(frames, &data))) return;
    scratch.resize(frames * 2);
    render(scratch.data(), frames);
    std::memcpy(data, scratch.data(), frames * 8);
    output->ReleaseBuffer(frames, 0);
    written_ += frames;
  };
  fill(capacity);
  if (FAILED(hr = client->Start())) return fail(hresult("Starting the audio device", hr));
  const platform::MultimediaThread multimedia;
  ready->store(1);
  while (!stop_) {
    if (WaitForSingleObject(event, 200) != WAIT_OBJECT_0) continue;
    UINT32 padding = 0;
    if (FAILED(client->GetCurrentPadding(&padding))) break;  // the device went away
    fill(capacity - padding);
  }
  client->Stop();
}

bool AudioOutput::start(const std::string& device, Render render, int bufferFrames, std::string* error) {
  stop();
  stop_ = false;
  std::atomic<int> ready{0};
  std::string problem;
  thread_ = std::thread([this, device, render, bufferFrames, &problem, &ready] { run(device, render, bufferFrames, &problem, &ready); running_ = false; });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (ready == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  if (ready != 1) {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (error) *error = problem.empty() ? "The audio device did not start." : problem;
    return false;
  }
  running_ = true;
  return true;
}

void AudioOutput::stop() {
  stop_ = true;
  if (thread_.joinable()) thread_.join();
  running_ = false;
}
#else
std::vector<std::pair<std::string, std::string>> AudioOutput::devices() { return {}; }
bool AudioOutput::start(const std::string&, Render, int, std::string* error) {
  if (error) *error = "Audio output is not available on this platform yet.";
  return false;
}
void AudioOutput::stop() {}
void AudioOutput::run(const std::string&, Render, int, std::string*, std::atomic<int>*) {}
#endif

}  // namespace prism::audio
