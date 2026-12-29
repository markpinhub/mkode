# MKOD runtime support library.
#
# `mkod_runtime` is the header-only part that the generated C++ includes
# (<mkod/runtime.hpp>).  `mkod_rtlib` is the prebuilt static library that
# implements the platform services (files, threads, sockets, HTTP, GUI,
# graphics) behind a flat C ABI; the .mkod standard library declares those
# functions with `extern "C"` blocks.

add_library(mkod_runtime INTERFACE)
target_include_directories(mkod_runtime INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

set(MKOD_RT_SOURCES
    src/rt_core.cpp
    src/rt_time.cpp
    src/rt_fs.cpp
    src/rt_sys.cpp
    src/rt_thread.cpp
    src/rt_net.cpp
    src/rt_http.cpp
    src/rt_websocket.cpp
    src/rt_json.cpp
    src/rt_gui.cpp
    src/rt_graphics.cpp
    src/rt_browser.cpp
    src/rt_webview.cpp
    src/rt_compress.cpp
    src/rt_deflate.cpp
    src/rt_zip.cpp
    src/rt_regex.cpp
    src/rt_media.cpp
    src/rt_process.cpp
    src/rt_native.cpp
    src/rt_input.cpp
    src/rt_p2.cpp
    src/rt_devices.cpp
    src/rt_math.cpp
    src/rt_file.cpp
)

set(MKOD_RT_SYSTEM_LIBS
    user32 gdi32 ws2_32 winhttp bcrypt advapi32 shell32 ole32 oleaut32
    comctl32 comdlg32 shlwapi psapi opengl32 d3d11 d3d12 dxgi windowscodecs uuid
    Cabinet winmm version)

# MKOD 1.0.6: `std.webview` hosts a real WebView2 window. The SDK header and the
# static loader are vendored in runtime/third_party/webview2, so the runtime (and
# every program built on it) needs no WebView2Loader.dll next to the executable.
set(MKOD_WEBVIEW2_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2)
set(MKOD_WEBVIEW2_LOADER ${MKOD_WEBVIEW2_DIR}/WebView2LoaderStatic.lib)

# MKOD 1.0.6: the static library and the runtime DLL compile the runtime sources
# once (one object library) and are built together - the compiler and the test
# suite depend on both, so mkod_rt.dll can never lag behind mkod_rtlib.lib in a
# build tree. The native backend imports runtime helpers from mkod_rt.dll, so a
# stale DLL next to the compiler used to make a fresh build run an old runtime.
add_library(mkod_rt_objects OBJECT ${MKOD_RT_SOURCES})
target_link_libraries(mkod_rt_objects PRIVATE mkod_runtime)
# MarkK links programs against the static CRT (/MT), so the runtime library must
# use the same runtime flavour or the linker rejects the mismatch (LNK2038).
set_property(TARGET mkod_rt_objects PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(mkod_rt_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(mkod_rt_objects PRIVATE ${MKOD_WEBVIEW2_DIR})
target_compile_definitions(mkod_rt_objects PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)

add_library(mkod_rtlib STATIC $<TARGET_OBJECTS:mkod_rt_objects>)
target_link_libraries(mkod_rtlib PRIVATE mkod_runtime)
target_link_libraries(mkod_rtlib PRIVATE ${MKOD_RT_SYSTEM_LIBS} ${MKOD_WEBVIEW2_LOADER})

# Own runtime DLL (MKOD 1.0.2, level 1). It is built with the same static CRT
# (/MT), so it has no vcruntime/msvcp dependency. Programs built with
# `--link=dll` import mkod_rt.dll through the import library mkod_rt.lib.
add_library(mkod_rt SHARED $<TARGET_OBJECTS:mkod_rt_objects>)
target_link_libraries(mkod_rt PRIVATE mkod_runtime)
set_property(TARGET mkod_rt PROPERTY WINDOWS_EXPORT_ALL_SYMBOLS ON)
target_link_libraries(mkod_rt PRIVATE ${MKOD_RT_SYSTEM_LIBS} ${MKOD_WEBVIEW2_LOADER})
if(MSVC)
    # Delay-load the heavy optional subsystems so a native hello world only
    # needs kernel32 at process start (mkod_rt.dll startup stays < 5 ms).
    set(MKOD_RT_DELAY_DLLS
        user32.dll gdi32.dll ws2_32.dll winhttp.dll bcrypt.dll advapi32.dll
        shell32.dll ole32.dll oleaut32.dll comctl32.dll comdlg32.dll shlwapi.dll
        psapi.dll opengl32.dll d3d11.dll d3d12.dll dxgi.dll windowscodecs.dll
        cabinet.dll winmm.dll)
    set(_delay_options "")
    foreach(_dll IN LISTS MKOD_RT_DELAY_DLLS)
        list(APPEND _delay_options "/DELAYLOAD:${_dll}")
    endforeach()
    target_link_options(mkod_rt PRIVATE ${_delay_options})
    target_link_libraries(mkod_rt PRIVATE delayimp)
endif()

# Keep a copy next to the staged standard library so that a build tree and an
# installed tree both let the driver find the runtime library.
add_custom_command(TARGET mkod_rtlib POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/runtime/lib
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:mkod_rtlib> ${CMAKE_BINARY_DIR}/runtime/lib/
    # MKOD 1.0.6: the WebView2 loader is a separate static library; `markk`
    # links it next to mkod_rtlib.lib so a program that uses `std.webview`
    # resolves the engine loader without any DLL.
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${MKOD_WEBVIEW2_LOADER} ${CMAKE_BINARY_DIR}/runtime/lib/
    COMMENT "Staging MKOD runtime library")

add_custom_target(mkod_runtime_headers ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
            "${CMAKE_BINARY_DIR}/runtime/include"
    COMMENT "Staging MKOD runtime headers")

install(TARGETS mkod_rtlib ARCHIVE DESTINATION runtime/lib)
install(FILES ${MKOD_WEBVIEW2_LOADER} DESTINATION runtime/lib)
install(TARGETS mkod_rt RUNTIME DESTINATION . ARCHIVE DESTINATION runtime/lib)
# Keep the import library next to the static one in the build tree.
add_custom_command(TARGET mkod_rt POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/runtime/lib
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_LINKER_FILE:mkod_rt> ${CMAKE_BINARY_DIR}/runtime/lib/
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:mkod_rt> ${CMAKE_BINARY_DIR}/runtime/
    COMMENT "Staging MKOD runtime DLL and import library")
