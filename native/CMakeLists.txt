cmake_minimum_required(VERSION 3.20)
project(wintrack_cpp VERSION 3.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

# ---------------------------------------------------------------------------
# Portable core: database, export, PWA detection logic, manifest icons,
# friendly names, tracker (session/limit/soft-lock decisions), monitor loop.
# No Win32 calls, so it builds and tests on any platform.
# ---------------------------------------------------------------------------
add_library(wintrack_core STATIC
    src/database.cpp
    src/export.cpp
    src/browser_pwa.cpp
    src/manifest_icons.cpp
    src/friendly_name.cpp
    src/tracker.cpp
    src/monitor_loop.cpp
    src/commands.cpp
    src/ipc.cpp
    src/soft_lock.cpp
)
target_include_directories(wintrack_core PUBLIC src)
target_link_libraries(wintrack_core PUBLIC unofficial::sqlite3::sqlite3 nlohmann_json::nlohmann_json)

find_package(Threads REQUIRED)
target_link_libraries(wintrack_core PUBLIC Threads::Threads)
if(MSVC)
    target_compile_options(wintrack_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(wintrack_core PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Windows-only: icon extraction (GDI + WIC), foreground detection, hooks.
# ---------------------------------------------------------------------------
if(WIN32)
    add_library(wintrack_win STATIC
        src/win/win_icons.cpp
        src/win/foreground.cpp
        src/win/win_hooks.cpp
    )
    target_include_directories(wintrack_win PUBLIC src src/win)
    target_link_libraries(wintrack_win PUBLIC wintrack_core
        user32 gdi32 shell32 ole32 oleaut32 windowscodecs version uuid)
    if(MSVC)
        target_compile_options(wintrack_win PRIVATE /W4 /utf-8)
        target_compile_definitions(wintrack_win PRIVATE UNICODE _UNICODE NOMINMAX)
    endif()
endif()

if(WIN32)
    add_executable(win_probe tools/win_probe.cpp)
    target_link_libraries(win_probe PRIVATE wintrack_win)

    # -----------------------------------------------------------------------
    # WinTrack.exe (WebView2 host). The output name MUST stay "WinTrack.exe":
    # the tracker ignores its own process by that file name.
    #
    # WebView2 SDK, either:
    #   -DWEBVIEW2_SDK_DIR=<path to the extracted Microsoft.Web.WebView2 NuGet package>
    #   or vcpkg:  vcpkg install webview2   (provides unofficial::webview2::webview2)
    # Optional: -DWINTRACK_DIST_DIR=<built UI folder> copies it next to the exe as "dist".
    # -----------------------------------------------------------------------
    set(WEBVIEW2_SDK_DIR "" CACHE PATH "Extracted Microsoft.Web.WebView2 NuGet package")
    set(WINTRACK_ICON "" CACHE FILEPATH "Application icon (.ico) embedded in WinTrack.exe and used by the tray")
    set(WINTRACK_DIST_DIR "" CACHE PATH "Built React UI (output of `npm run build`)")

    set(WV2_FOUND FALSE)
    if(WEBVIEW2_SDK_DIR)
        if(CMAKE_SIZEOF_VOID_P EQUAL 8)
            if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
                set(WV2_ARCH arm64)
            else()
                set(WV2_ARCH x64)
            endif()
        else()
            set(WV2_ARCH x86)
        endif()
        set(WV2_INCLUDE "${WEBVIEW2_SDK_DIR}/build/native/include")
        set(WV2_IMPLIB  "${WEBVIEW2_SDK_DIR}/build/native/${WV2_ARCH}/WebView2Loader.dll.lib")
        set(WV2_DLL     "${WEBVIEW2_SDK_DIR}/build/native/${WV2_ARCH}/WebView2Loader.dll")
        if(EXISTS "${WV2_INCLUDE}/WebView2.h" AND EXISTS "${WV2_IMPLIB}")
            set(WV2_FOUND TRUE)
        else()
            message(WARNING "WEBVIEW2_SDK_DIR is set but WebView2.h / WebView2Loader.dll.lib were not found under it")
        endif()
    else()
        find_package(unofficial-webview2 CONFIG QUIET)
        if(unofficial-webview2_FOUND)
            set(WV2_FOUND TRUE)
        endif()
    endif()

    if(WV2_FOUND)
        # Icon + version info resources (generated from src/win/app.rc.in).
        enable_language(RC)
        set(WINTRACK_VERSION "${PROJECT_VERSION}")
        string(REPLACE "." "," WINTRACK_VER_COMMA "${PROJECT_VERSION}.0")
        set(WINTRACK_ICON_LINE "")
        if(WINTRACK_ICON AND EXISTS "${WINTRACK_ICON}")
            file(TO_CMAKE_PATH "${WINTRACK_ICON}" WINTRACK_ICON_PATH)
            set(WINTRACK_ICON_LINE "1 ICON \"${WINTRACK_ICON_PATH}\"")
        else()
            message(STATUS "WINTRACK_ICON not set (or file not found): WinTrack.exe will use the generic Windows icon")
        endif()
        configure_file(src/win/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app.rc" @ONLY)

        add_executable(WinTrack WIN32
            src/win/main.cpp
            src/win/host_window.cpp
            src/win/shell_services.cpp
            src/win/shell_window.cpp
            "${CMAKE_CURRENT_BINARY_DIR}/app.rc"
        )
        set_target_properties(WinTrack PROPERTIES OUTPUT_NAME "WinTrack")
        target_include_directories(WinTrack PRIVATE src src/win)
        target_link_libraries(WinTrack PRIVATE wintrack_win ole32 shell32 user32 advapi32)
        if(WEBVIEW2_SDK_DIR)
            target_include_directories(WinTrack PRIVATE "${WV2_INCLUDE}")
            target_link_libraries(WinTrack PRIVATE "${WV2_IMPLIB}")
            add_custom_command(TARGET WinTrack POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WV2_DLL}" "$<TARGET_FILE_DIR:WinTrack>")
        else()
            target_link_libraries(WinTrack PRIVATE unofficial::webview2::webview2)
        endif()
        if(MSVC)
            target_compile_options(WinTrack PRIVATE /W4 /utf-8)
            target_compile_definitions(WinTrack PRIVATE UNICODE _UNICODE NOMINMAX)
        endif()
        if(WINTRACK_DIST_DIR)
            add_custom_command(TARGET WinTrack POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory "${WINTRACK_DIST_DIR}" "$<TARGET_FILE_DIR:WinTrack>/dist")
        endif()
    else()
        message(STATUS "WebView2 SDK not found: WinTrack.exe will not be built "
                       "(pass -DWEBVIEW2_SDK_DIR=... or install vcpkg 'webview2'). win_probe and tests still build.")
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
add_executable(db_harness tests/db_harness.cpp)
target_link_libraries(db_harness PRIVATE wintrack_core)

add_executable(phase2_tests tests/phase2_tests.cpp)
target_link_libraries(phase2_tests PRIVATE wintrack_core)

add_executable(phase3_tests tests/phase3_tests.cpp)
target_link_libraries(phase3_tests PRIVATE wintrack_core)

add_executable(phase4_tests tests/phase4_tests.cpp)
target_link_libraries(phase4_tests PRIVATE wintrack_core)

enable_testing()
add_test(NAME db_harness COMMAND db_harness)
add_test(NAME phase2_tests COMMAND phase2_tests)
add_test(NAME phase3_tests COMMAND phase3_tests)
add_test(NAME phase4_tests COMMAND phase4_tests)
