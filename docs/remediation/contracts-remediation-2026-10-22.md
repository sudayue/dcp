# contracts 模块合同与实现整改

## 目标、基线与边界

四项合同整改和五项实现优化均已完成：失败码与回执构造约束、活动许可失败类型、版本规则测试，
以及能力查询、身份字符串构造、头文件依赖、字段判等和启用项去重。保持 C++17、现有依赖、
HTTP v4/RPC v13、Model ABI、正文所有权及执行生命周期语义，实施验证阶段未执行提交、部署或发布。

本计划于 2026-10-22 启动，2026-10-23 完成验证。实施基线为 `45aa35b576a9a73b05c1a509cb1373a456a85bce`。
工作区已有平台、节点、HTTP、测试和现行文档修改；初始差异、80 个相关文件的副本及 SHA-256 存于
`build/verification/contracts-remediation-20261022/initial-worktree.patch`、`initial-status.txt`、
`baseline.json` 和 `before/`。新增版本目标需要同步依赖守卫及其合同断言，另在编辑前补存两个脚本的快照；
ExecutionCodecTest 原先干净，原始快照从初始 HEAD 对象补录，其直接依赖与静态诊断修正一并纳入本轮差异。
验收期间共享工作区由其他工作提交推进到 `94b1a901`，本轮实施验证阶段未执行 Git 提交；该提交包含节点目录头的直接版本 include，
其余相关内容与实施前快照一致，测试源码摘要保持。本轮独立差异、最终摘要和未涉及的已有修改核验分别见 `task-diff.patch`、`final-sha256.json` 和
`preserved-initial-files.json`；已有修改未回退或覆盖。

## 阶段结果

1. **构造约束与版本规则：完成。** `ExecutionFailure::Create` 显式接受全部 11 个合法失败码，
   拒绝成功码、未知状态码和未知事实；回执操作名限制为 1～128 字节。新增回归先在原实现上出现
   两项失败，再由同一目标验证修复。新增 `PluginVersionTest.cpp` 和独立测试目标，覆盖简写、前缀、
   预发布、构建标记、超宽数字、128/129 字节及合法版本集合的排序性质。依赖守卫同时覆盖新目标。
2. **活动许可类型：完成。** `ExecutionActivityError` 只组合失败值和说明，活动结果不再接纳
   `ExecutionOutcome` 或业务成功正文。节点、RPC、传输、宿主及测试消费者同步迁移；运行时只消费
   许可状态，无须增加中间转换。错误码、说明、诊断、外部码、事实和原序号恢复均由回归覆盖。
3. **局部实现：完成。** 已校验广告成功查询仅扫描启用表；Model 身份预检查总长度、一次预留，
   追加完整类型后原地转小写；清理公共头的版本和未用标准库依赖，两个非简单 TaskReport 方法移入实现；
   注册值逐字段判等；以发布操作下标和固定容量访问标记去重启用项。完整合同先校验，保证下标有界。
   不增加持久状态、缓存、运行时依赖或通用抽象。

## 验证记录

以下命令在仓库根目录执行。日志和精确参数 JSON 均位于 `build/verification/contracts-remediation-20261022/`。
网络测试使用独立 user/network 命名空间，仅开启 loopback 后撤销 capabilities，不占用用户现有服务端口。

| 实际命令及范围 | 结果与证据 |
|---|---|
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py release --regex '^dcp_contracts_execution_contract_test$' -- --parallel 1` | 原实现 11 项用例中 2 项失败；修复后同一目标 11/11。`stage1-red.log`、`stage1-green.log` |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py release --suite contracts -- --parallel 2` | 新目标注册后明确重选并运行 3/3；`contracts-with-version.log`。最初仅选择旧目录中的两项，不作为新增版本测试的完成证据 |
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh debug` 及 `release` | 两模式生产构建通过，155.61/114.43 秒；`debug-build`、`release-build` 的 JSON/log。静态清理后再次正式增量构建通过，见 `*-build-final` |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py <mode> --suite contracts --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 2` | Debug、Release 各 93/93；含编译 251.98/426.05 秒，CTest 110.40/100.30 秒；`*-six-suites.json/log` 包含完整隔离命令 |
| `run_tests.py <mode> --regex '^(dcp_contracts_.*\|dcp_platform_execution_service_test\|dcp_transport_task_invocation_client_test\|dcp_plugin_unified_execution_test\|dcp_scripts_target_dependencies_test)$' -- --parallel 2` | 静态诊断局部修正后，两模式重编直接消费者，各 7/7；`*-affected-recheck.json/log` |
| `cmake --build build/<mode> --parallel 2`；`run_tests.py <mode> --regex '^(dcp_contracts_.*\|dcp_model_.*\|dcp_plugin_identity_resolver_test)$' -- --parallel 2` | 微基准引出的字符串修正后，两模式三个生产程序增量构建通过，直接消费者各 8/8；`*-identity-build-final`、`*-identity-recheck` |
| `run_tests.py <mode> --regex '^dcp_transport_execution_codec_test$' -- --parallel 1` | Codec 测试的静态诊断修正后，两模式各 1/1；`*-codec-recheck.json/log` |
| `python3 scripts/verify.py format <本轮22个手写文件>`；限定文件 `git diff --check` | 通过；`format-final.json/log`、`diff-check-final.log` |
| `python3 scripts/verify.py tidy --mode release <17个相关编译单元>`，另补查 Codec 测试单元 | 合计检查 18 个相关编译单元。首轮 24 处阻断，记录于 `tidy.json/log`。复用已检查的 optional 引用、显式测试失败分支后，6 个受影响单元复验通过；补查 ExecutionCodecTest 发现同类 24 处测试诊断，限定文件修正后复验通过；字符串修正的单单元再次通过。`tidy-recheck.json/log`、`identity-tidy.json/log`、`codec-include-tidy*.json/log` |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>` | 两模式生产禁链、源码归属、实际头闭包、核心测试链接及动态库检查通过；`*-dependencies-final.json/log` |
| `python3 test/scripts/test_target_dependencies.py`；上述 7 项正式复验中的架构守卫目标 | 41 个脚本合同用例通过，新增版本目标纳入独立核心测试闭包 |

静态诊断修正保持业务行为：在同一锁内复用已检查的许可引用，快照只调用一次 optional getter；
测试用显式失败分支建立取值前提。刻意构造未知枚举的测试使用准确的单行 NOLINT 说明，
不关闭生产检查或全局告警。首轮失败日志保留，提示级命名、复杂度和拷贝诊断没有冒充零告警。

## 微基准与取舍

固定 g++ 15.2、C++17、`-O3 -DNDEBUG -fno-lto`；1/8/64 项操作及长身份字符串，共 38 个场景。
双方独立进程各预热两次、交错测量七轮；所有结果指纹一致。输入构造和输出在统计区外，
耗时包含局部函数调用及返回对象销毁，分配使用独立循环计数。
完整中位数、范围、源码和脚本摘要、原始样本及重放命令见 `benchmark/comparison.json`、`comparison.md`。

| 代表场景 | 整改前 → 最终实现，中位数 ns/次 | 动态分配/次 |
|---|---:|---:|
| 64 项末项命中 | 281.20 → 151.91 | 0 → 0 |
| 64 项有效广告校验 | 10244.44 → 7806.70 | 128 → 64 |
| 128 字节长类型身份 | 67.30 → 48.96 | 3 → 1 |
| 128 字节长数字身份 | 73.88 → 31.84 | 2 → 1 |
| 64 项操作不存在 | 145.26 → 298.73 | 0 → 0 |
| 64 项操作未启用 | 281.82 → 307.43 | 0 → 0 |
| 全零 ID 拒绝 | 49.20 → 64.38 | 0 → 0 |

成功查询避免重复扫描；不存在操作需先扫描启用表再扫描完整表，因此该失败路径约慢一倍，
未启用及部分拒绝输入也有局部退化。保留完整失败分类、不增加索引或状态，以成功调用和分配减少为本轮取舍。
这组微基准未固定 CPU 频率或核心，不能外推为全面或端到端加速，较小变化不作为加速证据。

首轮逐字符 push_back 的长类型构造虽然分配 3→1，却由 67.51 ns 退化到 87.70 ns；
改为整段追加后原地归一化，最终为 48.96 ns，消除了这项可避免的有效输入退化。
原始候选、编译产物和结果保留在 `benchmark/comparison-initial.*` 及 `snapshots/after-initial/`。

## 交付边界

实现、生产与测试消费者、模块 README、现行架构及验证记录已同步，九项整改均完成。
验证覆盖上述六集合及定向脚本守卫，不等同于全仓测试、Sanitizer、TSan、aarch64 实机或部署验证。
性能取舍如上，不把仍较慢的失败路径列为性能改善。实施验证阶段未执行提交、部署或发布。
