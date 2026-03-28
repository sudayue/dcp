# 插件源码统一放在 src/plugins 下管理，构建产物仍输出到 build/<mode>/plugins/
# 目录，避免影响现有运行时加载路径和打包脚本。

add_subdirectory(bellhop)
