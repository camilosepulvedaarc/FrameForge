cmake_minimum_required(VERSION 3.20)
project(FrameForge CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The C++ runtime is built into the exe, so FrameForge runs on PCs without the Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Shared frame pipeline (capture, repeat detection, in-between frames, drawing).
add_library(ffcore STATIC
    src/capture/window_capture.cpp
    src/detect/duplicate_detector.cpp
    src/interp/frame_history.cpp
    src/interp/fast/fast_interp.cpp
    src/present/presenter.cpp
    src/present/fsr1.cpp
    src/engine.cpp)
target_include_directories(ffcore PUBLIC src PRIVATE third_party/fsr1)
target_compile_definitions(ffcore PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(ffcore PUBLIC /W4 /permissive- /utf-8 /EHsc)
target_link_libraries(ffcore PUBLIC d3d11 dxgi d3dcompiler dwmapi windowsapp d2d1 dwrite)

# Command-line tool, used by the automated tests (tools/*.ps1).
add_executable(frameforge-cli src/main.cpp)
target_link_libraries(frameforge-cli PRIVATE ffcore)

# The app: window with live preview and controls (WebView2 page in ui/).
add_executable(FrameForge WIN32 src/gui_main.cpp src/ui/app_window.cpp src/ui/fullscreen_controls.cpp src/system_check.cpp src/app.rc)
target_include_directories(FrameForge PRIVATE third_party/webview2/include)
target_link_libraries(FrameForge PRIVATE ffcore dcomp
    ${CMAKE_SOURCE_DIR}/third_party/webview2/lib/WebView2LoaderStatic.lib advapi32 version shlwapi)
add_custom_command(TARGET FrameForge POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/ui $<TARGET_FILE_DIR:FrameForge>/ui
    # AMD FSR 1 shader + headers (the source, and the fallback if the compiled shaders below are missing).
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:FrameForge>/shaders
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/src/present/fsr1.hlsl ${CMAKE_SOURCE_DIR}/third_party/fsr1/ffx_a.h
            ${CMAKE_SOURCE_DIR}/third_party/fsr1/ffx_fsr1.h ${CMAKE_SOURCE_DIR}/third_party/fsr1/license.txt
            $<TARGET_FILE_DIR:FrameForge>/shaders)

# FSR 1 / deband shaders compiled at build time (faster start, nothing to compile on Cam's PC).
get_filename_component(SDK_BIN "$ENV{WindowsSdkDir}bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64" ABSOLUTE)
find_program(FXC fxc HINTS "${SDK_BIN}"
    "C:/Program Files (x86)/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
if(FXC)
    set(FSR_HLSL ${CMAKE_SOURCE_DIR}/src/present/fsr1.hlsl)
    foreach(variant "Easu|Easu|" "Rcas|Rcas|" "RcasDenoise|Rcas|/DFSR_RCAS_DENOISE=1" "Deband|Deband|")
        string(REPLACE "|" ";" parts "${variant}")
        list(GET parts 0 name)
        list(GET parts 1 entry)
        list(GET parts 2 define)
        add_custom_command(TARGET FrameForge POST_BUILD
            COMMAND ${FXC} /nologo /T cs_5_0 /E ${entry} /O3 ${define} /I ${CMAKE_SOURCE_DIR}/third_party/fsr1
                    /Fo $<TARGET_FILE_DIR:FrameForge>/shaders/${name}.cso ${FSR_HLSL})
    endforeach()
else()
    message(WARNING "fxc not found: FSR shaders will be compiled when the app starts")
endif()
