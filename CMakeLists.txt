cmake_minimum_required(VERSION 3.24)
project(overcast VERSION 1.2.0 LANGUAGES C CXX)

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
  src/main.cpp src/gpu.cpp src/capture.cpp src/tracker.cpp src/weather.cpp src/snowman.cpp
  src/overlay.cpp src/glass_sim.cpp src/fluid.cpp src/songprint.cpp src/settings.cpp src/ui.cpp src/audio.cpp src/snapshot.cpp
  src/media.cpp src/lyrics.cpp src/analyzer.cpp src/beat.cpp src/textfx.cpp src/fontmatch.cpp src/kinetic.cpp src/kinetic_demo.cpp src/kinetic_post.cpp src/kinetic_style.cpp src/song_weather.cpp src/sync.cpp third_party/miniz/miniz.c
  src/lyric_sfx.cpp src/appfeat.cpp src/live_weather.cpp res/overcast.rc)
target_include_directories(overcast PRIVATE src third_party third_party/miniaudio)
# A development build looks for shaders and sounds in the source tree first (live shader editing). A build for
# distribution (-DOVERCAST_DIST=ON) must not carry the builder's folder names: it only looks next to the exe.
option(OVERCAST_DIST "Build for distribution: no local paths in the binary" OFF)
if(OVERCAST_DIST)
  set(OVERCAST_SOURCE_DIR_DEF "?")   # never an existing path
  file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}/" OVERCAST_TRIM_PREFIX)
  target_compile_options(overcast PRIVATE "/d1trimfile:${OVERCAST_TRIM_PREFIX}")
  target_compile_options(imgui PRIVATE "/d1trimfile:${OVERCAST_TRIM_PREFIX}")
  target_link_options(overcast PRIVATE /PDBALTPATH:overcast.pdb)
else()
  set(OVERCAST_SOURCE_DIR_DEF "${CMAKE_SOURCE_DIR}")
endif()
target_compile_definitions(overcast PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  OVERCAST_SOURCE_DIR="${OVERCAST_SOURCE_DIR_DEF}"
  OVERCAST_VER_MAJOR=${PROJECT_VERSION_MAJOR} OVERCAST_VER_MINOR=${PROJECT_VERSION_MINOR} OVERCAST_VER_PATCH=${PROJECT_VERSION_PATCH}
  OVERCAST_VERSION="${PROJECT_VERSION}")
target_compile_options(overcast PRIVATE /Zi /W3 /utf-8 /EHsc /permissive- /await:strict /bigobj $<$<CONFIG:Release>:/GL>)
target_link_libraries(overcast PRIVATE imgui d3d11 dxgi dcomp d3dcompiler dwmapi shcore
  windowscodecs d2d1 dwrite dxguid winhttp windowsapp ole32 uuid shell32 user32 gdi32 advapi32 wtsapi32 winmm)

add_custom_command(TARGET overcast POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/shaders $<TARGET_FILE_DIR:overcast>/shaders
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/fonts $<TARGET_FILE_DIR:overcast>/fonts)

target_link_options(overcast PRIVATE /DEBUG $<$<CONFIG:Release>:/LTCG>)

# the resource compiler's dependency scan misses the pictures the .rc embeds: rebuild it when they change
set_source_files_properties(res/overcast.rc PROPERTIES OBJECT_DEPENDS
  "${CMAKE_SOURCE_DIR}/res/overcast.ico;${CMAKE_SOURCE_DIR}/res/overcast_32.png")
