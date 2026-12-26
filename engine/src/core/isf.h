// ISF host (docs/cpp-port-plan.md, milestone 1C): a port of
// reference/fx/isf-runtime.js. Each definition is one program (PASSINDEX selects the
// pass); each instance (an effect, a clip's source, a transition) owns its
// pass buffers, double-buffered so a persistent buffer reads its previous
// frame while it is rewritten. ISF expects straight alpha: inputs are
// unpremultiplied on the way in and the result premultiplied on the way out.
//
// FLOAT pass targets are half-float textures; bundled and imported images
// come from the definition's data: URLs.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "gpu/device.h"
#include "media/image_decoder.h"
#include "protocol/json.h"

namespace prism::core {

struct IsfSources {
  const gpu::Texture* input = nullptr;
  const gpu::Texture* start = nullptr;
  const gpu::Texture* end = nullptr;
  const gpu::Texture* below = nullptr;
};

class IsfRuntime {
 public:
  // `compile`: a program by key, or null with the reason in `error`, or null
  // while a worker compiles it. `decode`: the same for a data: URL's image.
  // Neither may hold up the frame loop: a long shader takes 100 ms and more.
  using Compile = std::function<gpu::Program*(const std::string& key, const std::string& vertex, const std::string& fragment, std::string& error)>;
  using Decode = std::function<std::shared_ptr<const media::Image>(const std::string& url, std::string& error)>;
  IsfRuntime(gpu::Device& device, std::function<void(const std::string&)> report, Compile compile, Decode decode);
  ~IsfRuntime();

  // `entry` is a catalog entry of kind "isf" ({ id, params, isf: { program,
  // passes, uniforms, images } }). Returns the premultiplied output (owned by
  // the instance) or null if the program does not compile, or has not yet.
  const gpu::Texture* run(const std::string& key, const json::Value& entry, const IsfSources& sources, const json::Value* params,
                          double progress, double time, std::uint32_t width, std::uint32_t height);

  // Once per engine frame: drops instances unused for 120 frames.
  void beginFrame();

  // This frame's waveform and spectrum bytes for audio and audioFFT inputs
  // (empty: silence). Until the engine has audio (1E) only tests set them.
  void setAudio(std::vector<std::uint8_t> wave, std::vector<std::uint8_t> fft);

 private:
  struct Buffer { std::unique_ptr<gpu::Texture> front, back; bool wide = false; };
  struct Instance {
    std::string definitionId;
    std::uint64_t frame = 0, used = 0;
    bool hasLastTime = false;
    double lastTime = 0;
    std::map<std::string, Buffer> buffers;
    std::map<std::string, std::unique_ptr<gpu::Texture>> copies;
  };

  gpu::Texture& sized(Instance& instance, const std::string& key, std::uint32_t width, std::uint32_t height);
  const gpu::Texture* straight(Instance& instance, const char* key, const gpu::Texture* input, std::uint32_t width, std::uint32_t height);
  const gpu::Texture* audioTexture(const std::string& role, std::uint32_t count);
  // _asset(): a bundled or imported image from a data: URL, straight alpha,
  // uploaded flipped; null (transparent) if it cannot be decoded.
  const gpu::Texture* asset(const std::string& url);
  std::map<std::string, std::unique_ptr<gpu::Texture>> assets_;
  std::map<std::string, bool> badAssets_;

  gpu::Device& device_;
  std::function<void(const std::string&)> report_;
  Compile compile_;
  Decode decode_;
  std::unique_ptr<gpu::Program> unpremultiply_, premultiply_;
  std::map<std::string, bool> failed_;
  std::map<std::string, Instance> instances_;
  struct AudioTexture { std::unique_ptr<gpu::Texture> texture; std::uint64_t frame = ~0ull; };
  std::map<std::string, AudioTexture> audio_;
  std::vector<std::uint8_t> wave_, fft_;
  std::uint64_t frame_ = 0;
};

}  // namespace prism::core
