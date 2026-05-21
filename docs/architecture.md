# DCP 当前系统架构

## 1. 总体结构

```text
Client --HTTP--> Master --brpc--> Worker --brpc--> Plugin Process
```

### Master

- 接收 HTTP 请求
- 创建和查询作业
- 根据算法选择 Worker
- 管理 `workers.list` 和 `workers.<algorithm>.list`

### Worker

- 扫描插件包目录
- 拉起本地插件进程
- 与插件完成 `Handshake`
- 建立 `algorithm -> plugin runtime` 映射
- 通过 brpc 调用插件 `Execute`

### Plugin Process

- 独立进程运行
- 对 Worker 暴露 brpc 服务
- 当前实现为 Bellhop 插件

## 2. 插件运行时

Worker 内部插件子系统由以下组件组成：

- `PluginManifest`
  - 解析 `plugin.yaml`
- `PluginRuntimeManager`
  - 启动、停止、重启插件进程
  - 维护插件 Channel 和算法索引
- `PluginRuntimeService`
  - Worker 与插件进程之间的 brpc 协议

## 3. 插件协议

定义文件：

- `src/common/proto/plugin_runtime.proto`

服务：

- `Handshake`
- `Execute`
- `HealthCheck`

执行请求字段：

- `request_id`
- `algorithm`
- `payload_json`
- `timeout_ms`

执行请求字段：`request_id`、`algorithm`、`payload_json`（JSON 原文）、`timeout_ms`、`output_dir`

执行响应字段：`code`、`message`、`result`（AlgorithmResult：`result_type`、`result_data`、`result_filename`、`result_path`）

## 4. 运行流程

### Worker 启动

1. 扫描 `plugin_dir`
2. 读取每个插件包的 `plugin.yaml`
3. 拉起插件进程
4. 通过 brpc 调用 `Handshake`
5. 注册算法到 Worker 内部路由表
6. 向 Master 注册支持的算法列表

### 作业执行

1. Master 将 `ExecuteJob` 推送到 Worker
2. Worker 根据 `algorithm` 找到插件
3. Worker 通过 brpc 调用插件 `Execute`
4. 插件返回结果
5. Worker 将结果回传给 Master
6. Master 决定直接存储结果数据或落盘引用

## 5. 目录约定

### 源码目录

```text
src/
├── common/
├── master/
├── worker/
├── standalone/
├── plugins/
└── algorithm/
```

### 运行时插件目录

```text
build/debug/plugins/
└── bellhop/
    ├── plugin.yaml
    └── bin/
        └── dcp_plugin_bellhop
```

## 6. 当前状态

- 旧 `PluginLoader + DcpPluginApi + .so` 模型已移除
- 当前唯一正式插件模式为 brpc 独立进程
- Bellhop 已迁移到插件进程模式
