# HTTP 插件载荷迁移进度

## 会话：2026-07-16

### 阶段 1：锁定行为与测试 seam
- **状态：** in_progress
- 已读取 implement、tdd、codebase-design、planning-with-files-zh 与 C++ 工程规范。
- 已确认同步和异步均需新 raw-body 路由，同时保留旧 envelope 路由。
- 已确认不修改 Master/Worker/Plugin 内部载荷协议。
- 已确认使用独立 HTTP 集成测试目标，通过注入捕获执行器验证 Gateway 对外行为和下游实际载荷。
- TDD RED：新增 raw calculate 集成测试，构建通过，运行按预期以 HTTP 404 失败，证明测试能检测缺失的新路由。
- TDD GREEN：raw calculate 新路由已转发 URL plugin_id 和未经重序列化的原始 body，定向测试通过。
- TDD RED：raw submit 空对象测试按预期以 HTTP 404 失败。
- TDD GREEN：raw submit 新路由已接受 `{}` 并将其原样传给执行器。
- TDD RED/GREEN：旧 envelope string 输入先被测试证明会通过，替换为单次 object 解析后已按契约返回 400。
- 现有旧入口成功测试已确认因仍发送 string 而失败，测试构造器已迁移为 object。
- 已删除 PayloadNormalizer，实现新 raw-body 与旧 envelope 的 Gateway 单次解析，并同步更新系统测试、E2E 脚本和文档。
- 修改的 C++ 文件已执行 clang-format，两个 shell E2E 脚本通过 `bash -n`。

## 测试结果
| 测试 | 结果 | 状态 |
|------|------|------|
| `dcp_master_http_payload_migration_test --gtest_filter=*RawCalculate*` | 新路由尚未实现，按预期 404 | expected-failure |
| `dcp_master_http_payload_migration_test` | 5/5 通过 | passed |
| `dcp_master_http_service_test` | 8/8 通过 | passed |
| 定向构建 Master/Standalone/HTTP/系统测试目标 | 构建通过，无新增警告 | passed |
| `./scripts/build.sh debug` | 完整 Debug 构建通过 | passed |
| `./scripts/run_tests.sh` | 28/28 通过，259.62 秒 | passed |
| 审查修正后 `ctest -R dcp_master_http_*` | 2/2 测试目标通过，共 13 个用例 | passed |
| 审查修正后 `./scripts/run_tests.sh` | 28/28 通过，259.58 秒 | passed |

### 阶段 4：代码审查与提交
- **状态：** completed
- Standards 审查发现的 Doxygen、中文错误信息和 include 分组问题已修复。
- Spec 审查零发现，确认双入口、原始 body 透传、旧 envelope 和内部协议边界均符合要求。
- 同步/异步入口存在少量相同解析调用，评估为低级 judgement call；为避免引入更复杂的输出参数 interface，本次保持局部重复。

## 错误日志
| 时间戳 | 错误 | 尝试次数 | 解决方案 |
|--------|------|---------:|---------|
| — | 无 | 0 | — |
