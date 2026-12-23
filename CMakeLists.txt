# 3.25 rather than 3.24 because `CMakePresets.json` declares `"version": 6`, which CMake's own
# manual dates to 3.25 — so 3.24 could configure this project by hand and not by preset, which is
# the only way anything here is built.
cmake_minimum_required(VERSION 3.25)
# C is for OpenCV's zlib. Named here so that its flags exist before cmake/opencv.cmake adds to them.
project(sphanorama LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SPHANORAMA_BUILD_TESTS "Build the native test suite" ON)

if(EMSCRIPTEN)
  # OpenCV throws, and one engine catches it (ADR 0052). WebAssembly's own exceptions rather than
  # Emscripten's JavaScript ones, for the reasons in ADR 0069.
  add_compile_options(-fwasm-exceptions)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/opencv.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/stb.cmake")

# The contracts directory is the include root rather than being mirrored into core/include:
# two copies of an interface is exactly the drift problem the contract-check exists to prevent.
# See docs/adr/0008-contracts-are-the-include-path.md.
add_library(sphanorama_contracts INTERFACE)
target_include_directories(sphanorama_contracts INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/contracts/cpp")

add_subdirectory(core)
add_subdirectory(bridge)
if(EMSCRIPTEN)
  include("${CMAKE_CURRENT_SOURCE_DIR}/core/test/wasm_accuracy.cmake")
endif()

if(SPHANORAMA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(core/test)
endif()
