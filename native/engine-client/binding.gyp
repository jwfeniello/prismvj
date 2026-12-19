{
  "targets": [{
    "target_name": "prism_engine_client",
    "sources": [
      "engine_client.cc",
      "../../engine/src/platform/clock.cpp",
      "../../engine/src/platform/shared_memory.cpp"
    ],
    "include_dirs": ["../../engine/src"],
    "defines": ["NAPI_VERSION=8", "NOMINMAX", "WIN32_LEAN_AND_MEAN", "_CRT_SECURE_NO_WARNINGS", "_HAS_EXCEPTIONS=1"],
    # Electron's common.gypi sets _HAS_EXCEPTIONS=0, where MSVC's std::exception keeps a
    # pointer to its message instead of a copy: messages built from strings then dangle.
    "defines!": ["_HAS_EXCEPTIONS=0"],
    "cflags_cc": ["-std=c++20", "-fexceptions"],
    "cflags_cc!": ["-fno-exceptions", "-std=gnu++17", "-std=c++17"],
    "conditions": [
      ["OS=='win'", { "libraries": ["advapi32.lib"] }],
      ["OS=='linux'", { "libraries": ["-lrt"] }]
    ],
    "msvs_settings": {
      "VCCLCompilerTool": { "ExceptionHandling": 1, "AdditionalOptions": ["/std:c++20", "/utf-8"] },
      "VCLinkerTool": { "AdditionalOptions": ["/PDBALTPATH:%_PDB%"] }
    }
  }]
}
