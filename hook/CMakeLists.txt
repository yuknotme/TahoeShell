# Крючок сворачивания в программах (MinimizeHook.cpp → TahoeHook.dll) и его помощник (Host.cpp → TahoeHookHost.exe).
# Собирается дважды: из основного проекта для x64 (add_subdirectory) и отдельной 32-битной сборкой (ExternalProject в
# корневом CMakeLists) — у 32-битных файлов в имени «32». Файлы — рядом с TahoeShell.exe (TAHOE_HOOK_OUT/<конфигурация>)
cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(TahoeHook LANGUAGES CXX) # своя сборка (32-битная)
endif()
if(NOT DEFINED TAHOE_HOOK_OUT)
    set(TAHOE_HOOK_OUT ${CMAKE_BINARY_DIR})
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(TAHOE_HOOK_SUFFIX 32)
else()
    set(TAHOE_HOOK_SUFFIX "")
endif()

add_library(TahoeHookDll SHARED MinimizeHook.cpp TahoeHook.def)
add_executable(TahoeHookHost WIN32 Host.cpp)
foreach(t TahoeHookDll TahoeHookHost)
    target_compile_definitions(${t} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
    target_compile_options(${t} PRIVATE /W4 /permissive- /utf-8)
    set_target_properties(${t} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY_RELEASE ${TAHOE_HOOK_OUT}/Release
        RUNTIME_OUTPUT_DIRECTORY_DEBUG ${TAHOE_HOOK_OUT}/Debug
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${TAHOE_HOOK_OUT}/RelWithDebInfo)
endforeach()
set_target_properties(TahoeHookDll PROPERTIES OUTPUT_NAME TahoeHook${TAHOE_HOOK_SUFFIX})
set_target_properties(TahoeHookHost PROPERTIES OUTPUT_NAME TahoeHookHost${TAHOE_HOOK_SUFFIX})
target_link_libraries(TahoeHookDll PRIVATE user32 dwmapi)
target_link_libraries(TahoeHookHost PRIVATE user32 advapi32 shell32 ole32 dwmapi)
