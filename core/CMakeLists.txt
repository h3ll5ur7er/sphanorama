# Found by pattern, so that adding or deleting a source is one change rather than two.
# CONFIGURE_DEPENDS re-checks the pattern on every build.
file(GLOB_RECURSE SPHANORAMA_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
# A library of its own below, because it alone links OpenCV.
list(FILTER SPHANORAMA_CORE_SOURCES EXCLUDE REGEX "/feature_registration_engine\\.cpp$")
add_library(sphanorama_core ${SPHANORAMA_CORE_SOURCES})

# `bridge/runtime.h` still asks before it composes the OpenCV-backed engine.
target_compile_definitions(sphanorama_core PUBLIC SPHANORAMA_WITH_OPENCV=1)

target_include_directories(sphanorama_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(sphanorama_core PUBLIC sphanorama_contracts PRIVATE sphanorama_stb)

# Exceptions and RTTI are off in the core: nothing may throw across the WASM boundary (ADR 0006),
# and both cost binary size we have budgeted away. The registration engine below takes
# `-fexceptions` back, because `cv::Exception` is how OpenCV reports ordinary failure, and it
# converts at its own edge (ADR 0052).
#
# -fno-rtti is PUBLIC rather than PRIVATE because it changes what the compiler emits for a class,
# not just how this library is built. A consumer compiled with RTTI references type info the core
# never emitted, and the link fails — or worse, succeeds by luck under one build type and not
# another. Anything linking the core is built the same way.
target_compile_options(sphanorama_core PUBLIC -fno-rtti)
target_compile_options(sphanorama_core PRIVATE
  -fno-exceptions
  -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)

# The registration engine is a library of its own because it alone links OpenCV, and OpenCV throws:
# this source may throw and must catch (ADR 0052). Under WebAssembly a throw with no
# exception-handling runtime linked aborts the module, and nothing warns at link time, so the link
# flag is this library's interface: whatever links the engine links the runtime (ADR 0069).
add_library(sphanorama_registration
  src/engines/registration_engine/feature_registration_engine.cpp)
target_link_libraries(sphanorama_registration PUBLIC sphanorama_core PRIVATE sphanorama_opencv)
target_compile_options(sphanorama_registration PRIVATE
  -fexceptions
  -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
if(EMSCRIPTEN)
  target_link_options(sphanorama_registration INTERFACE -fwasm-exceptions)
endif()
