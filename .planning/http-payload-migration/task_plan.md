# HTTP 插件载荷迁移计划

## 目标
为同步和异步作业新增 `/api/dcp/v1/plugins/*/jobs/{calculate|submit}` 原始 body 入口，保留旧 envelope 入口，删除 `PayloadNormalizer`，并确保迁移差异只存在于 MasterHttpGateway。

## 当前阶段
阶段 4（完成）

## 阶段

### 阶段 1：锁定行为与测试 seam
- [x] 核对 Gateway、路由、现有 HTTP 测试和 brpc wildcard 行为
- [x] 明确新旧入口接受矩阵与 RPC 不变量
- **状态：** completed

### 阶段 2：TDD 实现双入口
- [x] 先增加公开 HTTP seam 的失败测试
- [x] 新增同步、异步 raw-body 路由与解析
- [x] 旧 envelope 改为 Gateway 单次解析
- [x] 删除 PayloadNormalizer 及构建引用
- **状态：** completed

### 阶段 3：文档、格式化与验证
- [x] 更新 HTTP 文档和调用示例
- [x] clang-format 格式化修改的 C++ 文件
- [x] 运行定向测试、完整构建和完整测试
- **状态：** completed

### 阶段 4：代码审查与提交
- [x] 使用 code-review 技能完成 Standards 与 Spec 审查
- [x] 修复本任务范围内发现并复验
- [x] 仅暂存本任务文件并使用中文规范提交
- **状态：** completed

## 范围边界
- 纳入：Master HTTP Gateway、路由、相关 CMake、HTTP 测试和文档。
- 不纳入：JobManager、Master-Worker/Worker-Plugin 协议、Worker、Plugin 业务解析和响应 JSON 改造。
- 保留：旧 `/jobs/calculate`、`/jobs/submit` envelope 入口和 protobuf RPC 行为。

## 已确认决策
| 决策 | 理由 |
|------|------|
| 新入口 body 必须为 JSON object，允许 `{}` | 用户明确要求 |
| 新入口转发原始 HTTP body | Master/Worker 不感知插件输入 |
| 旧入口只在 Gateway 解析 envelope | 兼容复杂性不向下游扩散 |
| 同步、异步同时迁移 | 删除 Normalizer 的必要条件 |

## 遇到的错误
| 错误 | 尝试次数 | 解决方案 |
|------|---------:|---------|
| 无 | 0 | — |
