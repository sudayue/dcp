# 新增系统库 / 第三方库依赖

本文说明在 DCP 中**新增**动态库或头文件依赖时的推荐流程，保证与「容器 + `find_package`」主路径一致、可重复构建。

## 1. 原则

1. **优先在开发镜像中安装**：在 [`docker/Dockerfile.build`](../docker/Dockerfile.build) 的 `dcp-dev` 阶段使用 `apt-get install` 安装 `-dev` 包（与当前 Ubuntu 22.04 基线一致）。
2. **发行版无包时**：在同一 Dockerfile 内从源码安装到 **`/usr/local`**，执行 `ldconfig`，并固定 **tag / commit**。
3. **默认仍不强制在仓库内托管**大量预编译库；版本以 Dockerfile 与 CMake 为准。若团队需要在**本地**固定一组与容器一致的二进制，可使用可选目录 [`third_party/`](../third_party/README.md)，并通过 `DCP_USE_THIRD_PARTY` 接入（与系统/容器安装二选一）。

## 2. CMake 接入

1. 在 [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) 中增加 `find_package` / `pkg_check_modules` / `find_library` + `find_path`（与现有 Protobuf、brpc、yaml-cpp 等一致）。
2. 将上游目标规范为 **`dcp::`** 别名或 `IMPORTED` 全局目标（如现有 `dcp::brpc`、`dcp::yaml_cpp`、`dcp::gflags`），避免各子目录直接依赖不同名字的目标。
3. 在具体 `CMakeLists.txt` 里对业务目标执行 `target_link_libraries(... PRIVATE|PUBLIC <目标>)`。
4. **`dcp_external_includes`**：仅当多个模块需要**同一组 SYSTEM 头路径**（且与 protobuf/brpc 等并列）时，再向该 `INTERFACE` 目标追加 `target_include_directories`；否则仅给单个目标加 `PRIVATE` 包含即可，避免全局头污染。

## 3. 版本与多架构

- 在 Dockerfile 中**固定**包名版本或源码 ref；升级依赖时同步改 Dockerfile 与（如有）文档说明。
- 若团队使用 `linux/amd64` 与 `linux/arm64`，应在两种平台各做一次 [`docker/scripts/build-image.sh`](../docker/scripts/build-image.sh) `build-dev` + 工程编译验证。

## 4. 离线环境

- 在可联网环境构建并执行 `export-offline`，将镜像 tar 带到离线机 `docker load`，保证开发/运行环境与线上一致。详见 [容器工作流](container-workflow.md) 与 [离线镜像验证](docker-offline-validation.md)。使用 **Dev Container** 且无外网时另见 [devcontainer-offline.md](devcontainer-offline.md)。

## 5. 参考文件

| 文件 | 作用 |
|------|------|
| [`cmake/DcpDependencies.cmake`](../cmake/DcpDependencies.cmake) | 集中 `find_package` 与 `dcp::` 别名 |
| [`cmake/Findbrpc.cmake`](../cmake/Findbrpc.cmake) | 自定义 Find 模块示例 |
| [`docker/Dockerfile.build`](../docker/Dockerfile.build) | `dcp-dev` 中 apt / 源码安装 brpc |
