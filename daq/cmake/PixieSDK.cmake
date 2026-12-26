# Downloads and builds XIA's PixieSDK, and gives the target ocldaq::pixiesdk.
#
# On Linux, set PLX_SDK_DIR (in the environment) to the Broadcom SDK that the
# installed kernel driver was built from. The two must be the same version.
#
# On macOS there is no driver, but the simulated modules work. The SDK does not
# support macOS, so there it is changed by pixiesdk-macos.patch. On Linux it is
# used exactly as XIA released it.

include(FetchContent)

set(options)
if(APPLE)
  set(patch ${CMAKE_CURRENT_LIST_DIR}/pixiesdk-macos.patch)
  set(options PATCH_COMMAND sh -c
      "git apply --reverse --check '${patch}' 2>/dev/null || git apply '${patch}'")

  # Only needed for linking: without a driver nothing in it is ever used.
  set(plx ${CMAKE_CURRENT_LIST_DIR}/../../XIAengine)
  file(GLOB plx_sources ${plx}/src/plx/*.c)
  add_library(PlxApi STATIC ${plx_sources})
  target_include_directories(PlxApi PUBLIC ${plx}/include/plx PRIVATE ${plx}/src/plx)
  target_compile_definitions(PlxApi PUBLIC PLX_LITTLE_ENDIAN PLX_64BIT GCC PCI_CODE PLX_LINUX)
  target_compile_options(PlxApi PRIVATE -w)
  set_target_properties(PlxApi PROPERTIES POSITION_INDEPENDENT_CODE ON)

  # Keeps the SDK from searching for the Broadcom SDK.
  set(PLX_INCLUDE_DIR ${plx}/include/plx CACHE PATH "" FORCE)
  set(PLX_LIBRARY_DIR ${CMAKE_CURRENT_BINARY_DIR} CACHE PATH "" FORCE)
  set(PLX_STATIC_LIBRARY_PATH ${CMAKE_CURRENT_BINARY_DIR}/libPlxApi.a CACHE FILEPATH "" FORCE)
elseif(NOT DEFINED ENV{PLX_SDK_DIR})
  message(FATAL_ERROR "Set PLX_SDK_DIR to the folder of the Broadcom PCI/PCIe SDK, or "
                      "use -DOCLDAQ_WITH_PIXIESDK=OFF to build without hardware support.")
endif()

set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
# Otherwise the SDK changes the install folder of the whole project.
set(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT FALSE)

FetchContent_Declare(pixiesdk
  GIT_REPOSITORY https://github.com/xiallc/PixieSDK.git
  GIT_TAG 07e8cb554d8f979a460acc53003ce0424a962722 # 5.3.0
  UPDATE_DISCONNECTED ON
  EXCLUDE_FROM_ALL
  ${options})
FetchContent_MakeAvailable(pixiesdk)

if(APPLE)
  foreach(target PixieSdkObjLib Pixie16ApiObjLib)
    target_compile_definitions(${target} PRIVATE PLX_64BIT PLX_LINUX)
  endforeach()
  target_link_libraries(Pixie16Api PRIVATE PlxApi)
endif()

add_library(ocldaq_pixiesdk INTERFACE)
target_link_libraries(ocldaq_pixiesdk INTERFACE Pixie16Api)
add_library(ocldaq::pixiesdk ALIAS ocldaq_pixiesdk)
