# GoogleTest, for the native suite and for the contract suites that run in the WebAssembly build.

include(FetchContent)

# The commit of v1.15.2. A tag can move and a commit cannot.
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        b514bdc898e2951020cbdca1304b75f5950d1f59
  GIT_SHALLOW    TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
if(EMSCRIPTEN)
  # A build with threads needs a heap the browser will not share here (ADR 0088).
  set(gtest_disable_pthreads ON CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
endif()
FetchContent_MakeAvailable(googletest)
