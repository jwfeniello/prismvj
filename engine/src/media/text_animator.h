// Text Animator source (docs/cpp-port-plan.md, milestone 1C): a port of
// reference/fx/text-animator.js. The layout (per-character advances from the font,
// line widths, word centres, ascent and descent) and the animation (curve,
// order, range, scale, rotation, offset, opacity, colour) follow the JavaScript
// line by line; only the text rasteriser differs. Windows draws with
// DirectWrite and Direct2D. FreeType and HarfBuzz, as planned for other
// platforms, can take the same place behind this interface.
//
// The frame is a pure function of the parameters and time. Text pixels differ
// slightly from Chromium's canvas, so tests check layout and animation, not
// exact pixels (the plan's section 8).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/catalog.h"
#include "protocol/json.h"

namespace prism::media {

class TextAnimator {
 public:
  // `definition`: the catalog entry for "text-animator" (its params and defaults).
  explicit TextAnimator(const core::SourceDefinition& definition);
  ~TextAnimator();
  TextAnimator(const TextAnimator&) = delete;
  TextAnimator& operator=(const TextAnimator&) = delete;

  // Straight-alpha RGBA, row 0 at the top, transparent background (a canvas).
  // Throws std::runtime_error if the platform has no text rasteriser.
  const std::vector<std::uint8_t>& render(const json::Value* params, double time, std::uint32_t width, std::uint32_t height);

  // How often the layout was rebuilt (TextAnimator.layoutCount).
  std::uint64_t layoutCount() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prism::media
