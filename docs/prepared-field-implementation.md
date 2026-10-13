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

阶段 4 的 Global/Scjs 调用端没有改动或验收；本轮未做 Release 全量、ASan/UBSan 全目标、TSan、ARM 实机或多机器实网验证，也未部署、发布或提交。旧验证记录不作为本轮通过证据。

本阶段暂存快照验证：独立暂存快照配置并构建 dcp_platform/dcp_acoustic/dcp_model 成功；通过 run_tests.sh 的 acoustic 集合 9/9（33.09 秒），包括 combined、control/execution、多节点 HTTP、快照、池/取消与 BTL1；stage4-config/build/tests.log。阶段3额外 execution_instance 的已知间歇停机超时仍保留失败记录。
