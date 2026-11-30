# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Build definition of the fountainer_client_framework: C++23 library for
# Fountain protocol access to Fountainer devices (locally via WSS/mTLS).
#
#   fountainer_core    protocol + datapoints, WITHOUT Asio/Beast - reusable
#                      in the backend on top of accepted connections
#   fountainer_client  Beast WSS transport + client facade (own IO thread)
#   fountainer-cli     command-line tool on the public API
#
# Options:
#   FOUNTAINER_BUILD_EXAMPLES       build the example programs (default ON)
#   FOUNTAINER_BUILD_TESTS          build unit tests + hardware test (default ON)
#   FOUNTAINER_RUN_TESTS_ON_BUILD   run the unit tests on every build; a
#                                   failure fails the build
#                                   (default ON; OFF as a subproject)
cmake_minimum_required(VERSION 3.20)

project(
    fountainer
    VERSION 0.2.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(POLICY CMP0167)   # from CMake 3.30: the FindBoost module is deprecated -> BoostConfig
    cmake_policy(SET CMP0167 NEW)
endif()
find_package(Boost CONFIG REQUIRED COMPONENTS system)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)

# --- Core: protocol, datapoints, domain services — asio-free -----------------
add_library(
    fountainer_core STATIC

    src/error.cpp
    src/events.cpp
    src/security.cpp
    src/commands.cpp
    src/logs.cpp
    src/maintenance.cpp

    src/datapoints/catalog.cpp
    src/datapoints/codec.cpp
    src/datapoints/write_set.cpp
    src/datapoints/manager.cpp
    src/datapoints/poller.cpp
    src/datapoints/restore_guard.cpp
    src/datapoints/constraints.cpp

    src/protocol/canonical.cpp
    src/protocol/auth.cpp
    src/protocol/envelope.cpp
    src/protocol/dispatcher.cpp
    src/protocol/session.cpp

    src/logging/logger.cpp
)

target_include_directories(
    fountainer_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_link_libraries(
    fountainer_core
    PUBLIC
        OpenSSL::Crypto
        Threads::Threads
)

# --- Client: Beast transport + facade ----------------------------------------
add_library(
    fountainer_client STATIC

    src/client.cpp
    src/config.cpp
    src/transport/wss_transport.cpp
)

target_link_libraries(
    fountainer_client
    PUBLIC
        fountainer_core
        Boost::system
        OpenSSL::SSL
)

add_library(fountainer::core ALIAS fountainer_core)
add_library(fountainer::client ALIAS fountainer_client)

# --- Tool --------------------------------------------------------------------
add_executable(fountainer-cli apps/fountainer-cli/main.cpp)
target_link_libraries(fountainer-cli PRIVATE fountainer_client)

# --- Installation --------------------------------------------------------------
# cmake --install <build> [--prefix <dest>]: libraries, headers, CLI and the
# CMake package that lets other projects use find_package(fountainer).
# Nothing is installed as a subproject.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    # Export names without prefix so that the targets are called
    # fountainer::core and fountainer::client (like the ALIAS targets in the
    # subproject).
    set_target_properties(fountainer_core PROPERTIES EXPORT_NAME core)
    set_target_properties(fountainer_client PROPERTIES EXPORT_NAME client)

    install(TARGETS fountainer_core fountainer_client fountainer-cli
            EXPORT fountainerTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(DIRECTORY include/fountainer
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    install(EXPORT fountainerTargets
            NAMESPACE fountainer::
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fountainer)

    configure_package_config_file(
        cmake/fountainerConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/fountainerConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fountainer)
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/fountainerConfigVersion.cmake
        COMPATIBILITY SameMinorVersion)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/fountainerConfig.cmake
                  ${CMAKE_CURRENT_BINARY_DIR}/fountainerConfigVersion.cmake
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fountainer)
    install(FILES LICENSE NOTICE
            DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/fountainer)
endif()

# --- Examples ----------------------------------------------------------------
option(FOUNTAINER_BUILD_EXAMPLES "Build the example programs" ON)
if(FOUNTAINER_BUILD_EXAMPLES)
    foreach(example simple_client polling_client config_editor)
        add_executable(example_${example} examples/${example}.cpp)
        target_link_libraries(example_${example} PRIVATE fountainer_client)
    endforeach()

    # Annotated teaching example (class DeviceExample): the complete API
    # from connect() to disconnect() on a real device.
    add_executable(example_class examples/device_example.cpp)
    target_link_libraries(example_class PRIVATE fountainer_client)
endif()

# --- Tests -------------------------------------------------------------------
# As a subproject (add_subdirectory, e.g. simulator) the tests do not run
# automatically - the including build should not depend on them.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(_fountainer_top_level ON)
else()
    set(_fountainer_top_level OFF)
endif()
option(FOUNTAINER_BUILD_TESTS "Build the unit tests and the hardware test" ON)
option(FOUNTAINER_RUN_TESTS_ON_BUILD
       "Run the unit tests on every build (failure = build error)"
       ${_fountainer_top_level})

if(FOUNTAINER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()
