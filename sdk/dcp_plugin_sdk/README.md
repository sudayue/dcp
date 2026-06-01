# DCP Plugin SDK

仅需 3 个头文件即可编写 DCP 插件，零外部链接依赖。

## 头文件

| 文件 | 说明 |
|------|------|
| `plugin/IPlugin.h` | 抽象接口：`IPlugin`、`ExecutionContext`、`ExecutionResult` |
| `plugin/PluginManifest.h` | 纯数据 struct：插件元信息 |
| `plugin/PluginConstants.h` | 错误码常量：`kPluginErrorOk`、`kPluginErrorAlgorithmInput` 等 |

## 最小插件 CMakeLists.txt

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_plugin CXX)

# 方式 1：拿到 SDK 头文件，放本地 include/ 目录
add_library(dcp::plugin_sdk ALIAS dcp_plugin_sdk)
add_library(dcp_plugin_sdk INTERFACE)
target_include_directories(dcp_plugin_sdk INTERFACE include)
target_compile_features(dcp_plugin_sdk INTERFACE cxx_std_17)

# 方式 2：find_package（DCP 安装后）
# find_package(dcp_plugin_sdk REQUIRED)

add_library(dcp_my_plugin SHARED MyPlugin.cpp)
target_link_libraries(dcp_my_plugin PRIVATE dcp::plugin_sdk my_algorithm)
```

## ABI 约束

- 插件 .so 与 DCP 框架必须使用相同工具链编译（相同 GCC/Clang + C++ stdlib）
- 接口类型全部是 `std::string` / `std::vector<std::string>` / `int` / `bool`
- 通过 C ABI 工厂函数（`DCPCreatePlugin` / `DCPDestroyPlugin`）跨 .so 边界

## SDK 版本

- `kPluginSdkVersionMajor` — 接口不兼容变更时递增
- `kPluginSdkVersionMinor` — 新增向后兼容功能时递增
