cmake_minimum_required(VERSION 3.16)
project(industry19 LANGUAGES CXX)
add_executable(sector_bounds19 sector_bounds.cpp)
target_compile_features(sector_bounds19 PRIVATE cxx_std_20)
target_compile_options(sector_bounds19 PRIVATE -Wall -Wextra -Werror)
enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME independent_integer_grid
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/test_integer.py $<TARGET_FILE:sector_bounds19>)
