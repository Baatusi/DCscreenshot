cmake_minimum_required(VERSION 3.20)
project(DCscreenshot VERSION 1.2.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT MSVC)
    message(FATAL_ERROR "DCscreenshot requires MSVC on Windows for zero-dependency /MT builds.")
endif()

# Zero runtime dependencies: statically link MSVC CRT (/MT for Release, /MTd for Debug)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
# S1: Size-oriented Release flags (/O1 + /Gw + /GR- + /GL); hot pixel loops opt into #pragma optimize("t", on)
string(REGEX REPLACE "/O[0-9]" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
add_compile_options(
    $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
    $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:CXX>:/W4>
    $<$<COMPILE_LANGUAGE:CXX>:/permissive->
    $<$<COMPILE_LANGUAGE:CXX>:/GR->
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/O1>
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/Gw>
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/GL>
)

# Force UTF-8 codepage for .rc files so Chinese version strings compile identically on any locale
set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} /c65001")

# --- 0. Native Build-Time LZMS Payload Compressor (S2, zero third-party tools) ---
add_executable(pack_lzms tools/pack_lzms.cpp)
target_link_libraries(pack_lzms PRIVATE cabinet)
target_link_options(pack_lzms PRIVATE
    $<$<CONFIG:Release>:/LTCG>
    $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>
)

# --- 1. Main Portable Application: DCscreenshot.exe ---
add_executable(DCscreenshot WIN32
    src/app/main.cpp
    src/app/config.cpp
    src/app/autostart.cpp
    src/app/hotkey.cpp
    src/app/tray.cpp
    src/app/capture.cpp
    src/app/window_detect.cpp
    src/app/uia_scanner.cpp
    src/app/image_io.cpp
    src/app/overlay.cpp
    src/app/settings_ui.cpp
    src/app/recorder/wgc_source.cpp
    src/app/recorder/mf_encoder.cpp
    src/app/recorder/record_hud.cpp
    src/app/recorder/record_session.cpp
    resources/app.rc
)

target_include_directories(DCscreenshot PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/resources
)

target_link_libraries(DCscreenshot PRIVATE
    user32
    gdi32
    gdiplus
    dwmapi
    shell32
    ole32
    comctl32
    advapi32
    shcore
    mfuuid
    uuid
)

# Disable CMake's auto-generated manifest since we embed our PerMonitorV2 manifest in app.rc
target_link_options(DCscreenshot PRIVATE
    /MANIFEST:NO
    $<$<CONFIG:Release>:/LTCG>
    $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>
)

# Stage portable DCscreenshot.exe to project root and compress payload with LZMS (S2)
set(RELEASE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(STAGED_APP_LZMS "${CMAKE_CURRENT_BINARY_DIR}/staged_DCscreenshot.lzms")
add_custom_command(
    OUTPUT "${STAGED_APP_LZMS}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${RELEASE_ROOT}/screenshot"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:DCscreenshot>" "${RELEASE_ROOT}/DCscreenshot.exe"
    COMMAND "$<TARGET_FILE:pack_lzms>" "$<TARGET_FILE:DCscreenshot>" "${STAGED_APP_LZMS}"
    DEPENDS DCscreenshot pack_lzms
    COMMENT "Staging portable DCscreenshot.exe and compressing LZMS installer payload"
)
add_custom_target(stage_app DEPENDS "${STAGED_APP_LZMS}")

# --- 2. Native Installer & System Uninstaller: DCscreenshotSetup.exe ---
set(PAYLOAD_HEADER "${CMAKE_CURRENT_BINARY_DIR}/payload_path.h")
file(TO_CMAKE_PATH "${STAGED_APP_LZMS}" STAGED_APP_LZMS_FWD)
file(WRITE "${PAYLOAD_HEADER}" "#define APP_PAYLOAD_PATH \"${STAGED_APP_LZMS_FWD}\"\n")

add_executable(DCscreenshotSetup WIN32
    src/installer/installer_main.cpp
    resources/installer.rc
)

add_dependencies(DCscreenshotSetup stage_app)

target_include_directories(DCscreenshotSetup PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/resources
    ${CMAKE_CURRENT_BINARY_DIR}
)

set_source_files_properties(resources/installer.rc PROPERTIES
    OBJECT_DEPENDS "${STAGED_APP_LZMS}"
)

target_link_libraries(DCscreenshotSetup PRIVATE
    user32
    gdi32
    shell32
    ole32
    comctl32
    advapi32
    shcore
    cabinet
    uuid
)

target_link_options(DCscreenshotSetup PRIVATE
    /MANIFEST:NO
    $<$<CONFIG:Release>:/LTCG>
    $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>
)

add_custom_command(TARGET DCscreenshotSetup POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:DCscreenshotSetup>" "${RELEASE_ROOT}/DCscreenshotSetup.exe"
    COMMENT "Copying DCscreenshotSetup.exe to project root"
)
