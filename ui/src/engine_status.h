// The engine's status block (docs/engine-protocol.md), read once per UI
// frame: level meters and the subscribed audio spectra.
#pragma once

#include <QString>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "logic/animation.h"
#include "platform/shared_memory.h"
#include "status/status_layout.h"

namespace prism::ui {

struct Levels {
  struct Meter { float peak[2] = {0, 0}, rms[2] = {0, 0}; };
  std::uint64_t frame = 0;
  double time = 0;  // of that frame, on the shared clock
  double fps = 0, cpuMs = 0, gpuMs = 0;  // of the engine's last frame
  std::uint32_t missed = 0;              // frames that came too late, since it started
  std::map<std::string, Meter> meters;  // "" is the master, else a layer id
  logic::Spectra spectra;               // by "<source>|<id>"
  struct Timecode { bool locked = false; double seconds = 0, fps = 25; QString label; };
  std::optional<Timecode> timecode;     // while a timecode input is on
};

class EngineStatus {
 public:
  bool open(const QString& name, QString* error);
  void close() { memory_ = {}; }
  // Nothing when closed, or while the engine keeps rewriting the block.
  std::optional<Levels> read();
  // The numbers in a copied block; nothing when they do not fit it.
  static std::optional<Levels> parse(const std::uint8_t* block);

 private:
  platform::SharedMemory memory_;
  std::vector<std::uint8_t> copy_;
};

}  // namespace prism::ui
