cmake_minimum_required(VERSION 3.24)
project(TahoeShell LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

file(GLOB_RECURSE TAHOE_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/src/*.cpp
    ${CMAKE_SOURCE_DIR}/src/*.h)

# The official v281 includes two commits after v280. Count only commits
# after that published milestone in the full repository (see release.ps1).
if(DEFINED TAHOE_VERSION_OVERRIDE)
    set(TAHOE_VERSION ${TAHOE_VERSION_OVERRIDE})
else()
    execute_process(COMMAND git rev-list --count HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                    OUTPUT_VARIABLE TAHOE_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE TAHOE_GIT_RC)
    if(NOT TAHOE_GIT_RC EQUAL 0 OR TAHOE_VERSION STREQUAL "")
        set(TAHOE_VERSION 0)
    else()
        set(TAHOE_BASE_281 "0feb368318bc1c5c482816734db22283cf84873b")
        execute_process(COMMAND git merge-base --is-ancestor ${TAHOE_BASE_281} HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                        ERROR_QUIET RESULT_VARIABLE TAHOE_HAS_281)
        if(TAHOE_HAS_281 EQUAL 0)
            execute_process(COMMAND git rev-list --count ${TAHOE_BASE_281}..HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                            OUTPUT_VARIABLE TAHOE_SINCE_281 OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(TAHOE_SINCE_281 MATCHES "^[0-9]+$")
                math(EXPR TAHOE_VERSION "281 + ${TAHOE_SINCE_281}")
            endif()
        endif()
    endif()
endif()
execute_process(COMMAND git rev-parse --short=10 HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE TAHOE_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
configure_file(${CMAKE_SOURCE_DIR}/res/TahoeVersion.h.in ${CMAKE_BINARY_DIR}/generated/TahoeVersion.h @ONLY)
message(STATUS "TahoeShell version ${TAHOE_VERSION} (${TAHOE_COMMIT})")

add_executable(TahoeShell WIN32
    ${TAHOE_SOURCES}
    res/app.rc
    res/app.manifest)

target_include_directories(TahoeShell PRIVATE src res shaders ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(TahoeShell PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00)
target_compile_options(TahoeShell PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /MP /bigobj
    /wd4100 /wd4201)
target_link_libraries(TahoeShell PRIVATE
    d3d11 dxgi d2d1 dwrite dcomp d3dcompiler dwmapi windowsapp dxguid
    shcore shlwapi comctl32 uxtheme version propsys windowscodecs powrprof dxva2 wlanapi ole32
    mfplat mfreadwrite mfuuid bthprops setupapi dbghelp secur32 wtsapi32 winspool oleacc
    wuguid wscapi netapi32 winmm xinput iphlpapi rasapi32 comdlg32 wbemuuid oleaut32 mpr pdh taskschd winhttp)
# Символы и карта адресов и в Release: при падении crash-log.txt хранит адрес (RVA), по карте видно функцию;
# рядом с exe пишется crash.dmp. На скорость кода не влияет
target_compile_options(TahoeShell PRIVATE /Zi)
target_link_options(TahoeShell PRIVATE /DEBUG /MAP /OPT:REF /OPT:ICF)

# Шейдер вшивается в exe как ресурс (res/app.rc) — пересобирать при изменении.
set_property(SOURCE res/app.rc APPEND PROPERTY OBJECT_DEPENDS
    ${CMAKE_SOURCE_DIR}/shaders/glass.hlsl ${CMAKE_SOURCE_DIR}/shaders/island.hlsl)

# Крючок сворачивания в программах (hook/): 64-битный — здесь же, 32-битный — отдельной сборкой Win32. Всё — рядом с exe
target_include_directories(TahoeShell PRIVATE hook)
set(TAHOE_HOOK_OUT ${CMAKE_BINARY_DIR})
add_subdirectory(hook)
include(ExternalProject)
ExternalProject_Add(TahoeHook32
    SOURCE_DIR ${CMAKE_SOURCE_DIR}/hook
    BINARY_DIR ${CMAKE_BINARY_DIR}/hook32
    CMAKE_GENERATOR ${CMAKE_GENERATOR}
    CMAKE_GENERATOR_PLATFORM Win32
    CMAKE_ARGS -DTAHOE_HOOK_OUT=${CMAKE_BINARY_DIR}
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --config $<CONFIG>
    INSTALL_COMMAND ""
    BUILD_ALWAYS TRUE)
add_dependencies(TahoeShell TahoeHookDll TahoeHookHost TahoeHook32)

# Конфиги рядом с exe
add_custom_command(TARGET TahoeShell POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/config $<TARGET_FILE_DIR:TahoeShell>/config)
