# P00 安全网规格与差距分析（p00-safety-net.md）

> 阶段：P00（v2.1 §3）
> 原则：只针对 P-1 确认的真实剩余工作建立测试；测试锁定“当前正确行为”，不照实现细节写；不重复已有覆盖。
> 现有测试 inventory：`test/` 共 45 个 cpp，按 `<module>/{unit,integration,system}` 分层。

---

## 差距总表

| P00 项 | 场景 | 现有覆盖 | 状态 | 动作 |
|---|---|---|---|---|
| P00-01 | 旧 envelope 同步请求 | `MasterHttpServiceTest.cpp:216 Calculate_LegacyIdRequest` | COVERED | 仅回归 |
| P00-01 | 旧 envelope 异步请求 | `MasterHttpServiceTest.cpp` SubmitJob 路径（route_key 直传） | COVERED | 仅回归 |
| P00-01 | 旧 id 存在/不存在/类型错误/缺 input_payload | `MasterHttpServiceTest.cpp:257 Calculate_LegacyIdValidation` | COVERED | 仅回归 |
| P00-01 | deprecated 观测 | 无 | **GAP** | C0-03 收尾任务（非测试，是补日志/指标） |
| P00-02 | Model 正数 ID 注册 | `RegistrationHelperTest.cpp`、`ModelRegistryTest.cpp`、`ModelHostWorkerRegistrationRegistrationTest.cpp` | COVERED | 仅回归 |
| P00-02 | Host 正数身份拒绝合同 | `PluginRegistrationServiceTest.cpp` | COVERED | R03-B 已翻转为目标行为 |
| P00-02 | Handshake/租约/注销 | `PluginRegistrationServiceTest.cpp`（单次 deadline）、`PluginRegistryTest.cpp`、`RegistrationSessionTest.cpp` | COVERED | 仅回归 |
| P00-03 | 同步/异步/容量/Plugin 不可用/Job 事件 | `WorkerExecutionServiceImplTest.cpp`、`TaskCoordinatorTest.cpp`、`ExecutionCapacityTest.cpp`、`WorkerComponentTest.cpp`、`WorkerJobEventDispatcherTest.cpp` | COVERED | 仅回归（R06 拆分时再细化） |
| P00-04 | ExecutionStore 线程/队列/状态/TTL/关闭 | `ExecutionStoreTest.cpp`（含 5 个关闭场景） | COVERED | 仅回归 |
| P00-05 | PluginHost Service 行为 | `PluginHostServiceTest.cpp`（Handshake/限额/并发/异步/健康/实例校验） | COVERED | 仅回归 |
| P00-05 | ModelHost Service 行为 | 无 `ModelHostServiceTest.cpp` | **GAP** | R08 前补 characterization（见下） |
| P00-06 | dcp-model-ctl start/stop/status/restart | `test/scripts/test_dcp_model_ctl.py` | COVERED | 仅回归（Track S 替换后更新） |

---

## Host 身份拒绝合同（P00-02，R03-B 已翻转）

`test/worker/unit/PluginRegistrationServiceTest.cpp` 锁定当前正式行为：

```text
HostNegativeOnePluginIdIsRejectedByValidation
    Host + plugin_id=-1 在反连前返回 INVALID_ARGUMENT
HostPositiveCanonicalIdentityPassesStaticValidation
    Host + 正数 plugin_id + host/<plugin_id> 通过静态校验
```

验收命令：

```bash
cmake --build build/debug --target dcp_worker_plugin_registration_service_test -j"$(nproc)"
./build/debug/test/worker/dcp_worker_plugin_registration_service_test
```

---

## 待补（R 阶段前置，非本批）

### P00-04 ExecutionStore 关闭状态机（已完成）
`ExecutionStore` 已提取显式 `Shutdown()`（幂等，析构调用，语义不变 = drain + wait-running）；`ExecutionStoreTest.cpp` 新增 5 个基线测试锁定当前关闭语义：`ShutdownRejectsNewStarts`、`ShutdownDrainsPendingTasks`（drain 排干）、`ShutdownWaitsForRunningTask`、`RepeatedShutdownIsSafe`、`ExceptionReleasesConcurrency`。R07 可在此基础上拆分 ExecutionScheduler/ExecutionStore 并改为方案 B。

### P00-05 ModelHost Service characterization（R08 前补）
当前无 `ModelHostServiceTest.cpp`。R08 合并 RuntimeService 前，必须先锁定 `ModelHostService` 的：同步执行、异步启动/查询、健康检查、错误码、超时、异常、结果大小限制。以 `PluginHostServiceTest.cpp` 为模板，参数化对比两套 Service 行为差异（v2.1 §11.1 差异表）。

### P00-01 deprecated 观测（C0-03 收尾）
`MasterHttpGateway.cpp` 旧格式命中时补 deprecated 日志/指标，使 C0-04 下线门禁可量化。一处小改动，R10 HttpGateway 改名时并入。

---

## P00 退出条件

```text
高风险真实剩余路径均有保护测试
Host 正数身份拒绝合同已锁定并完成翻转
已知 GAP 均有归属（R07/R08/C0-03 收尾）
不新增与现有测试重复的用例
```

P00 完成，可按 scope-baseline.md 启动 R01（纯迁移，最低风险）。
