// Spout sender on the engine's own Direct3D 11 device: the frame goes to Spout
// as a texture, with no CPU copy (docs/cpp-port-plan.md, milestone 1F; built
// in 1A for the spike). Uses the SpoutDX sources vendored in native/video.
#pragma once

#include <memory>
#include <string>

#include "gpu/device.h"

namespace prism::output {

class SpoutSender {
 public:
  SpoutSender(gpu::Device& device, std::string name);
  ~SpoutSender();
  SpoutSender(const SpoutSender&) = delete;
  SpoutSender& operator=(const SpoutSender&) = delete;

  const std::string& name() const { return name_; }

  // Sends `frame` (WebGL row order: row 0 is the bottom). Spout receivers
  // expect the top row first, so the frame is flipped into a texture of the
  // sender's own first. Returns false if Spout refused the frame.
  bool send(const gpu::Texture& frame);

 private:
  struct Impl;
  gpu::Device& device_;
  std::string name_;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::output
