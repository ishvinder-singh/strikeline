add_library(sl_base STATIC base/check.cc base/config.cc base/histogram.cc base/math_functions.cc base/random.cc)
target_include_directories(sl_base PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sl_base PUBLIC sl_flags)
