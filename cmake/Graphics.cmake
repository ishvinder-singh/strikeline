# The libraries that the viewer draws with, as sl_graphics.
include(FetchContent)

FetchContent_Declare(imgui
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.tar.gz
  URL_HASH SHA256=ab054563b427b32d3096a1bd975813d355aaabecfeb537f13cfda9d1dedfe2af)
FetchContent_Declare(implot
  URL https://github.com/epezent/implot/archive/refs/tags/v1.1.tar.gz
  URL_HASH SHA256=f13e1e111db2df1687e1568644429c2184eb5115867dc76bb0a8bd17a2e72ae8)
FetchContent_MakeAvailable(imgui implot)

add_library(sl_graphics STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${implot_SOURCE_DIR}/implot.cpp ${implot_SOURCE_DIR}/implot_items.cpp)
target_compile_features(sl_graphics PUBLIC cxx_std_20)
target_compile_definitions(sl_graphics PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_include_directories(sl_graphics SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${implot_SOURCE_DIR})

# A window with OpenGL, as sl_window. The browser build of GLFW comes with Emscripten.
add_library(sl_window STATIC
  ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(sl_window SYSTEM PUBLIC ${imgui_SOURCE_DIR}/backends)
target_link_libraries(sl_window PUBLIC sl_graphics)
# Apple calls all of OpenGL deprecated.
target_compile_definitions(sl_window PUBLIC GL_SILENCE_DEPRECATION)
if(EMSCRIPTEN)
  target_link_options(sl_window PUBLIC -sUSE_GLFW=3 -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2)
else()
  # On macOS, GLFW is partly Objective-C with extensions that only Clang knows.
  if(APPLE AND NOT CMAKE_C_COMPILER)
    cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH compilers)
    set(CMAKE_C_COMPILER ${compilers}/clang)
    set(CMAKE_OBJC_COMPILER ${compilers}/clang)
  endif()
  set(GLFW_BUILD_DOCS OFF)
  set(GLFW_INSTALL OFF)
  set(GLFW_BUILD_WAYLAND OFF)
  FetchContent_Declare(glfw
    URL https://github.com/glfw/glfw/archive/refs/tags/3.5.1.tar.gz
    URL_HASH SHA256=5234f4f29473e9a06bc7847d8371858dd135d38466eeeaa652fdc9f8f9ff0c20
    SYSTEM)
  FetchContent_MakeAvailable(glfw)
  find_package(OpenGL REQUIRED)
  target_link_libraries(sl_window PUBLIC glfw OpenGL::GL)
endif()
