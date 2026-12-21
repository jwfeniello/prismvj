// The few CanvasRenderingContext2D calls the output test card and overlays
// use (reference/output/mapper.js drawTestCard/drawOverlay), on Direct2D and
// DirectWrite. Pixels come out premultiplied RGBA, top row first, like a canvas
// uploaded with UNPACK_PREMULTIPLY_ALPHA. Other platforms get a canvas that
// draws nothing until a portable rasteriser arrives.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace prism::media {

using Rgba = std::array<double, 4>;  // 0..1, straight alpha
// "#rrggbb" or "rgba(r,g,b,a)" / "rgb(r,g,b)" as canvas fill styles take them.
Rgba parseColor(const std::string& text);

class Canvas2D {
 public:
  Canvas2D(std::uint32_t width, std::uint32_t height);
  ~Canvas2D();
  Canvas2D(const Canvas2D&) = delete;
  Canvas2D& operator=(const Canvas2D&) = delete;
  std::uint32_t width() const { return width_; }
  std::uint32_t height() const { return height_; }

  void fillRect(double x, double y, double w, double h, const Rgba& color, double alpha = 1);
  void strokeRect(double x, double y, double w, double h, const Rgba& color, double lineWidth);
  // A polyline (closed or open) or separate segments (pairs of points).
  void strokePath(const std::vector<std::array<double, 2>>& points, bool closed, const Rgba& color, double lineWidth);
  void strokeSegments(const std::vector<std::array<double, 4>>& segments, const Rgba& color, double lineWidth);
  void strokeCircle(double cx, double cy, double radius, const Rgba& color, double lineWidth);
  enum class Align { Left, Center };
  enum class Baseline { Top, Middle };
  // `weight`: 400 normal, 600 semibold, 700 bold. Text is UTF-8.
  void fillText(const std::string& text, double x, double y, double size, int weight, Align align, Baseline baseline, const Rgba& color);
  double measureText(const std::string& text, double size, int weight);
  std::vector<std::uint8_t> pixels();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::uint32_t width_, height_;
};

}  // namespace prism::media
