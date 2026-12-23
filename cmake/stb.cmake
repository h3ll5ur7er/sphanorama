# stb's image writer and reader (ADR 0087): `stb_image_write.h` writes the exported JPEG inside the
# core, and `stb_image.h` decodes one back in the tests.
#
# By git at a commit, and then by the hash of each header, which says what arrived. The commit is
# not the tip of a branch, so the clone is a whole one, of fourteen megabytes.

include(FetchContent)

# Plain, not a cache variable, so that a bump reaches an existing build tree.
set(SPHANORAMA_STB_COMMIT "fede005abaf93d9d7f3a679d1999b2db341b360f")

FetchContent_Declare(stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG        ${SPHANORAMA_STB_COMMIT}
  GIT_SHALLOW    FALSE
)
# stb has no CMakeLists, so making it available only populates it.
FetchContent_MakeAvailable(stb)

foreach(pair
    "stb_image_write.h=cbd5f0ad7a9cf4468affb36354a1d2338034f2c12473cf1a8e32053cb6914a05"
    "stb_image.h=594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3")
  string(REPLACE "=" ";" parts "${pair}")
  list(GET parts 0 header)
  list(GET parts 1 expected)
  file(SHA256 "${stb_SOURCE_DIR}/${header}" actual)
  if(NOT actual STREQUAL expected)
    message(FATAL_ERROR
      "${header} in ${stb_SOURCE_DIR} is not the file this build pins: SHA-256 ${actual}, "
      "expected ${expected}. A bump moves SPHANORAMA_STB_COMMIT and both digests together.")
  endif()
endforeach()

# Header-only. SYSTEM, so its own code is held to its own warnings rather than to our -Werror.
add_library(sphanorama_stb INTERFACE)
target_include_directories(sphanorama_stb SYSTEM INTERFACE "${stb_SOURCE_DIR}")
