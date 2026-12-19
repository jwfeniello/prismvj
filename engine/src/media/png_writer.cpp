#include "media/png_writer.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#endif

namespace prism::media {

namespace {
std::filesystem::path fromUtf8(const std::string& text) { return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size())); }

// The portable writer: filter 0 rows in stored deflate blocks.
std::uint32_t crc32(const std::uint8_t* data, std::size_t size, std::uint32_t crc = 0) {
  static const auto table = [] {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t n = 0; n < 256; ++n) { std::uint32_t c = n; for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[n] = c; }
    return t;
  }();
  crc = ~crc;
  for (std::size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
  return ~crc;
}
void be32(std::vector<std::uint8_t>& out, std::uint32_t v) { for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<std::uint8_t>(v >> s)); }
void chunk(std::vector<std::uint8_t>& out, const char* type, const std::vector<std::uint8_t>& data) {
  be32(out, static_cast<std::uint32_t>(data.size()));
  const std::size_t start = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());
  be32(out, crc32(out.data() + start, out.size() - start));
}
std::vector<std::uint8_t> storedPng(std::uint32_t width, std::uint32_t height, const std::vector<std::uint8_t>& rgba) {
  std::vector<std::uint8_t> raw;
  raw.reserve((static_cast<std::size_t>(width) * 4 + 1) * height);
  for (std::uint32_t y = 0; y < height; ++y) {
    raw.push_back(0);
    raw.insert(raw.end(), rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * width * 4), rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y + 1) * width * 4));
  }
  std::vector<std::uint8_t> z{0x78, 0x01};
  std::uint32_t a = 1, b = 0;
  for (std::uint8_t byte : raw) { a = (a + byte) % 65521; b = (b + a) % 65521; }
  for (std::size_t at = 0; at < raw.size() || at == 0; at += 65535) {
    const std::size_t size = std::min<std::size_t>(65535, raw.size() - at);
    const bool last = at + size >= raw.size();
    z.push_back(last ? 1 : 0);
    z.push_back(static_cast<std::uint8_t>(size)); z.push_back(static_cast<std::uint8_t>(size >> 8));
    z.push_back(static_cast<std::uint8_t>(~size)); z.push_back(static_cast<std::uint8_t>(~size >> 8));
    z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(at), raw.begin() + static_cast<std::ptrdiff_t>(at + size));
    if (last) break;
  }
  be32(z, (b << 16) | a);
  std::vector<std::uint8_t> out{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
  std::vector<std::uint8_t> header;
  be32(header, width); be32(header, height);
  header.insert(header.end(), {8, 6, 0, 0, 0});
  chunk(out, "IHDR", header);
  chunk(out, "IDAT", z);
  chunk(out, "IEND", {});
  return out;
}

#ifdef _WIN32
template <typename T>
struct Com {
  T* p = nullptr;
  ~Com() { if (p) p->Release(); }
  T** operator&() { return &p; }
  T* operator->() const { return p; }
};
std::vector<std::uint8_t> wicPng(std::uint32_t width, std::uint32_t height, const std::vector<std::uint8_t>& rgba) {
  const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  struct Uninit { bool on; ~Uninit() { if (on) CoUninitialize(); } } guard{SUCCEEDED(init)};
  Com<IWICImagingFactory> factory;
  Com<IStream> stream;
  Com<IWICBitmapEncoder> encoder;
  Com<IWICBitmapFrameEncode> frame;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
      FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || FAILED(encoder->Initialize(stream.p, WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(width, height)))
    throw std::runtime_error("PNG encoding is unavailable.");
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppRGBA;
  if (FAILED(frame->SetPixelFormat(&format))) throw std::runtime_error("PNG encoding is unavailable.");
  std::vector<std::uint8_t> pixels = rgba;
  if (format != GUID_WICPixelFormat32bppRGBA) {
    if (format != GUID_WICPixelFormat32bppBGRA) throw std::runtime_error("PNG encoding is unavailable.");
    for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) std::swap(pixels[i], pixels[i + 2]);
  }
  if (FAILED(frame->WritePixels(height, width * 4, static_cast<UINT>(pixels.size()), pixels.data())) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
    throw std::runtime_error("PNG encoding failed.");
  HGLOBAL memory = nullptr;
  GetHGlobalFromStream(stream.p, &memory);
  STATSTG stat{};
  stream->Stat(&stat, STATFLAG_NONAME);
  const auto size = static_cast<std::size_t>(stat.cbSize.QuadPart);
  const auto* bytes = static_cast<const std::uint8_t*>(GlobalLock(memory));
  std::vector<std::uint8_t> out(bytes, bytes + size);
  GlobalUnlock(memory);
  return out;
}
#endif
}  // namespace

std::vector<std::uint8_t> encodePng(std::uint32_t width, std::uint32_t height, const std::vector<std::uint8_t>& rgba) {
  if (!width || !height || rgba.size() < static_cast<std::size_t>(width) * height * 4) throw std::runtime_error("Invalid PNG image size.");
#ifdef _WIN32
  return wicPng(width, height, rgba);
#else
  return storedPng(width, height, rgba);
#endif
}

void writeFileAtomic(const std::string& path, const std::vector<std::uint8_t>& bytes) {
  const std::filesystem::path target = fromUtf8(path);
  std::random_device random;
  std::filesystem::path temporary = target;
  temporary += ".tmp-" + std::to_string(random());
  {
#ifdef _WIN32
    FILE* file = _wfopen(temporary.c_str(), L"wb");
#else
    FILE* file = std::fopen(temporary.c_str(), "wb");
#endif
    if (!file) throw std::runtime_error("Cannot write " + path + ".");
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    if (std::fclose(file) != 0 || !ok) { std::error_code ignored; std::filesystem::remove(temporary, ignored); throw std::runtime_error("Cannot write " + path + "."); }
  }
  std::error_code error;
  std::filesystem::rename(temporary, target, error);
  if (error) { std::error_code ignored; std::filesystem::remove(temporary, ignored); throw std::runtime_error("Cannot write " + path + ": " + error.message()); }
}

}  // namespace prism::media
