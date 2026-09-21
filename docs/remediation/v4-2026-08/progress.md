# DCP 中优先级整改：进度日志

> 会话日志与验证记录。计划见 task_plan.md，事实定位见 findings.md。

## 会话 2026-08-23（一）：审查 + 高优先级整改（已全部完成）

**审查**：四路并行探索（Master/Worker 运行层、common/plugins 基础设施、构建系统、测试与文档），
输出全量审查报告；问题编号体系 H/M/I/E/T 由此建立。

**高优先级整改结果（全部在 2.2.0 分支）**：

| 提交 | 内容 | 验证 |
|------|------|------|
| dad36f4 | H-1 PluginDirectory 五表→单主表+RR 游标，结构性修复 endpoint 归属残留 | worker 10/10，全量 53/53 |
| aae2f1e | H-2 北向 HTTP 线程池配置化(32) + 同步计算在途上限(16) | 全量 53/53 |
| d2c22b0 | 北向并发模型演进备忘（bthread 化方向，docs/northbound-concurrency-evolution.md） | — |
| 1c4d407 | H-4 删除孤儿 .gitmodules（submodule 从未注册） | — |
| a7e26e8 | H-5 VERSION→2.2.0、release-notes-2.2.0、文档死链/Schema 表述修正、工作日志归档 docs/remediation/v3 | 构建通过 |
| 8ee3e19 | H-7 形式化测试合并增强（暴露原断言连状态机输出都没验证）、删 17 孤儿夹具、删 StructJson（净 -888 行） | 全量 53/53 |
| 5e8dc92 | H-3 ubuntu 镜像移出跟踪（历史重写留待团队协调） | — |
| 91d3d23 | H-6 PluginHostAppBase 基类抽取、verify 输出合同单点化、resolver 独立库（双宿主 220/246 行 → 60/100 行差异代码） | 全量 53/53 |

**关键决策记录**：
1. 任务分发维持推模式（同步 RPC 语义 + route_key 亲和 + 离线部署约束），不做发布订阅
2. 异步 job 拉模式改造暂缓，决策依据三问（量级/可靠性/时长方差）待业务输入
3. bthread 化北向记入演进备忘，触发条件为同步在途 >500~1000
4. H-3 的 filter-repo 历史重写需团队协调窗口，未执行

## 会话 2026-08-23（二）：中优先级整改规划

- 创建 task_plan.md（P1~P6 六阶段）/ findings.md（M/I/E/T 全量定位 + 经验教训）/ progress.md（本文件）
- 排序原则：工程卫生先行建立 CI 保护 → 行为缺陷 → 性能（先测量）→ 结构性重构（影响面最大放后）→ 清理 → 补测试
- 各阶段验收标准写入 task_plan.md 对应阶段小节

### P1 待办快照
- [ ] E-1a CI 触发分支扩展 2.2.*
- [ ] E-1b lint find 括号修复
- [ ] E-2 /conan/ gitignore 规则精确化
- [ ] E-4 单测固定 /tmp db 改 pid 后缀

### 测试结果记录

| 阶段 | 命令 | 结果 |
|------|------|------|
| （基线）H-6 完成后 | ./scripts/run_tests.sh | 53/53 PASS |
