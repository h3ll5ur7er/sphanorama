include(FetchContent)

# Pinned. A floating dependency turns an unrelated upstream change into a red build on a day
# nobody touched this repo.
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.15.2
  GIT_SHALLOW    TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

# Found by pattern: a new test file is picked up by the next build, with no list to remember.
file(GLOB_RECURSE SPHANORAMA_TEST_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp" "${CMAKE_SOURCE_DIR}/bridge/test/*.cpp")
# A program of its own, which the WASM builds make (wasm_accuracy.cmake).
list(FILTER SPHANORAMA_TEST_SOURCES EXCLUDE REGEX "/registration_accuracy_wasm\\.cpp$")
if(NOT SPHANORAMA_WITH_OPENCV)
  # What needs the registration engine (ADR 0052), or a rendered dataset, whose `truth.json` is read
  # with `cv::FileStorage`.
  list(FILTER SPHANORAMA_TEST_SOURCES EXCLUDE REGEX
       "/(camera_model_opencv_test|registration_[a-z_]+_test|[a-z_]+_accuracy_test|rendered_dataset_test|whole_capture_test|synthetic_dataset(_test)?)\\.cpp$")
endif()

add_executable(sphanorama_tests ${SPHANORAMA_TEST_SOURCES})
target_include_directories(sphanorama_tests PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/bridge")
if(SPHANORAMA_WITH_OPENCV)
  # No -frtti here, and the absence is the interesting part. This target used to carry one, on the
  # theory that OpenCV's headers need RTTI and the core exports -fno-rtti PUBLIC (ADR 0012). Both
  # halves were wrong. CMake emits a target's own COMPILE_OPTIONS *before* the INTERFACE options it
  # inherits, so the command line read `-frtti … -fno-rtti` and the inherited flag won — the flag
  # never did anything. And it compiled anyway, which is the part that matters: the subset of OpenCV
  # this depends on does not need RTTI, so nothing is being worked around.
  #
  # A reviewer found it by reading compile_commands.json rather than the CMakeLists, which is the
  # only place the answer was visible.
  target_link_libraries(sphanorama_tests PRIVATE sphanorama_registration sphanorama_opencv)

  # The one source here that has to catch: `cv::Exception` is how OpenCV reports ordinary failure,
  # and the loader turns it into a `Result` at its own edge, as the registration engine does.
  set_source_files_properties(support/synthetic_dataset.cpp
    PROPERTIES COMPILE_OPTIONS "-fexceptions")

  # Where the committed dataset lives. A path rather than a copy into the build tree: the fixture is
  # read and never written, and a test that silently read a stale copy is the failure this whole
  # harness exists to avoid.
  target_compile_definitions(sphanorama_tests
    PRIVATE SPHANORAMA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
endif()
target_link_libraries(sphanorama_tests PRIVATE sphanorama_core sphanorama_bridge GTest::gtest_main
                                               sphanorama_stb)
target_compile_options(sphanorama_tests PRIVATE -Wall -Wextra -Werror)

# Chosen rather than ctest's 1500 seconds. The slowest cases take half a minute under ASan and three
# times that on a busy machine; the rest is for a cold `uv run`, which resolves its environment
# inside the case.
gtest_discover_tests(sphanorama_tests PROPERTIES TIMEOUT 300)
