include(FetchContent)
set(INSTALL_GTEST OFF)
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
  URL_HASH SHA256=6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5
  SYSTEM)
FetchContent_MakeAvailable(googletest)
include(GoogleTest)

# sl_test(NAME SOURCES... LINKS LIBRARIES...)
function(sl_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;LINKS")
  add_executable(${name} ${arg_SOURCES})
  target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(${name} PRIVATE ${arg_LINKS} GTest::gmock GTest::gtest_main)
  if(EMSCRIPTEN)
    target_link_options(${name} PRIVATE ${SL_NODE_OPTIONS})
  endif()
  gtest_discover_tests(${name} DISCOVERY_TIMEOUT 60)
endfunction()

sl_test(base_test LINKS sl_base SOURCES
  base/config_test.cc base/hash_test.cc base/math_functions_test.cc base/random_test.cc)
if(NOT EMSCRIPTEN)
  find_package(Threads REQUIRED)
  target_sources(base_test PRIVATE base/ring_test.cc)
  target_link_libraries(base_test PRIVATE Threads::Threads)
endif()
target_compile_definitions(base_test PRIVATE SL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
sl_test(pricing_test LINKS sl_pricing SOURCES
  pricing/black76_test.cc pricing/contracts_test.cc pricing/implied_volatility_test.cc pricing/svi_fit_test.cc
  pricing/svi_test.cc)
target_compile_definitions(pricing_test PRIVATE SL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
sl_test(protocol_test LINKS sl_protocol SOURCES protocol/codec_test.cc protocol/describe.cc)

sl_test(book_test LINKS sl_book SOURCES book/order_book_test.cc)
sl_test(journal_test LINKS sl_journal SOURCES journal/journal_test.cc)
sl_test(ethernet_test LINKS sl_bypass SOURCES bypass/ethernet_test.cc)

# What several test programs share.
add_library(sl_test_tools STATIC
  exchange/feed_checker.cc exchange/journal_checker.cc exchange/message_dump.cc exchange/test_market.cc)
target_link_libraries(sl_test_tools PUBLIC sl_reference GTest::gtest)

sl_test(exchange_test LINKS sl_test_tools SOURCES
  exchange/exchange_test.cc exchange/exchange_vs_reference_test.cc exchange/feed_test.cc exchange/session_test.cc)
sl_test(feed_test LINKS sl_test_tools sl_feed SOURCES
  feed/feed_handler_test.cc feed/feed_tape.cc feed/feed_vs_exchange_test.cc)

sl_test(world_test LINKS sl_world SOURCES
  world/world_config_test.cc world/world_runner.cc world/world_test.cc)

sl_test(maker_test LINKS sl_sim SOURCES
  maker/fit_path_test.cc maker/hot_path_test.cc maker/maker_config_test.cc maker/message_budget_test.cc maker/order_state_test.cc
  maker/pit.cc maker/quoter_test.cc)

sl_test(sim_test LINKS sl_test_tools sl_scenario SOURCES
  sim/faults_test.cc sim/feed_listener.cc sim/fit_test.cc sim/invariants_test.cc sim/maker_invariants_test.cc sim/network_test.cc
  sim/quoting_client.cc sim/results_test.cc sim/simulator_test.cc
  sim/worked_example_test.cc)
target_compile_definitions(sim_test PRIVATE SL_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

sl_test(view_test LINKS sl_journal_files SOURCES
  view/journal_files_test.cc view/playback_test.cc view/view_state_test.cc)
if(SL_VIEWER)
  target_sources(view_test PRIVATE view/panels_test.cc)
  target_link_libraries(view_test PRIVATE sl_panels)
endif()
target_compile_definitions(view_test PRIVATE SL_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

# The browser has no threads.
if(NOT EMSCRIPTEN)
  sl_test(live_test LINKS sl_live sl_scenario SOURCES live/clock_test.cc live/file_test.cc live/live_config_test.cc live/path_links_test.cc
    live/reaction_timer_test.cc live/recorder_test.cc live/replay_test.cc live/state_file_test.cc live/verifier_test.cc)
  target_compile_definitions(live_test PRIVATE SL_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
endif()

# allocations.cc replaces operator new, so these are programs of their own. ThreadSanitizer has one of its own.
if(NOT SL_SANITIZE STREQUAL "thread")
  set(allocation_counter allocations.cc)
  sl_test(alloc_test LINKS sl_sim SOURCES allocations.cc sim/alloc_test.cc)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  sl_test(socket_test LINKS sl_live_linux SOURCES live/socket_test.cc)
  sl_test(loopback_test LINKS sl_live_linux sl_scenario SOURCES ${allocation_counter} live/loopback_test.cc)
  target_compile_definitions(loopback_test PRIVATE SL_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  if(allocation_counter)
    target_compile_definitions(loopback_test PRIVATE SL_COUNTS_ALLOCATIONS)
  endif()
endif()

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
# In the browser build, CMake would run the target Python3::Interpreter with Node.js.
add_test(NAME script.golden_journals COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/scripts/check_golden_journals.py ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:sl_sim_app>)

if(NOT EMSCRIPTEN)
  add_executable(dst sim/dst.cc)
  target_include_directories(dst PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(dst PRIVATE sl_scenario sl_reference Threads::Threads)
  set(SL_DST_SEEDS 30 CACHE STRING "Number of simulations for each fault profile")
  foreach(profile calm lossy hostile)
    add_test(NAME dst.${profile} COMMAND dst ${PROJECT_SOURCE_DIR}/scenarios/default.ini ${profile} 1-${SL_DST_SEEDS})
  endforeach()
  add_test(NAME dst.coverage COMMAND dst ${PROJECT_SOURCE_DIR}/scenarios/stress.ini hostile 1-${SL_DST_SEEDS} --coverage)
  # Each uses all processors.
  set_tests_properties(dst.calm dst.lossy dst.hostile dst.coverage PROPERTIES RUN_SERIAL ON TIMEOUT 1200)

  add_test(NAME script.layering COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_layering.py)
  add_test(NAME script.results_have_context COMMAND Python3::Interpreter
    ${PROJECT_SOURCE_DIR}/scripts/check_latency_results.py)
  add_test(NAME script.python_decoder COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/decode_protocol.py
    --record $<TARGET_FILE:exchange_test>)
  add_test(NAME script.python_decoder_of_a_simulation COMMAND Python3::Interpreter
    ${PROJECT_SOURCE_DIR}/scripts/decode_protocol.py --record $<TARGET_FILE:sim_test>)
  add_test(NAME script.python_reads_journal COMMAND Python3::Interpreter
    ${PROJECT_SOURCE_DIR}/scripts/check_journal_reader.py $<TARGET_FILE:journal_test>)
  add_test(NAME script.moves_of_a_stock COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_moves.py
    $<TARGET_FILE:sl_sim_app>)
  add_test(NAME script.metrics_agree COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_results.py
    $<TARGET_FILE:sl_sim_app>)
  option(SL_BENCH "Also check the speed, on a quiet machine and with a release build" OFF)
  if(SL_BENCH)
    add_test(NAME bench.sim_speed COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_sim_speed.py
      $<TARGET_FILE:sl_sim_app>)
    set_tests_properties(bench.sim_speed PROPERTIES RUN_SERIAL ON)
  endif()
  set(scenario ${PROJECT_SOURCE_DIR}/scenarios/default.ini)
  # Long enough for the check that the feed handlers recover.
  add_test(NAME sl_sim.runs_a_scenario COMMAND sl_sim_app ${scenario} --set world.duration=8s --set sim.profile=hostile
    --seeds 1-3)
  add_test(NAME sl_sim.names_a_wrong_key COMMAND sl_sim_app ${scenario} --set world.speed=1)
  set_tests_properties(sl_sim.names_a_wrong_key PROPERTIES PASS_REGULAR_EXPRESSION "unknown key 'speed'")
  # Sanitizers add calls of their own, so the symbols of such a build say nothing. With link-time optimisation, the
  # libraries have no machine code yet, and not every nm can read what they have instead.
  if(NOT SL_SANITIZE AND NOT CMAKE_INTERPROCEDURAL_OPTIMIZATION)
    add_test(NAME script.symbols COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_symbols.py
      $<TARGET_FILE:sl_base> $<TARGET_FILE:sl_protocol> $<TARGET_FILE:sl_book> $<TARGET_FILE:sl_exchange>
      $<TARGET_FILE:sl_pricing> $<TARGET_FILE:sl_feed> $<TARGET_FILE:sl_journal>
      $<TARGET_FILE:sl_world> $<TARGET_FILE:sl_maker>)
  endif()
endif()
