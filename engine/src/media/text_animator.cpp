#include "media/text_animator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#endif

namespace prism::media {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int kPaletteSteps = 32;

// Font choices in TEXT_FONTS order: the first installed family wins, as the
// CSS family lists in reference/fx/text-animator.js would resolve them.
const std::array<std::vector<const wchar_t*>, 5> kFamilies = {{
    {L"Segoe UI", L"Helvetica Neue", L"Arial"},
    {L"Georgia", L"Times New Roman"},
    {L"Consolas", L"Courier New"},
    {L"Arial Narrow", L"Roboto Condensed", L"Arial"},
    {L"Impact", L"Haettenschweiler", L"Arial Black"},
}};

double fract(double value) { return value - std::floor(value); }

// curveValue() from text-animator.js.
double curveValue(int curve, double u) {
  if (curve == 1) return 1 - std::abs(2 * fract(u) - 1);
  if (curve == 2) return fract(u);
  if (curve == 3) return fract(u) < 0.5 ? 0 : 1;
  if (curve == 4) return std::abs(std::sin(kPi * u));
  if (curve == 5) { const double t = 1 - std::abs(2 * fract(u) - 1); return t * t * (3 - 2 * t); }
  return 0.5 - 0.5 * std::cos(2 * kPi * u);
}

// shuffled() from text-animator.js: a fixed xorshift permutation per count.
std::vector<int> shuffled(int count) {
  std::vector<int> order(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) order[static_cast<std::size_t>(i)] = i;
  std::uint32_t seed = static_cast<std::uint32_t>(static_cast<std::uint64_t>(count) * 2654435761ull);
  if (!seed) seed = 1;
  for (int i = count - 1; i > 0; --i) {
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    const int j = static_cast<int>(seed % static_cast<std::uint32_t>(i + 1));
    std::swap(order[static_cast<std::size_t>(i)], order[static_cast<std::size_t>(j)]);
  }
  return order;
}

// /\s/ in JavaScript.
bool isSpace(char32_t c) {
  return c == 0x20 || (c >= 0x09 && c <= 0x0d) || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 ||
         c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}

std::vector<char32_t> codePoints(const std::string& text) {
  std::vector<char32_t> out;
  for (std::size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    char32_t cp = c;
    std::size_t length = 1;
    if (c >= 0xf0 && i + 3 < text.size()) { cp = ((c & 0x07) << 18) | ((text[i + 1] & 0x3f) << 12) | ((text[i + 2] & 0x3f) << 6) | (text[i + 3] & 0x3f); length = 4; }
    else if (c >= 0xe0 && i + 2 < text.size()) { cp = ((c & 0x0f) << 12) | ((text[i + 1] & 0x3f) << 6) | (text[i + 2] & 0x3f); length = 3; }
    else if (c >= 0xc0 && i + 1 < text.size()) { cp = ((c & 0x1f) << 6) | (text[i + 1] & 0x3f); length = 2; }
    out.push_back(cp);
    i += length;
  }
  return out;
}

std::wstring utf16(const std::vector<char32_t>& points, std::size_t from = 0, std::size_t to = std::string::npos) {
  std::wstring out;
  to = std::min(to, points.size());
  for (std::size_t i = from; i < to; ++i) {
    const char32_t cp = points[i];
    if (cp >= 0x10000) { out += static_cast<wchar_t>(0xd800 + ((cp - 0x10000) >> 10)); out += static_cast<wchar_t>(0xdc00 + ((cp - 0x10000) & 0x3ff)); }
    else out += static_cast<wchar_t>(cp);
  }
  return out;
}

struct Values {
  std::string text = "PrismVJ";
  int font = 0, style = 1, alignment = 1, curve = 0, order = 0, range = 0;
  std::array<double, 4> color{1, 1, 1, 1}, animColor{1, 0.416, 0.22, 1};
  double size = 0.18, x = 0.5, y = 0.5, spacingX = 0, spacingY = 1.2, speed = 0.5, delay = 0.08;
  double animScale = 0, animRotation = 0, animX = 0, animY = 0.5, animOpacity = 0, animColorAmount = 0;
  bool animate = false;
};

struct Layout {
  std::string text;
  int font = -1, style = -1;
  double fontPx = 0, spacingX = 0;
  std::vector<std::wstring> chars, lineTexts;
  std::vector<double> x, w, lineWidth, wordCenter;
  std::vector<int> line, word;
  int words = 0;
  double blockWidth = 0, ascent = 0, descent = 0;
  std::array<std::vector<int>, 4> random;
};
}  // namespace

#ifdef _WIN32
template <typename T>
struct Com {
  T* p = nullptr;
  Com() = default;
  Com(const Com&) = delete;
  ~Com() { if (p) p->Release(); }
  T** operator&() { if (p) { p->Release(); p = nullptr; } return &p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};
#endif

struct TextAnimator::Impl {
  const core::SourceDefinition& definition;
  Values v;
  Layout layout;
  std::uint64_t layoutCount = 0;
  std::vector<std::uint8_t> pixels;
  std::uint32_t width = 0, height = 0;
#ifdef _WIN32
  // Declared first, so COM is shut down after every interface below is released.
  struct ComScope {
    bool on = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ~ComScope() { if (on) CoUninitialize(); }
  } com;
  Com<IDWriteFactory> dwrite;
  Com<ID2D1Factory> d2d;
  Com<IWICImagingFactory> wic;
  Com<IWICBitmap> bitmap;
  Com<ID2D1RenderTarget> target;
  Com<IDWriteTextFormat> format;
  std::wstring familyName;
  std::map<std::wstring, double> widths;  // measureText cache for the current format

  explicit Impl(const core::SourceDefinition& entry) : definition(entry) {
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwrite)))) throw std::runtime_error("DirectWrite is unavailable.");
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d))) throw std::runtime_error("Direct2D is unavailable.");
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) throw std::runtime_error("WIC is unavailable.");
  }

  std::wstring family(int index) {
    Com<IDWriteFontCollection> fonts;
    dwrite->GetSystemFontCollection(&fonts, FALSE);
    for (const wchar_t* name : kFamilies[static_cast<std::size_t>(std::clamp(index, 0, 4))]) {
      UINT32 at = 0;
      BOOL exists = FALSE;
      if (fonts && SUCCEEDED(fonts->FindFamilyName(name, &at, &exists)) && exists) return name;
    }
    return L"Arial";
  }

  void setFormat(int font, int style, double px) {
    familyName = family(font);
    const DWRITE_FONT_WEIGHT weight = style % 2 == 1 ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    const DWRITE_FONT_STYLE slant = style >= 2 ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    if (FAILED(dwrite->CreateTextFormat(familyName.c_str(), nullptr, weight, slant, DWRITE_FONT_STRETCH_NORMAL, static_cast<FLOAT>(px), L"en-us", &format))) {
      throw std::runtime_error("Cannot create the text format.");
    }
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    widths.clear();
  }

  // ctx.measureText(text).width: the advance width, trailing spaces included.
  double measure(const std::wstring& text) {
    if (text.empty()) return 0;
    if (const auto found = widths.find(text); found != widths.end()) return found->second;
    Com<IDWriteTextLayout> line;
    if (FAILED(dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format.p, 1e6f, 1e6f, &line))) return 0;
    DWRITE_TEXT_METRICS metrics{};
    line->GetMetrics(&metrics);
    widths[text] = metrics.widthIncludingTrailingWhitespace;
    return metrics.widthIncludingTrailingWhitespace;
  }

  // The font's ascent and descent in pixels (fontBoundingBoxAscent/Descent).
  std::pair<double, double> verticalMetrics(int style, double px) {
    Com<IDWriteFontCollection> fonts;
    dwrite->GetSystemFontCollection(&fonts, FALSE);
    UINT32 at = 0;
    BOOL exists = FALSE;
    if (!fonts || FAILED(fonts->FindFamilyName(familyName.c_str(), &at, &exists)) || !exists) return {px * 0.8, px * 0.2};
    Com<IDWriteFontFamily> family;
    Com<IDWriteFont> font;
    if (FAILED(fonts->GetFontFamily(at, &family)) ||
        FAILED(family->GetFirstMatchingFont(style % 2 == 1 ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                            style >= 2 ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, &font))) {
      return {px * 0.8, px * 0.2};
    }
    DWRITE_FONT_METRICS metrics{};
    font->GetMetrics(&metrics);
    return {px * metrics.ascent / metrics.designUnitsPerEm, px * metrics.descent / metrics.designUnitsPerEm};
  }

  void ensureTarget(std::uint32_t w, std::uint32_t h) {
    if (target && w == width && h == height) return;
    width = w;
    height = h;
    if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) throw std::runtime_error("Cannot create the text bitmap.");
    const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    if (FAILED(d2d->CreateWicBitmapRenderTarget(bitmap.p, properties, &target))) throw std::runtime_error("Cannot create the text render target.");
    // A transparent canvas draws greyscale-antialiased text.
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  }

  void fillText(const std::wstring& text, double x, double baseline, const std::array<double, 4>& color, double alpha) {
    Com<IDWriteTextLayout> line;
    if (FAILED(dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format.p, 1e6f, 1e6f, &line))) return;
    DWRITE_LINE_METRICS metrics{};
    UINT32 count = 0;
    line->GetLineMetrics(&metrics, 1, &count);
    Com<ID2D1SolidColorBrush> brush;
    target->CreateSolidColorBrush(D2D1::ColorF(static_cast<FLOAT>(color[0]), static_cast<FLOAT>(color[1]), static_cast<FLOAT>(color[2]), static_cast<FLOAT>(color[3])), &brush);
    if (!brush) return;
    brush->SetOpacity(static_cast<FLOAT>(alpha));
    target->DrawTextLayout(D2D1::Point2F(static_cast<FLOAT>(x), static_cast<FLOAT>(baseline - metrics.baseline)), line.p, brush.p, D2D1_DRAW_TEXT_OPTIONS_NONE);
  }
#else
  explicit Impl(const core::SourceDefinition& entry) : definition(entry) {}
#endif

  void read(const json::Value* params) {
    auto find = [&](const char* key) -> const json::Value* { return params && params->isObject() ? params->find(key) : nullptr; };
    v = Values{};
    for (const core::Param& param : definition.params) {
      const json::Value* value = find(param.key.c_str());
      if (param.type == "text") {
        std::string text = value && value->isString() ? value->asString() : (param.defaultValue.isString() ? param.defaultValue.asString() : "");
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i) {
          if (text[i] == '\r') { out += '\n'; if (i + 1 < text.size() && text[i + 1] == '\n') ++i; }
          else out += text[i];
        }
        // slice(0, maxLength): 4000 UTF-16 units; code points are close enough here.
        const auto points = codePoints(out);
        if (points.size() > 4000) { std::string cut; for (std::size_t i = 0, n = 0; i < out.size() && n < 4000; ++n) { std::size_t l = 1; const unsigned char c = static_cast<unsigned char>(out[i]); if (c >= 0xf0) l = 4; else if (c >= 0xe0) l = 3; else if (c >= 0xc0) l = 2; cut += out.substr(i, l); i += l; } out = cut; }
        v.text = out;
        continue;
      }
      const std::vector<double> u = core::paramUniform(param, value);
      if (u.empty()) continue;
      const std::string& k = param.key;
      if (param.type == "color") {
        std::array<double, 4> rgba{u[0], u[1], u[2], u[3]};
        if (k == "color") v.color = rgba; else if (k == "animColor") v.animColor = rgba;
        continue;
      }
      const double n = u[0];
      if (k == "font") v.font = static_cast<int>(n);
      else if (k == "style") v.style = static_cast<int>(n);
      else if (k == "alignment") v.alignment = static_cast<int>(n);
      else if (k == "curve") v.curve = static_cast<int>(n);
      else if (k == "order") v.order = static_cast<int>(n);
      else if (k == "range") v.range = static_cast<int>(n);
      else if (k == "size") v.size = n;
      else if (k == "x") v.x = n;
      else if (k == "y") v.y = n;
      else if (k == "spacingX") v.spacingX = n;
      else if (k == "spacingY") v.spacingY = n;
      else if (k == "animate") v.animate = n != 0;
      else if (k == "speed") v.speed = n;
      else if (k == "delay") v.delay = n;
      else if (k == "animScale") v.animScale = n;
      else if (k == "animRotation") v.animRotation = n;
      else if (k == "animX") v.animX = n;
      else if (k == "animY") v.animY = n;
      else if (k == "animOpacity") v.animOpacity = n;
      else if (k == "animColorAmount") v.animColorAmount = n;
    }
  }

  // _layoutFor(): rebuilt only when text, font, style, size or tracking change.
  void layoutFor(double fontPx) {
#ifdef _WIN32
    Layout& L = layout;
    if (L.text == v.text && L.font == v.font && L.style == v.style && L.fontPx == fontPx && L.spacingX == v.spacingX && format) return;
    setFormat(v.font, v.style, fontPx);
    const double tracking = v.spacingX * fontPx;
    L = Layout{};
    L.text = v.text; L.font = v.font; L.style = v.style; L.fontPx = fontPx; L.spacingX = v.spacingX;
    std::vector<std::string> lines{""};
    for (const char c : v.text) { if (c == '\n') lines.emplace_back(); else lines.back() += c; }
    std::vector<double> wordLeft, wordRight;
    int word = -1;
    for (std::size_t k = 0; k < lines.size(); ++k) {
      const auto glyphs = codePoints(lines[k]);
      L.lineTexts.push_back(utf16(glyphs));
      bool inWord = false;
      for (std::size_t i = 0; i < glyphs.size(); ++i) {
        const double x = (i ? measure(utf16(glyphs, 0, i)) : 0) + static_cast<double>(i) * tracking;
        if (isSpace(glyphs[i])) { inWord = false; continue; }
        const std::wstring ch = utf16(glyphs, i, i + 1);
        const double w = measure(ch);
        if (!inWord) { ++word; inWord = true; wordLeft.push_back(x); wordRight.push_back(x + w); }
        else wordRight[static_cast<std::size_t>(word)] = x + w;
        L.chars.push_back(ch); L.x.push_back(x); L.w.push_back(w); L.line.push_back(static_cast<int>(k)); L.word.push_back(word);
      }
      L.lineWidth.push_back(glyphs.empty() ? 0 : measure(L.lineTexts.back()) + static_cast<double>(glyphs.size() - 1) * tracking);
    }
    L.words = word + 1;
    L.blockWidth = 0;
    for (const double width : L.lineWidth) L.blockWidth = std::max(L.blockWidth, width);
    for (std::size_t i = 0; i < wordLeft.size(); ++i) L.wordCenter.push_back((wordLeft[i] + wordRight[i]) / 2);
    const auto [ascent, descent] = verticalMetrics(v.style, fontPx);
    L.ascent = ascent;
    L.descent = descent;
    ++layoutCount;
#else
    (void)fontPx;
#endif
  }

  const std::vector<std::uint8_t>& render(const json::Value* params, double time, std::uint32_t w, std::uint32_t h) {
#ifdef _WIN32
    w = std::max<std::uint32_t>(1, w);
    h = std::max<std::uint32_t>(1, h);
    ensureTarget(w, h);
    read(params);
    const double fontPx = std::max(1.0, std::round(v.size * h * 100) / 100);
    layoutFor(fontPx);
    const Layout& L = layout;
    target->BeginDraw();
    target->SetTransform(D2D1::Matrix3x2F::Identity());
    target->Clear(D2D1::ColorF(0, 0, 0, 0));
    if (!L.chars.empty()) {
      const double lineHeight = fontPx * v.spacingY;
      const double blockHeight = static_cast<double>(L.lineTexts.size() - 1) * lineHeight + L.ascent + L.descent;
      const double top = v.y * h - blockHeight / 2;
      const double anchorX = v.x * w;
      const double align = v.alignment * 0.5;
      const double midOffset = (L.ascent - L.descent) / 2;
      if (!v.animate) {
        if (v.spacingX == 0) {
          for (std::size_t k = 0; k < L.lineTexts.size(); ++k) {
            if (!L.lineTexts[k].empty()) fillText(L.lineTexts[k], anchorX - L.lineWidth[k] * align, top + L.ascent + static_cast<double>(k) * lineHeight, v.color, 1);
          }
        } else {
          for (std::size_t g = 0; g < L.chars.size(); ++g) {
            const auto k = static_cast<std::size_t>(L.line[g]);
            fillText(L.chars[g], anchorX - L.lineWidth[k] * align + L.x[g], top + L.ascent + static_cast<double>(k) * lineHeight, v.color, 1);
          }
        }
      } else {
        const int range = v.range;
        const int groups = range == 0 ? static_cast<int>(L.chars.size()) : range == 1 ? L.words : range == 2 ? static_cast<int>(L.lineTexts.size()) : 1;
        const std::vector<int>* random = nullptr;
        if (v.order == 2) {
          auto& cached = layout.random[static_cast<std::size_t>(std::clamp(range, 0, 3))];
          if (cached.empty()) cached = shuffled(groups);
          random = &cached;
        }
        const double rotation = v.animRotation * kPi / 180;
        const double allX = anchorX + L.blockWidth * (0.5 - align), allY = top + blockHeight / 2;
        for (std::size_t g = 0; g < L.chars.size(); ++g) {
          const auto k = static_cast<std::size_t>(L.line[g]);
          const double left = anchorX - L.lineWidth[k] * align, baseline = top + L.ascent + static_cast<double>(k) * lineHeight;
          const int group = range == 0 ? static_cast<int>(g) : range == 1 ? L.word[g] : range == 2 ? static_cast<int>(k) : 0;
          double px = allX, py = allY;
          if (range == 0) { px = left + L.x[g] + L.w[g] / 2; py = baseline - midOffset; }
          else if (range == 1) { px = left + L.wordCenter[static_cast<std::size_t>(group)]; py = baseline - midOffset; }
          else if (range == 2) { px = left + L.lineWidth[k] / 2; py = baseline - midOffset; }
          const int index = random ? (*random)[static_cast<std::size_t>(group)] : v.order == 1 ? groups - 1 - group : group;
          const double c = curveValue(v.curve, (time - v.delay * index) * v.speed);
          const double alpha = std::min(1.0, std::max(0.0, 1 - v.animOpacity * c));
          const double scale = std::max(0.0, 1 + v.animScale * c);
          if (alpha <= 0 || scale <= 0) continue;
          const double cosv = std::cos(rotation * c) * scale, sinv = std::sin(rotation * c) * scale;
          const double tx = px + v.animX * c * fontPx, ty = py - v.animY * c * fontPx;
          // ctx.setTransform(a, b, c, d, e, f) is Matrix3x2F(_11=a, _12=b, _21=c, _22=d, _31=e, _32=f).
          target->SetTransform(D2D1::Matrix3x2F(static_cast<FLOAT>(cosv), static_cast<FLOAT>(sinv), static_cast<FLOAT>(-sinv), static_cast<FLOAT>(cosv),
                                                static_cast<FLOAT>(tx - (cosv * px - sinv * py)), static_cast<FLOAT>(ty - (sinv * px + cosv * py))));
          std::array<double, 4> color = v.color;
          if (v.animColorAmount > 0) {
            // _palette(): 33 steps from colour to animColor, alpha to 3 decimals.
            const double t = std::round(c * v.animColorAmount * kPaletteSteps) / kPaletteSteps;
            for (int ch = 0; ch < 3; ++ch) color[static_cast<std::size_t>(ch)] = std::round((v.color[static_cast<std::size_t>(ch)] + (v.animColor[static_cast<std::size_t>(ch)] - v.color[static_cast<std::size_t>(ch)]) * t) * 255) / 255;
            color[3] = std::round((v.color[3] + (v.animColor[3] - v.color[3]) * t) * 1000) / 1000;
          }
          fillText(L.chars[g], left + L.x[g], baseline, color, alpha);
        }
      }
    }
    if (FAILED(target->EndDraw())) throw std::runtime_error("Text drawing failed.");
    // Premultiplied BGRA to straight RGBA, as a canvas hands its pixels to WebGL.
    pixels.assign(static_cast<std::size_t>(w) * h * 4, 0);
    WICRect rect{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
    std::vector<std::uint8_t> bgra(pixels.size());
    bitmap->CopyPixels(&rect, w * 4, static_cast<UINT>(bgra.size()), bgra.data());
    for (std::size_t i = 0; i < bgra.size(); i += 4) {
      const std::uint8_t a = bgra[i + 3];
      if (!a) continue;
      for (int ch = 0; ch < 3; ++ch) pixels[i + static_cast<std::size_t>(ch)] = static_cast<std::uint8_t>(std::min(255, (bgra[i + 2 - static_cast<std::size_t>(ch)] * 255 + a / 2) / a));
      pixels[i + 3] = a;
    }
    return pixels;
#else
    (void)params; (void)time; (void)w; (void)h;
    throw std::runtime_error("The Text Animator needs FreeType and HarfBuzz on this platform (not built yet).");
#endif
  }
};

TextAnimator::TextAnimator(const core::SourceDefinition& definition) : impl_(std::make_unique<Impl>(definition)) {}
TextAnimator::~TextAnimator() = default;
const std::vector<std::uint8_t>& TextAnimator::render(const json::Value* params, double time, std::uint32_t width, std::uint32_t height) {
  return impl_->render(params, time, width, height);
}
std::uint64_t TextAnimator::layoutCount() const { return impl_->layoutCount; }

}  // namespace prism::media
