# The C++ side of the WASM boundary. Builds natively too — that is not a curiosity, it is how
# the capability probe and (later) the facade's marshalling get tested without a browser.
set(SPHANORAMA_BRIDGE_SOURCES capabilities.cpp facade.generated.cpp heap_budget.cpp module.cpp
                              runtime.cpp
                              resource_access/motion_sensor_access/motion_sample_layout.cpp)
if(EMSCRIPTEN)
  # Browser-backed ports: resource-access code that needs Emscripten, which is why it lives here
  # rather than in core/ (tools/layer_check.py enforces that split).
  list(APPEND SPHANORAMA_BRIDGE_SOURCES
    resource_access/camera_access/browser_camera_access.cpp
    resource_access/export_access/browser_export_access.cpp
    resource_access/frame_store_access/opfs_spill_sink.cpp
    resource_access/motion_sensor_access/browser_motion_sensor_access.cpp
    resource_access/project_store_access/browser_project_store_access.cpp)
endif()

add_library(sphanorama_bridge ${SPHANORAMA_BRIDGE_SOURCES})

target_include_directories(sphanorama_bridge PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sphanorama_bridge PUBLIC sphanorama_core)
# Linking the registration engine brings the exception-handling runtime its throws need (ADR 0069).
target_link_libraries(sphanorama_bridge PUBLIC sphanorama_registration)
target_compile_options(sphanorama_bridge PRIVATE
  -fno-exceptions -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)

if(EMSCRIPTEN)
  # The module the page loads. It has no threads, because GitHub Pages cannot send the headers a
  # browser asks for before it allows them (ADR 0088).
  add_executable(sphanorama_module module_main.cpp)
  target_link_libraries(sphanorama_module PRIVATE sphanorama_bridge)
  target_link_options(sphanorama_module PRIVATE
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sEXPORT_NAME=createSphanoramaCore
    -sALLOW_MEMORY_GROWTH=1
    -sENVIRONMENT=web,worker
    -sFILESYSTEM=0
    -sEXPORTED_FUNCTIONS=_sph_probe_runtime,_sph_motion_sample_layout,_sph_photo_bytes_per_megapixel,_sph_contract_fingerprint,_sph_probe_field_count,_sph_probe_field_name,_sph_facade_call,_sph_facade_method_count,_sph_facade_method_name,_sph_facade_result,_malloc,_free
    -sEXPORTED_RUNTIME_METHODS=HEAP32,HEAPU8,HEAPF64,UTF8ToString
  )
  # Pinned beside the bridge's other outputs, where the size budget, the shell and the deploy look
  # for it. OpenCV caches `EXECUTABLE_OUTPUT_PATH` as `bin/` for every executable after it, which is
  # where the native test binaries have always gone and where this would go too (ADR 0069).
  set_target_properties(sphanorama_module PROPERTIES OUTPUT_NAME "sphanorama-core" SUFFIX ".js"
                        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

  # The contract suites of core/test/resource_access over the ports above, for bridge/test/ports.mjs
  # to run under node. Linked at -O1, because the link is most of what this program costs.
  include("${CMAKE_SOURCE_DIR}/cmake/googletest.cmake")
  set(suites "${CMAKE_SOURCE_DIR}/core/test")
  add_executable(sphanorama_port_tests
    ${suites}/resource_access/camera_access_contract_test.cpp
    ${suites}/resource_access/export_access_contract_test.cpp
    ${suites}/resource_access/frame_store_access_contract_test.cpp
    ${suites}/resource_access/frame_store_spill_test.cpp
    ${suites}/resource_access/motion_sensor_access_contract_test.cpp
    ${suites}/resource_access/project_store_access_contract_test.cpp
    ${suites}/support/fake_camera_access.cpp
    ${suites}/support/fake_export_access.cpp
    ${suites}/support/fake_motion_sensor_access.cpp
    ${suites}/support/fake_project_store_access.cpp
    ${suites}/support/fake_spill_sink.cpp)
  target_include_directories(sphanorama_port_tests PRIVATE "${suites}")
  target_compile_definitions(sphanorama_port_tests PRIVATE
    PLATFORM_PORTS="test/browser_ports.h")
  target_link_libraries(sphanorama_port_tests PRIVATE sphanorama_bridge GTest::gtest_main)
  target_compile_options(sphanorama_port_tests PRIVATE -Wall -Wextra -Werror)
  target_link_options(sphanorama_port_tests PRIVATE
    -O1 -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=node -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1
    -sEXPORTED_RUNTIME_METHODS=HEAPF64)
  set_target_properties(sphanorama_port_tests PROPERTIES SUFFIX ".mjs")
endif()
