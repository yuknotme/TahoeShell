cmake_minimum_required(VERSION 3.24)
project(TahoeShell LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

file(GLOB_RECURSE TAHOE_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/src/*.cpp
    ${CMAKE_SOURCE_DIR}/src/*.h)

add_executable(TahoeShell WIN32
    ${TAHOE_SOURCES}
    res/app.rc
    res/app.manifest)

target_include_directories(TahoeShell PRIVATE src res shaders)
target_compile_definitions(TahoeShell PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00)
target_compile_options(TahoeShell PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /MP /bigobj
    /wd4100 /wd4201)
target_link_libraries(TahoeShell PRIVATE
    d3d11 dxgi d2d1 dwrite dcomp d3dcompiler dwmapi windowsapp dxguid
    shcore shlwapi comctl32 uxtheme version propsys windowscodecs powrprof dxva2 wlanapi ole32
    mfplat mfreadwrite mfuuid bthprops dbghelp secur32 wtsapi32 winspool oleacc
    wuguid wscapi netapi32 winmm xinput iphlpapi rasapi32 comdlg32 wbemuuid oleaut32 mpr pdh)
# Символы и карта адресов и в Release: при падении crash-log.txt хранит адрес (RVA), по карте видно функцию;
# рядом с exe пишется crash.dmp. На скорость кода не влияет
target_compile_options(TahoeShell PRIVATE /Zi)
target_link_options(TahoeShell PRIVATE /DEBUG /MAP /OPT:REF /OPT:ICF)

# Шейдер вшивается в exe как ресурс (res/app.rc) — пересобирать при изменении.
set_property(SOURCE res/app.rc APPEND PROPERTY OBJECT_DEPENDS
    ${CMAKE_SOURCE_DIR}/shaders/glass.hlsl)

# Конфиги рядом с exe
add_custom_command(TARGET TahoeShell POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/config $<TARGET_FILE_DIR:TahoeShell>/config)
