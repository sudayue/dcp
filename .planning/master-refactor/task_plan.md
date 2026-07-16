# Master 模块重构计划

## 目标
在保持现有作业与插件路由行为的前提下，将 Master 重构为 `Gateway/`、`Job/`、`Scheduler/`、`Proto/` 四个清晰模块，拆分南北向 protobuf 服务和监听端口，删除 Worker 拓扑双轨状态，并完成构建、测试、审查和提交。

## 当前阶段
阶段 6（完成）

## 各阶段

### 阶段 1：锁定范围与基线
- [x] 盘点 Master、Worker、Standalone、Proto、配置和测试引用
- [x] 明确外部行为、端口和生命周期不变量
- [x] 记录基线构建结果；按用户要求未运行基线测试
- **状态：** completed

### 阶段 2：协议与目录骨架
- [x] 将北向 `MasterHttp.proto` 迁入 `master/Proto/`，消息与服务保持同文件
- [x] 新增共享的 Master-Worker 控制服务协议
- [x] 建立 `Gateway/`、`Job/`、`Scheduler/` 目录并迁移职责明确的文件
- [x] 更新 CMake 生成目标和依赖
- **状态：** completed

### 阶段 3：Master 深模块重构
- [x] 引入 `JobManager`，收敛作业创建、同步等待、查询和异步分发
- [x] 将北向和 Worker 控制入口拆为两个 Gateway
- [x] 将 Worker 目录、Channel 池和远程执行收敛到 Scheduler
- [x] 删除 `WorkerRegistry`、workers.list 和旧算法上报路径
- **状态：** completed

### 阶段 4：双端口应用装配
- [x] MasterApp 使用独立北向 Server 与 Worker 控制 Server
- [x] 配置独立北向端口和 Worker 控制端口
- [x] Worker 客户端切换到控制服务和控制端口
- [x] Standalone 仅保留北向 Gateway，并复用本地执行路径
- **状态：** completed

### 阶段 5：格式化、构建与验证
- [x] 更新相关测试以匹配新接口和目录
- [x] 对修改的 C++ 文件执行 clang-format
- [x] 执行定向构建和定向测试
- [x] 执行 `./scripts/build.sh debug` 与 `./scripts/run_tests.sh`
- **状态：** completed

### 阶段 6：代码审查与提交
- [x] 使用 code-review 技能复核 Standards 与 Spec
- [x] 修复审查发现并复验
- [x] 检查最终 diff，避免纳入用户无关修改
- [x] 使用中文规范提交消息提交本次变更
- **状态：** completed

## 范围边界
- 纳入：Master 目录、南北向 proto/端口、Worker 控制客户端、Standalone 装配、WorkerRegistry 清理、相关配置/CMake/测试/文档。
- 不纳入：插件多副本、执行去重、Master 主从、安全机制重做、算法实现改动。
- 保留：现有 HTTP 路径、作业状态语义、插件快照 revision/TTL、Standalone 本地执行语义。

## 已做决策
| 决策 | 理由 |
|------|------|
| Master 目录使用 `Gateway/Job/Scheduler/Proto` | 用户已确认，目录粒度适中 |
| 北向消息与 `MasterHttpService` 合并在一个 proto | 当前仅由同一北向接口使用，拆分无额外杠杆 |
| 南北向使用不同 protobuf 服务和不同端口 | 用户明确要求，降低协议与运行时耦合 |
| 核心作业入口命名 `JobManager` | 用户已确认，语义直接 |
| 本轮不实现多副本与去重 | 属于 Worker 执行架构，超出本次 Master 重构范围 |

## 遇到的错误
| 错误 | 尝试次数 | 解决方案 |
|------|---------:|---------|
| 无 | 0 | — |
