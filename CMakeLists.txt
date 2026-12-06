cmake_minimum_required(VERSION 3.16)
project(gomoku_baseline VERSION 0.7.0 LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)
endif()

add_library(gomoku_core src/core/board.c src/core/rules.c src/core/game.c)
target_include_directories(gomoku_core PUBLIC include)

add_library(gomoku_rules src/rules/line_rules.c src/rules/course_rules.c)
target_link_libraries(gomoku_rules PUBLIC gomoku_core)

# The AI depends only on the board and abstract rules, never a concrete ruleset
# or an input/output adapter.
add_library(gomoku_ai src/ai/evaluate.c src/ai/search.c src/ai/position.c
    src/ai/transposition.c src/ai/vcf.c src/ai/vct.c src/ai/nn.c src/ai/nn_weights.c)
target_link_libraries(gomoku_ai PUBLIC gomoku_core)

add_library(gomoku_adapters
    src/adapters/common.c src/adapters/terminal.c src/adapters/text_protocol.c
    src/adapters/course_terminal.c src/adapters/bench.c)
target_link_libraries(gomoku_adapters PUBLIC gomoku_core gomoku_ai)

add_executable(gomoku src/main.c src/platform/clock.c)
target_link_libraries(gomoku PRIVATE gomoku_adapters gomoku_rules)

include(CTest)
if(BUILD_TESTING)
    add_executable(gomoku_threat_tests tests/test_threat_optimizations.c)
    target_include_directories(gomoku_threat_tests PRIVATE src/ai)
    target_link_libraries(gomoku_threat_tests PRIVATE gomoku_ai gomoku_rules)
    add_test(NAME threat_optimizations COMMAND gomoku_threat_tests)
    set_tests_properties(threat_optimizations PROPERTIES TIMEOUT 60)
    add_executable(gomoku_rules_probe tests/rules_probe.c)
    target_link_libraries(gomoku_rules_probe PRIVATE gomoku_rules)
    add_executable(gomoku_course_tests tests/test_course_rules.c)
    target_link_libraries(gomoku_course_tests PRIVATE gomoku_ai gomoku_rules)
    add_test(NAME course_rules COMMAND gomoku_course_tests)
    set_tests_properties(course_rules PROPERTIES TIMEOUT 60)
    add_executable(gomoku_tests tests/test_core.c)
    target_link_libraries(gomoku_tests PRIVATE gomoku_ai gomoku_rules)
    add_test(NAME core_and_ai COMMAND gomoku_tests)
    set_tests_properties(core_and_ai PROPERTIES TIMEOUT 60)
    add_executable(gomoku_search_tests tests/test_search_advanced.c)
    target_include_directories(gomoku_search_tests PRIVATE src/ai)
    target_link_libraries(gomoku_search_tests PRIVATE gomoku_ai gomoku_rules)
    add_test(NAME advanced_search COMMAND gomoku_search_tests)
    set_tests_properties(advanced_search PROPERTIES TIMEOUT 60)
    add_executable(gomoku_ordering_tests tests/test_ordering.c)
    target_link_libraries(gomoku_ordering_tests PRIVATE gomoku_ai gomoku_rules)
    add_test(NAME move_ordering COMMAND gomoku_ordering_tests)
    set_tests_properties(move_ordering PROPERTIES TIMEOUT 60)
    add_executable(gomoku_vct_tests tests/test_vct.c)
    target_include_directories(gomoku_vct_tests PRIVATE src/ai)
    target_link_libraries(gomoku_vct_tests PRIVATE gomoku_ai gomoku_rules)
    add_test(NAME vct_solver COMMAND gomoku_vct_tests)
    set_tests_properties(vct_solver PROPERTIES TIMEOUT 60)
    add_executable(gomoku_vct_probe tests/vct_probe.c src/platform/clock.c)
    target_include_directories(gomoku_vct_probe PRIVATE src/ai)
    target_link_libraries(gomoku_vct_probe PRIVATE gomoku_ai gomoku_rules)
    add_executable(gomoku_nn_tests tests/test_nn.c)
    target_include_directories(gomoku_nn_tests PRIVATE src/ai)
    target_link_libraries(gomoku_nn_tests PRIVATE gomoku_ai)
    add_test(NAME nn_inference COMMAND gomoku_nn_tests)
    set_tests_properties(nn_inference PROPERTIES TIMEOUT 120)
    add_executable(gomoku_nn_probe tests/nn_probe.c)
    target_include_directories(gomoku_nn_probe PRIVATE src/ai)
    target_link_libraries(gomoku_nn_probe PRIVATE gomoku_ai)
    add_executable(gomoku_probe tests/position_probe.c src/platform/clock.c)
    add_executable(gomoku_candidate_probe tests/candidate_probe.c)
    target_include_directories(gomoku_candidate_probe PRIVATE src/ai)
    target_link_libraries(gomoku_candidate_probe PRIVATE gomoku_ai gomoku_rules)
    target_include_directories(gomoku_probe PRIVATE src/ai)
    target_link_libraries(gomoku_probe PRIVATE gomoku_ai gomoku_rules)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME yixin_adapter COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_yixin.py)
        set_tests_properties(yixin_adapter PROPERTIES TIMEOUT 30)
        add_test(NAME rapfi_adapter COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rapfi.py)
        add_test(NAME nn_python COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_nn_python.py)
        add_test(NAME training_data COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_training_data.py)
        add_test(NAME nn_parity COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_nn_parity.py
            $<TARGET_FILE:gomoku_nn_probe> ${CMAKE_CURRENT_SOURCE_DIR}/training/weights/gen1.npz)
        set_tests_properties(rapfi_adapter PROPERTIES TIMEOUT 30)
        add_test(NAME threat_search_equivalence COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_threat_search.py $<TARGET_FILE:gomoku_probe>)
        set_tests_properties(threat_search_equivalence PROPERTIES TIMEOUT 60)
        add_test(NAME course_vcf_proofs COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_course_vcf.py $<TARGET_FILE:gomoku_probe>)
        set_tests_properties(course_vcf_proofs PROPERTIES TIMEOUT 60)
        add_test(NAME yixin_diagnostics COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_diagnostics.py $<TARGET_FILE:gomoku_probe>)
        set_tests_properties(yixin_diagnostics PROPERTIES TIMEOUT 120)
        add_test(NAME course_tools COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_course_tools.py)
        set_tests_properties(course_tools PROPERTIES TIMEOUT 60)
        add_test(NAME course_rule_differential COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_course_rules.py --probe $<TARGET_FILE:gomoku_rules_probe> --random 300 --check-filters)
        set_tests_properties(course_rule_differential PROPERTIES TIMEOUT 60)
        add_test(NAME course_tactics COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/tactics.py
            --probe $<TARGET_FILE:gomoku_probe> --suite ${CMAKE_CURRENT_SOURCE_DIR}/tests/positions/course_tactics.json)
        set_tests_properties(course_tactics PROPERTIES TIMEOUT 60)
        add_test(NAME course_terminal COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_course_terminal.py $<TARGET_FILE:gomoku>)
        set_tests_properties(course_terminal PROPERTIES TIMEOUT 60)
        add_test(NAME arena_and_records COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tools.py)
        set_tests_properties(arena_and_records PROPERTIES TIMEOUT 60)
        add_test(NAME tactical_fixtures
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/tactics.py
                --probe $<TARGET_FILE:gomoku_probe> --suite ${CMAKE_CURRENT_SOURCE_DIR}/tests/positions/suite.json)
        set_tests_properties(tactical_fixtures PROPERTIES TIMEOUT 60)
        add_test(NAME protocol_integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_protocol.py
                    $<TARGET_FILE:gomoku>)
        set_tests_properties(protocol_integration PROPERTIES TIMEOUT 60)
    endif()
endif()
