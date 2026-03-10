# DCP 测试体系说明

## 架构说明

**重要变更**: 
- `LeaseManager` 和 `InMemoryStore` 已整合到 `JobRuntime` 类中
- `JobRuntime` 统一管理 Job/Task/Worker 的运行时状态
- 测试需针对新架构进行调整

## 目录结构

```
dcp/test/
├── common/          # 通用模块测试
│   ├── unit/        # IdGenerator, ModelValidation, ShardPolicy, ConfigLoader
│   ├── fixtures/    # 测试数据
│   └── CMakeLists.txt
├── manager/         # Manager 模块测试
│   ├── unit/        # RetryPolicy, ManagerService, HighAvailabilityConfig, JobRuntime(待补充), TaskDispatcher(待补充)
│   ├── integration/ # SchedulerWorkflow, CancelFlow, ManagerHttpService, RestfulRouting, CircuitBreaker, BroadcastFlow
│   ├── system/      # ManagerEndToEnd, HighAvailabilityEndToEnd
│   ├── fixtures/    # 测试数据
│   └── CMakeLists.txt
├── worker/          # Worker 模块测试
│   ├── unit/        # BellhopAdapter, WorkerRuntime, BrpcSchedulerClient(待补充)
│   ├── integration/ # WorkerExecution
│   └── fixtures/    # Bellhop 配置和预期输出
├── algorithm/       # 算法模块测试
│   └── bellhop/     # BellhopLY 算法测试
│       ├── unit/    # 接口和参数测试
│       ├── integration/ # 计算流程测试
│       ├── system/  # 端到端测试
│       ├── fixtures/    # 测试配置文件
│       └── scripts/     # 测试脚本
├── smoke/           # 快速验证测试
└── scripts/         # 通用测试脚本
    └── run_all_tests.sh
```

## 运行测试

### 运行所有测试

```bash
cd dcp/test
bash scripts/run_all_tests.sh
```

### 运行指定模块测试

```bash
# 仅运行 Common 模块测试
bash scripts/run_all_tests.sh --module common

# 仅运行 Manager 模块测试
bash scripts/run_all_tests.sh --module manager

# 仅运行 Bellhop 模块测试
bash scripts/run_all_tests.sh --module bellhop
```

### 运行指定层级测试

```bash
# 仅运行单元测试
bash scripts/run_all_tests.sh --unit-only

# 仅运行集成测试
bash scripts/run_all_tests.sh --integration-only

# 仅运行系统测试
bash scripts/run_all_tests.sh --system-only
```

### 详细输出和覆盖率

```bash
# 显示详细输出
bash scripts/run_all_tests.sh --verbose

# 生成覆盖率报告（需配置覆盖率工具）
bash scripts/run_all_tests.sh --coverage
```

## 测试用例组织原则

### 单元测试 (Unit Tests)
- **目的**：测试单个类/函数的行为
- **隔离性**：使用 mock 对象隔离外部依赖
- **速度**：快速执行，通常毫秒级
- **示例**：
  - `ErrorResponseTest`: 测试错误响应构造和工具函数
  - `IdGeneratorTest`: 测试 ID 生成的长度、唯一性、字符集
  - `RetryPolicyTest`: 测试重试策略配置和延迟计算

### 集成测试 (Integration Tests)
- **目的**：测试模块间的交互
- **真实性**：使用真实组件，最小化 mock
- **场景**：完整的业务流程
- **示例**：
  - `CalculationTest`: 测试 BellhopLY 完整计算流程
  - `SchedulerWorkflowTest`: 测试 Manager 调度多 Worker 场景

### 系统测试 (System Tests)
- **目的**：端到端验证整个系统
- **环境**：模拟生产环境
- **覆盖**：从 HTTP 请求到最终结果输出
- **示例**：
  - `EndToEndTest`: 测试 HTTP + RPC + Worker + Bellhop 完整链路
  - `ManagerEndToEndTest`: 测试作业提交、调度、执行、结果导出

## 已实现的测试模块

### ✅ Common 模块 (4个测试文件)
- [x] `IdGeneratorTest.cpp` - ID 生成器测试
- [x] `ModelValidationTest.cpp` - 数据模型和状态枚举测试
- [x] `ShardPolicyTest.cpp` - 分片策略测试
- [x] `ConfigLoaderTest.cpp` - 配置加载器测试（需增强）

### ✅ Manager 模块单元测试 (3个测试文件)
- [x] `RetryPolicyTest.cpp` - 重试策略测试
- [x] `ManagerServiceTest.cpp` - Manager 服务测试（需增强）
- [x] `HighAvailabilityConfigTest.cpp` - 高可用配置测试

### ✅ Manager 模块集成测试 (6个测试文件)
- [x] `SchedulerWorkflowTest.cpp` - 调度流程集成测试
- [x] `CancelFlowTest.cpp` - 取消作业流程集成测试
- [x] `ManagerHttpServiceTest.cpp` - HTTP API 集成测试
- [x] `RestfulRoutingTest.cpp` - 路由配置测试
- [x] `CircuitBreakerTest.cpp` - 熔断器集成测试
- [x] `BroadcastFlowTest.cpp` - 广播流程集成测试

### ✅ Manager 模块系统测试 (2个测试文件)
- [x] `ManagerEndToEndTest.cpp` - Manager 端到端系统测试
- [x] `HighAvailabilityEndToEndTest.cpp` - 高可用端到端测试

### ✅ Worker 模块 (2个单元测试 + 1个集成测试)
- [x] `BellhopAdapterTest.cpp` - Bellhop 适配器单元测试
- [x] `WorkerRuntimeTest.cpp` - Worker 运行时单元测试（需增强）
- [x] `WorkerExecutionTest.cpp` - Worker 执行流程集成测试

### ✅ Bellhop 算法模块 (4个测试文件)
- [x] `InterfaceTest.cpp` - bhc_interface API 单元测试
- [x] `ParamsTest.cpp` - 参数验证单元测试
- [x] `CalculationTest.cpp` - 完整计算流程集成测试
- [x] `EndToEndTest.cpp` - 端到端系统测试

## 待补充的测试模块

### ⏳ Manager 核心组件测试 (待创建)
- [ ] `JobRuntimeTest.cpp` - JobRuntime 单元测试（**P0 优先级**）
- [ ] `TaskDispatcherTest.cpp` - TaskDispatcher 单元测试（**P0 优先级**）

### ⏳ Worker 核心组件测试 (待创建)
- [ ] `BrpcSchedulerClientTest.cpp` - BrpcSchedulerClient 单元测试（**P1 优先级**）

## Fixtures 使用说明

### 命名规范
- **目的_场景.json**: 例如 `valid_coherent_tl.json`
- **目的**: valid/invalid/missing/wrong
- **场景**: 具体的测试场景描述

### 数据覆盖
- ✅ **正常场景**: 有效的配置和输入
- ✅ **异常场景**: 缺失字段、类型错误、越界值
- ✅ **边界场景**: 最小值、最大值、空值

### 现有 Fixtures
- `bellhop/fixtures/`: BellhopLY 测试配置（已有）
  - `test.env.json` - 测试环境配置
  - `arrivals.json` - 到达结构计算配置
  - `coherent_tl.json` - 相干 TL 计算配置
  - `simple_ray.json` - 简单射线追踪配置
  - `test.env` - 环境文件示例

## 测试覆盖率目标

| 模块 | 单元测试覆盖率 | 集成测试覆盖率 | 系统测试覆盖率 |
|------|---------------|---------------|---------------|
| Common | ≥ 80% | N/A | N/A |
| Manager | ≥ 80% | ≥ 60% | ≥ 90% |
| Worker | ≥ 80% | ≥ 60% | N/A |
| HTTP | N/A | ≥ 70% | ≥ 90% |
| Bellhop | ≥ 80% | ≥ 70% | ≥ 90% |

## 测试开发规范

### 1. 测试独立性
- 每个测试用例独立运行，不依赖执行顺序
- 使用 `SetUp()` 和 `TearDown()` 管理测试资源
- 避免测试间共享状态

### 2. 命名规范
```cpp
// 格式：TEST(TestSuiteName, TestCaseName_Scenario)
TEST(ErrorResponseTest, BuildOkResponse_WithRequestId) {
    // 测试代码
}
```

### 3. 断言使用
- 使用 `EXPECT_*` 进行非致命断言
- 使用 `ASSERT_*` 进行致命断言（失败后停止执行）
- 添加错误消息：`EXPECT_EQ(a, b) << "Custom error message"`

### 4. 资源清理
- 测试结束后清理临时文件
- 关闭打开的连接和句柄
- 重置全局状态

### 5. 注释说明
- 为复杂的测试逻辑添加注释
- 说明测试意图和验证点
- 记录边界条件和特殊场景

## 后续工作计划

### P0 优先级（核心功能）
1. ✅ Common 模块单元测试
2. ⏳ **JobRuntime 单元测试** - 核心组件，需补充
3. ⏳ **TaskDispatcher 单元测试** - 核心组件，需补充

### P1 优先级（完整性）
4. ⏳ BrpcSchedulerClient 单元测试
5. ⏳ 增强 ConfigLoaderTest 测试用例
6. ⏳ 增强 WorkerRuntimeTest 测试用例
7. ⏳ 增强 ManagerServiceTest 测试用例

### P2 优先级（优化完善）
8. ⏳ 测试覆盖率报告配置
9. ⏳ 测试 Fixtures 完善
10. ⏳ 性能回归测试

## 贡献指南

### 添加新测试
1. 在对应模块目录下创建测试文件
2. 编写测试用例，遵循命名规范
3. 更新 CMakeLists.txt 注册新测试
4. 更新本文档记录新测试

### 测试审查清单
- [ ] 测试用例命名清晰
- [ ] 断言充分且有意义
- [ ] 包含正常、异常、边界场景
- [ ] 测试独立且可重复
- [ ] 资源正确清理
- [ ] 注释说明充分

## 参考资料

- [Google Test 文档](https://google.github.io/googletest/)
- [测试金字塔原则](https://martinfowler.com/articles/practical-test-pyramid.html)
- [实施状态报告](IMPLEMENTATION_STATUS.md)
