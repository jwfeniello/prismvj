{
  "targets": [{
    "target_name": "prism_spec",
    "sources": [
      "spec.cc",
      "../../engine/src/protocol/json.cpp",
      "../../engine/src/output/geometry.cpp",
      "../../engine/src/output/geometry_json.cpp",
      "../../engine/src/output/output_model.cpp",
      "../../engine/src/output/dmx.cpp",
      "../../engine/src/output/dmx_packets.cpp",
      "../../engine/src/output/dmx_input.cpp",
      "../../engine/src/logic/smpte.cpp",
      "../../engine/src/logic/track_triggers.cpp",
      "../../engine/src/logic/registry.cpp",
      "../../engine/src/logic/model.cpp",
      "../../engine/src/logic/transport.cpp",
      "../../engine/src/logic/composition.cpp",
      "../../engine/src/logic/animation.cpp",
      "../../engine/src/logic/prolink.cpp",
      "../../engine/src/logic/prolink_client.cpp",
      "../../engine/src/logic/apc.cpp",
      "../../engine/src/logic/apc_manager.cpp",
      "../../engine/src/logic/controls.cpp",
      "../../engine/src/logic/osc.cpp",
      "../../engine/src/logic/hap_convert.cpp",
      "../../engine/src/logic/isf_parse.cpp",
      "../../engine/src/logic/params.cpp",
      "../../engine/src/logic/shortcuts.cpp"
    ],
    "include_dirs": ["../../engine/src"],
    "defines": ["NAPI_VERSION=8", "NOMINMAX", "WIN32_LEAN_AND_MEAN", "_CRT_SECURE_NO_WARNINGS", "_HAS_EXCEPTIONS=1"],
    # Electron's common.gypi sets _HAS_EXCEPTIONS=0, where MSVC's std::exception keeps a
    # pointer to its message instead of a copy: messages built from strings then dangle.
    "defines!": ["_HAS_EXCEPTIONS=0"],
    "cflags_cc": ["-std=c++20", "-fexceptions"],
    "cflags_cc!": ["-fno-exceptions", "-std=gnu++17", "-std=c++17"],
    "conditions": [["OS=='win'", { "libraries": ["ws2_32.lib", "iphlpapi.lib"] }]],
    "msvs_settings": {
      "VCCLCompilerTool": { "ExceptionHandling": 1, "AdditionalOptions": ["/std:c++20", "/utf-8"] },
      "VCLinkerTool": { "AdditionalOptions": ["/PDBALTPATH:%_PDB%"] }
    }
  }]
}
