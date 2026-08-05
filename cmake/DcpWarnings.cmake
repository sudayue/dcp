# DCP 手写 C++ 目标统一告警策略。
# 通过目录级 link_libraries(dcp::warnings) 继承到后续目标；生成 Proto 源单独关闭 Werror。

add_library(dcp_warnings INTERFACE)
add_library(dcp::warnings ALIAS dcp_warnings)

if(MSVC)
    target_compile_options(dcp_warnings INTERFACE /W4)
    if(DCP_WARNINGS_AS_ERRORS)
        target_compile_options(dcp_warnings INTERFACE /WX)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(dcp_warnings INTERFACE -Wall -Wextra -Wpedantic -Wno-aligned-new)
    if(DCP_WARNINGS_AS_ERRORS)
        target_compile_options(dcp_warnings INTERFACE -Werror)
    endif()
endif()
