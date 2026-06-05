# Demo Model 插件：DemoModel 算法库 + GenericDylibPlugin 包装器
#
# 由 dcp_configure_plugin() 自动处理：
#   - 从 model_info.json 解析 plugin_id / algorithms / version 等
#   - 生成 plugin.yaml（含 calc_function_name）
#   - 编译算法库（src/demo_algo.cpp → demo_model_core）
#   - 编译 IPlugin 包装器（GenericDylibPlugin → dcp_demo_model_plugin.so）
#   - 设置 RPATH、输出目录、复制 model_info.json 到构建树

include("${PROJECT_SOURCE_DIR}/cmake/dcp_plugin_helpers.cmake")
dcp_configure_plugin(ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
