#include "media/ffmpeg_video.h"

#include <algorithm>
#include <cmath>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace prism::media {

namespace {
std::string averror(int code) {
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof text);
  return text;
}
}  // namespace

struct FfmpegVideo::Impl {
  AVFormatContext* format = nullptr;
  AVCodecContext* codec = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  SwsContext* scale = nullptr;
  int stream = -1;
  AVRational timeBase{1, 1};
  double frameRate = 30;
  std::int64_t startPts = 0;
  std::int64_t next = -1;  // the index the decoder would give next, -1 after opening or a seek
  bool drained = false;

  ~Impl() {
    sws_freeContext(scale);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&codec);
    avformat_close_input(&format);
  }

  std::int64_t indexOf(std::int64_t pts) const {
    if (pts == AV_NOPTS_VALUE) return -1;
    const double seconds = static_cast<double>(pts - startPts) * av_q2d(timeBase);
    return static_cast<std::int64_t>(std::floor(seconds * frameRate + 0.5));
  }
  std::int64_t ptsOf(std::size_t index) const {
    return startPts + static_cast<std::int64_t>(std::llround(static_cast<double>(index) / frameRate / av_q2d(timeBase)));
  }

  // The next decoded frame in presentation order, or false at the end.
  bool receive() {
    while (true) {
      const int got = avcodec_receive_frame(codec, frame);
      if (got == 0) return true;
      if (got == AVERROR_EOF) return false;
      if (got != AVERROR(EAGAIN)) throw MediaError("FFmpeg cannot decode this frame: " + averror(got));
      if (drained) return false;
      const int read = av_read_frame(format, packet);
      if (read < 0) {
        drained = true;
        avcodec_send_packet(codec, nullptr);  // flush the frames still buffered
        continue;
      }
      if (packet->stream_index == stream) {
        const int sent = avcodec_send_packet(codec, packet);
        av_packet_unref(packet);
        if (sent < 0 && sent != AVERROR(EAGAIN)) throw MediaError("FFmpeg cannot decode this movie: " + averror(sent));
      } else {
        av_packet_unref(packet);
      }
    }
  }
};

FfmpegVideo::FfmpegVideo(const std::string& path) : impl_(std::make_unique<Impl>()) {
  Impl& d = *impl_;
  int result = avformat_open_input(&d.format, path.c_str(), nullptr, nullptr);
  if (result < 0) throw MediaError("FFmpeg cannot open " + path + ": " + averror(result));
  if ((result = avformat_find_stream_info(d.format, nullptr)) < 0) throw MediaError("FFmpeg cannot read the streams: " + averror(result));
  const AVCodec* decoder = nullptr;
  d.stream = av_find_best_stream(d.format, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
  if (d.stream < 0 || !decoder) throw MediaError("The file has no video stream FFmpeg can decode.");
  AVStream* stream = d.format->streams[d.stream];
  d.codec = avcodec_alloc_context3(decoder);
  avcodec_parameters_to_context(d.codec, stream->codecpar);
  d.codec->thread_count = 0;  // as many as the CPU has
  if ((result = avcodec_open2(d.codec, decoder, nullptr)) < 0) throw MediaError("FFmpeg cannot open the " + std::string(decoder->name) + " decoder: " + averror(result));
  d.packet = av_packet_alloc();
  d.frame = av_frame_alloc();
  d.timeBase = stream->time_base;
  const AVRational rate = av_guess_frame_rate(d.format, stream, nullptr);
  d.frameRate = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 30;
  d.startPts = stream->start_time != AV_NOPTS_VALUE ? stream->start_time : 0;

  codec_ = decoder->name;
  movie_.fourcc = codec_;
  movie_.width = static_cast<std::uint32_t>(d.codec->width);
  movie_.height = static_cast<std::uint32_t>(d.codec->height);
  movie_.frameRate = d.frameRate;
  double duration = stream->duration != AV_NOPTS_VALUE ? static_cast<double>(stream->duration) * av_q2d(stream->time_base)
                                                       : d.format->duration > 0 ? static_cast<double>(d.format->duration) / AV_TIME_BASE : 0;
  std::int64_t count = stream->nb_frames > 0 ? stream->nb_frames : static_cast<std::int64_t>(std::floor(duration * d.frameRate + 0.5));
  if (count <= 0) count = 1;
  movie_.count = static_cast<std::uint32_t>(count);
  movie_.duration = static_cast<double>(count) / d.frameRate;
  movie_.times.resize(movie_.count + 1);
  for (std::uint32_t i = 0; i <= movie_.count; ++i) movie_.times[i] = static_cast<double>(i) / d.frameRate;
  for (unsigned i = 0; i < d.format->nb_streams; ++i)
    if (d.format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) movie_.hasAudio = true;
  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(d.codec->pix_fmt);
  alpha_ = descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_ALPHA);
  if (!movie_.width || !movie_.height) throw MediaError("The video track has no frame size.");
}

FfmpegVideo::~FfmpegVideo() = default;

VideoFrame FfmpegVideo::decode(std::size_t index) {
  std::lock_guard lock(mutex_);
  Impl& d = *impl_;
  index = std::min<std::size_t>(index, movie_.count ? movie_.count - 1 : 0);
  const auto wanted = static_cast<std::int64_t>(index);
  // Seek unless the frame is the next one (or a little ahead) in decode order.
  if (d.next < 0 || wanted < d.next || wanted > d.next + 30) {
    const int sought = av_seek_frame(d.format, d.stream, d.ptsOf(index), AVSEEK_FLAG_BACKWARD);
    if (sought < 0) av_seek_frame(d.format, d.stream, d.startPts, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(d.codec);
    d.drained = false;
    d.next = -1;
  }
  bool found = false;
  while (d.receive()) {
    const std::int64_t at = d.indexOf(d.frame->best_effort_timestamp != AV_NOPTS_VALUE ? d.frame->best_effort_timestamp : d.frame->pts);
    d.next = at < 0 ? d.next + 1 : at + 1;
    if (at >= wanted || at < 0) { found = true; break; }
    av_frame_unref(d.frame);
  }
  if (!found) throw MediaError("FFmpeg found no frame " + std::to_string(index) + " in this movie.");
  VideoFrame out;
  out.layout = "raw-rgba";
  Plane plane;
  plane.format = "rgba8";
  plane.width = plane.extentWidth = movie_.width;
  plane.height = plane.extentHeight = movie_.height;
  plane.data.resize(static_cast<std::size_t>(movie_.width) * movie_.height * 4);
  d.scale = sws_getCachedContext(d.scale, d.frame->width, d.frame->height, static_cast<AVPixelFormat>(d.frame->format), static_cast<int>(movie_.width),
                                 static_cast<int>(movie_.height), AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!d.scale) throw MediaError("FFmpeg cannot convert this pixel format.");
  // Bottom row first, as the compositor's textures (WebGL's UNPACK_FLIP_Y):
  // swscale writes from the last row upwards.
  const int row = static_cast<int>(movie_.width) * 4;
  std::uint8_t* destination[4] = {plane.data.data() + static_cast<std::size_t>(row) * (movie_.height - 1), nullptr, nullptr, nullptr};
  const int stride[4] = {-row, 0, 0, 0};
  sws_scale(d.scale, d.frame->data, d.frame->linesize, 0, d.frame->height, destination, stride);
  av_frame_unref(d.frame);
  out.planes.push_back(std::move(plane));
  return out;
}

}  // namespace prism::media
