#include "output/spout_sender.h"

#include <stdexcept>

#include <d3d11.h>

#include "SpoutDX.h"

namespace prism::output {

namespace {
const char* const kFlipFragment = R"(#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
void main() { frag = texture(uImage, vec2(uv.x, 1.0 - uv.y)); }
)";
}  // namespace

struct SpoutSender::Impl {
  spoutDX spout;
  std::unique_ptr<gpu::Program> flip;
  std::unique_ptr<gpu::Texture> flipped;
};

SpoutSender::SpoutSender(gpu::Device& device, std::string name) : device_(device), name_(std::move(name)), impl_(std::make_unique<Impl>()) {
  if (name_.empty() || name_.size() >= 256) throw std::runtime_error("A Spout sender name must be 1 to 255 characters.");
  if (!impl_->spout.OpenDirectX11(static_cast<ID3D11Device*>(device_.nativeDevice()))) throw std::runtime_error("Spout could not use the engine's Direct3D 11 device.");
  if (!impl_->spout.SetSenderName(name_.c_str())) throw std::runtime_error("Spout refused the sender name " + name_ + ".");
  impl_->flip = device_.createProgram(gpu::kFullscreenVertexShader, kFlipFragment, gpu::Filter::Nearest);
}

SpoutSender::~SpoutSender() {
  impl_->spout.ReleaseSender();
  impl_->spout.CloseDirectX11();
}

bool SpoutSender::send(const gpu::Texture& frame) {
  if (!impl_->flipped || impl_->flipped->width() != frame.width() || impl_->flipped->height() != frame.height()) {
    impl_->flipped = device_.createTexture(frame.width(), frame.height());
  }
  device_.draw(*impl_->flip, *impl_->flipped, {}, {{"uImage", &frame}});
  return impl_->spout.SendTexture(static_cast<ID3D11Texture2D*>(device_.nativeTexture(*impl_->flipped)));
}

}  // namespace prism::output
