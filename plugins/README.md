# plugins — 算法插件（根目录）

每个插件在独立子目录中维护源码、`CMakeLists.txt` 与 `plugin.yaml`，通过仓库根 [`CMakeLists.txt`](../CMakeLists.txt) 通过 `add_subdirectory(plugins/<name>)` 接入（须在 `src/` 之后加入，以便依赖 `src/common/algorithm/` 中的 `AlgorithmRegistry` 等）。

## 约定

- 构建产物输出到 **`build/<mode>/plugins/<plugin_id>/`**（`bin/` 与生成的 `plugin.yaml`）。
- Worker 的 `--plugin_dir` 指向 **`build/<mode>/plugins`**（或打包后的等价目录）。

## 当前插件

| 插件 | 模型 | 说明 |
|------|------|------|
| **[bellhop](bellhop/README.md)** | Model A（独立进程） | Bellhop 参考实现，继承 `PluginServiceBase` |
| **[demo_model](demo_model/)** | Model B（.so 动态库） | 通用插件框架端到端验证示例，通过 `model_info.json` + `GenericDylibPlugin` 零代码适配 |
| **[Ram_linux_lib_ZHC](Ram_linux_lib_ZHC/)** | Model B（.so 动态库） | 中海潮声场计算算法，基于射线理论，ARM64 架构预编译库 |
| **[ram_linux_lib](ram_linux_lib/)** | Model B（.so 动态库） | 声场计算算法 x86_64 版本，通过 `model_info.json` + `libdcp_generic_plugin.so` 零代码适配 |

## 文档

- [docs/architecture.md](../docs/architecture.md)
- [docs/developer-guide.md](../docs/developer-guide.md) §3.8 零代码模式
- [docs/developer-guide.md](../docs/developer-guide.md) §5.1 调用约定（`calc_func_signature`: `string_ref` / `cstr`）
