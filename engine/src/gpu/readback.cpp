#include "gpu/readback.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace prism::gpu {

using Microsoft::WRL::ComPtr;

struct Readback::Impl {
  struct Slot {
    ComPtr<ID3D11Texture2D> staging;
    std::uint32_t width = 0, height = 0;
    double time = 0;
    std::int64_t index = 0;
    D3D11_MAPPED_SUBRESOURCE mapped{};
  };
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  Device& owner;
  std::deque<Slot> waiting;  // oldest first
  // Mapped and handed over, oldest first: the worker has read the first
  // `read` of them, counted under the mutex. Only the render thread changes
  // the list; a deque keeps its other elements in place.
  std::deque<Slot> reading;
  Use use;
  std::mutex mutex;
  std::condition_variable wake, done;
  std::deque<Slot*> queue;
  std::size_t read = 0;
  bool stop = false;
  std::thread worker;
  std::vector<Slot> free;
  std::size_t slots;
  explicit Impl(Device& device_, std::size_t count) : owner(device_), slots(count) {
    device = static_cast<ID3D11Device*>(device_.nativeDevice());
    context = static_cast<ID3D11DeviceContext*>(device_.nativeContext());
    if (!device || !context) throw std::runtime_error("Reading back needs a Direct3D 11 device.");
  }
  void fit(Slot& slot, std::uint32_t width, std::uint32_t height) {
    if (slot.staging && slot.width == width && slot.height == height) return;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    slot.staging.Reset();
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &slot.staging))) throw std::runtime_error("Could not create a readback texture.");
    slot.width = width;
    slot.height = height;
  }
  // The oldest one, mapped, or false while it is on its way.
  bool arrived(bool wait) {
    Slot& slot = waiting.front();
    const HRESULT result = context->Map(slot.staging.Get(), 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &slot.mapped);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) return false;
    if (FAILED(result)) throw std::runtime_error("Could not read a picture back.");
    return true;
  }
  static Picture about(const Slot& slot) {
    Picture out;
    out.width = slot.width;
    out.height = slot.height;
    out.time = slot.time;
    out.index = slot.index;
    return out;
  }
  void run() {
    std::unique_lock lock(mutex);
    for (;;) {
      wake.wait(lock, [this] { return stop || !queue.empty(); });
      if (stop) return;
      Slot* slot = queue.front();
      queue.pop_front();
      lock.unlock();
      try {
        use(static_cast<const std::uint8_t*>(slot->mapped.pData), slot->mapped.RowPitch, about(*slot));
      } catch (const std::exception&) {
        // Out of memory: this picture is lost, the next may not be.
      }
      lock.lock();
      ++read;
      done.notify_all();
    }
  }
  // Gives the slots back that have been read.
  void reclaim(std::size_t count) {
    for (; count; --count) {
      context->Unmap(reading.front().staging.Get(), 0);
      free.push_back(std::move(reading.front()));
      reading.pop_front();
    }
  }
};

std::vector<std::uint8_t> Readback::Picture::packed(const std::uint8_t* rows, std::size_t pitch, std::uint32_t width, std::uint32_t height, std::vector<std::uint8_t> buffer) {
  const std::size_t row = static_cast<std::size_t>(width) * 4;
  buffer.resize(row * height);
  for (std::uint32_t y = 0; y < height; ++y) std::memcpy(buffer.data() + y * row, rows + y * pitch, row);
  return buffer;
}

Readback::Readback(Device& device, std::size_t slots, Use use) : impl_(std::make_unique<Impl>(device, slots)) {
  if (!use) return;
  impl_->use = std::move(use);
  impl_->worker = std::thread([impl = impl_.get()] { impl->run(); });
}

Readback::~Readback() {
  Impl& d = *impl_;
  if (!d.worker.joinable()) return;
  {
    std::lock_guard lock(d.mutex);
    d.stop = true;
  }
  d.wake.notify_all();
  d.worker.join();
  d.reclaim(d.reading.size());
}

void Readback::reserve(std::uint32_t width, std::uint32_t height) {
  Impl& d = *impl_;
  while (d.waiting.size() + d.free.size() < d.slots) { Impl::Slot slot; d.fit(slot, width, height); d.free.push_back(std::move(slot)); }
}
bool Readback::empty() const { return impl_->waiting.empty() && impl_->reading.empty(); }

bool Readback::push(const Texture& texture, double time, std::int64_t index) {
  Impl& d = *impl_;
  if (d.waiting.size() + d.reading.size() >= d.slots) return false;
  Impl::Slot slot;
  if (!d.free.empty()) { slot = std::move(d.free.back()); d.free.pop_back(); }
  d.fit(slot, texture.width(), texture.height());
  slot.time = time;
  slot.index = index;
  d.context->CopyResource(slot.staging.Get(), static_cast<ID3D11Resource*>(d.owner.nativeTexture(texture)));
  d.context->Flush();  // on its way now, not with the next frame
  d.waiting.push_back(std::move(slot));
  return true;
}

void Readback::pump(Wait wait) {
  Impl& d = *impl_;
  if (!d.worker.joinable()) return;
  const auto room = [&] { return wait == Wait::None || (wait == Wait::OneSlot ? d.waiting.size() + d.reading.size() < d.slots : empty()); };
  const auto reclaim = [&](bool block) {
    std::unique_lock lock(d.mutex);
    if (block) d.done.wait(lock, [&] { return d.read > 0; });
    const std::size_t count = std::exchange(d.read, 0);
    lock.unlock();
    d.reclaim(count);
  };
  reclaim(false);
  do {
    while (!d.waiting.empty() && d.arrived(false)) {
      d.reading.push_back(std::move(d.waiting.front()));
      d.waiting.pop_front();
      {
        std::lock_guard lock(d.mutex);
        d.queue.push_back(&d.reading.back());
      }
      d.wake.notify_one();
    }
    if (room()) return;
    if (!d.reading.empty()) reclaim(true);
    else std::this_thread::sleep_for(std::chrono::microseconds(200));  // on its way from the GPU
  } while (!room());
}

std::optional<Readback::Picture> Readback::pop() {
  Impl& d = *impl_;
  if (d.worker.joinable() || d.waiting.empty() || !d.arrived(false)) return std::nullopt;
  Impl::Slot& slot = d.waiting.front();
  Picture out = Impl::about(slot);
  out.pixels = Picture::packed(static_cast<const std::uint8_t*>(slot.mapped.pData), slot.mapped.RowPitch, slot.width, slot.height);
  d.context->Unmap(slot.staging.Get(), 0);
  d.free.push_back(std::move(slot));
  d.waiting.pop_front();
  return out;
}

}  // namespace prism::gpu
