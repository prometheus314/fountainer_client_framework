# Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#
# Unit-Tests der Transportbasis (Catch2). Netzwerkferne Teile werden direkt
# mitkompiliert; Integrationstests laufen ueber tools/integration_test.sh.
find_package(Catch2 3 REQUIRED)

add_executable(
    unit_tests

    test_config.cpp
    test_connection_state.cpp

    ${CMAKE_SOURCE_DIR}/src/config.cpp
    ${CMAKE_SOURCE_DIR}/src/logging/logger.cpp
)

target_include_directories(
    unit_tests
    PRIVATE
        ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(
    unit_tests
    PRIVATE
        Catch2::Catch2WithMain
)

add_test(NAME unit_tests COMMAND unit_tests)
