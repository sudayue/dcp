# Master 重构发现与决策

## 需求
- Master 南北向拆为两个 protobuf 服务，并监听不同端口。
- Master 目录重构为 `Gateway/`、`Job/`、`Scheduler/`、`Proto/`。
- `MasterHttp.proto` 迁入 Master，北向消息与服务保持同文件。
- 核心作业模块使用 `JobManager` 命名。
- 本轮需要实际编码、验证、审查并提交。

## 已确认现状
- 当前 `MasterHttpService` 同时声明北向作业方法和南向 Worker 控制方法。
- Worker 通过 `MasterHttpService_Stub` 调用 Master 控制接口。
- MasterApp 当前只有一个 brpc Server，Standalone 也直接注册同一实现。
- `MasterServiceImpl` 聚合作业、HTTP 转换、Worker 控制、目录、Channel 和执行器装配。
- `WorkerRegistry` 与 `WorkerPluginDirectory` 同时保存 Worker/算法相关状态；实际调度已经使用插件快照目录。
- `RpcJobExecutor` 位于 common，但只属于 Master 远程执行路径。

## 约束
- C++17、brpc generic service、protobuf 3.21.12、CMake/Ninja。
- 文件/类型 PascalCase，方法 PascalCase，变量 camelCase，成员 `m_` 前缀。
- 注释和错误信息使用中文；不保留不适用于本项目的许可声明。
- 构建脚本和测试入口必须保持可用。
- 用户已有未提交配置、归档和讨论文档不得纳入本次提交。

## 技术决策
| 决策 | 理由 |
|------|------|
| `MasterHttp.proto` 在 `src/master/Proto/` 独立生成 | Worker 不再需要北向服务桩，协议归属更准确 |
| Master-Worker 控制 proto 保持共享 | Master 和 Worker 都需要生成类型和 Stub |
| `MasterApp` 作为装配根持有两个 Server | 端口和生命周期在单处可见 |
| Gateway 仅转换协议，业务委托给 JobManager/WorkerDirectory | 避免再次形成大型统一实现 |
| Scheduler 选择 Worker 并封装远程执行 | 路由、Channel、重试属于同一变化方向 |

## 资源
- `src/common/Proto/MasterHttp.proto`
- `src/common/Proto/scheduler.proto`
- `src/master/Service/MasterServiceImpl.*`
- `src/master/MasterApp.*`
- `src/worker/Runtime/WorkerSchedulerClient.*`
- `src/standalone/StandaloneApp.*`
