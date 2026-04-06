# 新增系统库 / 第三方库依赖

本文说明在 DCP 中**新增**动态库或头文件依赖时的推荐流程。

## 1. 原则

1. **优先使用 third_party 目录**：将预编译库放置在 `third_party/libs/<arch>/` 下，头文件放置在 `third_party/include/` 下。
2. **版本控制**：固定库版本，在 `third_party/README.md` 中记录版本信息。
3. **架构支持**：同时支持 x86_64 和 aarch64 架构。

## 2. CMake 接入

1. 在 [`cmake/DcpThirdParty.cmake`](../cmake/DcpThirdParty.cmake) 中增加依赖路径配置。
2. 在 [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) 中增加 `find_package` / `find_library` + `find_path`。
3. 将上游目标规范为 **`dcp::`** 别名或 `IMPORTED` 全局目标（如现有 `dcp::brpc`、`dcp::yaml_cpp`、`dcp::gflags`），避免各子目录直接依赖不同名字的目标。
4. 在具体 `CMakeLists.txt` 里对业务目标执行 `target_link_libraries(... PRIVATE|PUBLIC <目标>)`。
5. **`dcp_external_includes`**：仅当多个模块需要**同一组 SYSTEM 头路径**时，向该 `INTERFACE` 目标追加 `target_include_directories`。

## 3. 参考文件

| 文件 | 作用 |
|------|------|
| [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) | 集中 `find_package` 与 `dcp::` 别名 |
| [`cmake/DcpThirdParty.cmake`](../cmake/DcpThirdParty.cmake) | third_party 路径配置 |
| [`cmake/Findbrpc.cmake`](../cmake/Findbrpc.cmake) | 自定义 Find 模块示例 |
| [`third_party/README.md`](../third_party/README.md) | 依赖版本说明 |
