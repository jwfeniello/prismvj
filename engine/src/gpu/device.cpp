#include "gpu/device.h"

#include <array>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <fstream>
#include <sstream>
#include <thread>
#include <stdexcept>

#include <d3d11.h>
#include <dxgi.h>

#include "DeviceContext.h"
#include "DeviceContextD3D11.h"
#include "EngineFactoryD3D11.h"
#include "RefCntAutoPtr.hpp"
#include "RenderDevice.h"
#include "RenderDeviceD3D11.h"
#include "TextureD3D11.h"

#include "protocol/base64.h"
#include "protocol/json.h"

namespace prism::gpu {

using namespace Diligent;

struct Texture::Impl {
  RefCntAutoPtr<ITexture> texture;
  TEXTURE_FORMAT format = TEX_FORMAT_RGBA8_UNORM;
};

// A program keeps its compiled shaders and builds one pipeline per render
// target format on first use (RGBA8 up front, RGBA16F for float buffers).
struct Program::Impl {
  RefCntAutoPtr<IShader> vs, ps;
  Filter filter = Filter::Linear;
  Blend blend = Blend::None;
  bool mesh = false;  // reads Mesh vertex attributes
  std::vector<std::string> textures;
  struct Pipeline { RefCntAutoPtr<IPipelineState> state; RefCntAutoPtr<IShaderResourceBinding> binding; };
  std::map<int, Pipeline> pipelines;  // by TEXTURE_FORMAT
  RefCntAutoPtr<IBuffer> uniforms;  // null when the fragment shader has no loose uniforms
  std::string uniformBlock;
  std::vector<std::uint8_t> staging;
};

struct Mesh::Impl {
  RefCntAutoPtr<IBuffer> vertices, indices;
};
Mesh::Mesh(std::unique_ptr<Impl> impl, std::size_t indexCount) : impl_(std::move(impl)), indexCount_(indexCount) {}
Mesh::~Mesh() = default;

struct Device::Impl {
  RefCntAutoPtr<IRenderDevice> device;
  RefCntAutoPtr<IDeviceContext> context;
  std::unique_ptr<Texture> blank;  // bound to declared textures the caller left out
  // GPU timing: queries in a ring, read when the GPU has got there.
  struct Timer { RefCntAutoPtr<ID3D11Query> disjoint, from, to; bool waiting = false; };
  std::array<Timer, 8> timers;
  std::size_t timer = 0;
  bool timing = false;
  double gpuMs = 0;
  // Frames the GPU has not finished, oldest first, and queries to use again.
  struct Sent { RefCntAutoPtr<ID3D11Query> end; double at = 0; };
  std::deque<Sent> sent;
  std::vector<RefCntAutoPtr<ID3D11Query>> marks;

  ID3D11DeviceContext* native() {
    RefCntAutoPtr<IDeviceContextD3D11> d3d(context, IID_DeviceContextD3D11);
    return d3d ? d3d->GetD3D11DeviceContext() : nullptr;
  }
};

Texture::Texture(std::unique_ptr<Impl> impl, std::uint32_t width, std::uint32_t height) : impl_(std::move(impl)), width_(width), height_(height) {}
Texture::~Texture() = default;
Program::Program(std::unique_ptr<Impl> impl, TranslatedShader fragment) : impl_(std::move(impl)), fragment_(std::move(fragment)) {}
Program::~Program() = default;
Device::Device(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Device::~Device() = default;

namespace {
// stdout belongs to the "listening" handshake line; Diligent's messages go to
// stderr, which the host logs. Info-level chatter is dropped.
void DILIGENT_CALL_TYPE logMessage(DEBUG_MESSAGE_SEVERITY severity, const Char* message, const Char*, const Char*, int) {
  if (severity == DEBUG_MESSAGE_SEVERITY_INFO || !message) return;
  const char* level = severity == DEBUG_MESSAGE_SEVERITY_WARNING ? "warning" : "error";
  std::fprintf(stderr, "prism-engine: gpu %s: %s\n", level, message);
}

// The engine's GPU work before that of other programs: a browser or a player
// drawing for 40 ms otherwise holds an output up for as long. Both calls only
// ask; without them everything works, with later frames when the GPU is busy.
void goFirst(ID3D11Device* device) {
  IDXGIDevice* dxgi = nullptr;
  if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))) return;
  dxgi->SetGPUThreadPriority(7);
  dxgi->Release();
  // D3DKMTSetProcessSchedulingPriorityClass, which the SDK declares only for drivers; 4 is "high".
  using SetClass = LONG(WINAPI*)(HANDLE, int);
  if (const HMODULE gdi = GetModuleHandleW(L"gdi32.dll") ? GetModuleHandleW(L"gdi32.dll") : LoadLibraryW(L"gdi32.dll"))
    if (const auto set = reinterpret_cast<SetClass>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass")))) {
      const LONG status = set(GetCurrentProcess(), 4);
      if (status < 0) std::fprintf(stderr, "prism-engine: no GPU priority over other programs (0x%08lx)\n", static_cast<unsigned long>(status));
    }
}
}  // namespace

std::unique_ptr<Device> Device::create(const std::string& adapter) {
  auto impl = std::make_unique<Impl>();
  IEngineFactoryD3D11* factory = GetEngineFactoryD3D11();
  if (!factory) throw std::runtime_error("The Direct3D 11 backend is unavailable.");
  factory->SetMessageCallback(logMessage);
  EngineD3D11CreateInfo info;
  IDeviceContext* contexts[1] = {};
  if (adapter == "software") {
    // Diligent picks only hardware adapters by id, so WARP is created here
    // and handed to it.
    ID3D11Device* native = nullptr;
    ID3D11DeviceContext* nativeContext = nullptr;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &native, nullptr, &nativeContext);
    if (FAILED(result)) result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels + 1, 1, D3D11_SDK_VERSION, &native, nullptr, &nativeContext);
    if (FAILED(result)) throw std::runtime_error("Could not create a WARP (software) Direct3D 11 device.");
    factory->AttachToD3D11Device(native, nativeContext, info, &impl->device, contexts);
    native->Release();  // Diligent holds its own references
    nativeContext->Release();
  } else if (adapter == "hardware") {
    factory->CreateDeviceAndContextsD3D11(info, &impl->device, contexts);
    if (impl->device)
      if (RefCntAutoPtr<IRenderDeviceD3D11> native{impl->device, IID_RenderDeviceD3D11}) goFirst(native->GetD3D11Device());
  } else {
    throw std::runtime_error("--adapter must be \"hardware\" or \"software\".");
  }
  if (!impl->device || !contexts[0]) throw std::runtime_error("Could not create a Direct3D 11 device.");
  impl->context.Attach(contexts[0]);
  auto device = std::unique_ptr<Device>(new Device(std::move(impl)));
  device->adapter_ = device->impl_->device->GetAdapterInfo().Description;
  const std::uint8_t transparent[4] = {0, 0, 0, 0};
  device->impl_->blank = device->createTexture(1, 1, transparent);
  return device;
}

std::unique_ptr<Texture> Device::createTexture(std::uint32_t width, std::uint32_t height, const std::uint8_t* pixels, Format format) {
  if (!width || !height || width > 16384 || height > 16384) throw std::runtime_error("Texture size must be 1 to 16384 pixels per side.");
  TextureDesc desc;
  desc.Name = "prism texture";
  desc.Type = RESOURCE_DIM_TEX_2D;
  desc.Width = width;
  desc.Height = height;
  const bool wide = format == Format::RGBA16F;
  desc.Format = wide ? TEX_FORMAT_RGBA16_FLOAT : TEX_FORMAT_RGBA8_UNORM;
  desc.BindFlags = BIND_SHADER_RESOURCE | BIND_RENDER_TARGET;
  desc.Usage = USAGE_DEFAULT;
  if (wide && pixels) throw std::runtime_error("Float textures start cleared; upload RGBA8 pixels only.");
  TextureSubResData level{pixels, static_cast<Uint64>(width) * (wide ? 8 : 4)};
  TextureData data{&level, 1};
  auto impl = std::make_unique<Texture::Impl>();
  impl->format = desc.Format;
  impl_->device->CreateTexture(desc, pixels ? &data : nullptr, &impl->texture);
  if (!impl->texture) throw std::runtime_error("Could not create a texture.");
  auto texture = std::unique_ptr<Texture>(new Texture(std::move(impl), width, height));
  // Cleared by the GPU: uploading zeros held a live frame up for 70 ms when a
  // 3440x1440 output opened.
  if (!pixels) clear(*texture);
  return texture;
}

namespace {
// Bump when the translator or the cache format changes.
constexpr const char* kCacheVersion = "prism-shader-cache-1 diligent-2.5.6 sm50";

std::uint64_t fnv1a(const std::string& text) {
  std::uint64_t hash = 1469598103934665603ull;
  for (const unsigned char c : text) { hash ^= c; hash *= 1099511628211ull; }
  return hash;
}

json::Value toJson(const TranslatedShader& shader) {
  json::Array uniforms;
  for (const auto& field : shader.uniforms) {
    uniforms.push_back(json::Object{{"name", field.name}, {"kind", static_cast<double>(field.kind)}, {"offset", static_cast<double>(field.offset)},
                                    {"components", static_cast<double>(field.components)}, {"columnStride", static_cast<double>(field.columnStride)},
                                    {"columns", static_cast<double>(field.columns)}, {"arraySize", static_cast<double>(field.arraySize)},
                                    {"arrayStride", static_cast<double>(field.arrayStride)}});
  }
  json::Array textures;
  for (const auto& name : shader.textures) textures.push_back(name);
  return json::Object{{"hlsl", shader.hlsl}, {"uniformBlock", shader.uniformBlock}, {"uniformBlockSize", static_cast<double>(shader.uniformBlockSize)},
                      {"uniforms", uniforms}, {"textures", textures}};
}

TranslatedShader fromJson(const json::Value& value) {
  TranslatedShader shader;
  shader.hlsl = value.find("hlsl")->asString();
  shader.uniformBlock = value.find("uniformBlock")->asString();
  shader.uniformBlockSize = static_cast<std::uint32_t>(value.find("uniformBlockSize")->asNumber());
  for (const auto& item : value.find("uniforms")->asArray()) {
    UniformField field;
    field.name = item.find("name")->asString();
    field.kind = static_cast<UniformField::Kind>(static_cast<int>(item.find("kind")->asNumber()));
    field.offset = static_cast<std::uint32_t>(item.find("offset")->asNumber());
    field.components = static_cast<std::uint32_t>(item.find("components")->asNumber());
    field.columnStride = static_cast<std::uint32_t>(item.find("columnStride")->asNumber());
    field.columns = static_cast<std::uint32_t>(item.find("columns")->asNumber());
    field.arraySize = static_cast<std::uint32_t>(item.find("arraySize")->asNumber());
    field.arrayStride = static_cast<std::uint32_t>(item.find("arrayStride")->asNumber());
    shader.uniforms.push_back(std::move(field));
  }
  for (const auto& item : value.find("textures")->asArray()) shader.textures.push_back(item.asString());
  return shader;
}
}  // namespace

std::unique_ptr<Texture> Device::createCompressedTexture(const std::string& format, std::uint32_t width, std::uint32_t height, const std::uint8_t* blocks, std::size_t size) {
  struct Kind { TEXTURE_FORMAT format; std::uint32_t blockBytes; };
  static const std::map<std::string, Kind> kinds{{"dxt1", {TEX_FORMAT_BC1_UNORM, 8}}, {"dxt5", {TEX_FORMAT_BC3_UNORM, 16}}, {"ycocg", {TEX_FORMAT_BC3_UNORM, 16}},
                                                  {"bc4", {TEX_FORMAT_BC4_UNORM, 8}}, {"bc5", {TEX_FORMAT_BC5_UNORM, 16}}, {"bc7", {TEX_FORMAT_BC7_UNORM, 16}},
                                                  {"bc6u", {TEX_FORMAT_BC6H_UF16, 16}}, {"bc6s", {TEX_FORMAT_BC6H_SF16, 16}}};
  const auto kind = kinds.find(format);
  if (kind == kinds.end()) throw std::runtime_error("Unsupported compressed texture format " + format + ".");
  if (!width || !height || width % 4 || height % 4 || width > 16384 || height > 16384) throw std::runtime_error("Compressed textures need sizes that are multiples of 4.");
  const std::size_t pitch = static_cast<std::size_t>(width / 4) * kind->second.blockBytes;
  if (size < pitch * (height / 4)) throw std::runtime_error("Compressed texture data is too short.");
  TextureDesc desc;
  desc.Name = "prism compressed";
  desc.Type = RESOURCE_DIM_TEX_2D;
  desc.Width = width;
  desc.Height = height;
  desc.Format = kind->second.format;
  desc.BindFlags = BIND_SHADER_RESOURCE;
  desc.Usage = USAGE_DEFAULT;
  auto impl = std::make_unique<Texture::Impl>();
  impl->format = desc.Format;
  impl_->device->CreateTexture(desc, nullptr, &impl->texture);
  if (!impl->texture) throw std::runtime_error("Could not create a compressed texture.");
  auto texture = std::unique_ptr<Texture>(new Texture(std::move(impl), width, height));
  updateCompressed(*texture, blocks);
  return texture;
}

void Device::updateCompressed(Texture& texture, const std::uint8_t* blocks) {
  const TEXTURE_FORMAT format = texture.impl_->format;
  const Uint64 blockBytes = format == TEX_FORMAT_BC1_UNORM || format == TEX_FORMAT_BC4_UNORM ? 8 : 16;
  Box region{0, texture.width(), 0, texture.height()};
  TextureSubResData data{blocks, texture.width() / 4 * blockBytes};
  impl_->context->UpdateTexture(texture.impl_->texture, 0, 0, region, data, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
}

void Device::fill(std::unique_ptr<Texture>& slot, std::uint32_t width, std::uint32_t height, const std::uint8_t* pixels) {
  if (!slot || slot->width() != width || slot->height() != height || slot->impl_->format != TEX_FORMAT_RGBA8_UNORM) slot = createTexture(width, height);
  update(*slot, pixels);
}

std::unique_ptr<Program> Device::createProgram(const std::string& vertexGlsl, const std::string& fragmentGlsl, Filter filter, Blend blend) {
  return createProgram(vertexGlsl, fragmentGlsl, filter, blend, false);
}

std::unique_ptr<Program> Device::createProgram(const std::string& vertexGlsl, const std::string& fragmentGlsl, Filter filter, Blend blend, bool mesh) {
  namespace fs = std::filesystem;
  // One stage: from the cache, or translated, compiled and then cached.
  auto build = [&](Stage stage, const std::string& glsl, TranslatedShader& translated) {
    const SHADER_TYPE type = stage == Stage::Vertex ? SHADER_TYPE_VERTEX : SHADER_TYPE_PIXEL;
    const char* name = stage == Stage::Vertex ? "vertex shader" : "fragment shader";
    const std::string identity = std::string(kCacheVersion) + (stage == Stage::Vertex ? "\nvs\n" : "\nps\n") + glsl;
    fs::path entry;
    if (!shaderCache_.empty()) {
      char hex[17];
      std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(fnv1a(identity)));
      entry = fs::path(shaderCache_) / (std::string(hex) + ".json");
      std::ifstream file(entry, std::ios::binary);
      if (file) {
        try {
          std::stringstream buffer;
          buffer << file.rdbuf();
          const json::Value cached = json::parse(buffer.str());
          if (cached.find("identity") && cached.find("identity")->asString() == identity) {
            translated = fromJson(*cached.find("shader"));
            const std::vector<std::uint8_t> bytecode = protocol::base64Decode(cached.find("bytecode")->asString());
            ShaderCreateInfo info;
            info.Desc.ShaderType = type;
            info.Desc.Name = name;
            info.Desc.UseCombinedTextureSamplers = true;
            info.ByteCode = bytecode.data();
            info.ByteCodeSize = bytecode.size();
            RefCntAutoPtr<IShader> shader;
            impl_->device->CreateShader(info, &shader, nullptr);
            if (shader) { ++cacheStats_.hits; return shader; }
          }
        } catch (const std::exception&) {
          // A damaged entry is a miss; it is rewritten below.
        }
      }
      ++cacheStats_.misses;
    }
    translated = translate(stage, glsl);
    ShaderCreateInfo info;
    info.SourceLanguage = SHADER_SOURCE_LANGUAGE_HLSL;
    info.Desc.ShaderType = type;
    info.Desc.Name = name;
    info.Desc.UseCombinedTextureSamplers = true;
    info.EntryPoint = "main";
    info.Source = translated.hlsl.c_str();
    info.SourceLength = translated.hlsl.size();
    RefCntAutoPtr<IShader> shader;
    RefCntAutoPtr<IDataBlob> log;
    impl_->device->CreateShader(info, &shader, &log);
    if (!shader) {
      std::string message = std::string("HLSL compile failed for the ") + name;
      if (log && log->GetSize()) message += ": " + std::string(static_cast<const char*>(log->GetConstDataPtr()), log->GetSize());
      throw TranslateError(message);
    }
    if (!entry.empty()) {
      const void* bytes = nullptr;
      Uint64 size = 0;
      shader->GetBytecode(&bytes, size);
      try {
        fs::create_directories(entry.parent_path());
        const json::Value record = json::Object{{"identity", identity}, {"shader", toJson(translated)},
                                                {"bytecode", protocol::base64Encode(static_cast<const std::uint8_t*>(bytes), static_cast<std::size_t>(size))}};
        // Written beside, then renamed: a reader never sees half an entry.
        const fs::path temporary = entry.string() + ".tmp" + std::to_string(fnv1a(identity + std::to_string(cacheStats_.misses.load()) + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()))));
        { std::ofstream out(temporary, std::ios::binary); out << json::serialize(record); }
        fs::rename(temporary, entry);
      } catch (const std::exception&) {
        ++cacheStats_.writeErrors;
      }
    }
    return shader;
  };
  TranslatedShader vertex;
  TranslatedShader fragment;
  RefCntAutoPtr<IShader> vs = build(Stage::Vertex, vertexGlsl, vertex);
  RefCntAutoPtr<IShader> ps = build(Stage::Fragment, fragmentGlsl, fragment);

  auto impl = std::make_unique<Program::Impl>();
  impl->vs = vs;
  impl->ps = ps;
  impl->filter = filter;
  impl->blend = blend;
  impl->mesh = mesh;
  impl->textures = fragment.textures;
  impl->uniformBlock = fragment.uniformBlock;
  if (fragment.uniformBlockSize) {
    BufferDesc desc;
    desc.Name = "prism uniforms";
    desc.Size = (fragment.uniformBlockSize + 15u) & ~15u;
    desc.Usage = USAGE_DYNAMIC;
    desc.BindFlags = BIND_UNIFORM_BUFFER;
    desc.CPUAccessFlags = CPU_ACCESS_WRITE;
    impl_->device->CreateBuffer(desc, nullptr, &impl->uniforms);
    if (!impl->uniforms) throw std::runtime_error("Could not create the uniform buffer.");
    impl->staging.assign(desc.Size, 0);
  }
  pipeline(*impl, TEX_FORMAT_RGBA8_UNORM);  // fails here, not at the first draw
  return std::unique_ptr<Program>(new Program(std::move(impl), std::move(fragment)));
}

namespace {
Program::Impl::Pipeline& buildPipeline(IRenderDevice* device, Program::Impl& program, TEXTURE_FORMAT format) {
  auto& slot = program.pipelines[static_cast<int>(format)];
  if (slot.state) return slot;
  GraphicsPipelineStateCreateInfo info;
  info.PSODesc.Name = "prism program";
  info.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
  info.GraphicsPipeline.NumRenderTargets = 1;
  info.GraphicsPipeline.RTVFormats[0] = format;
  info.GraphicsPipeline.DSVFormat = TEX_FORMAT_UNKNOWN;
  info.GraphicsPipeline.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  info.GraphicsPipeline.RasterizerDesc.CullMode = CULL_MODE_NONE;
  info.GraphicsPipeline.DepthStencilDesc.DepthEnable = False;
  if (program.blend == Blend::Additive) {
    auto& target = info.GraphicsPipeline.BlendDesc.RenderTargets[0];
    target.BlendEnable = True;
    target.SrcBlend = target.DestBlend = target.SrcBlendAlpha = target.DestBlendAlpha = BLEND_FACTOR_ONE;
    target.BlendOp = target.BlendOpAlpha = BLEND_OPERATION_ADD;
  } else if (program.blend == Blend::Over) {
    auto& target = info.GraphicsPipeline.BlendDesc.RenderTargets[0];
    target.BlendEnable = True;
    target.SrcBlend = target.SrcBlendAlpha = BLEND_FACTOR_ONE;
    target.DestBlend = target.DestBlendAlpha = BLEND_FACTOR_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = BLEND_OPERATION_ADD;
  }
  // Mesh programs: one interleaved buffer; SPIRV-Cross names the vertex
  // inputs TEXCOORD<location>.
  LayoutElement layout[] = {LayoutElement{0, 0, 4, VT_FLOAT32, False}, LayoutElement{1, 0, 2, VT_FLOAT32, False}, LayoutElement{2, 0, 2, VT_FLOAT32, False}};
  if (program.mesh) {
    for (auto& element : layout) element.HLSLSemantic = "TEXCOORD";
    info.GraphicsPipeline.InputLayout.LayoutElements = layout;
    info.GraphicsPipeline.InputLayout.NumElements = 3;
  }
  info.pVS = program.vs;
  info.pPS = program.ps;
  info.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
  // WebGL samples layer textures with clamp-to-edge.
  SamplerDesc sampler;
  const FILTER_TYPE type = program.filter == Filter::Linear ? FILTER_TYPE_LINEAR : FILTER_TYPE_POINT;
  sampler.MinFilter = sampler.MagFilter = sampler.MipFilter = type;
  sampler.AddressU = sampler.AddressV = sampler.AddressW = TEXTURE_ADDRESS_CLAMP;
  std::vector<ImmutableSamplerDesc> samplers;
  for (const auto& name : program.textures) samplers.push_back(ImmutableSamplerDesc{SHADER_TYPE_PIXEL, name.c_str(), sampler});
  info.PSODesc.ResourceLayout.ImmutableSamplers = samplers.data();
  info.PSODesc.ResourceLayout.NumImmutableSamplers = static_cast<Uint32>(samplers.size());
  device->CreateGraphicsPipelineState(info, &slot.state);
  if (!slot.state) { program.pipelines.erase(static_cast<int>(format)); throw std::runtime_error("Could not create the pipeline state."); }
  slot.state->CreateShaderResourceBinding(&slot.binding, true);
  // The HLSL compiler drops a cbuffer the shader never reads.
  if (program.uniforms) {
    if (auto* variable = slot.binding->GetVariableByName(SHADER_TYPE_PIXEL, program.uniformBlock.c_str())) variable->Set(program.uniforms);
  }
  return slot;
}
}  // namespace

void Device::pipeline(Program::Impl& program, int format) { buildPipeline(impl_->device, program, static_cast<TEXTURE_FORMAT>(format)); }

namespace {
void writeUniform(std::uint8_t* block, std::size_t size, const UniformField& field, const std::vector<double>& values) {
  const std::uint32_t perElement = field.components * field.columns;
  const std::uint32_t elements = field.arraySize ? field.arraySize : 1;
  for (std::uint32_t element = 0; element < elements; ++element) {
    for (std::uint32_t column = 0; column < field.columns; ++column) {
      for (std::uint32_t row = 0; row < field.components; ++row) {
        const std::size_t index = static_cast<std::size_t>(element) * perElement + column * field.components + row;
        if (index >= values.size()) return;
        const std::size_t at = field.offset + element * field.arrayStride + column * field.columnStride + row * 4u;
        if (at + 4 > size) return;
        const double value = values[index];
        switch (field.kind) {
          case UniformField::Kind::Float: { const float v = static_cast<float>(value); std::memcpy(block + at, &v, 4); break; }
          case UniformField::Kind::Int: { const std::int32_t v = static_cast<std::int32_t>(value); std::memcpy(block + at, &v, 4); break; }
          case UniformField::Kind::UInt: { const std::uint32_t v = static_cast<std::uint32_t>(std::max(0.0, value)); std::memcpy(block + at, &v, 4); break; }
          case UniformField::Kind::Bool: { const std::uint32_t v = value != 0 ? 1u : 0u; std::memcpy(block + at, &v, 4); break; }
        }
      }
    }
  }
}
}  // namespace

std::unique_ptr<Program> Device::createMeshProgram(const std::string& vertexGlsl, const std::string& fragmentGlsl, Filter filter, Blend blend) {
  return createProgram(vertexGlsl, fragmentGlsl, filter, blend, true);
}

std::unique_ptr<Mesh> Device::createMesh(const std::vector<float>& vertices, const std::vector<std::uint32_t>& indices) {
  if (vertices.empty() || vertices.size() % 8 || indices.empty()) throw std::runtime_error("A mesh needs vertices of 8 floats and indices.");
  auto impl = std::make_unique<Mesh::Impl>();
  BufferDesc vertexDesc;
  vertexDesc.Name = "prism mesh vertices";
  vertexDesc.Size = vertices.size() * sizeof(float);
  vertexDesc.Usage = USAGE_IMMUTABLE;
  vertexDesc.BindFlags = BIND_VERTEX_BUFFER;
  BufferData vertexData{vertices.data(), vertexDesc.Size};
  impl_->device->CreateBuffer(vertexDesc, &vertexData, &impl->vertices);
  BufferDesc indexDesc;
  indexDesc.Name = "prism mesh indices";
  indexDesc.Size = indices.size() * sizeof(std::uint32_t);
  indexDesc.Usage = USAGE_IMMUTABLE;
  indexDesc.BindFlags = BIND_INDEX_BUFFER;
  BufferData indexData{indices.data(), indexDesc.Size};
  impl_->device->CreateBuffer(indexDesc, &indexData, &impl->indices);
  if (!impl->vertices || !impl->indices) throw std::runtime_error("Could not create the mesh buffers.");
  return std::unique_ptr<Mesh>(new Mesh(std::move(impl), indices.size()));
}

void Device::update(Texture& texture, const std::uint8_t* pixels) {
  if (texture.impl_->format != TEX_FORMAT_RGBA8_UNORM) throw std::runtime_error("update writes RGBA8 textures only.");
  Box region{0, texture.width(), 0, texture.height()};
  TextureSubResData data{pixels, static_cast<Uint64>(texture.width()) * 4};
  impl_->context->UpdateTexture(texture.impl_->texture, 0, 0, region, data, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
}

namespace {
std::uint32_t planeTexel(TEXTURE_FORMAT format) { return format == TEX_FORMAT_R8_UNORM ? 1 : format == TEX_FORMAT_RG16_UNORM ? 4 : 2; }
}  // namespace

std::unique_ptr<Texture> Device::createPlane(const std::string& format, std::uint32_t width, std::uint32_t height, const std::uint8_t* texels) {
  static const std::map<std::string, TEXTURE_FORMAT> formats{{"r8", TEX_FORMAT_R8_UNORM}, {"r16", TEX_FORMAT_R16_UNORM}, {"rg8", TEX_FORMAT_RG8_UNORM}, {"rg16", TEX_FORMAT_RG16_UNORM}};
  const auto kind = formats.find(format);
  if (kind == formats.end()) throw std::runtime_error("Unsupported plane format " + format + ".");
  if (!width || !height || width > 16384 || height > 16384) throw std::runtime_error("Texture size must be 1 to 16384 pixels per side.");
  TextureDesc desc;
  desc.Name = "prism video plane";
  desc.Type = RESOURCE_DIM_TEX_2D;
  desc.Width = width;
  desc.Height = height;
  desc.Format = kind->second;
  desc.BindFlags = BIND_SHADER_RESOURCE;
  desc.Usage = USAGE_DEFAULT;
  auto impl = std::make_unique<Texture::Impl>();
  impl->format = desc.Format;
  impl_->device->CreateTexture(desc, nullptr, &impl->texture);
  if (!impl->texture) throw std::runtime_error("Could not create a video plane.");
  auto plane = std::unique_ptr<Texture>(new Texture(std::move(impl), width, height));
  updatePlane(*plane, texels);
  return plane;
}

void Device::updatePlane(Texture& plane, const std::uint8_t* texels) {
  Box region{0, plane.width(), 0, plane.height()};
  TextureSubResData data{texels, static_cast<Uint64>(plane.width()) * planeTexel(plane.impl_->format)};
  impl_->context->UpdateTexture(plane.impl_->texture, 0, 0, region, data, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
}

void Device::beginTiming() {
  Impl& d = *impl_;
  ID3D11DeviceContext* context = d.native();
  if (!context) return;
  // Results that are in, oldest first.
  for (std::size_t i = 0; i < d.timers.size(); ++i) {
    Impl::Timer& timer = d.timers[(d.timer + i) % d.timers.size()];
    if (!timer.waiting) continue;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
    UINT64 from = 0, to = 0;
    if (context->GetData(timer.disjoint, &clock, sizeof clock, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || context->GetData(timer.from, &from, sizeof from, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
        context->GetData(timer.to, &to, sizeof to, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
    timer.waiting = false;
    if (!clock.Disjoint && clock.Frequency && to >= from) d.gpuMs = static_cast<double>(to - from) * 1000 / static_cast<double>(clock.Frequency);
  }
  Impl::Timer& timer = d.timers[d.timer];
  if (timer.waiting) return;  // the GPU is eight frames behind
  if (!timer.disjoint) {
    RefCntAutoPtr<IRenderDeviceD3D11> d3d(d.device, IID_RenderDeviceD3D11);
    ID3D11Device* device = d3d ? d3d->GetD3D11Device() : nullptr;
    const D3D11_QUERY_DESC disjoint{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, stamp{D3D11_QUERY_TIMESTAMP, 0};
    if (!device || FAILED(device->CreateQuery(&disjoint, &timer.disjoint)) || FAILED(device->CreateQuery(&stamp, &timer.from)) || FAILED(device->CreateQuery(&stamp, &timer.to))) { timer = {}; return; }
  }
  context->Begin(timer.disjoint);
  context->End(timer.from);
  d.timing = true;
}

void Device::endTiming() {
  Impl& d = *impl_;
  if (!d.timing) return;
  d.timing = false;
  ID3D11DeviceContext* context = d.native();
  Impl::Timer& timer = d.timers[d.timer];
  context->End(timer.to);
  context->End(timer.disjoint);
  timer.waiting = true;
  d.timer = (d.timer + 1) % d.timers.size();
}

double Device::gpuMs() const { return impl_->gpuMs; }

void Device::frameSent(double now) {
  Impl& d = *impl_;
  ID3D11DeviceContext* context = d.native();
  if (!context) return;
  Impl::Sent mark;
  mark.at = now;
  if (!d.marks.empty()) { mark.end = d.marks.back(); d.marks.pop_back(); }
  else {
    RefCntAutoPtr<IRenderDeviceD3D11> d3d(d.device, IID_RenderDeviceD3D11);
    const D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT, 0};
    if (!d3d || FAILED(d3d->GetD3D11Device()->CreateQuery(&desc, &mark.end))) return;
  }
  context->End(mark.end);
  // Presenting and reading back send what came before them. A frame with
  // neither would wait here for the next one, and be finished that much later.
  context->Flush();
  d.sent.push_back(std::move(mark));
}

bool Device::behind(double now) {
  Impl& d = *impl_;
  ID3D11DeviceContext* context = d.native();
  if (!context) return false;
  // S_FALSE is "not yet"; a lost device answers with an error, and is found out when it draws.
  while (!d.sent.empty() && context->GetData(d.sent.front().end, nullptr, 0, 0) != S_FALSE) {
    d.marks.push_back(d.sent.front().end);
    d.sent.pop_front();
  }
  return d.sent.size() >= 2 && now - d.sent.front().at > 0.1;
}

void Device::copy(const Texture& source, Texture& target) {
  if (source.width() != target.width() || source.height() != target.height() || source.impl_->format != target.impl_->format) throw std::runtime_error("copy needs textures of the same size and format.");
  CopyTextureAttribs attribs{source.impl_->texture, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, target.impl_->texture, RESOURCE_STATE_TRANSITION_MODE_TRANSITION};
  impl_->context->CopyTexture(attribs);
}

void Device::drawMesh(const Program& program, Texture& target, const Mesh& mesh, const UniformValues& uniforms, const TextureBindings& textures) {
  if (!program.impl_->mesh) throw std::runtime_error("drawMesh needs a mesh program.");
  bind(program, target, uniforms, textures);
  IBuffer* buffers[] = {mesh.impl_->vertices};
  const Uint64 offsets[] = {0};
  impl_->context->SetVertexBuffers(0, 1, buffers, offsets, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
  impl_->context->SetIndexBuffer(mesh.impl_->indices, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
  DrawIndexedAttribs attributes;
  attributes.NumIndices = static_cast<Uint32>(mesh.indexCount());
  attributes.IndexType = VT_UINT32;
  attributes.Flags = DRAW_FLAG_VERIFY_ALL;
  impl_->context->DrawIndexed(attributes);
}

void Device::draw(const Program& program, Texture& target, const UniformValues& uniforms, const TextureBindings& textures) {
  if (program.impl_->mesh) throw std::runtime_error("A mesh program draws with drawMesh.");
  bind(program, target, uniforms, textures);
  DrawAttribs attributes{3, DRAW_FLAG_VERIFY_ALL};
  impl_->context->Draw(attributes);
}

void Device::bind(const Program& program, Texture& target, const UniformValues& uniforms, const TextureBindings& textures) {
  IDeviceContext* context = impl_->context;
  Program::Impl& state = *program.impl_;
  if (state.uniforms) {
    std::fill(state.staging.begin(), state.staging.end(), 0);
    for (const auto& field : program.fragment_.uniforms) {
      if (const auto found = uniforms.find(field.name); found != uniforms.end()) writeUniform(state.staging.data(), state.staging.size(), field, found->second);
    }
    void* mapped = nullptr;
    context->MapBuffer(state.uniforms, MAP_WRITE, MAP_FLAG_DISCARD, mapped);
    std::memcpy(mapped, state.staging.data(), state.staging.size());
    context->UnmapBuffer(state.uniforms, MAP_WRITE);
  }
  Program::Impl::Pipeline& chosen = buildPipeline(impl_->device, state, target.impl_->format);
  for (const auto& name : program.fragment_.textures) {
    const auto found = textures.find(name);
    const Texture* texture = found != textures.end() && found->second ? found->second : impl_->blank.get();
    if (texture == &target) throw std::runtime_error("A program cannot sample the texture it renders to.");
    if (auto* variable = chosen.binding->GetVariableByName(SHADER_TYPE_PIXEL, name.c_str())) {
      variable->Set(texture->impl_->texture->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE));
    }
  }
  ITextureView* rtv = target.impl_->texture->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET);
  context->SetRenderTargets(1, &rtv, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
  context->SetPipelineState(chosen.state);
  context->CommitShaderResources(chosen.binding, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
}

void Device::clear(Texture& target) {
  ITextureView* rtv = target.impl_->texture->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET);
  impl_->context->SetRenderTargets(1, &rtv, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
  const float transparent[4] = {0, 0, 0, 0};
  impl_->context->ClearRenderTarget(rtv, transparent, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
}

std::vector<std::uint8_t> Device::readPixels(const Texture& texture, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height) {
  if (!width || !height || x + width > texture.width() || y + height > texture.height()) throw std::runtime_error("readPixels rectangle is outside the texture.");
  if (texture.impl_->format != TEX_FORMAT_RGBA8_UNORM) throw std::runtime_error("readPixels reads RGBA8 textures only.");
  TextureDesc desc;
  desc.Name = "prism readback";
  desc.Type = RESOURCE_DIM_TEX_2D;
  desc.Width = width;
  desc.Height = height;
  desc.Format = TEX_FORMAT_RGBA8_UNORM;
  desc.Usage = USAGE_STAGING;
  desc.CPUAccessFlags = CPU_ACCESS_READ;
  desc.BindFlags = BIND_NONE;
  RefCntAutoPtr<ITexture> staging;
  impl_->device->CreateTexture(desc, nullptr, &staging);
  if (!staging) throw std::runtime_error("Could not create the readback texture.");
  Box region{x, x + width, y, y + height};
  CopyTextureAttribs copy;
  copy.pSrcTexture = texture.impl_->texture;
  copy.pSrcBox = &region;
  copy.SrcTextureTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
  copy.pDstTexture = staging;
  copy.DstTextureTransitionMode = RESOURCE_STATE_TRANSITION_MODE_TRANSITION;
  impl_->context->CopyTexture(copy);
  impl_->context->WaitForIdle();
  MappedTextureSubresource mapped;
  impl_->context->MapTextureSubresource(staging, 0, 0, MAP_READ, MAP_FLAG_NONE, nullptr, mapped);
  if (!mapped.pData) throw std::runtime_error("Could not map the readback texture.");
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t row = 0; row < height; ++row) {
    std::memcpy(pixels.data() + static_cast<std::size_t>(row) * width * 4, static_cast<const std::uint8_t*>(mapped.pData) + row * mapped.Stride, width * 4u);
  }
  impl_->context->UnmapTextureSubresource(staging, 0, 0);
  return pixels;
}

void Device::finish() {
  impl_->context->Flush();
  impl_->context->WaitForIdle();
}

void* Device::nativeDevice() const {
  RefCntAutoPtr<IRenderDeviceD3D11> device(impl_->device, IID_RenderDeviceD3D11);
  return device ? device->GetD3D11Device() : nullptr;
}

void* Device::nativeContext() const {
  RefCntAutoPtr<IDeviceContextD3D11> context(impl_->context, IID_DeviceContextD3D11);
  return context ? context->GetD3D11DeviceContext() : nullptr;
}

void* Device::nativeTexture(const Texture& texture) const {
  RefCntAutoPtr<ITextureD3D11> native(texture.impl_->texture, IID_TextureD3D11);
  return native ? native->GetD3D11Texture() : nullptr;
}

}  // namespace prism::gpu
