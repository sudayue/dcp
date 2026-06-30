# plugin_host — PluginHost 通用插件宿主进程

提供 Model B 插件的进程隔离运行环境。`PluginHost` 通过 dlopen 加载插件 .so，将 `IPlugin` 实例包装为 brpc 服务。

链接 `dcp_common` + `dcp_plugin_runtime`（提供 `PluginManifest` 解析、`PluginUtils`、`PluginMainHelper`、`BenchmarkCatalog` 等运行时实现）。

## 关键文件

| 文件 | 职责 |
|------|------|
| `PluginHostMain.cpp` | 入口：解析 gflags → dlopen .so → DCPCreatePlugin → 初始化 → 注册 brpc 服务 → 通知父进程 |
| `PluginHostService.h` / `.cpp` | 桥接层：将 brpc `PluginRuntimeService` RPC 调用转发到 `IPlugin` 方法 |

## 启动方式

```bash
PluginHost --library=<path-to.so> --manifest_path=<package-dir> \
           --listen_endpoint=localhost:0 --startup_notify_fd=<fd>
```

## 文档

- [docs/architecture.md](../../docs/architecture.md) §2.2
