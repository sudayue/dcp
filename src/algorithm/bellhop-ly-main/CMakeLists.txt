cmake_minimum_required(VERSION 3.21)
# NOTE: This standalone CMakeLists is not used by the dcp build.
# dcp uses its own CMake logic under dcp/src/algorithm to build a
# shared library from these sources. The compiler settings below are
# kept only for the original upstream project and should be ignored
# in the integrated build.
SET(CMAKE_C_COMPILER C:/mingw64/bin/gcc.exe)
SET(CMAKE_CXX_COMPILER C:/mingw64/bin/g++.exe)
project(bellhopLY)
# debug
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g")
include_directories(${PROJECT_SOURCE_DIR}/eigen)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3")
file(GLOB srcs 
    ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp 
    ${CMAKE_CURRENT_SOURCE_DIR}/src/algorithm/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/module/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/util/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/module/*.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/for_test/*.cpp
    )

include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/eigen
    ${CMAKE_CURRENT_SOURCE_DIR}/src/algorithm
    ${CMAKE_CURRENT_SOURCE_DIR}/src/module
    ${CMAKE_CURRENT_SOURCE_DIR}/src/util
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/for_test
    ${CMAKE_CURRENT_SOURCE_DIR}
    )
    


add_executable(${PROJECT_NAME} ${srcs})
add_library(${PROJECT_NAME}_static STATIC ${srcs})
add_library(${PROJECT_NAME}_shared SHARED ${srcs})

set_target_properties(${PROJECT_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
)

set_target_properties(${PROJECT_NAME}_static PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
)

set_target_properties(${PROJECT_NAME}_shared PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
    #ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out
)
target_link_libraries(${PROJECT_NAME} PUBLIC -static-libstdc++ -static-libgcc)