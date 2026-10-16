# Bellhop 已准备断面实施记录

## 2026-10-16：fastaf 直接源码与 calculate 收敛

按已确认计划，仅修改 DCP 仓库；Global 正式源码、调用点及部署未改。

- 已完成：将现有补丁结果展开为 resources/fastaf 的 52 份直接维护源码；删除快照、摘要、补丁及配置期源码生成。
  CMake 明确编译 19 个 cpp，Debug/Release 的实际编译记录均指向维护目录；内部 50 文件与迁移基线逐字节相同。
- 已完成：只保留 JSON 对象求解入口，删除字符串重载和重复 TL 模式校验；保留物理/分配检查与既有预算公式。
- 已完成：插件常驻池及 future + TaskGroup 保留；新增跨组不互等、失败不提前完成同组其他任务的条件同步回归。
- 已完成：内部发布统一 calculate，更新合同、发现、HTTP 系统测试、Postman 示例及当前文档。
  HTTP URL、BTL1 和数值单位不变；不新增旧操作别名，不原地重写历史数据库。
- 已完成：调用端适配移至 examples/FastAcoustic，正式算法不包含 HTTP 代码；外部桥作为显式验收依赖，缺失即失败。
- 修改清单直接位于 resources/fastaf/README.md，逐文件记录问题、行为、必要性、数值影响与维护边界。

本轮构建、失败记录和验证证据在 build/verification/fastaf-consolidation/，最终结果见 verification.md 文首同名记录。
Global 正式接入、业务重试、NC/观测与 Scjs 文件全链路、生产部署、发布和提交不在本轮范围。


## 2026-10-14：公开插件调用统一同步整改（已验收）

目标：所有公开插件计算统一通过一次 `POST /api/dcp/v4/plugins/{plugin_id}/calculate` 调用，
等待完整结果发布后返回 HTTP 200 和原始结果正文；退役北向 Job 查询、结果获取及取消入口。
目录、指标和探针仍为运维接口。内部 Job、任务树、准确执行绑定、结果预留与读取租约继续承担调度和所有权。
本轮不修改 Global、物理 JSON、BTL1、外部 Model ABI、算法、内部 RPC 或无关依赖变更。

阶段：先补齐 Job 有界终态等待及通知，再统一 HTTP 路由、断连/停止取消、正文预算移交和消费者，
最后更新现行文档并验证。修改涉及 platform/job、platform/api、正式 HTTP 消费者与相关测试。
成功只返回原始业务正文与标准 HTTP 类型/长度头，不生成 DCP-* 业务响应头；内部关联只在错误 JSON 中用于诊断。
目录和详情保留完整定义。calculate 选定最高发布的显式同名 Public 合同，或唯一 Public 操作，
不按启用子集或容量猜测默认、不回退旧发布；已有 model.invoke/solve_prepared_field 与外部 ABI 保持。
不返回 202 或轮询/下载地址；旧 Job 和内部操作名 HTTP 路径均为 404。

风险与验收：完成通知不能早于完整发布；截止、断连、停止须唤醒等待并取消整树，实际退出继续单独排空；
HTTP 接纳许可覆盖等待，正文预算在输入交给 Job 后归还，结果读取租约覆盖实际发送尾部。
结果在共享 HTTP 预算内完整准备，IOBuf 持有正文、文件和准入许可至实际 socket 队列释放；
使用标准 Content-Length，不伪造它与 chunked 并存。旧 PA 独立发送计时器退出，读取准备维持固定期限，
网络交由 brpc；发送背压未退出时 Stop 可超时保留，不能提前销毁借用资源。
通过 Job 通知/竞争、HTTP 原正文/错误/断连/停止/容量、Model 两种 ABI、工作流、声学三拓扑与安装消费者验证。
按 Debug 构建和受影响套件验证，增加相关 Release 与 ASan/UBSan 生命周期检查；未执行范围据实记录。
实现、消费者、接口定义及上述限定范围验收已完成，Global 接入仍属于单独后续阶段。

本次证据位于 `build/verification/http-synchronous/`。Debug 受影响 29 项首次 20 通过，
9 项 M1 测试将“存在但未启用的公开 calculate”误判为 400；按实际合同改为 503/resource_exhausted 后
原 9 项定向复验 9/9，通过，其他 20 项未再受该断言修改影响。交付/安装及实际进程 5/5，
最后补齐完整结果准备的截止复核后，正式 Debug 重建及 API server/service 2/2 再次通过。
Release 正式构建与定向 10/10、ASan/UBSan/泄漏专项 3/3 通过；消费者隔离合同 36 场景通过。
全部改动 28 个手写 C++ 文件的 LLVM18 格式、5 个 Python AST 和差异检查通过；5 个生产 TU tidy 无阻断，
保留既有提示级诊断，不能称为零告警。具体命令、失败记录及边界见 verification.md 文首。
未执行全仓全量、ARM、TSan、多机器实网或同版本 Conan 依赖内部插桩；没有提交、部署或发布。

## 此前阶段 1–3 接入记录（异步 HTTP，历史）

以下协议调用及数字保留用于追溯，现行 HTTP 行为以文首同步整改和当前接口参考为准。

本轮授权范围为 DCP 协议、外部受控原核和插件（阶段 1–3）。Global 只读，调用端 HTTP 接入为后续阶段 4。
新公开操作 `dcp.acoustic/solve_prepared_field` 接收原物理 JSON，返回 BTL1 二进制完整二维 TL。
原环境读取、观测、来源回退和最终合成由原 CalTL/Scjs 负责；RAM/KRAKENC 不迁移。

当前代码已收敛到 `src/plugins/FastAcoustic`：DCP 不再提供 environment，`src/modules` 已删除。
私有结果值/BTL1 编码、物理请求执行、常驻池和装配归同一个插件；数值原核通过固定外部快照构建。
有界 JSON 解析及正文快照现已归公共插件框架，内部策略固定在代码；当前设计以文末最新记录为准。
下方此前实施/提交记录用于追溯，最终结构和本轮验证以文末收敛记录为准。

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
- `ctest --test-dir build/debug --output-on-failure --parallel 1 -R '^(dcp_contracts_(execution_contract|plugin_contract)_test|dcp_transport_execution_codec_test|dcp_platform_(projection_runtime_db|execution_instance|execution_service|job_task_coordinator|execution_lifecycle|application_combined_lifecycle|execution_wire_contract)_test|dcp_fast_acoustic_.*_test)$'`：19/19 通过，覆盖 BTL1/Binary、插件/Platform 生命周期、combined/control-execution/multi-node HTTP。
- 格式修正后的最终重建后，同范围加 5 个脚本合同再次合并复验：`ctest --test-dir build/debug --output-on-failure --parallel 1 -R '^(dcp_contracts_(execution_contract|plugin_contract)_test|dcp_transport_execution_codec_test|dcp_platform_(projection_runtime_db|execution_instance|execution_service|job_task_coordinator|execution_lifecycle|application_combined_lifecycle|execution_wire_contract)_test|dcp_fast_acoustic_.*_test|dcp_scripts_(verify|target_dependencies|offline_verify|run_tests_suites|prepare_fastaf_source)_test)$'`：24/24 通过。
- `ctest --test-dir build/debug -R '^dcp_fast_acoustic_http_multi_node_test$' --repeat until-fail:5 --output-on-failure`：5/5 连续通过。
- `ctest --test-dir build/debug -R '^dcp_scripts_component_packages_test$' --output-on-failure`：1/1 通过；安装包普通消费者测试约 92 秒。
- 脚本合同 `dcp_scripts_verify_test`、`dcp_scripts_target_dependencies_test`、`dcp_scripts_offline_verify_test`、`dcp_scripts_run_tests_suites_test`、`dcp_scripts_prepare_fastaf_source_test`：5/5 通过。
- `clang-format-18 --dry-run --Werror` 覆盖改动手写 C++，以及 `git diff --check`：通过。
- `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`：生产禁链、核心源码、实际头依赖、独立测试链接及动态库检查通过。

阶段 4 的 Global/Scjs 调用端没有改动或验收；本轮未做 Release 全量、ASan/UBSan 全目标、TSan、ARM 实机或多机器实网验证，也未部署或发布。旧验证记录不作为本轮通过证据。

## 2026-10-14 退役清理

按本轮明确要求，旧自有声学业务链直接删除，不留作科学或协议对照。删除旧模块与插件的空目录，
以及 `test/modules/acoustic`、`test/plugins/acoustic`、`test/FastAcoustic/reference/legacy_acoustic`、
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

## FastAcoustic 收敛与环境删除

本轮目标为删除 DCP 环境读取能力及其 NetCDF/HDF5 依赖，并将结果模块和具体插件统一命名为
FastAcoustic。最终目录只有 `src/plugins/FastAcoustic`，`src/modules` 及独立结果目标删除。
结果只保留完整 TL 值和无状态 BTL1 编码函数，归插件私有 execution；生产解码和单方法静态类删除。
执行器直接独占常驻池，删除只转发求解与排空的
BellhopSolver；实例配置、异步原文快照、阶段计时、预算和取消/截止行为保留。

实施顺序为环境与依赖删除、目录/接口/消费者收敛、现行文档与构建测试验收。
主要风险是安装/CI 的旧目标引用、线程池实际退出及 BTL1 字节兼容；通过脚本失败合同、正式执行器测试、
三拓扑 HTTP、安装普通消费者和实际依赖守卫验证。公开程序 `dcp_acoustic`、组件 `acoustic`、
插件 ID `dcp.acoustic`、操作 `solve_prepared_field`、原物理 JSON 与 BTL1 线上格式保持兼容。
固定外部快照和 Global、用户数据不修改；暂停的其他重构改动保留。
验收完成前不以旧的 25 项清理结果作为本轮通过证据。

本轮实际结果：`./scripts/build.sh debug` 通过；Conan 图中没有 NetCDF/HDF5，正式声场目标为
`dcp_fast_acoustic_plugin` 与 `dcp_fast_acoustic_core`，产物 `dcp_acoustic` 和线上身份保持兼容。
`./scripts/run_tests.sh debug --suite fast_acoustic --suite scripts -- --parallel 3` 选择并通过 22/22，
110.44 秒，包含原核/池、BTL1 黄金字节、正式执行器/快照、三拓扑 HTTP、安装消费者和 13 项脚本合同。
实际依赖守卫通过；证据为 `build/fast-acoustic-refactor-{build,tests,dependencies}.log`。
线程池、结果编码和正式执行器的 ASan/UBSan/泄漏专项 3/3 通过，0.77 秒；使用当前 Conan 工具链
重新配置 `build/asan` 并构建三个新目标，保持 detect_leaks/错误即停，仅沿用明确的 BrpcLeak.supp。
证据为 `build/fast-acoustic-refactor-asan-{config,build,tests}.log`。LLVM 18 格式和 `git diff --check` 通过。
当前 CTest 已没有 environment/prepared_field 目标；源码、构建与依赖声明已没有它们的生产入口。
本轮未验证 Release 全量、TSan、ARM 或新镜像实网；其他任务已有改动和用户缓存/数据继续保留。

## 公共输入支持与配置收紧

本轮目标为消除 FastAcoustic 中与算法无关的 JSON SAX 预留/解析及异步正文 IO 实现，并收回客户不需要
调整的内部执行策略。原代码证据为 FastAcousticExecutor 中的 JsonMemoryPreflight 和依赖完整声学配置的
FastAcousticSnapshotWriter；它们不解释物理字段，但被具体插件独占定义。实例示例曾同时暴露并发、
传输、内存、期限和快照额度，扩大了部署配置面。

第一阶段将 ParseJsonInput 和 InputSnapshotWriter 编入现有 dcp_plugin_runtime，不新增库、继承或转发层。
JSON 边界保留有界 DOM 预留、单次 DOM 构建和取消/截止；快照支持三种编码的拥有原文，复用原有有界队列、
原子发布、磁盘保留和实际停止机制。FastAcoustic 直接使用这些公共实现，保留物理输入、网格、原核池、
模型预算、BTL1 与声学阶段耗时；外部 Model ABI 不增加解析或自动快照。

第二阶段只保留 9 个 YAML 部署键：实例名、身份库、三个 endpoint、求解线程、载荷/日志/快照路径。
操作、max_running、输入/结果/工作/传输额度、期限及快照策略在代码固定，删除对应 CLI 和 YAML 读取。
旧键、未知键与 null 旧键明确失败；snapshot.directory 改为 snapshot_directory。HTTP/BTL1、公开身份、
程序名及物理请求字段保持兼容。主要风险为配置迁移、公共目标依赖和 IO 停止超时保活。

验收覆盖无声学字段的 JSON/标量/数组、容量/嵌套、两次解析中的取消；三种正文编码、原文所有权、
写入失败、队列/磁盘额度、停止超时/丢弃未开始项；固定配置拒绝、声学原核直调与三拓扑 HTTP、
Model 消费者、安装脚本与实际依赖检查。旧结果不作为本轮证据。

实际验证：

- `./scripts/build.sh debug` 退出 0，正式 Platform/FastAcoustic/Model 重建通过；
  `build/plugin-input-support-build.log`。初轮 CMake Threads 作用域与完整编码枚举告警均已修正。
- `./scripts/run_tests.sh debug --suite fast_acoustic --suite plugin_framework --suite model --suite infra --suite scripts -- --parallel 3`
  实际选择 45 项，首次 41 通过，4 项在等待旧快照日志文本时失败（144.21 秒）；
  `build/plugin-input-support-tests.log`。
- 改为公共正文快照日志断言后，`ctest --test-dir build/debug --output-on-failure --parallel 3 -R '^(dcp_fast_acoustic_http_(combined|control_execution|multi_node)_test|dcp_scripts_component_packages_test)$'`
  4/4 通过，99.03 秒；三拓扑与安装消费者最终通过，`build/plugin-input-support-http-recheck.log`。
  其余 41 项的实现与断言未再修改，不重复执行。
- 重新配置并构建 ASan/UBSan 树，保留泄漏检查、错误即停与既有 BrpcLeak.supp；
  `dcp_plugin_json_input_test`、`dcp_plugin_input_snapshot_writer_test`、`dcp_fast_acoustic_executor_test`
  3/3 通过，1.87 秒；`build/plugin-input-support-asan-{config,build,tests}.log`。
- `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 退出 0，公共框架未链接声学原核，
  实际头依赖和消费者边界通过；`build/plugin-input-support-dependencies.log`。
- LLVM 18 改动文件格式与 `git diff --check` 通过。未执行本轮 Release 全量、TSan、ARM 或多机实网。

验证期间工作区出现了另一项 Platform HTTP 实现替换。上述三拓扑和安装结果对应本轮已构建的 Platform，
不作为该并行 HTTP 重构的新源码验收；其文件、AGENTS、缓存和用户数据未覆盖。
本次只提交声学收敛与公共输入/配置精简，未部署。

提交前独立源码快照验证位于 `build/verification/fast-acoustic-commit-r61qyn__/`。
共享 CMake/文档仅取本轮改动，原 C++ HTTP 消费者和 httplib 依赖继续保留；并行 HTTP/Python 迁移不纳入本提交。
复用已配置 Conan 工具链，CMake Debug 配置与三个正式程序、原核及输入支持消费者构建均退出 0。
定向 CTest 15 项初轮 13 通过；补齐快照 build/debug 目录约定与漏取的结果/原核禁链条件后，
两项脚本复验 2/2 通过（`tests.log`、`script-recheck.log`）。实际依赖检查要求的八个独立核心消费者
补建并执行 8/8 通过，最终依赖及 LLVM18 格式退出 0（`boundary-build/tests.log`、`dependencies.log`、`format.log`）。
不扩大为并行 HTTP 重构或新 Release/ARM 验收，不修改工作区中的其他任务文件。


## 2026-10-16：FastAcoustic 三文件收敛

目标：生产源码收敛为 FastAcousticMain.cpp、FastAcousticPlugin.h/.cpp，统一
dcp::fast_acoustic_plugin 及 Descriptor/CreatePlugin/Configuration 装配接口。
Main 解析线程数和快照目录；插件内部维护执行器、固定策略、原核调用、BTL1 与实际排空。
删除重复结果类型，测试通过正式加载结果执行，不外露编码或执行器接口。

更新基线：原核已采用 FastAcousticStatus 状态返回、完整场和错误说明出参。本轮保留主动失败直接返回、
取消后池复用及失败保持原核结果的合同。原核、公共 framework、Platform 和 Global 实现不修改。
衔接 test/FastAcoustic/CMakeLists.txt 已有的旧结果测试退役改动；HTTP v4/RPC v10、calculate、BTL1、
程序名、部署配置、数值和容量策略不变；按用户追加要求提交，不部署或发布。

阶段：生产源码与构建收敛 → 正式工厂/进程测试和依赖守卫迁移 → 现行文档与 Debug/Release/Sanitizer 验证。
风险：原核状态映射遗漏、容量检查弱化、取消后的真实资源寿命、检查器旧路径失效。
验收：三个生产文件、最小接口、完整单断面行为和实际非空测试证据。
基线：正式执行器 CTest 1/1 通过（1.13 秒），依赖守卫 33 个正反例通过。
最终结构与接口：

- FastAcousticMain.cpp：CLI/YAML、默认快照目录派生、身份核验与 inspect/verify/describe_config；
  Configuration 只含 solverThreads 和 snapshotDirectory，同一线程选择交给宿主和求解池。
- FastAcousticPlugin.h：只声明 Configuration、Descriptor 和 CreatePlugin，不传播原核或框架执行实现头。
- FastAcousticPlugin.cpp：内部 Executor 独占池/快照及同步边界，保留原核状态逐项映射，直接借用
  FastAcousticLocalResult 编码 BTL1；固定额度和编码失败使用既有 ExecutorOutcome，不新增结果包装。
- CMake 只登记两个实现和一个头；测试编译同一正式实现，通过 LoadedPlugin 调用和排空；依赖守卫
  按当前装配头检查消费者，删除已退役 Result 消费者特例，保留原核与公共层禁链。
- 配置校验转为正式进程回归；单线程原核 double 位模式、BTL1 固定头及并行数值由独立测试核对，
  不再用生产编码器生成期望。未注册的旧 Result 单测文件删除，不新增测试专用生产接口。

状态：三个阶段已完成。Debug 正式构建、声学 7/7（含三种 HTTP 拓扑）、公共消费者/脚本 12/12、
实际依赖守卫、Release 执行器 1/1、独立 ASan/UBSan 执行器 1/1 均通过。
LLVM18 格式/tidy 和最终差异检查见 docs/verification.md 本次记录；提示级 GTest 宏复杂度及
既有框架诊断保留，不机械拆分。证据目录为 build/verification/fast-acoustic-three-files/。
未运行全仓全量、TSan、ARM、多机实网或正式 Global/Scjs 业务链验收。
