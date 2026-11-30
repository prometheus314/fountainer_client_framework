# Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#
# Unit-Tests (Catch2) gegen fountainer_core/fountainer_client — Netz- und
# Geraetetests laufen separat (tools/, test/hardware spaeter).
find_package(Catch2 3 REQUIRED)

add_executable(
    unit_tests

    test_config.cpp
    test_canonical.cpp
    test_auth.cpp
    test_envelope.cpp
    test_datapoints.cpp
    test_dispatcher.cpp
    test_controller_session.cpp
    test_manager_poller.cpp
    test_logs_commands.cpp
    test_api_review.cpp
    test_client_reconnect.cpp
    test_restore_guard.cpp
    test_security.cpp
    test_events.cpp
    test_maintenance.cpp
    test_constraints.cpp
    test_codec_edge.cpp
    test_session_errors.cpp
    test_dispatcher_priority.cpp
    test_catalog.cpp
    test_core_api.cpp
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

# Hardware-Test gegen ein ECHTES Geraet (Safe-Matrix + Grenzwerte, Konzept
# §25/§26). Bewusst KEIN ctest-Eintrag — Aufruf von Hand:
#   /app/build/test/hardware_test /app/config/client.fnt-000001.json
add_executable(hardware_test hardware/Test.cpp)
target_link_libraries(hardware_test PRIVATE fountainer_client)
