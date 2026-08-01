# 统一手写 C++ 代码的编译警告；生成 Proto 代码不施加 -Werror。
# 用法: 在各 target 定义后 include 此文件并调用 dcp_apply_warnings(<target>)。

function(dcp_apply_warnings target)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wpedantic
        -Wno-unused-parameter
    )
endfunction()
