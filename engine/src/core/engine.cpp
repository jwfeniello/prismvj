#include "core/engine.h"

#include "audio/audio_track.h"
#include "logic/playback.h"

#include "media/gif.h"
#include "media/png_writer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <chrono>
#include <cstdio>
#include <thread>

#include "platform/clock.h"
#include "platform/multimedia_thread.h"
#include "protocol/base64.h"

#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

namespace prism::core {

using protocol::Command;

#ifdef PRISM_HAS_GPU
// With many threads the CPU decodes faster than frames come back from the
// graphics card; with few, the card does (and leaves them free).
bool Engine::hardwareVideo() const {
  if (options_.adapter == "software" && options_.videoDecoder != "gpu") return false;
  return options_.videoDecoder == "gpu" || (options_.videoDecoder == "auto" && std::thread::hardware_concurrency() < 12);
}
#endif

Engine::Engine(Options options) : options_(std::move(options)) {
  if (!options_.statusName.empty()) status_.emplace(options_.statusName);
  if (!options_.framesName.empty()) ring_.emplace(options_.framesName, options_.maxFramePixels);
#ifdef PRISM_HAS_GPU
  if (options_.gpu) {
    try {
      device_ = gpu::Device::create(options_.adapter);
      device_->setShaderCache(options_.shaderCache);
    } catch (const std::exception& problem) {
      gpuError_ = problem.what();
      std::fprintf(stderr, "prism-engine: no GPU device: %s\n", problem.what());
    }
    if (device_) {
      try {
        catalog_ = Catalog::load(options_.catalogPath);
        compositor_ = std::make_unique<Compositor>(*device_, *catalog_, asyncCompile());
        compositor_->setMixer(&mixer_);
        compositor_->setMaxMedia(options_.maxMedia);
        compositor_->setHardwareVideo(hardwareVideo());
      } catch (const std::exception& problem) {
        catalogError_ = problem.what();
        std::fprintf(stderr, "prism-engine: no catalog: %s\n", problem.what());
      }
    }
  } else {
    gpuError_ = "Started with --no-gpu.";
  }
#else
  gpuError_ = "This engine build has no GPU layer.";
#endif
  if (options_.testMode) {
    // Test mode renders only when asked (docs/engine-protocol.md, "Test mode").
    handlers_[static_cast<std::uint16_t>(Command::TestRender)] = [this](const json::Value& body) {
      const json::Value* now = body.find("now");
      const double time = now && now->isNumber() ? now->asNumber() : platform::now();
      {
        std::lock_guard lock(mutex_);
        // Voices in the request stand in for a transport.frame.
        if (const json::Value* voices = body.find("voices")) voices_ = *voices;
        if (const json::Value* beat = body.find("beat")) beat_ = beat->isNumber() ? beat->asNumber() : -1;
        const json::Value* params = body.find("params");
        params_ = params ? *params : json::Value();
      }
      const auto frame = renderFrame(time);
      std::lock_guard lock(mutex_);
      json::Array errors;
      for (auto& key : compositorErrors_) errors.push_back(key);
      compositorErrors_.clear();
#ifdef PRISM_HAS_GPU
      const bool lost = lost_;
#else
      const bool lost = false;
#endif
      return json::Value(json::Object{{"frame", static_cast<double>(frame)}, {"errors", errors}, {"contextLost", lost}});
    };
    handlers_[static_cast<std::uint16_t>(Command::TestRenderComponent)] = [this](const json::Value& body) { return renderComponent(body); };
#ifdef PRISM_HAS_GPU
    handlers_[static_cast<std::uint16_t>(Command::TestReadPixels)] = [this](const json::Value& body) { return readPixels(body); };
    handlers_[static_cast<std::uint16_t>(Command::TestRenderScreen)] = [this](const json::Value& body) { return renderScreen(body); };
#endif
#ifdef PRISM_HAS_GPU
    handlers_[static_cast<std::uint16_t>(Command::TestFlushPrograms)] = [this](const json::Value&) {
      std::lock_guard lock(mutex_);
      const bool flushed = compositor_ ? compositor_->flushPrograms() : false;
      return json::Value(json::Object{{"flushed", flushed}});
    };
    handlers_[static_cast<std::uint16_t>(Command::TestState)] = [this](const json::Value&) {
      std::lock_guard lock(mutex_);
      json::Value state = compositor_ ? compositor_->state() : json::Value(json::Object{});
      json::Object object = state.isObject() ? state.asObject() : json::Object{};
      object["dmx"] = dmxState();
      object["monitor"] = json::Object{{"frames", static_cast<double>(ringMonitor_.frames)}, {"skipped", static_cast<double>(ringMonitor_.skipped)}};
      if (dmxReceiver_) object["dmxInput"] = dmxInputState();
      object["screens"] = screensState();
#ifdef PRISM_HAS_FFMPEG
      if (recorder_) object["recording"] = json::Object{{"path", recordingPath_}, {"frames", static_cast<double>(recorder_->frames())}, {"dropped", static_cast<double>(recorder_->dropped())}};
#endif
      object["audio"] = json::Object{{"voices", static_cast<double>(mixer_.activeVoices())}, {"output", audioOutput_.running()}, {"written", static_cast<double>(audioOutput_.framesWritten())},
                                     {"levels", json::Array{analysis_.levels()[0], analysis_.levels()[1], analysis_.levels()[2], analysis_.levels()[3]}}};
      json::Object spectra;
      for (const auto& [source, bands] : analysis_.spectra()) spectra[source] = json::Array(bands.begin(), bands.end());
      (*json::mutableObject(object["audio"]))["spectra"] = spectra;
      return json::Value(object);
    };
    // test.renderAudio { input, steps, bpm }: base64 float32 L R through an
    // effect chain on its own. Each step is a list of stored effects the chain
    // is given in turn, the last in force for the render.
    // test.renderAudio { frames }: the next frames of the mix, offline (after
    // test.render or transport.frame set the voices), as base64 float32 L R,
    // with the master and layer meters of that block.
    // test.audioInput { target, samples, channels? }: base64 float32 as if the
    // "external" or "timecode" input had heard them.
    handlers_[static_cast<std::uint16_t>(Command::TestAudioInput)] = [this](const json::Value& body) {
      const json::Value *target = body.find("target"), *encoded = body.find("samples"), *channels = body.find("channels");
      if (!target || !target->isString() || !encoded || !encoded->isString()) throw ipc::CommandError("test.audioInput needs \"target\" and \"samples\".");
      const std::vector<std::uint8_t> bytes = protocol::base64Decode(encoded->asString());
      std::vector<float> samples(bytes.size() / sizeof(float));
      std::memcpy(samples.data(), bytes.data(), samples.size() * sizeof(float));
      const int count = channels && channels->isNumber() ? std::clamp(static_cast<int>(channels->asNumber()), 1, 32) : 1;
      (target->asString() == "external" ? external_ : timecodeInput_).deliver(samples.data(), samples.size() / static_cast<std::size_t>(count), count);
      return json::Value(json::Object{{"timecode", timecodeState(platform::now())}});
    };
    handlers_[static_cast<std::uint16_t>(Command::TestRenderAudio)] = [this](const json::Value& body) {
      if (audioOutput_.running()) throw ipc::CommandError("test.renderAudio needs the audio device off (audio.config { outputDevice: null }).");
      if (const json::Value* input = body.find("input"); input && input->isString()) {
        std::lock_guard lock(mutex_);
        if (!catalog_) throw ipc::CommandError("The engine has no catalog.");
        const std::vector<std::uint8_t> bytes = protocol::base64Decode(input->asString());
        std::vector<float> samples(bytes.size() / 8 * 2);
        std::memcpy(samples.data(), bytes.data(), samples.size() * sizeof(float));
        audio::EffectChain chain;
        const auto tempo = [](const json::Value* v, double fallback) { return v && v->isNumber() ? v->asNumber() : fallback; };
        const double bpm = tempo(body.find("bpm"), 120);
        if (const json::Value* steps = body.find("steps"); steps && steps->isArray())
          for (const json::Value& step : steps->asArray()) {
            const json::Value* effects = step.isObject() ? step.find("effects") : &step;
            chain.sync(audioEffectUpdates(*catalog_, effects), step.isObject() ? tempo(step.find("bpm"), bpm) : bpm, true);
          }
        // In device-sized blocks, as live.
        for (std::size_t at = 0; at < samples.size() / 2; at += 480) chain.process(samples.data() + at * 2, std::min<std::size_t>(480, samples.size() / 2 - at));
        json::Array active;
        for (const std::string& id : chain.activeIds()) active.push_back(id);
        return json::Value(json::Object{{"samples", protocol::base64Encode(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float))},
                                        {"latency", chain.latency()}, {"active", active}});
      }
      const json::Value* count = body.find("frames");
      const auto frames = static_cast<std::size_t>(std::clamp(count && count->isNumber() ? count->asNumber() : 4800.0, 1.0, 480000.0));
      std::vector<float> samples(frames * 2);
      mixer_.render(samples.data(), frames);
      const auto meter = [](const audio::Meter& m) { return json::Value(json::Object{{"peak", json::Array{m.peak[0], m.peak[1]}}, {"rms", json::Array{m.rms[0], m.rms[1]}}}); };
      json::Object layers;
      for (const auto& [id, m] : mixer_.layers()) layers[id] = meter(m);
      return json::Value(json::Object{{"sampleRate", audio::kSampleRate}, {"frames", static_cast<double>(frames)},
                                      {"samples", protocol::base64Encode(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float))},
                                      {"master", meter(mixer_.master())}, {"layers", layers}, {"voices", static_cast<double>(mixer_.activeVoices())}});
    };
    handlers_[static_cast<std::uint16_t>(Command::TestDeviceLoss)] = [this](const json::Value&) { std::lock_guard lock(mutex_); loseDevice(); return json::Value(json::Object{}); };
    handlers_[static_cast<std::uint16_t>(Command::TestDeviceRestore)] = [this](const json::Value&) {
      std::lock_guard lock(mutex_);
      try {
        restoreDevice();
      } catch (const std::exception& problem) {
        throw ipc::CommandError(std::string("Device restore failed: ") + problem.what());
      }
      return json::Value(json::Object{});
    };
#else
    handlers_[static_cast<std::uint16_t>(Command::TestState)] = [this](const json::Value&) {
      std::lock_guard lock(mutex_);
      json::Object object;
      if (dmxReceiver_) object["dmxInput"] = dmxInputState();
      return json::Value(object);
    };
#endif
  }
  // The network inputs need no GPU.
  handlers_[static_cast<std::uint16_t>(Command::DmxInput)] = [this](const json::Value& body) { return dmxInput(body); };
  handlers_[static_cast<std::uint16_t>(Command::ProLinkStart)] = [this](const json::Value& body) { return prolinkStart(body); };
  handlers_[static_cast<std::uint16_t>(Command::OscInput)] = [this](const json::Value& body) { return oscInput(body); };
  handlers_[static_cast<std::uint16_t>(Command::ProLinkStop)] = [this](const json::Value&) { return prolinkStop(); };
  handlers_[static_cast<std::uint16_t>(Command::ProLinkState)] = [this](const json::Value&) {
    std::lock_guard lock(mutex_);
    return prolink_ ? prolink_->snapshot() : json::Value(json::Object{{"running", false}});
  };
#ifdef PRISM_HAS_GPU
  handlers_[static_cast<std::uint16_t>(Command::ShareConfig)] = [this](const json::Value& body) { return shareConfig(body); };
  handlers_[static_cast<std::uint16_t>(Command::DmxOutput)] = [this](const json::Value& body) { return dmxOutput(body); };
  // spectrum.subscribe { sources: [{ source, id }...] }: the spectra the
  // status block carries, replacing the ones before.
  handlers_[static_cast<std::uint16_t>(Command::SpectrumSubscribe)] = [this](const json::Value& body) {
    const json::Value* sources = body.find("sources");
    if (!sources || !sources->isArray()) throw ipc::CommandError("spectrum.subscribe needs \"sources\": [{ source, id }...].");
    std::vector<std::string> names;
    for (const json::Value& item : sources->asArray()) {
      const json::Value* source = item.find("source");
      const json::Value* id = item.find("id");
      if (!source || !source->isString()) continue;
      names.push_back(source->asString() + "|" + (id && id->isString() ? id->asString() : ""));
    }
    std::lock_guard lock(mutex_);
    analysis_.subscribe(std::move(names));
    return json::Value(json::Object{{"count", static_cast<double>(analysis_.spectra().size())}});
  };
  handlers_[static_cast<std::uint16_t>(Command::AudioConfig)] = [this](const json::Value& body) { return audioConfig(body); };
  handlers_[static_cast<std::uint16_t>(Command::LiveSources)] = [this](const json::Value&) { return liveSources(); };
  handlers_[static_cast<std::uint16_t>(Command::OutputOpen)] = [this](const json::Value& body) { return outputOpen(body, true); };
  handlers_[static_cast<std::uint16_t>(Command::OutputClose)] = [this](const json::Value& body) { return outputOpen(body, false); };
  handlers_[static_cast<std::uint16_t>(Command::DisplaysQuery)] = [this](const json::Value&) {
    {
      std::lock_guard lock(mutex_);
      windows();  // from now on displays.changed events are sent
    }
    return json::Value(json::Object{{"displays", displaysJson()}});
  };
  handlers_[static_cast<std::uint16_t>(Command::OutputOptions)] = [this](const json::Value& body) { return outputOptions(body); };
#ifdef PRISM_HAS_GPU
  handlers_[static_cast<std::uint16_t>(Command::OutputPreview)] = [this](const json::Value& body) { return outputPreview(body); };
  handlers_[static_cast<std::uint16_t>(Command::ClipPreview)] = [this](const json::Value& body) { return clipPreview(body); };
  handlers_[static_cast<std::uint16_t>(Command::AudioWaveform)] = [this](const json::Value& body) { return audioWaveform(body); };
  handlers_[static_cast<std::uint16_t>(Command::RecordStart)] = [this](const json::Value& body) { return recordStart(body); };
  handlers_[static_cast<std::uint16_t>(Command::RecordStop)] = [this](const json::Value&) { return recordStop(); };
#endif
  handlers_[static_cast<std::uint16_t>(Command::Snapshot)] = [this](const json::Value& body) { return snapshot(body); };
  // fx.define { definitions: [entry...] }: imported ISF shaders (catalog
  // entries from logic::isf::catalogEntry). Each valid one is added; the
  // reply lists what was defined and what was refused.
  handlers_[static_cast<std::uint16_t>(Command::FxDefine)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    if (!catalog_) throw ipc::CommandError("The engine has no catalog.");
    const json::Value* definitions = body.find("definitions");
    if (!definitions || !definitions->isArray()) throw ipc::CommandError("fx.define needs \"definitions\": [entry...].");
    json::Array defined, refused;
    for (const json::Value& entry : definitions->asArray()) {
      const json::Value* id = entry.isObject() ? entry.find("id") : nullptr;
      try {
        const std::string kind = catalog_->define(entry);
        defined.push_back(json::Object{{"id", *id}, {"kind", kind}});
      } catch (const std::exception& problem) {
        refused.push_back(json::Object{{"id", id ? *id : json::Value()}, {"error", problem.what()}});
      }
    }
    return json::Value(json::Object{{"defined", defined}, {"refused", refused}});
  };
  handlers_[static_cast<std::uint16_t>(Command::FxRemove)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    const json::Value* ids = body.find("ids");
    if (!ids || !ids->isArray()) throw ipc::CommandError("fx.remove needs \"ids\": [...].");
    json::Array removed;
    for (const json::Value& id : ids->asArray())
      if (id.isString() && catalog_ && catalog_->remove(id.asString())) removed.push_back(id);
    return json::Value(json::Object{{"removed", removed}});
  };
  handlers_[static_cast<std::uint16_t>(Command::ProjectLoad)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    requireCompositor();
    const json::Value* project = body.find("project");
    if (!project) throw ipc::CommandError("project.load needs \"project\".");
    try {
      compositor_->load(*project);
    } catch (const std::runtime_error& problem) {
      throw ipc::CommandError(problem.what());
    }
    const json::Value* revision = body.find("revision");
    revision_ = revision && revision->isNumber() ? revision->asNumber() : 0;
    return json::Value(json::Object{{"revision", revision_}});
  };
  // project.patch { base, revision, ops }: applies the operations to the loaded
  // project in order, all or none. A patch for another base revision, or one
  // naming something that is not there, asks the UI for a project.load.
  handlers_[static_cast<std::uint16_t>(Command::ProjectPatch)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    requireCompositor();
    const json::Value* base = body.find("base");
    const json::Value* revision = body.find("revision");
    const json::Value* ops = body.find("ops");
    if (!base || !base->isNumber() || !revision || !revision->isNumber() || !ops || !ops->isArray())
      throw ipc::CommandError("project.patch needs \"base\", \"revision\" and \"ops\".");
    auto resync = [this](const std::string& reason) {
      postEvent(protocol::Event::ProjectResync, json::Object{{"revision", revision_}});
      throw ipc::CommandError(reason);
    };
    if (!compositor_->loaded()) resync("project.patch before project.load");
    if (base->asNumber() != revision_) resync("stale-base:" + json::serialize(*base));
    json::Value project = compositor_->project();
    for (const json::Value& op : ops->asArray()) {
      json::Value next;
      if (!json::applyPatch(project, op, next)) {
        const json::Value* path = op.isObject() ? op.find("path") : nullptr;
        resync("patch-path:" + (path && path->isString() ? path->asString() : std::string("?")));
      }
      project = std::move(next);
    }
    try {
      compositor_->load(std::move(project));
    } catch (const std::runtime_error& problem) {
      resync(problem.what());
    }
    revision_ = revision->asNumber();
    return json::Value(json::Object{{"revision", revision_}});
  };
  // media.prepare { clip } / mask.prepare { mask }: decode now (stills; video
  // is 1D) and answer { nativeWidth, nativeHeight, hasAlpha }, like
  // LiveEngine.getMediaInfo. remove frees the decoded image.
  auto prepare = [this](const json::Value& body, const char* field, const std::string& prefix) {
    std::unique_lock lock(mutex_);
    requireCompositor();
    // Null: another thread is still reading the file, and the frames go on.
    const auto settled = [&](const auto& ask) {
      for (;;) {
        json::Value info = ask();
        if (!info.isNull()) return info;
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        lock.lock();
        requireCompositor();
      }
    };
    const json::Value* item = body.find(field);
    if (!item || !item->isObject()) throw ipc::CommandError(std::string("\"") + field + "\" is required.");
    const json::Value* id = item->find("id");
    const json::Value* path = item->find("path");
    if (!id || !id->isString() || !path || !path->isString()) throw ipc::CommandError(std::string("\"") + field + "\" needs an id and a file path.");
    if (prefix.empty()) {
      const json::Value* kind = item->find("kind");
      if (kind && kind->isString() && kind->asString() == "video") {
        const json::Value* fps = item->find("sequenceFps");
        try {
          if (fps && fps->isNumber() && fps->asNumber() > 0) return settled([&] { return compositor_->prepareSequence(id->asString(), path->asString(), fps->asNumber()); });
          return settled([&] { return compositor_->prepareVideo(id->asString(), path->asString()); });
        } catch (const std::exception& problem) {
          for (auto& key : compositor_->takeErrors()) compositorErrors_.push_back(key);
          throw ipc::CommandError(problem.what());
        }
      }
    }
    if (const json::Value* kind = item->find("kind"); prefix.empty() && kind && kind->isString() && kind->asString() == "audio") {
      try {
        return compositor_->prepareAudio(path->asString());
      } catch (const std::exception& problem) {
        throw ipc::CommandError(problem.what());
      }
    }
    if (prefix.empty()) {
      const json::Value* name = item->find("name");
      const json::Value* url = item->find("url");
      const json::Value* key = item->find("key");
      if (media::isGifAsset(path->asString(), name && name->isString() ? name->asString() : "", url && url->isString() ? url->asString() : "")) {
        try {
          return settled([&] { return compositor_->prepareGif(key && key->isString() ? key->asString() : id->asString(), id->asString(), path->asString()); });
        } catch (const std::exception& problem) {
          for (auto& error : compositor_->takeErrors()) compositorErrors_.push_back(error);
          throw ipc::CommandError(problem.what());
        }
      }
    }
    try {
      return settled([&] { return compositor_->prepareImage(prefix + id->asString(), path->asString()); });
    } catch (const std::exception& problem) {
      if (compositor_) for (auto& key : compositor_->takeErrors()) compositorErrors_.push_back(key);
      throw ipc::CommandError(problem.what());
    }
  };
  handlers_[static_cast<std::uint16_t>(Command::MediaPrepare)] = [prepare](const json::Value& body) { return prepare(body, "clip", ""); };
  handlers_[static_cast<std::uint16_t>(Command::MaskPrepare)] = [prepare](const json::Value& body) { return prepare(body, "mask", "mask:"); };
  auto remove = [this](const json::Value& body, const char* field, const std::string& prefix) {
    std::lock_guard lock(mutex_);
    const json::Value* id = body.find(field);
    if (!id || !id->isString()) throw ipc::CommandError(std::string("\"") + field + "\" is required.");
    if (compositor_) { compositor_->removeImage(prefix + id->asString()); if (prefix.empty()) compositor_->removeVideo(id->asString()); }
    return json::Value(json::Object{});
  };
  handlers_[static_cast<std::uint16_t>(Command::MediaRemove)] = [remove](const json::Value& body) { return remove(body, "clipId", ""); };
  handlers_[static_cast<std::uint16_t>(Command::MaskRemove)] = [remove](const json::Value& body) { return remove(body, "maskId", "mask:"); };
  handlers_[static_cast<std::uint16_t>(Command::TransportFrame)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    if (const json::Value* voices = body.find("voices")) voices_ = *voices;
    const json::Value* params = body.find("params");
    params_ = params ? *params : json::Value();
    const json::Value* beat = body.find("beat");
    beat_ = beat && beat->isNumber() ? beat->asNumber() : -1;
    const json::Value *at = body.find("at"), *bpm = body.find("bpm"), *paused = body.find("paused");
    transportAt_ = at && at->isNumber() ? at->asNumber() : 0;
    transportBeats_ = beat_ >= 0 && bpm && bpm->isNumber() && !(paused && paused->isBool() && paused->asBool()) ? bpm->asNumber() / 60 : 0;
    return json::Value(json::Object{});
  };
  // monitor.subscribe { view, maxRate?, transport? }: the program, through the
  // CPU frame ring or shared textures, or the preview, through textures.
  handlers_[static_cast<std::uint16_t>(Command::MonitorSubscribe)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    const json::Value* view = body.find("view");
    const std::string name = view && view->isString() ? view->asString() : "";
#ifdef PRISM_HAS_GPU
    if (name == "preview") return subscribePreview(body);
#endif
    if (name != "program") throw ipc::CommandError("unimplemented:monitor-view:" + name);
    if (!ring_) throw ipc::CommandError("Monitors need the engine started with --frames.");
    const json::Value* rate = body.find("maxRate");
    ringMonitor_.pace = {rate && rate->isNumber() && rate->asNumber() > 0 ? std::min(240.0, rate->asNumber()) : 30, -1};
    const json::Value* transport = body.find("transport");
    const bool textures = transport && transport->isString() && transport->asString() == "texture";
    if (textures && !options_.parentPid) throw ipc::CommandError("Shared monitor frames need --parent.");
    ringMonitor_.textures = textures;
    ringMonitor_.program = true;
    return json::Value(json::Object{{"view", "program"}, {"transport", textures ? "texture" : "ring"}, {"maxRate", ringMonitor_.pace.maxRate},
                                    {"maxPixels", static_cast<double>(ring_->maxPixels())}});
  };
  handlers_[static_cast<std::uint16_t>(Command::MonitorUnsubscribe)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    const json::Value* view = body.find("view");
#ifdef PRISM_HAS_GPU
    if (view && view->isString() && view->asString() == "preview") {
      preview_.on = false;
      if (compositor_) compositor_->watch("");
      return json::Value(json::Object{});
    }
#endif
    (void)view;
    ringMonitor_.program = false;
    return json::Value(json::Object{});
  };
  handlers_[static_cast<std::uint16_t>(Command::MonitorRelease)] = [this](const json::Value& body) {
    std::lock_guard lock(mutex_);
    const json::Value* slot = body.find("slot");
    if (!slot || !slot->isNumber()) throw ipc::CommandError("monitor.release needs \"slot\".");
    const json::Value* view = body.find("view");
    output::SharedMonitor* shared = view && view->isString() && view->asString() == "preview" ? preview_.monitor.get() : monitor_.get();
    if (shared) shared->release(static_cast<int>(slot->asNumber()));
    return json::Value(json::Object{});
  };
#endif
  // Which command is being answered, for the log of late frames.
  for (auto& [type, handler] : handlers_)
    handler = [this, type = static_cast<int>(type), answer = std::move(handler)](const json::Value& body) {
      struct Mark {
        std::atomic<int>& command;
        ~Mark() { command = 0; }
      } mark{command_};
      command_ = type;
      return answer(body);
    };
}

Engine::~Engine() {
#ifdef PRISM_HAS_GPU
  ringReadback_.reset();  // their workers write to the ring and the sender
  ndiReadback_.reset();
  monitor_.reset();  // and theirs post events
  preview_.monitor.reset();
#endif
#if defined(PRISM_HAS_GPU) && defined(PRISM_HAS_FFMPEG)
  // A recording still running is completed, not lost.
  mixer_.setListener(nullptr);
  collectRecording(true);
  if (recorder_) recorder_->finish();
  finishing_.join();
#endif
}

ipc::EngineInfo Engine::info(const std::string& version) const {
  ipc::EngineInfo info;
  info.version = version;
  info.testMode = options_.testMode;
#ifdef PRISM_HAS_GPU
  if (device_) {
    info.backend = device_->backend();
    info.adapter = device_->adapter();
  }
#endif
  return info;
}

std::uint64_t Engine::renderFrame(double now) {
  const double asked = platform::now();
  const int answering = command_;
  std::lock_guard lock(mutex_);
  const double started = platform::now();
#ifdef PRISM_HAS_GPU
  if (!options_.testMode && device_ && !lost_ && device_->behind(now)) {
    // Left out, and counted as missed with the next one. What has come back goes on.
    behind_ = true;
    if (ringReadback_) ringReadback_->pump();
    if (ndiReadback_) ndiReadback_->pump();
    collectRecording(false);
    return frame_;
  }
#endif
  ++frame_;
#ifdef PRISM_HAS_GPU
#ifdef PRISM_HAS_FFMPEG
  toDisplay_ = !recorder_;
#endif
  if (displayClock_ && now > displayAsked_ + 1) {
    displayAsked_ = now;
    displayClock_->follow(displayWindow());
  }
#endif
  // Judged by when it came; `now` is when it was due.
  const double came = options_.testMode ? now : asked;
  if (lastFrameTime_ > 0 && came > lastFrameTime_) {
    const double instant = 1.0 / (came - lastFrameTime_);
    fps_ = fps_ > 0 ? fps_ * 0.9 + instant * 0.1 : instant;
    // Gaps over one and a half frames: how many did not happen.
    const double frames = (came - lastFrameTime_) * options_.frameRate;
    if (!options_.testMode && frames > 1.5) {
      missed_ += static_cast<std::uint32_t>(std::lround(frames)) - 1;
      // Why, for the log: what the frame before took, or the system woke this thread late.
      if (frame_ > 60 && now > lateLogged_ + 1) {
        lateLogged_ = now;
        if (behind_) std::fprintf(stderr, "prism-engine: frame %llu came %.1f ms after the last: the GPU was behind\n", static_cast<unsigned long long>(frame_), (came - lastFrameTime_) * 1000);
        else std::fprintf(stderr, "prism-engine: frame %llu came %.1f ms after the last: woken %.1f ms late; the last one waited %.1f ms for command %d, drew in %.1f ms, sent in %.1f ms (%.1f ms for %s)\n",
                     static_cast<unsigned long long>(frame_), (came - lastFrameTime_) * 1000, wokenLate_ * 1000, lastWaited_ * 1000, waitedFor_, lastDrawn_ * 1000, lastSent_ * 1000, longestStep_ * 1000, longestName_);
      }
    }
  }
  lastFrameTime_ = came;
  behind_ = false;
  lastWaited_ = started - asked;
  waitedFor_ = answering;
  longestStep_ = 0;
  longestName_ = "nothing";
  double drawn = started;
#ifdef PRISM_HAS_GPU
  if (!lost_ && compositor_ && compositor_->loaded()) {
    try {
      device_->beginTiming();
      analyseAudio();
      // Where the clips are at this frame, not where they were when the interface last said.
      const double since = transportAt_ > 0 ? now - transportAt_ : 0;
      shownVoices_ = since != 0 ? logic::advanceVoices(voices_, since) : voices_;
      compositor_->render(shownVoices_, now, beat_ >= 0 ? std::max(0.0, beat_ + since * transportBeats_) : beat_, &params_);
      readComposition_ = true;
      device_->endTiming();
      drawn = platform::now();
      double stepped = drawn;
      const auto took = [&](const char* name) {
        const double at = platform::now();
        if (at - stepped > longestStep_) { longestStep_ = at - stepped; longestName_ = name; }
        stepped = at;
      };
      sendDmx(now);
      took("DMX");
      // The composition sender (share.config) gets every finished frame.
      if (spout_ && compositor_->output()) spout_->send(*compositor_->output());
      took("Spout");
      if (ndi_ && compositor_->output()) {
        const gpu::Texture& picture = *compositor_->output();
        if (options_.testMode) ndi_->send(device_->readPixels(picture, 0, 0, picture.width(), picture.height()), picture.width(), picture.height(), fps_);
        else {
          if (!ndiReadback_) ndiReadback_ = ndiReadback(*ndi_);
          ndiReadback_->pump();
          ndiReadback_->push(picture, now);
        }
      } else ndiReadback_.reset();
      took("NDI");
      heldBack_ = false;
      presentScreens(now);
      if (heldBack_ && !options_.testMode) {
        ++missed_;
        if (now > heldLogged_ + 1) {
          heldLogged_ = now;
          std::fprintf(stderr, "prism-engine: frame %llu was not shown: the desktop was still busy with the ones before it\n", static_cast<unsigned long long>(frame_));
        }
      }
      took("the outputs");
      recordFrame(now);
      took("the recording");
      // A monitor that fails is turned off; the output goes on.
      // The preview first: the interface shows both when the output's comes.
      try {
        previewToMonitor(now);
      } catch (const std::exception& problem) {
        preview_.on = false;
        compositorErrors_.push_back(std::string("preview monitor: ") + problem.what());
      }
      took("the preview monitor");
      try {
        monitorToRing(now);
      } catch (const std::exception& problem) {
        ringMonitor_.program = false;
        compositorErrors_.push_back(std::string("monitor: ") + problem.what());
      }
      took("the output monitor");
      if (!options_.testMode) device_->frameSent(now);
    } catch (const std::exception& problem) {
      compositorErrors_.push_back(std::string("render:") + problem.what());
    }
    device_->endTiming();
    for (auto& key : compositor_->takeErrors()) compositorErrors_.push_back(key);
  }
#endif
  if (!options_.testMode) {
    for (const std::string& key : compositorErrors_)
      if (announced_.size() < 1000 && announced_.insert(key).second) {
        const std::size_t colon = key.find(':');
        const bool plain = key.rfind("live:", 0) == 0 || key.rfind("media:", 0) == 0;
        postEvent(protocol::Event::Error, json::Object{{"key", key}, {"message", plain ? key.substr(colon + 1) : key}});
      }
    compositorErrors_.clear();
  }
  const double done = platform::now();
  lastDrawn_ = drawn - started;
  lastSent_ = done - drawn;
  publish(now, static_cast<float>((done - started) * 1000.0));
  return frame_;
}

void Engine::monitorToRing(double now) {
#ifdef PRISM_HAS_GPU
  if (!ringMonitor_.program || !ring_ || !device_ || !compositor_ || !compositor_->output()) return;
  if (ringReadback_) ringReadback_->pump();
  if (monitor_) monitor_->pump();
  if (!ringMonitor_.pace.ready(now, options_.frameRate)) return;
  const gpu::Texture& frame = *compositor_->output();
  if (ringMonitor_.textures) {
    if (!monitor_) monitor_ = std::make_unique<output::SharedMonitor>(*device_, options_.parentPid);
    if (monitor_->publish(frame, [this, now](const output::MonitorFrame& drawn) { postMonitorFrame("program", drawn, now); })) {
      ++ringMonitor_.frames;
      ringMonitor_.pace.sent(now);
    } else ++ringMonitor_.skipped;  // every slot still held by the UI: the next frame makes up for it
    return;
  }
  if (static_cast<std::size_t>(frame.width()) * frame.height() > ring_->maxPixels()) return;
  ringMonitor_.pace.sent(now);
  if (options_.testMode) {
    const std::vector<std::uint8_t> pixels = device_->readPixels(frame, 0, 0, frame.width(), frame.height());
    if (ring_->write(pixels.data(), frame.width(), frame.height(), now, ++ringFrame_) >= 0) ++ringMonitor_.frames;
    return;
  }
  if (!ringReadback_)
    ringReadback_ = std::make_unique<gpu::Readback>(*device_, 4, [ring = &*ring_](const std::uint8_t* rows, std::size_t pitch, const gpu::Readback::Picture& about) {
      ring->write(rows, about.width, about.height, about.time, static_cast<std::uint64_t>(about.index), pitch);
    });
  if (ringReadback_->push(frame, now, static_cast<std::int64_t>(ringFrame_ + 1))) { ++ringFrame_; ++ringMonitor_.frames; }
#else
  (void)now;
#endif
}

// dmx.output { config, protocol?, host?, port?, rate?, enabled? }: starts,
// reconfigures or (enabled false / no config) stops DMX output. Protocol,
// host, port and rate default to the config's own fields.
// audio.config { outputDevice, bufferFrames }: "default" or an output's id
// (live.sources) plays the mix there; null or "none" stops it.
json::Value Engine::audioConfig(const json::Value& body) {
  const auto named = [](const json::Value* device) { return device && !device->isNull() && !(device->isBool() && !device->asBool()) && !(device->isString() && (device->asString() == "none" || device->asString().empty())); };
  const auto id = [](const json::Value* device) { return device->isString() ? device->asString() : std::string("default"); };
  const json::Value *external = body.find("externalInput"), *timecode = body.find("timecodeInput");
  std::string error;
  // externalInput: an input device id or "default"; null closes it.
  if (external) {
    if (!named(external)) external_.stop();
    else if ((!external_.running() || external_.device() != id(external)) && !external_.start(id(external), &error)) throw ipc::CommandError("External audio input: " + error);
  }
  // timecodeInput: { device, channel (0 first), fps ("auto" or a rate) } or null.
  if (timecode) {
    timecodeInput_.stop();
    const json::Value* device = timecode->isObject() ? timecode->find("device") : nullptr;
    {
      std::lock_guard lock(timecode_.mutex);
      timecode_.on = named(device);
      timecode_.offline = options_.testMode;
      timecode_.samples = 0;
      const json::Value *channel = timecode->isObject() ? timecode->find("channel") : nullptr, *fps = timecode->isObject() ? timecode->find("fps") : nullptr;
      timecode_.channel = channel && channel->isNumber() ? std::clamp(static_cast<int>(channel->asNumber()), 0, 31) : 0;
      timecode_.clock = {};
      timecode_.clock.settings.fps = fps && fps->isNumber() ? fps->asNumber() : 0;
      timecode_.decoder = std::make_unique<logic::LtcDecoder>(audio::kSampleRate);
      timecode_.decoder->onFrame = [this](const logic::LtcFrame& f) {
        timecode_.clock.message(false, {double(f.hours), double(f.minutes), double(f.seconds), double(f.frames), f.sampleTime}, f.fps, f.dropFrame, f.userBits, f.reverse, audio::kSampleRate, timecode_.samples / audio::kSampleRate);
      };
      timecode_.decoder->onLoss = [this] { timecode_.clock.message(true, {}, 0, false, 0, false, audio::kSampleRate, timecode_.samples / audio::kSampleRate); };
    }
    timecodeInput_.setListener([this](const float* samples, std::size_t frames, int channels) { readTimecode(samples, frames, channels); });
    if (named(device) && !(options_.testMode && id(device) == "test") && !timecodeInput_.start(id(device), &error)) {
      std::lock_guard lock(timecode_.mutex);
      timecode_.on = false;
      throw ipc::CommandError("Timecode input: " + error);
    }
  }
  json::Object reply{{"externalInput", external_.running() ? json::Value(external_.deviceName()) : json::Value()}, {"timecodeInput", timecodeInput_.running() ? json::Value(timecodeInput_.deviceName()) : json::Value()}};
  const json::Value* device = body.find("outputDevice");
  if (!device && (external || timecode)) { reply["active"] = audioOutput_.running(); return reply; }
  if (!named(device)) {
    audioOutput_.stop();
    reply["active"] = false;
    return reply;
  }
  const json::Value* buffer = body.find("bufferFrames");
  const int frames = buffer && buffer->isNumber() ? static_cast<int>(std::clamp(buffer->asNumber(), 128.0, 8192.0)) : 960;
  if (!audioOutput_.running()) mixer_.settle();
  if (!audioOutput_.start(id(device), [this](float* out, std::size_t n) { mixer_.render(out, n); }, frames, &error)) throw ipc::CommandError(error);
  reply["active"] = true;
  reply["device"] = audioOutput_.deviceName();
  reply["latency"] = audioOutput_.latency();
  reply["sampleRate"] = audio::kSampleRate;
  return reply;
}

// Sound arrives in blocks: between them the clock runs on for a moment.
double Engine::TimecodeReader::now(double wall) const {
  return samples / audio::kSampleRate + (offline ? 0 : std::clamp(wall - heardAt, 0.0, 0.5));
}

void Engine::readTimecode(const float* samples, std::size_t frames, int channels) {
  std::lock_guard lock(timecode_.mutex);
  if (!timecode_.on || !timecode_.decoder) return;
  const auto channel = static_cast<std::size_t>(std::min(timecode_.channel, channels - 1));
  std::vector<float> one(frames);
  for (std::size_t i = 0; i < frames; ++i) one[i] = samples[i * static_cast<std::size_t>(channels) + channel];
  const double start = timecode_.samples;
  timecode_.samples += static_cast<double>(frames);
  timecode_.heardAt = platform::now();
  timecode_.decoder->process(one.data(), frames, start);
  timecode_.decoder->checkLoss(timecode_.samples);
}

// { locked, seconds, label, fps, rate }, or null without a timecode input.
json::Value Engine::timecodeState(double now) {
  std::lock_guard lock(timecode_.mutex);
  if (!timecode_.on) return {};
  logic::TimecodeClock::Snapshot state;
  timecode_.clock.state(timecode_.now(now), state);
  return json::Object{{"locked", state.locked}, {"seconds", state.seconds}, {"label", state.timecode}, {"fps", state.fps}, {"rate", state.rate}};
}

// live.sources: what live clips and the audio inputs can open. Nothing is opened.
json::Value Engine::liveSources() {
  const auto pairs = [](const std::vector<std::pair<std::string, std::string>>& list) {
    json::Array out;
    for (const auto& [id, name] : list) out.push_back(json::Object{{"id", id}, {"name", name}});
    return out;
  };
  json::Object reply{{"audioInputs", pairs(audio::AudioInput::devices())}, {"audioOutputs", pairs(audio::AudioOutput::devices())}};
#ifdef PRISM_HAS_GPU
  reply["cameras"] = pairs(media::cameras());
  reply["displays"] = displaysJson();
  json::Array spout, ndi;
  for (const std::string& name : media::spoutSenders()) spout.push_back(name);
  for (const auto& [name, address] : output::ndiSources()) ndi.push_back(name);
  reply["spout"] = spout;
  reply["ndi"] = ndi;
  std::string problem;
  output::loadNdi(&problem);
  reply["ndiError"] = problem.empty() ? json::Value() : json::Value(problem);
#endif
  return reply;
}

json::Value Engine::dmxOutput(const json::Value& body) {
  std::lock_guard lock(mutex_);
  const json::Value* enabled = body.find("enabled");
  const json::Value* config = body.find("config");
  if ((enabled && enabled->isBool() && !enabled->asBool()) || !config || !config->isObject()) {
    if (dmxSender_) dmxSender_->stop();
    dmxSender_.reset();
    dmxSampler_.clear();
    dmxConfig_ = json::Value();
    return json::Value(json::Object{{"active", false}});
  }
  const json::Value normalized = output::normalizeDmxConfig(*config);
  auto text = [&](const char* key, const json::Value& fallback) {
    const json::Value* value = body.find(key);
    const json::Value& chosen = value && !value->isNull() ? *value : fallback;
    return chosen.isString() ? chosen.asString() : std::string();
  };
  auto number = [&](const char* key, const json::Value& fallback) {
    const json::Value* value = body.find(key);
    const json::Value& chosen = value && !value->isNull() ? *value : fallback;
    return chosen.isNumber() ? chosen.asNumber() : 0.0;
  };
  output::DmxSender::Options options;
  options.protocol = text("protocol", *normalized.find("protocol"));
  options.host = text("host", *normalized.find("host"));
  options.port = static_cast<int>(number("port", *normalized.find("port")));
  options.rate = number("rate", *normalized.find("rate"));
  if (options.host == "255.255.255.255" && options.protocol == "artnet") options.host.clear();
  const bool same = dmxSender_ && dmxSender_->active() && dmxSender_->options().protocol == options.protocol && dmxSender_->options().port == options.port &&
                    dmxSender_->options().rate == options.rate && (dmxSender_->options().host == options.host);
  if (!same) {
    std::unique_ptr<output::DmxSender> sender;
    try {
      sender = std::make_unique<output::DmxSender>(options);
      sender->start();
    } catch (const std::exception& problem) {
      throw ipc::CommandError(std::string("DMX output: ") + problem.what());
    }
    if (dmxSender_) dmxSender_->stop();
    dmxSender_ = std::move(sender);
  }
  dmxConfig_ = normalized;
  dmxConfigChanged_ = true;
  lastDmxSample_ = -1;
  return json::Value(json::Object{{"active", true}, {"protocol", options.protocol}, {"port", options.port}, {"rate", options.rate}});
}

void Engine::postEvent(protocol::Event type, json::Value body) {
  std::function<void()> waker;
  {
    std::lock_guard lock(eventMutex_);
    events_.push_back({static_cast<std::uint16_t>(type), json::serialize(body)});
    while (events_.size() > kMaxEvents) { events_.pop_front(); ++droppedEvents_; }
    waker = eventWaker_;
  }
  if (waker) waker();
}

std::vector<protocol::Message> Engine::takeEvents() {
  std::lock_guard lock(eventMutex_);
  std::vector<protocol::Message> out(events_.begin(), events_.end());
  events_.clear();
  return out;
}

void Engine::setEventWaker(std::function<void()> waker) {
  std::lock_guard lock(eventMutex_);
  eventWaker_ = std::move(waker);
}

// dmx.input { enabled?, protocol?, port?, bindAddress?, universes?,
// maxPacketsPerSecond?, pollReply?, reuseAddr?, multicast? }: starts (or
// restarts) Art-Net / sACN input with DmxReceiver's options, or stops it.
// Changed frames arrive as dmx.input events, ArtPolls as dmx.poll.
json::Value Engine::dmxInput(const json::Value& body) {
  const json::Value* enabled = body.find("enabled");
  std::unique_ptr<output::DmxReceiver> previous;
  {
    std::lock_guard lock(mutex_);
    previous = std::move(dmxReceiver_);
  }
  if (previous) previous->stop();
  if (enabled && enabled->isBool() && !enabled->asBool()) return json::Value(json::Object{{"active", false}});
  json::Object options = body.isObject() ? body.asObject() : json::Object{};
  options.erase("enabled");
  options.erase("id");
  std::unique_ptr<output::DmxReceiver> receiver;
  std::string protocol;
  try {
    protocol = output::DmxInput(json::Value(options)).protocol();
    output::DmxReceiver::Events events;
    events.dmx = [this, protocol](const output::DmxInput::Dmx& dmx) {
      postEvent(protocol::Event::DmxInput, json::Object{{"universe", dmx.universe}, {"length", static_cast<double>(dmx.length)},
                                                         {"data", protocol::base64Encode(dmx.data.data(), dmx.length)}, {"source", dmx.source},
                                                         {"sequence", dmx.sequence}, {"priority", dmx.priority}, {"protocol", protocol}});
    };
    events.poll = [this](const std::string& source, int port) { postEvent(protocol::Event::DmxPoll, json::Object{{"source", source}, {"port", port}}); };
    events.error = [this](const std::string& message) { postEvent(protocol::Event::Error, json::Object{{"key", "dmx-input:" + message}, {"message", message}}); };
    receiver = std::make_unique<output::DmxReceiver>(json::Value(options), std::move(events));
    receiver->start();
  } catch (const std::exception& problem) {
    throw ipc::CommandError(std::string("DMX input: ") + problem.what());
  }
  const int port = receiver->boundPort();
  std::lock_guard lock(mutex_);
  dmxReceiver_ = std::move(receiver);
  return json::Value(json::Object{{"active", true}, {"protocol", protocol}, {"port", port}});
}

json::Value Engine::dmxInputState() const {
  const auto s = dmxReceiver_->stats();
  return json::Object{{"active", dmxReceiver_->active()}, {"received", double(s.received)}, {"rejected", double(s.rejected)}, {"ignored", double(s.ignored)}, {"emitted", double(s.emitted)}};
}

// prolink.start { number?, name?, ports?, bindAddress?, lookups?, interfaces? }:
// joins the Pro DJ Link network as a virtual CDJ (ProLink in
// reference/node/prolink.cjs). Replies with the first snapshot.
json::Value Engine::prolinkStart(const json::Value& body) {
  prolinkStop();
  std::unique_ptr<logic::ProLinkClient> client;
  try {
    client = std::make_unique<logic::ProLinkClient>(body, [this](const logic::ProLinkState::Event& event) {
      using Kind = logic::ProLinkState::Event::Kind;
      if (event.kind == Kind::State) postEvent(protocol::Event::ProLinkState, event.body);
      else if (event.kind == Kind::Beat) postEvent(protocol::Event::ProLinkBeat, event.body);
      else if (event.kind == Kind::Warning) {
        const json::Value* message = event.body.find("message");
        const std::string text = message && message->isString() ? message->asString() : "";
        postEvent(protocol::Event::Error, json::Object{{"key", "prolink:" + text}, {"message", text}});
      }
    });
    client->start();
  } catch (const std::exception& problem) {
    throw ipc::CommandError(std::string("Pro DJ Link: ") + problem.what());
  }
  std::lock_guard lock(mutex_);
  prolink_ = std::move(client);
  return prolink_->snapshot();
}

// osc.input { enabled?, port? (7000), bindAddress? }: an OSC receiver; each
// message arrives as an osc.message event { address, args, source, port }.
json::Value Engine::oscInput(const json::Value& body) {
  std::unique_ptr<logic::OscReceiver> previous;
  {
    std::lock_guard lock(mutex_);
    previous = std::move(osc_);
  }
  if (previous) previous->stop();
  const json::Value* enabled = body.find("enabled");
  if (enabled && enabled->isBool() && !enabled->asBool()) return json::Value(json::Object{{"active", false}});
  const json::Value* port = body.find("port");
  const json::Value* bind = body.find("bindAddress");
  std::unique_ptr<logic::OscReceiver> receiver;
  try {
    receiver = std::make_unique<logic::OscReceiver>(port && port->isNumber() ? static_cast<int>(port->asNumber()) : 7000, bind && bind->isString() ? bind->asString() : "0.0.0.0",
                                                    [this](const json::Value& message, const std::string& source, int from) {
                                                      json::Object event = message.asObject();
                                                      event["source"] = source;
                                                      event["port"] = from;
                                                      postEvent(protocol::Event::OscMessage, event);
                                                    });
    receiver->start();
  } catch (const std::exception& problem) {
    throw ipc::CommandError(std::string("OSC input: ") + problem.what());
  }
  const int bound = receiver->boundPort();
  std::lock_guard lock(mutex_);
  osc_ = std::move(receiver);
  return json::Value(json::Object{{"active", true}, {"port", bound}});
}

json::Value Engine::prolinkStop() {
  std::unique_ptr<logic::ProLinkClient> client;
  {
    std::lock_guard lock(mutex_);
    client = std::move(prolink_);
  }
  if (client) client->stop();
  return json::Value(json::Object{{"running", false}});
}

// snapshot { path, kind?: "output", transparent? }: the last finished frame as
// a PNG written atomically to `path` (LiveEngine.capturePNG: opaque output,
// or the composition before master opacity, un-premultiplied, with
// transparent). Electron chooses the path; the reply repeats it with the size.
json::Value Engine::snapshot(const json::Value& body) {
  const json::Value* kind = body.find("kind");
  const bool clip = kind && kind->isString() && kind->asString() == "clip";
  if (kind && !kind->isNull() && !clip && !(kind->isString() && kind->asString() == "output")) throw ipc::CommandError("Unknown snapshot type.");
  const json::Value* pathValue = body.find("path");
  if (!pathValue || !pathValue->isString()) throw ipc::CommandError("\"path\" is required.");
  const std::string path = pathValue->asString();
  const std::filesystem::path target = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size()));
  std::string extension = target.extension().string();
  for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (!target.is_absolute() || extension != ".png") throw ipc::CommandError("The snapshot path must be an absolute .png path.");
#ifndef PRISM_HAS_GPU
  throw ipc::CommandError(gpuError_.empty() ? "No GPU device." : gpuError_);
#else
  std::unique_lock lock(mutex_);
  if (!device_ || lost_ || !compositor_ || !readComposition_ || !compositor_->output()) throw ipc::CommandError("Wait for a rendered frame before taking a snapshot.");
  // kind "clip": { clipId, time }, once its media is there (at most two seconds).
  const gpu::Texture* clipFrame = nullptr;
  if (clip) {
    const json::Value *id = body.find("clipId"), *time = body.find("time");
    if (!id || !id->isString()) throw ipc::CommandError("A clip snapshot needs \"clipId\".");
    for (int attempt = 0; attempt < 100 && !clipFrame; ++attempt) {
      if (attempt) {
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        lock.lock();
        if (!device_ || lost_ || !compositor_) throw ipc::CommandError("The GPU device was lost.");
      }
      clipFrame = compositor_->clipPicture(id->asString(), time && time->isNumber() ? time->asNumber() : 0, lastFrameTime_);
    }
    if (!clipFrame) throw ipc::CommandError("That clip has no picture.");
  }
  const json::Value* transparentValue = body.find("transparent");
  const bool transparent = clip || (transparentValue && transparentValue->isBool() && transparentValue->asBool());
  const gpu::Texture* frame = clip ? clipFrame : transparent ? compositor_->finished() : compositor_->output();
  if (!frame) throw ipc::CommandError("Wait for a rendered frame before taking a snapshot.");
  const std::uint32_t width = frame->width(), height = frame->height();
  if (static_cast<std::uint64_t>(width) * height > 16'777'216) throw ipc::CommandError("Snapshot exceeds the current 16 megapixel limit.");
  const std::vector<std::uint8_t> pixels = pixelsOf(*frame, lock);
  lock.unlock();  // encoding the PNG takes a while
  std::vector<std::uint8_t> rgba(pixels.size());
  const std::size_t stride = static_cast<std::size_t>(width) * 4;
  for (std::uint32_t y = 0; y < height; ++y)
    for (std::size_t x = 0; x < stride; x += 4) {
      const std::size_t source = (height - 1 - y) * stride + x, destination = y * stride + x;
      const std::uint8_t alpha = transparent ? pixels[source + 3] : 255;
      rgba[destination + 3] = alpha;
      for (std::size_t channel = 0; channel < 3; ++channel)
        rgba[destination + channel] = transparent && alpha > 0 ? static_cast<std::uint8_t>(std::min(255.0, std::floor(pixels[source + channel] * 255.0 / alpha + 0.5))) : pixels[source + channel];
    }
  try {
    std::error_code ignored;
    std::filesystem::create_directories(target.parent_path(), ignored);
    media::writeFileAtomic(path, media::encodePng(width, height, rgba));
  } catch (const std::exception& problem) {
    throw ipc::CommandError(problem.what());
  }
  return json::Object{{"path", path}, {"width", static_cast<double>(width)}, {"height", static_cast<double>(height)}};
#endif
}

#ifdef PRISM_HAS_GPU
json::Value Engine::outputOpen(const json::Value& body, bool open) {
  std::lock_guard lock(mutex_);
  const json::Value* list = body.find("screens");
  if (list && list->isString() && list->asString() == "all") {
    allScreens_ = open;
    openScreens_.clear();
    dismissed_.clear();
  } else if (list && list->isArray()) {
    for (const json::Value& id : list->asArray()) {
      if (!id.isString()) continue;
      dismissed_.erase(id.asString());
      if (open) openScreens_.insert(id.asString());
      else openScreens_.erase(id.asString());
    }
  } else {
    throw ipc::CommandError("\"screens\" must be a list of screen ids or \"all\".");
  }
  if (!open) {
    std::vector<std::string> gone;
    for (const auto& [id, screen] : screens_) if (!allScreens_ && !openScreens_.count(id)) gone.push_back(id);
    for (const std::string& id : gone) dropScreen(id);
  }
  json::Array ids;
  for (const auto& id : openScreens_) ids.push_back(id);
  return json::Object{{"all", allScreens_}, {"screens", ids}};
}

json::Value Engine::outputOptions(const json::Value& body) {
  std::lock_guard lock(mutex_);
  auto flag = [&](const char* key) { const json::Value* v = body.find(key); return v && v->isBool() && v->asBool(); };
  outputOptions_.testCard = flag("testCard");
  outputOptions_.identify = flag("identify");
  outputOptions_.showFPS = flag("showFPS");
  outputOptions_.showInfo = flag("showInfo");
  return json::Object{};
}

output::DisplayWindows& Engine::windows() {
  if (!windows_)
    windows_ = std::make_unique<output::DisplayWindows>(options_.hiddenOutputs || options_.testMode,
                                                        [this] { postEvent(protocol::Event::DisplaysChanged, json::Object{{"displays", displaysJson()}}); });
  return *windows_;
}

// What presents into a window goes before the window.
void Engine::dropScreen(const std::string& id) {
  const auto found = screens_.find(id);
  if (found == screens_.end()) return;
  const bool window = found->second.kind == "display";
  screens_.erase(found);
  if (window && windows_) windows_->close(id);
}

json::Value Engine::displaysJson() {
  json::Array out;
  for (const output::Display& d : output::listDisplays())
    out.push_back(json::Object{{"id", d.id}, {"label", d.label}, {"x", d.x}, {"y", d.y}, {"width", d.width}, {"height", d.height},
                               {"refreshRate", d.refreshRate}, {"scale", d.scale}, {"primary", d.primary}});
  return out;
}

// OutputWindows.present() and ShareOutputs.present(): each open, enabled screen of
// project.advancedOutput renders through its own mapper from the composition
// and the layer/group caches, then goes to its window or sender.
void Engine::presentScreens(double now) {
  if (windows_)
    for (const std::string& id : windows_->takeClosed()) {
      dismissed_.insert(id);
      dropScreen(id);
      postEvent(protocol::Event::OutputClosed, json::Object{{"screenId", id}, {"reason", "user"}});
    }
  // Virtual screens and previews nobody has asked for in two seconds or so.
  for (auto* kept : {&virtuals_, &previews_}) std::erase_if(*kept, [this](const auto& item) { return item.second.at + 120 < frame_; });
  if (!allScreens_ && openScreens_.empty() && screens_.empty()) return;
  const json::Value& project = compositor_->project();
  const json::Value* advanced = project.find("advancedOutput");
  const json::Value* list = advanced && advanced->isObject() ? advanced->find("screens") : nullptr;
  std::set<std::string> seen;
  if (list && list->isArray()) {
    for (const json::Value& screen : list->asArray()) {
      const json::Value* idValue = screen.find("id");
      const json::Value* device = screen.find("device");
      const json::Value* enabled = screen.find("enabled");
      if (!idValue || !idValue->isString() || !device || !device->isObject() || (enabled && enabled->isBool() && !enabled->asBool())) continue;
      const std::string id = idValue->asString();
      if ((!allScreens_ && !openScreens_.count(id)) || dismissed_.count(id)) continue;
      const json::Value* typeValue = device->find("type");
      const std::string kind = typeValue && typeValue->isString() ? typeValue->asString() : "virtual";
      if (kind != "spout" && kind != "display" && kind != "ndi") continue;
      const json::Value* nameValue = device->find("name");
      const json::Value* screenName = screen.find("name");
      const std::string name = nameValue && nameValue->isString() && !nameValue->asString().empty() ? nameValue->asString() : screenName && screenName->isString() ? screenName->asString() : id;
      seen.insert(id);
      if (const auto old = screens_.find(id); old != screens_.end() && old->second.kind != kind) dropScreen(id);
      ScreenOutput& out = screens_[id];
      out.kind = kind;
      try {
        if (kind == "spout" && (!out.spout || out.name != name)) out.spout = std::make_unique<output::SpoutSender>(*device_, name);
        if (kind == "ndi" && (!out.ndi || out.name != name) && (out.name != name || now >= out.ndiRetry)) {
          out.ndiReadback.reset();
          out.ndi.reset();
          out.ndiRetry = now + 5;
          out.name = name;
          out.ndi = std::make_unique<output::NdiSender>(name);
        }
        out.name = name;
        if (kind == "display") {
          const json::Value* display = device->find("displayId");
          const auto size = [&](const char* key, int fallback) { const json::Value* v = device->find(key); return v && v->isNumber() ? static_cast<int>(v->asNumber()) : fallback; };
          const output::WindowRequest request{id, "PrismVJ - " + name, display && display->isString() ? display->asString() : "", size("width", 1280), size("height", 720)};
          if (!(request == out.request)) { windows().place(request); out.request = request; }
        }
        std::map<std::string, ScreenOutput*> path;
        mapScreen(screen, id, out, now, path);
        if (out.spout && out.spout->send(*out.mapper->output())) out.sent++;
        if (out.ndi) {
          const gpu::Texture& picture = *out.mapper->output();
          if (options_.testMode) out.ndi->send(device_->readPixels(picture, 0, 0, picture.width(), picture.height()), picture.width(), picture.height(), fps_);
          else {
            if (!out.ndiReadback) out.ndiReadback = ndiReadback(*out.ndi);
            out.ndiReadback->pump();
            out.ndiReadback->push(picture, now);
          }
          out.sent++;
        }
        // The window appears a moment after it was asked for.
        if (const auto window = kind == "display" ? windows().state(id) : std::nullopt) {
          if (!out.window || out.handle != window->window) { out.window = std::make_unique<output::WindowPresenter>(*device_, window->window); out.handle = window->window; }
          if (out.window->present(*out.mapper->output(), window->width, window->height)) out.sent++;
          else { out.held++; heldBack_ = true; }
        }
      } catch (const std::exception& problem) {
        compositorErrors_.push_back("screen:" + id + ": " + problem.what());
      }
    }
  }
  std::vector<std::string> gone;
  for (const auto& [id, screen] : screens_) if (!seen.count(id)) gone.push_back(id);
  for (const std::string& id : gone) dropScreen(id);
}

const json::Value* Engine::projectScreen(const std::string& id) const {
  const json::Value* advanced = compositor_ ? compositor_->project().find("advancedOutput") : nullptr;
  const json::Value* list = advanced && advanced->isObject() ? advanced->find("screens") : nullptr;
  if (list && list->isArray())
    for (const json::Value& screen : list->asArray())
      if (const json::Value* value = screen.find("id"); value && value->isString() && value->asString() == id) return &screen;
  return nullptr;
}

const gpu::Texture* Engine::virtualScreen(const std::string& id, double now, std::map<std::string, ScreenOutput*>& path) {
  const json::Value* screen = projectScreen(id);
  const json::Value* device = screen ? screen->find("device") : nullptr;
  const json::Value* type = device && device->isObject() ? device->find("type") : nullptr;
  const json::Value* enabled = screen ? screen->find("enabled") : nullptr;
  if (!type || !type->isString() || type->asString() != "virtual" || (enabled && enabled->isBool() && !enabled->asBool())) return nullptr;
  // One inside itself: what it showed last.
  if (const auto found = path.find(id); found != path.end()) return found->second->mapper->output();
  ScreenOutput& out = virtuals_[id];
  // Several screens of this frame may use it.
  if (out.at != frame_ + 1) mapScreen(*screen, id, out, now, path);
  return out.mapper ? out.mapper->output() : nullptr;
}

void Engine::mapScreen(const json::Value& screen, const std::string& id, ScreenOutput& out, double now, std::map<std::string, ScreenOutput*>& path) {
  if (!out.mapper) out.mapper = std::make_unique<output::OutputMapper>(*device_);
  path[id] = &out;
  out.mapper->setSource("composition", compositor_->output(), 1);
  if (const json::Value* slices = screen.find("slices"); slices && slices->isArray())
    for (const json::Value& slice : slices->asArray()) {
      const json::Value* input = slice.find("input");
      const json::Value* source = input ? input->find("source") : nullptr;
      if (!source || !source->isString()) continue;
      const std::string& routed = source->asString();
      const gpu::Texture* texture = nullptr;
      if (routed.rfind("screen:", 0) == 0) texture = virtualScreen(routed.substr(7), now, path);
      else if (routed.rfind("layer:", 0) == 0 || routed.rfind("group:", 0) == 0) texture = compositor_->cached(routed.substr(6));
      else continue;
      if (texture) out.mapper->setSource(routed, texture, 1); else out.mapper->removeSource(routed);
    }
  path.erase(id);
  const json::Value* name = screen.find("name");
  output::OutputMapper::Options options = outputOptions_;
  options.time = now;
  options.fps = fps_;
  options.label = name && name->isString() ? name->asString() : id;
  options.renderer = "Direct3D 11 (" + device_->adapter() + ")";
  out.drawn = out.mapper->render(screen, options);
  for (const auto& key : out.mapper->takeErrors()) compositorErrors_.push_back("screen:" + id + ":" + key);
  out.frames++;
  out.at = frame_ + 1;
}

// output.preview { screen, width, height }: what a screen shows, open or not,
// scaled to fit, as base64 RGBA with the top row first (the output editor).
json::Value Engine::outputPreview(const json::Value& body) {
  std::unique_lock lock(mutex_);
  const json::Value* idValue = body.find("screen");
  if (!idValue || !idValue->isString()) throw ipc::CommandError("\"screen\" is required.");
  const std::string& id = idValue->asString();
  if (!device_ || lost_ || !compositor_ || !readComposition_ || !compositor_->output()) throw ipc::CommandError("Nothing has been rendered yet.");
  const json::Value* screen = projectScreen(id);
  if (!screen) throw ipc::CommandError("There is no screen \"" + id + "\".");
  ScreenOutput* out = nullptr;
  if (const auto open = screens_.find(id); open != screens_.end() && open->second.at == frame_ + 1) out = &open->second;
  else {
    out = &previews_[id];
    std::map<std::string, ScreenOutput*> path;
    mapScreen(*screen, id, *out, lastFrameTime_, path);
  }
  return smallPicture(*out->mapper->output(), body, lock);
}

// clip.preview { clipId, time, width, height }: one clip with its effects, as
// the clip bank's thumbnails and the preview monitor show it, playing or not.
// With { effect } instead: the composition through that effect.
// Refused while its media is not decoded yet.
json::Value Engine::clipPreview(const json::Value& body) {
  std::unique_lock lock(mutex_);
  const json::Value *id = body.find("clipId"), *time = body.find("time");
  const json::Value* effect = body.find("effect");
  if (!effect && (!id || !id->isString())) throw ipc::CommandError("\"clipId\" is required.");
  if (!device_ || lost_ || !compositor_ || !readComposition_ || !compositor_->output()) throw ipc::CommandError("Nothing has been rendered yet.");
  // A clip that plays is shown where it plays: elsewhere would send its movie there and back.
  const auto playing = effect ? std::nullopt : playingAt(id->asString());
  const gpu::Texture* picture = effect ? compositor_->effectPicture(*effect) : compositor_->clipPicture(id->asString(), playing ? *playing : time && time->isNumber() ? time->asNumber() : 0, lastFrameTime_);
  if (!picture) throw ipc::CommandError("That clip has no picture yet.");
  return smallPicture(*picture, body, lock);
}

std::optional<double> Engine::playingAt(const std::string& clipId) const {
  if (shownVoices_.isArray())
    for (const json::Value& voice : shownVoices_.asArray()) {
      const json::Value *id = voice.find("clipId"), *time = voice.find("time");
      if (id && id->isString() && id->asString() == clipId && time && time->isNumber()) return time->asNumber();
    }
  return std::nullopt;
}

void Engine::postMonitorFrame(const char* view, const output::MonitorFrame& frame, double now) {
  char handle[32];
  std::snprintf(handle, sizeof handle, "0x%llx", static_cast<unsigned long long>(frame.handle));
  postEvent(protocol::Event::MonitorFrame, json::Object{{"view", view}, {"slot", static_cast<double>(frame.slot)}, {"handle", std::string(handle)},
                                                         {"width", static_cast<double>(frame.width)}, {"height", static_cast<double>(frame.height)},
                                                         {"format", "rgba"}, {"stamp", now}});
}

// monitor.subscribe { view: "preview", transport: "texture", clipId | effect,
// idle?, width, height, check?, maxRate? }: again for every change; neither a
// clip nor an effect clears it.
json::Value Engine::subscribePreview(const json::Value& body) {
  const json::Value* transport = body.find("transport");
  if (!transport || !transport->isString() || transport->asString() != "texture") throw ipc::CommandError("The preview view needs \"transport\": \"texture\".");
  if (!options_.parentPid) throw ipc::CommandError("Shared monitor frames need --parent.");
  if (!device_ || !compositor_) throw ipc::CommandError("No GPU device: " + gpuError_);
  const auto number = [&](const char* key, double fallback, double low, double high) { const json::Value* v = body.find(key); return v && v->isNumber() ? std::clamp(v->asNumber(), low, high) : fallback; };
  const json::Value *id = body.find("clipId"), *effect = body.find("effect");
  const std::string clipId = id && id->isString() ? id->asString() : "";
  if (!preview_.on || clipId != preview_.clipId) preview_.since = -1;  // a clip that does not play starts over
  preview_.on = true;
  preview_.blank = false;
  preview_.clipId = clipId;
  preview_.effect = effect ? *effect : json::Value();
  const json::Value* idle = body.find("idle");
  preview_.idle = !idle || !idle->isBool() || idle->asBool();
  preview_.width = static_cast<std::uint32_t>(number("width", 640, 16, 1920));
  preview_.height = static_cast<std::uint32_t>(number("height", 360, 16, 1080));
  preview_.check = number("check", 8, 1, 256);
  preview_.pace = {number("maxRate", 30, 1, 240), -1};
  compositor_->watch(preview_.effect.isObject() ? "" : clipId);
  return json::Object{{"view", "preview"}, {"transport", "texture"}, {"maxRate", preview_.pace.maxRate}};
}

void Engine::previewToMonitor(double now) {
  if (preview_.monitor) preview_.monitor->pump();
  if (!preview_.on || !preview_.pace.ready(now, options_.frameRate)) return;
  const gpu::Texture* picture = nullptr;
  if (preview_.effect.isObject()) picture = compositor_->effectPicture(preview_.effect);
  else if (!preview_.clipId.empty() && !(picture = compositor_->watched())) {
    if (preview_.since < 0) preview_.since = now;
    const auto playing = playingAt(preview_.clipId);  // on a layer that is not shown
    if (playing) picture = compositor_->clipPicture(preview_.clipId, *playing, now);
    else if (preview_.idle) picture = compositor_->idlePicture(preview_.clipId, now - preview_.since);
  }
  if (!picture && preview_.blank) return;
  static const char* const kChecked = R"(#version 300 es
precision highp float;
in vec2 uv;
out vec4 frag;
uniform sampler2D uImage;
uniform vec2 uSize;
uniform float uCheck;
uniform float uShown;
void main() {
  vec2 at = floor(vec2(uv.x, 1.0 - uv.y) * uSize / uCheck);
  vec4 top = texture(uImage, uv) * uShown;
  frag = vec4(top.rgb + (1.0 - top.a) * vec3(mod(at.x + at.y, 2.0) < 0.5 ? 0.2118 : 0.0), 1.0);
}
)";
  if (!preview_.picture || preview_.picture->width() != preview_.width || preview_.picture->height() != preview_.height) preview_.picture = device_->createTexture(preview_.width, preview_.height);
  device_->draw(program(gpu::kFullscreenVertexShader, kChecked, gpu::Filter::Linear), *preview_.picture,
                {{"uSize", {static_cast<double>(preview_.width), static_cast<double>(preview_.height)}}, {"uCheck", {preview_.check}}, {"uShown", {picture ? 1.0 : 0.0}}}, {{"uImage", picture ? picture : compositor_->output()}});
  if (!preview_.monitor) preview_.monitor = std::make_unique<output::SharedMonitor>(*device_, options_.parentPid);
  if (!preview_.monitor->publish(*preview_.picture, [this, now](const output::MonitorFrame& drawn) { postMonitorFrame("preview", drawn, now); })) return;
  preview_.blank = !picture;
  preview_.pace.sent(now);
}

// audio.waveform { path }: 256 peaks of a file's sound as base64 bytes, or
// { pending: true } while it is being decoded; ask again then. Two at a time.
json::Value Engine::audioWaveform(const json::Value& body) {
  const json::Value* path = body.find("path");
  if (!path || !path->isString()) throw ipc::CommandError("\"path\" is required.");
  const json::Value pending = json::Object{{"pending", true}};
  std::shared_future<std::vector<std::uint8_t>> result;
  {
    std::lock_guard lock(mutex_);
    auto found = waveforms_.find(path->asString());
    if (found == waveforms_.end()) {
      const auto working = std::count_if(waveforms_.begin(), waveforms_.end(), [](const auto& item) { return item.second.wait_for(std::chrono::seconds(0)) != std::future_status::ready; });
      if (working >= 2) return pending;
      if (waveforms_.size() > 500) waveforms_.clear();
      found = waveforms_.emplace(path->asString(), std::async(std::launch::async, [file = path->asString()] { return audio::AudioTrack::load(file).peaks(256); }).share()).first;
    }
    result = found->second;
  }
  if (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return pending;
  try {
    const std::vector<std::uint8_t>& peaks = result.get();
    return json::Object{{"peaks", protocol::base64Encode(peaks.data(), peaks.size())}};
  } catch (const std::exception& problem) {
    throw ipc::CommandError(problem.what());
  }
}

std::vector<std::uint8_t> Engine::pixelsOf(const gpu::Texture& picture, std::unique_lock<platform::FairMutex>& lock, std::shared_ptr<gpu::Readback> readback) {
  if (options_.testMode) return device_->readPixels(picture, 0, 0, picture.width(), picture.height());
  // Waiting for the GPU with the lock held stopped the frames for 7-15 ms.
  if (!readback) readback = std::make_shared<gpu::Readback>(*device_, 1);
  if (!readback->push(picture, 0)) throw ipc::CommandError("The picture before this one is still on its way.");
  for (const double deadline = platform::now() + 2; platform::now() < deadline;) {
    lock.unlock();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    lock.lock();
    if (!device_ || lost_) break;
    if (auto ready = readback->pop()) return std::move(ready->pixels);
  }
  throw ipc::CommandError("The picture did not come back from the GPU.");
}

// A picture scaled to fit width x height (default 640 x 360).
json::Value Engine::smallPicture(const gpu::Texture& picture, const json::Value& body, std::unique_lock<platform::FairMutex>& lock) {
  const auto size = [&](const char* key, double fallback) { const json::Value* v = body.find(key); return v && v->isNumber() ? std::clamp(v->asNumber(), 16.0, 1920.0) : fallback; };
  const double scale = std::min({1.0, size("width", 640) / picture.width(), size("height", 360) / picture.height()});
  const auto width = static_cast<std::uint32_t>(std::max(1.0, std::round(picture.width() * scale))), height = static_cast<std::uint32_t>(std::max(1.0, std::round(picture.height() * scale)));
  if (smalls_.size() > 8) smalls_.clear();  // the panels were resized
  Small& small = smalls_[{width, height}];
  if (!small.texture) small = {device_->createTexture(width, height), std::make_shared<gpu::Readback>(*device_, 1)};
  device_->draw(program(catalog_->vertexShader(), catalog_->pass("copy"), gpu::Filter::Linear), *small.texture, {{"uOpacity", {1}}, {"uOpaque", {1}}}, {{"uImage", &picture}});
  std::vector<std::uint8_t> pixels;
  try {
    pixels = pixelsOf(*small.texture, lock, small.readback);
  } catch (const ipc::CommandError&) {
    smalls_.erase({width, height});  // with the picture that may still come
    throw;
  }
  lock.unlock();
  // Top row first.
  const std::size_t stride = static_cast<std::size_t>(width) * 4;
  for (std::uint32_t y = 0; y < height / 2; ++y) std::swap_ranges(pixels.begin() + static_cast<std::ptrdiff_t>(y * stride), pixels.begin() + static_cast<std::ptrdiff_t>((y + 1) * stride), pixels.begin() + static_cast<std::ptrdiff_t>((height - 1 - y) * stride));
  return json::Object{{"width", static_cast<double>(width)}, {"height", static_cast<double>(height)}, {"pixels", protocol::base64Encode(pixels.data(), pixels.size())}};
}

// record.start { path, format?, fps?, audio? }: the program and its sound to
// a movie from the next frame on. One at a time.
json::Value Engine::recordStart(const json::Value& body) {
#ifndef PRISM_HAS_FFMPEG
  (void)body;
  throw ipc::CommandError("This engine was built without FFmpeg, so it cannot record.");
#else
  std::unique_lock lock(mutex_);
  if (recorder_ || recorderOpening_) throw ipc::CommandError("A recording is already running.");
  if (!compositor_ || lost_ || !readComposition_ || !compositor_->output()) throw ipc::CommandError("Wait for a rendered frame before recording.");
  const auto text = [&](const char* key, const std::string& fallback) { const json::Value* v = body.find(key); return v && v->isString() ? v->asString() : fallback; };
  media::RecorderOptions options;
  options.path = text("path", "");
  options.format = text("format", "h264");
  const std::filesystem::path target(std::u8string(reinterpret_cast<const char8_t*>(options.path.data()), options.path.size()));
  const char* extension = media::Recorder::extension(options.format);
  if (!extension) throw ipc::CommandError("Unknown recording format.");
  std::string given = target.extension().string();
  for (char& letter : given) letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
  if (!target.is_absolute() || given != extension) throw ipc::CommandError(std::string("The recording path must be an absolute ") + extension + " path.");
  if (const json::Value* fps = body.find("fps"); fps && fps->isNumber()) options.fps = std::clamp(fps->asNumber(), 1.0, 240.0);
  if (const json::Value* audio = body.find("audio"); audio && audio->isBool()) options.audio = audio->asBool();
  options.width = compositor_->output()->width();
  options.height = compositor_->output()->height();
  // The file and the encoder open while the frames go on.
  std::shared_ptr<media::Recorder> recorder;
  std::string failure;
  recorderOpening_ = true;
  gpu::Device* device = device_.get();
  std::unique_ptr<gpu::Readback> readback;
  lock.unlock();
  try {
    recorder = std::make_shared<media::Recorder>(options);
  } catch (const std::exception& problem) {
    failure = problem.what();
  }
  lock.lock();
  // The pictures' way back, created before the first frame needs it.
  if (recorder && device_.get() == device && !lost_) {
    readback = recordReadback(recorder);
    lock.unlock();
    readback->reserve(options.width, options.height);
    lock.lock();
    if (device_.get() != device || lost_) readback.reset();
  }
  recorderOpening_ = false;
  if (!recorder) throw ipc::CommandError(failure);
  recorder_ = std::move(recorder);
  recordReadback_ = std::move(readback);
  recordingPath_ = options.path;
  recordingFps_ = options.fps;
  recordingStart_ = -1;
  recordNext_ = 0;
  if (!audioOutput_.running()) mixer_.settle();  // the recording runs the mix then
  return json::Object{{"path", recordingPath_}, {"width", static_cast<double>(options.width)}, {"height", static_cast<double>(options.height)}, {"fps", options.fps}};
#endif
}

// record.stop {}: replies at once; record.finished comes when the file is complete.
json::Value Engine::recordStop() {
  std::unique_lock lock(mutex_);
  if (!recorder_ || recorderStopping_) throw ipc::CommandError("Nothing is being recorded.");
#ifdef PRISM_HAS_GPU
  // The last pictures arrive in a frame or two; the frames go on meanwhile.
  if (!options_.testMode) {
    recorderStopping_ = true;
    mixer_.setListener(nullptr);
    for (int wait = 0; wait < 250 && recorder_ && recordReadback_ && !recordReadback_->empty() && !lost_; ++wait) {
      lock.unlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      lock.lock();
      collectRecording(false);
    }
    recorderStopping_ = false;
    if (!recorder_) return json::Object{{"path", recordingPath_}};  // it failed meanwhile and has said so
  }
#endif
  collectRecording(true);
  finishRecording(std::move(recorder_));
  recorder_.reset();
  return json::Object{{"path", recordingPath_}};
}

void Engine::finishRecording(std::shared_ptr<media::Recorder> recorder) {
  mixer_.setListener(nullptr);
#ifdef PRISM_HAS_FFMPEG
  finishing_.start([this, recorder = std::move(recorder)] {
    const media::Recorder::Result result = recorder->finish();
    postEvent(protocol::Event::RecordFinished, json::Object{{"path", result.path}, {"frames", static_cast<double>(result.frames)}, {"dropped", static_cast<double>(result.dropped)},
                                                            {"seconds", result.seconds}, {"error", result.error.empty() ? json::Value() : json::Value(result.error)}});
  });
#else
  (void)recorder;
#endif
}

#if defined(PRISM_HAS_GPU) && defined(PRISM_HAS_FFMPEG)
std::unique_ptr<gpu::Readback> Engine::recordReadback(std::shared_ptr<media::Recorder> recorder) {
  return std::make_unique<gpu::Readback>(*device_, 8, [recorder = std::move(recorder)](const std::uint8_t* rows, std::size_t pitch, const gpu::Readback::Picture& about) {
    recorder->video(gpu::Readback::Picture::packed(rows, pitch, about.width, about.height, recorder->spare()), about.width, about.height, about.index);
  });
}
#endif

#ifdef PRISM_HAS_GPU
std::unique_ptr<gpu::Readback> Engine::ndiReadback(output::NdiSender& sender) {
  return std::make_unique<gpu::Readback>(*device_, 4, [&sender, fps = options_.frameRate](const std::uint8_t* rows, std::size_t pitch, const gpu::Readback::Picture& about) {
    sender.send(gpu::Readback::Picture::packed(rows, pitch, about.width, about.height), about.width, about.height, fps);
  });
}
#endif

void Engine::recordFrame(double now) {
#ifndef PRISM_HAS_FFMPEG
  (void)now;
#else
  if (!recorder_ || recorderStopping_) return;
  if (!recorder_->error().empty()) { recordReadback_.reset(); finishRecording(std::move(recorder_)); recorder_.reset(); return; }
  if (recordingStart_ < 0) {
    recordingStart_ = now;
    mixer_.setListener([recorder = recorder_](const float* samples, std::size_t frames) { recorder->audio(samples, frames); });
  }
  const double elapsed = now - recordingStart_;
  // Without a sound device nothing else runs the mix.
  if (!audioOutput_.running()) {
    const auto wanted = static_cast<std::int64_t>(std::llround(elapsed * audio::kSampleRate));
    std::vector<float> block(2 * 4800);
    while (static_cast<std::int64_t>(recorder_->audioFrames()) < wanted) {
      const auto frames = static_cast<std::size_t>(std::min<std::int64_t>(4800, wanted - static_cast<std::int64_t>(recorder_->audioFrames())));
      const std::uint64_t before = recorder_->audioFrames();
      mixer_.render(block.data(), frames);
      if (recorder_->audioFrames() == before) break;  // recording without sound
    }
  }
  const auto index = static_cast<std::int64_t>(std::floor(elapsed * recordingFps_ + 0.5));
  collectRecording(false);
  if (index < recordNext_) return;
  recordNext_ = index + 1;
  if (!recordReadback_) recordReadback_ = recordReadback(recorder_);
  if (recordReadback_->push(*compositor_->output(), now, index)) return;
  // Every slot is on its way: wait for one rather than lose one.
  recordReadback_->pump(gpu::Readback::Wait::OneSlot);
  recordReadback_->push(*compositor_->output(), now, index);
#endif
}

void Engine::collectRecording(bool all) {
#if defined(PRISM_HAS_GPU) && defined(PRISM_HAS_FFMPEG)
  if (!recordReadback_ || !recorder_) return;
  try {
    recordReadback_->pump(all ? gpu::Readback::Wait::All : gpu::Readback::Wait::None);
  } catch (const std::exception& problem) {
    compositorErrors_.push_back(std::string("record:") + problem.what());
  }
  if (all) recordReadback_.reset();
#else
  (void)all;
#endif
}

void* Engine::displayWindow() const {
  if (windows_)
    for (const auto& [id, screen] : screens_)
      if (const auto window = windows_->state(id); window && window->visible) return window->window;
  return nullptr;
}

json::Value Engine::screensState() const {
  json::Object out;
  for (const auto& [id, screen] : screens_)
  {
    json::Object item{{"kind", screen.kind}, {"name", screen.name}, {"frames", static_cast<double>(screen.frames)}, {"sent", static_cast<double>(screen.sent)}, {"held", static_cast<double>(screen.held)}, {"drawn", screen.drawn}};
    if (const auto window = windows_ ? windows_->state(id) : std::nullopt)
      item["window"] = json::Object{{"width", window->width}, {"height", window->height}, {"fullscreen", window->fullscreen}, {"visible", window->visible}};
    out[id] = item;
  }
  return out;
}
#endif

void Engine::sendDmx(double now) {
#ifndef PRISM_HAS_GPU
  (void)now;
#else
  if (!dmxSender_ || !dmxConfig_.isObject() || !compositor_ || !compositor_->output()) return;
  // Sampling costs a readback, so it follows the sender's rate outside test mode.
  if (!options_.testMode && lastDmxSample_ >= 0 && now - lastDmxSample_ < 1.0 / dmxSender_->options().rate) return;
  const gpu::Texture& frame = *compositor_->output();
  const int width = static_cast<int>(frame.width()), height = static_cast<int>(frame.height());
  const auto rect = output::fixtureSampleRect(dmxConfig_, width, height);
  if (!rect) return;
  const auto [x, y, w, h] = *rect;
  // readPixels counts rows from the bottom, like WebGL; the region is in
  // composition pixels from the top (LiveEngine.readRegion).
  const std::vector<std::uint8_t> pixels = device_->readPixels(frame, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(height - y - h), static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
  try {
    const auto& universes = dmxSampler_.sample(pixels.data(), pixels.size(), w, h, dmxConfig_, dmxConfigChanged_, true,
                                               output::DmxRegion{static_cast<double>(x), static_cast<double>(y), static_cast<double>(w), static_cast<double>(h)});
    dmxConfigChanged_ = false;
    std::map<int, std::string> routes;
    for (const auto& [universe, host] : output::dmxUniverseRoutes(dmxConfig_)) routes[universe] = host;
    for (const auto& [universe, data] : universes) dmxSender_->send(universe, data.data(), data.size(), routes[universe]);
    dmxSamples_++;
    lastDmxSample_ = now;
  } catch (const std::exception& problem) {
    compositorErrors_.push_back(std::string("dmx:") + problem.what());
  }
#endif
}

json::Value Engine::dmxState() const {
  if (!dmxSender_) return json::Object{{"active", false}};
  const auto stats = dmxSender_->stats();
  return json::Object{{"active", dmxSender_->active()}, {"sent", static_cast<double>(stats.sent)}, {"keepAlive", static_cast<double>(stats.keepAlive)},
                      {"errors", static_cast<double>(stats.errors)}, {"samples", static_cast<double>(dmxSamples_)}, {"builds", static_cast<double>(dmxSampler_.stats().builds)}};
}

// What this frame's shaders and Audio Analysis hear.
void Engine::analyseAudio() {
#ifdef PRISM_HAS_GPU
  std::array<float, audio::kTapFrames> heard;
  external_.readTap(heard);
  analysis_.read(mixer_, &heard);
  if (!mixer_.clock()) { compositor_->setAudio({}, {}, {}); return; }  // nothing has played yet
  const auto& bins = analysis_.composition().bins();
  compositor_->setAudio(analysis_.levels(), analysis_.composition().wave(), {bins.begin(), bins.begin() + static_cast<std::ptrdiff_t>(bins.size() / 2)});
#endif
}

void Engine::publish(double now, float cpuMs) {
  if (!status_) return;
  status::Frame frame;
  frame.time = now;
  frame.frame = frame_;
  frame.fps = static_cast<float>(fps_);
  frame.cpuMs = cpuMs;
  frame.missedPresents = missed_;
#ifdef PRISM_HAS_GPU
  if (device_) frame.gpuMs = static_cast<float>(device_->gpuMs());
#endif
  json::Object tail;
  if (json::Value timecode = timecodeState(now); timecode.isObject()) tail["timecode"] = timecode;
  // Levels once something has been mixed (or an input is analysed): the master, then each layer.
  if (mixer_.clock() || external_.running()) {
    json::Array meters, spectra;
    const auto add = [&](const std::string& id, const audio::Meter& m) {
      if (frame.meters.size() >= status::kMaxMeters) return;
      frame.meters.push_back({m.peak[0], m.peak[1], m.rms[0], m.rms[1]});
      meters.push_back(id);
    };
    add("", mixer_.master());
    for (const auto& [id, meter] : mixer_.layers()) add(id, meter);
    for (const auto& [source, bands] : analysis_.spectra()) {
      frame.spectra.push_back(bands);
      spectra.push_back(source);
    }
    tail["meters"] = meters;
    tail["spectra"] = spectra;
  }
  if (!tail.empty()) frame.tail = json::serialize(tail);
  status_->write(frame);
}

void Engine::run(const std::atomic<bool>& stop) {
  using clock = std::chrono::steady_clock;
  const auto period = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / options_.frameRate));
  auto next = clock::now();
#ifdef _WIN32
  // Before encoders, decoders and other programs; it sleeps most of the time.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  const platform::MultimediaThread multimedia;
#ifdef PRISM_HAS_GPU
  {
    std::lock_guard lock(mutex_);
    displayClock_ = std::make_unique<output::DisplayClock>();
  }
#endif
  // Sleep alone wakes on the system tick, up to 15.6 ms late.
  const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
  while (!stop.load()) {
    wokenLate_ = std::max(0.0, std::chrono::duration<double>(clock::now() - next).count());
    // The time the frame was due, not the moment this thread woke: movies and
    // movement go on by the same step from each frame to the next.
    const double late = std::chrono::duration<double>(clock::now() - next).count();
    renderFrame(platform::now() - (late > 0 && late < 1 / options_.frameRate ? late : 0));
    next += period;
#ifdef PRISM_HAS_GPU
    if (displayClock_ && toDisplay_) {
      const double due = platform::now() + std::chrono::duration<double>(next - clock::now()).count();
      next += std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(output::towardsDisplay(due, 1 / options_.frameRate, displayClock_->refresh())));
    }
#endif
    const auto current = clock::now();
    if (next < current) next = current;  // a stall drops frames instead of bursting to catch up
#ifdef _WIN32
    if (timer && next > current) {
      LARGE_INTEGER due;
      due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(next - current).count() / 100;
      if (due.QuadPart < 0 && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) && WaitForSingleObject(timer, 1000) == WAIT_OBJECT_0) continue;
    }
#endif
    std::this_thread::sleep_until(next);
  }
#ifdef _WIN32
  if (timer) CloseHandle(timer);
#endif
}

#ifdef PRISM_HAS_GPU
namespace {
std::uint32_t dimension(const json::Value& body, const char* key) {
  const json::Value* value = body.find(key);
  if (!value || !value->isNumber() || value->asNumber() < 1 || value->asNumber() > 8192 || value->asNumber() != static_cast<std::uint32_t>(value->asNumber())) {
    throw ipc::CommandError(std::string("\"") + key + "\" must be an integer from 1 to 8192.");
  }
  return static_cast<std::uint32_t>(value->asNumber());
}

bool flag(const json::Value& body, const char* key) {
  const json::Value* value = body.find(key);
  return value && value->isBool() && value->asBool();
}

std::string text(const json::Value& body, const char* key, const char* fallback = nullptr) {
  const json::Value* value = body.find(key);
  if (!value || value->isNull()) {
    if (fallback) return fallback;
    throw ipc::CommandError(std::string("\"") + key + "\" is required.");
  }
  if (!value->isString()) throw ipc::CommandError(std::string("\"") + key + "\" must be a string.");
  return value->asString();
}
}  // namespace
#endif

// test.renderComponent with component "shader": one full-screen pass of a
// GLSL ES program with the given uniforms and input images. The blend,
// effect and source components build on this as milestones 1B and 1C land.
json::Value Engine::renderComponent(const json::Value& body) {
#ifdef PRISM_HAS_GPU
  std::lock_guard lock(mutex_);
  if (!device_) throw ipc::CommandError("No GPU device: " + gpuError_);
  const std::string component = text(body, "component");
  if (component == "isf") return renderIsf(body);
  if (component == "effect") return renderEffect(body);
  if (component == "source") return renderSource(body);
  if (component != "shader") throw ipc::CommandError("Component \"" + component + "\" is not implemented in this engine build.");
  const std::uint32_t width = dimension(body, "width"), height = dimension(body, "height");
  const std::string filterName = text(body, "filter", "linear");
  if (filterName != "linear" && filterName != "nearest") throw ipc::CommandError("\"filter\" must be \"linear\" or \"nearest\".");

  gpu::Program* compiled;
  try {
    compiled = &program(text(body, "vertex", gpu::kFullscreenVertexShader), text(body, "fragment"), filterName == "linear" ? gpu::Filter::Linear : gpu::Filter::Nearest);
  } catch (const gpu::TranslateError& problem) {
    throw ipc::CommandError(problem.what());
  }

  gpu::UniformValues uniforms;
  if (const json::Value* values = body.find("uniforms")) {
    if (!values->isObject()) throw ipc::CommandError("\"uniforms\" must be an object.");
    for (const auto& [name, value] : values->asObject()) {
      std::vector<double> numbers;
      auto add = [&](const json::Value& item) {
        if (item.isNumber()) numbers.push_back(item.asNumber());
        else if (item.isBool()) numbers.push_back(item.asBool() ? 1.0 : 0.0);
        else throw ipc::CommandError("Uniform \"" + name + "\" must be a number, a boolean or an array of them.");
      };
      if (value.isArray()) for (const auto& item : value.asArray()) add(item);
      else add(value);
      uniforms[name] = std::move(numbers);
    }
  }

  std::vector<std::unique_ptr<gpu::Texture>> inputs;
  gpu::TextureBindings textures;
  if (const json::Value* images = body.find("textures")) {
    if (!images->isObject()) throw ipc::CommandError("\"textures\" must be an object.");
    for (const auto& [name, image] : images->asObject()) {
      if (!image.isObject()) throw ipc::CommandError("Texture \"" + name + "\" must be { width, height, pixels }.");
      const std::uint32_t w = dimension(image, "width"), h = dimension(image, "height");
      std::vector<std::uint8_t> pixels;
      try {
        pixels = protocol::base64Decode(text(image, "pixels"));
      } catch (const std::runtime_error& problem) {
        throw ipc::CommandError("Texture \"" + name + "\": " + problem.what());
      }
      if (pixels.size() != static_cast<std::size_t>(w) * h * 4) throw ipc::CommandError("Texture \"" + name + "\" must hold width * height * 4 bytes.");
      inputs.push_back(device_->createTexture(w, h, pixels.data()));
      textures[name] = inputs.back().get();
    }
  }

  auto target = device_->createTexture(width, height);
  const double started = platform::now();
  device_->draw(*compiled, *target, uniforms, textures);
  readComposition_ = false;
  json::Object reply;
  if (spout_) {
    const double sending = platform::now();
    const bool sent = spout_->send(*target);
    reply["spout"] = json::Object{{"sent", sent}, {"ms", (platform::now() - sending) * 1000.0}};
  }
  if (const json::Value* monitor = body.find("monitor"); monitor && monitor->isBool() && monitor->asBool()) {
    if (!options_.parentPid) throw ipc::CommandError("Shared monitor frames need --parent.");
    try {
      if (!monitor_) monitor_ = std::make_unique<output::SharedMonitor>(*device_, options_.parentPid);
      const double publishing = platform::now();
      const output::MonitorFrame frame = monitor_->publishNow(*target);
      char handle[32];
      std::snprintf(handle, sizeof handle, "0x%llx", static_cast<unsigned long long>(frame.handle));
      reply["monitor"] = json::Object{{"slot", static_cast<double>(frame.slot)}, {"handle", std::string(handle)}, {"width", static_cast<double>(frame.width)},
                                      {"height", static_cast<double>(frame.height)}, {"format", std::string("rgba")}, {"ms", (platform::now() - publishing) * 1000.0}};
    } catch (const std::runtime_error& problem) {
      throw ipc::CommandError(problem.what());
    }
  }
  const std::vector<std::uint8_t> pixels = device_->readPixels(*target, 0, 0, width, height);
  reply["width"] = static_cast<double>(width);
  reply["height"] = static_cast<double>(height);
  // "ring": true sends the pixels through the frame ring instead of the pipe.
  if (wantsRing(body)) {
    const int slot = ring_->write(pixels.data(), width, height, platform::now(), ++ringFrame_);
    if (slot < 0) throw ipc::CommandError("The frame is larger than a frame ring slot.");
    reply["ring"] = json::Object{{"slot", static_cast<double>(slot)}, {"frame", static_cast<double>(ringFrame_)}};
  } else {
    reply["pixels"] = protocol::base64Encode(pixels.data(), pixels.size());
  }
  reply["ms"] = (platform::now() - started) * 1000.0;
  lastFrame_ = std::move(target);
  return reply;
#else
  (void)body;
  throw ipc::CommandError(gpuError_);
#endif
}

#ifdef PRISM_HAS_GPU
bool Engine::asyncCompile() const { return options_.asyncCompile < 0 ? !options_.testMode : options_.asyncCompile == 1; }

void Engine::loseDevice() {
  if (lost_) return;
  if (compositor_ && compositor_->loaded()) pendingProject_ = compositor_->project();
  spoutName_ = spout_ ? spout_->name() : std::string();
  // Everything that holds GPU objects goes before the device.
  ringReadback_.reset();
  recordReadback_.reset();
  ndiReadback_.reset();
  mapper_.reset();
  screens_.clear();  // rebuilt on the next frame after a restore
  virtuals_.clear();
  previews_.clear();
  smalls_.clear();
  screenSources_.clear();
  spout_.reset();
  monitor_.reset();
  preview_.monitor.reset();
  preview_.picture.reset();
  preview_.blank = false;
  compositor_.reset();
  lastFrame_.reset();
  programs_.clear();
  programOrder_.clear();
  readComposition_ = false;
  device_.reset();
  lost_ = true;
  compositorErrors_.push_back("device-lost");
}

void Engine::restoreDevice() {
  if (!lost_) return;
  device_ = gpu::Device::create(options_.adapter);
  device_->setShaderCache(options_.shaderCache);
  if (catalog_) {
    compositor_ = std::make_unique<Compositor>(*device_, *catalog_, asyncCompile());
    compositor_->setMixer(&mixer_);
        compositor_->setMaxMedia(options_.maxMedia);
        compositor_->setHardwareVideo(hardwareVideo());
    if (pendingProject_.isObject()) compositor_->load(pendingProject_);
  }
  if (!spoutName_.empty()) spout_ = std::make_unique<output::SpoutSender>(*device_, spoutName_);
  pendingProject_ = json::Value();
  lost_ = false;
}

void Engine::requireCompositor() {
  if (lost_) throw ipc::CommandError("The GPU device is lost.");
  if (!device_) throw ipc::CommandError("No GPU device: " + gpuError_);
  if (!compositor_) throw ipc::CommandError("No catalog: " + catalogError_);
}

bool Engine::wantsRing(const json::Value& body) const {
  if (!flag(body, "ring")) return false;
  if (!ring_) throw ipc::CommandError("\"ring\" needs the engine started with --frames.");
  return true;
}

// An input image for test components: { color: [r, g, b, a] } (premultiplied,
// 0..1) fills it; { width, height, pixels } uploads RGBA8 rows, row 0 first.
std::unique_ptr<gpu::Texture> Engine::inputTexture(const json::Value& image, std::uint32_t width, std::uint32_t height) {
  if (const json::Value* color = image.find("color"); color && color->isArray() && color->asArray().size() == 4) {
    std::uint8_t rgba[4];
    for (int i = 0; i < 4; ++i) {
      const json::Value& channel = color->asArray()[i];
      rgba[i] = static_cast<std::uint8_t>(std::clamp(std::floor((channel.isNumber() ? channel.asNumber() : 0) * 255 + 0.5), 0.0, 255.0));
    }
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    for (std::size_t i = 0; i < pixels.size(); i += 4) std::copy(rgba, rgba + 4, pixels.begin() + static_cast<std::ptrdiff_t>(i));
    return device_->createTexture(width, height, pixels.data());
  }
  const std::uint32_t w = dimension(image, "width"), h = dimension(image, "height");
  const std::vector<std::uint8_t> pixels = protocol::base64Decode(text(image, "pixels"));
  if (pixels.size() != static_cast<std::size_t>(w) * h * 4) throw ipc::CommandError("An input image must hold width * height * 4 bytes.");
  return device_->createTexture(w, h, pixels.data());
}

// test.renderComponent with "effect": one catalog effect, its passes ping-ponging
// between two targets with uImage (the previous pass), uOriginal (the input)
// and uPrevious ("previous", or the input), as tests/fx-effects.webgl.test.mjs
// runs them. "compile": true only compiles every pass.
json::Value Engine::renderEffect(const json::Value& body) {
  if (!catalog_) throw ipc::CommandError("No catalog: " + catalogError_);
  const std::string id = text(body, "effect");  // "id" is the request id
  const EffectDefinition* definition = catalog_->effect(id);
  if (!definition || definition->kind != "shader") throw ipc::CommandError("\"" + id + "\" is not a catalog shader effect.");
  json::Array failures;
  std::vector<gpu::Program*> passes;
  for (std::size_t pass = 0; pass < definition->passes.size(); ++pass) {
    try {
      passes.push_back(&program(catalog_->vertexShader(), definition->passes[pass], gpu::Filter::Linear));
    } catch (const std::exception& problem) {
      failures.push_back(json::Object{{"pass", static_cast<double>(pass)}, {"log", std::string(problem.what()).substr(0, 2000)}});
    }
  }
  if (flag(body, "compile") || !failures.empty()) return json::Object{{"failures", failures}};
  const std::uint32_t width = dimension(body, "width"), height = dimension(body, "height");
  const json::Value* inputImage = body.find("input");
  if (!inputImage || !inputImage->isObject()) throw ipc::CommandError("\"input\" is required.");
  std::unique_ptr<gpu::Texture> input = inputTexture(*inputImage, width, height), previous;
  if (const json::Value* image = body.find("previous"); image && image->isObject()) previous = inputTexture(*image, width, height);
  std::unique_ptr<gpu::Texture> targets[2] = {device_->createTexture(width, height), device_->createTexture(width, height)};
  const json::Value* params = body.find("params");
  auto number = [&](const char* key, double fallback) { const json::Value* value = body.find(key); return value && value->isNumber() ? value->asNumber() : fallback; };
  std::vector<double> audio{0.5, 0.4, 0.3, 0.6};
  if (const json::Value* list = body.find("audio"); list && list->isArray() && list->asArray().size() == 4) {
    for (int i = 0; i < 4; ++i) audio[i] = list->asArray()[i].isNumber() ? list->asArray()[i].asNumber() : 0;
  }
  const gpu::Texture* source = input.get();
  for (std::size_t pass = 0; pass < passes.size(); ++pass) {
    gpu::Texture& target = *targets[pass % 2];
    gpu::UniformValues uniforms{{"uResolution", {static_cast<double>(width), static_cast<double>(height)}}, {"uAspect", {static_cast<double>(width) / height}},
                                {"uTime", {number("time", 1.37)}}, {"uBeat", {number("beat", 2.3)}}, {"uAudio", audio}, {"uPass", {static_cast<double>(pass)}}};
    for (const Param& param : definition->params) {
      if (param.type == "text" || param.uniform.empty()) continue;
      uniforms[param.uniform] = paramUniform(param, params && params->isObject() ? params->find(param.key) : nullptr);
    }
    device_->draw(*passes[pass], target, uniforms, {{"uImage", source}, {"uOriginal", input.get()}, {"uPrevious", previous ? previous.get() : input.get()}});
    source = &target;
  }
  const std::vector<std::uint8_t> pixels = device_->readPixels(*source, 0, 0, width, height);
  return json::Object{{"failures", failures}, {"width", static_cast<double>(width)}, {"height", static_cast<double>(height)},
                      {"pixels", protocol::base64Encode(pixels.data(), pixels.size())}};
}

// test.renderComponent with "source": one catalog shader source with the
// standard inputs (uResolution, uAspect, uTime, uBeat, uAudio) and its params.
json::Value Engine::renderSource(const json::Value& body) {
  if (!catalog_) throw ipc::CommandError("No catalog: " + catalogError_);
  const std::string id = text(body, "source");
  const SourceDefinition* definition = catalog_->source(id);
  if (!definition || definition->kind != "shader") throw ipc::CommandError("\"" + id + "\" is not a catalog shader source.");
  gpu::Program* compiled = nullptr;
  try {
    compiled = &program(catalog_->vertexShader(), definition->fragment, gpu::Filter::Linear);
  } catch (const std::exception& problem) {
    return json::Object{{"error", std::string(problem.what()).substr(0, 2000)}};
  }
  const std::uint32_t width = dimension(body, "width"), height = dimension(body, "height");
  auto number = [&](const char* key, double fallback) { const json::Value* value = body.find(key); return value && value->isNumber() ? value->asNumber() : fallback; };
  std::vector<double> audio{0, 0, 0, 0};
  if (const json::Value* list = body.find("audio"); list && list->isArray() && list->asArray().size() == 4) {
    for (int i = 0; i < 4; ++i) audio[i] = list->asArray()[i].isNumber() ? list->asArray()[i].asNumber() : 0;
  }
  const double time = number("time", 0);
  gpu::UniformValues uniforms{{"uResolution", {static_cast<double>(width), static_cast<double>(height)}}, {"uAspect", {static_cast<double>(width) / height}},
                              {"uTime", {time}}, {"uBeat", {number("beat", time * 2)}}, {"uAudio", audio}};
  const json::Value* params = body.find("params");
  for (const Param& param : definition->params) {
    if (param.type == "text" || param.uniform.empty()) continue;
    uniforms[param.uniform] = paramUniform(param, params && params->isObject() ? params->find(param.key) : nullptr);
  }
  auto target = device_->createTexture(width, height);
  device_->draw(*compiled, *target, uniforms, {});
  const std::vector<std::uint8_t> pixels = device_->readPixels(*target, 0, 0, width, height);
  return json::Object{{"width", static_cast<double>(width)}, {"height", static_cast<double>(height)}, {"pixels", protocol::base64Encode(pixels.data(), pixels.size())}};
}

// test.renderComponent with "isf": one frame of an ISF definition (the shape
// reference/fx/isf.js produces) through the engine's ISF host. "instance" keeps
// buffers and FRAMEINDEX across requests, as one effect would across frames.
json::Value Engine::renderIsf(const json::Value& body) {
  if (!compositor_) throw ipc::CommandError("No catalog: " + catalogError_);
  const json::Value* definition = body.find("definition");
  if (!definition || !definition->isObject() || !definition->find("isf")) throw ipc::CommandError("\"definition\" must be an ISF definition { id, params, isf }.");
  const std::uint32_t width = dimension(body, "width"), height = dimension(body, "height");
  std::unique_ptr<gpu::Texture> input, end;
  if (const json::Value* image = body.find("input"); image && image->isObject()) input = inputTexture(*image, width, height);
  if (const json::Value* image = body.find("end"); image && image->isObject()) end = inputTexture(*image, width, height);
  std::vector<std::uint8_t> wave, fft;
  if (const json::Value* audio = body.find("audio"); audio && audio->isObject()) {
    auto bytes = [](const json::Value* list, std::vector<std::uint8_t>& out) {
      if (!list || !list->isArray()) return;
      for (const auto& item : list->asArray()) out.push_back(static_cast<std::uint8_t>(std::clamp(item.isNumber() ? item.asNumber() : 0.0, 0.0, 255.0)));
    };
    bytes(audio->find("wave"), wave);
    bytes(audio->find("fft"), fft);
  }
  IsfRuntime& isf = compositor_->isf();
  isf.beginFrame();
  isf.setAudio(std::move(wave), std::move(fft));
  const json::Value* time = body.find("time");
  const json::Value* progress = body.find("progress");
  const gpu::Texture* output = isf.run("test:" + text(body, "instance", "instance"), *definition, {input.get(), input.get(), end.get(), nullptr}, body.find("params"),
                                       progress && progress->isNumber() ? progress->asNumber() : 0, time && time->isNumber() ? time->asNumber() : 0, width, height);
  isf.setAudio({}, {});
  json::Array errors;
  for (auto& key : compositor_->takeErrors()) errors.push_back(key);
  json::Object reply{{"errors", errors}};
  if (!output) { reply["pixels"] = json::Value(); return reply; }
  const std::vector<std::uint8_t> pixels = device_->readPixels(*output, 0, 0, width, height);
  reply["width"] = static_cast<double>(width);
  reply["height"] = static_cast<double>(height);
  reply["pixels"] = protocol::base64Encode(pixels.data(), pixels.size());
  return reply;
}

// test.renderScreen { screen, options?: { time, testCard, identify, showFPS,
// showInfo }, sources?: { <id>: { width, height, pixels (base64 RGBA),
// bottomUp?, premultiplied? } }, remove?: [ids] }: renders the screen and
// replies with its pixels in readPixels order. Sources stay set until removed
// (OutputMapper.setSource); "composition" defaults to the compositor output.
json::Value Engine::renderScreen(const json::Value& body) {
  std::lock_guard lock(mutex_);
  if (!device_ || lost_) throw ipc::CommandError(gpuError_.empty() ? "No GPU device." : gpuError_);
  const json::Value* screen = body.find("screen");
  if (!screen || !screen->isObject()) throw ipc::CommandError("\"screen\" is required.");
  json::Array errors;
  if (!mapper_) {
    try {
      mapper_ = std::make_unique<output::OutputMapper>(*device_);
    } catch (const std::exception& problem) {
      throw ipc::CommandError(std::string("Output mapper: ") + problem.what());
    }
  }
  if (const json::Value* remove = body.find("remove"); remove && remove->isArray())
    for (const json::Value& id : remove->asArray()) if (id.isString()) { mapper_->removeSource(id.asString()); screenSources_.erase(id.asString()); }
  if (const json::Value* sources = body.find("sources"); sources && sources->isObject()) {
    for (const auto& [id, source] : sources->asObject()) {
      const double width = source.find("width") && source.find("width")->isNumber() ? source.find("width")->asNumber() : 0;
      const double height = source.find("height") && source.find("height")->isNumber() ? source.find("height")->asNumber() : 0;
      const json::Value* pixels = source.find("pixels");
      std::vector<std::uint8_t> data = pixels && pixels->isString() ? protocol::base64Decode(pixels->asString()) : std::vector<std::uint8_t>{};
      if (width < 1 || height < 1 || width > 16384 || height > 16384 || width != std::floor(width) || height != std::floor(height) ||
          data.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        // _uploadRaw(): reported, and the source draws nothing.
        errors.push_back("Output source " + id + " has invalid pixel data (expected " + json::serialize(width) + "×" + json::serialize(height) + " RGBA bytes).");
        mapper_->removeSource(id);
        screenSources_.erase(id);
        continue;
      }
      auto& texture = screenSources_[id];
      // Same-size updates reuse the texture (OutputMapper._uploadRaw).
      if (texture && texture->width() == width && texture->height() == height) device_->update(*texture, data.data());
      else { texture = device_->createTexture(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), data.data()); screenAllocations_++; }
      const json::Value* bottomUp = source.find("bottomUp");
      const json::Value* premultiplied = source.find("premultiplied");
      const int flags = (bottomUp && bottomUp->isBool() && bottomUp->asBool() ? 1 : 0) | (premultiplied && premultiplied->isBool() && !premultiplied->asBool() ? 2 : 0);
      mapper_->setSource(id, texture.get(), flags);
    }
  }
  if (!screenSources_.count("composition") && compositor_ && readComposition_ && compositor_->output()) mapper_->setSource("composition", compositor_->output(), 1);
  output::OutputMapper::Options options;
  if (const json::Value* o = body.find("options"); o && o->isObject()) {
    const json::Value* time = o->find("time");
    options.time = time && time->isNumber() ? time->asNumber() : platform::now();
    auto flag = [&](const char* key) { const json::Value* v = o->find(key); return v && v->isBool() && v->asBool(); };
    options.testCard = flag("testCard");
    options.identify = flag("identify");
    options.showFPS = flag("showFPS");
    options.showInfo = flag("showInfo");
    auto string = [&](const char* key) { const json::Value* v = o->find(key); return v && v->isString() ? v->asString() : std::string(); };
    options.label = string("label");
    options.identifyColor = string("identifyColor");
    options.renderer = "Direct3D 11 (" + device_->adapter() + ")";
  } else {
    options.time = platform::now();
  }
  int drawn = 0;
  try {
    drawn = mapper_->render(*screen, options);
  } catch (const std::exception& problem) {
    errors.push_back(std::string("Output render failed: ") + problem.what());
  }
  for (const auto& key : mapper_->takeErrors()) errors.push_back(key);
  const gpu::Texture* output = mapper_->output();
  if (!output) throw ipc::CommandError("Output render failed.");
  const std::vector<std::uint8_t> pixels = device_->readPixels(*output, 0, 0, output->width(), output->height());
  const auto& stats = mapper_->stats();
  return json::Object{{"drawn", drawn}, {"width", static_cast<double>(output->width())}, {"height", static_cast<double>(output->height())},
                      {"pixels", protocol::base64Encode(pixels.data(), pixels.size())}, {"errors", errors}, {"ringTextures", static_cast<double>(mapper_->ringTextures())},
                      {"rings", mapper_->rings()},
                      {"stats", json::Object{{"slices", static_cast<double>(stats.slices)}, {"allocations", static_cast<double>(stats.allocations + screenAllocations_)}, {"copies", static_cast<double>(stats.copies)}}}};
}

// test.readPixels: a rectangle of the last rendered frame, in the frame ring
// (or inline as base64 without one), in the same order as LiveEngine.readPixels.
json::Value Engine::readPixels(const json::Value& body) {
  std::lock_guard lock(mutex_);
  if (lost_) throw ipc::CommandError("The GPU device is lost.");
  if (!device_) throw ipc::CommandError("No GPU device: " + gpuError_);
  // The compositor output as the opaque output canvas shows it, or with
  // "transparent" the composition before master opacity; after a
  // test.renderComponent, that component.
  const gpu::Texture* frame = lastFrame_.get();
  if (const json::Value* screen = body.find("screen"); screen && screen->isString()) {
    // What an output window shows, top row first; with "escape" it is then
    // closed as its user would close it.
    const auto found = screens_.find(screen->asString());
    if (found == screens_.end() || !found->second.window) throw ipc::CommandError("That screen has no window.");
    if (flag(body, "escape")) windows_->pressEscape(screen->asString());
    frame = found->second.window->shown();
  } else if (readComposition_ && compositor_) frame = flag(body, "transparent") ? compositor_->finished() : compositor_->output();
  if (!frame) throw ipc::CommandError("Nothing has been rendered yet.");
  auto number = [&](const char* key, std::uint32_t fallback) {
    const json::Value* value = body.find(key);
    if (!value || value->isNull()) return fallback;
    if (!value->isNumber() || value->asNumber() < 0 || value->asNumber() != static_cast<std::uint32_t>(value->asNumber())) throw ipc::CommandError(std::string("\"") + key + "\" must be a non-negative integer.");
    return static_cast<std::uint32_t>(value->asNumber());
  };
  const std::uint32_t x = number("x", 0), y = number("y", 0);
  const std::uint32_t width = number("width", frame->width() - std::min(x, frame->width()));
  const std::uint32_t height = number("height", frame->height() - std::min(y, frame->height()));
  if (!width || !height || x + width > frame->width() || y + height > frame->height()) throw ipc::CommandError("The rectangle is outside the frame.");
  const std::vector<std::uint8_t> pixels = device_->readPixels(*frame, x, y, width, height);
  json::Object reply{{"width", static_cast<double>(width)}, {"height", static_cast<double>(height)}};
  if (wantsRing(body)) {
    const int slot = ring_->write(pixels.data(), width, height, platform::now(), ++ringFrame_);
    if (slot < 0) throw ipc::CommandError("The rectangle is larger than a frame ring slot.");
    reply["ring"] = json::Object{{"slot", static_cast<double>(slot)}, {"frame", static_cast<double>(ringFrame_)}};
  } else {
    reply["pixels"] = protocol::base64Encode(pixels.data(), pixels.size());
  }
  return reply;
}

// share.config: { spout: { enabled, name }, ndi: {...} }. NDI is not built yet.
json::Value Engine::shareConfig(const json::Value& body) {
  std::lock_guard lock(mutex_);
  const json::Value* spout = body.find("spout");
  if (spout && !spout->isObject()) throw ipc::CommandError("\"spout\" must be { enabled, name }.");
  if (spout) {
    const json::Value* enabled = spout->find("enabled");
    if (!enabled || !enabled->isBool() || !enabled->asBool()) {
      spout_.reset();
    } else {
      if (!device_) throw ipc::CommandError("No GPU device: " + gpuError_);
      const std::string name = text(*spout, "name", "PrismVJ");
      if (!spout_ || spout_->name() != name) {
        spout_.reset();
        try {
          spout_ = std::make_unique<output::SpoutSender>(*device_, name);
        } catch (const std::runtime_error& problem) {
          throw ipc::CommandError(problem.what());
        }
      }
    }
  }
  if (const json::Value* ndi = body.find("ndi"); ndi && ndi->isObject()) {
    const json::Value* enabled = ndi->find("enabled");
    const std::string name = text(*ndi, "name", "PrismVJ");
    ndiReadback_.reset();  // it sends through the old one
    if (!enabled || !enabled->isBool() || !enabled->asBool()) ndi_.reset();
    else if (!ndi_ || ndi_->name() != name) {
      ndi_.reset();
      try {
        ndi_ = std::make_unique<output::NdiSender>(name);
      } catch (const std::runtime_error& problem) {
        throw ipc::CommandError(problem.what());
      }
    }
  }
  return json::Object{{"spout", spout_ ? json::Value(spout_->name()) : json::Value()}, {"ndi", ndi_ ? json::Value(ndi_->name()) : json::Value()}};
}

gpu::Program& Engine::program(const std::string& vertex, const std::string& fragment, gpu::Filter filter) {
  const std::string key = std::to_string(static_cast<int>(filter)) + '\0' + vertex + '\0' + fragment;
  if (const auto found = programs_.find(key); found != programs_.end()) {
    programOrder_.splice(programOrder_.end(), programOrder_, found->second.second);
    return *found->second.first;
  }
  auto compiled = device_->createProgram(vertex, fragment, filter);
  constexpr std::size_t kMaxPrograms = 256;
  if (programs_.size() >= kMaxPrograms) {
    programs_.erase(programOrder_.front());
    programOrder_.pop_front();
  }
  programOrder_.push_back(key);
  auto& entry = programs_[key];
  entry = {std::move(compiled), std::prev(programOrder_.end())};
  return *entry.first;
}
#endif

}  // namespace prism::core
