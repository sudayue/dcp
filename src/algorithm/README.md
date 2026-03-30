# src/algorithm — 算法库（Bellhop）

本目录集成 **Bellhop** 相关算法，输出共享库 **`bellhop_core`**，供插件进程链接（不直接给 Worker 使用）。

## 布局

- **`bellhop-ly-main/`**：Bellhop 算法源码与 vendored 依赖（如 Eigen、内嵌 nlohmann 路径）。
- **[`CMakeLists.txt`](CMakeLists.txt)**：定义 `bellhop_core` 与可选预编译模式。

## 预编译模式（可选）

- CMake 选项：`DCP_BELLHOP_USE_PREBUILT`（默认 `OFF`，从源码编译）。
- 开启时从 [`plugins/bellhop/prebuilt/`](../../plugins/bellhop/prebuilt/) 按架构加载 `libbellhop_core.so` 与头文件；该目录勿提交（见根 `.gitignore`）。

## 文档

- [docs/architecture.md](../../docs/architecture.md)
- [docs/developer-guide.md](../../docs/developer-guide.md)
- 插件侧：`plugins/bellhop/README.md`
