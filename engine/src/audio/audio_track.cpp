#include "audio/audio_track.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <stdexcept>

#ifdef PRISM_HAS_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#endif

namespace prism::audio {

#ifdef PRISM_HAS_FFMPEG
namespace {
std::string averror(int code) {
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof text);
  return text;
}
struct Closer {
  AVFormatContext* format = nullptr;
  AVCodecContext* codec = nullptr;
  SwrContext* resample = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  ~Closer() {
    av_frame_free(&frame);
    av_packet_free(&packet);
    swr_free(&resample);
    avcodec_free_context(&codec);
    avformat_close_input(&format);
  }
};
}  // namespace
#endif

AudioTrack AudioTrack::fromSamples(std::vector<std::int16_t> interleaved) {
  AudioTrack track;
  track.samples_ = std::move(interleaved);
  if (track.samples_.size() % 2) track.samples_.pop_back();
  return track;
}

#ifdef PRISM_HAS_FFMPEG
double AudioTrack::probe(const std::string& path) {
  Closer d;
  int result = avformat_open_input(&d.format, path.c_str(), nullptr, nullptr);
  if (result < 0) throw std::runtime_error("FFmpeg cannot open the audio: " + averror(result));
  if ((result = avformat_find_stream_info(d.format, nullptr)) < 0) throw std::runtime_error("FFmpeg cannot read the streams: " + averror(result));
  const int stream = av_find_best_stream(d.format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (stream < 0) throw std::runtime_error("The file has no audio stream.");
  const AVStream* audio = d.format->streams[stream];
  if (audio->duration != AV_NOPTS_VALUE) return static_cast<double>(audio->duration) * av_q2d(audio->time_base);
  return d.format->duration > 0 ? static_cast<double>(d.format->duration) / AV_TIME_BASE : 0;
}

AudioTrack AudioTrack::load(const std::string& path, double maxSeconds) {
  Closer d;
  int result = avformat_open_input(&d.format, path.c_str(), nullptr, nullptr);
  if (result < 0) throw std::runtime_error("FFmpeg cannot open the audio: " + averror(result));
  if ((result = avformat_find_stream_info(d.format, nullptr)) < 0) throw std::runtime_error("FFmpeg cannot read the streams: " + averror(result));
  const AVCodec* decoder = nullptr;
  const int stream = av_find_best_stream(d.format, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
  if (stream < 0 || !decoder) throw std::runtime_error("The file has no audio stream.");
  const AVStream* audio = d.format->streams[stream];
  if (audio->duration != AV_NOPTS_VALUE && static_cast<double>(audio->duration) * av_q2d(audio->time_base) > maxSeconds)
    throw std::runtime_error("The audio is longer than the engine plays for now.");
  d.codec = avcodec_alloc_context3(decoder);
  avcodec_parameters_to_context(d.codec, audio->codecpar);
  if ((result = avcodec_open2(d.codec, decoder, nullptr)) < 0) throw std::runtime_error("FFmpeg cannot open the audio decoder: " + averror(result));
  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  AVChannelLayout input = d.codec->ch_layout;
  if (input.nb_channels <= 0) av_channel_layout_default(&input, 2);
  if ((result = swr_alloc_set_opts2(&d.resample, &stereo, AV_SAMPLE_FMT_S16, kSampleRate, &input, d.codec->sample_fmt, d.codec->sample_rate, 0, nullptr)) < 0 ||
      (result = swr_init(d.resample)) < 0)
    throw std::runtime_error("FFmpeg cannot convert the audio: " + averror(result));
  d.packet = av_packet_alloc();
  d.frame = av_frame_alloc();
  AudioTrack track;
  const std::size_t limit = static_cast<std::size_t>(maxSeconds * kSampleRate) * 2;
  const auto convert = [&](const AVFrame* frame) {
    const int capacity = swr_get_out_samples(d.resample, frame ? frame->nb_samples : 0);
    if (capacity <= 0) return;
    const std::size_t at = track.samples_.size();
    track.samples_.resize(at + static_cast<std::size_t>(capacity) * 2);
    std::uint8_t* out = reinterpret_cast<std::uint8_t*>(track.samples_.data() + at);
    const int converted = swr_convert(d.resample, &out, capacity, frame ? const_cast<const std::uint8_t**>(frame->extended_data) : nullptr, frame ? frame->nb_samples : 0);
    track.samples_.resize(at + static_cast<std::size_t>(std::max(0, converted)) * 2);
    if (track.samples_.size() > limit) throw std::runtime_error("The audio is longer than the engine plays for now.");
  };
  const auto drain = [&] {
    while (avcodec_receive_frame(d.codec, d.frame) == 0) {
      convert(d.frame);
      av_frame_unref(d.frame);
    }
  };
  while (av_read_frame(d.format, d.packet) >= 0) {
    if (d.packet->stream_index == stream && avcodec_send_packet(d.codec, d.packet) >= 0) drain();
    av_packet_unref(d.packet);
  }
  avcodec_send_packet(d.codec, nullptr);
  drain();
  convert(nullptr);  // what the resampler still holds
  if (track.samples_.empty()) throw std::runtime_error("The audio stream has no samples.");
  return track;
}

#else
double AudioTrack::probe(const std::string&) { throw std::runtime_error("This engine was built without FFmpeg."); }
AudioTrack AudioTrack::load(const std::string&, double) { throw std::runtime_error("This engine was built without FFmpeg."); }
#endif

void AudioTrack::read(double frame, float& left, float& right) const {
  const double floor = std::floor(frame);
  const auto index = static_cast<long long>(floor);
  const long long count = static_cast<long long>(frames());
  if (index < 0 || index >= count) { left = right = 0; return; }
  const double t = frame - floor;
  const std::size_t a = static_cast<std::size_t>(index) * 2, b = index + 1 < count ? a + 2 : a;
  constexpr float scale = 1.0f / 32768.0f;
  left = static_cast<float>((samples_[a] * (1 - t) + samples_[b] * t) * scale);
  right = static_cast<float>((samples_[a + 1] * (1 - t) + samples_[b + 1] * t) * scale);
}

std::vector<std::uint8_t> AudioTrack::peaks(std::size_t buckets) const {
  std::vector<int> highest(buckets, 0);
  const std::size_t count = frames();
  if (!buckets || !count) return std::vector<std::uint8_t>(buckets, 0);
  int loudest = 1;
  for (std::size_t frame = 0; frame < count; ++frame) {
    int& peak = highest[frame * buckets / count];
    peak = std::max({peak, std::abs(static_cast<int>(samples_[2 * frame])), std::abs(static_cast<int>(samples_[2 * frame + 1]))});
    loudest = std::max(loudest, peak);
  }
  std::vector<std::uint8_t> out(buckets);
  for (std::size_t i = 0; i < buckets; ++i) out[i] = static_cast<std::uint8_t>(highest[i] * 255 / loudest);
  return out;
}

}  // namespace prism::audio
