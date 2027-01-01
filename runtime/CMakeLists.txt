# MKOD runtime support library.
#
# `mkod_runtime` is the header-only part that the generated C++ includes
# (<mkod/runtime.hpp>).  `mkod_rtlib` is the prebuilt static library that
# implements the platform services (files, threads, sockets, HTTP, GUI,
# graphics) behind a flat C ABI; the .mkod standard library declares those
# functions with `extern "C"` blocks.

add_library(mkod_runtime INTERFACE)
target_include_directories(mkod_runtime INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# MKOD 1.0.7: `std.imgui` is Dear ImGui (github.com/ocornut/imgui, MIT) vendored in
# runtime/third_party/imgui: the core library, the Win32 platform backend and the
# renderer backends of the four std.gfx3d backends. Everything is compiled into
# mkod_rtlib.lib and mkod_rt.dll, so a user installs nothing.
set(MKOD_IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
set(MKOD_IMGUI_SOURCES
    ${MKOD_IMGUI_DIR}/imgui.cpp
    ${MKOD_IMGUI_DIR}/imgui_draw.cpp
    ${MKOD_IMGUI_DIR}/imgui_tables.cpp
    ${MKOD_IMGUI_DIR}/imgui_widgets.cpp
    ${MKOD_IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${MKOD_IMGUI_DIR}/backends/imgui_impl_dx11.cpp
    ${MKOD_IMGUI_DIR}/backends/imgui_impl_dx12.cpp
    ${MKOD_IMGUI_DIR}/backends/imgui_impl_vulkan.cpp
    ${MKOD_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)

# MKOD 1.0.7: `std.multiplayer` runs on ENet (github.com/lsalzman/enet, MIT)
# vendored in runtime/third_party/enet: the reliable UDP protocol with its own
# channels, fragmentation and congestion control. The .c files are compiled with
# the C compiler into the same object library, so a program installs nothing.
set(MKOD_ENET_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/enet)
set(MKOD_ENET_SOURCES
    ${MKOD_ENET_DIR}/callbacks.c
    ${MKOD_ENET_DIR}/compress.c
    ${MKOD_ENET_DIR}/host.c
    ${MKOD_ENET_DIR}/list.c
    ${MKOD_ENET_DIR}/packet.c
    ${MKOD_ENET_DIR}/peer.c
    ${MKOD_ENET_DIR}/protocol.c
    ${MKOD_ENET_DIR}/unix.c
    ${MKOD_ENET_DIR}/win32.c
)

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
    src/rt_gfx3d.cpp
    src/rt_imgui.cpp
    src/rt_tray.cpp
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
    # MKOD 1.0.7: std.assets - glTF 2.0 (cgltf, MIT) and PNG/JPEG (stb_image,
    # public domain / MIT) decoding plus the asynchronous load jobs.
    src/rt_assets.cpp
    # MKOD 1.0.7: std.audio - the miniaudio engine (public domain / MIT-0):
    # WAV/FLAC/MP3/OGG decoding, mixing, 3D sound.
    src/rt_audio.cpp
    # MKOD 1.0.7: std.physics - the binding layer over Jolt Physics.
    src/rt_physics.cpp
    # MKOD 1.0.7: std.multiplayer - the binding layer over ENet.
    src/rt_multiplayer.cpp
    ${MKOD_IMGUI_SOURCES}
    ${MKOD_ENET_SOURCES}
)

# MKOD 1.0.7: std.physics runs on Jolt Physics (github.com/jrouwe/JoltPhysics,
# MIT) vendored in runtime/third_party/jolt. The library is compiled as its own
# object library - Jolt is 137 source files and its own CMake project, but the
# only part we need is the Jolt/ folder. Built with the static CRT (/MT) like the
# rest of the runtime so markk can link it into a program.
set(MKOD_JOLT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/jolt)
file(GLOB_RECURSE MKOD_JOLT_SOURCES ${MKOD_JOLT_DIR}/Jolt/*.cpp)
add_library(mkod_jolt OBJECT ${MKOD_JOLT_SOURCES})
target_include_directories(mkod_jolt PRIVATE ${MKOD_JOLT_DIR})
target_compile_definitions(mkod_jolt PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
set_property(TARGET mkod_jolt PROPERTY MSVC_RUNTIME_LIBRARY
    "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC)
    # Jolt trips a few of the warnings MSVC raises at /W3; the library is
    # vendored as-is and we do not patch it.
    target_compile_options(mkod_jolt PRIVATE /W1)
endif()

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
# MKOD 1.0.7: rt_gfx3d.cpp includes the Vulkan headers (third_party/vulkan) - the
# Vulkan and OpenGL entry points themselves are loaded at run time, so no import
# library is needed.
target_include_directories(mkod_rt_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_include_directories(mkod_rt_objects PRIVATE ${MKOD_WEBVIEW2_DIR})
# MKOD 1.0.7: the vendored asset libraries of std.assets - cgltf (MIT) and
# stb_image / stb_image_write (public domain / MIT).
target_include_directories(mkod_rt_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf)
target_include_directories(mkod_rt_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb)
# MKOD 1.0.7: the vendored audio engine of std.audio - miniaudio.
target_include_directories(mkod_rt_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniaudio)
# MKOD 1.0.7: the Dear ImGui headers, and IMGUI_IMPL_VULKAN_NO_PROTOTYPES so the
# Vulkan backend of Dear ImGui resolves its entry points at run time through
# vkGetInstanceProcAddr like std.gfx3d does - no SDK and no import library.
target_include_directories(mkod_rt_objects PRIVATE ${MKOD_IMGUI_DIR})
# MKOD 1.0.7: the Jolt Physics headers for rt_physics.cpp.
target_include_directories(mkod_rt_objects PRIVATE ${MKOD_JOLT_DIR})
# MKOD 1.0.7: the ENet headers for rt_multiplayer.cpp.
target_include_directories(mkod_rt_objects PRIVATE ${MKOD_ENET_DIR}/include)
target_compile_definitions(mkod_rt_objects PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    IMGUI_IMPL_VULKAN_NO_PROTOTYPES)

add_library(mkod_rtlib STATIC $<TARGET_OBJECTS:mkod_rt_objects> $<TARGET_OBJECTS:mkod_jolt>)
target_link_libraries(mkod_rtlib PRIVATE mkod_runtime)
target_link_libraries(mkod_rtlib PRIVATE ${MKOD_RT_SYSTEM_LIBS} ${MKOD_WEBVIEW2_LOADER})

# Own runtime DLL (MKOD 1.0.2, level 1). It is built with the same static CRT
# (/MT), so it has no vcruntime/msvcp dependency. Programs built with
# `--link=dll` import mkod_rt.dll through the import library mkod_rt.lib.
add_library(mkod_rt SHARED $<TARGET_OBJECTS:mkod_rt_objects> $<TARGET_OBJECTS:mkod_jolt>)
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
        cabinet.dll winmm.dll
        # MKOD 1.0.7: Dear ImGui's Win32 backend (the input method manager and the
        # DWM) and its Direct3D 11 backend (D3DCompile for the ImGui shaders).
        # Delay-loaded like the rest, so a hello world still starts with kernel32.
        imm32.dll dwmapi.dll d3dcompiler_47.dll)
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
