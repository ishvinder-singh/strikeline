include(FetchContent)
set(INSTALL_GTEST OFF)
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
  URL_HASH SHA256=6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5
  SYSTEM)
FetchContent_MakeAvailable(googletest)
include(GoogleTest)

add_executable(base_test
  base/config_test.cc base/hash_test.cc base/histogram_test.cc base/math_functions_test.cc base/random_test.cc)
target_include_directories(base_test PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_definitions(base_test PRIVATE SL_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(base_test PRIVATE sl_base GTest::gtest_main)

if(EMSCRIPTEN)
  # The tests read their data files through Node.js.
  target_link_options(base_test PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB)
endif()
gtest_discover_tests(base_test DISCOVERY_TIMEOUT 60)

if(NOT EMSCRIPTEN)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME script.layering COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_layering.py)
  # Sanitizers add calls of their own, so the symbols of such a build say nothing.
  if(NOT SL_SANITIZE)
    add_test(NAME script.symbols
      COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/scripts/check_symbols.py $<TARGET_FILE:sl_base>)
  endif()
endif()
