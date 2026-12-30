cmake_minimum_required(VERSION 3.22)
set(CMAKE_CXX_EXTENSIONS OFF)
project(matching22 LANGUAGES CXX)

find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_library(matching22 INTERFACE)
target_compile_features(matching22 INTERFACE cxx_std_20)
target_include_directories(matching22 INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(matching22 INTERFACE OpenSSL::Crypto)
add_executable(diagnose22 diagnose.cpp)
target_link_libraries(diagnose22 PRIVATE matching22)

include(CTest)
if(BUILD_TESTING)
    add_executable(exhaustive22 tests/exhaustive.cpp)
    target_link_libraries(exhaustive22 PRIVATE matching22)
    add_test(NAME exhaustive COMMAND exhaustive22)
    find_package(Python3 3.10 COMPONENTS Interpreter REQUIRED)
    add_test(NAME decision_controls COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/claims.py")
    add_test(NAME synthetic COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/synthetic.py" "$<TARGET_FILE:diagnose22>")
    option(CHECK_ASSIGNMENT "Verify synthetic cases with SciPy" OFF)
    if(CHECK_ASSIGNMENT)
        add_test(NAME assignment COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/synthetic.py" "$<TARGET_FILE:diagnose22>" --assignment)
    endif()
endif()
