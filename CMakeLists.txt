cmake_minimum_required(VERSION 3.20)
project(aegis VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Warnings as errors keep the frozen contracts honest.
add_compile_options(-Wall -Wextra -Wpedantic)

add_library(aegis_core src/orderbook.cpp src/matching.cpp src/l2book.cpp
                   src/sync.cpp src/binance.cpp src/feedlog.cpp
                    src/trade.cpp)
target_include_directories(aegis_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(aegis_unit_tests tests/unit_tests.cpp)
target_link_libraries(aegis_unit_tests PRIVATE aegis_core)

# Usage: aegis_property_tests [seed] [ops] [full_scan_every] [op_log] [final_state]
add_executable(aegis_property_tests tests/property_tests.cpp)
target_link_libraries(aegis_property_tests PRIVATE aegis_core)

add_executable(aegis_matching_unit_tests tests/matching_unit_tests.cpp)
target_link_libraries(aegis_matching_unit_tests PRIVATE aegis_core)

# Usage: aegis_matching_property_tests [seed] [ops] [scan_every] [policy]
#        [maker_bps] [taker_bps] [op_log] [final_state]
add_executable(aegis_matching_property_tests tests/matching_property_tests.cpp)
target_link_libraries(aegis_matching_property_tests PRIVATE aegis_core)

add_executable(aegis_sync_unit_tests tests/sync_unit_tests.cpp)
target_link_libraries(aegis_sync_unit_tests PRIVATE aegis_core)

# Usage: aegis_sync_property_tests                                   (ctest)
#        aegis_sync_property_tests sim <seed> <ops> <log> <trace> <final>
#        aegis_sync_property_tests replay <log> <exp_trace|-> <exp_final|->
add_executable(aegis_sync_property_tests tests/sync_property_tests.cpp)
target_link_libraries(aegis_sync_property_tests PRIVATE aegis_core)

add_executable(aegis_binance_unit_tests tests/binance_unit_tests.cpp)
target_link_libraries(aegis_binance_unit_tests PRIVATE aegis_core)

# Usage: aegis_binance_property_tests
#        aegis_binance_property_tests sim <seed> <ops> <log> <trace> <final> <raw>
add_executable(aegis_binance_property_tests tests/binance_property_tests.cpp)
target_link_libraries(aegis_binance_property_tests PRIVATE aegis_core)

# ------------------------------------------------------------------- M4 T2
# Aggregate-trade adapter (separate T namespace, docs/T2_PROTOCOL_NOTE.md).
# Usage: aegis_aggtrade_unit_tests <fixtures/aggtrade dir>
add_executable(aegis_aggtrade_unit_tests tests/aggtrade_unit_tests.cpp)
target_link_libraries(aegis_aggtrade_unit_tests PRIVATE aegis_core)

add_executable(aegis_aggtrade_recovery_tests tests/aggtrade_recovery_tests.cpp)
target_link_libraries(aegis_aggtrade_recovery_tests PRIVATE aegis_core)

# ------------------------------------------------------------------- M4 T3
# Deterministic event scheduler + latency model (T3 namespace, docs/
# T3_DESIGN.md, T3_EVENT_ORDERING.md, T3_LATENCY_MODEL.md).
add_library(aegis_sim src/sched.cpp src/latency.cpp)
target_include_directories(aegis_sim PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Usage: aegis_sched_integration_tests            (ctest)
#        aegis_sched_integration_tests emit-fixture <trace> <latency> <digest>
add_executable(aegis_sched_integration_tests tests/scheduler_integration_tests.cpp)
target_link_libraries(aegis_sched_integration_tests PRIVATE aegis_sim)
add_test(NAME sched_integration COMMAND aegis_sched_integration_tests)

add_executable(aegis_sched_stress_tests tests/scheduler_stress_tests.cpp)
target_link_libraries(aegis_sched_stress_tests PRIVATE aegis_sim)
add_test(NAME sched_stress COMMAND aegis_sched_stress_tests)

enable_testing()
add_test(NAME unit COMMAND aegis_unit_tests)
add_test(NAME property_million COMMAND aegis_property_tests 42 1000000 128)
add_test(NAME property_seed2 COMMAND aegis_property_tests 123 250000 64)
add_test(NAME matching_unit COMMAND aegis_matching_unit_tests)
# All four STP policies, each under a different seed.
add_test(NAME matching_property_cancel_resting
         COMMAND aegis_matching_property_tests 42 200000 128 2 10 25)
add_test(NAME matching_property_allow
         COMMAND aegis_matching_property_tests 99 200000 128 0 10 25)
add_test(NAME matching_property_cancel_aggressor
         COMMAND aegis_matching_property_tests 123 200000 128 1 10 25)
add_test(NAME matching_property_cancel_both
         COMMAND aegis_matching_property_tests 7 200000 128 3 10 25)
add_test(NAME sync_unit COMMAND aegis_sync_unit_tests)
add_test(NAME sync_property
         COMMAND aegis_sync_property_tests sim 42 200000
                 /tmp/aegis_sync.log /tmp/aegis_sync.trace /tmp/aegis_sync.final)
add_test(NAME sync_property_seed2
         COMMAND aegis_sync_property_tests sim 99 100000
                 /tmp/aegis_sync2.log /tmp/aegis_sync2.trace /tmp/aegis_sync2.final)
add_test(NAME sync_replay_fixture
         COMMAND aegis_sync_property_tests replay
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/l2_fixture.log
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/l2_fixture.trace
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/l2_fixture.final)
add_test(NAME binance_unit COMMAND aegis_binance_unit_tests)
add_test(NAME binance_property
         COMMAND aegis_binance_property_tests sim 42 50000
                 /tmp/aegis_bin_prop.log /tmp/aegis_bin_prop.trace
                 /tmp/aegis_bin_prop.final /tmp/aegis_bin_prop.raw)
# Cross-binary: the CORE harness replays a connector-produced fixture.
add_test(NAME binance_replay_fixture
         COMMAND aegis_sync_property_tests replay
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/live_fixture.log
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/live_fixture.trace
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/live_fixture.final)

# M4 T2: parser/writer/golden fixture + recovery scenarios.
add_test(NAME aggtrade_unit
         COMMAND aegis_aggtrade_unit_tests
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/aggtrade)
add_test(NAME aggtrade_recovery COMMAND aegis_aggtrade_recovery_tests)

# ---------------------------------------------------------------------- G4
# Live transport stack (G4_DESIGN.md v1.1, CR-3: OpenSSL + POSIX only).
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)

add_library(aegis_g4 src/ws_codec.cpp src/http_client.cpp src/rest_shell.cpp
                      src/ws_shell.cpp)
target_include_directories(aegis_g4 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(aegis_g4 PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads
                                         aegis_core)

add_executable(aegis_ws_codec_tests tests/ws_codec_tests.cpp)
target_link_libraries(aegis_ws_codec_tests PRIVATE aegis_g4)
add_test(NAME ws_codec_unit COMMAND aegis_ws_codec_tests)

add_executable(aegis_http_client_tests tests/http_client_tests.cpp)
target_link_libraries(aegis_http_client_tests PRIVATE aegis_g4)
add_test(NAME http_client_unit COMMAND aegis_http_client_tests)

add_executable(aegis_rest_shell_tests tests/rest_shell_tests.cpp)
target_link_libraries(aegis_rest_shell_tests PRIVATE aegis_g4)
add_test(NAME rest_shell_unit COMMAND aegis_rest_shell_tests)

add_executable(aegis_ws_shell_tests tests/ws_shell_tests.cpp)
target_link_libraries(aegis_ws_shell_tests PRIVATE aegis_g4)
add_test(NAME ws_shell_loopback COMMAND aegis_ws_shell_tests)

# G4 Phase 3 — connector-level reconnect reliability integration:
# real WsShell loopback driving the frozen BinanceConnector through a
# disconnect -> reconnect -> u-gap -> fresh-snapshot resync recovery.
add_executable(aegis_g4_reconnect_tests tests/g4_reconnect_tests.cpp)
target_link_libraries(aegis_g4_reconnect_tests PRIVATE aegis_g4)
add_test(NAME g4_reconnect_integration COMMAND aegis_g4_reconnect_tests)

# G4 T6/T7: pure-Python validation tools (anchor validator EC matrix +
# offline replay timing). Registered with the workspace python3.
find_program(AEGIS_PYTHON3 python3)
if(AEGIS_PYTHON3)
  add_test(NAME anchor_validator_ec_matrix
           COMMAND ${AEGIS_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/tests/anchor_validator_tests.py)
  add_test(NAME replay_timing
           COMMAND ${AEGIS_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_timing_tests.py)
  add_test(NAME trade_ledger_validator
           COMMAND ${AEGIS_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/tests/trade_ledger_validator.py selftest)
  # M4 T3 Phase 6: independent Python validator over the golden scheduler
  # fixtures (semantic replay + digest + latency reference + negative
  # controls). Regenerate fixtures with:
  #   aegis_sched_integration_tests emit-fixture \
  #     tests/fixtures/sched/golden.trace \
  #     tests/fixtures/sched/golden.latency tests/fixtures/sched/golden.digest
  add_test(NAME scheduler_validator
           COMMAND ${AEGIS_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/tests/scheduler_validator.py
                   ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/sched)
else()
  message(WARNING "python3 not found: anchor_validator_ec_matrix and replay_timing tests not registered")
endif()

# Live driver — NOT a ctest (touches the public Internet on purpose).
# Usage: aegis_g4_driver [--symbol BTCUSDT] [--out DIR] [--seconds N]
#                      [--ws-host H] [--ws-port P] [--rest-host H]
add_executable(aegis_g4_driver src/g4_driver.cpp)
target_link_libraries(aegis_g4_driver PRIVATE aegis_g4)

# M4 T2 live driver — NOT a ctest (touches the public Internet on purpose).
# Usage: aegis_t2_driver [--symbol BTCUSDT] [--out DIR] [--seconds N]
#                      [--ws-host H] [--ws-port P] [--rest-host H]
add_executable(aegis_t2_driver src/t2_driver.cpp)
target_link_libraries(aegis_t2_driver PRIVATE aegis_g4)

# ------------------------------------------------------------------ web app
# Playground CLI: thin JSON binding (stdin -> stdout) over the frozen
# engines for the AEGIS web application. NOT a ctest (exercised by the
# backend API tests instead). Adds no engine semantics; see
# webapp/backend for the API that invokes it.
add_executable(aegis_play src/play_cli.cpp)
target_link_libraries(aegis_play PRIVATE aegis_core aegis_sim)
