# Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#
# fountainer_client — Linux-C++-Framework-Basis (Transport/TLS/WSS) fuer die
# Verbindung zum lokalen firmware_server des ESP32-S3.
# Konzept: Entwuerfe/fountainer_client_framework_basis.md
cmake_minimum_required(VERSION 3.20)

project(
    fountainer_client
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Boost REQUIRED COMPONENTS system)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

add_executable(
    fountainer_client

    src/main.cpp
    src/application.cpp
    src/config.cpp

    src/network/wss_client.cpp
    src/network/connection_manager.cpp

    src/security/tls_context.cpp

    src/logging/logger.cpp

    src/protocol/debug_protocol_handler.cpp
)

target_include_directories(
    fountainer_client
    PRIVATE
        include
)

target_link_libraries(
    fountainer_client
    PRIVATE
        Boost::system
        OpenSSL::SSL
        OpenSSL::Crypto
        Threads::Threads
)

target_compile_options(
    fountainer_client
    PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
)

enable_testing()
add_subdirectory(test)
