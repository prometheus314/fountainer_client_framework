# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Build-Definition des fountainer_client_framework: C++23-Bibliothek fuer den
# Fountain-Protokollzugriff auf Fountainer-Geraete (lokal via WSS/mTLS).
#
#   fountainer_core    Protokoll + Datenpunkte, OHNE Asio/Beast - im Backend
#                      ueber akzeptierten Verbindungen wiederverwendbar
#   fountainer_client  Beast-WSS-Transport + Client-Fassade (eigener IO-Thread)
#   fountainer-cli     Kommandozeilen-Werkzeug auf der Public API
#
# Optionen:
#   FOUNTAINER_BUILD_EXAMPLES       Beispielprogramme bauen (Default ON)
#   FOUNTAINER_BUILD_TESTS          Unit-Tests + Hardware-Test bauen (Default ON)
#   FOUNTAINER_RUN_TESTS_ON_BUILD   Unit-Tests bei jedem Build ausfuehren, ein
#                                   Fehlschlag laesst den Build scheitern
#                                   (Default ON; als Subprojekt OFF)
cmake_minimum_required(VERSION 3.20)

project(
    fountainer
    VERSION 0.2.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(POLICY CMP0167)   # ab CMake 3.30: FindBoost-Modul ist deprecated -> BoostConfig
    cmake_policy(SET CMP0167 NEW)
endif()
find_package(Boost CONFIG REQUIRED COMPONENTS system)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)

# --- Core: Protokoll, Datenpunkte, Domaenenservices — asio-frei --------------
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

# --- Client: Beast-Transport + Fassade ---------------------------------------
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

# --- Werkzeug ----------------------------------------------------------------
add_executable(fountainer-cli apps/fountainer-cli/main.cpp)
target_link_libraries(fountainer-cli PRIVATE fountainer_client)

# --- Installation --------------------------------------------------------------
# cmake --install <build> [--prefix <ziel>]: Bibliotheken, Header, CLI und das
# CMake-Paket, mit dem andere Projekte find_package(fountainer) nutzen.
# Als Subprojekt wird nichts installiert.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    # Exportnamen ohne Praefix, damit die Targets fountainer::core und
    # fountainer::client heissen (wie die ALIAS-Targets im Subprojekt).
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

# --- Beispiele ---------------------------------------------------------------
option(FOUNTAINER_BUILD_EXAMPLES "Beispielprogramme bauen" ON)
if(FOUNTAINER_BUILD_EXAMPLES)
    foreach(example simple_client polling_client config_editor)
        add_executable(example_${example} examples/${example}.cpp)
        target_link_libraries(example_${example} PRIVATE fountainer_client)
    endforeach()

    # Kommentiertes Lehrbeispiel (Klasse DeviceExample): die komplette API
    # von connect() bis disconnect() an einem echten Geraet.
    add_executable(example_class examples/device_example.cpp)
    target_link_libraries(example_class PRIVATE fountainer_client)
endif()

# --- Tests -------------------------------------------------------------------
# Als Subprojekt (add_subdirectory, z. B. Simulator) laufen die Tests nicht
# automatisch mit - der einbindende Build soll davon nicht abhaengen.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(_fountainer_top_level ON)
else()
    set(_fountainer_top_level OFF)
endif()
option(FOUNTAINER_BUILD_TESTS "Unit-Tests und Hardware-Test bauen" ON)
option(FOUNTAINER_RUN_TESTS_ON_BUILD
       "Unit-Tests bei jedem Build ausfuehren (Fehlschlag = Build-Fehler)"
       ${_fountainer_top_level})

if(FOUNTAINER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()
