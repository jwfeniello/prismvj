#include "media/ffmpeg_video.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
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

// One D3D11 device decodes every movie; null when there is none.
AVBufferRef* hardwareDevice() {
#ifdef _WIN32
  static AVBufferRef* const device = [] {
    AVBufferRef* out = nullptr;
    return av_hwdevice_ctx_create(&out, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) < 0 ? nullptr : out;
  }();
  return device;
#else
  return nullptr;
#endif
}

bool hardwareDecodes(const AVCodec* decoder) {
  for (int i = 0;; ++i) {
    const AVCodecHWConfig* config = avcodec_get_hw_config(decoder, i);
    if (!config) return false;
    if (config->device_type == AV_HWDEVICE_TYPE_D3D11VA && (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) return true;
  }
}

AVPixelFormat chooseFormat(AVCodecContext* codec, const AVPixelFormat* formats) {
  for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) if (*format == AV_PIX_FMT_D3D11) return *format;
  return avcodec_default_get_format(codec, formats);
}

// Luma and chroma in planes of 8 or 16 bits, without transparency.
bool planarYuv(const AVPixFmtDescriptor* d) {
  return d && d->nb_components == 3 && (d->flags & AV_PIX_FMT_FLAG_PLANAR) && !(d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_FLOAT | AV_PIX_FMT_FLAG_BITSTREAM));
}

// The colour matrix a movie says it has; without one, as browsers guess it:
// BT.709 from 720 lines, BT.601 below.
AVColorSpace matrixOf(const AVFrame& frame) {
  switch (frame.colorspace) {
    case AVCOL_SPC_BT709: case AVCOL_SPC_BT2020_NCL: case AVCOL_SPC_BT2020_CL: case AVCOL_SPC_SMPTE240M: case AVCOL_SPC_FCC: return frame.colorspace;
    case AVCOL_SPC_BT470BG: case AVCOL_SPC_SMPTE170M: return AVCOL_SPC_SMPTE170M;
    default: return frame.height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
  }
}
bool fullRange(const AVFrame& frame) {
  return frame.color_range == AVCOL_RANGE_JPEG || frame.format == AV_PIX_FMT_YUVJ420P || frame.format == AV_PIX_FMT_YUVJ422P || frame.format == AV_PIX_FMT_YUVJ444P;
}

// The planes as they are, and the matrix from what the textures hold to RGB.
VideoFrame yuvFrame(const AVFrame& frame, const AVPixFmtDescriptor& d) {
  VideoFrame out;
  out.layout = "yuv";
  const bool pairs = d.comp[1].plane == d.comp[2].plane, wide = d.comp[0].depth > 8;
  const int chromaWidth = AV_CEIL_RSHIFT(frame.width, d.log2_chroma_w), chromaHeight = AV_CEIL_RSHIFT(frame.height, d.log2_chroma_h);
  for (int i = 0; i < (pairs ? 2 : 3); ++i) {
    Plane plane;
    plane.format = i && pairs ? (wide ? "rg16" : "rg8") : wide ? "r16" : "r8";
    plane.width = plane.extentWidth = static_cast<std::uint32_t>(i ? chromaWidth : frame.width);
    plane.height = plane.extentHeight = static_cast<std::uint32_t>(i ? chromaHeight : frame.height);
    const std::size_t row = static_cast<std::size_t>(plane.width) * (wide ? 2 : 1) * (i && pairs ? 2 : 1);
    plane.data.resize(row * plane.height);
    for (std::uint32_t y = 0; y < plane.height; ++y) std::memcpy(plane.data.data() + y * row, frame.data[i] + static_cast<std::ptrdiff_t>(y) * frame.linesize[i], row);
    out.planes.push_back(std::move(plane));
  }
  double kr = 0.299, kb = 0.114;
  switch (matrixOf(frame)) {
    case AVCOL_SPC_BT709: kr = 0.2126; kb = 0.0722; break;
    case AVCOL_SPC_BT2020_NCL: case AVCOL_SPC_BT2020_CL: kr = 0.2627; kb = 0.0593; break;
    case AVCOL_SPC_SMPTE240M: kr = 0.212; kb = 0.087; break;
    case AVCOL_SPC_FCC: kr = 0.3; kb = 0.11; break;
    default: break;
  }
  const double kg = 1 - kr - kb;
  // A texel is 0..1 of what its bits can hold; code values come out of it.
  const int depth = d.comp[0].depth;
  const double codes = (wide ? 65535.0 : 255.0) / (1 << d.comp[0].shift), step = static_cast<double>(1 << (depth - 8)), most = static_cast<double>((1 << depth) - 1);
  const bool full = fullRange(frame);
  const double lumaScale = codes / (full ? most : 219 * step), lumaZero = full ? 0 : 16.0 / 219, chromaScale = codes / (full ? most : 224 * step), chromaZero = full ? 128 * step / most : 128.0 / 224;
  const double cb[3] = {0, -2 * kb * (1 - kb) / kg, 2 * (1 - kb)}, cr[3] = {2 * (1 - kr), -2 * kr * (1 - kr) / kg, 0};
  for (int i = 0; i < 3; ++i) out.yuv.insert(out.yuv.end(), {lumaScale, cb[i] * chromaScale, cr[i] * chromaScale, -lumaZero - (cb[i] + cr[i]) * chromaZero});
  // Chroma samples lie on the left luma sample of their pair unless it says otherwise.
  const bool centred = frame.chroma_location == AVCHROMA_LOC_CENTER || frame.chroma_location == AVCHROMA_LOC_TOP || frame.chroma_location == AVCHROMA_LOC_BOTTOM;
  out.shift = {d.log2_chroma_w == 1 && !centred ? 0.25 / chromaWidth : 0.0, 0.0};
  return out;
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
  std::int64_t served = -1;  // the index asked for last
  struct Held { std::int64_t index; AVFrame* frame; };
  std::deque<Held> held;  // frames before the last pass's target, for going backwards

  void dropHeld() {
    for (Held& item : held) av_frame_free(&item.frame);
    held.clear();
  }
  // The frame in memory the CPU can read.
  AVFrame* inMemory(const AVFrame* source) const {
    AVFrame* out = av_frame_alloc();
    const int result = source->format == AV_PIX_FMT_D3D11 ? av_hwframe_transfer_data(out, source, 0) : av_frame_ref(out, source);
    if (result < 0) { av_frame_free(&out); throw MediaError("FFmpeg cannot read a frame back: " + averror(result)); }
    if (source->format == AV_PIX_FMT_D3D11) av_frame_copy_props(out, source);
    return out;
  }

  ~Impl() {
    dropHeld();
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

FfmpegVideo::FfmpegVideo(const std::string& path, bool hardware) {
  open(path, hardware);
  if (!hardware_) return;
  // The card may refuse this movie (its profile or size): then the CPU has all its threads.
  try {
    Impl& d = *impl_;
    if (d.receive() && d.frame->format == AV_PIX_FMT_D3D11) {
      AVFrame* read = d.inMemory(d.frame);
      av_frame_free(&read);
      av_frame_unref(d.frame);
      return;
    }
  } catch (const std::exception&) {}
  open(path, false);
}

void FfmpegVideo::open(const std::string& path, bool hardware) {
  impl_ = std::make_unique<Impl>();
  movie_ = Movie{};
  hardware_ = false;
  Impl& d = *impl_;
  int result = avformat_open_input(&d.format, path.c_str(), nullptr, nullptr);
  if (result < 0) throw MediaError("FFmpeg cannot open " + path + ": " + averror(result));
  if ((result = avformat_find_stream_info(d.format, nullptr)) < 0) throw MediaError("FFmpeg cannot read the streams: " + averror(result));
  const AVCodec* decoder = nullptr;
  d.stream = av_find_best_stream(d.format, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
  if (d.stream < 0 || !decoder) throw MediaError("The file has no video stream FFmpeg can decode.");
  AVStream* stream = d.format->streams[d.stream];
  if (hardware && hardwareDevice() && !hardwareDecodes(decoder)) {
    // The default decoder may be a library (dav1d); FFmpeg's own can use the card.
    const AVCodec* candidate = nullptr;
    for (void* at = nullptr; (candidate = av_codec_iterate(&at));)
      if (av_codec_is_decoder(candidate) && candidate->id == decoder->id && hardwareDecodes(candidate)) { decoder = candidate; break; }
  }
  d.codec = avcodec_alloc_context3(decoder);
  avcodec_parameters_to_context(d.codec, stream->codecpar);
  const auto original = static_cast<AVPixelFormat>(stream->codecpar->format);
  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(original);
  if (hardware && hardwareDevice() && hardwareDecodes(decoder) && planarYuv(descriptor) && descriptor->log2_chroma_w == 1 && descriptor->log2_chroma_h == 1) {
    hardware_ = true;
    d.codec->hw_device_ctx = av_buffer_ref(hardwareDevice());
    d.codec->get_format = chooseFormat;
    d.codec->thread_count = 1;
  } else d.codec->thread_count = 0;  // as many as the CPU has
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
  alpha_ = descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_ALPHA);
  if (!movie_.width || !movie_.height) throw MediaError("The video track has no frame size.");
  // Up to 60 frames or 384 MB of them.
  const int bytes = av_image_get_buffer_size(original, d.codec->width, d.codec->height, 1);
  backward_ = static_cast<std::size_t>(std::clamp<std::int64_t>(384'000'000 / std::max(1, bytes), 4, 60));
}

FfmpegVideo::~FfmpegVideo() = default;

VideoFrame FfmpegVideo::decode(std::size_t index) {
  std::lock_guard lock(mutex_);
  Impl& d = *impl_;
  index = std::min<std::size_t>(index, movie_.count ? movie_.count - 1 : 0);
  const auto wanted = static_cast<std::int64_t>(index);
  const bool backward = d.served >= 0 && wanted < d.served && d.served - wanted <= 60;
  if (wanted > d.served) d.dropHeld();
  d.served = wanted;
  AVFrame* picture = nullptr;
  struct Free { AVFrame*& frame; ~Free() { av_frame_free(&frame); } } release{picture};
  // Kept from the last pass: what was shown at that index.
  while (!d.held.empty() && d.held.back().index > wanted) { av_frame_free(&d.held.back().frame); d.held.pop_back(); }
  if (!d.held.empty() && backward) {
    picture = d.held.back().frame;
    d.held.pop_back();
  } else {
    d.dropHeld();
    // Seek unless the frame is the next one (or a little ahead) in decode order.
    if (d.next < 0 || wanted < d.next || wanted > d.next + 30) {
      const int sought = av_seek_frame(d.format, d.stream, d.ptsOf(index), AVSEEK_FLAG_BACKWARD);
      if (sought < 0) av_seek_frame(d.format, d.stream, d.startPts, AVSEEK_FLAG_BACKWARD);
      avcodec_flush_buffers(d.codec);
      d.drained = false;
      d.next = -1;
    }
    while (d.receive()) {
      const std::int64_t at = d.indexOf(d.frame->best_effort_timestamp != AV_NOPTS_VALUE ? d.frame->best_effort_timestamp : d.frame->pts);
      d.next = at < 0 ? d.next + 1 : at + 1;
      const bool found = at >= wanted || at < 0;
      if (found) picture = d.inMemory(d.frame);
      else if (backward && wanted - at <= static_cast<std::int64_t>(backward_)) {
        d.held.push_back({at, d.inMemory(d.frame)});
        if (d.held.size() > backward_) { av_frame_free(&d.held.front().frame); d.held.pop_front(); }
      }
      av_frame_unref(d.frame);
      if (found) break;
    }
    if (!picture) throw MediaError("FFmpeg found no frame " + std::to_string(index) + " in this movie.");
  }
  const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(picture->format));
  if (planarYuv(descriptor)) return yuvFrame(*picture, *descriptor);

  VideoFrame out;
  out.layout = "raw-rgba";
  Plane plane;
  plane.format = "rgba8";
  plane.width = plane.extentWidth = movie_.width;
  plane.height = plane.extentHeight = movie_.height;
  plane.data.resize(static_cast<std::size_t>(movie_.width) * movie_.height * 4);
  d.scale = sws_getCachedContext(d.scale, picture->width, picture->height, static_cast<AVPixelFormat>(picture->format), static_cast<int>(movie_.width),
                                 static_cast<int>(movie_.height), AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!d.scale) throw MediaError("FFmpeg cannot convert this pixel format.");
  if (descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_RGB))
    sws_setColorspaceDetails(d.scale, sws_getCoefficients(matrixOf(*picture)), fullRange(*picture), sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
  // Bottom row first, as the compositor's textures (WebGL's UNPACK_FLIP_Y):
  // swscale writes from the last row upwards.
  const int row = static_cast<int>(movie_.width) * 4;
  std::uint8_t* destination[4] = {plane.data.data() + static_cast<std::size_t>(row) * (movie_.height - 1), nullptr, nullptr, nullptr};
  const int stride[4] = {-row, 0, 0, 0};
  sws_scale(d.scale, picture->data, picture->linesize, 0, picture->height, destination, stride);
  out.planes.push_back(std::move(plane));
  return out;
}

}  // namespace prism::media
