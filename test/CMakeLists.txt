# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Build-Definition der Tests: Unit-Tests (Catch2, ohne Netz/Geraet) gegen
# fountainer_core/fountainer_client, optional bei jedem Build ausgefuehrt;
# der Hardware-Test (test/hardware) wird nur gebaut, nie automatisch gestartet.
find_package(Catch2 3 REQUIRED)

add_executable(
    unit_tests

    test_config.cpp
    test_canonical.cpp
    test_auth.cpp
    test_envelope.cpp
    test_dispatcher.cpp
    test_controller_session.cpp
    test_manager_poller.cpp
    test_logs_commands.cpp
    test_client_reconnect.cpp
    test_restore_guard.cpp
    test_security.cpp
    test_events.cpp
    test_maintenance.cpp
    test_constraints.cpp
    test_codec_edge.cpp
    test_session_errors.cpp
    test_catalog.cpp
    test_client_api.cpp
    test_datapoint_api.cpp
    test_core_api.cpp
    test_wss_transport.cpp
)

# Drift-Test gegen die Firmware-Quelle, wenn der Checkout daneben liegt
# (oder FOUNTAINER_DP_LIST_DEF explizit gesetzt ist).
set(FOUNTAINER_DP_LIST_DEF "" CACHE FILEPATH "dp_list.def der Firmware fuer den Katalog-Drift-Test")
if(NOT FOUNTAINER_DP_LIST_DEF)
    set(_dp_list_guess "${CMAKE_CURRENT_SOURCE_DIR}/../../fountainer_firmware/src/components/datapoints/dp_list.def")
    if(EXISTS "${_dp_list_guess}")
        set(FOUNTAINER_DP_LIST_DEF "${_dp_list_guess}")
    endif()
endif()
if(FOUNTAINER_DP_LIST_DEF)
    target_compile_definitions(unit_tests PRIVATE FOUNTAINER_DP_LIST_DEF="${FOUNTAINER_DP_LIST_DEF}")
endif()

target_link_libraries(
    unit_tests
    PRIVATE
        fountainer_client
        Catch2::Catch2WithMain
)

add_test(NAME unit_tests COMMAND unit_tests)

# Tests bei JEDEM Build (auch reinem `cmake --build`): das Target haengt am
# ALL-Target, startet ctest nach dem Linken von unit_tests und laesst den
# Build bei einem roten Test scheitern. Abschalten mit
# -DFOUNTAINER_RUN_TESTS_ON_BUILD=OFF.
if(FOUNTAINER_RUN_TESTS_ON_BUILD)
    add_custom_target(
        fountainer_run_tests ALL
        COMMAND ${CMAKE_CTEST_COMMAND} -C $<CONFIG> --output-on-failure
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        DEPENDS unit_tests
        COMMENT "Unit-Tests ausfuehren (FOUNTAINER_RUN_TESTS_ON_BUILD=ON)"
        USES_TERMINAL
        VERBATIM
    )
endif()

# Hardware-Test gegen ein ECHTES Geraet (Safe-Matrix + Grenzwerte, Konzept
# §25/§26). Bewusst KEIN ctest-Eintrag — Aufruf von Hand:
#   <build>/test/hardware_test config/<geraete-config>.json
add_executable(hardware_test hardware/hardware_test.cpp)
target_link_libraries(hardware_test PRIVATE fountainer_client)
