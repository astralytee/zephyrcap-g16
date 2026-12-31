cmake_minimum_required(VERSION 3.21)
project(ZephyrCap VERSION 1.1.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Statically link CRT (/MT) so ZephyrCap.exe is a single portable binary with zero VC++ redist dependency
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(zephyrcap_core STATIC
    src/core/Config.cpp
    src/core/HotkeyParser.cpp
    src/core/Logger.cpp
    src/core/FramePacer.cpp
    src/core/CoreOptimizer.cpp
    src/core/BitstreamParser.cpp
    src/core/ReplayBuffer.cpp
    src/core/Mp4TrackAppender.cpp
)

target_include_directories(zephyrcap_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(zephyrcap_core PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    target_compile_options(zephyrcap_core PRIVATE /W4 /permissive- /utf-8 $<$<CONFIG:Release>:/O2 /GL>)
endif()

add_executable(ZephyrCap WIN32
    src/main.cpp
    src/capture/D3D11Context.cpp
    src/capture/DesktopDuplicator.cpp
    src/capture/VideoScaler.cpp
    src/capture/AudioCapture.cpp
    src/encode/VideoEncoder.cpp
    src/encode/AacEncoder.cpp
    src/encode/Mp4Muxer.cpp
    src/app/IpcServer.cpp
    src/app/RecorderEngine.cpp
    src/app/TrayApp.cpp
)

target_link_libraries(ZephyrCap PRIVATE
    zephyrcap_core
    d3d11.lib
    dxgi.lib
    mfplat.lib
    mfuuid.lib
    mfreadwrite.lib
    mf.lib
    wmcodecdspuuid.lib
    ole32.lib
    avrt.lib
    shell32.lib
    user32.lib
    gdi32.lib
    shlwapi.lib
    winmm.lib
    advapi32.lib
)

if(MSVC)
    target_compile_options(ZephyrCap PRIVATE /W4 /permissive- /utf-8 $<$<CONFIG:Release>:/O2 /GL>)
    target_link_options(ZephyrCap PRIVATE $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>)
endif()

enable_testing()
add_executable(zephyrcap_tests tests/test_core.cpp)
target_link_libraries(zephyrcap_tests PRIVATE zephyrcap_core)
if(MSVC)
    target_compile_options(zephyrcap_tests PRIVATE /W4 /permissive- /utf-8)
endif()
add_test(NAME zephyrcap_core_tests COMMAND zephyrcap_tests)
