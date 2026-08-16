# src/plugins — Plugin Runtime 与进程宿主

本目录包含 Model/Host 共享 Runtime、静态身份解析和两类独立插件进程。Worker 侧注册与路由实现位于 `src/worker/Plugin/`。

当前不提供可安装、可导出的公共 Plugin SDK。`IPlugin.h` 与 `PluginConstants.h` 仅是仓库内部 PluginHost 合同和共享常量。

## 结构

```text
src/plugins/
├── IPlugin.h
├── PluginConstants.h
├── Core/
│   ├── PluginExecutor.h
│   ├── PluginProcessConfig.*
│   ├── PluginRuntime.*
│   ├── PluginTypes.h
│   └── RegistrationSession.*
├── Identity/PluginIdentityResolver.*
├── Model/
│   ├── App/ModelHostApp.*
│   ├── Executor/ModelExecutor.*
│   └── ModelHostMain.cpp
└── Host/
    ├── App/PluginHostApp.*
    ├── Executor/HostExecutor.*
    └── PluginHostMain.cpp
```

## 两类宿主

| 宿主 | 包格式 | 调用合同 |
|---|---|---|
| `dcp_model_host` | `model_info.json + lib/*.so` | 动态 `calc_function_name`，签名为 `string_ref` 或 `cstr` |
| `dcp_plugin_host` | `plugin.yaml + IPlugin .so` | C 工厂 + C++ 对象，仅同工具链 |

Model 调用签名：

```cpp
// calc_func_signature = string_ref（缺省值）
int(const std::string& input, std::string& output);

// calc_func_signature = cstr
int(const char* input, char** output);
```

`cstr` 输出由模型使用 `malloc`/`strdup` 兼容方式分配，`ModelExecutor` 使用 `free()` 释放。`calc_function_name` 由每个模型自行定义，必须与动态库实际导出符号一致。

两类宿主都使用：

1. `PluginProcessConfig` 合并共享 YAML 与实例配置；
2. `PluginIdentityResolver` 从 Schema v5 `plugin.db` 解析 `PluginKey` 静态身份；
3. Executor 校验并加载包；
4. `PluginRuntime` 提供统一 RPC、并发和队列边界；
5. `RegistrationSession` 主动注册、发送心跳，并在 Worker 重启后重新注册。

## 依赖

```text
dcp_model_host  -> dcp_plugin_runtime + ModelExecutor
dcp_plugin_host -> dcp_plugin_runtime + HostExecutor
Worker          -> 只依赖 Plugin 协议和内部共享常量，不依赖两类宿主实现
Master          -> 不直接管理 Plugin Process
```
