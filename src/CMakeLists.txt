# sl_library(NAME SOURCES... LINKS LIBRARIES...) adds one library of src/ as sl_NAME.
function(sl_library name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;LINKS")
  add_library(sl_${name} STATIC ${arg_SOURCES})
  target_include_directories(sl_${name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(sl_${name} PUBLIC sl_flags ${arg_LINKS})
endfunction()

sl_library(base SOURCES
  base/check.cc base/config.cc base/histogram.cc base/math_functions.cc base/random.cc
  base/text.cc)
sl_library(protocol SOURCES protocol/feed_decoder.cc protocol/order_messages.cc LINKS sl_base)
sl_library(book SOURCES book/order_book.cc LINKS sl_base)
sl_library(journal SOURCES journal/journal.cc journal/records.cc LINKS sl_base)
sl_library(exchange LINKS sl_base sl_protocol sl_book sl_journal SOURCES
  exchange/exchange.cc exchange/feed_publisher.cc exchange/matching.cc exchange/output_queue.cc)
sl_library(feed SOURCES feed/feed_handler.cc LINKS sl_base sl_protocol sl_book)
sl_library(pricing LINKS sl_base SOURCES
  pricing/black76.cc pricing/contracts.cc pricing/implied_volatility.cc pricing/svi.cc pricing/svi_fit.cc
  pricing/vol_surface.cc)
sl_library(world LINKS sl_base sl_protocol sl_book sl_exchange sl_pricing sl_journal SOURCES
  world/script.cc world/world.cc world/world_config.cc)
sl_library(maker LINKS sl_base sl_protocol sl_book sl_feed sl_pricing sl_journal SOURCES
  maker/fit_inputs.cc maker/fit_path.cc maker/hot_path.cc maker/maker_config.cc maker/message_budget.cc
  maker/order_state.cc maker/quoter.cc maker/risk.cc)
sl_library(live LINKS sl_base sl_protocol sl_book sl_exchange sl_feed sl_pricing sl_journal sl_maker sl_world SOURCES
  live/clock.cc live/file.cc live/live_config.cc live/recorder.cc live/replay.cc live/state_file.cc live/verifier.cc
  live/wire_log.cc)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Threads REQUIRED)
  sl_library(live_linux LINKS sl_live Threads::Threads SOURCES live/live_world.cc live/socket.cc)
endif()
sl_library(sim LINKS sl_base sl_protocol sl_book sl_exchange sl_feed sl_pricing sl_journal sl_maker sl_world SOURCES
  sim/faults.cc sim/invariants.cc sim/maker_client.cc
  sim/maker_invariants.cc sim/network.cc sim/results.cc sim/sim_config.cc sim/simulator.cc)
