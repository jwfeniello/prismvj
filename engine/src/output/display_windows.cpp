#include "output/display_windows.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <shellscalingapi.h>
#include <wrl/client.h>
#endif

namespace prism::output {

Placement placeWindow(const WindowRequest& request, const std::vector<Display>& displays, bool seenBefore) {
  Placement out;
  const auto chosen = std::find_if(displays.begin(), displays.end(), [&](const Display& d) { return !request.displayId.empty() && d.id == request.displayId; });
  if (chosen != displays.end() && displays.size() > 1) return {chosen->x, chosen->y, chosen->width, chosen->height, true, false};
  if (chosen == displays.end() && seenBefore) {
    out.hidden = true;
    return out;
  }
  // A window with the screen's proportions, at most 80 % of the display.
  Display on;
  on.width = 1280;
  on.height = 720;
  const auto primary = std::find_if(displays.begin(), displays.end(), [](const Display& d) { return d.primary; });
  if (chosen != displays.end()) on = *chosen;
  else if (primary != displays.end()) on = *primary;
  else if (!displays.empty()) on = displays.front();
  const double width = std::max(160, request.width), height = std::max(90, request.height);
  const double scale = std::min({1.0, on.width * 0.8 / width, on.height * 0.8 / height});
  out.width = std::max(1, static_cast<int>(std::lround(width * scale)));
  out.height = std::max(1, static_cast<int>(std::lround(height * scale)));
  out.x = on.x + (on.width - out.width) / 2;
  out.y = on.y + (on.height - out.height) / 2;
  return out;
}

#ifdef _WIN32
namespace {
using Microsoft::WRL::ComPtr;

std::string narrow(const wchar_t* text) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string out(size > 1 ? static_cast<std::size_t>(size - 1) : 0, '\0');
  if (size > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
  return out;
}
std::wstring widen(const std::string& text) {
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(std::max(0, size)), L'\0');
  if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}
// Physical pixels, whatever the process was told about scaling.
struct PhysicalPixels {
  DPI_AWARENESS_CONTEXT before = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  ~PhysicalPixels() { if (before) SetThreadDpiAwarenessContext(before); }
};

// Names like "DELL U2720Q" by GDI device name ("\\.\DISPLAY1").
std::map<std::wstring, std::string> friendlyNames() {
  std::map<std::wstring, std::string> names;
  UINT32 pathCount = 0, modeCount = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return names;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) return names;
  for (UINT32 i = 0; i < pathCount; ++i) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof source, paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id};
    DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
    target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof target, paths[i].targetInfo.adapterId, paths[i].targetInfo.id};
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS && DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS && target.monitorFriendlyDeviceName[0])
      names[source.viewGdiDeviceName] = narrow(target.monitorFriendlyDeviceName);
  }
  return names;
}

struct MonitorWalk {
  std::vector<Display> out;
  std::map<std::wstring, std::string> names = friendlyNames();
};
BOOL CALLBACK addMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
  auto& walk = *reinterpret_cast<MonitorWalk*>(data);
  MONITORINFOEXW info{};
  info.cbSize = sizeof info;
  if (!GetMonitorInfoW(monitor, &info)) return TRUE;
  Display d;
  d.x = info.rcMonitor.left;
  d.y = info.rcMonitor.top;
  d.width = info.rcMonitor.right - info.rcMonitor.left;
  d.height = info.rcMonitor.bottom - info.rcMonitor.top;
  d.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
  DISPLAY_DEVICEW device{};
  device.cb = sizeof device;
  d.id = EnumDisplayDevicesW(info.szDevice, 0, &device, EDD_GET_DEVICE_INTERFACE_NAME) && device.DeviceID[0] ? narrow(device.DeviceID) : narrow(info.szDevice);
  const auto name = walk.names.find(info.szDevice);
  d.label = name != walk.names.end() ? name->second : "Display " + std::to_string(walk.out.size() + 1);
  DEVMODEW mode{};
  mode.dmSize = sizeof mode;
  if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) d.refreshRate = mode.dmDisplayFrequency;
  UINT dpiX = 96, dpiY = 96;
  if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY))) d.scale = dpiX / 96.0;
  walk.out.push_back(std::move(d));
  return TRUE;
}
}  // namespace

std::vector<Display> listDisplays() {
  const PhysicalPixels pixels;
  MonitorWalk walk;
  EnumDisplayMonitors(nullptr, nullptr, addMonitor, reinterpret_cast<LPARAM>(&walk));
  std::stable_sort(walk.out.begin(), walk.out.end(), [](const Display& a, const Display& b) { return a.primary > b.primary; });
  return std::move(walk.out);
}

struct DisplayWindows::Impl {
  struct Entry {
    WindowRequest request;
    WindowState state;
    bool seen = false;  // its display was there once
  };
  static constexpr UINT kWork = WM_APP + 1;
  static constexpr const wchar_t* kClass = L"PrismVJOutput";

  bool hidden = false;
  std::function<void()> onDisplaysChanged;
  std::thread thread;
  mutable std::mutex mutex;
  std::condition_variable started;
  std::deque<std::function<void()>> work;
  std::map<std::string, Entry> entries;  // written by the window thread, under `mutex`
  std::vector<std::string> closed;
  HWND control = nullptr;  // never shown: receives work and WM_DISPLAYCHANGE
  bool ready = false;

  void post(std::function<void()> task) {
    {
      std::lock_guard lock(mutex);
      work.push_back(std::move(task));
    }
    PostMessageW(control, kWork, 0, 0);
  }

  static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self) {
      switch (message) {
        case kWork: self->drain(); return 0;
        case WM_DISPLAYCHANGE:
          if (window == self->control) {
            self->arrange();
            if (self->onDisplaysChanged) self->onDisplaysChanged();
          }
          break;
        case WM_KEYDOWN:
          if (wParam != VK_ESCAPE) break;
          self->dismiss(window);
          return 0;
        case WM_CLOSE: self->dismiss(window); return 0;
        case WM_SIZE: self->measure(window); break;
        case WM_ERASEBKGND: return 1;
        case WM_SETCURSOR:
          if (LOWORD(lParam) != HTCLIENT) break;
          SetCursor(nullptr);
          return TRUE;
        default: break;
      }
    }
    return DefWindowProcW(window, message, wParam, lParam);
  }

  void drain() {
    for (;;) {
      std::function<void()> task;
      {
        std::lock_guard lock(mutex);
        if (work.empty()) return;
        task = std::move(work.front());
        work.pop_front();
      }
      task();
    }
  }
  std::map<std::string, Entry>::iterator find(HWND window) {
    return std::find_if(entries.begin(), entries.end(), [&](const auto& item) { return item.second.state.window == window; });
  }
  void dismiss(HWND window) {
    ShowWindow(window, SW_HIDE);
    std::lock_guard lock(mutex);
    if (const auto found = find(window); found != entries.end()) closed.push_back(found->first);
  }
  void measure(HWND window) {
    RECT client{};
    GetClientRect(window, &client);
    std::lock_guard lock(mutex);
    if (const auto found = find(window); found != entries.end()) {
      found->second.state.width = client.right;
      found->second.state.height = client.bottom;
    }
  }

  void apply(const WindowRequest& request) {
    const std::vector<Display> displays = listDisplays();
    HWND window = nullptr;
    bool seen = false;
    {
      std::lock_guard lock(mutex);
      Entry& entry = entries[request.screenId];
      if (entry.request.displayId != request.displayId) entry.seen = false;
      entry.request = request;
      entry.seen = entry.seen || std::any_of(displays.begin(), displays.end(), [&](const Display& d) { return d.id == request.displayId; });
      window = static_cast<HWND>(entry.state.window);
      seen = entry.seen;
    }
    const Placement place = placeWindow(request, displays, seen);
    const DWORD style = place.fullscreen ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    RECT bounds{place.x, place.y, place.x + place.width, place.y + place.height};
    if (!place.fullscreen) AdjustWindowRectEx(&bounds, style, FALSE, 0);
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    const std::wstring title = widen(request.title);
    if (!window) {
      window = CreateWindowExW(0, kClass, title.c_str(), style, bounds.left, bounds.top, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), this);
      if (!window) return;
    } else if (!place.hidden) {
      SetWindowTextW(window, title.c_str());
      SetWindowLongPtrW(window, GWL_STYLE, static_cast<LONG_PTR>(style | (IsWindowVisible(window) ? WS_VISIBLE : 0)));
    }
    if (!place.hidden) SetWindowPos(window, place.fullscreen ? HWND_TOPMOST : HWND_NOTOPMOST, bounds.left, bounds.top, width, height, SWP_NOACTIVATE | SWP_FRAMECHANGED);
    const bool show = !hidden && !place.hidden;
    ShowWindow(window, show ? SW_SHOWNOACTIVATE : SW_HIDE);
    RECT client{};
    GetClientRect(window, &client);
    {
      std::lock_guard lock(mutex);
      entries[request.screenId].state = {window, static_cast<int>(client.right), static_cast<int>(client.bottom), place.fullscreen, show};
    }
    keepAwake();
  }
  // The displays changed: every window goes where it belongs now.
  void arrange() {
    std::vector<WindowRequest> requests;
    {
      std::lock_guard lock(mutex);
      for (const auto& [id, entry] : entries) requests.push_back(entry.request);
    }
    for (const WindowRequest& request : requests) apply(request);
  }
  void destroy(const std::string& screenId) {
    HWND window = nullptr;
    {
      std::lock_guard lock(mutex);
      const auto found = entries.find(screenId);
      if (found == entries.end()) return;
      window = static_cast<HWND>(found->second.state.window);
      entries.erase(found);
    }
    if (window) DestroyWindow(window);
    keepAwake();
  }
  // Displays do not sleep while an output is showing.
  void keepAwake() {
    std::lock_guard lock(mutex);
    const bool showing = std::any_of(entries.begin(), entries.end(), [](const auto& item) { return item.second.state.visible; });
    SetThreadExecutionState(showing ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
  }

  void run() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW type{};
    type.cbSize = sizeof type;
    type.lpfnWndProc = &Impl::proc;
    type.hInstance = GetModuleHandleW(nullptr);
    type.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    type.lpszClassName = kClass;
    RegisterClassExW(&type);
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, type.hInstance, this);
    {
      std::lock_guard lock(mutex);
      control = window;
      ready = true;
    }
    started.notify_all();
    MSG message;
    while (window && GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    std::vector<HWND> windows;
    {
      std::lock_guard lock(mutex);
      for (const auto& [id, entry] : entries) if (entry.state.window) windows.push_back(static_cast<HWND>(entry.state.window));
      entries.clear();
    }
    for (const HWND open : windows) DestroyWindow(open);
    if (window) DestroyWindow(window);
    SetThreadExecutionState(ES_CONTINUOUS);
  }
};

DisplayWindows::DisplayWindows(bool hidden, std::function<void()> onDisplaysChanged) : impl_(std::make_unique<Impl>()) {
  impl_->hidden = hidden;
  impl_->onDisplaysChanged = std::move(onDisplaysChanged);
  impl_->thread = std::thread([this] { impl_->run(); });
  std::unique_lock lock(impl_->mutex);
  impl_->started.wait(lock, [this] { return impl_->ready; });
}

DisplayWindows::~DisplayWindows() {
  if (impl_->control) impl_->post([] { PostQuitMessage(0); });
  impl_->thread.join();
}

void DisplayWindows::place(const WindowRequest& request) {
  if (impl_->control) impl_->post([impl = impl_.get(), request] { impl->apply(request); });
}

void DisplayWindows::close(const std::string& screenId) {
  if (impl_->control) impl_->post([impl = impl_.get(), screenId] { impl->destroy(screenId); });
}

std::optional<WindowState> DisplayWindows::state(const std::string& screenId) const {
  std::lock_guard lock(impl_->mutex);
  const auto found = impl_->entries.find(screenId);
  return found != impl_->entries.end() && found->second.state.window ? std::optional(found->second.state) : std::nullopt;
}

std::vector<std::string> DisplayWindows::takeClosed() {
  std::lock_guard lock(impl_->mutex);
  return std::exchange(impl_->closed, {});
}

void DisplayWindows::pressEscape(const std::string& screenId) {
  if (const auto found = state(screenId)) PostMessageW(static_cast<HWND>(found->window), WM_KEYDOWN, VK_ESCAPE, 0);
}

// ---------------------------------------------------------------- presenting

namespace {
// Contained and opaque, rows from the top as a swap chain has them.
constexpr UINT kChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
constexpr const char* kFit = R"(#version 300 es
precision highp float;
in vec2 uv;
uniform sampler2D uPicture;
uniform vec2 uFit;
out vec4 color;
void main() {
  vec2 p = (vec2(uv.x, 1.0 - uv.y) - 0.5) / uFit + 0.5;
  float inside = step(0.0, p.x) * step(p.x, 1.0) * step(0.0, p.y) * step(p.y, 1.0);
  color = vec4(texture(uPicture, p).rgb * inside, 1.0);
}
)";
void check(HRESULT result, const char* what) {
  if (SUCCEEDED(result)) return;
  char text[96];
  std::snprintf(text, sizeof text, "%s failed (0x%08lx).", what, static_cast<unsigned long>(result));
  throw std::runtime_error(text);
}
}  // namespace

struct WindowPresenter::Impl {
  gpu::Device& device;
  HWND window;
  ComPtr<IDXGISwapChain1> chain;
  HANDLE room = nullptr;  // signalled while the desktop can take another picture
  std::unique_ptr<gpu::Program> fit;
  std::unique_ptr<gpu::Texture> picture;

  Impl(gpu::Device& d, void* w) : device(d), window(static_cast<HWND>(w)), fit(d.createProgram(gpu::kFullscreenVertexShader, kFit)) {}
  ~Impl() { if (room) CloseHandle(room); }

  void createChain(std::uint32_t width, std::uint32_t height) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    auto* native = static_cast<ID3D11Device*>(device.nativeDevice());
    check(native->QueryInterface(IID_PPV_ARGS(&dxgi)), "Reading the DXGI device");
    check(dxgi->GetAdapter(&adapter), "Reading the adapter");
    check(adapter->GetParent(IID_PPV_ARGS(&factory)), "Reading the DXGI factory");
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = kChainFlags;
    check(factory->CreateSwapChainForHwnd(native, window, &desc, nullptr, nullptr, &chain), "Creating the output's swap chain");
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    ComPtr<IDXGISwapChain2> paced;
    check(chain.As(&paced), "Reading the output's swap chain");
    check(paced->SetMaximumFrameLatency(3), "Setting the output's latency");
    room = paced->GetFrameLatencyWaitableObject();
  }
};

WindowPresenter::WindowPresenter(gpu::Device& device, void* window) : impl_(std::make_unique<Impl>(device, window)) {}
WindowPresenter::~WindowPresenter() = default;
const gpu::Texture* WindowPresenter::shown() const { return impl_->picture.get(); }

bool WindowPresenter::present(const gpu::Texture& picture, int width, int height) {
  if (width <= 0 || height <= 0) return true;  // minimized
  Impl& d = *impl_;
  const auto w = static_cast<std::uint32_t>(width), h = static_cast<std::uint32_t>(height);
  if (!d.chain) d.createChain(w, h);
  // Present waits once the desktop is three pictures behind, for 40 ms and more
  // while a browser or a player draws: every output and the preview with it.
  if (d.room && WaitForSingleObject(d.room, 0) == WAIT_TIMEOUT) return false;
  if (!d.picture || d.picture->width() != w || d.picture->height() != h) {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    d.chain->GetDesc1(&desc);
    if (desc.Width != w || desc.Height != h) check(d.chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, kChainFlags), "Resizing the output");
    d.picture = d.device.createTexture(w, h);
  }
  const double scale = std::min(static_cast<double>(w) / picture.width(), static_cast<double>(h) / picture.height());
  d.device.draw(*d.fit, *d.picture, {{"uFit", {picture.width() * scale / w, picture.height() * scale / h}}}, {{"uPicture", &picture}});
  ComPtr<ID3D11Texture2D> back;
  check(d.chain->GetBuffer(0, IID_PPV_ARGS(&back)), "Reading the output's back buffer");
  static_cast<ID3D11DeviceContext*>(d.device.nativeContext())->CopyResource(back.Get(), static_cast<ID3D11Texture2D*>(d.device.nativeTexture(*d.picture)));
  // Not waiting for the display: the desktop takes the newest picture at its
  // own refresh, and one slow display cannot hold up the others.
  const HRESULT result = d.chain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
  if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET) check(result, "Presenting the output");
  return result != DXGI_ERROR_WAS_STILL_DRAWING;
}

#else
std::vector<Display> listDisplays() { return {}; }
struct DisplayWindows::Impl {};
DisplayWindows::DisplayWindows(bool, std::function<void()>) {}
DisplayWindows::~DisplayWindows() = default;
void DisplayWindows::place(const WindowRequest&) {}
void DisplayWindows::close(const std::string&) {}
std::optional<WindowState> DisplayWindows::state(const std::string&) const { return std::nullopt; }
std::vector<std::string> DisplayWindows::takeClosed() { return {}; }
void DisplayWindows::pressEscape(const std::string&) {}
struct WindowPresenter::Impl {};
WindowPresenter::WindowPresenter(gpu::Device&, void*) { throw std::runtime_error("Output windows are not available on this platform yet."); }
WindowPresenter::~WindowPresenter() = default;
bool WindowPresenter::present(const gpu::Texture&, int, int) { return true; }
const gpu::Texture* WindowPresenter::shown() const { return nullptr; }
#endif

}  // namespace prism::output
