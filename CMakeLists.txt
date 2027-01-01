cmake_minimum_required(VERSION 3.20)

project(MKOD
    VERSION 1.0.7
    DESCRIPTION "MKOD (Mark Kod) programming language and MarkK 1.0.7 compiler"
    LANGUAGES C CXX
)

# ---------------------------------------------------------------------------
# Global build settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# MKOD 1.0.2: build the compiler itself with the static CRT (/MT) so markk.exe
# does not depend on vcruntime140*.dll / msvcp140*.dll on the user machine.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc /MP)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# ---------------------------------------------------------------------------
# Locate Visual Studio developer environment (for the C++ backend of MarkK)
# ---------------------------------------------------------------------------
find_program(MKOD_VSWHERE vswhere
    HINTS "$ENV{ProgramFiles\(x86\)}/Microsoft Visual Studio/Installer")

set(MKOD_VSDEVCMD "" CACHE FILEPATH "Path to VsDevCmd.bat used by the MarkK backend")
if(NOT MKOD_VSDEVCMD)
    foreach(_root
            "C:/Program Files/Microsoft Visual Studio/18/Community"
            "C:/Program Files/Microsoft Visual Studio/18/Professional"
            "C:/Program Files/Microsoft Visual Studio/18/Enterprise"
            "C:/Program Files/Microsoft Visual Studio/18/BuildTools"
            "C:/Program Files/Microsoft Visual Studio/2022/Community"
            "C:/Program Files/Microsoft Visual Studio/2022/Professional"
            "C:/Program Files/Microsoft Visual Studio/2022/Enterprise"
            "C:/Program Files/Microsoft Visual Studio/2022/BuildTools")
        if(EXISTS "${_root}/Common7/Tools/VsDevCmd.bat")
            set(MKOD_VSDEVCMD "${_root}/Common7/Tools/VsDevCmd.bat")
            break()
        endif()
    endforeach()
endif()
message(STATUS "MKOD backend VsDevCmd: ${MKOD_VSDEVCMD}")

# ---------------------------------------------------------------------------
# Components
# ---------------------------------------------------------------------------
include(CTest)
add_subdirectory(runtime)
add_subdirectory(compiler)
add_subdirectory(dispatcher)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Copy the standard library next to the build output for convenience
# ---------------------------------------------------------------------------
add_custom_target(mkod_std ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/std"
            "${CMAKE_BINARY_DIR}/std"
    COMMENT "Staging MKOD standard library")

install(TARGETS markk RUNTIME DESTINATION bin)
install(TARGETS mkod_shim RUNTIME DESTINATION bin)
install(DIRECTORY std/ DESTINATION std)
install(DIRECTORY runtime/include/ DESTINATION runtime/include)
install(DIRECTORY examples/ DESTINATION examples)
# MKOD 1.0.7: tools/shader ships exactly as it is in the source tree - the HLSL
# translators (dxc, spirv-cross) with their licences, the script that drives
# them and the default shader it translates - so a user can translate a shader
# of their own into a .g3dpack for std.gfx3d.Shader.load without the source tree.
install(DIRECTORY tools/shader/ DESTINATION tools/shader)
install(FILES README.md LICENSE DESTINATION .)
