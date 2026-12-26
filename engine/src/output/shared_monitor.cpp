#include "output/shared_monitor.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>

namespace prism::output {

namespace {
const char* const kFlipFragment = R"(#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
void main() { frag = texture(uImage, vec2(uv.x, 1.0 - uv.y)); }
)";

template <typename T>
void releaseCom(T*& pointer) {
  if (pointer) pointer->Release();
  pointer = nullptr;
}
}  // namespace

struct SharedMonitor::Impl {
  struct Slot {
    ID3D11Texture2D* texture = nullptr;
    HANDLE handle = nullptr;  // in this process
    bool held = false;        // drawn into or shown
  };
  struct Drawing {
    MonitorFrame frame;
    Announce announce;
    std::uint64_t value = 0;         // of the fence, or
    ID3D11Query* end = nullptr;      // without one
  };
  HANDLE target = nullptr;
  std::uint32_t width = 0, height = 0;
  std::array<Slot, 4> slots{};
  int next = 0;
  int first = 0;  // the number of slots[0]: others after each change of size
  std::unique_ptr<gpu::Program> flip;
  std::unique_ptr<gpu::Texture> flipped;

  ID3D11DeviceContext4* signals = nullptr;
  ID3D11Fence* fence = nullptr;
  std::uint64_t value = 0;
  std::mutex mutex;
  std::condition_variable wake;
  std::deque<Drawing> drawings;  // with a fence: the thread's
  std::atomic<bool> stopping{false};
  HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::thread waiter;

  void destroySlots() {
    // Whoever still shows one has a reference of its own.
    for (auto& slot : slots) {
      if (slot.handle) CloseHandle(slot.handle);
      releaseCom(slot.texture);
      slot = {};
    }
  }

  void forget(Drawing& drawing) {
    releaseCom(drawing.end);
    DuplicateHandle(target, reinterpret_cast<HANDLE>(drawing.frame.handle), nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
  }

  void run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    const HANDLE drawn = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const HANDLE either[] = {drawn, stop};
    std::unique_lock lock(mutex);
    while (drawn) {
      wake.wait(lock, [this] { return stopping || !drawings.empty(); });
      if (stopping) break;
      Drawing drawing = std::move(drawings.front());
      drawings.pop_front();
      lock.unlock();
      if (fence->GetCompletedValue() < drawing.value && SUCCEEDED(fence->SetEventOnCompletion(drawing.value, drawn)))
        WaitForMultipleObjects(2, either, FALSE, INFINITE);
      if (stopping) forget(drawing);
      else drawing.announce(drawing.frame);
      lock.lock();
    }
    if (drawn) CloseHandle(drawn);
  }
};

SharedMonitor::SharedMonitor(gpu::Device& device, unsigned long targetProcess) : device_(device), impl_(std::make_unique<Impl>()) {
  Impl& d = *impl_;
  d.target = OpenProcess(PROCESS_DUP_HANDLE, FALSE, targetProcess);
  if (!d.target) throw std::runtime_error("Cannot open the monitor's target process " + std::to_string(targetProcess) + ".");
  d.flip = device_.createProgram(gpu::kFullscreenVertexShader, kFlipFragment, gpu::Filter::Nearest);
  ID3D11Device5* fences = nullptr;
  if (SUCCEEDED(static_cast<ID3D11Device*>(device_.nativeDevice())->QueryInterface(__uuidof(ID3D11Device5), reinterpret_cast<void**>(&fences))) &&
      SUCCEEDED(static_cast<ID3D11DeviceContext*>(device_.nativeContext())->QueryInterface(__uuidof(ID3D11DeviceContext4), reinterpret_cast<void**>(&d.signals))) &&
      FAILED(fences->CreateFence(0, D3D11_FENCE_FLAG_NONE, __uuidof(ID3D11Fence), reinterpret_cast<void**>(&d.fence))))
    d.fence = nullptr;
  releaseCom(fences);
  if (d.fence) d.waiter = std::thread([&d] { d.run(); });
}

SharedMonitor::~SharedMonitor() {
  Impl& d = *impl_;
  {
    std::lock_guard lock(d.mutex);
    d.stopping = true;
  }
  d.wake.notify_all();
  SetEvent(d.stop);  // not after the picture: whoever closes a monitor holds up the frames
  if (d.waiter.joinable()) d.waiter.join();
  for (auto& drawing : d.drawings) d.forget(drawing);
  d.destroySlots();
  releaseCom(d.fence);
  releaseCom(d.signals);
  CloseHandle(d.stop);
  CloseHandle(d.target);
}

void SharedMonitor::release(int slot) {
  Impl& d = *impl_;
  if (slot >= d.first && slot < d.first + static_cast<int>(d.slots.size())) d.slots[static_cast<std::size_t>(slot - d.first)].held = false;
}

void SharedMonitor::pump() {
  Impl& d = *impl_;
  if (d.fence) return;
  auto* context = static_cast<ID3D11DeviceContext*>(device_.nativeContext());
  while (!d.drawings.empty() && context->GetData(d.drawings.front().end, nullptr, 0, 0) != S_FALSE) {
    Impl::Drawing drawing = std::move(d.drawings.front());
    d.drawings.pop_front();
    releaseCom(drawing.end);
    drawing.announce(drawing.frame);
  }
}

bool SharedMonitor::publish(const gpu::Texture& frame, Announce announce) {
  Impl& d = *impl_;
  auto* device = static_cast<ID3D11Device*>(device_.nativeDevice());
  auto* context = static_cast<ID3D11DeviceContext*>(device_.nativeContext());
  if (frame.width() != d.width || frame.height() != d.height) {
    d.destroySlots();
    d.first += static_cast<int>(d.slots.size());
    d.width = d.height = 0;
    for (auto& slot : d.slots) {
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = frame.width();
      desc.Height = frame.height();
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &slot.texture))) throw std::runtime_error("Cannot create a shared monitor texture.");
      IDXGIResource1* resource = nullptr;
      if (FAILED(slot.texture->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource)))) throw std::runtime_error("Shared monitor texture has no DXGI resource.");
      const HRESULT shared = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &slot.handle);
      resource->Release();
      if (FAILED(shared)) throw std::runtime_error("Cannot create a shared handle for the monitor texture.");
    }
    d.flipped = device_.createTexture(frame.width(), frame.height());
    d.width = frame.width();
    d.height = frame.height();
  }

  const int count = static_cast<int>(d.slots.size());
  int chosen = -1;
  for (int i = 0; i < count && chosen < 0; ++i)
    if (const int candidate = (d.next + i) % count; !d.slots[static_cast<std::size_t>(candidate)].held) chosen = candidate;
  if (chosen < 0) return false;
  auto& slot = d.slots[static_cast<std::size_t>(chosen)];

  device_.draw(*d.flip, *d.flipped, {}, {{"uImage", &frame}});
  context->CopyResource(slot.texture, static_cast<ID3D11Texture2D*>(device_.nativeTexture(*d.flipped)));
  HANDLE duplicate = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), slot.handle, d.target, &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) throw std::runtime_error("Cannot duplicate the monitor handle into the target process.");
  Impl::Drawing drawing{{d.first + chosen, reinterpret_cast<std::uint64_t>(duplicate), d.width, d.height}, std::move(announce)};
  bool marked = false;
  if (d.fence) {
    drawing.value = ++d.value;
    marked = SUCCEEDED(d.signals->Signal(d.fence, drawing.value));
  } else {
    const D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT, 0};
    marked = SUCCEEDED(device->CreateQuery(&desc, &drawing.end));
    if (marked) context->End(drawing.end);
  }
  if (!marked) {
    d.forget(drawing);
    throw std::runtime_error("The graphics card does not say when a monitor frame is drawn.");
  }
  context->Flush();
  d.next = (chosen + 1) % count;
  slot.held = true;
  {
    std::lock_guard lock(d.mutex);
    d.drawings.push_back(std::move(drawing));
  }
  d.wake.notify_one();
  return true;
}

MonitorFrame SharedMonitor::publishNow(const gpu::Texture& frame) {
  // Shared: the monitor may announce it after this has given up.
  const auto drawn = std::make_shared<std::promise<MonitorFrame>>();
  std::future<MonitorFrame> result = drawn->get_future();
  if (!publish(frame, [drawn](const MonitorFrame& published) { drawn->set_value(published); })) throw std::runtime_error("Every monitor slot is still held by the UI.");
  for (int i = 0; i < 5000; ++i) {
    pump();
    if (result.wait_for(std::chrono::milliseconds(1)) == std::future_status::ready) return result.get();
  }
  throw std::runtime_error("The monitor frame was not drawn in time.");
}

}  // namespace prism::output
