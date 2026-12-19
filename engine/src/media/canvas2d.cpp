#include "media/canvas2d.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#endif

namespace prism::media {

Rgba parseColor(const std::string& text) {
  unsigned r = 0, g = 0, b = 0;
  double a = 1;
  if (text.size() == 7 && text[0] == '#' && std::sscanf(text.c_str() + 1, "%02x%02x%02x", &r, &g, &b) == 3) return {r / 255.0, g / 255.0, b / 255.0, 1};
  if (std::sscanf(text.c_str(), "rgba(%u,%u,%u,%lf)", &r, &g, &b, &a) == 4 || std::sscanf(text.c_str(), "rgb(%u,%u,%u)", &r, &g, &b) == 3)
    return {std::min(r, 255u) / 255.0, std::min(g, 255u) / 255.0, std::min(b, 255u) / 255.0, std::clamp(a, 0.0, 1.0)};
  return {0, 0, 0, 1};
}

#ifdef _WIN32
namespace {
template <typename T>
struct Com {
  T* p = nullptr;
  ~Com() { if (p) p->Release(); }
  T** operator&() { return &p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};
std::wstring widen(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(std::max(0, size)), L'\0');
  if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}
}  // namespace

struct Canvas2D::Impl {
  struct ComScope {
    bool on = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ~ComScope() { if (on) CoUninitialize(); }
  } com;
  Com<IDWriteFactory> dwrite;
  Com<ID2D1Factory> d2d;
  Com<IWICImagingFactory> wic;
  Com<IWICBitmap> bitmap;
  Com<ID2D1RenderTarget> target;
  bool drawing = false;

  void begin() { if (!drawing) { target->BeginDraw(); drawing = true; } }
  void end() { if (drawing) { target->EndDraw(); drawing = false; } }
  Com<ID2D1SolidColorBrush> brush(const Rgba& c, double alpha) {
    Com<ID2D1SolidColorBrush> out;
    target->CreateSolidColorBrush(D2D1::ColorF(static_cast<FLOAT>(c[0]), static_cast<FLOAT>(c[1]), static_cast<FLOAT>(c[2]), static_cast<FLOAT>(c[3] * alpha)), &out);
    return out;
  }
  Com<IDWriteTextFormat> format(double size, int weight) {
    Com<IDWriteTextFormat> out;
    for (const wchar_t* family : {L"Segoe UI", L"Arial"})
      if (SUCCEEDED(dwrite->CreateTextFormat(family, nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, static_cast<FLOAT>(size), L"en-us", &out))) break;
    if (out) out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return out;
  }
};

Canvas2D::Canvas2D(std::uint32_t width, std::uint32_t height) : impl_(std::make_unique<Impl>()), width_(width), height_(height) {
  Impl& i = *impl_;
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&i.dwrite)))) throw std::runtime_error("DirectWrite is unavailable.");
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &i.d2d))) throw std::runtime_error("Direct2D is unavailable.");
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&i.wic)))) throw std::runtime_error("WIC is unavailable.");
  if (FAILED(i.wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &i.bitmap))) throw std::runtime_error("Cannot create the canvas bitmap.");
  const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
  if (FAILED(i.d2d->CreateWicBitmapRenderTarget(i.bitmap.p, properties, &i.target))) throw std::runtime_error("Cannot create the canvas render target.");
  i.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  i.begin();
  i.target->Clear(D2D1::ColorF(0, 0, 0, 0));
}

Canvas2D::~Canvas2D() { if (impl_) impl_->end(); }

void Canvas2D::fillRect(double x, double y, double w, double h, const Rgba& color, double alpha) {
  impl_->begin();
  auto b = impl_->brush(color, alpha);
  if (b) impl_->target->FillRectangle(D2D1::RectF(static_cast<FLOAT>(x), static_cast<FLOAT>(y), static_cast<FLOAT>(x + w), static_cast<FLOAT>(y + h)), b.p);
}

void Canvas2D::strokeRect(double x, double y, double w, double h, const Rgba& color, double lineWidth) {
  impl_->begin();
  auto b = impl_->brush(color, 1);
  if (b) impl_->target->DrawRectangle(D2D1::RectF(static_cast<FLOAT>(x), static_cast<FLOAT>(y), static_cast<FLOAT>(x + w), static_cast<FLOAT>(y + h)), b.p, static_cast<FLOAT>(lineWidth));
}

void Canvas2D::strokePath(const std::vector<std::array<double, 2>>& points, bool closed, const Rgba& color, double lineWidth) {
  if (points.size() < 2) return;
  impl_->begin();
  Com<ID2D1PathGeometry> path;
  Com<ID2D1GeometrySink> sink;
  if (FAILED(impl_->d2d->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
  sink->BeginFigure(D2D1::Point2F(static_cast<FLOAT>(points[0][0]), static_cast<FLOAT>(points[0][1])), D2D1_FIGURE_BEGIN_HOLLOW);
  for (std::size_t k = 1; k < points.size(); ++k) sink->AddLine(D2D1::Point2F(static_cast<FLOAT>(points[k][0]), static_cast<FLOAT>(points[k][1])));
  sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
  sink->Close();
  auto b = impl_->brush(color, 1);
  if (b) impl_->target->DrawGeometry(path.p, b.p, static_cast<FLOAT>(lineWidth));
}

void Canvas2D::strokeSegments(const std::vector<std::array<double, 4>>& segments, const Rgba& color, double lineWidth) {
  impl_->begin();
  auto b = impl_->brush(color, 1);
  if (!b) return;
  for (const auto& s : segments)
    impl_->target->DrawLine(D2D1::Point2F(static_cast<FLOAT>(s[0]), static_cast<FLOAT>(s[1])), D2D1::Point2F(static_cast<FLOAT>(s[2]), static_cast<FLOAT>(s[3])), b.p, static_cast<FLOAT>(lineWidth));
}

void Canvas2D::strokeCircle(double cx, double cy, double radius, const Rgba& color, double lineWidth) {
  impl_->begin();
  auto b = impl_->brush(color, 1);
  if (b) impl_->target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(static_cast<FLOAT>(cx), static_cast<FLOAT>(cy)), static_cast<FLOAT>(radius), static_cast<FLOAT>(radius)), b.p, static_cast<FLOAT>(lineWidth));
}

double Canvas2D::measureText(const std::string& text, double size, int weight) {
  const std::wstring wide = widen(text);
  auto format = impl_->format(size, weight);
  Com<IDWriteTextLayout> layout;
  if (!format || FAILED(impl_->dwrite->CreateTextLayout(wide.c_str(), static_cast<UINT32>(wide.size()), format.p, 1e6f, 1e6f, &layout))) return 0;
  DWRITE_TEXT_METRICS metrics{};
  layout->GetMetrics(&metrics);
  return metrics.widthIncludingTrailingWhitespace;
}

void Canvas2D::fillText(const std::string& text, double x, double y, double size, int weight, Align align, Baseline baseline, const Rgba& color) {
  const std::wstring wide = widen(text);
  auto format = impl_->format(size, weight);
  Com<IDWriteTextLayout> layout;
  if (!format || FAILED(impl_->dwrite->CreateTextLayout(wide.c_str(), static_cast<UINT32>(wide.size()), format.p, 1e6f, 1e6f, &layout))) return;
  DWRITE_TEXT_METRICS metrics{};
  layout->GetMetrics(&metrics);
  const double left = align == Align::Center ? x - metrics.widthIncludingTrailingWhitespace / 2 : x;
  const double top = baseline == Baseline::Middle ? y - metrics.height / 2 : y;
  impl_->begin();
  auto b = impl_->brush(color, 1);
  if (b) impl_->target->DrawTextLayout(D2D1::Point2F(static_cast<FLOAT>(left), static_cast<FLOAT>(top)), layout.p, b.p, D2D1_DRAW_TEXT_OPTIONS_NONE);
}

std::vector<std::uint8_t> Canvas2D::pixels() {
  impl_->end();
  std::vector<std::uint8_t> out(static_cast<std::size_t>(width_) * height_ * 4);
  impl_->bitmap->CopyPixels(nullptr, width_ * 4, static_cast<UINT>(out.size()), out.data());
  for (std::size_t i = 0; i + 3 < out.size(); i += 4) std::swap(out[i], out[i + 2]);  // BGRA -> RGBA
  return out;
}
#else
struct Canvas2D::Impl {};
Canvas2D::Canvas2D(std::uint32_t width, std::uint32_t height) : impl_(std::make_unique<Impl>()), width_(width), height_(height) {}
Canvas2D::~Canvas2D() = default;
void Canvas2D::fillRect(double, double, double, double, const Rgba&, double) {}
void Canvas2D::strokeRect(double, double, double, double, const Rgba&, double) {}
void Canvas2D::strokePath(const std::vector<std::array<double, 2>>&, bool, const Rgba&, double) {}
void Canvas2D::strokeSegments(const std::vector<std::array<double, 4>>&, const Rgba&, double) {}
void Canvas2D::strokeCircle(double, double, double, const Rgba&, double) {}
double Canvas2D::measureText(const std::string&, double, int) { return 0; }
void Canvas2D::fillText(const std::string&, double, double, double, int, Align, Baseline, const Rgba&) {}
std::vector<std::uint8_t> Canvas2D::pixels() { return std::vector<std::uint8_t>(static_cast<std::size_t>(width_) * height_ * 4, 0); }
#endif

}  // namespace prism::media
