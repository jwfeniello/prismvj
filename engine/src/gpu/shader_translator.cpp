#include "gpu/shader_translator.h"

#include <mutex>
#include <regex>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <spirv_hlsl.hpp>

namespace prism::gpu {

namespace {

constexpr const char* kUniformBlock = "PrismUniforms";

void initializeOnce() {
  static std::once_flag once;
  std::call_once(once, [] { glslang::InitializeProcess(); });
}

std::vector<std::uint32_t> compileToSpirv(Stage stage, const std::string& glsl) {
  initializeOnce();
  const EShLanguage language = stage == Stage::Vertex ? EShLangVertex : EShLangFragment;
  glslang::TShader shader(language);
  // glslang requires ES 310 for SPIR-V; 310 accepts every 300 es construct
  // the catalog uses, so the directive is raised before compiling.
  std::string source = std::regex_replace(glsl, std::regex(R"(^\s*#version\s+300\s+es)"), "#version 310 es");
  const char* sources[] = {source.c_str()};
  shader.setStrings(sources, 1);
  // GLSL ES 300 with Vulkan semantics relaxed: loose uniforms go into one
  // block, and bindings and locations are assigned automatically.
  shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientVulkan, 100);
  shader.setEnvInputVulkanRulesRelaxed();
  shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
  shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
  shader.setGlobalUniformBlockName(kUniformBlock);
  shader.setGlobalUniformSet(0);
  shader.setGlobalUniformBinding(0);
  shader.setAutoMapBindings(true);
  shader.setAutoMapLocations(true);
  const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
  if (!shader.parse(GetDefaultResources(), 310, EEsProfile, false, false, messages)) {
    throw TranslateError(std::string("GLSL compile failed: ") + shader.getInfoLog());
  }
  glslang::TProgram program;
  program.addShader(&shader);
  if (!program.link(messages) || !program.mapIO()) {
    throw TranslateError(std::string("GLSL link failed: ") + program.getInfoLog());
  }
  std::vector<std::uint32_t> spirv;
  glslang::SpvOptions options;
  options.generateDebugInfo = false;
  options.disableOptimizer = true;
  glslang::GlslangToSpv(*program.getIntermediate(language), spirv, &options);
  return spirv;
}

UniformField::Kind kindOf(const spirv_cross::SPIRType& type) {
  switch (type.basetype) {
    case spirv_cross::SPIRType::Int: return UniformField::Kind::Int;
    case spirv_cross::SPIRType::UInt: return UniformField::Kind::UInt;
    case spirv_cross::SPIRType::Boolean: return UniformField::Kind::Bool;
    case spirv_cross::SPIRType::Float: return UniformField::Kind::Float;
    default: throw TranslateError("Unsupported uniform type in the default block.");
  }
}

}  // namespace

TranslatedShader translate(Stage stage, const std::string& glsl) {
  const std::vector<std::uint32_t> spirv = compileToSpirv(stage, glsl);
  TranslatedShader result;
  try {
    spirv_cross::CompilerHLSL compiler(spirv);
    auto common = compiler.get_common_options();
    common.vertex.flip_vert_y = stage == Stage::Vertex;
    common.vertex.fixup_clipspace = false;
    compiler.set_common_options(common);
    spirv_cross::CompilerHLSL::Options hlsl;
    hlsl.shader_model = 50;
    compiler.set_hlsl_options(hlsl);

    const spirv_cross::ShaderResources resources = compiler.get_shader_resources();
    for (const auto& buffer : resources.uniform_buffers) {
      const auto& type = compiler.get_type(buffer.base_type_id);
      if (compiler.get_name(type.self) != kUniformBlock && compiler.get_name(buffer.id) != kUniformBlock && buffer.name != kUniformBlock) {
        throw TranslateError("Uniform blocks other than the default block are not supported yet.");
      }
      // A stable name for binding: SPIRV-Cross names the HLSL cbuffer after
      // the block type, so the type carries the name the device binds.
      compiler.set_name(type.self, kUniformBlock);
      compiler.set_name(buffer.id, std::string(kUniformBlock) + "_");
      result.uniformBlock = kUniformBlock;
      result.uniformBlockSize = static_cast<std::uint32_t>(compiler.get_declared_struct_size(type));
      for (std::uint32_t i = 0; i < type.member_types.size(); ++i) {
        const auto& member = compiler.get_type(type.member_types[i]);
        UniformField field;
        field.name = compiler.get_member_name(type.self, i);
        field.kind = kindOf(member);
        field.offset = compiler.type_struct_member_offset(type, i);
        field.columns = member.columns;
        field.components = member.vecsize;
        if (member.columns > 1) field.columnStride = compiler.type_struct_member_matrix_stride(type, i);
        if (!member.array.empty()) {
          field.arraySize = member.array[0];
          field.arrayStride = compiler.type_struct_member_array_stride(type, i);
        }
        result.uniforms.push_back(std::move(field));
      }
    }
    for (const auto& image : resources.sampled_images) result.textures.push_back(compiler.get_name(image.id));
    result.hlsl = compiler.compile();
  } catch (const spirv_cross::CompilerError& problem) {
    throw TranslateError(std::string("HLSL translation failed: ") + problem.what());
  }
  // SPIRV-Cross names the sampler of combined sampler `t` "_t_sampler";
  // Diligent's combined-sampler convention expects "t_sampler".
  for (const auto& texture : result.textures) {
    const std::regex pattern("\\b_" + texture + "_sampler\\b");
    result.hlsl = std::regex_replace(result.hlsl, pattern, texture + "_sampler");
  }
  return result;
}

}  // namespace prism::gpu
