# DCP 测试说明

## 1. 运行入口

### 全量测试

```bash
./scripts/run_tests.sh debug
```

### 按测试集合运行

```bash
./scripts/run_tests.sh debug --suite unit
./scripts/run_tests.sh debug --suite plugin
./scripts/run_tests.sh debug --suite bellhop
./scripts/run_tests.sh debug --suite http-e2e
```

### 按正则过滤

```bash
./scripts/run_tests.sh debug --regex '^dcp_worker_.*'
./scripts/run_tests.sh debug --list --suite integration
```

### 真实 HTTP 端到端测试

```bash
./scripts/run_tests.sh debug --suite http-e2e
```

## 2. 当前重要测试目标

### Common

- `dcp_common_model_validation_test`
- `dcp_common_plugin_runtime_manager_test`

### Worker

- `dcp_worker_scheduler_client_test`
- `dcp_worker_service_impl_test`
- `dcp_worker_execution_test`

### Master

- `dcp_master_service_test`
- `dcp_master_job_runtime_test`
- `dcp_master_scheduler_workflow_test`

### Bellhop

- `dcp_bellhop_interface_test`
- `dcp_bellhop_params_test`
- `dcp_bellhop_calculation_test`

## 3. 当前插件测试重点

插件相关链路主要验证：

- 插件 manifest 解析
- Worker 拉起插件进程
- Worker 与插件 brpc 握手
- Worker 对插件执行请求转发
- Bellhop 插件业务执行

## 4. 注意事项

- `PluginRuntimeManager` 测试需要本地 socket 能力
- 在受限沙箱环境中，相关测试可能需要放宽权限
- 当前插件模型已经切换到 brpc 进程模式，不再测试旧 `.so` 插件链路
- `test/algorithm/bellhop/scripts/run_tests.sh` 为 Bellhop 子集包装，统一委托 `scripts/run_tests.sh`
