cmake_minimum_required(VERSION 3.24)
project(overcast LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC
  ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)

add_executable(overcast WIN32
  src/main.cpp src/gpu.cpp src/capture.cpp src/tracker.cpp src/weather.cpp
  src/overlay.cpp src/glass_sim.cpp src/settings.cpp src/ui.cpp src/audio.cpp src/snapshot.cpp
  src/media.cpp src/lyrics.cpp src/analyzer.cpp src/textfx.cpp src/kinetic.cpp src/kinetic_demo.cpp src/kinetic_post.cpp src/kinetic_style.cpp src/sync.cpp third_party/miniz/miniz.c
  src/lyric_sfx.cpp)
target_include_directories(overcast PRIVATE src third_party third_party/miniaudio)
target_compile_definitions(overcast PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  OVERCAST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(overcast PRIVATE /Zi /W3 /utf-8 /EHsc /permissive- /await:strict /bigobj)
target_link_libraries(overcast PRIVATE imgui d3d11 dxgi dcomp d3dcompiler dwmapi shcore
  windowscodecs d2d1 dwrite dxguid winhttp windowsapp ole32 uuid shell32 user32 gdi32 advapi32)

add_custom_command(TARGET overcast POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/shaders $<TARGET_FILE_DIR:overcast>/shaders)

target_link_options(overcast PRIVATE /DEBUG)
