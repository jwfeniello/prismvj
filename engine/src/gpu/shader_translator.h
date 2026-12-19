// GLSL ES 3.00 (the catalog and ISF dialect) to HLSL shader model 5.0:
// glslang compiles to SPIR-V with Vulkan rules relaxed (loose uniforms are
// gathered into one uniform block), then SPIRV-Cross writes HLSL. The result
// carries the reflection the device needs to fill the uniform block and bind
// textures by name.
//
// Conventions that keep pixels identical to the WebGL engine:
// - vertex shaders flip gl_Position.y, so memory row 0 of every render target
//   is uv.y == 0, the same row WebGL's readPixels returns first;
// - gl_FragCoord is not flipped, which then matches WebGL as well.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace prism::gpu {

enum class Stage { Vertex, Fragment };

struct UniformField {
  enum class Kind { Float, Int, UInt, Bool };
  std::string name;
  Kind kind = Kind::Float;
  std::uint32_t offset = 0;      // bytes into the uniform block
  std::uint32_t components = 1;  // vector size times matrix columns
  std::uint32_t columnStride = 16;  // matrices: bytes between columns
  std::uint32_t columns = 1;
  std::uint32_t arraySize = 0;   // 0: not an array
  std::uint32_t arrayStride = 0;
};

struct TranslatedShader {
  std::string hlsl;
  std::string uniformBlock;  // cbuffer name, empty if there are no loose uniforms
  std::uint32_t uniformBlockSize = 0;
  std::vector<UniformField> uniforms;
  std::vector<std::string> textures;  // combined sampler names (sampler2D uniforms)
};

class TranslateError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Throws TranslateError with the compiler log on failure.
TranslatedShader translate(Stage stage, const std::string& glsl);

}  // namespace prism::gpu
