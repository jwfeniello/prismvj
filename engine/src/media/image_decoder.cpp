#include "media/image_decoder.h"

#include "protocol/base64.h"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#endif

namespace prism::media {

#ifdef _WIN32
namespace {
template <typename T>
struct Com {
  T* p = nullptr;
  ~Com() { if (p) p->Release(); }
  T** operator&() { return &p; }
  T* operator->() const { return p; }
};

std::wstring widen(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (size <= 0) throw DecodeError("The image path is not valid UTF-8.");
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}
}  // namespace

namespace {
Image convert(IWICImagingFactory* factory, IWICBitmapDecoder* decoder) {
  (void)factory;
  Com<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) throw DecodeError("The image has no frames.");
  Com<IWICBitmapSource> converted;
  if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame.p, &converted))) throw DecodeError("Cannot convert the image to RGBA.");
  UINT width = 0, height = 0;
  converted->GetSize(&width, &height);
  if (!width || !height || width > 16384 || height > 16384) throw DecodeError("Images must be 1 to 16384 pixels per side.");
  Image image;
  image.width = width;
  image.height = height;
  image.rgba.resize(static_cast<std::size_t>(width) * height * 4);
  if (FAILED(converted->CopyPixels(nullptr, width * 4, static_cast<UINT>(image.rgba.size()), image.rgba.data()))) throw DecodeError("Cannot read the image pixels.");
  for (std::size_t i = 3; i < image.rgba.size(); i += 4) if (image.rgba[i] < 255) { image.hasAlpha = true; break; }
  return image;
}
}  // namespace

Image decodeImageBytes(const std::uint8_t* data, std::size_t size) {
  const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  struct Uninit { bool on; ~Uninit() { if (on) CoUninitialize(); } } guard{SUCCEEDED(init)};
  if (!size || size > 0x7fffffff) throw DecodeError("The image data is empty or too large.");
  Com<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) throw DecodeError("WIC is not available.");
  Com<IWICStream> stream;
  if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size)))) throw DecodeError("Cannot read the image data.");
  Com<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromStream(stream.p, nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) throw DecodeError("Cannot decode the image data.");
  return convert(factory.p, decoder.p);
}

Image decodeImage(const std::string& path) {
  // COM may already be initialised on this thread in another mode; either is fine.
  const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool uninitialize = SUCCEEDED(init);
  struct Uninit { bool on; ~Uninit() { if (on) CoUninitialize(); } } guard{uninitialize};

  Com<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) throw DecodeError("WIC is not available.");
  Com<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromFilename(widen(path).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) {
    throw DecodeError("Cannot open or decode " + path + ".");
  }
  Com<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) throw DecodeError("The image has no frames.");
  Com<IWICBitmapSource> converted;
  // 32bppRGBA is straight (not premultiplied) alpha, as browsers hand images to WebGL.
  if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame.p, &converted))) throw DecodeError("Cannot convert the image to RGBA.");
  UINT width = 0, height = 0;
  converted->GetSize(&width, &height);
  if (!width || !height || width > 16384 || height > 16384) throw DecodeError("Images must be 1 to 16384 pixels per side.");
  Image image;
  image.width = width;
  image.height = height;
  image.rgba.resize(static_cast<std::size_t>(width) * height * 4);
  if (FAILED(converted->CopyPixels(nullptr, width * 4, static_cast<UINT>(image.rgba.size()), image.rgba.data()))) throw DecodeError("Cannot read the image pixels.");
  for (std::size_t i = 3; i < image.rgba.size(); i += 4) if (image.rgba[i] < 255) { image.hasAlpha = true; break; }
  return image;
}
#else
Image decodeImage(const std::string& path) {
  throw DecodeError("Image decoding is not available on this platform yet (" + path + ").");
}
Image decodeImageBytes(const std::uint8_t*, std::size_t) {
  throw DecodeError("Image decoding is not available on this platform yet.");
}
#endif

Image decodeDataUrl(const std::string& url) {
  const std::size_t comma = url.find(',');
  if (url.rfind("data:image/", 0) != 0 || comma == std::string::npos || url.substr(0, comma).find(";base64") == std::string::npos) {
    throw DecodeError("Only base64 data:image URLs are supported.");
  }
  std::vector<std::uint8_t> bytes;
  try {
    bytes = protocol::base64Decode(std::string_view(url).substr(comma + 1));
  } catch (const std::exception& problem) {
    throw DecodeError(std::string("Bad image data: ") + problem.what());
  }
  return decodeImageBytes(bytes.data(), bytes.size());
}

}  // namespace prism::media
