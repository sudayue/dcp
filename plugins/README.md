# plugins — 算法插件（根目录）

每个插件在独立子目录中维护源码、`CMakeLists.txt` 与 `plugin.yaml`，由仓库根 [`CMakeLists.txt`](../CMakeLists.txt) 通过 `add_subdirectory(plugins/<name>)` 接入（须在 `src/` 之后加入，以便依赖 `src/algorithm` 中的 `bellhop_core` 等）。

## 约定

- 构建产物输出到 **`build/<mode>/plugins/<plugin_id>/`**（`bin/` 与生成的 `plugin.yaml`）。
- Worker 的 `--plugin_dir` 指向 **`build/<mode>/plugins`**（或打包后的等价目录）。

## 当前插件

- **[bellhop](bellhop/README.md)**：Bellhop 参考实现（`dcp_plugin_bellhop`）。

## 文档

- [docs/plugin-architecture.md](../docs/plugin-architecture.md)
- [docs/developer-guide.md](../docs/developer-guide.md)
