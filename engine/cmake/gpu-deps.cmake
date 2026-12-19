# GPU dependencies for prism::gpu (docs/cpp-port-plan.md, section 3):
# Diligent Core (Apache-2.0) with only the Direct3D 11 backend, and the
# glslang (BSD-3/Apache-2.0) and SPIRV-Cross (Apache-2.0) copies pinned by that
# Diligent release, which translate the GLSL ES catalog shaders to HLSL.
#
# The sources are fetched at configure time. To reuse a local clone (with the
# xxHash, glslang, SPIRV-Cross, SPIRV-Headers and SPIRV-Tools submodules), pass
#   -DFETCHCONTENT_SOURCE_DIR_DILIGENTCORE=<path>
include(FetchContent)

set(PRISM_DILIGENT_TAG v2.5.6 CACHE STRING "Diligent Core release")
FetchContent_Declare(DiligentCore
  GIT_REPOSITORY https://github.com/DiligentGraphics/DiligentCore.git
  GIT_TAG ${PRISM_DILIGENT_TAG}
  GIT_SHALLOW TRUE
  GIT_SUBMODULES ThirdParty/xxHash ThirdParty/glslang ThirdParty/SPIRV-Cross ThirdParty/SPIRV-Headers ThirdParty/SPIRV-Tools
  GIT_PROGRESS TRUE
)

# Diligent's Direct3D 11 backend uses ATL's CComPtr. Visual Studio Build Tools
# often lack the ATL component; a small stand-in covers what Diligent uses.
include(CheckIncludeFileCXX)
check_include_file_cxx(atlbase.h PRISM_HAVE_ATL)
if(WIN32 AND NOT PRISM_HAVE_ATL)
  message(STATUS "ATL not installed: using engine/cmake/atl-shim")
  string(APPEND CMAKE_CXX_FLAGS " /I\"${CMAKE_CURRENT_LIST_DIR}/atl-shim\"")
endif()

# Direct3D 11 only, no tools, tests or installation.
foreach(option DILIGENT_NO_DIRECT3D12 DILIGENT_NO_OPENGL DILIGENT_NO_VULKAN DILIGENT_NO_METAL DILIGENT_NO_WEBGPU
               DILIGENT_NO_ARCHIVER DILIGENT_NO_GLSLANG DILIGENT_NO_HLSL DILIGENT_NO_FORMAT_VALIDATION)
  set(${option} ON CACHE BOOL "" FORCE)
endforeach()
set(DILIGENT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(DILIGENT_INSTALL_CORE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(DiligentCore)

# glslang: the compiler and SPIR-V back end only.
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
set(ENABLE_PCH OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
add_subdirectory(${diligentcore_SOURCE_DIR}/ThirdParty/glslang ${CMAKE_BINARY_DIR}/third_party/glslang EXCLUDE_FROM_ALL)

# SPIRV-Cross: the HLSL writer and what it needs.
foreach(option SPIRV_CROSS_CLI SPIRV_CROSS_ENABLE_TESTS SPIRV_CROSS_ENABLE_MSL SPIRV_CROSS_ENABLE_CPP SPIRV_CROSS_ENABLE_REFLECT
               SPIRV_CROSS_ENABLE_C_API SPIRV_CROSS_ENABLE_UTIL)
  set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
add_subdirectory(${diligentcore_SOURCE_DIR}/ThirdParty/SPIRV-Cross ${CMAKE_BINARY_DIR}/third_party/spirv-cross EXCLUDE_FROM_ALL)
