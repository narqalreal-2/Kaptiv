cmake_minimum_required(VERSION 3.20)
project(kaptiv VERSION 1.0.7 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(kaptiv WIN32
    src/version.hpp
    src/common.hpp
    src/settings.hpp
    src/settings.cpp
    src/screenshot.hpp
    src/screenshot.cpp
    src/pip_shaders.hpp
    src/webcam_pipeline.hpp
    src/webcam_pipeline.cpp
    src/video_pipeline.hpp
    src/video_pipeline.cpp
    src/audio_pipeline.hpp
    src/audio_pipeline.cpp
    src/recorder.hpp
    src/recorder.cpp
    src/updater.hpp
    src/updater.cpp
    src/main.cpp
    kaptiv.rc
    app.manifest
)

target_compile_definitions(kaptiv PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A000008
)

target_compile_options(kaptiv PRIVATE
    /W4
    /EHsc
    /utf-8
    /permissive
    $<$<CONFIG:Release>:/O2 /GL /Gy>
)

target_link_options(kaptiv PRIVATE
    $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
)

target_link_libraries(kaptiv PRIVATE
    windowsapp
    d3d11
    dxgi
    mfplat
    mfreadwrite
    mfuuid
    mf
    ole32
    uuid
    avrt
    comctl32
    shell32
    dwmapi
    uxtheme
    gdiplus
    winhttp
    gdi32
    user32
)
