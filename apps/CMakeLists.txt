# What the programs and the end-to-end tests share.
add_library(sl_scenario STATIC scenario.cc)
target_include_directories(sl_scenario PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(sl_scenario PUBLIC sl_sim)

# Runs at every build, but changes the header only if the commit is another one.
set(commit_header ${CMAKE_CURRENT_BINARY_DIR}/generated/commit.h)
add_custom_target(sl_commit BYPRODUCTS ${commit_header}
  COMMAND ${CMAKE_COMMAND} -D SOURCE=${PROJECT_SOURCE_DIR} -D HEADER=${commit_header}
    -P ${PROJECT_SOURCE_DIR}/cmake/WriteCommit.cmake)

add_executable(sl_sim_app sl_sim.cc)
set_target_properties(sl_sim_app PROPERTIES OUTPUT_NAME sl_sim)
add_dependencies(sl_sim_app sl_commit)
target_include_directories(sl_sim_app PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(sl_sim_app PRIVATE sl_scenario sl_reference)
if(EMSCRIPTEN)
  target_link_options(sl_sim_app PRIVATE ${SL_NODE_OPTIONS})
endif()
