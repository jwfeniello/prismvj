// Monitor frames through shared textures (docs/engine-protocol.md, "Monitor
// frames"): a ring of three D3D11 textures created with shared NT handles.
// Each frame is flipped to the top-row-first order Chromium expects, copied
// into a free slot, and the slot's handle is duplicated into the process that
// imports it with Electron's sharedTexture API.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "gpu/device.h"

namespace prism::output {

struct MonitorFrame {
  int slot = -1;
  std::uint64_t handle = 0;  // NT handle valid in the target process
  std::uint32_t width = 0, height = 0;
};

class SharedMonitor {
 public:
  // `targetProcess`: the pid that receives the handles (Electron main).
  SharedMonitor(gpu::Device& device, unsigned long targetProcess);
  ~SharedMonitor();
  SharedMonitor(const SharedMonitor&) = delete;
  SharedMonitor& operator=(const SharedMonitor&) = delete;

  // Copies `frame` into a free slot and returns the handle for the target
  // process. Throws if every slot is still held (not released) by the UI.
  MonitorFrame publish(const gpu::Texture& frame);
  // The UI's allReferencesReleased for `slot`: the engine may rewrite it.
  void release(int slot);

 private:
  struct Impl;
  gpu::Device& device_;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::output
