# Прототип: светофор Tahoe поверх окон чужих программ (накладки из своего процесса, без внедрения).
# Отдельная сборка, в TahoeShell.exe не входит:
#   cmake -S proto/traffic-lights -B <папка сборки> -G "Visual Studio 17 2022" -A x64
#   cmake --build <папка сборки> --config Release
cmake_minimum_required(VERSION 3.24)
project(TrafficLightsProto LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

file(GLOB TL_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h)
add_executable(traffic-lights ${TL_SOURCES} app.manifest)
target_compile_definitions(traffic-lights PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_compile_options(traffic-lights PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /MP /wd4100)
target_link_libraries(traffic-lights PRIVATE d3d11 dxgi d2d1 dwmapi windowsapp windowscodecs ole32 oleaut32 uiautomationcore dbghelp)
# Символы и в Release: при падении журнал пишет функции и строки (main.cpp → crashFilter)
target_compile_options(traffic-lights PRIVATE /Zi)
target_link_options(traffic-lights PRIVATE /DEBUG /OPT:REF /OPT:ICF)
