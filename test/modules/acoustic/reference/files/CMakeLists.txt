cmake_minimum_required(VERSION 3.16)
project(dcp_scjs_reference_files LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT GLOBAL_DIR)
    message(FATAL_ERROR "必须通过 GLOBAL_DIR 指定只读原参考目录")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_path(REFERENCE_JSON_INCLUDE nlohmann/json.hpp)
find_path(REFERENCE_BOOST_INCLUDE boost/property_tree/json_parser.hpp)
if(NOT REFERENCE_JSON_INCLUDE OR NOT REFERENCE_BOOST_INCLUDE)
    message(FATAL_ERROR "需要已有 nlohmann/json 和 Boost 头；可显式指定对应 include 路径")
endif()
execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ExtractJsonPro.py
    --global-dir ${GLOBAL_DIR} --output ${CMAKE_CURRENT_BINARY_DIR}/OriginalJsonPro.cpp
    RESULT_VARIABLE extraction_result)
if(NOT extraction_result EQUAL 0)
    message(FATAL_ERROR "原 JsonPro 函数提取或来源校验失败")
endif()
add_library(scjs_original_files OBJECT
    ${CMAKE_CURRENT_BINARY_DIR}/OriginalJsonPro.cpp ${GLOBAL_DIR}/1/3_basicService/1_acoustic/ScjsResIO.cpp)
target_include_directories(scjs_original_files PRIVATE
    ${GLOBAL_DIR}/1/3_basicService/1_acoustic ${GLOBAL_DIR}/1/0_include ${REFERENCE_BOOST_INCLUDE})
# 原源码保持取证原貌；手写消费者自身执行完整告警门禁。
add_executable(scjs_reference_files ScjsReferenceFiles.cpp $<TARGET_OBJECTS:scjs_original_files>)
target_include_directories(scjs_reference_files PRIVATE
    ${GLOBAL_DIR}/1/3_basicService/1_acoustic ${GLOBAL_DIR}/1/0_include
    ${REFERENCE_JSON_INCLUDE} ${REFERENCE_BOOST_INCLUDE})
target_compile_options(scjs_reference_files PRIVATE -Wall -Wextra -Werror)
