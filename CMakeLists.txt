# SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
# SPDX-License-Identifier: Apache-2.0
#
# liberps for projects that use CMake. Either copy or link this directory into yours,
#     add_subdirectory(liberps)
#     target_link_libraries(my_nos PRIVATE erps::erps)
# or install it and use find_package(erps).
#
# The Makefile is the build with all tests; this one only makes the library and its programs.
cmake_minimum_required(VERSION 3.16)

file(STRINGS include/erps/erps.h version REGEX "^#define ERPS_VERSION_(MAJOR|MINOR|PATCH) ")
list(TRANSFORM version REPLACE "[^0-9]*([0-9]+).*" "\\1")
list(JOIN version "." version)
project(erps VERSION ${version} LANGUAGES C)

string(COMPARE EQUAL "${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}" top_level)
set(ERPS_PORT_HEADER "" CACHE FILEPATH "Your own erps_port.h; empty: the one of the library")
set(programs ${top_level})
if(ERPS_PORT_HEADER) # it may need functions of yours, which the programs do not have
  set(programs OFF)
endif()
option(BUILD_SHARED_LIBS "Build liberps.so instead of liberps.a" OFF)
option(ERPS_PROGRAMS "Build erpsd, erpsctl, erps-node (Linux) and erps-sim" ${programs})
option(ERPS_INSTALL "Install the library" ${top_level})

include(GNUInstallDirs)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES AND top_level)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

file(GLOB erps_sources CONFIGURE_DEPENDS src/core/*.c src/cc/*.c src/rt/*.c src/rt/linux/*.c src/cli/*.c)
add_library(erps ${erps_sources})
add_library(erps::erps ALIAS erps)
target_compile_features(erps PUBLIC c_std_11)
target_compile_definitions(erps PRIVATE ERPS_BUILDING _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
target_include_directories(erps
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  PRIVATE src)
set_target_properties(erps PROPERTIES
  C_VISIBILITY_PRESET hidden
  POSITION_INDEPENDENT_CODE ON
  VERSION ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}) # before 1.0 a minor version may change the ABI
if(ERPS_PORT_HEADER)
  get_filename_component(port_header "${ERPS_PORT_HEADER}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
  if(NOT EXISTS "${port_header}")
    message(FATAL_ERROR "ERPS_PORT_HEADER: there is no ${port_header}")
  endif()
  get_filename_component(port_dir "${port_header}" DIRECTORY)
  get_filename_component(port_name "${port_header}" NAME)
  if(port_name STREQUAL "erps_port.h")
    message(FATAL_ERROR "ERPS_PORT_HEADER: the library has a header erps_port.h, so give yours another name")
  endif()
  # PUBLIC, for those who include erps/erps_port.h to use its macros.
  target_compile_definitions(erps PUBLIC "ERPS_PORT_HEADER=\"${port_name}\"")
  target_include_directories(erps PUBLIC $<BUILD_INTERFACE:${port_dir}>)
endif()
if(UNIX)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED)
  target_link_libraries(erps PUBLIC Threads::Threads)
endif()

if(ERPS_PROGRAMS)
  function(erps_program name)
    add_executable(${name} apps/${name}.c ${ARGN})
    target_compile_definitions(${name} PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
    target_include_directories(${name} PRIVATE src)
    target_link_libraries(${name} PRIVATE erps)
    set_target_properties(${name} PROPERTIES INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
  endfunction()
  file(GLOB sim_sources CONFIGURE_DEPENDS src/platform/sim/*.c)
  erps_program(erps-sim ${sim_sources})
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB linux_sources CONFIGURE_DEPENDS src/platform/linux/*.c)
    file(GLOB node_sources CONFIGURE_DEPENDS src/platform/node/*.c)
    erps_program(erpsd ${linux_sources})
    erps_program(erpsctl)
    erps_program(erps-node ${node_sources} src/platform/linux/lnx_packet.c)
  endif()
endif()

if(ERPS_INSTALL)
  include(CMakePackageConfigHelpers)
  set(package_dir ${CMAKE_INSTALL_LIBDIR}/cmake/erps)
  install(TARGETS erps EXPORT erps
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(DIRECTORY include/erps DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
  file(GLOB guides docs/*.md)
  install(FILES LICENSE ${guides} DESTINATION ${CMAKE_INSTALL_DOCDIR})
  install(DIRECTORY docs/assets/draw DESTINATION ${CMAKE_INSTALL_DOCDIR}/assets)
  install(FILES docs/spec/NOTES.md DESTINATION ${CMAKE_INSTALL_DOCDIR}/spec)
  if(ERPS_PORT_HEADER)
    install(FILES ${port_header} DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
  endif()
  install(EXPORT erps NAMESPACE erps:: FILE erps-targets.cmake DESTINATION ${package_dir})
  configure_package_config_file(packaging/erps-config.cmake.in erps-config.cmake INSTALL_DESTINATION ${package_dir})
  write_basic_package_version_file(erps-config-version.cmake COMPATIBILITY SameMinorVersion)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/erps-config.cmake ${CMAKE_CURRENT_BINARY_DIR}/erps-config-version.cmake
    DESTINATION ${package_dir})
  if(TARGET erpsd)
    install(TARGETS erpsd RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
    install(TARGETS erpsctl RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
endif()
