# Modified by Polyglot Contributors (2026) from hlwhl/webview_cef (Apache-2.0):
# ADR 0017 Phase 1: thin zero-CEF webview_cef_plugin.dll + standalone
# webview_cef_host.exe (the sole binary linking libcef.dll).

# The Flutter tooling requires that developers have a version of Visual Studio
# installed that includes CMake 3.14 or later. You should not increase this
# version, as doing so will cause the plugin to fail to compile for some
# customers of the plugin.
cmake_minimum_required(VERSION 3.14)

# Project-level configuration.
set(PROJECT_NAME "webview_cef")
project(${PROJECT_NAME} LANGUAGES CXX)

if("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
message(STATUS "${CMAKE_BUILD_TYPE}")
endif()

# Download the official CEF "Standard Distribution" into ../third/cef. The
# wrapper (libcef_dll_wrapper) is built from source below and linked ONLY into
# webview_cef_host.exe.
include(${CMAKE_CURRENT_SOURCE_DIR}/../third/download.cmake)
prepare_prebuilt_files(${CMAKE_CURRENT_SOURCE_DIR}/../third/cef)

# Build the CEF C++ wrapper with the dynamic CRT (/MD) that Flutter uses, and
# without the CEF sandbox (the host initializes CEF with no_sandbox = true).
# These must be set before find_package(CEF).
set(USE_SANDBOX OFF CACHE BOOL "" FORCE)
set(CEF_RUNTIME_LIBRARY_FLAG "/MD" CACHE STRING "" FORCE)

# Configure the CEF build environment from the standard distribution.
set(CEF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third/cef")
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CEF_ROOT}/cmake")
find_package(CEF REQUIRED)

# This value is used when generating builds using this plugin, so it must
# not be changed.
set(PLUGIN_NAME "webview_cef_plugin")
set(HOST_NAME "webview_cef_host")

# Build the CEF C++ wrapper library from source (linked only by webview_cef_host).
add_subdirectory(${CEF_LIBCEF_DLL_WRAPPER_PATH} libcef_dll_wrapper)

# Zero-copy GPU rendering option (shared between plugin and host).
option(WEBVIEW_CEF_GPU_TEXTURE "Use the zero-copy GPU texture rendering path" ON)

# === 1. Thin zero-CEF Flutter plugin (webview_cef_plugin.dll) ===
# Links ZERO libcef.dll / libcef_dll_wrapper / CEF headers.
list(APPEND PLUGIN_SOURCES
  "webview_cef_plugin.cpp"
  "webview_cef_plugin.h"
  "webview_cef_keyevent.h"
  "webview_cef_ipc_pipe.h"
  "webview_cef_gpu_texture.cc"
  "webview_cef_gpu_texture.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/cef_ipc_protocol.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_value.cc"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_value.h"
)

add_library(${PLUGIN_NAME} SHARED
  "include/webview_cef/webview_cef_plugin_c_api.h"
  "webview_cef_plugin_c_api.cpp"
  ${PLUGIN_SOURCES}
)

apply_standard_settings(${PLUGIN_NAME})

if(MSVC)
  target_compile_options(${PLUGIN_NAME} PRIVATE /utf-8)
endif()

set_target_properties(${PLUGIN_NAME} PROPERTIES
  CXX_VISIBILITY_PRESET hidden)
target_compile_definitions(${PLUGIN_NAME} PRIVATE FLUTTER_PLUGIN_IMPL NOMINMAX)

target_include_directories(${PLUGIN_NAME} INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(${PLUGIN_NAME} PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../common")

target_link_libraries(${PLUGIN_NAME} PRIVATE
  flutter
  flutter_wrapper_plugin
  advapi32
  bcrypt
  d3d11
  dxgi
  imm32
  comctl32)

# === 2. Out-of-process CEF browser host (webview_cef_host.exe) ===
# The ONLY Windows binary linking libcef.dll and libcef_dll_wrapper.
option(WEBVIEW_CEF_USE_DEBUG_CEF "Link/bundle the CEF Debug binaries for Debug builds" OFF)
if(WEBVIEW_CEF_USE_DEBUG_CEF)
  ADD_LOGICAL_TARGET("libcef_lib" "${CEF_LIB_DEBUG}" "${CEF_LIB_RELEASE}")
else()
  ADD_LOGICAL_TARGET("libcef_lib" "${CEF_LIB_RELEASE}" "${CEF_LIB_RELEASE}")
endif()
set_target_properties(libcef_lib PROPERTIES MAP_IMPORTED_CONFIG_PROFILE Release)

list(APPEND HOST_SOURCES
  "webview_cef_host_main.cpp"
  "webview_cef_ipc_pipe.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/cef_ipc_protocol.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_app.cc"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_app.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_handler.cc"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_handler.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_plugin.cc"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_plugin.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_value.cc"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_value.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_js_handler.cc"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_js_handler.h"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_cookieVisitor.cc"
  "${CMAKE_CURRENT_LIST_DIR}/../common/webview_cookieVisitor.h"
)

add_executable(${HOST_NAME} WIN32 ${HOST_SOURCES})

apply_standard_settings(${HOST_NAME})

if(MSVC)
  target_compile_options(${HOST_NAME} PRIVATE /utf-8)
endif()

# CEF 149 public headers (e.g. base/cef_scoped_refptr.h) require C++20.
target_compile_features(${HOST_NAME} PRIVATE cxx_std_20)
target_compile_definitions(${HOST_NAME} PRIVATE NOMINMAX)
if(WEBVIEW_CEF_GPU_TEXTURE)
  target_compile_definitions(${HOST_NAME} PRIVATE WEBVIEW_CEF_GPU_TEXTURE)
endif()

target_include_directories(${HOST_NAME} PRIVATE
  "${CEF_ROOT}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../common")

target_link_libraries(${HOST_NAME} PRIVATE
  libcef_lib
  libcef_dll_wrapper
  d3d11
  dxgi)

# Optional native IPC protocol contract test binary (opt-in; not built by
# Flutter consumer apps unless WEBVIEW_CEF_BUILD_TESTS=ON).
option(WEBVIEW_CEF_BUILD_TESTS "Build native Windows IPC protocol tests" OFF)
if(WEBVIEW_CEF_BUILD_TESTS)
  add_executable(cef_ipc_protocol_test
    "test/cef_ipc_protocol_test.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../common/cef_ipc_protocol.h"
    "${CMAKE_CURRENT_LIST_DIR}/../common/webview_value.cc"
    "${CMAKE_CURRENT_LIST_DIR}/../common/webview_value.h"
  )
  target_compile_features(cef_ipc_protocol_test PRIVATE cxx_std_17)
  target_include_directories(cef_ipc_protocol_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../common")
  if(MSVC)
    target_compile_options(cef_ipc_protocol_test PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(cef_ipc_protocol_test PRIVATE _HAS_EXCEPTIONS=0 NOMINMAX)
  endif()
endif()

# Ensure webview_cef_host.exe is built before installation bundles it
# (build-order dependency only; zero link dependency).
add_dependencies(${PLUGIN_NAME} ${HOST_NAME})

# === 3. Bundle webview_cef_host.exe and CEF runtime beside the app exe ===
if(WEBVIEW_CEF_USE_DEBUG_CEF)
  set(_cef_bin_dir "$<IF:$<CONFIG:Debug>,${CEF_BINARY_DIR_DEBUG},${CEF_BINARY_DIR_RELEASE}>")
else()
  set(_cef_bin_dir "${CEF_BINARY_DIR_RELEASE}")
endif()

set(webview_cef_bundled_libraries
  "$<TARGET_FILE:${HOST_NAME}>"
)
foreach(_cef_file ${CEF_BINARY_FILES})
  list(APPEND webview_cef_bundled_libraries "${_cef_bin_dir}/${_cef_file}")
endforeach()
foreach(_cef_file ${CEF_RESOURCE_FILES})
  list(APPEND webview_cef_bundled_libraries "${CEF_RESOURCE_DIR}/${_cef_file}")
endforeach()

# List of absolute paths to libraries/helpers that should be bundled with the plugin.
set(webview_cef_bundled_libraries
  ${webview_cef_bundled_libraries}
  PARENT_SCOPE
)
