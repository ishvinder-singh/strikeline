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
    # The tests read their data files through Node.js.
    target_link_options(${name} PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB)
  endif()
  gtest_discover_tests(${name} DISCOVERY_TIMEOUT 60)
endfunction()

sl_test(base_test LINKS sl_base SOURCES
  base/config_test.cc base/hash_test.cc base/histogram_test.cc base/math_functions_test.cc base/random_test.cc)
target_compile_definitions(base_test PRIVATE SL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
sl_test(pricing_test LINKS sl_pricing SOURCES
  pricing/black76_test.cc pricing/contracts_test.cc pricing/svi_test.cc)
target_compile_definitions(pricing_test PRIVATE SL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
sl_test(protocol_test LINKS sl_protocol SOURCES protocol/codec_test.cc protocol/describe.cc)

sl_test(book_test LINKS sl_book SOURCES book/order_book_test.cc)
sl_test(exchange_test LINKS sl_exchange SOURCES
  exchange/exchange_test.cc exchange/exchange_vs_reference_test.cc exchange/feed_checker.cc exchange/feed_test.cc
  exchange/message_dump.cc exchange/session_test.cc exchange/test_market.cc protocol/describe.cc
  reference/reference_exchange.cc)

if(NOT EMSCRIPTEN)
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  add_test(NAME script.layering COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_layering.py)
  add_test(NAME script.python_decoder COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/decode_protocol.py
    --record $<TARGET_FILE:exchange_test>)
  # Sanitizers add calls of their own, so the symbols of such a build say nothing.
  if(NOT SL_SANITIZE)
    add_test(NAME script.symbols COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_symbols.py
      $<TARGET_FILE:sl_base> $<TARGET_FILE:sl_protocol> $<TARGET_FILE:sl_book> $<TARGET_FILE:sl_exchange>
      $<TARGET_FILE:sl_pricing>)
  endif()
endif()
