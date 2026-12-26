// The compositor (docs/cpp-port-plan.md, milestone 1B): a port of
// LiveEngine.render() in reference/engine.js. It keeps the same targets, passes and
// order, so its output matches the WebGL engine pixel for pixel on the same
// GPU. Everything is premultiplied RGBA8, rows in WebGL order.
//
// Covered so far: catalog shader sources and effect (adjustment) clips, clip
// weight and opacity, clip RGB switches, Video Router sources with layer and
// group caches, transitions inside a layer, layer
// blend and opacity, mask layers, groups, the A/B crossfader buses, solo,
// bypass, blackout and master opacity, transforms (clip, layer, group and
// composition) and layer dimensions, and the effect chain (catalog shader
// effects with their passes and feedback, legacy effects, per-effect opacity
// and blend), ISF effects and sources (core/isf.h), image clips with their
// fit modes, clip, layer, group and composition masks, and the Text Animator
// (media/text_animator.h). Not yet: video and audio media (1D).
// A frame that needs one of those is still drawn, without that feature, and
// the gap is reported once per kind in errors().
#pragma once

#include <array>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <functional>
#include <map>
#include <optional>
#include <memory>
#include <algorithm>
#include <future>
#include <set>
#include <string>
#include <vector>

#include "core/catalog.h"
#include "core/isf.h"
#include "media/live_input.h"
#include "media/frame_prefetch.h"
#include "media/gif.h"
#include "media/image_sequence.h"
#include "media/hap.h"
#include "media/text_animator.h"
#include "gpu/device.h"
#include "protocol/json.h"

namespace prism::media { class FfmpegVideo; }
namespace prism::audio { class Mixer; class AudioTrack; struct EffectUpdate; }

namespace prism::core {

struct Voice {
  const json::Value* layer = nullptr;
  const json::Value* clip = nullptr;
  std::string clipId, voiceId;
  double time = 0, weight = 1, rate = 0, direction = 1, position = 0;
  bool hasRate = false, hasTime = false, playing = true;
  bool transitioning = false, incoming = false;
  double transitionProgress = 0;
  std::string transitionMode;
};

// Stored audio effects ([{ id, type, enabled, params }]) with their parameters
// normalized against the catalog, for the mixer. Unknown types are dropped.
std::vector<audio::EffectUpdate> audioEffectUpdates(const Catalog& catalog, const json::Value* list);

class Compositor {
 public:
  // asyncCompile: catalog effect and source programs compile on worker
  // threads; until one is ready its effect passes the input through and its
  // source draws nothing, as the WebGL engine does (KHR_parallel_shader_compile).
  Compositor(gpu::Device& device, const Catalog& catalog, bool asyncCompile = false);
  ~Compositor();

  // Replaces the project (serializeProject output). Throws std::runtime_error
  // on a project the compositor cannot read.
  void load(json::Value project);
  bool loaded() const { return loaded_.isObject(); }
  const json::Value& project() const { return loaded_; }

  // Renders one frame for `voices` (transport.frame voices) at shared-clock
  // time `now`. `beat` < 0 means now * bpm / 60.
  // `params` (transport.frame "params": { path: value }) override project
  // values for this frame only; paths that name nothing are reported.
  void render(const json::Value& voices, double now, double beat = -1, const json::Value* params = nullptr);

  // The output as the opaque output canvas shows it, and the composition
  // before master opacity (LiveEngine.readPixels with { transparent }).
  const gpu::Texture* output() const { return output_.get(); }
  const gpu::Texture* finished() const { return finished_; }
  // The cached output of a layer or group (routers, Advanced Output
  // layer:/group: sources), or null.
  const gpu::Texture* cached(const std::string& id) const { const auto found = cache_.find(id); return found != cache_.end() ? found->second.get() : nullptr; }

  // Unimplemented features met since the last call, one entry per kind.
  std::vector<std::string> takeErrors();

  // Still images for image clips and masks, decoded once per key and path
  // (media.prepare / mask.prepare, or on first use). Returns null after a
  // failure, which is reported once.
  struct MediaImage {
    std::string path;
    std::unique_ptr<gpu::Texture> texture;  // straight alpha, row 0 at the bottom (UNPACK_FLIP_Y)
    std::uint32_t width = 0, height = 0;
    bool hasAlpha = false, failed = false;
    std::string error;
  };
  const MediaImage* image(const std::string& key, const std::string& path);
  // media.prepare for a still: its size, or null while it is being read (live
  // rendering reads files on other threads). Throws when it cannot be read.
  json::Value prepareImage(const std::string& key, const std::string& path);
  // Files are read, probed and decoded away from the render thread: a large
  // still or a slow drive must not stop the frames. Null until it is there;
  // ask again. Test rendering reads them on the spot.
 private:
  struct Opening { std::shared_future<std::shared_ptr<void>> result; std::uint64_t asked = 0; };
  std::map<std::string, Opening> openings_;  // by kind, key and path
  template <class T, class Load> std::shared_ptr<T> opened(const std::string& name, Load load);
  bool opening(const std::string& name) const { return openings_.count(name) > 0; }
  // Closes what was read but not asked for again for 10 s: its clip was
  // replaced or left meanwhile. A movie would keep its file and threads.
  void forgetOpenings();
  // Masks the project names, read before their clips first play.
  std::vector<std::pair<std::string, std::string>> coming_;
  void collectMasks();
 public:
  // _pruneMedia(): above the limit (LiveEngine's maxMedia, default 64), the
  // least recently used media that is idle (not drawn in the last frame) is
  // freed, a clip's entries together.
  void setMaxMedia(std::size_t limit) { maxMedia_ = std::clamp<std::size_t>(limit, 1, 256); }
  // Movies that FFmpeg decodes do so on the graphics card where it can.
  void setHardwareVideo(bool on) { hardwareVideo_ = on; }
  std::size_t mediaCount() const { return images_.size() + videos_.size() + gifs_.size() + sequences_.size(); }
  void removeImage(const std::string& key);
  // Animated GIFs (GifPlayback), one decoder per voice like LiveEngine's media
  // entries. prepareGif answers { nativeWidth, nativeHeight, hasAlpha, duration }.
  json::Value prepareGif(const std::string& key, const std::string& clipId, const std::string& path);

  // Blocks until every pending compile has finished (LiveEngine.flushPrograms).
  // Returns true if one became ready.
  bool flushPrograms();
  bool hasPendingPrograms();

  // Test-mode introspection (test.state): live feedback buffers and generator clocks.
  json::Value state() const;

  // The ISF host, for test.renderComponent with "isf".
  IsfRuntime& isf() { return *isf_; }
  void reportError(const std::string& key) { report(key); }

 private:
  struct Target;
  using Pair = std::pair<gpu::Texture*, gpu::Texture*>;
  struct Unit {
    const json::Value* group = nullptr;
    std::vector<const json::Value*> layers;
    char bus = 0;  // 'A', 'B' or 0
  };

  void ensureTargets(std::uint32_t width, std::uint32_t height);
  gpu::Program& program(const std::string& key, const std::string& fragment, gpu::Blend blend = gpu::Blend::None);
  // A catalog program: ready, or null while it compiles or after it failed.
  gpu::Program* catalogProgram(const std::string& key, const std::string& fragment);
  // A program compiled by the workers: null while it is, or with `error` set
  // when it does not compile. On the spot in test rendering.
  gpu::Program* pooledProgram(const std::string& key, const std::string& vertex, const std::string& fragment, std::string& error);
  struct CompileJob;
  void compileLoop();
  bool asyncCompile_ = false;
  std::mutex poolMutex_;
  std::condition_variable poolWake_, poolDone_;
  std::deque<std::shared_ptr<CompileJob>> queue_;
  std::map<std::string, std::shared_ptr<CompileJob>> jobs_;
  std::set<std::string> failedPrograms_;
  std::vector<std::thread> workers_;
  bool stopping_ = false;
  void report(const std::string& key);

  void copy(const gpu::Texture& input, gpu::Texture& target, double opacity, bool opaque = false, bool additive = false);
  void composite(const gpu::Texture& base, const gpu::Texture& top, gpu::Texture& target, const std::string& mode, double opacity, double now, bool transition = false);
  gpu::Texture* source(const json::Value& clip, double time);
  gpu::Texture* channels(const json::Value& clip, gpu::Texture* input);
  // Content and fit sizes the WebGL engine keeps on each target
  // (contentWidth/Height, fitWidth/Height); 0 means "the canvas size".
  struct Size { double contentWidth = 0, contentHeight = 0, fitWidth = 0, fitHeight = 0; };
  struct Transform {
    double scale = 1, x = 0, y = 0, anchorX = 0, anchorY = 0, anchorZ = 0, rotation = 0, rotationX = 0, rotationY = 0;
    std::optional<double> width, height;
    bool widthEnabled = false, heightEnabled = false;
  };
  Transform transformOf(const json::Value& owner, bool dimensionsOnly = false);
  bool inverseSurface(const Transform& t, double scaleX, double scaleY, std::array<double, 9>& out) const;
  gpu::Texture* transform(gpu::Texture* input, const Transform& t, const std::string& scope);
  gpu::Texture* process(gpu::Texture* input, const json::Value& owner, const char* scope, bool ignoreDimensions = false);
  void fullFrame(gpu::Texture* target);
  Size sizeOf(const gpu::Texture* texture) const;
  gpu::Texture* renderLayer(const json::Value& layer, const std::vector<Voice>& voices, double now);
  gpu::Texture* mixLayer(gpu::Texture* base, gpu::Texture* processed, gpu::Texture* next, const json::Value& layer, double now);
  gpu::Texture* renderUnit(const Unit& unit, gpu::Texture* base, Pair pair, const std::map<std::string, std::vector<Voice>>& byLayer, double now);
  gpu::Texture* renderBuses(const std::vector<Unit>& units, double now, const std::map<std::string, std::vector<Voice>>& byLayer);
  double generatorTime(const Voice& voice, double now);
  gpu::Texture* routerSource(const json::Value& clip);
  gpu::Texture* scratch(const gpu::Texture* a, const gpu::Texture* b = nullptr);
  gpu::Texture* runEffects(gpu::Texture* input, const json::Value& effects);
  gpu::Texture* runEffect(gpu::Texture* input, const json::Value& effect, const EffectDefinition& definition);
  gpu::Texture* legacyEffect(gpu::Texture* current, const json::Value& effect, int index);
  static const json::Value* effectParams(const json::Value& effect, json::Value& holder);
  bool itemVisible(const json::Value& item) const;
  void cacheOutput(const std::string& id, const gpu::Texture& input);

  gpu::Device& device_;
  const Catalog& catalog_;
  json::Value project_, loaded_;  // loaded_: as loaded; project_: this frame (params applied)
  void index();
  std::map<std::string, const json::Value*> clips_;  // by id, into project_
  std::uint32_t width_ = 0, height_ = 0;
  // Same roles as LiveEngine.targets: 0 source, 1 scratch, 2 layer, 3/4
  // composition, 6/7 group; bus targets a0 a1 b0 b1.
  std::vector<std::unique_ptr<gpu::Texture>> targets_, bus_;
  std::unique_ptr<gpu::Texture> output_;
  gpu::Texture* finished_ = nullptr;
  gpu::Texture* routerBase_ = nullptr;
  std::map<std::string, std::unique_ptr<gpu::Program>> programs_;
  std::map<const gpu::Texture*, Size> sizes_;
  std::map<std::string, MediaImage> images_;
  // Canvas sources by clip id (LiveEngine.canvasSources).
  struct CanvasSource { std::unique_ptr<media::TextAnimator> animator; std::unique_ptr<gpu::Texture> texture; std::uint64_t used = 0; };
  std::map<std::string, CanvasSource> canvasSources_;
  gpu::Texture* canvasSource(const json::Value& clip, const SourceDefinition& definition, double time);
  // GPU-codec movies (HAP, DXV) by clip id: the demuxed index, the current
  // frame's planes and the RGBA texture they convert into.
  bool hardwareVideo_ = false;
  struct Video {
    std::string path;
    std::unique_ptr<media::MediaFile> file;
    std::shared_ptr<media::FfmpegVideo> ffmpeg;  // other codecs, with PRISM_HAS_FFMPEG
    media::Movie movie;
    std::vector<std::unique_ptr<gpu::Texture>> planes;
    std::string shape;  // of the planes of a YUV movie
    std::unique_ptr<gpu::Texture> texture;
    std::int64_t presented = -1, wantIndex = 0;
    double currentTime = 0;
    bool hasAlpha = false, failed = false, paused = true;
    std::string codec, error;
    // Declared last: its worker reads through `file`, so it stops first.
    std::unique_ptr<media::FramePrefetcher> prefetch;
  };
  std::map<std::string, Video> videos_;
  const Voice* currentVoice_ = nullptr;
  gpu::Texture* videoSource(const json::Value& clip, double time, double position);
 public:
  // media.prepare for a movie: opens and demuxes it ({ width, height, frames,
  // duration, codec }); throws on files the engine cannot play yet. Null while
  // it is being opened (also prepareSequence and prepareGif).
  json::Value prepareVideo(const std::string& id, const std::string& path);
  // media.prepare for a sound: its length; decoding starts on a worker.
  json::Value prepareAudio(const std::string& path);
  void removeVideo(const std::string& id);
  // media.prepare for an image-sequence clip (a video clip with sequenceFps).
  json::Value prepareSequence(const std::string& id, const std::string& path, double fps);
 private:
  Video* openVideo(const std::string& id, const std::string& path);
  static Video loadVideo(const std::string& path, bool hardware);  // any thread; never throws
  // Ends a decoder away from the render thread: it finishes its frame first.
  void retire(std::unique_ptr<media::FramePrefetcher> prefetch, std::shared_ptr<media::FfmpegVideo> ffmpeg = {}, std::unique_ptr<media::MediaFile> file = {});
  std::vector<std::future<void>> retiring_;
  gpu::Texture* imageSource(const json::Value& clip, double time);
  // The SOURCE pass for a decoded media texture, and its fit size.
  gpu::Texture* drawMedia(const json::Value& clip, const gpu::Texture& texture, std::uint32_t width, std::uint32_t height, bool hasAlpha);
  struct Sequence {
    std::string path;
    media::ImageSequence frames;
    double fps = 0;
    std::unique_ptr<gpu::Texture> texture;
    std::uint32_t width = 0, height = 0;
    std::int64_t presented = -1, wantIndex = 0;
    bool hasAlpha = false, failed = false;
    std::string error;
    std::unique_ptr<media::FramePrefetcher> prefetch;
  };
  std::map<std::string, Sequence> sequences_;
  Sequence* openSequence(const std::string& id, const std::string& path, double fps);
  gpu::Texture* sequenceSource(const json::Value& clip, double time, double position);
  struct Gif {
    std::string path, clipId;
    std::unique_ptr<media::GifAnimation> animation;
    std::unique_ptr<gpu::Texture> texture;  // the shown frame, rows flipped like UNPACK_FLIP_Y
    std::int64_t uploaded = -1;
    bool failed = false;
    std::string error;
  };
  std::map<std::string, Gif> gifs_;
  Gif* openGif(const std::string& key, const std::string& clipId, const std::string& path);
  std::string currentVoiceKey_;
  gpu::Texture* mask(gpu::Texture* input, const json::Value& owner, const char* scope);
  // Layer and group outputs routers read (LiveEngine.layerCache).
  std::map<std::string, std::unique_ptr<gpu::Texture>> cache_;
  std::map<std::string, std::uint64_t> cacheUsed_;
  // Per-instance history for feedback effects (LiveEngine.feedback).
  std::map<std::string, std::unique_ptr<gpu::Texture>> feedback_;
  std::map<std::string, std::uint64_t> feedbackUsed_;
  double now_ = 0, currentPosition_ = 0;
  std::unique_ptr<IsfRuntime> isf_;
  // Cameras, displays, Spout and NDI (_prepareCapture, _prepareShare): one
  // input per device and settings, closed a few seconds after its last use.
  struct Live {
    std::unique_ptr<media::LiveInput> input;
    std::unique_ptr<gpu::Texture> texture;
    media::LiveFrame frame;
    std::uint64_t sequence = 0, used = 0;
  };
  std::map<std::string, Live> lives_;
  std::unique_ptr<gpu::Texture> clipPicture_, effectInput_, watched_;
  std::string watch_;
  std::uint64_t watchedFrame_ = 0;
 public:
  // One clip of the project with its effects, as it is at `time` seconds,
  // without its layer; null while its media is still being read.
  const gpu::Texture* clipPicture(const std::string& clipId, double time, double now);
  // The same for a clip that does not play, playing for itself since `seconds`.
  const gpu::Texture* idlePicture(const std::string& clipId, double seconds);
  // The finished composition through one more effect (its preview), or null.
  const gpu::Texture* effectPicture(const json::Value& effect);
  // Keeps the picture of this clip, with its effects, whenever it plays: the
  // preview shows what the output does, and does not play the clip once more.
  void watch(const std::string& clipId) { watch_ = clipId; }
  const gpu::Texture* watched() const { return watchedFrame_ == frameIndex_ && frameIndex_ ? watched_.get() : nullptr; }
 private:
  gpu::Texture* liveSource(const json::Value& clip, const SourceDefinition& definition);
  gpu::Texture* runIsf(const std::string& key, const json::Value& entry, const IsfSources& sources, const json::Value* params, double time, gpu::Texture* sizeFrom);
  std::set<std::string> cached_;  // requests in this frame
  bool hasSolo_ = false;
  // Audio (1E): the mixer the engine plays, and clip audio tracks by path.
  audio::Mixer* mixer_ = nullptr;
  std::array<double, 4> audioLevels_{};
  std::vector<std::uint8_t> audioWave_, audioFft_;
  struct AudioEntry {
    std::shared_ptr<const audio::AudioTrack> track;
    std::future<std::shared_ptr<const audio::AudioTrack>> pending;
    bool failed = false;
  };
  std::map<std::string, AudioEntry> audio_;
  const audio::AudioTrack* audioTrack(const std::string& path);
  void updateAudio(const json::Value& voices, const std::map<std::string, const json::Value*>& layerById,
                   const std::function<const json::Value*(const json::Value&)>& groupOf, const std::function<bool(const json::Value&)>& visible);
 public:
  void setMixer(audio::Mixer* mixer) { mixer_ = mixer; }
  // What the shaders hear this frame: low, middle, high and overall level
  // (uAudio), and waveform and spectrum bytes for ISF audio inputs.
  void setAudio(const std::array<double, 4>& levels, std::vector<std::uint8_t> wave, std::vector<std::uint8_t> fft) {
    audioLevels_ = levels;
    audioWave_ = std::move(wave);
    audioFft_ = std::move(fft);
  }
 private:
  std::function<bool(const json::Value&)> visible_;
  std::set<std::string> reported_;
  std::vector<std::string> errors_;
  struct Clock { double time = 0, last = 0; std::uint64_t used = 0; };
  std::map<std::string, Clock> clocks_;
  std::uint64_t frameIndex_ = 0;
  struct MediaUse { char kind = 0; std::string key, group; std::uint64_t lastUsed = 0, frame = 0; };
  std::map<std::string, MediaUse> mediaUse_;
  std::uint64_t mediaClock_ = 0;
  std::size_t maxMedia_ = 64;
  void touchMedia(char kind, const std::string& key, const std::string& group);
  bool hasMedia(char kind, const std::string& key) const;
  void pruneMedia(const std::string& preparingGroup);
  double beat_ = 0;
};

}  // namespace prism::core
