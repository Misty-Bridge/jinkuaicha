cmake_minimum_required(VERSION 3.22)
project(jinkuaicha_workspace LANGUAGES CXX)
include(CTest)

# The root build produces the read-only HTTP profile unless explicitly changed.
# The backend subproject remains independently buildable, including its QA suite.
set(JKC_SERVER_PROFILE "market" CACHE STRING "HTTP profile: market, identity or full")
add_subdirectory(backend)
if(TARGET jkc_server)
  add_executable(jkc_probe ops/cpp/probe.cpp)
  target_compile_features(jkc_probe PRIVATE cxx_std_20)
  set_target_properties(jkc_probe PROPERTIES CXX_EXTENSIONS OFF)
  target_compile_options(jkc_probe PRIVATE -Wall -Wextra -Wpedantic)
  target_link_libraries(jkc_probe PRIVATE jkc_core)
  if(BUILD_TESTING)
    find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
      add_test(NAME probe_loopback COMMAND "${Python3_EXECUTABLE}" -I -B
        "${CMAKE_CURRENT_SOURCE_DIR}/ops/cpp/test-probe.py" "$<TARGET_FILE:jkc_probe>")
      set_tests_properties(probe_loopback PROPERTIES TIMEOUT 40)
      if(JKC_TEST_PRIVATE_SERVICES)
        add_test(NAME probe_services COMMAND "${Python3_EXECUTABLE}" -I -B
          "${CMAKE_CURRENT_SOURCE_DIR}/ops/cpp/test-probe.py" "$<TARGET_FILE:jkc_probe>"
          "$<TARGET_FILE:jkc_server>" "${JKC_SERVER_PROFILE}" "$<TARGET_EXISTS:jkc_identity>")
        set_tests_properties(probe_services PROPERTIES RUN_SERIAL TRUE TIMEOUT 100)
      endif()
    endif()
  endif()
endif()
