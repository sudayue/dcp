# standalone — 单机模式

单机模式复用 `MasterServiceImpl` 业务逻辑，通过注入 `LocalJobExecutor` 在进程内直接执行算法，
无 RPC 开销，适合开发测试和轻量部署。

## 架构

```
StandaloneApp
  ├── MasterServiceImpl（复用：与分布式相同业务逻辑）
  │     └── LocalJobExecutor（进程内执行）
  │           └── PluginRuntimeInProcess
  │                 └── AlgorithmRegistry（编译时静态注册）
  └── brpc::Server（仅 HTTP 服务，无需 Worker）
```

## 与分布式模式的对比

| | 分布式 | 单机 |
|------|--------|------|
| 进程数 | 3+（Master + Worker + Plugin） | 1 |
| 算法执行 | brpc RPC 调用 Worker → Plugin | 进程内函数调用 |
| 部署复杂度 | 高 | 低 |
| 横向扩展 | 支持 | 不支持 |
| 适用场景 | 生产环境 | 开发测试 / 轻量部署 |

## 启动

```bash
# 默认端口 8710
dcp_standalone

# 指定端口
dcp_standalone --port=9000 --output_dir=/data/outputs
```

## 新增算法（单机模式）

算法通过在 `src/algorithm/CMakeLists.txt` 的 `DCP_ALGORITHM_REGISTRATION_SOURCES` 中添加注册源文件，
编译进 `dcp_algorithm_registrations` 聚合库后，自动被 `AlgorithmRegistry` 发现。

详见 [docs/developer-guide.md](../../docs/developer-guide.md) §3.7。

## 文件清单

| 文件 | 职责 |
|------|------|
| `StandaloneApp.h/cpp` | 应用生命周期：注入 `LocalJobExecutor`，管理 brpc Server |
| `StandaloneMain.cpp` | 入口：解析 gflags → 创建 StandaloneApp → Start → RunUntilAskedToQuit |

## 依赖

- `dcp_master_core` — 复用 `MasterServiceImpl`
- `dcp_common` — `LocalJobExecutor`、`PluginRuntimeInProcess`、`AlgorithmRegistry`
- `dcp_algorithm_registrations` — 所有算法的静态注册（`--whole-archive` 链接）
- `bellhop_core` — 算法核心库
