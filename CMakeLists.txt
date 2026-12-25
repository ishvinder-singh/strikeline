cmake_minimum_required(VERSION 3.28)
project(strikeline LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(CompilerFlags)

# For programs that run in Node.js and read files through it.
set(SL_NODE_OPTIONS -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB)

add_subdirectory(src)
add_subdirectory(tests/reference)
add_subdirectory(apps)
if(SL_FUZZ)
  add_subdirectory(fuzz)
endif()
include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
