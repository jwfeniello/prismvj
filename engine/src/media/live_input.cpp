#include "media/live_input.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define NOMINMAX
#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include "Processing.NDI.Lib.h"
#include "SpoutDX.h"
#include "output/display_windows.h"
#include "output/ndi.h"

namespace prism::media {

namespace {
template <typename T>
struct Com {
  T* p = nullptr;
  Com() = default;
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
  ~Com() { reset(); }
  void reset() { if (p) p->Release(); p = nullptr; }
  T** put() { reset(); return &p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};
std::string narrow(const wchar_t* text) {
  if (!text) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string out(size > 0 ? static_cast<std::size_t>(size - 1) : 0, '\0');
  if (size > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
  return out;
}
std::string code(const char* what, HRESULT result) {
  char text[128];
  std::snprintf(text, sizeof text, "%s (0x%08lx).", what, static_cast<unsigned long>(result));
  return text;
}
// BGRX rows (stride may be negative: first row at the end) to RGBA, bottom row first.
LiveFrame fromBgrx(const std::uint8_t* top, std::ptrdiff_t stride, std::uint32_t width, std::uint32_t height, bool mirror) {
  LiveFrame frame;
  frame.width = width;
  frame.height = height;
  frame.pixels.resize(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t y = 0; y < height; ++y) {
    const std::uint8_t* in = top + stride * static_cast<std::ptrdiff_t>(height - 1 - y);
    std::uint8_t* out = frame.pixels.data() + static_cast<std::size_t>(y) * width * 4;
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::uint8_t* pixel = in + (mirror ? width - 1 - x : x) * 4;
      out[x * 4] = pixel[2];
      out[x * 4 + 1] = pixel[1];
      out[x * 4 + 2] = pixel[0];
      out[x * 4 + 3] = 255;
    }
  }
  return frame;
}
struct MediaFoundation {
  HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED), started = MFStartup(MF_VERSION, MFSTARTUP_LITE);
  ~MediaFoundation() {
    if (SUCCEEDED(started)) MFShutdown();
    if (SUCCEEDED(com)) CoUninitialize();
  }
};
struct Devices {
  IMFActivate** list = nullptr;
  UINT32 count = 0;
  ~Devices() {
    for (UINT32 i = 0; i < count; ++i) list[i]->Release();
    CoTaskMemFree(list);
  }
  HRESULT find() {
    Com<IMFAttributes> wanted;
    HRESULT result = MFCreateAttributes(wanted.put(), 1);
    if (SUCCEEDED(result)) result = wanted->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (SUCCEEDED(result)) result = MFEnumDeviceSources(wanted.p, &list, &count);
    return result;
  }
  static std::string text(IMFActivate* device, const GUID& key) {
    WCHAR* value = nullptr;
    UINT32 length = 0;
    std::string out;
    if (SUCCEEDED(device->GetAllocatedString(key, &value, &length))) out = narrow(value);
    CoTaskMemFree(value);
    return out;
  }
};
}  // namespace

std::string LiveRequest::key() const {
  std::string out = kind + "|" + device;
  if (kind == "capture") out += "|" + std::to_string(width) + "x" + std::to_string(height) + (mirror ? "|mirror" : "");
  if (kind == "screen") out += cursor ? "|cursor" : "";
  return out;
}

std::vector<std::pair<std::string, std::string>> cameras() {
  std::vector<std::pair<std::string, std::string>> out;
  MediaFoundation foundation;
  Devices devices;
  if (FAILED(foundation.started) || FAILED(devices.find())) return out;
  for (UINT32 i = 0; i < devices.count; ++i)
    out.emplace_back(Devices::text(devices.list[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK), Devices::text(devices.list[i], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME));
  return out;
}

std::vector<std::string> spoutSenders() {
  std::vector<std::string> out;
  spoutSenderNames names;
  const int count = names.GetSenderCount();
  for (int i = 0; i < count; ++i) {
    char name[256] = {};
    if (names.GetSender(i, name, sizeof name)) out.emplace_back(name);
  }
  return out;
}

LiveInput::LiveInput(const LiveRequest& request, bool testMode) : thread_([this, request, testMode] { run(request, testMode); }) {}

LiveInput::~LiveInput() {
  stop_ = true;
  if (thread_.joinable()) thread_.join();
}

bool LiveInput::take(std::uint64_t& sequence, LiveFrame& frame) {
  std::lock_guard lock(mutex_);
  if (sequence == sequence_ || newest_.pixels.empty()) return false;
  std::swap(frame, newest_);
  newest_.pixels.clear();
  sequence = sequence_;
  return true;
}

std::string LiveInput::error() const {
  std::lock_guard lock(mutex_);
  return error_;
}

void LiveInput::publish(LiveFrame frame) {
  std::lock_guard lock(mutex_);
  newest_ = std::move(frame);
  ++sequence_;
  error_.clear();
}

void LiveInput::fail(const std::string& message) {
  std::lock_guard lock(mutex_);
  error_ = message;
}

void LiveInput::run(LiveRequest request, bool testMode) {
  if (testMode && request.device == "test") runTest(request);
  else if (request.kind == "capture") runCamera(request);
  else if (request.kind == "screen") runScreen(request);
  else if (request.kind == "spout") runSpout(request);
  else if (request.kind == "ndi") runNdi(request);
  else fail("Unknown live input " + request.kind + ".");
}

// Green over magenta (top over bottom), with a red column on the left.
void LiveInput::runTest(const LiveRequest& request) {
  const auto width = static_cast<std::uint32_t>(std::clamp(request.width, 16, 4096)), height = static_cast<std::uint32_t>(std::clamp(request.height, 16, 4096));
  std::vector<std::uint8_t> picture(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t y = 0; y < height; ++y)
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint8_t* pixel = picture.data() + (static_cast<std::size_t>(y) * width + x) * 4;  // BGRX, top row first
      const bool red = x < width / 4, top = y < height / 2;
      pixel[0] = !red && !top ? 255 : 0;
      pixel[1] = !red && top ? 255 : 0;
      pixel[2] = red || !top ? 255 : 0;
    }
  while (!stop_) {
    publish(fromBgrx(picture.data(), static_cast<std::ptrdiff_t>(width) * 4, width, height, request.mirror));
    Sleep(10);
  }
}

// ---------------------------------------------------------------- cameras

void LiveInput::runCamera(const LiveRequest& request) {
  MediaFoundation foundation;
  if (FAILED(foundation.started)) return fail(code("Media Foundation is not available", foundation.started));
  while (!stop_) {
    // Reopened when it goes away (unplugged, or taken by another program).
    [&] {
      Devices devices;
      HRESULT result = devices.find();
      if (FAILED(result)) return fail(code("Cameras cannot be listed", result));
      IMFActivate* chosen = nullptr;
      for (UINT32 i = 0; i < devices.count && !chosen; ++i)
        if (request.device.empty() || Devices::text(devices.list[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK) == request.device ||
            Devices::text(devices.list[i], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME) == request.device)
          chosen = devices.list[i];
      if (!chosen) return fail(request.device.empty() ? "No camera or capture device is connected." : "That camera is not connected.");
      Com<IMFMediaSource> source;
      if (FAILED(result = chosen->ActivateObject(__uuidof(IMFMediaSource), reinterpret_cast<void**>(source.put()))))
        return fail(result == E_ACCESSDENIED ? "Windows does not let this app use the camera (Settings, Privacy, Camera)." : code("The camera does not open; another program may be using it", result));
      struct Shutdown { IMFMediaSource* source; ~Shutdown() { source->Shutdown(); } } shutdown{source.p};
      Com<IMFAttributes> options;
      MFCreateAttributes(options.put(), 1);
      options->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);  // converts to RGB
      Com<IMFSourceReader> reader;
      if (FAILED(result = MFCreateSourceReaderFromMediaSource(source.p, options.p, reader.put()))) return fail(code("The camera cannot be read", result));
      const auto stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
      // The size nearest to the wanted one, at its highest rate up to 60.
      UINT32 width = 0, height = 0;
      double best = 1e300;
      DWORD bestType = 0;
      for (DWORD i = 0;; ++i) {
        Com<IMFMediaType> type;
        if (FAILED(reader->GetNativeMediaType(stream, i, type.put()))) break;
        UINT32 w = 0, h = 0, top = 0, bottom = 1;
        MFGetAttributeSize(type.p, MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(type.p, MF_MT_FRAME_RATE, &top, &bottom);
        const double fps = bottom ? static_cast<double>(top) / bottom : 0;
        const double cost = std::abs(double(w) - request.width) + std::abs(double(h) - request.height) + std::abs(std::min(fps, 60.0) - 60) / 100;
        if (w && h && cost < best) { best = cost; bestType = i; width = w; height = h; }
      }
      if (!width) return fail("The camera offers no picture size.");
      Com<IMFMediaType> native, rgb;
      reader->GetNativeMediaType(stream, bestType, native.put());
      reader->SetCurrentMediaType(stream, nullptr, native.p);
      MFCreateMediaType(rgb.put());
      rgb->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
      rgb->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
      if (FAILED(result = reader->SetCurrentMediaType(stream, nullptr, rgb.p))) return fail(code("The camera's format cannot be converted", result));
      Com<IMFMediaType> current;
      reader->GetCurrentMediaType(stream, current.put());
      MFGetAttributeSize(current.p, MF_MT_FRAME_SIZE, &width, &height);
      UINT32 packed = 0;
      LONG stride = 0;
      if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &packed))) stride = static_cast<LONG>(packed);
      else if (FAILED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, width, &stride))) stride = static_cast<LONG>(width) * 4;
      while (!stop_) {
        DWORD flags = 0;
        Com<IMFSample> sample;
        result = reader->ReadSample(stream, 0, nullptr, &flags, nullptr, sample.put());
        if (FAILED(result) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) return fail(code("The camera stopped", result));
        if (!sample) continue;
        Com<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        DWORD size = 0;
        if (FAILED(sample->ConvertToContiguousBuffer(buffer.put())) || FAILED(buffer->Lock(&data, nullptr, &size))) continue;
        const auto row = static_cast<std::size_t>(std::abs(stride));
        if (size >= row * height) publish(fromBgrx(stride < 0 ? data + row * (height - 1) : data, stride, width, height, request.mirror));
        buffer->Unlock();
      }
    }();
    for (int i = 0; i < 20 && !stop_; ++i) Sleep(100);
  }
}

// ---------------------------------------------------------------- a display

namespace {
// The pointer, drawn where it is into the BGRX picture of the display.
void drawCursor(std::vector<std::uint8_t>& picture, int width, int height, int left, int top) {
  CURSORINFO info{sizeof info};
  if (!GetCursorInfo(&info) || !(info.flags & CURSOR_SHOWING)) return;
  ICONINFO icon{};
  if (!GetIconInfo(info.hCursor, &icon)) return;
  BITMAP mask{};
  GetObject(icon.hbmMask, sizeof mask, &mask);
  const int w = mask.bmWidth, h = icon.hbmColor ? mask.bmHeight : mask.bmHeight / 2;
  const int x0 = info.ptScreenPos.x - static_cast<int>(icon.xHotspot) - left, y0 = info.ptScreenPos.y - static_cast<int>(icon.yHotspot) - top;
  if (icon.hbmMask) DeleteObject(icon.hbmMask);
  if (icon.hbmColor) DeleteObject(icon.hbmColor);
  if (w <= 0 || h <= 0 || w > 512 || h > 512 || x0 >= width || y0 >= height || x0 + w <= 0 || y0 + h <= 0) return;
  BITMAPINFO format{};
  format.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
  void* bits = nullptr;
  const HDC dc = CreateCompatibleDC(nullptr);
  const HBITMAP bitmap = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bitmap) {
    const HGDIOBJ old = SelectObject(dc, bitmap);
    auto* box = static_cast<std::uint8_t*>(bits);
    const auto each = [&](auto copy) {
      for (int y = std::max(0, -y0); y < h && y0 + y < height; ++y)
        for (int x = std::max(0, -x0); x < w && x0 + x < width; ++x)
          copy(box + (static_cast<std::size_t>(y) * w + x) * 4, picture.data() + (static_cast<std::size_t>(y0 + y) * width + static_cast<std::size_t>(x0 + x)) * 4);
    };
    each([](std::uint8_t* mine, const std::uint8_t* theirs) { std::memcpy(mine, theirs, 4); });
    DrawIconEx(dc, 0, 0, info.hCursor, w, h, 0, nullptr, DI_NORMAL);
    GdiFlush();
    each([](const std::uint8_t* mine, std::uint8_t* theirs) { std::memcpy(theirs, mine, 3); });
    SelectObject(dc, old);
    DeleteObject(bitmap);
  }
  DeleteDC(dc);
}
}  // namespace

void LiveInput::runScreen(const LiveRequest& request) {
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // physical pixels
  while (!stop_) {
    [&] {
      const auto displays = output::listDisplays();
      const auto wanted = std::find_if(displays.begin(), displays.end(), [&](const output::Display& d) { return request.device.empty() ? d.primary : d.id == request.device; });
      if (wanted == displays.end()) return fail("That display is not connected.");
      Com<IDXGIFactory1> factory;
      HRESULT result = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.put()));
      if (FAILED(result)) return fail(code("The display cannot be captured", result));
      Com<IDXGIAdapter1> adapter;
      Com<IDXGIOutput1> output;
      for (UINT a = 0; !output && factory->EnumAdapters1(a, adapter.put()) == S_OK; ++a) {
        Com<IDXGIOutput> candidate;
        for (UINT o = 0; !output && adapter->EnumOutputs(o, candidate.put()) == S_OK; ++o) {
          DXGI_OUTPUT_DESC description{};
          candidate->GetDesc(&description);
          if (description.DesktopCoordinates.left == wanted->x && description.DesktopCoordinates.top == wanted->y) candidate->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(output.put()));
        }
        if (output) break;
      }
      if (!output) return fail("That display cannot be captured.");
      Com<ID3D11Device> device;
      Com<ID3D11DeviceContext> context;
      if (FAILED(result = D3D11CreateDevice(adapter.p, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()))) return fail(code("The display cannot be captured", result));
      Com<IDXGIOutputDuplication> duplication;
      if (FAILED(result = output->DuplicateOutput(device.p, duplication.put())))
        return fail(result == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE ? "Too many programs capture this display." : code("The display cannot be captured", result));
      Com<ID3D11Texture2D> staging;
      D3D11_TEXTURE2D_DESC held{};
      std::vector<std::uint8_t> picture;
      POINT lastCursor{-1, -1};
      auto next = std::chrono::steady_clock::now();
      while (!stop_) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        Com<IDXGIResource> resource;
        result = duplication->AcquireNextFrame(50, &info, resource.put());
        if (result == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(result)) return fail("The display changed; capturing starts again.");  // resolution, UAC, another GPU
        struct Release { IDXGIOutputDuplication* from; ~Release() { from->ReleaseFrame(); } } release{duplication.p};
        Com<ID3D11Texture2D> texture;
        if (info.LastPresentTime.QuadPart && SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.put())))) {
          D3D11_TEXTURE2D_DESC description{};
          texture->GetDesc(&description);
          if (!staging || held.Width != description.Width || held.Height != description.Height) {
            held = description;
            description.Usage = D3D11_USAGE_STAGING;
            description.BindFlags = 0;
            description.MiscFlags = 0;
            description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&description, nullptr, staging.put()))) return fail("The display cannot be captured.");
          }
          context->CopyResource(staging.p, texture.p);
          D3D11_MAPPED_SUBRESOURCE mapped{};
          if (FAILED(context->Map(staging.p, 0, D3D11_MAP_READ, 0, &mapped))) continue;
          const std::size_t row = static_cast<std::size_t>(held.Width) * 4;
          picture.resize(row * held.Height);
          for (UINT y = 0; y < held.Height; ++y) std::memcpy(picture.data() + row * y, static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(mapped.RowPitch) * y, row);
          context->Unmap(staging.p, 0);
        }
        POINT cursor{};
        GetCursorPos(&cursor);
        const bool pointer = request.cursor && (cursor.x != lastCursor.x || cursor.y != lastCursor.y);
        if (picture.empty() || (!info.LastPresentTime.QuadPart && !pointer)) continue;
        lastCursor = cursor;
        std::vector<std::uint8_t> shown = picture;
        if (request.cursor) drawCursor(shown, static_cast<int>(held.Width), static_cast<int>(held.Height), wanted->x, wanted->y);
        publish(fromBgrx(shown.data(), static_cast<std::ptrdiff_t>(held.Width) * 4, held.Width, held.Height, false));
        // At most 60 a second.
        next += std::chrono::microseconds(16667);
        if (const auto now = std::chrono::steady_clock::now(); next > now) std::this_thread::sleep_until(next);
        else next = now;
      }
    }();
    for (int i = 0; i < 5 && !stop_; ++i) Sleep(100);
  }
}

// ---------------------------------------------------------------- Spout and NDI

void LiveInput::runSpout(const LiveRequest& request) {
  spoutDX spout;
  if (!spout.OpenDirectX11()) return fail("Direct3D 11 is not available for Spout.");
  spout.SetReceiverName(request.device.empty() ? nullptr : request.device.c_str());
  std::vector<std::uint8_t> pixels;
  unsigned int width = 0, height = 0;
  while (!stop_) {
    // Inverted: bottom row first, as the compositor keeps textures.
    const bool ok = spout.ReceiveImage(pixels.empty() ? nullptr : pixels.data(), width, height, false, true);
    if (ok && spout.IsUpdated()) {
      width = spout.GetSenderWidth();
      height = spout.GetSenderHeight();
      const DXGI_FORMAT format = spout.GetSenderFormat();
      spout.SetSwap(format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8X8_UNORM || format == 0);
      pixels.assign(static_cast<std::size_t>(width) * height * 4, 0);
      continue;
    }
    if (ok && !pixels.empty() && spout.IsFrameNew()) {
      LiveFrame frame;
      frame.pixels = pixels;
      frame.width = width;
      frame.height = height;
      frame.alpha = true;
      publish(std::move(frame));
    } else {
      if (!ok) fail(request.device.empty() ? "No Spout sender is running." : "The Spout sender " + request.device + " is not running.");
      Sleep(ok ? 1 : 20);
    }
  }
  spout.ReleaseReceiver();
  spout.CloseDirectX11();
}

void LiveInput::runNdi(const LiveRequest& request) {
  std::string problem;
  const auto* lib = static_cast<const NDIlib_v6*>(output::loadNdi(&problem));
  if (!lib) return fail(problem);
  if (request.device.empty()) return fail("Choose an NDI source.");
  NDIlib_recv_create_v3_t create = {};
  create.source_to_connect_to.p_ndi_name = request.device.c_str();
  create.color_format = NDIlib_recv_color_format_RGBX_RGBA;
  create.bandwidth = NDIlib_recv_bandwidth_highest;
  create.allow_video_fields = false;
  create.p_ndi_recv_name = "PrismVJ";
  const NDIlib_recv_instance_t receiver = lib->recv_create_v3(&create);
  if (!receiver) return fail("The NDI receiver could not be created.");
  while (!stop_) {
    NDIlib_video_frame_v2_t frame = {};
    const NDIlib_frame_type_e type = lib->recv_capture_v2(receiver, &frame, nullptr, nullptr, 100);
    if (type == NDIlib_frame_type_video) {
      if (frame.p_data && (frame.FourCC == NDIlib_FourCC_video_type_RGBA || frame.FourCC == NDIlib_FourCC_video_type_RGBX)) {
        LiveFrame out;
        out.width = static_cast<std::uint32_t>(frame.xres);
        out.height = static_cast<std::uint32_t>(frame.yres);
        out.alpha = frame.FourCC == NDIlib_FourCC_video_type_RGBA;
        const std::size_t row = static_cast<std::size_t>(out.width) * 4;
        out.pixels.resize(row * out.height);
        for (std::uint32_t y = 0; y < out.height; ++y) std::memcpy(out.pixels.data() + row * y, frame.p_data + static_cast<std::ptrdiff_t>(frame.line_stride_in_bytes) * static_cast<std::ptrdiff_t>(out.height - 1 - y), row);
        publish(std::move(out));
      }
      lib->recv_free_video_v2(receiver, &frame);
    } else if (type == NDIlib_frame_type_error || (type == NDIlib_frame_type_none && lib->recv_get_no_connections && lib->recv_get_no_connections(receiver) == 0)) {
      fail("Waiting for the NDI source " + request.device + ".");
    }
  }
  lib->recv_destroy(receiver);
}

}  // namespace prism::media
