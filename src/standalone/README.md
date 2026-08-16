# src/standalone — 单机模式

Standalone 在一个进程内组合正式 `MasterApp` 与 `WorkerApp`：

```text
Client -> MasterApp HTTP
              |
              v localhost brpc
          WorkerApp -> Plugin Process
```

它不实现本地任务旁路，也不直接持有 Plugin 业务组件。同步、异步、状态映射、心跳超时和故障语义与分布式模式共用同一套代码。

## 生命周期

1. 启动 Master 控制面，但暂不发布 ready；
2. 启动 Worker，并向内嵌 Master 正式注册；
3. Worker 成功后发布 Master ready；
4. 任一步失败均逆序回滚；
5. Stop 先撤销 ready，再停止 Worker 和 Master。

`standalone.port`、`standalone.worker_control_port` 和 `standalone.worker_endpoint` 的监听端口必须互不冲突。Plugin Process 仍由外部监督器启动并向 Standalone 内的 Worker 注册。
