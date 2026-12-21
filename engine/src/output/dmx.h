// DMX output and input helpers (docs/cpp-port-plan.md, milestone 1F): a port
// of reference/dmx.js. Lumiverses and fixtures are normalized from JSON in the same
// shape; the sampler turns composition pixels into 512-channel universes with
// the same box filter, ordering, white/amber extraction and gamma tables.
// tests/dmx.test.mjs runs against this through native/spec.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "protocol/json.h"

namespace prism::output {

json::Value dmxConstants();
json::Value normalizeDmxConfig(const json::Value& input);
int fixtureFootprint(const json::Value& fixture);
// Universe -> target host ("" = the sender default), in first-use order.
std::vector<std::pair<int, std::string>> dmxUniverseRoutes(const json::Value& config);
std::vector<std::pair<std::string, std::string>> findChannelOverlaps(const json::Value& config);
// The composition-pixel box covering every active fixture; width/height <= 0
// leave that side unclamped.
std::optional<std::array<int, 4>> fixtureSampleRect(const json::Value& config, int width, int height);

struct DmxRegion {
  double x = 0, y = 0, width = 0, height = 0;
};

class DmxSampler {
 public:
  struct Stats {
    std::uint64_t builds = 0, plans = 0, frames = 0;
  };
  // pixels: RGBA bytes of a width x height frame covering `region` of the
  // composition (default: the composition at 1:1); flipY for bottom-row-first
  // frames. `configChanged` is false when the caller passes the same config as
  // last time (the JavaScript sampler compares object identity). Returns the
  // universes in creation order. Throws std::invalid_argument/out_of_range
  // (RangeError) or std::domain_error (TypeError) like the original.
  const std::vector<std::pair<int, std::array<std::uint8_t, 512>>>& sample(const std::uint8_t* pixels, std::size_t length, int width, int height, const json::Value& config,
                                                                          bool configChanged, bool flipY = true, const std::optional<DmxRegion>& region = std::nullopt);
  const Stats& stats() const { return stats_; }
  void clear();

 private:
  struct Geometry {
    int cells = 0;
    std::vector<std::int32_t> order, offsets, indices;
    std::vector<double> inverse;
  };
  struct Frame {
    int width = 0, height = 0;
    bool flipY = true;
    double rx = 0, ry = 0, rw = 0, rh = 0;
    bool operator==(const Frame&) const = default;
  };
  struct Item {
    const Geometry* geo = nullptr;
    std::vector<int> comps;
    int start = 0;
    std::vector<std::size_t> buffers;  // indices into outputs_
    std::array<std::uint8_t, 256> lut{};
    int dimmer = 0;
    std::string whiteMode;
    bool needsW = false, needsA = false;
  };
  void buildPlan(const json::Value& config);
  void write(const Item& item, const std::uint8_t* pixels);
  std::map<std::string, std::pair<std::string, Geometry>> geometry_;  // fixture id -> (signature, geometry)
  std::vector<std::pair<int, std::array<std::uint8_t, 512>>> outputs_;
  std::vector<Item> plan_;
  std::optional<Frame> frame_;
  bool planned_ = false;
  Stats stats_;
};

// DMX Shortcuts input. Channel is 1-based; returns nothing when out of range.
std::optional<double> dmxInputToValue(const std::uint8_t* data, std::size_t length, double channel, bool fine, bool invert, double offset);
std::optional<int> dmxValueToIndex(double byte, double count);
std::optional<int> artnetPortAddress(double net, double subnet, double universe);

}  // namespace prism::output
