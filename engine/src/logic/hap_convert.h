// The HAP converter's pure parts, ported from reference/node/hap-converter.cjs
// (docs/cpp-port-plan.md, milestone 3B): settings, the FFmpeg filter chain and
// arguments, output size, probe parsing and progress lines. Running FFmpeg is
// the UI's job (ui/src/converter_panel.cpp).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::logic::hap {

// normalizeSettings(): the settings object with every field clamped.
json::Value normalizeSettings(const json::Value& value);
// resolveFormat(): "auto" / "auto_q" follow the alpha ("none", "channel", "used").
std::string resolveFormat(const std::string& format, const std::string& alpha);
bool formatHasAlpha(const std::string& format);
std::string formatLabel(const std::string& format);
// filterChain() and outputSize() for a source of width x height.
std::string filterChain(double width, double height, const json::Value& settings, bool alpha);
std::pair<int, int> outputSize(double width, double height, const json::Value& settings);
// encodeArgs() for a source of width x height: a file, or an image sequence
// whose `source` is the frame pattern and whose inputOptions say its rate and
// first frame (sequenceOptions()).
std::vector<std::string> encodeArgs(const std::string& source, double width, double height, bool hasAudio, const json::Value& settings, const std::string& format, const std::string& destination,
                                    const std::vector<std::string>& inputOptions = {});
std::vector<std::string> sequenceOptions(double fps, unsigned long long start);
// The ffprobe JSON (-show_streams -show_format -of json) as the converter's item:
// { codecName, codec, width, height, fps, duration, frames, hasAudio, pixFmt, alpha }.
// Throws std::runtime_error without a video stream or frame size.
json::Value probeItem(const json::Value& probe);
// parseRate("30000/1001") -> 29.97; 0 when not a rate.
double parseRate(const std::string& value);
// Seconds from an "out_time_us=" / "out_time_ms=" -progress line.
std::optional<double> progressSeconds(const std::string& line);
// The name before the extension: "<base> (<label>)" beside the source, or in a
// subfolder / chosen folder. The UI numbers it on conflicts.
std::string outputStem(const std::string& base, const json::Value& settings, const std::string& format);

}  // namespace prism::logic::hap
