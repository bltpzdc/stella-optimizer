cmake_minimum_required(VERSION 3.16)
project(stella2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra)

add_executable(stage2
  src/main.cpp
  src/ir.cpp
  src/sir.cpp
  src/ssa.cpp
  src/sccp.cpp
  src/dce.cpp
  src/cse.cpp
  src/lower_cfg.cpp
)

target_include_directories(stage2 PRIVATE include)