#include "texture_monitor.h"

#include <rhi/qrhi.h>

#ifdef _WIN32
#include <d3d11_1.h>
#include <windows.h>
#endif

#include <memory>

namespace prism::ui {

namespace {
std::uint64_t handleOf(const json::Value* v) {
  if (!v || !v->isString()) return 0;
  return std::strtoull(v->asString().c_str(), nullptr, 16);
}
double number(const json::Value* v) { return v && v->isNumber() ? v->asNumber() : -1; }
}  // namespace

TextureMonitor::TextureMonitor(QWidget* parent) : QRhiWidget(parent) {
  setObjectName(QStringLiteral("textureMonitor"));
  setApi(QRhiWidget::Api::Direct3D11);
  setColorBufferFormat(QRhiWidget::TextureFormat::RGBA8);
}

TextureMonitor::~TextureMonitor() {
  if (pending_) drop(*pending_);
  releaseHeld();
}

void TextureMonitor::releaseHeld() {
  if (held_.wrapper) {
    held_.wrapper->destroy();
    held_.wrapper.reset();
  }
#ifdef _WIN32
  if (held_.texture) static_cast<ID3D11Texture2D*>(held_.texture)->Release();
#endif
  held_.texture = nullptr;
  if (held_.frame.handle || held_.frame.slot >= 0) drop(held_.frame);
  held_.frame = Pending{};
}

void TextureMonitor::drop(const Pending& frame) {
#ifdef _WIN32
  if (frame.handle) CloseHandle(reinterpret_cast<HANDLE>(frame.handle));
#endif
  if (release && frame.slot >= 0) release(frame.slot);
}

void TextureMonitor::present(const json::Value& frame, bool later) {
  Pending next{handleOf(frame.find("handle")), static_cast<int>(number(frame.find("slot"))),
               QSize(static_cast<int>(number(frame.find("width"))), static_cast<int>(number(frame.find("height"))))};
  if (!next.handle || next.slot < 0 || next.size.isEmpty()) return;
  // A frame not shown yet is replaced by the newer one.
  if (pending_) drop(*pending_);
  pending_ = next;
  if (!usable_) {
    drop(*pending_);
    pending_.reset();
    return;
  }
  if (fixedColorBufferSize() != next.size) setFixedColorBufferSize(next.size);
  if (!later) update();
}

void TextureMonitor::initialize(QRhiCommandBuffer*) {
  usable_ = rhi() && rhi()->backend() == QRhi::D3D11;
}

void TextureMonitor::releaseResources() { releaseHeld(); }

void TextureMonitor::render(QRhiCommandBuffer* cb) {
  if (!pending_) return;
  // The previous frame's copy has run by now (its frame ended): give it back.
  releaseHeld();
  const Pending frame = *pending_;
  pending_.reset();
  held_.frame = frame;
#ifdef _WIN32
  QRhi* rhi = this->rhi();
  const auto* native = rhi ? static_cast<const QRhiD3D11NativeHandles*>(rhi->nativeHandles()) : nullptr;
  ID3D11Device1* device = nullptr;
  ID3D11Texture2D* shared = nullptr;
  if (native && native->dev && SUCCEEDED(static_cast<ID3D11Device*>(native->dev)->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void**>(&device))) &&
      SUCCEEDED(device->OpenSharedResource1(reinterpret_cast<HANDLE>(frame.handle), __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&shared))) &&
      colorTexture() && colorTexture()->pixelSize() == frame.size) {
    std::unique_ptr<QRhiTexture> imported(rhi->newTexture(QRhiTexture::RGBA8, frame.size));
    if (imported->createFrom({reinterpret_cast<quint64>(shared), 0})) {
      QRhiResourceUpdateBatch* updates = rhi->nextResourceUpdateBatch();
      updates->copyTexture(colorTexture(), imported.get());
      cb->resourceUpdate(updates);
      size_ = frame.size;
      ++shown_;
    }
    held_.wrapper = std::move(imported);
    held_.texture = shared;  // released with the slot, after this frame ends
    shared = nullptr;
  }
  if (shared) shared->Release();
  if (device) device->Release();
#else
  (void)cb;
#endif
  emit frameShown();
}

}  // namespace prism::ui
