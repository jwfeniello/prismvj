// Monitor frames through shared textures (docs/engine-protocol.md, "Monitor
// frames"): a ring of D3D11 textures created with shared NT handles. Each
// frame is flipped to top row first and copied into a free slot. When the
// graphics card has done that, and not before, the slot's handle goes to the
// process that shows it: that one reads on a device of its own, which knows
// nothing of what this one still has to draw, and would show the picture the
// slot held before.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "gpu/device.h"

namespace prism::output {

struct MonitorFrame {
  int slot = -1;
  std::uint64_t handle = 0;  // NT handle valid in the target process
  std::uint32_t width = 0, height = 0;
};

class SharedMonitor {
 public:
  // On a thread of the monitor, or in pump().
  using Announce = std::function<void(const MonitorFrame&)>;

  // `targetProcess`: the pid that receives the handles.
  SharedMonitor(gpu::Device& device, unsigned long targetProcess);
  ~SharedMonitor();
  SharedMonitor(const SharedMonitor&) = delete;
  SharedMonitor& operator=(const SharedMonitor&) = delete;

  // Copies `frame` into a free slot; `announce` runs once it is drawn. False
  // when every slot is still held (not released) by the interface.
  bool publish(const gpu::Texture& frame, Announce announce);
  // publish(), and waits. Throws when every slot is held.
  MonitorFrame publishNow(const gpu::Texture& frame);
  // Announces what is drawn, on cards without fences. Once a frame.
  void pump();
  // The interface shows `slot` no longer: it may be drawn into again. Slots
  // of an earlier size are ignored.
  void release(int slot);

 private:
  struct Impl;
  gpu::Device& device_;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::output
