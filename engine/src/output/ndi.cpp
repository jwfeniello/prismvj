#include "output/ndi.h"

#include <stdexcept>

#define NOMINMAX
#include <windows.h>

#include "Processing.NDI.Lib.h"

namespace prism::output {

namespace {
struct Runtime {
  std::mutex lock;
  bool tried = false;
  const NDIlib_v6* lib = nullptr;
  std::string error;
  NDIlib_find_instance_t finder = nullptr;
};
Runtime& runtime() {
  static Runtime instance;
  return instance;
}

std::string environment(const char* name) {
  char value[MAX_PATH * 2] = {};
  const DWORD length = GetEnvironmentVariableA(name, value, sizeof value);
  return length && length < sizeof value ? std::string(value, length) : std::string();
}
}  // namespace

// PRISM_NDI_LIBRARY, then the folders the NDI 6 and NDI 5 installers
// register, then the DLL search path.
const void* loadNdi(std::string* error) {
  Runtime& ndi = runtime();
  std::lock_guard guard(ndi.lock);
  if (!ndi.tried) {
    ndi.tried = true;
    ndi.error = "The NDI runtime is not installed (it is free, from ndi.video).";
    std::vector<std::string> candidates;
    if (auto path = environment("PRISM_NDI_LIBRARY"); !path.empty()) candidates.push_back(path);
    for (const char* folder : {NDILIB_REDIST_FOLDER, "NDI_RUNTIME_DIR_V5"})
      if (auto directory = environment(folder); !directory.empty()) candidates.push_back(directory + "\\" NDILIB_LIBRARY_NAME);
    candidates.push_back(NDILIB_LIBRARY_NAME);
    for (const std::string& candidate : candidates) {
      const HMODULE module = LoadLibraryExA(candidate.c_str(), nullptr, candidate.find('\\') != std::string::npos ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
      if (!module) continue;
      using Loader = const NDIlib_v6* (*)();
      auto load = reinterpret_cast<Loader>(GetProcAddress(module, "NDIlib_v6_load"));
      if (!load) load = reinterpret_cast<Loader>(GetProcAddress(module, "NDIlib_v5_load"));
      const NDIlib_v6* lib = load ? load() : nullptr;
      if (!lib || !lib->initialize || !lib->initialize()) {
        ndi.error = lib ? "This CPU is not supported by NDI." : "The NDI library has no loader entry point.";
        FreeLibrary(module);
        continue;
      }
      ndi.lib = lib;
      ndi.error.clear();
      break;
    }
  }
  if (error) *error = ndi.error;
  return ndi.lib;
}

std::vector<std::pair<std::string, std::string>> ndiSources() {
  std::vector<std::pair<std::string, std::string>> out;
  const auto* lib = static_cast<const NDIlib_v6*>(loadNdi());
  if (!lib) return out;
  Runtime& ndi = runtime();
  std::lock_guard guard(ndi.lock);
  if (!ndi.finder) {
    NDIlib_find_create_t create = {};
    create.show_local_sources = true;
    ndi.finder = lib->find_create_v2(&create);
    if (!ndi.finder) return out;
  }
  std::uint32_t count = 0;
  const NDIlib_source_t* sources = lib->find_get_current_sources(ndi.finder, &count);
  for (std::uint32_t i = 0; sources && i < count; ++i) out.emplace_back(sources[i].p_ndi_name ? sources[i].p_ndi_name : "", sources[i].p_url_address ? sources[i].p_url_address : "");
  return out;
}

NdiSender::NdiSender(std::string name) : name_(std::move(name)) {
  std::string error;
  const auto* lib = static_cast<const NDIlib_v6*>(loadNdi(&error));
  if (!lib) throw std::runtime_error("NDI: " + error);
  NDIlib_send_create_t create = {};
  create.p_ndi_name = name_.c_str();
  create.clock_video = false;
  create.clock_audio = false;
  instance_ = lib->send_create(&create);
  if (!instance_) throw std::runtime_error("NDI could not create the sender " + name_ + ".");
  thread_ = std::thread([this] { run(); });
}

NdiSender::~NdiSender() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  wake_.notify_one();
  if (thread_.joinable()) thread_.join();
  if (instance_) static_cast<const NDIlib_v6*>(loadNdi())->send_destroy(static_cast<NDIlib_send_instance_t>(instance_));
}

void NdiSender::send(std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height, double fps) {
  {
    std::lock_guard lock(mutex_);
    pixels_ = std::move(pixels);
    width_ = width;
    height_ = height;
    fps_ = fps > 1 ? fps : 60;
    fresh_ = true;
  }
  wake_.notify_one();
}

void NdiSender::run() {
  const auto* lib = static_cast<const NDIlib_v6*>(loadNdi());
  std::vector<std::uint8_t> mine, flipped;
  while (true) {
    std::uint32_t width, height;
    double fps;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [this] { return stop_ || fresh_; });
      if (stop_) return;
      std::swap(mine, pixels_);
      width = width_;
      height = height_;
      fps = fps_;
      fresh_ = false;
    }
    const std::size_t row = static_cast<std::size_t>(width) * 4;
    if (!row || mine.size() < row * height) continue;
    flipped.resize(row * height);
    for (std::uint32_t y = 0; y < height; ++y) std::copy_n(mine.data() + row * (height - 1 - y), row, flipped.data() + row * y);
    NDIlib_video_frame_v2_t frame = {};
    frame.xres = static_cast<int>(width);
    frame.yres = static_cast<int>(height);
    frame.FourCC = NDIlib_FourCC_video_type_RGBX;
    frame.frame_rate_N = static_cast<int>(fps * 1000 + 0.5);
    frame.frame_rate_D = 1000;
    frame.frame_format_type = NDIlib_frame_format_type_progressive;
    frame.timecode = NDIlib_send_timecode_synthesize;
    frame.p_data = flipped.data();
    frame.line_stride_in_bytes = static_cast<int>(row);
    // Returns when the frame may be reused.
    lib->send_send_video_v2(static_cast<NDIlib_send_instance_t>(instance_), &frame);
    ++sent_;
  }
}

}  // namespace prism::output
