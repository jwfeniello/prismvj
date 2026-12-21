// Advanced Output screens on the GPU (docs/cpp-port-plan.md, milestone 1F): a
// port of OutputMapper in reference/output/mapper.js. Every enabled slice of a screen
// is drawn from its source texture with corner-pin/warp geometry, slice
// masks, soft edges and colour correction (front-most slice first in the
// list), then the screen pass applies screen colour correction, black level,
// output masks and opacity. Screen delay keeps a small GPU ring of source
// frames. The test card and the identify/FPS/info overlays are drawn with
// media::Canvas2D (Direct2D/DirectWrite), so their text differs from the
// browser's rasteriser in detail.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "gpu/device.h"
#include "output/geometry.h"
#include "protocol/json.h"

namespace prism::output {

class OutputMapper {
 public:
  explicit OutputMapper(gpu::Device& device, int subdivisions = 8);
  ~OutputMapper();

  // Source flags as in the JavaScript mapper: 1 = rows bottom-up (readPixels
  // order, which every engine render target uses), 2 = straight alpha.
  void setSource(const std::string& id, const gpu::Texture* texture, int flags);
  void removeSource(const std::string& id);
  void clearSources();

  struct Options {
    double time = 0;  // seconds; also the screen-delay clock
    bool testCard = false, identify = false, showFPS = false, showInfo = false;
    std::string label, identifyColor;  // identify text (default: the screen name) and colour ("#rrggbb")
    std::string renderer = "Direct3D 11";
    double fps = 0;
  };
  // Renders `screen` (an Advanced Output screen object) into a texture of the
  // screen's device size. Returns the number of slices drawn.
  int render(const json::Value& screen, const Options& options);
  const gpu::Texture* output() const { return output_.get(); }

  struct Stats {
    std::uint64_t slices = 0, uploads = 0, allocations = 0, copies = 0;
  };
  const Stats& stats() const { return stats_; }
  std::size_t ringTextures() const;
  // Source id -> ring { width, height, slots } for sources with a delay ring.
  json::Value rings() const;
  std::vector<std::string> takeErrors();

 private:
  struct Slot {
    std::unique_ptr<gpu::Texture> texture;
    double time = 0;
  };
  struct Ring {
    std::uint32_t width = 0, height = 0;
    std::vector<Slot> slots;
    double newest = -1e300;
  };
  struct Source {
    const gpu::Texture* texture = nullptr;
    int flags = 0;
    const gpu::Texture* view = nullptr;
    std::uint64_t frame = 0, changed = 0;  // changed: setSource() generation
    std::uint64_t seen = ~0ull;            // the generation the ring last copied
    std::unique_ptr<Ring> ring;
  };
  struct Entry {
    std::string signature, clipKey;
    std::unique_ptr<gpu::Mesh> mesh;
    bool valid = false;
    Mesh geometry;
    std::string maskKey;
    std::unique_ptr<gpu::Texture> mask;
    std::uint64_t used = 0;
  };
  Source* source(const std::string& id, double delayMs, double time);
  const gpu::Texture* delayed(Source& source, double delayMs, double time, bool fresh);
  Entry& entry(const json::Value& slice, std::uint32_t width, std::uint32_t height);
  const gpu::Texture* sliceMask(Entry& entry, const json::Value& slice);
  const gpu::Texture* screenMask(const json::Value& screen, std::uint32_t width, std::uint32_t height);
  const gpu::Texture* testCard(const json::Value& screen, std::uint32_t width, std::uint32_t height);
  const gpu::Texture* overlay(const json::Value& screen, const Options& options, std::uint32_t width, std::uint32_t height);
  std::unique_ptr<gpu::Texture> card_, overlay_;
  std::string cardKey_, overlayKey_;
  double overlayTime_ = -1e300;
  void report(const std::string& key);

  gpu::Device& device_;
  int subdivisions_;
  std::unique_ptr<gpu::Program> over_, additive_, screen_;
  std::unique_ptr<gpu::Texture> white_, scene_, output_, screenMask_;
  std::string screenMaskKey_;
  std::map<std::string, Source> sources_;
  std::map<std::string, Entry> entries_;
  std::uint64_t frame_ = 0, generation_ = 0;
  double frameTime_ = 1.0 / 60, lastTime_ = -1;
  bool hasLastTime_ = false;
  Stats stats_;
  std::set<std::string> reported_;
  std::vector<std::string> errors_;
};

}  // namespace prism::output
