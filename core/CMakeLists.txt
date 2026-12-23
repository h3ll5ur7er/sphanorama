# Found by pattern, so that adding or deleting a source is one change rather than two.
# CONFIGURE_DEPENDS re-checks the pattern on every build.
file(GLOB_RECURSE SPHANORAMA_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
# A library of its own below, because it alone links OpenCV.
list(FILTER SPHANORAMA_CORE_SOURCES EXCLUDE REGEX "/feature_registration_engine\\.cpp$")
add_library(sphanorama_core ${SPHANORAMA_CORE_SOURCES})

target_include_directories(sphanorama_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(sphanorama_core PUBLIC sphanorama_contracts PRIVATE sphanorama_stb)

# Exceptions and RTTI are off in the core: nothing may throw across the WASM boundary (ADR 0006),
# and both cost binary size we have budgeted away. The registration engine below takes
# `-fexceptions` back, because `cv::Exception` is how OpenCV reports ordinary failure, and it
# converts at its own edge (ADR 0052).
#
# -fno-rtti is PUBLIC because a consumer compiled with RTTI refers to type information that the core
# does not have, and may fail to link.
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
