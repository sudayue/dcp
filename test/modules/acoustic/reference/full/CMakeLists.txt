cmake_minimum_required(VERSION 3.21)
project(DcpOriginalAcousticFull LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Threads REQUIRED)
find_package(OpenMP REQUIRED)
find_package(OpenCV REQUIRED)
find_package(Boost REQUIRED COMPONENTS thread filesystem chrono atomic process)
find_path(ORIGINAL_NETCDF_INCLUDE netcdf.h HINTS "${DCP_NETCDF_ROOT}/include" REQUIRED)
find_library(ORIGINAL_NETCDF_LIBRARY netcdf HINTS "${DCP_NETCDF_ROOT}/lib" REQUIRED)
if(NOT EXISTS "${DCP_ORIGINAL_SOURCE}/../Sources.cmake")
    message(FATAL_ERROR "先执行 PrepareReference.py，并传入其 source 目录")
endif()
include("${DCP_ORIGINAL_SOURCE}/../Sources.cmake")

add_library(original_support STATIC ${ORIGINAL_SOURCES})
get_target_property(_support_sources original_support SOURCES)
list(FILTER _support_sources EXCLUDE REGEX "/ScjsExeNew/ScjsExeNew.cpp$")
set_property(TARGET original_support PROPERTY SOURCES ${_support_sources})
target_include_directories(original_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
    "${DCP_ORIGINAL_SOURCE}/1/0_include" "${DCP_ORIGINAL_SOURCE}/1/1_libs/calCommon"
    "${DCP_ORIGINAL_SOURCE}/1/1_libs/commuCommon" "${DCP_ORIGINAL_SOURCE}/1/1_libs/ncCommon"
    "${DCP_ORIGINAL_SOURCE}/1/2_dependencies/nc/Common_NC/Include"
    "${DCP_ORIGINAL_SOURCE}/1/2_dependencies/nc/Common_NC/Include/netcdf-cxx4-4.3.1/cxx4"
    "${DCP_ORIGINAL_SOURCE}/1/1_libs/acousticFields" "${ORIGINAL_FILES}"
    "${ORIGINAL_MODEL}" "${ORIGINAL_MODEL}/include" "${ORIGINAL_MODEL}/src/algorithm"
    "${ORIGINAL_MODEL}/src/module" "${ORIGINAL_MODEL}/src/util"
    "${DCP_GLOBAL_DIR}/1/2_dependencies/models/fastAfModel/eigen"
    "${DCP_GLOBAL_DIR}/1/2_dependencies/models/fastAfModel"
    "${ORIGINAL_NETCDF_INCLUDE}" ${OpenCV_INCLUDE_DIRS})
# 原目标依赖 PCH 提供这些基础包含；显式限定到独立参考目标。
target_precompile_headers(original_support PUBLIC <cstdint> <iostream> <fstream> <cstddef>
    <cstring> <string> <algorithm> <cmath> <atomic> <opencv2/opencv.hpp>
    <boost/property_tree/ptree.hpp> <boost/property_tree/json_parser.hpp> <boost/algorithm/string.hpp>
    <boost/filesystem.hpp> <boost/thread.hpp> "${CMAKE_CURRENT_SOURCE_DIR}/OriginalTrace.h")
target_compile_options(original_support PRIVATE -ffunction-sections -fdata-sections)
target_link_libraries(original_support PUBLIC Threads::Threads OpenMP::OpenMP_CXX
    ${OpenCV_LIBS} ${Boost_LIBRARIES} "${ORIGINAL_NETCDF_LIBRARY}")
list(FILTER ORIGINAL_SOURCES INCLUDE REGEX "/ScjsExeNew/ScjsExeNew.cpp$")
add_executable(original_acoustic_full ${ORIGINAL_SOURCES} TaskAdapter.cpp OriginalTrace.cpp)
target_link_options(original_acoustic_full PRIVATE -Wl,--gc-sections)
target_link_libraries(original_acoustic_full PRIVATE original_support)
add_executable(original_reader_probe ReaderProbe.cpp OriginalTrace.cpp)
target_link_options(original_reader_probe PRIVATE -Wl,--gc-sections)
target_link_libraries(original_reader_probe PRIVATE original_support)
