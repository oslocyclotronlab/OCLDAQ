cmake_minimum_required(VERSION 3.28)
project(ocldaq VERSION 3.0.0 LANGUAGES C CXX)

option(OCLDAQ_WITH_PIXIESDK "Build support for real Pixie-16 modules" ON)
option(OCLDAQ_WITH_ONLINE "Build ocldaq-online, which sorts with XIA2tree during a run" ON)
option(OCLDAQ_SANITIZE "Check for memory errors and undefined behaviour at run time" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Threads REQUIRED)

# ---- Libraries from others ----

set(yaml ${CMAKE_CURRENT_SOURCE_DIR}/../XIAonline/external/yaml-cpp)
if(NOT EXISTS ${yaml}/CMakeLists.txt)
  message(FATAL_ERROR "Run this first: git submodule update --init XIAonline/external/yaml-cpp")
endif()
add_subdirectory(${yaml} yaml-cpp EXCLUDE_FROM_ALL)

if(OCLDAQ_WITH_PIXIESDK)
  include(cmake/PixieSDK.cmake)
endif()

include(FetchContent)
FetchContent_Declare(doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG v2.4.12
  GIT_SHALLOW ON
  SOURCE_SUBDIR none) # one header; there is nothing to build
FetchContent_Declare(httplib
  GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
  GIT_TAG v0.72.0
  GIT_SHALLOW ON
  SOURCE_SUBDIR none)
FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(doctest httplib json)

if(OCLDAQ_WITH_ONLINE)
  # To use a local copy instead:
  # -DFETCHCONTENT_SOURCE_DIR_XIA2TREE=/path/to/XIA2tree
  FetchContent_Declare(XIA2tree
    GIT_REPOSITORY https://github.com/vetlewi/XIA2tree.git
    GIT_TAG 73a75eec8412573cfb6c7bda78c74fdd9c899265
    EXCLUDE_FROM_ALL SYSTEM)
  FetchContent_MakeAvailable(XIA2tree)
endif()

# ---- Our code ----

add_library(ocldaq STATIC
  config/settings.cpp
  format/run_file.cpp
  format/checksum.cpp
  hardware/parameters.cpp
  hardware/simulated_crate.cpp
  readout/event_stream.cpp
  readout/file_thread.cpp
  readout/http_api.cpp
  readout/run.cpp
  readout/run_folders.cpp
  readout/scope.cpp
  readout/service.cpp
  readout/time_sorter.cpp
  readout/trace_monitor.cpp
  storage/copier.cpp
  storage/storage_api.cpp)
target_include_directories(ocldaq PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(ocldaq SYSTEM PRIVATE ${httplib_SOURCE_DIR} ${json_SOURCE_DIR}/include)
target_compile_features(ocldaq PUBLIC cxx_std_20)
target_compile_options(ocldaq PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
target_link_libraries(ocldaq PUBLIC yaml-cpp::yaml-cpp Threads::Threads)

if(OCLDAQ_WITH_PIXIESDK)
  target_sources(ocldaq PRIVATE hardware/pixie_crate.cpp)
  target_compile_definitions(ocldaq PUBLIC OCLDAQ_WITH_PIXIESDK)
  target_link_libraries(ocldaq PRIVATE ocldaq::pixiesdk)
endif()
if(OCLDAQ_SANITIZE)
  target_compile_options(ocldaq PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(ocldaq PUBLIC -fsanitize=address,undefined)
endif()

add_executable(ocldaq-readout readout/main.cpp)
target_link_libraries(ocldaq-readout PRIVATE ocldaq)
add_executable(ocldaq-inspect tools/inspect.cpp)
target_link_libraries(ocldaq-inspect PRIVATE ocldaq)
add_executable(ocldaq-storage storage/main.cpp)
target_link_libraries(ocldaq-storage PRIVATE ocldaq)
install(TARGETS ocldaq-readout ocldaq-inspect ocldaq-storage)

if(OCLDAQ_WITH_ONLINE)
  add_library(ocldaq-sort STATIC
    online/follower.cpp
    online/histogram_view.cpp
    online/live_sort.cpp
    online/online_api.cpp)
  target_include_directories(ocldaq-sort SYSTEM PRIVATE
    ${httplib_SOURCE_DIR} ${json_SOURCE_DIR}/include)
  target_compile_options(ocldaq-sort PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  target_link_libraries(ocldaq-sort PUBLIC ocldaq OCL::Sort)
  add_executable(ocldaq-online online/main.cpp)
  target_link_libraries(ocldaq-online PRIVATE ocldaq-sort)
  install(TARGETS ocldaq-online)
endif()

# ---- Tests ----

enable_testing()
add_executable(ocldaq-tests
  tests/main.cpp
  tests/test_event_stream.cpp
  tests/test_format.cpp
  tests/test_run.cpp
  tests/test_scope.cpp
  tests/test_service.cpp
  tests/test_settings.cpp
  tests/test_storage.cpp
  tests/test_time_sorter.cpp
  tests/test_trace_monitor.cpp)
target_include_directories(ocldaq-tests PRIVATE ${doctest_SOURCE_DIR}/doctest
  ${httplib_SOURCE_DIR} ${json_SOURCE_DIR}/include)
target_link_libraries(ocldaq-tests PRIVATE ocldaq)
foreach(suite event_stream format run scope service settings storage time_sorter trace_monitor)
  add_test(NAME ${suite} COMMAND ocldaq-tests --test-suite=${suite})
endforeach()
add_test(NAME sorting_speed COMMAND ocldaq-tests --no-skip --success
         "--test-case=the sorter is faster than the PCI bus")
set_tests_properties(sorting_speed PROPERTIES RUN_SERIAL ON) # nothing else may disturb it

if(OCLDAQ_WITH_ONLINE)
  add_executable(ocldaq-online-tests tests/main.cpp tests/test_online.cpp)
  target_include_directories(ocldaq-online-tests PRIVATE ${doctest_SOURCE_DIR}/doctest
    ${httplib_SOURCE_DIR} ${json_SOURCE_DIR}/include)
  target_compile_definitions(ocldaq-online-tests PRIVATE
    EXAMPLE_CALIBRATION="${CMAKE_CURRENT_SOURCE_DIR}/example-calibration.yml")
  target_link_libraries(ocldaq-online-tests PRIVATE ocldaq-sort)
  add_test(NAME online COMMAND ocldaq-online-tests)
endif()

if(OCLDAQ_WITH_PIXIESDK)
  add_executable(ocldaq-pixie-tests tests/main.cpp tests/test_pixie_crate.cpp)
  target_include_directories(ocldaq-pixie-tests PRIVATE ${doctest_SOURCE_DIR}/doctest)
  target_link_libraries(ocldaq-pixie-tests PRIVATE ocldaq)
  foreach(name
      "the simulated modules are found and booted"
      "a second crate is refused"
      "SDK errors become exceptions with an explanation"
      "parameters give the same result when they are read and written again"
      "changing one parameter does not change the others"
      "a run can be started and stopped"
      "traces and baselines can be read"
      "energy histograms and tuning")
    add_test(NAME "pixie: ${name}" COMMAND ocldaq-pixie-tests "--test-case=${name}")
    # Also fails if there is no test with this name.
    set_tests_properties("pixie: ${name}" PROPERTIES
      PASS_REGULAR_EXPRESSION "1 passed [|] +0 failed")
  endforeach()
endif()

find_program(NODE_PROGRAM node) # only for this test
if(NODE_PROGRAM)
  add_test(NAME analysis COMMAND ${NODE_PROGRAM} --test analysis_test.js
           WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/control)
endif()

# The web interface is a Go program: see README.md. Its tests use the readout.
find_program(GO_PROGRAM go)
if(GO_PROGRAM)
  add_test(NAME control COMMAND ${GO_PROGRAM} test -count=1 ./...
           WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/control)
  set_tests_properties(control PROPERTIES
    ENVIRONMENT "OCLDAQ_READOUT=$<TARGET_FILE:ocldaq-readout>;OCLDAQ_STORAGE=$<TARGET_FILE:ocldaq-storage>;OCLDAQ_ONLINE=$<$<BOOL:${OCLDAQ_WITH_ONLINE}>:$<PATH:APPEND,${CMAKE_CURRENT_BINARY_DIR},ocldaq-online>>")
endif()
