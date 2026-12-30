cmake_minimum_required(VERSION 3.22)
project(index_services LANGUAGES CXX)
include(CTest)
add_subdirectory(daily)
# Configure reproduction/ separately. No research archive or collector is installed.
