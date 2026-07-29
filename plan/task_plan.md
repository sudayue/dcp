# DCP Model 插件与插件数据库整改执行计划

## 1. 目标

将 Model 插件身份来源从外部 PROPOGATION.json 动态匹配切换为 DCP 自主管理的 `data/plugin.db`；
Model 插件启动前只读解析统一 `plugin_id > 0`，并以 plugin_id 完成 Worker 注册、Master 快照与模型展示。

**权威方案文档**：`docs/DCP_Model插件与插件数据库整体整改可执行计划.md`（任务 ID、测试矩阵、
验收清单以该文档为准，本文件只跟踪执行状态与关键决策）。

## 2. 基线

- 源码分支：`2.1.1`
- 基线提交：`51c780a`（package.sh 更新）+ `d554927`（更新 PROPOGATION.json 为最新 catalog）
- catalog：`config/PROPOGATION.json`，14 条 models，其中 id=14 为测试占桩；正式基线 13 条（id 1-13）
- 已验证：`docs/model_info/` 下 13 个模型包与 catalog id 1-13 按 6 字段语义全部匹配成功

## 3. 已确认决策

| 编号 | 决策 |
| --- | --- |
| D-01~D-12 | 见方案文档 §1.1（命名、双库职责、范围边界） |
| R-01 | 基线数据以当前 catalog 为准（13 条正式，剔除 id=14 占桩）；ID 全量重映射，不兼容历史旧 ID |
| R-02 | Normalizer 归属 ModelRegistry：trim、版本去前导 V/v、多值列表取首元素、name 不做大小写折叠；Resolve 与 --verify 共用 |
| R-03 | ModelLoader 暴露独立 ModelPackageInfo；identityVersion 来自 model_version，runtimeVersion 来自 version |
| R-04 | dcp-plugins 白名单放行 verify；dcpctl 本期不新增动词，verify 经 `dcp-plugins verify` 直达 |
| R-05 | Phase 2 仅实现 dcp_model_host `--verify` 单模型接口；Phase 5 的 dcp-model-ctl 负责遍历和汇总 |
| R-06 | 行宽约定：120 列才换行（C++ 已有 .clang-format 120；SQL/Python/脚本同样适用） |
| R-07 | `adfdbad` 后续整改使用独立小提交，不 amend，不把未提交的 Phase 4/5 文件混入 Phase 2 收口 |
| R-08 | Phase 2 完成必须同时满足 REG-05 六字段差异矩阵和 HOST-01 真实 Worker 注册验收 |
| R-09 | ModelLoader 深模块拆分属于 Phase 2R 的 P1 维护性工作，先用现有行为测试锁定契约，再做纯重构 |

## 4. 阶段状态

| 阶段 | 主题 | 状态 |
| --- | --- | --- |
| Phase 0 | 基线冻结与诊断（DCP-PDB-0001~0003） | 本地完成；生产采集待回填 |
| Phase 1 | 数据库基线与打包生成（0101~0105） | 完成 |
| Phase 1R | 评审整改与阶段收口 | 完成 |
| Phase 1R.1 | `adfdbad` 提交后规范补漏 | 完成 |
| Phase 2 | ModelHost 与 ModelRegistry（0201~0207） | 完成（含 REG-05 与 HOST-01） |
| Phase 2R | ModelLoader 深模块拆分 | 完成 |
| Phase 3 | 协议与全链路 plugin_id（0301~0305） | 完成 |
| Phase 4 | plugin_runtime.db 整改（0401~0405） | 完成 |
| Phase 5 | 打包部署与目录收口（0501~0507） | 完成 |
| Phase 6 | 完整测试与历史清理（0601~0606） | 完成 |
| Phase 7 | 外部 Catalog 边界修复与默认配置精简 | 完成 |
| Phase 8 | 旧 HTTP 同步计算参数兼容 | 完成 |
| Phase 9 | 安装前缀与遗留卸载修复 | 完成 |
| Phase 10 | dcpctl 注册态 plugin_id 展示 | 完成 |

> 每 Phase 完成标准、建议提交拆分见方案文档 §10、§10.1；阶段测试门槛见 §11.3。
> 每 Phase 必须：构建通过（`./scripts/build.sh`）、全量测试通过（`./scripts/run_tests.sh`）、clang-format、无新增警告。

## 4.1 Phase 1R - 评审整改与阶段收口

1. 修正数据库生成器的固定数量与 ID 全集校验，并增加失败测试。
2. 修复 ModelHost 重命名后的 CMake 测试路径，恢复可构建状态。
3. 收敛 ModelRegistry 的 SQLite RAII/错误模型，捕获模型 JSON 类型错误。
4. 用注册输入结构替代九参数接口，检查 Phase 2 的 int64 到 int32 兼容边界。
5. 增加 ModelRegistry、RegistrationHelper 与 ModelHost CLI 的阶段测试。
6. 修正文档中的阶段依赖和当前状态，完成格式化、构建、全量测试与代码复审。

## 4.2 剩余问题执行顺序（2026-07-29）

### A. Phase 1R.1：提交后规范补漏（P0，单独提交）

建议提交：`fix(plugin): 修复ModelHost收口规范问题`

1. `model-manager-ctl` 删除拼接式 `PLUGIN_DB_FLAG`，直接使用 `--plugin_db "${PLUGIN_DB}"`，避免安装路径含空格时拆参。
2. 补齐直接依赖头文件：ModelLoader 的 `<cstdint>/<exception>`、ModelHostService 的 `<optional>/<utility>`、
   RegistrationHelper 的 `<utility>`；不依赖传递 include。
3. 为本次新增的 Loader、Registry、Service 内部函数补齐中文 Doxygen（`@brief/@param/@return`）。
4. 增加控制脚本参数边界测试，至少验证含空格的 plugin.db 路径作为单个 argv 传入。
5. 门禁：clang-format、`bash -n`、plugin/scripts suite、Debug 全量构建与 44 项以上全量测试。

### B. Phase 2 测试矩阵补齐（P0，测试提交）

建议提交：`test(plugin): 补齐ModelRegistry身份差异矩阵`

1. 将 REG-05 写成表驱动/参数化测试，分别修改 `identityVersion`、`functionType`、`theory`、`institution`、
   `operatingSystem`，逐项断言 `kFieldMismatch`、差异字段名、actual/baseline。
2. 增加多字段同时不匹配用例，确认一次 Resolve 返回完整差异集合而非首错即停。
3. 保留 REG-01~08 现有正向、禁用、缺库、错误 Schema、规范化测试。
4. 门禁：`dcp_model_registry_test`、plugin suite、Debug 全量构建与全量测试。

### C. HOST-01 真实 Worker 注册验收（P0，Phase 2 关闭提交）

建议提交：`test(plugin): 验证ModelHost真实Worker注册链路`

1. 新增 `ModelHostWorkerRegistrationTest` 集成测试：测试内启动真实 `PluginRegService` 和真实
   `PluginRegistry/PluginRegistrationPort`，由 brpc 监听动态端口。
2. 子进程启动真实 `dcp_model_host`，传临时 model package、只读 plugin.db、动态插件监听端口和 Worker endpoint。
3. 等待 Worker 注册目录出现实例，并断言 `route_key=model/7`、正数模型 ID、实例 UUID、算法、版本和摘要。
4. 必须经过 Worker 对 ModelHost 的反向 Handshake；仅捕获 RegisterPlugin 请求的 fake service 不算 HOST-01。
5. 终止 ModelHost 后等待 UnregisterPlugin/租约失效，确认目录不残留实例；所有进程、端口和临时目录由 RAII 清理。
6. 将测试注册到 plugin/integration suite；通过后 Phase 2 方可标记完成。

### D. ModelLoader 深模块拆分（P1，Phase 2R）

建议拆为两个纯重构提交，不改变 CLI、JSON 或 ABI 契约：

1. `refactor(plugin): 分离模型包解析与动态库加载`
   - `ModelPackageParser`：仅负责 JSON 字段和限制解析。
   - `SharedLibraryHandle`：仅负责 `<model>/lib` 路径约束、ELF 预检、dlopen/dlsym 和句柄 RAII。
2. `refactor(plugin): 收敛模型执行与并发控制`
   - `ModelLoader` 只组合已解析元数据、ABI 调用和执行容量控制。
   - 保留现有 ModelLoader 行为测试；按用户要求，新增扩展测试推迟到业务 Phase 完成后统一处理。
3. 门禁：公共接口参数不增加，`ModelHostMain` 不感知 dlopen/ELF 细节，既有 loader/CLI 测试全部保持通过。

### E. 未提交 Phase 4/5 工作区修改的处理（P0，按阶段隔离）

1. 暂不提交当前 `.gitignore`、`config/dcp.yaml`、Docker、install/stop、dev 脚本修改。
2. Phase 3 完成协议 `plugin_id` 改造后，再执行 Phase 4 的 `config/dcp.yaml` 运行库改名。
3. Phase 4 完成后，对当前 Docker/deploy/dev 修改逐文件重放到 Phase 5 目标目录 `plugins/models/`；禁止保留
   `plugins/model_manager/`、`model-manager-ctl` 等过渡命名。
4. Phase 5 必须同时完成 0501~0507，不能只改二进制名：包括 dcp-model-ctl verify、明确 Worker endpoint、
   plugin.db 升级保护、代理白名单、旧目录清理和文档更新。
5. Phase 6 增加 PACKAGE-01~04、INSTALL-01~03、Standalone/Distributed 冒烟及历史关键词扫描后再发布。

## 5. 范围边界（违者停止并请示）

- 不实现模型新增/卸载/启停/import/export API；不实现 ZIP 管理；不动 PROPOGATION 拼写。
- 正式包排除源码插件与 demo_model。
- plugin.db 当前正式 Schema 为 v2；v1 显式拒绝并要求部署前离线迁移，不在本阶段实现迁移框架。
- 额外发现的问题先记录到 findings.md，由用户确认后再处理。

## 6. 遇到的错误

| 错误 | 尝试次数 | 解决方案 |
| --- | --- | --- |
| e2e 冒烟相对路径失败：`build/debug/src/master/dcp_master: No such file or directory`（脚本 cd 到 RUNTIME_ROOT 后相对 --build-dir 失效；standalone 同样原因静默 exit=1） | 1 | 传绝对路径 `--build-dir "$PWD/build/debug"` 重跑 |
| Phase 2 重命名后 CMake 仍引用 `src/plugins/ModelManager/Loader/ModelLoader.cpp` | 1 | Phase 1R 更新测试目标到 ModelHost，并补齐新公共接口测试 |
| 清理 ModelHostService 未使用成员时补丁受格式化后上下文变化影响 | 2 | 缩小补丁上下文后应用 |
| plugin suite 中 RegistrationSessionTest 两例无法监听 `127.0.0.1:0`，同测试稍早通过 | 1 | 单独重跑并检查残留进程/测试隔离；不重复整套命令 |
| 新增 ModelLoader 安全测试的 JSON fixture 多写一个引号，导致用例在路径校验前失败 | 1 | 修正 fixture 后重跑，确认绝对路径、符号链接越界和环境恢复均实际命中目标分支 |
| HOST-01 子进程守卫声明删除复制构造后不再隐式生成默认构造函数 | 1 | 显式声明 `ScopedChildProcess() = default` 后重新构建 |
| brpc Server 不接受 `127.0.0.1:0` 作为动态监听地址 | 1 | 复用测试端口分配器获取显式端口后启动 Worker 注册服务 |
| Phase 3 全量回归中旧夹具仍使用 `model/0` 或与 plugin_id 不一致的 route_key | 1 | 将既有夹具同步为正数 plugin_id 与 `model/<plugin_id>`，不新增测试目标 |
| Phase 5 首次构建树安装覆盖了显式 `--build-type debug`，误选 release | 1 | 增加显式参数标记，并补充 `--mode` 以分别验证 Standalone/Distributed |
| Phase 5 首次全量回归仍引用已重命名的 model-manager-ctl 测试路径 | 1 | 同步重命名既有测试及 CTest 目标，不新增测试套件 |
| 临时包校验在包目录使用了仓库相对 tar 路径 | 1 | 回到仓库工作目录解压后继续校验，未改变业务实现 |
| 最终 Standalone E2E 首次运行固定端口被占用 | 1 | Standalone E2E 改为运行时分配回环端口，真实 ModelHost 链路通过 |
| Python unittest 模块路径被标准库 `test` 包遮蔽，无法导入 `test.scripts` | 1 | 改用测试脚本路径和类方法直接运行 |
| 卸载临时安装时无条件删除其他安装的全局 dcpctl 软链 | 1 | 仅在软链目标属于当前待卸载目录时删除 |
| 直接运行完整发布测试时沙箱禁止创建 socket | 1 | 不修改业务；使用项目标准全量测试门禁复核 |

## 7. Phase 6 收口结论（2026-07-29）

1. PACKAGE-01~04、INSTALL-01~03 已纳入既有 scripts 发布验收：两种模式正式包内容、安装、升级保库及
   Standalone 首次启动生成 `plugin_runtime.db` 均通过。
2. Standalone E2E 使用真实 ModelHost 验证已知模型注册与未知模型隔离；Distributed E2E 验证真实 ModelHost
   经 Worker 上报 Master，并在 Worker 重启后自动重新注册。
3. `dcp-model-ctl verify` 已验证遍历 installed 模型并执行离线预检；正式运行目录历史身份与旧目录关键词扫描通过。
4. 终审问题已关闭：运行库表探测区分“不存在”和 SQLite 查询错误；控制脚本逐 argv 核验 PID 对应的
   ModelHost、模型目录和 supervisor，避免 PID 复用误停无关进程。

## 8. 插件术语终审结论（2026-07-29）

1. 正式代码、协议、数据库、配置与文档只使用 `plugin_id`、`route_key`、`instance_id` 表达插件身份域概念。
2. `PluginRouteIdentity` 已改为描述并发条件状态的 `PluginInstanceSnapshot`；模型版本字段改为 `modelVersion`，
   不再制造额外身份别名。
3. plugin.db 提升为 Schema v2；ModelRegistry 明确拒绝 v1，发布说明要求部署前离线迁移。
4. 术语门禁、Debug 构建和全量 47 项测试均通过，本计划完成。

## 9. Phase 7 外部 Catalog 边界与配置模板（2026-07-29）

1. 将 `config/PROPOGATION.json` 精确恢复到外部提交 `d554927` 的字段格式，不再修改外部契约。
2. `plugin.db` 继续只由已审核的 `plugin_data.sql` 生成；测试不要求外部 Catalog 使用 DCP 内部字段名。
3. `config/dcp.yaml` 只展示用户常用的网络、并发和日志项；高级参数继续使用代码默认值，加载能力保留。
4. 执行配置单测、脚本测试、构建与全量回归后提交。

## 10. Phase 8 旧 HTTP 同步计算参数兼容（2026-07-29）

1. 恢复 `POST /api/dcp/v1/jobs/calculate` 映射，接受旧顶层数值 `id`。
2. `id` 仅在 HTTP Adapter 边界解释为 `plugin_id` 兼容别名，通过实时模型索引解析 `route_key` 后剥离。
3. 复用现有同步计算链路；更新既有 HTTP 集成测试与正式接口文档，不扩展测试框架。
4. 完成 clang-format、构建、全量测试和双轴代码复审后独立提交。

## 11. Phase 9 安装前缀与遗留卸载修复（2026-07-29）

1. `--prefix` 恢复为父前缀语义：`/opt` 安装到 `/opt/dcp`；显式 `/opt/dcp` 保持兼容。
2. 更新既有正式包安装验收，锁定父前缀下不得直接出现 DCP 的 `bin/conf/lib`。
3. 给出当前错误铺到 `/opt` 的精确卸载步骤，严禁删除 `/opt` 或影响 `/opt/containerd`。
4. 完成脚本语法、安装验收、全量构建测试、双轴复审与独立提交。

## 12. Phase 10 dcpctl 注册态 plugin_id 展示（2026-07-29）

1. `dcpctl status` 与 `dcpctl status plugins` 的插件表增加 `PLUGINID` 列。
2. 按当前进程的 `instance_id` 与监听端口读取 `plugin_runtime.db` 中成功注册的 `plugin_id`；无注册记录时显示 `-`。
3. 更新既有控制脚本回归测试，不新增测试框架。
4. 完成脚本语法、针对性测试、全量构建测试、双轴复审与独立提交。
