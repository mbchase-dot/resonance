# Tray app + on-demand settings window (UI-1 test UI, spike S5).
include(FetchContent)
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.91.5
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)

add_library(res_imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(res_imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(res_imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS)
target_link_libraries(res_imgui PUBLIC d3d11 dxgi d3dcompiler dwmapi)

add_executable(ResonanceTray WIN32 src/main.cpp src/settings_window.cpp)
target_compile_definitions(ResonanceTray PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(ResonanceTray PRIVATE res_device res_imgui ole32 shell32 user32 psapi)
res_set_warnings(ResonanceTray)
if(MINGW)
  target_link_options(ResonanceTray PRIVATE -municode) # wWinMain entry point
endif()
