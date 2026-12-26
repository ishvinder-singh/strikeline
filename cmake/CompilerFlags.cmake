# Every target links sl_flags.
set(SL_SANITIZE "" CACHE STRING "address (with undefined behaviour), thread, or empty")
option(SL_FUZZ "Build the fuzz targets (needs Clang with libFuzzer)" OFF)

add_library(sl_flags INTERFACE)
target_compile_features(sl_flags INTERFACE cxx_std_20)
target_compile_options(sl_flags INTERFACE
  -Wall -Wextra -Wpedantic -Werror
  -Wconversion -Wsign-conversion -Wshadow -Wold-style-cast -Wcast-align
  -Wnon-virtual-dtor -Woverloaded-virtual -Wdouble-promotion
  -Wformat=2 -Wimplicit-fallthrough -Wmissing-declarations
  $<$<CXX_COMPILER_ID:GNU>:-Wduplicated-cond -Wduplicated-branches -Wlogical-op>
  # Without this, compilers may fuse a*b+c into one rounding, and results differ between platforms.
  -ffp-contract=off
  # Nothing here reads errno after a square root or traps floating-point errors. Without these, compilers may not use
  # vector instructions for some loops. Results stay the same.
  -fno-math-errno -fno-trapping-math
  -fno-omit-frame-pointer -g)

if(EMSCRIPTEN)
  # Without this, an exception ends the program there. The libraries that are downloaded need it too.
  add_compile_options(-fwasm-exceptions)
  add_link_options(-fwasm-exceptions)
endif()

if(SL_SANITIZE STREQUAL "address")
  set(sl_sanitizer -fsanitize=address,undefined -fno-sanitize-recover=all)
  # AddressSanitizer accepts a read past the end of a span or string_view if the program owns that memory.
  # With these, the standard library checks every index.
  target_compile_definitions(sl_flags INTERFACE
    _GLIBCXX_ASSERTIONS _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG)
elseif(SL_SANITIZE STREQUAL "thread")
  set(sl_sanitizer -fsanitize=thread)
elseif(NOT SL_SANITIZE STREQUAL "")
  message(FATAL_ERROR "SL_SANITIZE must be address, thread or empty")
endif()
target_compile_options(sl_flags INTERFACE ${sl_sanitizer})
if(SL_SANITIZE)
  # Without any optimisation, a simulation takes longer than the time that it simulates.
  target_compile_options(sl_flags INTERFACE -O1)
endif()
target_link_options(sl_flags INTERFACE ${sl_sanitizer})
