// The engine core: owns the frame clock, the status block and the GPU
// device, and registers the command handlers the control session dispatches
// to.
#pragma once

#include <vector>
#include <future>
#include <atomic>
#include <deque>
#include <functional>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>

#include "audio/analysis.h"
#include "audio/audio_output.h"
#include "audio/audio_input.h"
#include "audio/mixer.h"
#include "logic/smpte.h"
#include "ipc/session.h"
#include "output/dmx.h"
#include "logic/osc_input.h"
#include "logic/prolink_client.h"
#include "output/dmx_input.h"
#include "output/dmx_sender.h"
#include "output/pace.h"
#include "platform/fair_mutex.h"
#include "platform/task_threads.h"
#include "status/frame_ring.h"
#include "status/status_block.h"

#ifdef PRISM_HAS_GPU
#include "core/catalog.h"
#include "core/compositor.h"
#include "gpu/device.h"
#include "gpu/readback.h"
#include "media/recorder.h"
#include "output/display_clock.h"
#include "output/display_windows.h"
#include "output/mapper.h"
#include "output/ndi.h"
#include "output/shared_monitor.h"
#include "output/spout_sender.h"
#endif

namespace prism::core {

struct Options {
  bool testMode = false;
  std::string statusName;  // --status; empty: no status block
  std::string framesName;  // --frames: CPU frame ring (monitor fallback, test pixels)
  std::size_t maxFramePixels = 1920 * 1080;
  double frameRate = 60.0; // free-running rate outside test mode, until outputs pace frames
  bool hiddenOutputs = false;  // --hidden-outputs: output windows are never shown (always so in test mode)
  bool gpu = true;         // false: --no-gpu, protocol only
  std::string adapter = "hardware";  // --adapter hardware|software
  std::string videoDecoder = "auto";  // --video-decoder auto|cpu|gpu
  unsigned long parentPid = 0;       // --parent: receives shared monitor handles
  std::string catalogPath;           // --catalog; empty: Catalog::defaultPath
  std::string shaderCache;           // --shader-cache <dir>; empty: no disk cache
  std::size_t maxMedia = 64;          // --max-media <n>: decoded media kept (LiveEngine maxMedia)
  int asyncCompile = -1;             // --async-compile / --sync-compile; default: async outside test mode
};

class Engine {
 public:
  explicit Engine(Options options);
  ~Engine();

  // One engine frame at shared-clock time `now`: render, then publish status.
  std::uint64_t renderFrame(double now);

  // Free-running frame loop for normal mode; returns when `stop` is set.
  void run(const std::atomic<bool>& stop);

  const ipc::Handlers& handlers() const { return handlers_; }

  // Events (engine to UI) raised outside a command, from any thread. At most
  // kMaxEvents wait; older ones are dropped. The waker runs after each post so
  // the connection loop can write them out.
  static constexpr std::size_t kMaxEvents = 1024;
  void postEvent(protocol::Event type, json::Value body);
  std::vector<protocol::Message> takeEvents();
  void setEventWaker(std::function<void()> waker);
  ipc::EngineInfo info(const std::string& version) const;

 private:
  void publish(double now, float cpuMs);
  void analyseAudio();
  json::Value renderComponent(const json::Value& body);
  json::Value shareConfig(const json::Value& body);
  json::Value readPixels(const json::Value& body);
  bool wantsRing(const json::Value& body) const;
  // dmx.output: the fixtures sampled from each finished frame (at the sender's
  // rate; every frame in test mode) and sent as Art-Net or sACN.
  json::Value dmxOutput(const json::Value& body);
  json::Value snapshot(const json::Value& body);
  void sendDmx(double now);
  json::Value dmxState() const;
  // dmx.input: Art-Net / sACN input (DMX Shortcuts); frames arrive as
  // dmx.input events.
  json::Value dmxInput(const json::Value& body);
  std::unique_ptr<output::DmxReceiver> dmxReceiver_;
  json::Value dmxInputState() const;  // for test.state, while it runs
  // prolink.start / stop / state: the Pro DJ Link client; snapshots and beats
  // arrive as prolink.state and prolink.beat events.
  json::Value prolinkStart(const json::Value& body);
  json::Value prolinkStop();
  std::unique_ptr<logic::ProLinkClient> prolink_;
  // osc.input: messages arrive as osc.message events.
  json::Value oscInput(const json::Value& body);
  std::unique_ptr<logic::OscReceiver> osc_;
  std::mutex eventMutex_;
  std::deque<protocol::Message> events_;
  std::function<void()> eventWaker_;
  std::uint64_t droppedEvents_ = 0;
  std::unique_ptr<output::DmxSender> dmxSender_;
  output::DmxSampler dmxSampler_;
  json::Value dmxConfig_;
  bool dmxConfigChanged_ = true;
  double lastDmxSample_ = -1;
  std::uint64_t dmxSamples_ = 0;

  Options options_;
  platform::FairMutex mutex_;  // the frame loop and the commands, in turn
  std::optional<status::StatusWriter> status_;
  std::optional<ring::FrameRing> ring_;
  // monitor.subscribe for the program view through the CPU frame ring: the
  // finished frame is read back after each engine frame, at most maxRate a second.
  // With textures, frames go through SharedMonitor (handles duplicated into
  // --parent) and monitor.frame events instead of the ring.
  struct RingMonitor { bool program = false, textures = false; std::uint64_t frames = 0, skipped = 0; output::MonitorPace pace; };
  RingMonitor ringMonitor_;
#ifdef PRISM_HAS_GPU
  std::unique_ptr<gpu::Readback> ringReadback_, recordReadback_, ndiReadback_;
#endif
  // project.load / project.patch: the revision the compositor's project has.
  double revision_ = 0;
  std::uint32_t missed_ = 0;  // live frames that came too late, or that an output window did not show
  bool behind_ = false;       // the GPU was, so the frames since the last one were left out
  bool heldBack_ = false;     // the second, in this frame
  void monitorToRing(double now);
  ipc::Handlers handlers_;
  std::uint64_t frame_ = 0, ringFrame_ = 0;
  double lastFrameTime_ = 0, fps_ = 0;
  // Where the last frame's time went, in seconds (renderFrame logs it when the next one is late).
  double wokenLate_ = 0, lastWaited_ = 0, lastDrawn_ = 0, lastSent_ = 0, lateLogged_ = 0, heldLogged_ = 0;
  double longestStep_ = 0;  // of sending it
  const char* longestName_ = "nothing";
  std::atomic<int> command_{0};  // the one being answered, for the log; 0 is none
  int waitedFor_ = 0;            // the one the last frame waited for
  std::string gpuError_;  // why there is no device, if there is none
  json::Value voices_;     // the latest transport.frame voices
  json::Value shownVoices_;  // and where they were in the last frame
  json::Value params_;     // and its animated parameter values
  double beat_ = -1;
  double transportAt_ = 0, transportBeats_ = 0;  // when these were so ("at"; 0: not said), and beats a second since
  std::vector<std::string> compositorErrors_;
  std::set<std::string> announced_;  // errors already sent as events
  // Audio (1E): the mix every compositor feeds, and the device playing it.
  audio::Mixer mixer_;
  audio::AudioOutput audioOutput_;
  audio::Analysis analysis_;
  // Inputs, opened only when audio.config names them: what "External" Audio
  // Analysis follows, and SMPTE timecode (LTC) for clips in SMPTE transport.
  audio::AudioInput external_, timecodeInput_;
  struct TimecodeReader {
    std::mutex mutex;
    std::unique_ptr<logic::LtcDecoder> decoder;
    logic::TimecodeClock clock;
    int channel = 0;
    double samples = 0, heardAt = 0;  // received, and when (shared clock)
    bool on = false, offline = false;
    double now(double wall) const;
  };
  TimecodeReader timecode_;
  void readTimecode(const float* samples, std::size_t frames, int channels);
  json::Value timecodeState(double now);
  json::Value liveSources();
  json::Value audioConfig(const json::Value& body);
#ifdef PRISM_HAS_GPU
  std::unique_ptr<gpu::Device> device_;
  // Composition sender (share.config). Until the compositor exists, the
  // frame it sends is the last test.renderComponent result.
  std::unique_ptr<output::SpoutSender> spout_;
  std::unique_ptr<output::NdiSender> ndi_;
  std::unique_ptr<output::SharedMonitor> monitor_;  // created on first use
  // monitor.subscribe for the preview view: a clip, playing or not, or the
  // composition through one more effect, over a checkerboard, as large as shown.
  struct PreviewMonitor {
    bool on = false, idle = true;  // idle: the clip shows when it does not play, too
    bool blank = false;            // what is shown now has no picture
    std::string clipId;
    json::Value effect;
    std::uint32_t width = 640, height = 360;
    double check = 8, since = -1;
    output::MonitorPace pace;
    std::unique_ptr<gpu::Texture> picture;
    std::unique_ptr<output::SharedMonitor> monitor;
  };
  PreviewMonitor preview_;
  json::Value subscribePreview(const json::Value& body);
  void previewToMonitor(double now);
  void postMonitorFrame(const char* view, const output::MonitorFrame& frame, double now);
  std::optional<double> playingAt(const std::string& clipId) const;  // seconds into it, in the last frame
  std::unique_ptr<gpu::Texture> lastFrame_;  // the last test.renderComponent result
  std::optional<Catalog> catalog_;
  std::string catalogError_;
  std::unique_ptr<Compositor> compositor_;
  // test.renderScreen: an Advanced Output screen through the mapper, from
  // uploaded sources or the compositor output ("composition").
  std::unique_ptr<output::OutputMapper> mapper_;
  std::map<std::string, std::unique_ptr<gpu::Texture>> screenSources_;
  std::uint64_t screenAllocations_ = 0;
  json::Value renderScreen(const json::Value& body);
  // output.open / output.close / output.options: Advanced Output screens from
  // the project, rendered after each frame. Spout screens send through their
  // own sender, display screens into windows; NDI is not built yet. A window
  // the user closed stays closed until its screen is opened again.
  struct ScreenOutput {
    std::unique_ptr<output::OutputMapper> mapper;
    std::unique_ptr<output::SpoutSender> spout;
    std::unique_ptr<output::NdiSender> ndi;
    std::unique_ptr<gpu::Readback> ndiReadback;  // sends through `ndi`: gone before it
    double ndiRetry = 0;  // not before: the runtime may be missing
    std::unique_ptr<output::WindowPresenter> window;
    void* handle = nullptr;  // the window it presents into
    output::WindowRequest request;
    std::string kind, name;
    std::uint64_t frames = 0, sent = 0, held = 0;  // held: drawn, but the desktop was still busy
    int drawn = 0;
    std::uint64_t at = 0;  // the engine frame it was rendered in, plus one
  };
  // Renders a screen through out.mapper: its sources are the composition, the
  // layer and group caches, and other (virtual) screens, rendered first.
  // `path`: the screens being rendered, so one inside itself shows its last frame.
  void mapScreen(const json::Value& screen, const std::string& id, ScreenOutput& out, double now, std::map<std::string, ScreenOutput*>& path);
  const gpu::Texture* virtualScreen(const std::string& id, double now, std::map<std::string, ScreenOutput*>& path);
  const json::Value* projectScreen(const std::string& id) const;
  std::map<std::string, ScreenOutput> virtuals_, previews_;
  json::Value outputPreview(const json::Value& body);
  bool hardwareVideo() const;
  json::Value clipPreview(const json::Value& body);
  json::Value audioWaveform(const json::Value& body);
  std::map<std::string, std::shared_future<std::vector<std::uint8_t>>> waveforms_;  // by path
  // Unlocks while the picture is on its way (pixelsOf).
  json::Value smallPicture(const gpu::Texture& picture, const json::Value& body, std::unique_lock<platform::FairMutex>& lock);
  // readPixels of a whole texture for a command: the frames go on meanwhile.
  std::vector<std::uint8_t> pixelsOf(const gpu::Texture& picture, std::unique_lock<platform::FairMutex>& lock, std::shared_ptr<gpu::Readback> readback = nullptr);
  // What smallPicture draws into and reads back from, by size: the preview
  // monitor asks many times a second, and creating textures can stop the driver.
  struct Small {
    std::unique_ptr<gpu::Texture> texture;
    std::shared_ptr<gpu::Readback> readback;
  };
  std::map<std::pair<std::uint32_t, std::uint32_t>, Small> smalls_;
  // record.start / record.stop.
  json::Value recordStart(const json::Value& body);
  json::Value recordStop();
  void recordFrame(double now);
  void finishRecording(std::shared_ptr<media::Recorder> recorder);
  std::shared_ptr<media::Recorder> recorder_;
  std::unique_ptr<gpu::Readback> recordReadback(std::shared_ptr<media::Recorder> recorder);  // pictures into it
  std::unique_ptr<gpu::Readback> ndiReadback(output::NdiSender& sender);
  bool recorderOpening_ = false;   // record.start is opening its file, unlocked
  bool recorderStopping_ = false;  // record.stop waits for the last pictures: no new ones
  std::int64_t recordNext_ = 0;      // the frame number to ask for next
  void collectRecording(bool all);  // pictures that have come back to the recorder
  std::string recordingPath_;
  double recordingFps_ = 60, recordingStart_ = -1;
  platform::TaskThreads finishing_;  // completing the files of stopped recordings
  std::unique_ptr<output::DisplayWindows> windows_;  // started when first needed
  // Frames keep to the refreshes of the display with the first output, or else
  // the primary one, but to 60 a second while a recording runs.
  void* displayWindow() const;
  std::atomic<bool> toDisplay_{true};
  double displayAsked_ = -1;
  std::unique_ptr<output::DisplayClock> displayClock_;  // made by run()
  output::DisplayWindows& windows();
  void dropScreen(const std::string& id);
  std::set<std::string> dismissed_;
  std::set<std::string> openScreens_;
  bool allScreens_ = false;
  std::map<std::string, ScreenOutput> screens_;
  output::OutputMapper::Options outputOptions_;
  void presentScreens(double now);
  json::Value screensState() const;
  static json::Value displaysJson();
  json::Value outputOpen(const json::Value& body, bool open);
  json::Value outputOptions(const json::Value& body);
  bool readComposition_ = false;  // test.readPixels reads the compositor output
  void requireCompositor();
  // test.deviceLoss / test.deviceRestore: every GPU object is dropped, then
  // rebuilt, and the project reloaded (LiveEngine context loss and restore).
  void loseDevice();
  bool asyncCompile() const;
  void restoreDevice();
  bool lost_ = false;
  json::Value pendingProject_;  // the project to reload after a restore
  std::string spoutName_;  // to recreate the sender after a restore
  json::Value renderIsf(const json::Value& body);
  json::Value renderEffect(const json::Value& body);
  json::Value renderSource(const json::Value& body);
  std::unique_ptr<gpu::Texture> inputTexture(const json::Value& image, std::uint32_t width, std::uint32_t height);
  // Compiled programs by source, least recently used first out.
  std::list<std::string> programOrder_;
  std::unordered_map<std::string, std::pair<std::unique_ptr<gpu::Program>, std::list<std::string>::iterator>> programs_;
  gpu::Program& program(const std::string& vertex, const std::string& fragment, gpu::Filter filter);
#endif
};

}  // namespace prism::core
