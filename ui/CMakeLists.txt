# prism-ui: the Qt 6 UI (docs/cpp-port-plan.md, stage 3). It starts
# prism-engine, talks to it over the control pipe (docs/engine-protocol.md)
# and keeps the project and transport with the stage 2 C++ ports.
#
#   cmake -S ui -B <build> -G Ninja -DCMAKE_PREFIX_PATH=<Qt>/6.x/msvc2022_64
cmake_minimum_required(VERSION 3.24)
project(prism-ui VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.7 REQUIRED COMPONENTS Widgets Network Test GuiPrivate)

set(ENGINE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../engine/src)

function(prism_ui_options target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /EHsc /Zc:__cplusplus)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra)
  endif()
endfunction()

# The engine's protocol, shared memory and model/transport code, built for the UI.
add_library(prism_ui_engine STATIC
  ${ENGINE_SRC}/protocol/frame.cpp
  ${ENGINE_SRC}/protocol/json.cpp
  ${ENGINE_SRC}/protocol/base64.cpp
  ${ENGINE_SRC}/platform/shared_memory.cpp
  ${ENGINE_SRC}/platform/clock.cpp
  ${ENGINE_SRC}/logic/registry.cpp
  ${ENGINE_SRC}/logic/model.cpp
  ${ENGINE_SRC}/logic/transport.cpp
  ${ENGINE_SRC}/logic/playback.cpp
  ${ENGINE_SRC}/logic/composition.cpp
  ${ENGINE_SRC}/logic/prolink.cpp
  ${ENGINE_SRC}/logic/animation.cpp
  ${ENGINE_SRC}/logic/params.cpp
  ${ENGINE_SRC}/logic/apc.cpp
  ${ENGINE_SRC}/logic/apc_manager.cpp
  ${ENGINE_SRC}/logic/shortcuts.cpp
  ${ENGINE_SRC}/logic/smpte.cpp
  ${ENGINE_SRC}/logic/controls.cpp
  ${ENGINE_SRC}/logic/hap_convert.cpp
  ${ENGINE_SRC}/media/image_sequence.cpp
  ${ENGINE_SRC}/output/geometry.cpp
  ${ENGINE_SRC}/output/geometry_json.cpp
  ${ENGINE_SRC}/output/output_model.cpp
  ${ENGINE_SRC}/logic/isf_parse.cpp
  ${ENGINE_SRC}/logic/osc.cpp
  ${ENGINE_SRC}/logic/track_triggers.cpp
  ${ENGINE_SRC}/output/dmx.cpp
)
target_include_directories(prism_ui_engine PUBLIC ${ENGINE_SRC})
prism_ui_options(prism_ui_engine)

add_library(prism_ui_core STATIC
  src/engine_connection.cpp
  src/project_state.cpp
  src/frame_monitor.cpp
  src/clip_grid.cpp
  src/rows.cpp
  src/theme.cpp
  src/workspace.cpp
  src/inspector.cpp
  src/effect_browser.cpp
  src/effect_presets.cpp
  src/effect_stack.cpp
  src/audio_controls.cpp
  src/engine_status.cpp
  src/level_meter.cpp
  src/link_session.cpp
  src/prolink_panel.cpp
  src/prolink_follow.cpp
  src/control_outputs.cpp
  src/controllers.cpp
  src/converter_panel.cpp
  src/files_panel.cpp
  src/isf_library.cpp
  src/isf_online.cpp
  src/isf_library_dialog.cpp
  src/midi_io.cpp
  src/output_editor.cpp
  src/param_control.cpp
  src/property_panel.cpp
  src/output_stage.cpp
  src/shortcuts_panel.cpp
  src/animation_editor.cpp
  src/animation_strip.cpp
  src/texture_monitor.cpp
  src/toasts.cpp
  src/preferences.cpp
  src/startup.cpp
  src/main_window.cpp
)
target_include_directories(prism_ui_core PUBLIC src)
target_link_libraries(prism_ui_core PUBLIC prism_ui_engine Qt6::Widgets Qt6::Network PRIVATE Qt6::GuiPrivate)
if(WIN32)
  target_link_libraries(prism_ui_core PRIVATE d3d11 winmm)
endif()
# Ableton Link, from the submodule (git submodule update --init --recursive).
set(PRISM_LINK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../native/link/vendor" CACHE PATH "Ableton Link's source")
if(EXISTS "${PRISM_LINK_DIR}/include/ableton/Link.hpp" AND EXISTS "${PRISM_LINK_DIR}/modules/asio-standalone/asio/include/asio.hpp")
  set(LINK_DEFINITIONS PRISM_HAS_LINK ASIO_STANDALONE)
  if(WIN32)
    list(APPEND LINK_DEFINITIONS LINK_PLATFORM_WINDOWS=1 _WIN32_WINNT=0x0A00)
    target_link_libraries(prism_ui_core PRIVATE ws2_32 iphlpapi)
  elseif(APPLE)
    list(APPEND LINK_DEFINITIONS LINK_PLATFORM_MACOSX=1)
  else()
    list(APPEND LINK_DEFINITIONS LINK_PLATFORM_LINUX=1)
  endif()
  set_source_files_properties(src/link_session.cpp PROPERTIES SKIP_AUTOMOC ON COMPILE_DEFINITIONS "${LINK_DEFINITIONS}"
    INCLUDE_DIRECTORIES "${PRISM_LINK_DIR}/include;${PRISM_LINK_DIR}/modules/asio-standalone/asio/include")
  if(MSVC)
    set_source_files_properties(src/link_session.cpp PROPERTIES COMPILE_OPTIONS "/bigobj;/W0")
  endif()
else()
  message(STATUS "Ableton Link's source is missing: prism-ui is built without it")
endif()
target_compile_definitions(prism_ui_core PUBLIC
  PRISM_UI_VERSION="${PROJECT_VERSION}"
  PRISM_SOURCE_CATALOG="${CMAKE_CURRENT_SOURCE_DIR}/../engine/catalog/fx-catalog.json")
prism_ui_options(prism_ui_core)

qt_add_executable(prism-ui WIN32 src/main.cpp)
target_link_libraries(prism-ui PRIVATE prism_ui_core)
prism_ui_options(prism-ui)

enable_testing()
qt_add_executable(prism_ui_tests tests/ui_tests.cpp)
target_link_libraries(prism_ui_tests PRIVATE prism_ui_core Qt6::Test)
prism_ui_options(prism_ui_tests)
add_test(NAME ui COMMAND prism_ui_tests)

# Install: prism-ui with Qt's DLLs and plugins (windeployqt through Qt's deploy
# script), the engine and the effect catalog beside it.
#   cmake --install <build> --prefix <folder>
set(PRISM_ENGINE_BINARY "" CACHE FILEPATH "prism-engine to install next to prism-ui")
set(CMAKE_INSTALL_BINDIR ".")
install(TARGETS prism-ui RUNTIME DESTINATION .)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../engine/catalog/fx-catalog.json DESTINATION catalog)
if(PRISM_ENGINE_BINARY)
  install(PROGRAMS ${PRISM_ENGINE_BINARY} DESTINATION .)
  # The DLLs the engine was built against (FFmpeg's, with PRISM_FFMPEG_DIR) sit beside it.
  get_filename_component(PRISM_ENGINE_FOLDER ${PRISM_ENGINE_BINARY} DIRECTORY)
  file(GLOB PRISM_ENGINE_DLLS ${PRISM_ENGINE_FOLDER}/*.dll)
  if(PRISM_ENGINE_DLLS)
    install(FILES ${PRISM_ENGINE_DLLS} DESTINATION .)
  endif()
endif()
if(WIN32)
  # Qt's DLLs beside prism-ui.exe (Windows finds them there), plugins in plugins/.
  qt_generate_deploy_script(TARGET prism-ui OUTPUT_SCRIPT prism_ui_deploy CONTENT [[
qt_deploy_runtime_dependencies(
  EXECUTABLE "$<TARGET_FILE:prism-ui>"
  BIN_DIR .
  LIB_DIR .
  PLUGINS_DIR plugins
  NO_TRANSLATIONS
)
]])
else()
  qt_generate_deploy_app_script(TARGET prism-ui OUTPUT_SCRIPT prism_ui_deploy NO_UNSUPPORTED_PLATFORM_ERROR)
endif()
install(SCRIPT ${prism_ui_deploy})
