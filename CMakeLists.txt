# Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#
# fountainer — C++20-Framework fuer den Fountain-Protokollzugriff auf
# ESP32-S3-Geraete (lokal via WSS/mTLS, spaeter Backend).
# Konzept: Entwuerfe/api_concept_client.md · Plan: Entwuerfe/umbau_plan.md
#
#   fountainer_core    Protokoll + Datenpunkte, OHNE Asio/Beast — im Backend
#                      ueber akzeptierten Verbindungen wiederverwendbar
#   fountainer_client  Beast-WSS-Transport + Client-Fassade (eigener IO-Thread)
#   fountainer-cli     Kommandozeilen-Werkzeug auf der Public API
cmake_minimum_required(VERSION 3.20)

project(
    fountainer
    VERSION 0.2.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

cmake_policy(SET CMP0167 NEW)   # FindBoost-Modul ist deprecated -> BoostConfig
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

target_include_directories(fountainer_core PUBLIC include)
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

enable_testing()
add_subdirectory(test)
