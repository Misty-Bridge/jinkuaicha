cmake_minimum_required(VERSION 3.16)
project(selective_direction_audit LANGUAGES CXX)
include(CTest)

add_executable(audit_c audit_c.cpp decisions.cpp)
add_executable(audit_d audit_d.cpp settlement.cpp)
add_executable(unit21 unit21.cpp)
foreach(t audit_c audit_d unit21)
    target_compile_features(${t} PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${t} PRIVATE -Wall -Wextra -Werror -fno-fast-math -ffp-contract=off)
    elseif(MSVC)
        target_compile_options(${t} PRIVATE /fp:strict /utf-8)
    endif()
endforeach()

option(VERIFY_STATISTICS "Also test statistical reports with installed NumPy, SciPy and pandas" OFF)
if(BUILD_TESTING)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_test(NAME residual_clock_and_ties COMMAND unit21)
    add_test(NAME negative_event_cases COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/challenge_d.py" $<TARGET_FILE:audit_d>)
    add_test(NAME settlement_panel COMMAND "${Python3_EXECUTABLE}" -B
             "${CMAKE_CURRENT_SOURCE_DIR}/demo.py" $<TARGET_FILE:audit_c> $<TARGET_FILE:audit_d>)
    if(VERIFY_STATISTICS)
        add_test(NAME resampling_checks COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/test_inference21.py")
        add_test(NAME full_statistics COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/demo.py" $<TARGET_FILE:audit_c> $<TARGET_FILE:audit_d> --statistics)
        set_tests_properties(resampling_checks full_statistics PROPERTIES
             ENVIRONMENT "OMP_NUM_THREADS=1;OPENBLAS_NUM_THREADS=1;NUMEXPR_NUM_THREADS=1")
    endif()
endif()
