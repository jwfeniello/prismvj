#include "output/shared_monitor.h"

#include <stdexcept>

#include <windows.h>
#include <d3d11_1.h>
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
    bool held = false;        // sent to the UI and not released yet
  };
  HANDLE target = nullptr;
  std::uint32_t width = 0, height = 0;
  std::array<Slot, 3> slots{};
  int next = 0;
  std::unique_ptr<gpu::Program> flip;
  std::unique_ptr<gpu::Texture> flipped;

  void destroySlots() {
    for (auto& slot : slots) {
      if (slot.handle) CloseHandle(slot.handle);
      releaseCom(slot.texture);
      slot = {};
    }
  }
};

SharedMonitor::SharedMonitor(gpu::Device& device, unsigned long targetProcess) : device_(device), impl_(std::make_unique<Impl>()) {
  impl_->target = OpenProcess(PROCESS_DUP_HANDLE, FALSE, targetProcess);
  if (!impl_->target) throw std::runtime_error("Cannot open the monitor's target process " + std::to_string(targetProcess) + ".");
  impl_->flip = device_.createProgram(gpu::kFullscreenVertexShader, kFlipFragment, gpu::Filter::Nearest);
}

SharedMonitor::~SharedMonitor() {
  impl_->destroySlots();
  if (impl_->target) CloseHandle(impl_->target);
}

void SharedMonitor::release(int slot) {
  if (slot >= 0 && slot < static_cast<int>(impl_->slots.size())) impl_->slots[slot].held = false;
}

MonitorFrame SharedMonitor::publish(const gpu::Texture& frame) {
  auto* device = static_cast<ID3D11Device*>(device_.nativeDevice());
  auto* context = static_cast<ID3D11DeviceContext*>(device_.nativeContext());
  if (frame.width() != impl_->width || frame.height() != impl_->height) {
    for (const auto& slot : impl_->slots) {
      if (slot.held) throw std::runtime_error("Monitor slots are still held; release them before resizing.");
    }
    impl_->destroySlots();
    impl_->width = frame.width();
    impl_->height = frame.height();
    for (auto& slot : impl_->slots) {
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = impl_->width;
      desc.Height = impl_->height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      // NT handles; no keyed mutex, as Electron expects for rgba.
      desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &slot.texture))) throw std::runtime_error("Cannot create a shared monitor texture.");
      IDXGIResource1* resource = nullptr;
      if (FAILED(slot.texture->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource)))) throw std::runtime_error("Shared monitor texture has no DXGI resource.");
      const HRESULT shared = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &slot.handle);
      resource->Release();
      if (FAILED(shared)) throw std::runtime_error("Cannot create a shared handle for the monitor texture.");
    }
    impl_->flipped = device_.createTexture(impl_->width, impl_->height);
  }

  int chosen = -1;
  for (std::size_t i = 0; i < impl_->slots.size(); ++i) {
    const int candidate = (impl_->next + static_cast<int>(i)) % static_cast<int>(impl_->slots.size());
    if (!impl_->slots[candidate].held) { chosen = candidate; break; }
  }
  if (chosen < 0) throw std::runtime_error("Every monitor slot is still held by the UI.");
  impl_->next = (chosen + 1) % static_cast<int>(impl_->slots.size());
  auto& slot = impl_->slots[chosen];

  device_.draw(*impl_->flip, *impl_->flipped, {}, {{"uImage", &frame}});
  context->CopyResource(slot.texture, static_cast<ID3D11Texture2D*>(device_.nativeTexture(*impl_->flipped)));
  // The importer reads on another device; the copy must be submitted first.
  context->Flush();

  HANDLE duplicate = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), slot.handle, impl_->target, &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
    throw std::runtime_error("Cannot duplicate the monitor handle into the target process.");
  }
  slot.held = true;
  return {chosen, reinterpret_cast<std::uint64_t>(duplicate), impl_->width, impl_->height};
}

}  // namespace prism::output
