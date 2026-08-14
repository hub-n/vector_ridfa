cmake_minimum_required(VERSION 3.14)
project(thompson_nfa CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(thompson_nfa src/main.cpp)
target_include_directories(thompson_nfa PRIVATE src)
# Vendored google/highway headers (static dispatch — header-only, no libhwy)
target_include_directories(thompson_nfa SYSTEM PRIVATE third_party/highway)

# Default config file lives next to the binary; copy it at configure time
configure_file(${CMAKE_SOURCE_DIR}/config.ini ${CMAKE_BINARY_DIR}/config.ini COPYONLY)
