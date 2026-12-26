cmake_minimum_required(VERSION 3.28)
project(ocldaq VERSION 3.0.0 LANGUAGES C CXX)

option(OCLDAQ_WITH_PIXIESDK "Build support for real Pixie-16 modules" ON)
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
FetchContent_MakeAvailable(doctest)

# ---- Our code ----

add_library(ocldaq STATIC
  config/settings.cpp
  format/run_file.cpp
  hardware/parameters.cpp
  hardware/simulated_crate.cpp
  readout/file_thread.cpp
  readout/run.cpp
  readout/time_sorter.cpp)
target_include_directories(ocldaq PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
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
install(TARGETS ocldaq-readout ocldaq-inspect)

# ---- Tests ----

enable_testing()
add_executable(ocldaq-tests
  tests/main.cpp
  tests/test_format.cpp
  tests/test_run.cpp
  tests/test_settings.cpp
  tests/test_time_sorter.cpp)
target_include_directories(ocldaq-tests PRIVATE ${doctest_SOURCE_DIR}/doctest)
target_link_libraries(ocldaq-tests PRIVATE ocldaq)
foreach(suite format run settings time_sorter)
  add_test(NAME ${suite} COMMAND ocldaq-tests --test-suite=${suite})
endforeach()
add_test(NAME sorting_speed COMMAND ocldaq-tests --no-skip --success
         "--test-case=the sorter is faster than the PCI bus")
set_tests_properties(sorting_speed PROPERTIES RUN_SERIAL ON) # nothing else may disturb it

if(OCLDAQ_WITH_PIXIESDK)
  add_executable(ocldaq-pixie-tests tests/main.cpp tests/test_pixie_crate.cpp)
  target_include_directories(ocldaq-pixie-tests PRIVATE ${doctest_SOURCE_DIR}/doctest)
  target_link_libraries(ocldaq-pixie-tests PRIVATE ocldaq)
  foreach(name
      "the simulated modules are found and booted"
      "a second crate is refused"
      "SDK errors become exceptions with an explanation"
      "parameters give the same result when they are read and written again"
      "a run can be started and stopped")
    add_test(NAME "pixie: ${name}" COMMAND ocldaq-pixie-tests "--test-case=${name}")
    # Also fails if there is no test with this name.
    set_tests_properties("pixie: ${name}" PROPERTIES
      PASS_REGULAR_EXPRESSION "1 passed [|] +0 failed")
  endforeach()
endif()
