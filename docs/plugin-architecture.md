# DCP 插件架构说明

## 1. 运行模式

DCP 支持两种运行模式：

### 1.1 分布式模式（默认）

```
Master 进程 ──RPC──▶ Worker 进程 ──fork/exec──▶ Plugin 进程
```

特点：
- 完整的进程隔离
- 支持横向扩展
- 插件崩溃不影响 Worker/Master
- 适合生产环境

### 1.2 单机模式（Standalone）

```
Standalone 进程 ──进程内调用──▶ 算法库
```

特点：
- 单进程运行，无 RPC 开销
- 部署简单，依赖少
- 适合开发测试和轻量部署

启动方式：
```bash
# 单机模式
dcp_standalone --port=8710

# 分布式模式
dcp_master --port=8710 &
dcp_worker --master_endpoint=127.0.0.1:8710 &
```

API 完全兼容，两种模式使用相同的 HTTP 接口。

## 2. 当前插件模型（分布式模式）

当前插件采用独立 brpc 进程模型，不再使用动态库。

Worker 与 Plugin 的关系：

- Worker 负责扫描插件包
- Worker 负责拉起插件进程
- Worker 通过 brpc 调用插件服务
- Plugin 只处理算法逻辑

## 2. 插件包结构

```text
plugins/<name>/
├── plugin.yaml
└── bin/
    └── dcp_plugin_<name>
```

## 3. 插件协议

定义文件：

- `src/common/proto/plugin_runtime.proto`

服务：

- `PluginRuntimeService.Handshake`
- `PluginRuntimeService.Execute`
- `PluginRuntimeService.HealthCheck`

## 4. Bellhop 参考实现

源码位置：

- `plugins/bellhop/src/BellhopPluginService.cpp`
- `plugins/bellhop/src/BellhopPluginMain.cpp`
- `plugins/bellhop/plugin.yaml`

## 5. Worker 侧接入

Worker 使用：

- `PluginManifest`
- `PluginRuntimeManager`
- `PluginRuntime`

运行流程：

1. `LoadFromDirectory`
2. 解析 manifest
3. fork/exec 启动插件进程
4. 建立 brpc Channel
5. `Handshake`
6. 注册算法
7. `Execute`

## 6. 为什么废弃旧 `.so` 模型

旧模型的问题：

- 插件崩溃会直接影响 Worker
- `dlopen/dlsym` 可维护性差
- 多语言支持差
- 生命周期和治理能力弱

当前 brpc 插件进程模型更适合长期演进。

## 7. 单机模式架构（统一架构）

单机模式通过抽象 JobExecutor 接口实现代码复用：

```
┌─────────────────────────────────────────────────────────────────┐
│                    MasterServiceImpl                             │
│                           │                                      │
│                     JobExecutor (抽象接口)                        │
│                           │                                      │
│          ┌────────────────┼────────────────┐                    │
│          │                │                │                    │
│          ▼                ▼                ▼                    │
│   RpcJobExecutor   LocalJobExecutor   (其他实现)                │
│   (分布式模式)      (单机模式)                                   │
│          │                │                                     │
│          ▼                ▼                                     │
│   brpc Channel     PluginRuntimeInProcess                      │
│          │                │                                     │
│          ▼                ▼                                     │
│      Worker           AlgorithmRegistry                         │
└─────────────────────────────────────────────────────────────────┘
```

### 7.1 核心组件

| 组件 | 位置 | 说明 |
|------|------|------|
| JobExecutor | `src/common/executor/` | 作业执行器抽象接口 |
| LocalJobExecutor | `src/common/executor/` | 本地执行器，调用 PluginRuntime |
| MasterServiceImpl | `src/master/service/` | 统一业务逻辑（两种模式共用） |
| StandaloneApp | `src/standalone/` | 单机应用入口（注入 LocalJobExecutor） |

### 7.2 关键设计

**统一业务逻辑**：
- `MasterServiceImpl` 是两种模式的核心
- 分布式模式：通过 brpc Channel 调用 Worker
- 单机模式：注入 `LocalJobExecutor` 直接执行

**依赖注入**：
```cpp
// 单机模式配置
m_masterService = std::make_unique<MasterServiceImpl>();
m_masterService->SetOutputDir(outputDir);
m_masterService->SetExecutor(std::make_unique<LocalJobExecutor>(runtime.get()));
m_masterService->Init("");  // 空路径表示本地模式
```

### 7.3 新增算法

算法注册方式不变：

```cpp
// plugins/bellhop/src/BellhopAlgorithm.cpp
static struct BellhopAlgorithmRegistrar {
    BellhopAlgorithmRegistrar() {
        AlgorithmInfo info;
        info.name = "bellhop-tl";
        info.version = "2.0.0";
        info.execute = ExecuteBellhop;
        AlgorithmRegistry::Instance().Register("bellhop-tl", info);
    }
} g_bellhopRegistrar;
```

### 7.4 代码复用对比

| 模式 | 业务逻辑 | 执行方式 | 文件数量 |
|------|----------|----------|----------|
| 分布式 | MasterServiceImpl | RpcJobExecutor | 无新增 |
| 单机 | MasterServiceImpl | LocalJobExecutor | 1 (StandaloneApp) |

**重构前**：StandaloneServiceImpl 单独实现业务逻辑（~220 行）
**重构后**：复用 MasterServiceImpl，仅需配置注入（~100 行）
