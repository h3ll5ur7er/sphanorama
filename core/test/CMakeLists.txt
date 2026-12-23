include(FetchContent)

# The commit of v1.15.2. A tag can move and a commit cannot.
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        b514bdc898e2951020cbdca1304b75f5950d1f59
  GIT_SHALLOW    TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

# Found by pattern: a new test file is picked up by the next build, with no list to remember.
file(GLOB_RECURSE SPHANORAMA_TEST_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp" "${CMAKE_SOURCE_DIR}/bridge/test/*.cpp")
# A program of its own, which the WASM build makes (wasm_accuracy.cmake).
list(FILTER SPHANORAMA_TEST_SOURCES EXCLUDE REGEX "/registration_accuracy_wasm\\.cpp$")

add_executable(sphanorama_tests ${SPHANORAMA_TEST_SOURCES})
target_include_directories(sphanorama_tests PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/bridge")
target_link_libraries(sphanorama_tests PRIVATE
  sphanorama_core sphanorama_bridge sphanorama_registration sphanorama_opencv sphanorama_stb
  GTest::gtest_main)
target_compile_options(sphanorama_tests PRIVATE -Wall -Wextra -Werror)
# A path rather than a copy in the build tree, which could go stale without anybody noticing.
target_compile_definitions(sphanorama_tests
  PRIVATE SPHANORAMA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

# Chosen rather than ctest's 1500 seconds. The slowest case has taken 153 seconds on a machine with
# several times more work than cores; the rest is for a cold `uv run`, which resolves its environment
# inside the case.
gtest_discover_tests(sphanorama_tests PROPERTIES TIMEOUT 300)
