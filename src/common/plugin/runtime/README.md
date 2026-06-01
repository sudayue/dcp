# runtime — PluginRuntimeDylib 进程内插件运行时

实现 `PluginRuntime` 接口，通过 dlopen/dlsym 直接加载插件 .so，无进程隔离和 RPC 开销。

## 关键文件

| 文件 | 职责 |
|------|------|
| `PluginRuntimeDylib.h` / `.cpp` | dlopen 加载 .so → `DCPCreatePlugin` → `IPlugin` 生命周期管理 → 直接函数调用 |

## 特性

- 支持完整的运行时插件管理：`LoadPlugin` / `UnloadPlugin` / `ListLoadedPlugins`
- 与 `PluginRuntimeManager`（进程管理模式）实现同一 `PluginRuntime` 接口
- 适用于 Standalone 单机模式和开发测试

## 文档

- [docs/plugin-architecture.md](../../../../docs/plugin-architecture.md) §2.3
- [docs/plugin-dynamic-api.md](../../../../docs/plugin-dynamic-api.md)
