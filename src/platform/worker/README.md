# src/platform/worker — Worker 服务

Worker 接收 Plugin Process 主动注册，维护心跳有效的多实例路由，并向 Master 提供异步转发的任务 RPC 和 Plugin 集合报告。可执行文件为 `dcp_worker`。

## 组件

| 组件 | 路径 | 职责 |
|---|---|---|
| `WorkerApp` | `App/` | 生命周期状态机、组件装配和失败回滚 |
| `PluginDirectory` | `Plugin/` | Plugin 实例、心跳超时、路由和精确驱逐 |
| `PluginClient` | `Plugin/` | 对固定 Plugin 实例发起 Runtime RPC |
| `PluginService` | `Plugin/` | 注册、心跳、超时清理和投影视图 |
| `TaskService` | `Task/` | 异步执行、请求 Permit 与本地容量控制 |
| `WorkerExecutionRpc` | `Task/` | Master 到 Worker 的 v3 延后回包协议适配 |
| `MasterSession` | `Master/` | Worker v3 注册、心跳、发布报告和恢复 |

## 关键不变式

- 实时路由只来自 `PluginDirectory`，SQLite 不参与调度。
- 任务接纳时固定 Worker 实例和 Plugin 实例，不在执行途中漂移。
- Stop 拒绝新任务并等待在途计算及完成回调尾部退出。
- Plugin 驱逐使用完整实例令牌，旧心跳或延迟失败不能删除新实例。
- `MasterSession` 使用 `endpoint + instance_id` 对 Worker 状态修改做 fencing。

Worker 产品代码和测试不依赖 `dcp_master_core`。

输入容量由 Worker 接收上限与实际插件上限取较小值，进入目录和发布报告；worker.max_input_bytes / standalone.worker_max_input_bytes 默认 16 MiB，支持 1 字节至 256 MiB，RPC 同步使用相同配置。通道命中/发布缓存时在缓存锁内复核目录的完整实例令牌；移除回调在目录锁外执行，禁止反向锁序。

首次派发在目录同步边界预留每实例在途计数，按在途数/运行容量选择同发布的低负载实例，并受运行+排队名额限制；请求对象在完成回调及发起尾部结束后归还准确实例预留。旧实例的迟到释放不影响新实例。不重试；在途计数只度量 Worker 可见调用，超时后的实际算法继续执行仍由 PluginRuntime 保留真实槽，不据此保证远端瞬时空闲。

正式选择只有 Reserve 路径；runtime 返回 move-only PluginReservation，借用目录并拥有固定目标。
TaskService 的请求先清理上游完成捕获，再析构插件预留，最后归还 Worker Permit。Directory 必须存活至
TaskService 排空，预留移动不重复释放，析构释放不复制身份或调用业务回调。

WorkerApp 的 maxConcurrency 是任务准入与控制面广告的唯一容量来源；masterSession 只配置心跳周期与
RPC 超时，连接身份由应用装配。无效数值在 YAML 加载或直接构造时明确失败，不静默修正为 1；
Probe 毫秒值必须可转换为 brpc 的 int。直接构造应用的 endpoint 仍在 Start 时检查。
