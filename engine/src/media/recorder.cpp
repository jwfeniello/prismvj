#include "media/recorder.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace prism::media {

namespace {
constexpr int kSampleRate = 48000;
constexpr std::size_t kMaxQueuedBytes = 256u * 1024 * 1024;
constexpr std::size_t kSpares = 12;  // frames on their way while the encoder starts
std::string averror(int code) {
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof text);
  return text;
}
void check(int code, const char* what) {
  if (code < 0) throw std::runtime_error(std::string(what) + ": " + averror(code));
}
std::filesystem::path utf8(const std::string& path) { return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size())); }
std::string text(const std::filesystem::path& path) { const auto s = path.u8string(); return {reinterpret_cast<const char*>(s.data()), s.size()}; }
}  // namespace

const char* Recorder::extension(const std::string& format) {
  return format == "h264" ? ".mp4" : format == "prores" || format == "hap" ? ".mov" : nullptr;
}

struct Recorder::Impl {
  struct Item {
    bool isVideo = false;
    std::vector<std::uint8_t> pixels;
    std::uint32_t width = 0, height = 0;
    std::int64_t index = 0;
    std::vector<float> samples;
  };

  RecorderOptions options;
  std::filesystem::path target, temporary;
  AVFormatContext* format = nullptr;
  AVCodecContext *video = nullptr, *sound = nullptr;
  AVStream *videoStream = nullptr, *soundStream = nullptr;
  AVFrame *picture = nullptr, *block = nullptr;
  AVPacket* packet = nullptr;
  SwsContext* scale = nullptr;
  std::vector<float> pending;  // samples short of an encoder block
  std::int64_t soundPts = 0, written = 0;  // written: the next frame number to encode
  bool header = false;

  mutable std::mutex mutex;
  std::condition_variable wake;
  std::deque<Item> queue;
  std::size_t queuedBytes = 0;
  std::vector<std::vector<std::uint8_t>> spares;
  std::int64_t next = 0;
  std::uint64_t received = 0, dropped = 0, frames = 0;
  std::string failure;
  bool ending = false, finished = false;
  std::thread worker;

  ~Impl() {
    sws_freeContext(scale);
    av_packet_free(&packet);
    av_frame_free(&picture);
    av_frame_free(&block);
    avcodec_free_context(&video);
    avcodec_free_context(&sound);
    if (format) {
      if (format->pb) avio_closep(&format->pb);
      avformat_free_context(format);
    }
  }

  void openVideo() {
    const bool h264 = options.format == "h264", hap = options.format == "hap";
    const AVCodec* codec = nullptr;
    if (h264) {
      codec = avcodec_find_encoder_by_name("libx264");
      if (!codec) codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    } else codec = avcodec_find_encoder_by_name(hap ? "hap" : "prores_ks");
    if (!codec) throw std::runtime_error("This FFmpeg has no encoder for " + options.format + ".");
    video = avcodec_alloc_context3(codec);
    // Whole chroma samples (H.264, ProRes) or blocks (HAP); the picture is scaled by at most a few pixels.
    const int unit = hap ? 4 : 2;
    video->width = std::max(unit, static_cast<int>(options.width) / unit * unit);
    video->height = std::max(unit, static_cast<int>(options.height) / unit * unit);
    video->pix_fmt = hap ? AV_PIX_FMT_RGBA : h264 ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_YUV422P10LE;
    const AVRational rate = av_d2q(options.fps, 100100);
    video->time_base = av_inv_q(rate);
    video->framerate = rate;
    video->sample_aspect_ratio = {1, 1};
    video->thread_count = 0;
    if (!hap) {
      video->color_range = AVCOL_RANGE_MPEG;
      video->colorspace = AVCOL_SPC_BT709;
      video->color_primaries = AVCOL_PRI_BT709;
      video->color_trc = AVCOL_TRC_BT709;
    }
    if (h264) {
      video->gop_size = static_cast<int>(std::lround(options.fps));
      if (std::string(codec->name) == "libx264") {
        av_opt_set(video->priv_data, "preset", "veryfast", 0);
        av_opt_set(video->priv_data, "crf", "18", 0);
      } else video->bit_rate = static_cast<std::int64_t>(std::clamp(double(video->width) * video->height * options.fps * 0.15, 2e6, 80e6));
    } else if (!hap) {
      av_opt_set(video->priv_data, "profile", "hq", 0);
      av_opt_set(video->priv_data, "vendor", "apl0", 0);
    }
    if (format->oformat->flags & AVFMT_GLOBALHEADER) video->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    check(avcodec_open2(video, codec, nullptr), "The video encoder does not start");
    videoStream = avformat_new_stream(format, nullptr);
    videoStream->time_base = video->time_base;
    videoStream->avg_frame_rate = rate;
    avcodec_parameters_from_context(videoStream->codecpar, video);
    picture = av_frame_alloc();
    picture->format = video->pix_fmt;
    picture->width = video->width;
    picture->height = video->height;
    picture->color_range = video->color_range;
    picture->colorspace = video->colorspace;
    check(av_frame_get_buffer(picture, 0), "Out of memory");
  }

  void openSound() {
    const bool aac = options.format == "h264";
    const AVCodec* codec = avcodec_find_encoder(aac ? AV_CODEC_ID_AAC : AV_CODEC_ID_PCM_S16LE);
    if (!codec) throw std::runtime_error("This FFmpeg has no sound encoder.");
    sound = avcodec_alloc_context3(codec);
    sound->sample_rate = kSampleRate;
    sound->sample_fmt = aac ? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_S16;
    av_channel_layout_default(&sound->ch_layout, 2);
    sound->time_base = {1, kSampleRate};
    if (aac) sound->bit_rate = 256000;
    if (format->oformat->flags & AVFMT_GLOBALHEADER) sound->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    check(avcodec_open2(sound, codec, nullptr), "The sound encoder does not start");
    soundStream = avformat_new_stream(format, nullptr);
    soundStream->time_base = sound->time_base;
    avcodec_parameters_from_context(soundStream->codecpar, sound);
    block = av_frame_alloc();
    block->format = sound->sample_fmt;
    block->nb_samples = sound->frame_size > 0 ? sound->frame_size : 1024;
    block->sample_rate = kSampleRate;
    av_channel_layout_copy(&block->ch_layout, &sound->ch_layout);
    check(av_frame_get_buffer(block, 0), "Out of memory");
  }

  void open() {
    const char* extension = Recorder::extension(options.format);
    if (!extension) throw std::runtime_error("Unknown recording format \"" + options.format + "\".");
    if (!options.width || !options.height) throw std::runtime_error("Nothing has been rendered yet.");
    options.fps = std::clamp(std::isfinite(options.fps) ? options.fps : 60.0, 1.0, 240.0);
    target = utf8(options.path);
    std::filesystem::create_directories(target.parent_path());
    temporary = target.parent_path() / ("." + text(target.filename()) + ".part");
    const std::string name = text(target.parent_path() / utf8("." + text(target.filename()) + ".part"));
    temporary = utf8(name);
    check(avformat_alloc_output_context2(&format, nullptr, extension + 1, name.c_str()), "Cannot write this kind of file");
    packet = av_packet_alloc();
    openVideo();
    if (options.audio) openSound();
    check(avio_open(&format->pb, name.c_str(), AVIO_FLAG_WRITE), "Cannot create the file");
    format->flags |= AVFMT_FLAG_FLUSH_PACKETS;  // each finished second reaches the disk
    AVDictionary* settings = nullptr;
    // Playable up to the last seconds even when the app does not get to finish it.
    if (av_opt_find(format->priv_data, "hybrid_fragmented", "movflags", 0, 0)) av_dict_set(&settings, "movflags", "+hybrid_fragmented+delay_moov", 0);  // delay_moov: picture and sound both start at 0
    const int result = avformat_write_header(format, &settings);
    av_dict_free(&settings);
    check(result, "Cannot start the file");
    header = true;
  }

  void drain(AVCodecContext* codec, AVStream* stream) {
    while (true) {
      const int got = avcodec_receive_packet(codec, packet);
      if (got == AVERROR(EAGAIN) || got == AVERROR_EOF) return;
      check(got, "Encoding failed");
      av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
      packet->stream_index = stream->index;
      check(av_interleaved_write_frame(format, packet), "Writing failed (is the disk full?)");
    }
  }

  void encodeVideo(const Item& item) {
    const auto send = [this](std::int64_t index) {
      picture->pts = index;
      check(avcodec_send_frame(video, picture), "Encoding failed");
      drain(video, videoStream);
      std::lock_guard lock(mutex);
      ++frames;
    };
    // Numbers that were skipped show the picture before them, up to ten seconds of it.
    if (written > 0 && item.index - written <= static_cast<std::int64_t>(options.fps * 10))
      for (std::int64_t index = written; index < item.index; ++index) send(index);
    check(av_frame_make_writable(picture), "Out of memory");
    scale = sws_getCachedContext(scale, static_cast<int>(item.width), static_cast<int>(item.height), AV_PIX_FMT_RGBA, video->width, video->height, video->pix_fmt, SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!scale) throw std::runtime_error("This picture size cannot be converted.");
    if (video->pix_fmt != AV_PIX_FMT_RGBA) {
      const int* table = sws_getCoefficients(SWS_CS_ITU709);
      sws_setColorspaceDetails(scale, table, 1, table, 0, 0, 1 << 16, 1 << 16);
    }
    // Bottom row first: read upwards from the last row.
    const int stride = static_cast<int>(item.width) * 4;
    const std::uint8_t* const source[4] = {item.pixels.data() + static_cast<std::size_t>(stride) * (item.height - 1), nullptr, nullptr, nullptr};
    const int strides[4] = {-stride, 0, 0, 0};
    sws_scale(scale, source, strides, 0, static_cast<int>(item.height), picture->data, picture->linesize);
    send(item.index);
    written = item.index + 1;
  }

  void encodeSound(const float* samples, std::size_t count) {
    check(av_frame_make_writable(block), "Out of memory");
    for (std::size_t i = 0; i < count; ++i)
      for (int channel = 0; channel < 2; ++channel) {
        const float value = std::clamp(samples[i * 2 + static_cast<std::size_t>(channel)], -1.0f, 1.0f);
        if (sound->sample_fmt == AV_SAMPLE_FMT_FLTP) reinterpret_cast<float*>(block->data[channel])[i] = value;
        else reinterpret_cast<std::int16_t*>(block->data[0])[i * 2 + static_cast<std::size_t>(channel)] = static_cast<std::int16_t>(std::lround(value * 32767));
      }
    const int full = block->nb_samples;
    block->nb_samples = static_cast<int>(count);
    block->pts = soundPts;
    soundPts += static_cast<std::int64_t>(count);
    const int sent = avcodec_send_frame(sound, block);
    block->nb_samples = full;
    check(sent, "Encoding the sound failed");
    drain(sound, soundStream);
  }

  void takeSound(const std::vector<float>& samples) {
    pending.insert(pending.end(), samples.begin(), samples.end());
    const auto size = static_cast<std::size_t>(block->nb_samples);
    std::size_t at = 0;
    for (; pending.size() - at >= size * 2; at += size * 2) encodeSound(pending.data() + at, size);
    pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(at));
  }

  void run() {
    try {
      while (true) {
        Item item;
        {
          std::unique_lock lock(mutex);
          wake.wait(lock, [this] { return ending || !queue.empty(); });
          if (queue.empty()) break;
          item = std::move(queue.front());
          queue.pop_front();
          queuedBytes -= item.pixels.size() + item.samples.size() * sizeof(float);
        }
        if (!item.isVideo) { takeSound(item.samples); continue; }
        encodeVideo(item);
        std::lock_guard lock(mutex);
        if (spares.size() < kSpares) spares.push_back(std::move(item.pixels));
      }
      if (sound && !pending.empty()) encodeSound(pending.data(), pending.size() / 2);
      for (auto [codec, stream] : {std::pair{video, videoStream}, {sound, soundStream}})
        if (codec) { avcodec_send_frame(codec, nullptr); drain(codec, stream); }
    } catch (const std::exception& problem) {
      std::lock_guard lock(mutex);
      failure = problem.what();
      queue.clear();
      queuedBytes = 0;
    }
  }
};

Recorder::Recorder(const RecorderOptions& options) : impl_(std::make_unique<Impl>()) {
  impl_->options = options;
  try {
    impl_->open();
  } catch (...) {
    if (impl_->format && impl_->format->pb) avio_closep(&impl_->format->pb);
    std::error_code ignored;
    if (!impl_->temporary.empty()) std::filesystem::remove(impl_->temporary, ignored);
    throw;
  }
  // Written to here: new memory is slow the first time it is touched.
  for (std::size_t i = 0; i < kSpares; ++i) impl_->spares.emplace_back(static_cast<std::size_t>(options.width) * options.height * 4, std::uint8_t{1});
  impl_->worker = std::thread([this] { impl_->run(); });
}

Recorder::~Recorder() { finish(); }

void Recorder::video(std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height, std::int64_t index) {
  Impl& d = *impl_;
  if (pixels.size() < static_cast<std::size_t>(width) * height * 4 || !width || !height) return;
  {
    std::lock_guard lock(d.mutex);
    if (d.ending || !d.failure.empty() || index < d.next) return;
    d.next = index + 1;
    if (d.queuedBytes + pixels.size() > kMaxQueuedBytes && !d.queue.empty()) { ++d.dropped; return; }
    d.queuedBytes += pixels.size();
    Impl::Item item;
    item.isVideo = true;
    item.pixels = std::move(pixels);
    item.width = width;
    item.height = height;
    item.index = index;
    d.queue.push_back(std::move(item));
  }
  d.wake.notify_one();
}

std::vector<std::uint8_t> Recorder::spare() {
  std::lock_guard lock(impl_->mutex);
  if (impl_->spares.empty()) return {};
  std::vector<std::uint8_t> buffer = std::move(impl_->spares.back());
  impl_->spares.pop_back();
  return buffer;
}

std::int64_t Recorder::nextIndex() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->next;
}

void Recorder::audio(const float* samples, std::size_t frames) {
  Impl& d = *impl_;
  if (!d.sound || !frames) return;
  {
    std::lock_guard lock(d.mutex);
    if (d.ending || !d.failure.empty()) return;
    d.received += frames;
    Impl::Item item;
    item.samples.assign(samples, samples + frames * 2);
    d.queuedBytes += item.samples.size() * sizeof(float);
    d.queue.push_back(std::move(item));
  }
  d.wake.notify_one();
}

std::uint64_t Recorder::audioFrames() const { std::lock_guard lock(impl_->mutex); return impl_->received; }
std::string Recorder::error() const { std::lock_guard lock(impl_->mutex); return impl_->failure; }
std::uint64_t Recorder::frames() const { std::lock_guard lock(impl_->mutex); return impl_->frames; }
std::uint64_t Recorder::dropped() const { std::lock_guard lock(impl_->mutex); return impl_->dropped; }

Recorder::Result Recorder::finish() {
  Impl& d = *impl_;
  Result result;
  result.path = d.options.path;
  if (d.finished) return result;
  d.finished = true;
  {
    std::lock_guard lock(d.mutex);
    d.ending = true;
  }
  d.wake.notify_one();
  if (d.worker.joinable()) d.worker.join();
  result.frames = d.frames;
  result.dropped = d.dropped;
  result.seconds = static_cast<double>(d.written) / d.options.fps;
  result.error = d.failure;
  if (d.header) {
    const int trailer = av_write_trailer(d.format);
    if (trailer < 0 && result.error.empty()) result.error = "Completing the file failed: " + averror(trailer);
  }
  if (d.format && d.format->pb) {
    const int closed = avio_closep(&d.format->pb);
    if (closed < 0 && result.error.empty()) result.error = "Writing failed: " + averror(closed);
  }
  std::error_code problem;
  if (!result.frames) {
    std::filesystem::remove(d.temporary, problem);
    if (result.error.empty()) result.error = "No frame was recorded.";
    return result;
  }
  // What was written before an error is kept under the name asked for.
  std::filesystem::rename(d.temporary, d.target, problem);
  if (problem) result.error = "The recording is in " + text(d.temporary) + ": " + problem.message();
  return result;
}

}  // namespace prism::media
