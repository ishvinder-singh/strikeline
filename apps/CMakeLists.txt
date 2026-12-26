# What the programs and the end-to-end tests share.
add_library(sl_scenario STATIC scenario.cc)
target_include_directories(sl_scenario PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(sl_scenario PUBLIC sl_sim sl_live)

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

add_executable(sl_verify_app sl_verify.cc)
set_target_properties(sl_verify_app PROPERTIES OUTPUT_NAME sl_verify)
target_link_libraries(sl_verify_app PRIVATE sl_scenario)

add_library(sl_journal_files STATIC journal_files.cc)
target_link_libraries(sl_journal_files PUBLIC sl_scenario sl_view)
if(SL_VIEWER)
  add_executable(sl_view_app sl_view.cc)
  set_target_properties(sl_view_app PROPERTIES OUTPUT_NAME sl_view)
  target_link_libraries(sl_view_app PRIVATE sl_journal_files sl_panels sl_window)
  if(EMSCRIPTEN)
    # The page: index.html with what it loads.
    set(page ${CMAKE_BINARY_DIR}/page)
    file(MAKE_DIRECTORY ${page})
    set_target_properties(sl_view_app PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${page} OUTPUT_NAME index SUFFIX .html
      LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/page/index.html;${PROJECT_SOURCE_DIR}/scenarios/default.ini")
    target_link_options(sl_view_app PRIVATE -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB -sENVIRONMENT=web
      --shell-file ${CMAKE_CURRENT_SOURCE_DIR}/page/index.html
      --embed-file ${PROJECT_SOURCE_DIR}/scenarios/default.ini@scenarios/default.ini)
    file(WRITE ${page}/licenses.txt "Built with Emscripten, whose licence is at https://emscripten.org.\n")
    foreach(license ${imgui_SOURCE_DIR}/LICENSE.txt ${implot_SOURCE_DIR}/LICENSE)
      file(READ ${license} text)
      file(APPEND ${page}/licenses.txt "\n${text}")
    endforeach()
  endif()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(name sl_world sl_maker)
    add_executable(${name}_app ${name}.cc live_program.cc)
    set_target_properties(${name}_app PROPERTIES OUTPUT_NAME ${name})
    add_dependencies(${name}_app sl_commit)
    target_include_directories(${name}_app PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
    target_link_libraries(${name}_app PRIVATE sl_scenario sl_live_linux)
  endforeach()
  target_link_libraries(sl_maker_app PRIVATE sl_bypass_linux)
endif()
