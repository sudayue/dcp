# Model 插件与插件数据库整改 — 进度日志

## 会话：2026-07-28（方案评审与基线确认）

- 评审《DCP_Model插件与插件数据库整体整改可执行计划.md》：逐条核实文档断言与源码一致（catalog_id 扩散、
  proto 字段、route_key 主键、ctl 推导地址错误、dcp.yaml 配置、18 条 models）。
- 提出并落实三点补齐：
  1. 基线从 54ae88b 重核至 51c780a（package.sh 有变更；发现 `_package_docs` 残留 README.txt 引用）；
  2. Normalizer 职责任务化（DCP-PDB-0203 扩展）；
  3. 新增 verify 离线预检（DCP-PDB-0207、§6.5、HOST-04、CI/发布顺序/风险表/DoD 同步）。
- 用户提供最新 catalog（V1.5 × 14 条，提交 d554927），重新验证：13/13 模型包匹配成功。
- 用户决议：id=14 为测试占桩剔除；ID 全量以当前 catalog 为准；catalog 已提交；更新计划文档。
- 文档同步 15 处（基线 13 条、ID 重映射说明、ModelPackageInfo、Normalizer 语义、dcp-plugins verify 白名单）。
- 加载 cpp-coding-standards 技能：后续 C++ 工作按仓库规范 + 技能优先级执行。
- 加载 planning-with-files-zh 技能：归档上一任务（Master 整改，已完成）规划文件至
  `plan/archive/master-refactor-2026-07/`，新建本任务规划文件。

## 当前状态

```text
方案文档：已确认 / 可执行（与 51c780a + d554927 基线一致）
Phase 0：本地完成（构建/测试/冒烟/指纹基线）；生产 plugins.db 与二进制采集待运维回填
下一步：Phase 1（数据库基线与生成，DCP-PDB-0101~0105）
```

## 验证记录

- 本阶段仅文档与调研工作，未修改源码，未运行构建/测试。
- catalog 匹配验证脚本结果见 findings.md「catalog 与模型包匹配验证」。

## Phase 0 基线（2026-07-28，HEAD=d554927）

- Debug 构建通过（exit=0，无编译警告）：`plan/baseline/build_debug_2026-07-28.log`
- 全量测试 40/40 通过（11.05s）：`plan/baseline/tests_2026-07-28.log`
- Standalone e2e 通过、分布式 http e2e 通过：`plan/baseline/e2e_smoke_2026-07-28.log`
  （首次相对路径调用失败，改用绝对路径 `--build-dir "$PWD/build/debug"` 后通过，错误已记录）
- 二进制 SHA256（debug）：dcp_master f2560075…、dcp_worker cd7d58cc…、
  dcp_standalone dbc2644b…、dcp_model_manager 6d8a4a4e…（全量见 plan/baseline/production_collection.md）
- 本地无 plugins.db；生产采集命令与判定规则已备妥：`plan/baseline/production_collection.md`
- Conan sqlite3 CLI 3.45.0 可用（需 LD_LIBRARY_PATH 指向其 lib 目录）

## Phase 1 数据库基线与生成（2026-07-28，DCP-PDB-0101~0105）

- 新增 `resources/db/plugin_schema.sql`（Schema v1，按方案 §5.1 原文）；
  `resources/db/plugin_data.sql`（13 条正式模型，id 1-13，版本去 V 前缀，id=14 占桩剔除）。
- 新增 `scripts/build/generate_plugin_db.py`：临时文件 + os.replace 原子落位，校验 V-DB-01~09，
  `--expect-model-count 13` 数量门禁，失败中文报错非零退出。
- `scripts/build/package.sh` 新增 `_generate_plugin_db()`，distributed/standalone 两模式 staging/data/ 生成 plugin.db。
- 新增 `test/scripts/test_generate_plugin_db.py`（14 用例：DB-01~05、DATA-01~04 + 生成器失败用例），
  注册为 CTest `dcp_scripts_plugin_db_test`；`run_tests.sh` 新增 `scripts` suite。
- AGENTS.md 目录结构补充 `resources/db/`。
- 验证：生成器成功；新测试 14/14；`--suite scripts` 1/1；Debug 构建通过；
  distributed/standalone 打包成功且包内含 data/plugin.db（13 条，user_version=1，integrity ok）；
  全量测试 41/41 通过。
- 实测结论：`PRAGMA user_version = 1` 在事务内生效（SQLite 3.46.1），§5.1 无需调整。
- 现状留待 Phase 5：包内仍含 plugins/model_manager/conf/PROPOGATION.json（旧 `_package_model_manager` 逻辑）。
- 建议提交（待用户确认）：`database: add plugin schema, baseline data and generator`
- 用户行宽反馈：120 列才换行（非 80）。Phase 1 四个新增/修改文件已按 120 列重排（决策 R-06），
  重排后生成器、14 用例、`--suite scripts` 全部通过；四个文件无超 120 列行。

## Phase 1R 评审整改（2026-07-28）

- 用户确认执行代码评审整改。
- 聚焦测试缝：数据库生成器 CLI、ModelRegistry 公共解析接口、注册请求构造接口、ModelHost CLI。
- 复现当前阻断：`./scripts/build.sh debug` 在 CMake 生成阶段失败，原因是测试仍引用已删除的
  `src/plugins/ModelManager/Loader/ModelLoader.cpp`。
- 数据库 Python 测试当前 14/14 通过，但未覆盖非连续 ID；ModelHost 新源码 clang-format dry-run 失败。
- 数据库生成器改为默认严格校验 13 条及 ID 全集 1-13，新增非连续 ID 失败用例；15/15 通过。
- 新增独立 `ModelPackageInfo` 身份领域类型，显式区分 identityVersion 与 runtimeVersion。
- ModelRegistry 改为单次返回结构化 `ModelResolutionResult`，SQLite open/exec/prepare/bind/step 均检查返回值。
- RegistrationHelper 改用 `ModelRegistrationInput`，区分未请求注册、非法参数和 int32 兼容范围错误。
- 修复测试 CMake 的旧 ModelManager 路径，新增 Registry 与 RegistrationHelper 测试。
- Debug 全量构建通过；plugin suite 7/7 通过。
- 新增 dcp_model_host CLI 集成测试，覆盖 input 无 DB、服务缺 DB、注册无监听、已知/未知/禁用/字段差异、
  plugin.db 只读不变；ModelHost 聚焦测试 4/4 目标通过。
- CLI 参数组合集中校验：input/verify/listener 互斥，register_to 必须有 listener，advertise 必须有 register_to。
- clang-format dry-run、Python 编译、bash 语法、git diff check 通过；scripts suite 1/1 通过。
- plugin suite 首次质量门禁为 7/8，既有 RegistrationSessionTest 因 `127.0.0.1:0` 监听失败，待单独复核。
- RegistrationSessionTest 单独重跑通过；integration suite 4/4 通过。
- `./scripts/build.sh debug` 通过，无新增编译警告；`./scripts/run_tests.sh` 全量 44/44 通过。
- distributed/standalone debug 打包均成功，两个 staging 均原子生成含 13 条连续 ID 的 data/plugin.db；
  旧 model_manager/Catalog/ZIP 内容按修订计划明确留待 Phase 5，不作为本阶段正式发布验收。
- 终审整改：生成器删除可绕过固定基线的数量参数，始终强制 13 条且 ID 集合为 1-13。
- ModelLoader 将算法库严格限制在模型包 `lib/` 内，拒绝绝对路径、任意父目录组件和符号链接越界；文件系统
  错误均转为受控失败。移除无效的运行期 `LD_LIBRARY_PATH` 注入，要求算法库使用 `$ORIGIN` RUNPATH。
- 稳定 C ABI 与遗留 cstr ABI 返回缓冲区均在取得指针后立即交由 RAII 守卫，异常路径不再泄漏插件内存。
- plugin_id 的 Phase 2 int32 兼容检查前移到监听启动前；新增公共边界测试与 CLI 启动顺序测试。
- ModelHostService 抽取实例身份校验，补齐新公共 C++ 接口的中文 Doxygen 注释并统一语义命名。
- 新增 HOST-02 失败顺序测试：未知模型以 `--rpc` 服务模式在出现任何监听日志前退出。
- 最终 Debug 构建通过且无编译警告；`./scripts/run_tests.sh` 全量 44/44 通过（9.79s）。

## 会话：2026-07-29（剩余问题规划）

- 以 `cf18d94...adfdbad` 重新执行 Standards/Spec 双轴复审，确认核心安全和接口问题已整改，但发现规范补漏、
  REG-05 测试矩阵及 HOST-01 全进程验收仍未完成。
- 将剩余工作拆为 Phase 1R.1、Phase 2 测试收口、HOST-01、Phase 2R 深模块拆分，以及 Phase 4/5 工作区重放。
- 明确提交边界：先用三个小提交关闭 Phase 1R.1 与 Phase 2；当前未提交的 config/Docker/deploy/dev 修改保持
  原状，等待 Phase 3/4 完成后按 Phase 5 最终目录和完整验收要求处理。
- 本次只更新规划文件，未修改源码，未运行构建与测试。

## Phase 1R.1 提交后规范补漏（2026-07-29）

- TDD 红灯：在包含空格的临时安装根目录运行真实 `model-manager-ctl`，捕获到 plugin.db 参数被拆成
  `"/tmp/dcp"` 等多个 argv。
- 删除组合字符串 `PLUGIN_DB_FLAG`，改为 `--plugin_db "${PLUGIN_DB}"` 直接传参；回归测试转绿。
- 为 ModelLoader、ModelRegistry、ModelHostService、RegistrationHelper 补齐直接依赖头文件及内部函数中文 Doxygen。
- `./scripts/build.sh debug` 通过且无新增警告；scripts suite 2/2、全量测试 45/45 通过（10.19s）。

## Phase 2 REG-05 测试矩阵（2026-07-29）

- 将单一版本差异测试扩展为参数化身份字段矩阵，逐项覆盖 identityVersion、functionType、theory、institution、
  operatingSystem，并断言结构化 actual/baseline 差异。
- 增加五字段同时不匹配用例，确认 `Resolve` 一次返回完整、有稳定顺序的差异集合。
- `dcp_model_registry_test` 12/12 通过；Debug 构建无新增警告；全量测试 45/45 通过（10.15s）。

## Phase 2 HOST-01 真实 Worker 注册验收（2026-07-29）

- 新增 `ModelHostWorkerRegistrationTest`：子进程启动真实 `dcp_model_host`，连接测试内真实 Worker
  `PluginRegService`，并由 Worker 反向调用 ModelHost Handshake。
- 断言 `route_key=model/7`、权威 modelId、实例 UUID、监听端点、运行版本、类型、摘要、模型元数据和算法列表。
- 终止 ModelHost 后确认 `PluginRuntimeDirectory` 清空；子进程、服务、端口和临时模型包均由测试夹具回收。
- 更新 plugin/integration suite 过滤规则；plugin suite 9/9 通过。
- `./scripts/build.sh debug` 通过且无新增警告；`./scripts/run_tests.sh` 全量 46/46 通过（10.32s）。
- Phase 2 的 REG-05 与 HOST-01 验收项全部关闭；下一阶段为 P1 的 Phase 2R 深模块纯重构。

## Phase 2R ModelLoader 深模块拆分（2026-07-29）

- 新增 `ModelPackageParser`，集中处理文件读取、JSON 类型边界、身份字段、执行限制、展示名和元数据摘要。
- 新增 `SharedLibraryHandle`，集中处理模型包路径约束、ELF 架构预检、`dlopen/dlsym` 和句柄 RAII。
- 新增 `ModelExecutionRuntime`，集中处理稳定/遗留 ABI、结果释放、载荷与结果边界、并发及等待队列。
- `ModelLoader` 从 600 余行收敛为组合层，对外接口、JSON 契约和三种 ABI 均保持不变；创建接口使用请求/结果对象，
  避免继续扩散多参数和错误输出参数。
- 用户要求优先完成业务实现，因此本阶段不新增测试目标，复用既有 22 项 ModelLoader 行为回归。
- `dcp_model_loader_test` 22/22 通过；Debug 全量构建无新增警告；全量测试 46/46 通过（10.51s）。

## Phase 3 协议与全链路 plugin_id（2026-07-29）

- `PluginCompatibilityMetadata.plugin_id`、`PluginDescriptor.plugin_id` 与北向 `ModelInfo.id` 保留字段号并升级为
  int64；ModelHost 注册不再执行 Phase 2 的 int32 窄化与范围拒绝。
- Worker 的注册声明、实时路由、兼容索引、持久化回调及快照统一使用 `std::int64_t pluginId`。
- Worker 在反向 Handshake 前校验 Model 的 `plugin_id > 0`、非空模型描述和
  `route_key=model/<plugin_id>`；PluginRegistry 再执行相同领域不变量校验。
- Master 的 ModelIndex、冲突索引和 ListModels 统一使用 int64 pluginId，并对 Worker 快照执行正数 ID 与路由一致性校验。
- Standalone 及既有测试夹具清理 catalogId/modelId 历史变量；旧 `model/0` 夹具迁移为 `model/1`。
- 首次全量回归的 4 个失败均由旧夹具违反新 ID 规则导致，更新既有夹具后恢复；未新增测试目标。
- `./scripts/build.sh debug` 通过且无新增警告；`./scripts/run_tests.sh` 全量 46/46 通过（10.41s）。

## Phase 4 plugin_runtime.db 整改（2026-07-29）

- Worker 与 Standalone 配置统一为 `plugin_runtime_database_path: data/plugin_runtime.db`，明确该库只用于运行态诊断。
- `plugin_runtime` 以 `instance_id` 为主键，完整保存 route_key、int64 plugin_id、RPC 端点、版本、摘要、
  model_info、算法和插件类型；同一 route_key 的多个实例可独立写入与删除。
- 持久化回调改为传递 `PluginRoute` 请求对象，删除七参数回调；插件注销按 instance_id 清理运行态记录。
- Worker 的插件查询只读取实时目录，运行态数据库不再覆盖或补充实时快照。
- Schema 升级为 3；旧运行态表可重建，但检测到权威 `plugin_info/model_info` 表时拒绝打开，避免误改 plugin.db。
- 按用户要求不新增测试目标，仅更新既有持久化、Worker 与配置夹具；Worker 14/14、Standalone 3/3 通过。
- clang-format 与 `git diff --check` 通过；`./scripts/build.sh debug` 无新增警告；全量测试 46/46 通过（10.34s）。

## Phase 5 打包部署与目录收口（2026-07-29）

- 正式包统一为 `plugins/models/{bin,installed,logs,run}`，宿主与控制脚本分别为 `dcp_model_host` 和
  `dcp-model-ctl`；删除 catalog、extract、zips、sqlite3 CLI、旧目录与可选跳过 ModelHost 的打包逻辑。
- `dcp-model-ctl` 支持 start/stop/status/restart/verify，启动前校验 plugin.db、宿主、model_info 和 lib 目录；
  注册目标必须显式传入，模型连续失败采用 5 秒间隔和默认 5 次上限。
- Standalone/Distributed 的 start.sh 均显式传配置文件，并将 ModelHost 纳入核心进程启停生命周期；分布式模式
  从 `worker.endpoint` 传递注册地址，不读取 standalone.port。systemd 改为按安装模式生成 Type=simple 入口。
- 安装脚本的新装路径生成或复制 plugin.db，升级路径即使指定 `--force` 也保留已有数据库；构建树支持显式
  `--mode` 与 `--build-type`，两种模式均完成临时前缀安装验证。
- distributed/standalone Debug 正式包均生成成功；内容只含 plugin.db、ModelHost、ctl 和最终目录，不含旧
  JSON/SQL/ZIP/runtime DB/demo_model/dcp_plugin_host。临时升级后现场新增 plugin_id=100 仍存在且 integrity_check=ok。
- 按用户要求未增加测试套件，仅同步既有控制脚本回归；bash 语法、clang-format、Debug 构建通过且无新增警告，
  `./scripts/run_tests.sh` 全量 46/46 通过（10.03s）。

## Phase 6 完整测试与历史清理（2026-07-29）

- 新增发布说明并纳入两种正式包；删除旧 `extract-plugins.sh`，正式包历史目录与旧身份关键词扫描通过。
- scripts 发布验收覆盖分布式/单机打包、必需与禁止内容、安装、`--force` 升级保留现场 plugin.db，以及
  Standalone 启动前后 `plugin_runtime.db` 创建时机；4/4 通过。
- Standalone 真实进程链路增加 ModelHost：已知 `model/7` 成功注册，未知模型被拒绝且不影响主进程。
- Distributed 真实进程链路增加 ModelHost：模型经 Worker 出现在 Master 模型目录，Worker 重启后自动重注册。
- `dcp-model-ctl verify` 遍历 installed 模型离线校验；PID 文件操作前逐 argv 核验真实宿主和模型目录，避免
  PID 复用导致跳过启动或误停无关进程；TERM 等待后的 KILL 前再次复核进程身份，关闭等待窗口竞态。
- `PluginMetadataStore` 将权威表探测改为三态结果，SQLite 查询错误不再被误判为“表不存在”。
- clang-format、bash 语法、行宽和 diff 检查通过；Debug 构建通过且无新增警告；最终全量测试 47/47 通过
  （终审修正后 26.92s）。
- 最终 Spec 复核后强化 Worker 重启场景：先确认 Master 中旧 `model/7` 消失，再启动新 Worker 并等待
  ModelHost 重注册，避免旧快照造成假阳性；聚焦真实进程 E2E 通过。

## 插件身份术语统一（2026-07-29）

- 用户确认插件身份域只允许 `plugin_id`、`route_key`、`instance_id` 三个术语。
- `plugin_info` 主键、ModelRegistry SQL、配置基线与测试夹具统一为 `plugin_id`。
- HTTP `ListModels` 字段统一为 `models[].plugin_id`，保留 Proto 字段号 3；真实 HTTP E2E 验证新 JSON 字段。
- Docker 构建使用的 SHA 摘要改称 `package_digest`，明确不作为插件身份或路由。
- 原 900 余行实施计划收敛为完成态正式规范，实施历史保留在 `plan/` 与 Git 历史。
- 术语门禁覆盖源码、数据库、配置、脚本、测试和正式文档；全量测试 47/47 通过（26.93s）。

## 插件术语终审修正（2026-07-29）

- 删除 `ModelIdentity` 包装类型，解析结果直接返回 `pluginId`；`identityVersion` 更名为 `modelVersion`。
- Worker 条件驱逐值类型从 `PluginRouteIdentity` 更名为 `PluginInstanceSnapshot`，明确它是并发快照而非第四种身份。
- plugin.db Schema 从 v1 提升为 v2，生成器、ModelRegistry、安装验收与发布说明同步；v1 被明确拒绝。
- 更新 CLAUDE 与正式文档中的过时 ModelManager/RegisterModel 描述，术语门禁覆盖相关别名。
- `./scripts/build.sh` 通过且无新增警告；`./scripts/run_tests.sh` 全量 47/47 通过（34.23s）。

## Phase 7 外部 Catalog 与配置模板收敛（2026-07-29）

- 已确认 `PROPOGATION.json` 被错误纳入内部术语改名范围；开始恢复外部原始字段。
- 已核对 Master、Worker、Standalone、PluginHost 和日志加载器：缺失字段均使用 Options 默认值。
- 配置模板目标收敛为网络拓扑、并发及日志常用项，不删除高级配置加载能力。
- `PROPOGATION.json` 已逐字节恢复到 `d554927`：`models[].id` 14 处、`datas[].model_id` 114 处。
- `dcp.yaml` 从 108 行精简为 23 行；按用户确认同时移除默认白名单展示，只保留常用部署项。
- 数据库生成测试 15/15、Master/Worker/Standalone/PluginHost 配置测试 4/4 通过。
- `./scripts/build.sh` 通过且无新增警告；`./scripts/run_tests.sh` 全量 47/47 通过（28.45s）。

## Phase 8 旧 HTTP 同步计算参数兼容（2026-07-29）

- 已确认回归原因：REST 映射缺少 `/api/dcp/v1/jobs/calculate`，通配查询路由会截获旧调用。
- 已确认兼容语义：顶层 `id` 作为 `plugin_id` 的旧 HTTP 别名，剥离后将其余 JSON 作为插件载荷。
- 开始接入 `WorkerDirectory` 实时模型索引并复用现有 `WorkerRouter::Calculate` 链路。
- 已恢复精确 REST 映射，实现 `ModelIndex::ResolveModel`，并在 HTTP Adapter 中校验、解析和剥离旧 `id`。
- 既有 HTTP 集成测试新增用户原始请求回归；新旧同步入口聚焦测试 2/2 通过。
- 双轴复审的规格轴通过；规范轴指出的测试变量缩写、多输出参数与必要边界覆盖均已整改。
- 旧请求解析改为返回 `LegacyCalculateResolution`，不再传递四个输出参数；现有测试补充非法 id 与 404。
- clang-format、`git diff --check` 和 Debug 全量构建通过且无新增警告；全量测试 47/47 通过（28.23s）。

## Phase 9 安装前缀与遗留卸载修复（2026-07-29）

- 已复现 `uninstall.sh --prefix /opt --force` 稳定返回“系统保留目录，拒绝执行”。
- 已确认根因是安装端允许共享前缀直铺，加上卸载端删除整个前缀；不是 dcpctl 软链解析错误。
- 开始先修改既有发布安装验收，使父前缀下直接铺设 DCP 文件的当前行为失败。
- `--prefix` 已恢复父前缀语义，显式以 `dcp` 结尾的最终目录保持兼容；安装升级卸载聚焦验收通过。
- 卸载只在全局 dcpctl 软链指向当前安装时删除，避免影响并存安装。

## Phase 10 dcpctl 注册态 plugin_id 展示（2026-07-29）

- 已确认插件状态表由 `dcp-model-ctl` 统一输出，`dcpctl status` 和 `dcpctl status plugins` 均复用该入口。
- 已增加 `PLUGINID` 列，只从 `plugin_runtime.db` 按当前 `instance_id` 与运行端口读取成功注册的正数 `plugin_id`。
- 已更新既有脚本测试，覆盖同端口旧实例显示 `-`、当前实例注册后显示 `plugin_id=7`。
- 终审修复仅按端口查询的旧实例误报窗口；SQLite 两种读取路径均设置 200ms 锁等待。
- `bash -n`、脚本测试、Debug 构建通过；`./scripts/run_tests.sh` 全量 47/47 通过（28.13s），双轴复审无剩余阻塞问题。
