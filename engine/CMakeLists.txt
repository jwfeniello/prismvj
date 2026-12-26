# PrismVJ native engine (docs/cpp-port-plan.md, milestone 1A).
#
# Protocol framing, a small JSON reader/writer, the control-pipe server, the
# status block, the engine frame loop and, on Windows, the GPU layer
# (prism::gpu over Diligent Core with Direct3D 11, and the GLSL ES to HLSL
# translator). Without PRISM_GPU the engine builds with no third-party code.
#
#   cmake -S engine -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build <build>
#   ctest --test-dir <build> --output-on-failure
cmake_minimum_required(VERSION 3.24)
project(prism_engine VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32)
  set(PRISM_GPU_DEFAULT ON)
else()
  set(PRISM_GPU_DEFAULT OFF)  # Vulkan backend: later in stage 1
endif()
option(PRISM_GPU "Build the GPU layer (fetches Diligent Core, glslang and SPIRV-Cross)" ${PRISM_GPU_DEFAULT})

# Warnings apply to PrismVJ's own targets, not to third-party code.
function(prism_target_options target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /EHsc)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endfunction()

# Protocol: framing and JSON.
add_library(prism_protocol STATIC
  src/protocol/frame.cpp
  src/protocol/json.cpp
  src/protocol/base64.cpp
)
target_include_directories(prism_protocol PUBLIC src)
prism_target_options(prism_protocol)

# Control pipe: Windows named pipe or Unix domain socket.
add_library(prism_ipc STATIC
  src/ipc/pipe.cpp
  src/ipc/session.cpp
)
target_link_libraries(prism_ipc PUBLIC prism_protocol)
prism_target_options(prism_ipc)
if(WIN32)
  target_link_libraries(prism_ipc PUBLIC advapi32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(prism_ipc PUBLIC Threads::Threads)
endif()

# Clock and shared memory (status block, CPU monitor ring).
add_library(prism_platform STATIC
  src/platform/clock.cpp
  src/platform/shared_memory.cpp
  src/status/status_block.cpp
  src/status/frame_ring.cpp
)
target_include_directories(prism_platform PUBLIC src)
prism_target_options(prism_platform)
if(WIN32)
  target_link_libraries(prism_platform PUBLIC advapi32)
elseif(NOT APPLE)
  target_link_libraries(prism_platform PUBLIC rt)
endif()

# Output logic without GPU code (milestone 1F): projection-mapping geometry,
# Advanced Output normalization, DMX sampling and the Art-Net/sACN codec.
# native/spec builds the same sources into the test binding.
add_library(prism_output_logic STATIC
  src/output/geometry.cpp
  src/output/geometry_json.cpp
  src/output/output_model.cpp
  src/output/dmx.cpp
  src/output/dmx_packets.cpp
  src/output/dmx_sender.cpp
  src/output/dmx_input.cpp
)
target_link_libraries(prism_output_logic PUBLIC prism_protocol)
if(WIN32)
  target_link_libraries(prism_output_logic PUBLIC ws2_32)
endif()
prism_target_options(prism_output_logic)

# Model and clock logic (stage 2): SMPTE/LTC so far. native/spec builds the
# same sources into the test binding.
add_library(prism_logic STATIC
  src/logic/smpte.cpp
  src/logic/track_triggers.cpp
  src/logic/registry.cpp
  src/logic/model.cpp
  src/logic/transport.cpp
  src/logic/playback.cpp
  src/logic/composition.cpp
  src/logic/animation.cpp
  src/logic/prolink.cpp
  src/logic/prolink_client.cpp
  src/logic/apc.cpp
  src/logic/apc_manager.cpp
  src/logic/controls.cpp
  src/logic/osc.cpp
  src/logic/hap_convert.cpp
  src/logic/isf_parse.cpp
  src/logic/osc_input.cpp
  src/logic/params.cpp
  src/logic/shortcuts.cpp
)
target_link_libraries(prism_logic PUBLIC prism_protocol)
if(WIN32)
  target_link_libraries(prism_logic PUBLIC ws2_32 iphlpapi)
endif()
prism_target_options(prism_logic)

# Engine core: frame loop, status publishing, command handlers.
add_library(prism_core STATIC
  src/core/engine.cpp
  # Audio needs neither the GPU layer nor FFmpeg (which only decodes files).
  src/audio/audio_track.cpp src/audio/mixer.cpp src/audio/effects.cpp src/audio/analysis.cpp src/audio/audio_output.cpp src/audio/audio_input.cpp
)
if(WIN32)
  target_link_libraries(prism_core PUBLIC ole32 avrt)
endif()
target_link_libraries(prism_core PUBLIC prism_ipc prism_platform prism_output_logic prism_logic)
prism_target_options(prism_core)

if(PRISM_GPU)
  include(cmake/gpu-deps.cmake)
  add_library(prism_gpu STATIC
    src/gpu/shader_translator.cpp
    src/gpu/device.cpp src/gpu/readback.cpp
  )
  target_include_directories(prism_gpu PUBLIC src PRIVATE ${diligentcore_SOURCE_DIR}/Common/interface)
  target_link_libraries(prism_gpu
    PUBLIC Diligent-GraphicsEngineD3D11-static prism_protocol
    PRIVATE glslang SPIRV glslang-default-resource-limits spirv-cross-hlsl spirv-cross-glsl spirv-cross-core d3d11)
  prism_target_options(prism_gpu)

  # Spout (BSD-2-Clause), vendored in native/video/vendor.
  set(PRISM_SPOUT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../native/video/vendor/spout)
  add_library(prism_spout_vendor STATIC
    ${PRISM_SPOUT_DIR}/SpoutDX.cpp ${PRISM_SPOUT_DIR}/SpoutDirectX.cpp ${PRISM_SPOUT_DIR}/SpoutSenderNames.cpp
    ${PRISM_SPOUT_DIR}/SpoutFrameCount.cpp ${PRISM_SPOUT_DIR}/SpoutCopy.cpp ${PRISM_SPOUT_DIR}/SpoutUtils.cpp
    ${PRISM_SPOUT_DIR}/SpoutSharedMemory.cpp)
  target_include_directories(prism_spout_vendor PUBLIC ${PRISM_SPOUT_DIR})
  target_compile_definitions(prism_spout_vendor PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(prism_spout_vendor PUBLIC d3d11 dxgi winmm psapi version shell32 advapi32)

  add_library(prism_output STATIC src/output/spout_sender.cpp src/output/shared_monitor.cpp)
  target_link_libraries(prism_output PUBLIC prism_gpu PRIVATE prism_spout_vendor)
  prism_target_options(prism_output)

  # FFmpeg (milestone 1D): a shared dev build (include/, lib/*.lib, bin/*.dll),
  # e.g. BtbN's win64-gpl-shared. Without it, movies other than HAP/DXV are refused.
  set(PRISM_FFMPEG_DIR "" CACHE PATH "FFmpeg shared dev build for movie decoding")
  if(PRISM_FFMPEG_DIR)
    target_sources(prism_core PRIVATE src/media/ffmpeg_video.cpp src/media/recorder.cpp)
    target_include_directories(prism_core PRIVATE ${PRISM_FFMPEG_DIR}/include)
    target_compile_definitions(prism_core PUBLIC PRISM_HAS_FFMPEG)
    foreach(lib avformat avcodec avutil swscale swresample)
      find_library(PRISM_FFMPEG_${lib} NAMES ${lib} PATHS ${PRISM_FFMPEG_DIR}/lib NO_DEFAULT_PATH REQUIRED)
      target_link_libraries(prism_core PUBLIC ${PRISM_FFMPEG_${lib}})
    endforeach()
    # The DLLs beside prism-engine (and the tests), as Windows loads them from there.
    # Only the libraries the engine loads (avformat needs avcodec, avutil and swresample).
    file(GLOB PRISM_FFMPEG_DLLS ${PRISM_FFMPEG_DIR}/bin/avformat-*.dll ${PRISM_FFMPEG_DIR}/bin/avcodec-*.dll ${PRISM_FFMPEG_DIR}/bin/avutil-*.dll
         ${PRISM_FFMPEG_DIR}/bin/swscale-*.dll ${PRISM_FFMPEG_DIR}/bin/swresample-*.dll)
    file(COPY ${PRISM_FFMPEG_DLLS} DESTINATION ${CMAKE_BINARY_DIR})
  endif()
  if(WIN32)
    target_link_libraries(prism_core PUBLIC user32 gdi32 shcore dxgi d3d11)
  endif()
  target_sources(prism_core PRIVATE src/core/catalog.cpp src/core/compositor.cpp src/core/isf.cpp src/media/image_decoder.cpp src/media/text_animator.cpp src/media/hap.cpp src/media/dxv.cpp src/media/gif.cpp src/media/image_sequence.cpp src/media/frame_prefetch.cpp src/media/png_writer.cpp src/output/mapper.cpp src/output/display_windows.cpp src/output/display_clock.cpp src/media/canvas2d.cpp src/output/ndi.cpp src/media/live_input.cpp)
  # NDI: the MIT-licensed headers only; the runtime is the one the user installed.
  target_include_directories(prism_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../native/video/vendor/ndi)
  target_link_libraries(prism_core PRIVATE prism_spout_vendor mf mfplat mfreadwrite mfuuid propsys)
  target_link_libraries(prism_core PRIVATE windowscodecs ole32 d2d1 dwrite)
  target_link_libraries(prism_core PUBLIC prism_gpu prism_output)
  target_compile_definitions(prism_core PUBLIC PRISM_HAS_GPU=1)
endif()

add_executable(prism-engine src/main.cpp)
target_link_libraries(prism-engine PRIVATE prism_core)
target_compile_definitions(prism-engine PRIVATE PRISM_ENGINE_VERSION="${PROJECT_VERSION}")
prism_target_options(prism-engine)
# The engine loads the catalog from next to its executable (Catalog::defaultPath).
add_custom_command(TARGET prism-engine POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/catalog/fx-catalog.json $<TARGET_FILE_DIR:prism-engine>/fx-catalog.json)

enable_testing()
add_executable(prism_engine_tests tests/protocol_tests.cpp)
target_link_libraries(prism_engine_tests PRIVATE prism_core)
if(PRISM_GPU AND WIN32)
  # A stand-in for the NDI runtime, for tests (PRISM_NDI_LIBRARY): what is sent
  # under a name is received under it, in the same process.
  add_library(prism_fake_ndi SHARED tests/fake_ndi.cpp)
  target_include_directories(prism_fake_ndi PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../native/video/vendor/ndi)
endif()
target_compile_definitions(prism_engine_tests PRIVATE PRISM_ENGINE_VERSION="${PROJECT_VERSION}")
prism_target_options(prism_engine_tests)
add_test(NAME protocol COMMAND prism_engine_tests)
