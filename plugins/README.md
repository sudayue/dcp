# plugins — 源码插件

本目录保存随 DCP 源码构建的 IPlugin 示例或正式插件。每个插件在独立子目录中维护源码、`CMakeLists.txt` 和 `plugin.yaml`，由仓库根 CMake 接入。

## 约定

- 构建产物位于 `build/<mode>/plugins/<name>/`。
- 插件包包含 `plugin.yaml` 和实现 IPlugin ABI 的动态库。
- `dcp_plugin_host` 从包目录加载动态库，并向 Worker 注册固定 `rpc_endpoint`。
- 插件静态身份来自 Schema v4 `plugin.db`，不从 `plugin.yaml` 动态分配 `plugin_id`。
- 外部模型包由 `dcp_model_host` 加载，不放在本源码目录中。

## 当前插件

| 插件 | 类型 | 用途 |
|---|---|---|
| [demo_model](demo_model/) | IPlugin 示例 | 端到端开发和测试示例，不进入正式发布包 |

## 文档

- [系统架构](../docs/architecture.md)
- [Plugin 开发与配置参考](../docs/reference.md#5-plugin-开发)
- [Plugin 进程模块](../src/plugins/README.md)
