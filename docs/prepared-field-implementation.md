# Bellhop 已准备断面实施记录

本轮授权范围为 DCP 协议、外部受控原核和插件（阶段 1–3）。Global 只读，调用端 HTTP 接入为后续阶段 4。
新公开操作 `dcp.acoustic/solve_prepared_field` 接收原物理 JSON，返回 BTL1 二进制完整二维 TL。
原环境读取、观测、来源回退和最终合成由原 CalTL/Scjs 负责；RAM/KRAKENC 不迁移。

## 实施与验收

- [x] BTL1 STL codec、公共 Binary 枚举、HTTP/RPC/投影及消费者回归。
- [x] 固定源码快照、校验清单、构建副本补丁、内存入口、常驻线程池、取消/异常/实际释放。
- [x] 插件单公开 Compute 操作、工作预算、异步原始 JSON 快照、阶段耗时和有界后台资源排空。
- [x] combined、control/execution 和多节点 HTTP 验证、安装消费者和当前原核科学夹具。
- [x] 更新架构、接口、配置、构建职责和依赖门禁；版本 6.0.0。
- [ ] 后续阶段 4：Global 内存入口、有界方位并发、Scjs 完整业务兼容（本轮不实施）。

## 固定约定

BTL1 为 32 字节小端头加深度主序 IEEE754 double64；不增加业务 Proto 或 SDK。
客户端单次调用同步，跨方位窗口默认 4；插件 max_running=1、常驻 solver_threads=1（允许 1–8）。
原物理 JSON 字段和 fixed-six 精度保持，计算不依赖调试 JSON 文件。
输入 60 MiB、结果 32 MiB、400 万格、工作预算 256 MiB；调试快照队列 64 MiB、磁盘 1 GiB、保留 1 小时。
保留 POST 202/查询/下载/取消；先记录阶段耗时，不加入短等待、批量或性能门槛。
取消/期限通知不证明实际退出，失败排空保留整代资源；不回退或自动重提未知执行。

## 验证证据

本轮 DCP 阶段 1–3 的实际验证：

- `./scripts/build.sh debug`：通过；Conan 离线依赖、CMake 配置和完整 Debug 构建成功，固定快照校验 52 个文件。
- `ctest --test-dir build/debug --output-on-failure --parallel 1 -R '^(dcp_contracts_(execution_contract|plugin_contract)_test|dcp_transport_execution_codec_test|dcp_platform_(projection_runtime_db|execution_instance|execution_service|job_task_coordinator|execution_lifecycle|application_combined_lifecycle|execution_wire_contract)_test|dcp_prepared_field_.*_test)$'`：19/19 通过，覆盖 BTL1/Binary、插件/Platform 生命周期、combined/control-execution/multi-node HTTP。
- 格式修正后的最终重建后，同范围加 5 个脚本合同再次合并复验：`ctest --test-dir build/debug --output-on-failure --parallel 1 -R '^(dcp_contracts_(execution_contract|plugin_contract)_test|dcp_transport_execution_codec_test|dcp_platform_(projection_runtime_db|execution_instance|execution_service|job_task_coordinator|execution_lifecycle|application_combined_lifecycle|execution_wire_contract)_test|dcp_prepared_field_.*_test|dcp_scripts_(verify|target_dependencies|offline_verify|run_tests_suites|prepare_fastaf_source)_test)$'`：24/24 通过。
- `ctest --test-dir build/debug -R '^dcp_prepared_field_http_multi_node_test$' --repeat until-fail:5 --output-on-failure`：5/5 连续通过。
- `ctest --test-dir build/debug -R '^dcp_scripts_component_packages_test$' --output-on-failure`：1/1 通过；安装包普通消费者测试约 92 秒。
- 脚本合同 `dcp_scripts_verify_test`、`dcp_scripts_target_dependencies_test`、`dcp_scripts_offline_verify_test`、`dcp_scripts_run_tests_suites_test`、`dcp_scripts_prepare_fastaf_source_test`：5/5 通过。
- `clang-format-18 --dry-run --Werror` 覆盖改动手写 C++，以及 `git diff --check`：通过。
- `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`：生产禁链、核心源码、实际头依赖、独立测试链接及动态库检查通过。

阶段 4 的 Global/Scjs 调用端没有改动或验收；本轮未做 Release 全量、ASan/UBSan 全目标、TSan、ARM 实机或多机器实网验证，也未部署或发布。旧验证记录不作为本轮通过证据。

## 2026-10-14 退役清理

按本轮明确要求，旧自有声学业务链直接删除，不留作科学或协议对照。删除旧模块与插件的空目录，
以及 `test/modules/acoustic`、`test/plugins/acoustic`、`test/prepared_field/reference/legacy_acoustic`、
旧分配观测辅助代码、完整业务示例与接入计划。旧 SDK 运行库安装模板和仅供旧安装消费者的环境夹具导出工具也删除。
BTL1、当前 Bellhop 原核测试、原核直调与 HTTP 字节一致性验证、独立环境模块和通用插件框架继续使用。

构建中移除两个退役对照目标，验证入口移除旧 PCHIP 隔离数据库特殊路径；依赖守卫只按当前目标
核对合法边界，并拒绝退役声学库或协议重新进入构建。目录 README、部署、ARM 与 Sanitizer 命令同步当前入口。
清理验收为重新配置后无退役目标，Debug 构建、acoustic/environment/scripts 相关回归、实际依赖检查和差异检查通过。

实际命令与结果：

- `./scripts/build.sh debug`：通过，固定快照仍校验 52 个文件；日志 `build/retired-cleanup-build.log`。
- `./scripts/run_tests.sh debug --suite acoustic --suite environment --suite scripts --list`：选择 25 项，包含 9 项当前声学、3 项环境和 13 项脚本测试，无旧声学对照。
- 同选择加 `-- --parallel 3`：25/25 通过，113.08 秒；三种 HTTP 拓扑和组件包普通消费者均通过，日志 `build/retired-cleanup-tests.log`。
- `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`：通过，日志 `build/retired-cleanup-dependencies.log`；初次误报 GTest 同步头后，将同步禁止规则限定在生产 codec，合同 36 个用例及实际依赖复验通过。
- 当前 CTest 注册无 `dcp_acoustic_*`、`dcp_reference_acoustic_*` 退役目标；现行源码、脚本及文档导航无删除路径的悬空引用，`git diff --check` 通过。

本次只清理退役文件和其引用，没有修改新 Bellhop 算法、Global 调用端或用户数据；没有新增 Release、Sanitizer、ARM 或镜像实测结论。前述阶段验证不代替本次清理验收。

## 分阶段 Git 提交与快照验证

本轮 Git 提交分为五步，与方案中的 Global 后续接入阶段区分。每步使用暂存内容生成独立源码快照，
复用已配置的 Conan Debug 工具链构建；共享文件仅暂存本轮改动，暂停的 Pimpl 重构、AGENTS 和数据缓存保留在工作区。

| Git 阶段 | 内容 | 已生成提交与实际验证 |
|---|---|---|
| 1 | Binary 全链路与 BTL1 STL codec | `998ca3cc`；协议、流、HTTP、投影和 codec 6/6 通过 |
| 2 | 固定快照、构建补丁与受控常驻池 | `abf0da1f`；原核、池和源码准备合同 3/3 通过 |
| 3 | 迟到退出回执与插件后台排空 | `d852bd9e`；执行服务、协调、宿主与 Runtime 4/4 通过 |
| 4 | 新公开操作、配置、示例与 6.0 交付 | `54caff47`；三个正式程序构建，acoustic 9/9 通过，包含三种 HTTP 拓扑 |
| 5 | 删除退役测试、工具、示例和文档 | 本段所属提交；环境/脚本 15 项通过，组件消费者单独复验 1/1 通过，实际依赖守卫通过 |

快照证据位于 `build/verification/prepared-phase-commits-pnu90c8v/` 的 `stageN-config/build/tests.log`。
阶段 3 的额外 `execution_instance` 集成检查初轮失败，独立重复第 1 轮通过、第 2 轮在
`app->Stop()` 再次超时失败；`stage3-instance-recheck.log` 保留原始输出，本轮未将其计为通过或扩大修复范围。
固定外部快照和补丁通过 `.gitattributes` 保持原始字节及上下文空白；手写代码仍执行正常空白检查。
第五阶段的初次组件包验证遇到快照的绝对 RPATH 和缺少生成工具链入口；在临时快照配置中
关闭外部缓存安装路径追加、补齐复用工具链入口后，组件消费者 1/1 通过（89.89 秒），
见 `stage5-package-final.log`。这些验证配置只位于 build 证据目录，不改变生产源码。

本阶段暂存快照验证：最终暂存快照环境/脚本 15 项通过；补齐快照安装前提后组件消费者 1/1 通过（89.89 秒），原核与 HTTP 9 项在上一阶段已通过；实际目标、头闭包、独立消费者依赖守卫通过，暂存 diff 检查通过。Pimpl 重构、AGENTS 和数据缓存未纳入提交；stage5-tests/package-final/dependencies.log。
