# Unit tests for the MarkK front-end (lexer, parser, semantics, codegen).

add_executable(mkod_tests
    test_main.cpp
    test_lexer.cpp
    test_parser.cpp
    test_sema.cpp
    test_codegen.cpp
)

target_link_libraries(mkod_tests PRIVATE mkod_compiler)

add_test(NAME mkod_unit COMMAND mkod_tests)

# Integration tests: drive the real markk driver over fixture files.
add_test(NAME mkod_cli_check_hello
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)

add_test(NAME mkod_cli_check_program
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/program.mkod)

add_test(NAME mkod_cli_check_type_error
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/type_error.mkod)
set_tests_properties(mkod_cli_check_type_error PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_tokens_hello
    COMMAND $<TARGET_FILE:markk> tokens -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)

add_test(NAME mkod_cli_ast_hello
    COMMAND $<TARGET_FILE:markk> ast -q ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)

add_test(NAME mkod_cli_emit_cpp
    COMMAND $<TARGET_FILE:markk> emit-cpp ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod
            --cache-dir ${CMAKE_BINARY_DIR}/emit-cpp)
set_tests_properties(mkod_cli_emit_cpp PROPERTIES
    PASS_REGULAR_EXPRESSION "hello\\.gen\\.cpp")

add_test(NAME mkod_cli_missing_module
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/missing_module.mkod)
set_tests_properties(mkod_cli_missing_module PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_bad_syntax_fails
    COMMAND $<TARGET_FILE:markk> check -q ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bad_syntax.mkod)
set_tests_properties(mkod_cli_bad_syntax_fails PROPERTIES WILL_FAIL TRUE)

# Driver contract: help/version succeed, misuse fails with a non-zero status.
add_test(NAME mkod_cli_help
    COMMAND $<TARGET_FILE:markk> --help)

add_test(NAME mkod_cli_version
    COMMAND $<TARGET_FILE:markk> --version)

add_test(NAME mkod_cli_no_args
    COMMAND $<TARGET_FILE:markk>)
set_tests_properties(mkod_cli_no_args PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_unknown_command
    COMMAND $<TARGET_FILE:markk> frobnicate ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)
set_tests_properties(mkod_cli_unknown_command PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_missing_file
    COMMAND $<TARGET_FILE:markk> check ${CMAKE_CURRENT_SOURCE_DIR}/integration/does_not_exist.mkod)
set_tests_properties(mkod_cli_missing_file PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_unimplemented_fmt
    COMMAND $<TARGET_FILE:markk> fmt ${CMAKE_CURRENT_SOURCE_DIR}/integration/hello.mkod)
set_tests_properties(mkod_cli_unimplemented_fmt PROPERTIES WILL_FAIL TRUE)

add_test(NAME mkod_cli_clean
    COMMAND $<TARGET_FILE:markk> clean --cache-dir ${CMAKE_BINARY_DIR}/clean-test-cache -q)

# ---------------------------------------------------------------------------
# End-to-end: emit C++, compile with MSVC and run the result. Only registered
# when the Visual Studio developer environment was found at configure time.
# ---------------------------------------------------------------------------
if(MKOD_VSDEVCMD)
    function(mkod_add_e2e_test name source expected)
        add_test(NAME ${name}
            COMMAND ${CMAKE_COMMAND}
                -DMARKK=$<TARGET_FILE:markk>
                -DSOURCE=${source}
                -DWORK=${CMAKE_BINARY_DIR}/e2e/${name}
                -DEXPECT_OUTPUT=${expected}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/build_and_run.cmake)
        set_tests_properties(${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "end-to-end build")
    endfunction()

    mkod_add_e2e_test(mkod_e2e_hello
        ${CMAKE_SOURCE_DIR}/examples/hello.mkod "Hello, MKOD!")
    mkod_add_e2e_test(mkod_e2e_fibonacci
        ${CMAKE_SOURCE_DIR}/examples/fibonacci.mkod "55")
    mkod_add_e2e_test(mkod_e2e_program
        ${CMAKE_CURRENT_SOURCE_DIR}/integration/program.mkod "sum=10")
    mkod_add_e2e_test(mkod_e2e_math
        ${CMAKE_CURRENT_SOURCE_DIR}/integration/math_demo.mkod "pi=3.141593")
else()
    message(STATUS "MKOD: VsDevCmd not found; skipping end-to-end build tests")
endif()
