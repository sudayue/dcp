# 计算链路异步 RPC 实施记录

## 实施边界

计算请求沿 Master → Worker → Plugin 使用回调式执行；两级 brpc 客户端自行持有 Controller、response、Channel 和完成函数，两个服务端 Adapter 延后回包。Proto、HTTP 成功/失败格式、算法 ABI、路由、实例校验、超时映射和禁用自动重试的规则保持原合同。控制面 Probe、注册和心跳未改为异步。

采用局部演进：替换计算请求所有权、真实队列与派发机制；配置迁移和排空作为配套修改。没有保留生产同步兼容包装，测试等待辅助集中在 `test/support/AsyncExecution.h`。

## 最终结构与删除项

| 边界 | 最终实现 | 删除的旧职责 |
|---|---|---|
| Plugin | Runtime 持有 pending/running 集合，真实算法线程处理执行，共享看门狗处理期限 | `PluginExecutionState.h/.cpp`、影子运行/等待计数、空出的 `dcp_plugin_core` 及其独立测试目标 |
| Worker | TaskService 的请求状态持有 Permit，PluginService 通过回调转换结果，Adapter 延后回包 | 同步 Calculate 实现、handler 对下游结果的等待 |
| Master | JobService 的统一 Dispatch 持有 WorkerReservation，JobExecutor 使用有界队列、并发窗口与合并唤醒的 ExecutionQueue 派发泵 | Execute/ExecuteAsync/CallCalculateNoThrow 分路、固定等待线程池、公开同步 Calculate、测试绕过准入的 friend |
| HTTP | handler 是唯一等待计算结果的生产边界 | 中间层的同步等待 |
| 停机 | Close 关闭准入并取消排队项，Stop 排空回调后再释放依赖；Standalone 按 Master.Close → Worker.Stop → Master.Stop 停止 | Master 排空超时后仍销毁被引用对象的行为 |

完成函数必须非空，只交付一次，允许在发起函数返回前执行。容量凭证覆盖完成回调和捕获对象清理；完成函数不得同步等待自身服务 Stop。Runtime 超时只交付故障结果，不表示算法已结束，真实运行槽和动态库所有权仍保留到算法退出。

## 配置迁移

```yaml
master:
  job_executor:
    max_inflight: 4
    queue_capacity: 1024
    queue_max_payload_bytes: 268435456
```

删除 `master.job_executor.worker_threads`。旧键出现即报中文迁移错误，包括值为 null、与新键同时出现的情况。HTTP 和 Plugin 的 `worker_threads` 保持原意。默认并发窗口仍为 4，直接计算在途上限仍为 16。排空的 30 秒阈值只用于诊断，超时后继续等待。

## 验证结果

| 检查 | 结果 |
|---|---|
| Debug / Release 构建 | 均通过，无新增编译告警 |
| Debug / Release 全量回归 | 各 62/62 个 CTest 目标通过 |
| 异步链路重复回归 | 8 个目标各 20 轮，共 160 次通过 |
| ASan + UBSan | 8/8 个专项目标通过，LSan 范围见下文 |
| TSan | Plugin Runtime 与 Worker 核心各 20 轮，共 40 次通过 |
| 生产依赖边界 | Debug / Release 均通过 |
| 格式与补丁检查 | clang-format、git diff --check 通过 |

## 验证方式

使用仓库入口执行 Debug/Release 构建和全量回归，使用既有测试文件覆盖异步早完成、延迟完成、输入所有权、客户端销毁、实例替换、错误映射、队列数量/字节预算、完成尾部占用和安全排空。PluginExecutionState 的有效容量及结果约束用例迁入 Runtime 测试。

```bash
./scripts/build.sh debug
./scripts/run_tests.sh debug
./scripts/build.sh release
./scripts/run_tests.sh release
./scripts/run_tests.sh debug --regex 'dcp_(master_job_executor|master_job_service|master_worker_client|worker_task_service|worker_plugin_client|worker_execution_v2_rpc|plugin_runtime|plugin_runtime_v2_adapter)_test' -- --repeat until-fail:20
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

ASan/UBSan 使用独立 `build/asan`，编译选项为 `-fsanitize=address,undefined -fno-omit-frame-pointer`；运行上面的八个异步链路测试目标。开启泄漏检查，沿用仓库已有 `test/sanitizers/lsan.supp`，仅抑制 brpc 服务启动栈的既有 keytable pool 分配。

TSan 使用独立 `build/tsan` 与 `-fsanitize=thread -fno-omit-frame-pointer`，对不经过 brpc 的 Plugin Runtime 和 Worker 核心测试各重复 20 轮。第三方依赖未整体插桩，结果不代表 brpc 全链路通过 TSan。

验证范围是本机 x86_64。没有注入系统分配器耗尽或 pthread 创建失败；这些回滚分支通过所有权和容器异常保证审查，不能记作故障注入测试已通过。aarch64 和部署规模压力测试尚未执行。
