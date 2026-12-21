// parseISF() of reference/fx/isf.js (docs/cpp-port-plan.md, milestone 3B: the ISF
// browser): one ISF .fs file, and its optional .vs, become a definition the
// engine's ISF runtime renders. The JSON header becomes params, uniforms,
// images and passes; the GLSL is translated token by token to GLSL ES 3.00.
// Shaders come from untrusted files, so every size is bounded.
//
// One difference: header objects are read in key order, where JavaScript
// keeps insertion order, so the samplers of an IMPORTED object (not array)
// are declared alphabetically.
#pragma once

#include <string>
#include <vector>

#include "protocol/json.h"

namespace prism::logic::isf {

struct Options {
  std::string fileName, vertex, id, link, author;
  json::Value assets;  // name or path -> data: URL, or null
};

// { definition, kind: "effect" | "source" | "transition", warnings: [...] }.
// Throws std::runtime_error with the JavaScript module's messages.
json::Value parse(const std::string& text, const Options& options = {});

// parseSizeExpression(source, variables): a pass WIDTH/HEIGHT as a small AST.
json::Value parseSizeExpression(const json::Value& source, const std::vector<std::string>& variables);

// isfKind(header).
std::string kindOf(const json::Value& header);

// The catalog entry fx.define carries (isfEntry() of scripts/export-catalog.mjs),
// with the definition's assets: { id, name, category, description?, kind: "isf",
// params (with uniform names), isf: { kind, program, passes, uniforms, images, assets } }.
json::Value catalogEntry(const json::Value& definition);

}  // namespace prism::logic::isf
