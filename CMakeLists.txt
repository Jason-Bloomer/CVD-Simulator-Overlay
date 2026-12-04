# Native Windows build (Visual Studio 2019+ or MinGW):
#   cmake -B build -A x64
#   cmake --build build --config Release
cmake_minimum_required(VERSION 3.16)
project(CVDSimOverlay CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(CVDSimOverlay WIN32
    src/main.cpp src/capture.cpp src/renderer.cpp src/simulation.cpp
    src/textlabel.cpp src/settings.cpp src/screenshot.cpp src/log.cpp
    res/app.rc)

# res/ on the include path lets the resource compiler find app.ico, the manifest
# and ../src/shaders.hlsl.
target_include_directories(CVDSimOverlay PRIVATE src res)
target_compile_definitions(CVDSimOverlay PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(CVDSimOverlay PRIVATE
    d3d11 dxgi dcomp ole32 shell32 user32 gdi32 windowscodecs uuid)

if(MSVC)
    # Static CRT -> no Visual C++ Redistributable needed.
    set_property(TARGET CVDSimOverlay PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    target_compile_options(CVDSimOverlay PRIVATE /W4 /utf-8 /permissive-)
    # The .manifest is embedded via app.rc
    target_link_options(CVDSimOverlay PRIVATE /MANIFEST:NO)
else()
    target_link_options(CVDSimOverlay PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()
