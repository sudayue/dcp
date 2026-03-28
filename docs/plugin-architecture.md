# DCP 插件架构说明

## 1. 当前插件模型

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

- `src/plugins/bellhop/BellhopPluginService.cpp`
- `src/plugins/bellhop/BellhopPluginMain.cpp`
- `src/plugins/bellhop/plugin.yaml`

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
