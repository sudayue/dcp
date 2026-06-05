# Bellhop 插件

Bellhop 声学传播计算插件，是 DCP 框架的**参考实现**和**最简范本**，演示如何使用框架能力快速集成新算法。

## 目录结构

```
plugins/bellhop/
├── plugin.yaml                    # 插件清单
├── CMakeLists.txt                 # 构建配置（bellhop_core + dcp_bellhop_plugin）
├── README.md
├── bellhop-ly-main/               # Bellhop 算法源码（bellhop_core）
│   ├── include/                   # bhc_interface.h / ThreadPool.h
│   ├── src/                       # 算法实现
│   └── eigen/                     # Eigen 库
└── src/
    ├── BellhopPlugin.h            # IPlugin 接口实现
    └── BellhopPlugin.cpp
```

## 依赖

| 库 | 说明 |
|----|------|
| `dcp_common` | 提供 `IPlugin`、`PluginManifest`、`PluginConstants` 等框架能力 |
| `bellhop_core` | 算法核心库（`bhc_interface` / `ThreadPool`），源码在 `bellhop-ly-main/` |

## 设计要点

### 1. 共享计算模块 (`BellhopCompute`)

`RunBellhopCompute()` 函数封装了完整的 bhc_interface 调用链，**分布式模式和单机模式共用同一实现**，消除代码重复。

```cpp
int RunBellhopCompute(const std::string& payloadJson,
                      const std::string& outputDir,
                      std::string* outputPath,
                      std::string* outputFilename);
```

返回 0 成功，负值错误码（-2 到 -9）。

### 2. 插件实现 (`BellhopPlugin`)

继承 `IPlugin`，实现 `Execute()`、`Initialize()`、`IsHealthy()`：
- `Initialize()` 中创建 `ThreadPool` 实例
- `Execute()` 中校验算法名 → 调 `RunBellhopCompute` → 构造 `ExecutionResult`
- `IsHealthy()` 返回健康状态
- 通过 `DCPCreatePlugin/DCPDestroyPlugin` 工厂函数暴露给框架

### 3. 进程入口（Model A / 独立进程模式）

```cpp
int main(int argc, char* argv[]) {
    return dcp::RunPluginMain<dcp::BellhopPluginServiceImpl>(argc, argv);
}
```

`RunPluginMain` 封装：gflags 解析 → `plugin.yaml` 加载 → 构造 Service → 注册 brpc → 动态端口 → 通知父进程 → 阻塞服务。

### 4. 双模式支持

- **Model A（独立进程）**：编译为 `dcp_bellhop_plugin`（动态库），由 `PluginHost` 或 Worker 通过 RPC 调用
- **Model B（dlopen）**：实现 `IPlugin` 接口，通过 `DCPCreatePlugin/DCPDestroyPlugin` 暴露，供 `PluginRuntimeDylib` dlopen 加载
- **静态注册（向后兼容）**：`BellhopPlugin` 构造时传入 `PluginManifest`，算法名由 `plugin.yaml` 的 `algorithms` 字段决定

## 构建

本插件通过仓库根 CMake 中的 `add_subdirectory(plugins/bellhop)` 接入。构建产物：

```text
build/<mode>/plugins/bellhop/
├── plugin.yaml
└── bin/
    └── dcp_plugin_bellhop
```

## 配置

### plugin.yaml

```yaml
plugin_id: bellhop
plugin_version: "2.0.0"
protocol_version: 1
display_name: Bellhop Plugin
entry: bin/dcp_plugin_bellhop
algorithms:
  - bellhop-tl
default_timeout_ms: 120000
enabled: true
```

### 算法输入（payload_json）

算法使用 JSON 格式输入，字段名与 `bhc_interface` 参数表一致，由 `bhc_interface::from_json_string()` 直接解析。

```json
{
  "freq": [100],
  "NumThreads": 2,
  "Box": {"r": 5.0, "z": 500.0},
  "RunType": "Coherent",
  "BeamType": "B",
  "SSP": {
    "Dim1": {
      "Depth": [0.0, 250.0, 500.0],
      "C": [1500.0, 1500.0, 1500.0]
    }
  }
}
```

### 算法输出

FILE_REF 类型：输出 `_tlt.txt` 文件路径与文件名，Worker 读取文件内容后返回 Master。

## 新增插件参考

以本插件为模板新增算法时，参考 [docs/developer-guide.md](../../docs/developer-guide.md) §3。
