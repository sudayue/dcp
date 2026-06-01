# host — PluginHost 通用插件宿主进程

提供 Model B 插件的进程隔离运行环境。`PluginHost` 通过 dlopen 加载插件 .so，将 `IPlugin` 实例包装为 brpc 服务。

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

- [docs/plugin-architecture.md](../../../../docs/plugin-architecture.md) §2.2
