# A second, simpler exchange. The tests and sl_sim compare the real one with it.
add_library(sl_reference STATIC reference_exchange.cc reference_oracle.cc ../protocol/describe.cc)
target_include_directories(sl_reference PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(sl_reference PUBLIC sl_sim)
