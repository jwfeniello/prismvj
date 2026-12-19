#include "logic/hap_convert.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace prism::logic::hap {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr double kMaxDimension = 8192;

const Value* member(const Value& value, std::string_view key) { return value.isObject() ? value.find(key) : nullptr; }
// Number(value) for the JavaScript checks: numbers, numeric strings, true/false; NaN otherwise.
double number(const Value* value) {
  if (!value || value->isNull()) return value ? 0 : NAN;
  if (value->isNumber()) return value->asNumber();
  if (value->isBool()) return value->asBool() ? 1 : 0;
  if (value->isString()) {
    const std::string& text = value->asString();
    const auto first = text.find_first_not_of(" \t\n\r");
    if (first == std::string::npos) return 0;
    try {
      std::size_t used = 0;
      const double parsed = std::stod(text.substr(first), &used);
      return text.find_first_not_of(" \t\n\r", first + used) == std::string::npos ? parsed : NAN;
    } catch (...) { return NAN; }
  }
  return NAN;
}
double finite(const Value* value, double fallback, double min, double max) {
  const double n = value ? number(value) : NAN;
  return std::isfinite(n) ? std::min(max, std::max(min, n)) : fallback;
}
int multipleOf4(double value) { return std::max(4, static_cast<int>(std::round(value / 4)) * 4); }
std::string text(const Value* value) { return value && value->isString() ? value->asString() : ""; }
// String(value) for numbers as JavaScript prints them.
std::string js(double value) {
  if (value == std::floor(value) && std::abs(value) < 1e15) return std::to_string(static_cast<long long>(value));
  std::ostringstream out;
  out.precision(15);
  out << value;
  return out.str();
}
// The characters normalizeSettings strips from labels and file names.
std::string clean(const std::string& value, std::size_t max) {
  std::string out;
  for (char c : value) if (!(static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos)) out += c;
  const auto first = out.find_first_not_of(" \t\n\r"), last = out.find_last_not_of(" \t\n\r");
  out = first == std::string::npos ? "" : out.substr(first, last - first + 1);
  return out.substr(0, max);
}
struct Format { const char* codec; const char* label; bool alpha; };
const std::map<std::string, Format>& formats() {
  static const std::map<std::string, Format> table{{"hap", {"hap", "HAP", false}}, {"hap_alpha", {"hap_alpha", "HAP Alpha", true}}, {"hap_q", {"hap_q", "HAP Q", false}}};
  return table;
}
const Format& formatOf(const std::string& format) { return formats().count(format) ? formats().at(format) : formats().at("hap"); }
}  // namespace

Value normalizeSettings(const Value& value) {
  const Value* size = member(value, "size");
  const Value sizeValue = text(member(size ? *size : Value(), "mode")) == "custom"
                              ? Value(Object{{"mode", "custom"}, {"width", finite(member(*size, "width"), 1920, 4, kMaxDimension)}, {"height", finite(member(*size, "height"), 1080, 4, kMaxDimension)}})
                              : Value(Object{{"mode", "source"}});
  const Value* output = member(value, "output");
  const std::string mode = text(output ? member(*output, "mode") : nullptr);
  const std::string format = text(member(value, "format"));
  const std::string scaling = text(member(value, "scaling"));
  const double fps = number(member(value, "fps"));
  const Value* trim = member(value, "trim");
  const Value* audio = member(value, "audio");
  const Value* enabled = audio ? member(*audio, "enabled") : nullptr;
  const double rate = number(audio ? member(*audio, "sampleRate") : nullptr);
  const Value* folder = output ? member(*output, "folder") : nullptr;
  const Value* label = output ? member(*output, "label") : nullptr;
  const Value* fileName = member(value, "fileName");
  static const std::set<double> rates{0, 23.976, 24, 25, 29.97, 30, 50, 59.94, 60};
  return Object{
      {"format", std::set<std::string>{"auto", "auto_q", "hap", "hap_alpha", "hap_q"}.count(format) ? format : "auto"},
      {"size", sizeValue},
      {"scaling", std::set<std::string>{"fit", "fill", "stretch"}.count(scaling) ? scaling : "fit"},
      {"fps", !std::isnan(fps) && rates.count(fps) ? fps : 0},  // NaN would match any element of a set
      {"trim", Object{{"start", finite(trim ? member(*trim, "start") : nullptr, 0, 0, 86400)}, {"end", finite(trim ? member(*trim, "end") : nullptr, 0, 0, 86400)}}},
      {"audio", Object{{"enabled", !(enabled && enabled->isBool() && !enabled->asBool())},
                       {"sampleRate", rate == 44100 || rate == 48000 || rate == 96000 ? rate : 0},
                       {"bitDepth", number(audio ? member(*audio, "bitDepth") : nullptr) == 24 ? 24 : 16}}},
      {"output", Object{{"mode", mode == "beside" || mode == "subfolder" || mode == "folder" ? mode : "beside"},
                        {"folder", folder && folder->isString() ? folder->asString().substr(0, 4096) : ""},
                        {"label", label && label->isString() ? clean(label->asString(), 60) : ""}}},
      {"fileName", fileName && fileName->isString() ? clean(fileName->asString(), 120) : ""},
      {"chunks", finite(member(value, "chunks"), 0, 0, 64)},
  };
}

std::string resolveFormat(const std::string& format, const std::string& alpha) {
  if (format == "auto") return alpha == "used" ? "hap_alpha" : "hap";
  if (format == "auto_q") return alpha == "used" ? "hap_alpha" : "hap_q";
  return formats().count(format) ? format : "hap";
}
bool formatHasAlpha(const std::string& format) { return formatOf(format).alpha; }
std::string formatLabel(const std::string& format) { return formatOf(format).label; }

std::string filterChain(double width, double height, const Value& settings, bool alpha) {
  std::vector<std::string> filters;
  const double fps = number(member(settings, "fps"));
  if (fps > 0) filters.push_back("fps=" + js(fps));
  const std::string pad = alpha ? "black@0" : "black";
  const Value* size = member(settings, "size");
  if (size && text(member(*size, "mode")) == "custom") {
    const std::string w = js(multipleOf4(finite(member(*size, "width"), width, 4, kMaxDimension))), h = js(multipleOf4(finite(member(*size, "height"), height, 4, kMaxDimension)));
    const std::string scaling = text(member(settings, "scaling"));
    filters.push_back("format=rgba");
    if (scaling == "fill") filters.insert(filters.end(), {"scale=" + w + ":" + h + ":force_original_aspect_ratio=increase:flags=lanczos", "crop=" + w + ":" + h});
    else if (scaling == "stretch") filters.insert(filters.end(), {"scale=" + w + ":" + h + ":flags=lanczos", "setsar=1"});
    else filters.insert(filters.end(), {"scale=" + w + ":" + h + ":force_original_aspect_ratio=decrease:flags=lanczos", "pad=" + w + ":" + h + ":(ow-iw)/2:(oh-ih)/2:color=" + pad});
  } else {
    filters.push_back("format=rgba");
    if (std::fmod(width, 4) != 0 || std::fmod(height, 4) != 0) filters.push_back("pad=ceil(iw/4)*4:ceil(ih/4)*4:(ow-iw)/2:(oh-ih)/2:color=" + pad);
  }
  filters.insert(filters.end(), {"setsar=1", "format=rgba"});
  std::string out;
  std::set<std::string> seen;  // [...new Set(filters)]: first occurrences only
  for (const std::string& filter : filters)
    if (seen.insert(filter).second) out += (out.empty() ? "" : ",") + filter;
  return out;
}

std::pair<int, int> outputSize(double width, double height, const Value& settings) {
  const Value* size = member(settings, "size");
  if (size && text(member(*size, "mode")) == "custom")
    return {multipleOf4(finite(member(*size, "width"), width, 4, kMaxDimension)), multipleOf4(finite(member(*size, "height"), height, 4, kMaxDimension))};
  return {static_cast<int>(std::ceil(width / 4) * 4), static_cast<int>(std::ceil(height / 4) * 4)};
}

std::vector<std::string> encodeArgs(const std::string& source, double width, double height, bool hasAudio, const Value& settings, const std::string& format, const std::string& destination, const std::vector<std::string>& inputOptions) {
  const Value* trim = member(settings, "trim");
  const double start = number(trim ? member(*trim, "start") : nullptr), end = number(trim ? member(*trim, "end") : nullptr);
  const double duration = end > start ? end - start : 0;
  const double chunks = number(member(settings, "chunks"));
  const Value* audioSettings = member(settings, "audio");
  const Value* enabled = audioSettings ? member(*audioSettings, "enabled") : nullptr;
  const bool audio = enabled && enabled->isBool() && enabled->asBool() && hasAudio;
  std::vector<std::string> args{"-hide_banner", "-nostdin", "-loglevel", "error", "-y", "-progress", "pipe:1", "-nostats"};
  if (start > 0) args.insert(args.end(), {"-ss", js(start)});
  args.insert(args.end(), inputOptions.begin(), inputOptions.end());
  args.insert(args.end(), {"-i", source});
  if (duration > 0) args.insert(args.end(), {"-t", js(duration)});
  args.insert(args.end(), {"-map", "0:v:0"});
  if (audio) args.insert(args.end(), {"-map", "0:a:0"});
  args.insert(args.end(), {"-vf", filterChain(width, height, settings, formatOf(format).alpha)});
  args.insert(args.end(), {"-c:v", "hap", "-format", formatOf(format).codec, "-chunks", js(chunks > 0 ? chunks : 8), "-compressor", "snappy"});
  if (audio) {
    args.insert(args.end(), {"-c:a", number(member(*audioSettings, "bitDepth")) == 24 ? "pcm_s24le" : "pcm_s16le"});
    const double rate = number(member(*audioSettings, "sampleRate"));
    if (rate > 0) args.insert(args.end(), {"-ar", js(rate)});
  } else {
    args.push_back("-an");
  }
  args.insert(args.end(), {"-map_metadata", "-1", "-f", "mov", destination});
  return args;
}

std::vector<std::string> sequenceOptions(double fps, unsigned long long start) {
  return {"-framerate", js(std::clamp(std::isfinite(fps) ? fps : 25.0, 1.0, 240.0)), "-start_number", std::to_string(start)};
}

double parseRate(const std::string& value) {
  const auto slash = value.find('/');
  const Value a(value.substr(0, slash));
  const double top = number(&a);
  double rate = top;
  if (slash != std::string::npos) {
    const Value b(value.substr(slash + 1));
    const double bottom = number(&b);
    rate = bottom && !std::isnan(bottom) ? top / bottom : top;  // b ? a / b : a
  }
  return std::isfinite(rate) && rate > 0 && rate < 1000 ? std::round(rate * 1000) / 1000 : 0;
}

Value probeItem(const Value& probe) {
  static const std::map<std::string, std::string> names{
      {"h264", "H.264"}, {"hevc", "H.265 / HEVC"}, {"prores", "Apple ProRes"}, {"hap", "HAP"}, {"dxv", "DXV"}, {"qtrle", "Animation"}, {"png", "PNG"},
      {"mjpeg", "Motion JPEG"}, {"vp8", "VP8"}, {"vp9", "VP9"}, {"av1", "AV1"}, {"mpeg4", "MPEG-4"}, {"mpeg2video", "MPEG-2"}, {"dnxhd", "DNxHD / DNxHR"},
      {"cfhd", "CineForm"}, {"rawvideo", "Uncompressed"}, {"gif", "GIF"}, {"tiff", "TIFF"}, {"exr", "OpenEXR"}, {"dpx", "DPX"}, {"targa", "TGA"},
      {"wmv3", "WMV"}, {"v210", "Uncompressed 10-bit"}, {"ffv1", "FFV1"}, {"utvideo", "Ut Video"}};
  const Value* streams = member(probe, "streams");
  const Value *video = nullptr, *audio = nullptr;
  if (streams && streams->isArray())
    for (const Value& stream : streams->asArray()) {
      const std::string type = text(member(stream, "codec_type"));
      const Value* disposition = member(stream, "disposition");
      const Value* attached = disposition ? member(*disposition, "attached_pic") : nullptr;
      if (!video && type == "video" && !(attached && number(attached))) video = &stream;
      if (!audio && type == "audio") audio = &stream;
    }
  if (!video) throw std::runtime_error("No video stream.");
  const double fps = [&] { const double avg = parseRate(text(member(*video, "avg_frame_rate"))); return avg ? avg : parseRate(text(member(*video, "r_frame_rate"))); }();
  const Value* format = member(probe, "format");
  double duration = number(format ? member(*format, "duration") : nullptr);
  if (!std::isfinite(duration) || duration == 0) duration = number(member(*video, "duration"));
  if (!std::isfinite(duration)) duration = 0;
  const std::string codecName = text(member(*video, "codec_name"));
  std::string codec;
  if (names.count(codecName)) codec = names.at(codecName);
  else {
    codec = text(member(*video, "codec_long_name"));
    if (codec.empty()) codec = codecName;
    codec = std::regex_replace(codec, std::regex(R"(\s*\(.*\)$)"), "").substr(0, 40);
  }
  std::string pixFmt = text(member(*video, "pix_fmt"));
  std::string lower = pixFmt;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const Value* tags = member(*video, "tags");
  const bool channel = std::regex_search(lower, std::regex("^(rgba|bgra|argb|abgr|yuva|gbrap|ya\\d|ayuv|vuya)")) || lower == "pal8" ||
                       (tags && text(member(*tags, "alpha_mode")) == "1") ||
                       std::regex_search(text(member(*video, "codec_tag_string")) + " " + codecName, std::regex("hap_alpha|dxv", std::regex::icase));
  const double width = finite(member(*video, "width"), 0, 0, 1e9), height = finite(member(*video, "height"), 0, 0, 1e9);
  if (!width || !height) throw std::runtime_error("Unknown frame size.");
  return Object{{"codecName", codecName}, {"codec", codec}, {"width", width}, {"height", height}, {"fps", fps}, {"duration", duration},
                {"frames", std::round(duration * fps)}, {"hasAudio", audio != nullptr}, {"pixFmt", pixFmt}, {"alpha", channel ? "channel" : "none"}};
}

std::optional<double> progressSeconds(const std::string& line) {
  static const std::regex pattern("^out_time_(?:us|ms)=(\\d+)\\r?$");
  std::smatch match;
  if (!std::regex_match(line, match, pattern)) return std::nullopt;
  return std::stod(match[1].str()) / 1e6;
}

std::string outputStem(const std::string& base, const Value& settings, const std::string& format) {
  const Value* output = member(settings, "output");
  const std::string label = text(output ? member(*output, "label") : nullptr);
  const std::string mode = text(output ? member(*output, "mode") : nullptr);
  const std::string fileName = text(member(settings, "fileName"));
  std::string name = mode == "subfolder" || mode == "folder" ? base : base + " (" + (label.empty() ? formatLabel(format) : label) + ")";
  if (!fileName.empty()) name = std::regex_replace(fileName, std::regex("\\.mov$", std::regex::icase), "");
  return name;
}

}  // namespace prism::logic::hap
