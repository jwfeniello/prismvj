// prism::gpu: the engine's GPU facade (docs/cpp-port-plan.md, section 3).
// Diligent Core with the Direct3D 11 backend sits behind it; no Diligent type
// appears in this header, so the backend can change without touching the
// compositor.
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "gpu/shader_translator.h"

namespace prism::gpu {

class Device;

// An RGBA8 texture that can be sampled and rendered to. Rows are stored in
// the WebGL order: row 0 is uv.y == 0 (the bottom of the picture).
class Texture {
 public:
  ~Texture();
  Texture(const Texture&) = delete;
  Texture& operator=(const Texture&) = delete;
  std::uint32_t width() const { return width_; }
  std::uint32_t height() const { return height_; }

 private:
  friend class Device;
  struct Impl;
  Texture(std::unique_ptr<Impl> impl, std::uint32_t width, std::uint32_t height);
  std::unique_ptr<Impl> impl_;
  std::uint32_t width_, height_;
};

// A vertex and fragment shader pair compiled for the device.
class Program {
 public:
  ~Program();
  Program(const Program&) = delete;
  Program& operator=(const Program&) = delete;
  const TranslatedShader& fragment() const { return fragment_; }

 private:
  friend class Device;
 public:
  struct Impl;  // device.cpp only
 private:
  Program(std::unique_ptr<Impl> impl, TranslatedShader fragment);
  std::unique_ptr<Impl> impl_;
  TranslatedShader fragment_;
};

// The vertex shader every catalog program uses (fx-catalog.json "vertexShader").
inline constexpr const char* kFullscreenVertexShader = R"(#version 300 es
precision highp float;
out vec2 uv;
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  uv = p;
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Uniform values by name: numbers in GLSL order (vec2 -> 2 values, bool -> 0/1).
using UniformValues = std::map<std::string, std::vector<double>>;
using TextureBindings = std::map<std::string, const Texture*>;

enum class Filter { Linear, Nearest };
// RGBA16F: half-float targets for ISF FLOAT buffers (EXT_color_buffer_float in WebGL).
enum class Format { RGBA8, RGBA16F };
// Additive is glBlendFunc(ONE, ONE): the compositor sums clip voices into a layer.
// Over is glBlendFunc(ONE, ONE_MINUS_SRC_ALPHA): premultiplied source-over.
enum class Blend { None, Additive, Over };

// Indexed triangles for mesh programs. Each vertex is 8 floats: a vec4 clip
// position (layout location 0, w kept for perspective-correct interpolation)
// and two vec2 attributes (locations 1 and 2).
class Mesh {
 public:
  ~Mesh();
  Mesh(const Mesh&) = delete;
  Mesh& operator=(const Mesh&) = delete;
  std::size_t indexCount() const { return indexCount_; }
 private:
  friend class Device;
  struct Impl;
  Mesh(std::unique_ptr<Impl> impl, std::size_t indexCount);
  std::unique_ptr<Impl> impl_;
  std::size_t indexCount_;
};

class Device {
 public:
  // Creates a Direct3D 11 device. "hardware" (default) takes the first
  // hardware adapter and falls back to WARP; "software" forces WARP, which
  // gives the same pixels on every machine (CI). Throws on failure.
  static std::unique_ptr<Device> create(const std::string& adapter = "hardware");
  ~Device();

  const std::string& backend() const { return backend_; }
  const std::string& adapter() const { return adapter_; }

  // `pixels` (optional) holds width * height RGBA8 texels, row 0 first. Without
  // them it starts transparent, cleared through the context: render thread only.
  std::unique_ptr<Texture> createTexture(std::uint32_t width, std::uint32_t height, const std::uint8_t* pixels = nullptr, Format format = Format::RGBA8);

  // A compressed texture from DXT/BC block data (rows of 4x4 blocks, top row
  // first): dxt1, dxt5, ycocg (DXT5), bc4, bc5, bc7, bc6u, bc6s. `width` and
  // `height` are whole multiples of 4. Sampled only (not a render target).
  // Render thread only, like createPlane: made empty and then filled, because a
  // texture made with its data stops the driver for 5-20 ms.
  std::unique_ptr<Texture> createCompressedTexture(const std::string& format, std::uint32_t width, std::uint32_t height, const std::uint8_t* blocks, std::size_t size);

  // One plane of a video frame: r8, r16, rg8 or rg16 texels, rows packed, row
  // 0 first. Sampled only. updatePlane replaces its texels.
  std::unique_ptr<Texture> createPlane(const std::string& format, std::uint32_t width, std::uint32_t height, const std::uint8_t* texels);
  void updatePlane(Texture& plane, const std::uint8_t* texels);
  void updateCompressed(Texture& texture, const std::uint8_t* blocks);
  // An RGBA8 texture of this size holding `pixels`, reusing `slot` when it
  // fits. Render thread only; for pictures that change while they play.
  void fill(std::unique_ptr<Texture>& slot, std::uint32_t width, std::uint32_t height, const std::uint8_t* pixels);

  // Compiles GLSL ES 3.00 sources. Throws TranslateError or std::runtime_error.
  std::unique_ptr<Program> createProgram(const std::string& vertexGlsl, const std::string& fragmentGlsl, Filter filter = Filter::Linear, Blend blend = Blend::None);
  // A program whose vertex shader reads the Mesh attributes (see Mesh).
  std::unique_ptr<Program> createMeshProgram(const std::string& vertexGlsl, const std::string& fragmentGlsl, Filter filter = Filter::Linear, Blend blend = Blend::None);
  std::unique_ptr<Mesh> createMesh(const std::vector<float>& vertices, const std::vector<std::uint32_t>& indices);

  // Clears `target` to transparent black.
  void clear(Texture& target);

  // Draws a full-screen triangle with `program` into `target` (no clear: with
  // Blend::None every pixel is overwritten, with Additive it adds). Uniforms and
  // textures that the shader does not declare are ignored; declared ones
  // that are missing read as zero (uniforms) or transparent black (textures).
  void draw(const Program& program, Texture& target, const UniformValues& uniforms, const TextureBindings& textures);
  // Draws a mesh with a mesh program (no clear).
  void drawMesh(const Program& program, Texture& target, const Mesh& mesh, const UniformValues& uniforms, const TextureBindings& textures);
  // Replaces the texels of an RGBA8 texture (width * height * 4 bytes, row 0 first).
  void update(Texture& texture, const std::uint8_t* pixels);
  // Times what the GPU does between the two calls. gpuMs: the newest result
  // that is in (a few frames old), 0 before the first.
  void beginTiming();
  void endTiming();
  double gpuMs() const;
  // Marks the end of a frame's work, sent at `now` (seconds), and hands all of
  // it to the GPU.
  void frameSent(double now);
  // Whether the GPU still works on a frame sent over 100 ms ago, with another
  // one waiting. More frames would only wait too, and everything read back
  // with them: on a slow GPU the queue grows for as long as frames are added.
  bool behind(double now);
  // Copies a whole texture of the same size and format.
  void copy(const Texture& source, Texture& target);

  // Reads a rectangle back after the GPU has finished: rows from y upward,
  // the same order and layout as WebGL readPixels (RGBA8, premultiplied).
  std::vector<std::uint8_t> readPixels(const Texture& texture, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height);

  // Blocks until all submitted GPU work has finished.
  void finish();

  // Compiled-shader disk cache (empty: none). Entries hold the GLSL, the
  // translation's reflection and the DXBC bytecode, keyed by a hash of the
  // stage and source; the stored source is compared, so a collision is a miss.
  void setShaderCache(std::string directory) { shaderCache_ = std::move(directory); }
  // Thread-safe: programs may be created on compile threads.
  struct CacheStats { std::atomic<std::uint64_t> hits{0}, misses{0}, writeErrors{0}; };
  const CacheStats& cacheStats() const { return cacheStats_; }

  // Native-API escape hatch for interop that needs the real device (Spout,
  // shared textures): ID3D11Device*, ID3D11DeviceContext*, ID3D11Texture2D*.
  // Callers must not keep the texture pointer past the Texture's lifetime.
  void* nativeDevice() const;
  void* nativeContext() const;
  void* nativeTexture(const Texture& texture) const;

 private:
  struct Impl;
  explicit Device(std::unique_ptr<Impl> impl);
  void pipeline(Program::Impl& program, int format);
  void bind(const Program& program, Texture& target, const UniformValues& uniforms, const TextureBindings& textures);
  std::unique_ptr<Program> createProgram(const std::string& vertexGlsl, const std::string& fragmentGlsl, Filter filter, Blend blend, bool mesh);
  std::unique_ptr<Impl> impl_;
  std::string backend_ = "d3d11", adapter_;
  std::string shaderCache_;
  CacheStats cacheStats_;
};

}  // namespace prism::gpu
