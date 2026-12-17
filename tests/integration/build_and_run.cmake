# build_and_run.cmake - end-to-end driver test for the MarkK backend.
#
# Verifies that `markk build` produces a native executable, that a second build
# reuses the incremental cache, and that `markk run` executes the program.
#
# Required arguments:
#   MARKK        path to the markk executable
#   SOURCE       path to a .mkod program
#   WORK         scratch directory (created/cleared by this script)
# Optional:
#   EXPECT_OUTPUT  substring that must appear in the program output
#   EXTRA_STD      value forwarded as --std (usually empty)

if(NOT DEFINED MARKK OR NOT DEFINED SOURCE OR NOT DEFINED WORK)
    message(FATAL_ERROR "MARKK, SOURCE and WORK are required")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

set(exe "${WORK}/program.exe")
set(cache "${WORK}/cache")

execute_process(
    COMMAND "${MARKK}" build "${SOURCE}" -o "${exe}" --cache-dir "${cache}"
    WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE build_rc
    OUTPUT_VARIABLE build_out
    ERROR_VARIABLE build_err)
if(NOT build_rc EQUAL 0)
    message(FATAL_ERROR "build failed (${build_rc}):\n${build_out}\n${build_err}")
endif()
if(NOT EXISTS "${exe}")
    message(FATAL_ERROR "the build did not produce '${exe}'")
endif()

execute_process(
    COMMAND "${MARKK}" build "${SOURCE}" -o "${exe}" --cache-dir "${cache}"
    WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE rebuild_rc
    OUTPUT_VARIABLE rebuild_out
    ERROR_VARIABLE rebuild_err)
if(NOT rebuild_rc EQUAL 0)
    message(FATAL_ERROR "incremental build failed (${rebuild_rc}):\n${rebuild_out}\n${rebuild_err}")
endif()
string(FIND "${rebuild_out}" "up to date" cache_hit)
if(cache_hit EQUAL -1)
    message(FATAL_ERROR "the second build did not reuse the .mkod-cache:\n${rebuild_out}")
endif()

execute_process(
    COMMAND "${MARKK}" run "${SOURCE}" -o "${exe}" --cache-dir "${cache}"
    WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE run_rc
    OUTPUT_VARIABLE run_out
    ERROR_VARIABLE run_err)
if(NOT run_rc EQUAL 0)
    message(FATAL_ERROR "running the program failed (${run_rc}):\n${run_out}\n${run_err}")
endif()

if(DEFINED EXPECT_OUTPUT AND NOT EXPECT_OUTPUT STREQUAL "")
    string(FIND "${run_out}" "${EXPECT_OUTPUT}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "program output does not contain '${EXPECT_OUTPUT}':\n${run_out}")
    endif()
endif()

message(STATUS "end-to-end build, incremental rebuild and run succeeded")