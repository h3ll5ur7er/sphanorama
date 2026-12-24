# OpenCV, fetched and built from source, cut down to the modules that the core uses (ADR 0005, ADR 0069).
#
# From source and pinned: a floating dependency would turn somebody else's change into a red build here, and
# no distribution's package is the one that the WebAssembly build compiles. The first build is long, and
# stays in the build directory.

include(FetchContent)

# The pin check below runs git, and FetchContent finds one only for its own use.
find_package(Git REQUIRED)

# The commit, not the tag, which can move. The tag says which release it is, and a bump moves both.
# Plain variables, since an existing build tree would keep the old value of a cached one.
set(SPHANORAMA_OPENCV_TAG "4.10.0")
set(SPHANORAMA_OPENCV_COMMIT "71d3237a093b60a27601c20e9ee6c3e52154e8b1")

# ADR 0005's six modules. `BUILD_LIST` prunes the configure step itself, so no other is compiled.
set(SPHANORAMA_OPENCV_MODULES core imgproc features2d calib3d photo flann)

# Everything below is set before the subdirectory is added, because OpenCV reads these at configure
# time. FORCE because OpenCV's own CMakeLists caches many of them with defaults of its own.
string(REPLACE ";" "," SPHANORAMA_OPENCV_BUILD_LIST "${SPHANORAMA_OPENCV_MODULES}")
set(BUILD_LIST "${SPHANORAMA_OPENCV_BUILD_LIST}" CACHE STRING "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(OPENCV_FORCE_3RDPARTY_BUILD OFF CACHE BOOL "" FORCE)

foreach(off
    BUILD_TESTS BUILD_PERF_TESTS BUILD_EXAMPLES BUILD_DOCS BUILD_opencv_apps
    BUILD_JAVA BUILD_opencv_java_bindings_generator BUILD_opencv_python_bindings_generator
    BUILD_opencv_python_tests BUILD_opencv_js_bindings_generator BUILD_opencv_objc_bindings_generator
    BUILD_PACKAGE BUILD_ITT BUILD_PROTOBUF
    OPENCV_GENERATE_PKGCONFIG OPENCV_GENERATE_SETUPVARS
    WITH_1394 WITH_ADE WITH_EIGEN WITH_FFMPEG WITH_GSTREAMER WITH_GTK WITH_IPP WITH_ITT
    WITH_JASPER WITH_JPEG WITH_LAPACK WITH_OPENCL WITH_OPENEXR WITH_OPENGL WITH_OPENJPEG
    WITH_OPENVX WITH_PNG WITH_PROTOBUF WITH_QUIRC WITH_TBB WITH_TIFF WITH_V4L WITH_WEBP
    WITH_IMGCODEC_HDR WITH_IMGCODEC_SUNRASTER WITH_IMGCODEC_PXM WITH_IMGCODEC_PFM)
  set(${off} OFF CACHE BOOL "" FORCE)
endforeach()

# WebAssembly has one instruction set, with 128-bit SIMD, which the presets ask for with
# `-msimd128`. The lists are emptied so that OpenCV does not probe for x86 or ARM, and its thread
# pool is off because the module has no threads (ADR 0088).
if(EMSCRIPTEN)
  set(CPU_BASELINE "" CACHE STRING "" FORCE)
  set(CPU_DISPATCH "" CACHE STRING "" FORCE)
  set(CV_ENABLE_INTRINSICS ON CACHE BOOL "" FORCE)
  set(WITH_PTHREADS_PF OFF CACHE BOOL "" FORCE)
endif()

# `GIT_SHALLOW` with a commit is documented as unsupported, and works for this one: 325 MB of
# history less. The check below stops the configure where it does not.
FetchContent_Declare(opencv
  GIT_REPOSITORY https://github.com/opencv/opencv.git
  GIT_TAG        ${SPHANORAMA_OPENCV_COMMIT}
  GIT_SHALLOW    TRUE
  GIT_PROGRESS   TRUE
)
# Two flags reach OpenCV's sources and stop there, because the flags are restored below.
#
# `-w`: its warnings are not ours to fix, and 47,000 of them hide one that is.
#
# `-fno-sanitize=alignment`: its SIMD table lookups (`v_lut_pairs`, which ORB's pyramid uses) read a
# pair of bytes at any address. That is undefined by the letter of the standard and fine on x86-64
# and WebAssembly. Our own code keeps the check, and OpenCV keeps every other one.
set(SPHANORAMA_C_FLAGS_BEFORE_OPENCV "${CMAKE_C_FLAGS}")
set(SPHANORAMA_CXX_FLAGS_BEFORE_OPENCV "${CMAKE_CXX_FLAGS}")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -w")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -w -fno-sanitize=alignment")
# OpenCV compiles in when and on which kernel it was configured. The core is named by its content (ADR
# 0100), so either would make every deploy a new download. `tools/stage_core.mjs` refuses a core with them.
set(OPENCV_TIMESTAMP "" CACHE STRING "" FORCE)
set(SPHANORAMA_HOST_VERSION_BEFORE_OPENCV "${CMAKE_HOST_SYSTEM_VERSION}")
set(CMAKE_HOST_SYSTEM_VERSION "")
FetchContent_MakeAvailable(opencv)
set(CMAKE_HOST_SYSTEM_VERSION "${SPHANORAMA_HOST_VERSION_BEFORE_OPENCV}")
set(CMAKE_C_FLAGS "${SPHANORAMA_C_FLAGS_BEFORE_OPENCV}")
set(CMAKE_CXX_FLAGS "${SPHANORAMA_CXX_FLAGS_BEFORE_OPENCV}")

# A pin nobody verifies is a wish: this is what was checked out, and not what was asked for.
execute_process(
  COMMAND ${GIT_EXECUTABLE} rev-parse HEAD
  WORKING_DIRECTORY "${opencv_SOURCE_DIR}"
  OUTPUT_VARIABLE SPHANORAMA_OPENCV_HEAD
  OUTPUT_STRIP_TRAILING_WHITESPACE
  RESULT_VARIABLE SPHANORAMA_OPENCV_HEAD_STATUS
  ERROR_QUIET)
if(NOT SPHANORAMA_OPENCV_HEAD_STATUS EQUAL 0)
  message(FATAL_ERROR
    "Could not read the OpenCV checkout's commit in ${opencv_SOURCE_DIR}. The pin cannot be "
    "verified, so the build stops rather than compiling an unidentified tree.")
elseif(NOT SPHANORAMA_OPENCV_HEAD STREQUAL SPHANORAMA_OPENCV_COMMIT)
  message(FATAL_ERROR
    "OpenCV checkout is ${SPHANORAMA_OPENCV_HEAD}, expected ${SPHANORAMA_OPENCV_COMMIT} "
    "(${SPHANORAMA_OPENCV_TAG}). Delete the _deps directory if this is a stale tree; otherwise the "
    "pin no longer describes what is being built.")
endif()

# OpenCV's targets carry no usable include directories when consumed from a build tree, so an
# interface target collects them, and everything that needs OpenCV links that.
add_library(sphanorama_opencv INTERFACE)
target_include_directories(sphanorama_opencv SYSTEM INTERFACE
  "${OPENCV_CONFIG_FILE_INCLUDE_DIR}"
  "${opencv_SOURCE_DIR}/include")
foreach(module IN LISTS SPHANORAMA_OPENCV_MODULES)
  target_include_directories(sphanorama_opencv SYSTEM INTERFACE
    "${opencv_SOURCE_DIR}/modules/${module}/include")
  target_link_libraries(sphanorama_opencv INTERFACE opencv_${module})
endforeach()
