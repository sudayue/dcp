# plugins — 算法插件（根目录）

每个插件在独立子目录中维护源码、`CMakeLists.txt` 与 `plugin.yaml`，通过仓库根 [`CMakeLists.txt`](../CMakeLists.txt) 接入（须在 `src/` 之后加入，以便依赖 `dcp_common` 等）。

## 约定

- 构建产物输出到 **`build/<mode>/plugins/<plugin_id>/`**（`lib/` 下的 IPlugin .so 与 `plugin.yaml`）。
- 框架宿主 `dcp_plugin_host`（`build/<mode>/plugin_host/`）dlopen 各插件 `lib/` 下的 IPlugin .so，包装为 brpc 服务并向 Worker 自注册。
- ZIP 格式插件（无源码，仅 `model_info.json` + 预编译算法 .so）由 `model_manager` 的 `libdcp_model_manager.so` 适配：框架宿主加载该 wrapper，wrapper 在 `Initialize()` 读 `model_info.json`、dlopen 算法 .so、计算注册字段。

## 当前插件

| 插件 | 类型 | 说明 |
|------|------|------|
| **[bellhop](bellhop/README.md)** | 源码构建 | Bellhop 参考实现，手写 IPlugin（`BellhopPlugin`） |
| **[demo_model](demo_model/)** | 源码构建 | 端到端验证示例，手写 IPlugin（`DemoModelPlugin`），算法直接链接 |
| **[model_manager](model_manager/)** | ZIP wrapper | `libdcp_model_manager.so`：`GenericDylibPlugin` dlopen 预编译算法 .so，独占 ZIP 机制（`model_info.json` / SHA256 / catalog） |

> 外部 ZIP 插件（如 `Ram_linux_lib_ZHC`、`ram_linux_lib`）不在源码树内，运行时由 `model_manager` 适配加载。

## 文档

- [docs/architecture.md](../docs/architecture.md)
- [docs/developer-guide.md](../docs/developer-guide.md)
