# Model 插件与插件数据库整改 — 调研发现

## 代码现状（已核实，基线 51c780a）

- `catalog_id` 全链路扩散：src 下 19 个文件、52 处（ModelManager、Worker、Master、Standalone、两个 proto）。
- Proto 字段：`plugin_registration.proto:13` 为 `int32 catalog_id = 2`；
  `worker_control.proto:66` 为 `int32 catalog_id = 3`。int32→int64 保字段号 wire 兼容（同为 varint）。
- `PluginMetadataStore.cpp:106` 以 `route_key TEXT PRIMARY KEY` 建表，同路由多实例互相覆盖。
- `model-manager-ctl:49-51` 从 `standalone.port`（默认 8710）推导注册地址，
  而 Worker endpoint 是 8720 —— 分布式注册目标错误属实。
- `dcp.yaml:45,90` 配置 `plugin_database_path: data/plugins.db`；`dcp.yaml:106` 配置 `plugin.catalog_path`。
- `ModelLoader.h:52,69`：`m_catalogId = -1`、`GetCatalogId()`；
  `ModelLoader.cpp:208,219,267`：ExtractModelField / ParseBenchmarkCatalog / MatchSingleModel。
- ModelLoader 只暴露规范化展示名（小写、非字母数字转 `_`）、version、原始 modelInfoJson；
  **不暴露** theory/institution/operating_system 原始字段 → 需新增 ModelPackageInfo。
- `ModelManagerService.cpp:46` 现行 route_key 已是 `"model/" + catalogId` 形式，与目标 `model/<plugin_id>` 一致。
- sqlite3/3.45.0 已是 Conan 依赖（`conanfile.py:42`）；
  PluginMetadataStore 使用裸 sqlite3 C API，ModelRegistry 可复用（dcp_model_host 目标需增加链接）。
- package.sh（51c780a 后）`_package_model_manager` 仍打包 PROPOGATION.json、extract-plugins.sh、zips/；
  `_package_docs` 残留对已删除 `config/README.txt` 的引用（有 -f 守卫不报错）。
- config/ 目录现仅剩 `PROPOGATION.json` 与 `dcp.yaml`
  （README.txt、bellhop_default.json、model_info.json 已于 51c780a 删除）。

## 控制链路（已核实）

- `dcpctl -p` → `dcp-plugins` → `model-manager-ctl` → `dcp_model_manager`（dcpctl:130,156,170；dcp-plugins:21）。
- `dcp-plugins:36` 白名单仅 `start|stop|status|restart`，verify 需加入白名单才能经代理直达。

## catalog 与模型包匹配验证（2026-07-28，脚本实测）

- 旧 catalog（V1.4 × 18 条）下 13 个模型包（全 V1.5）**全部匹配失败**，现行动态匹配同样是 -1。
- 新 catalog（d554927，V1.5 × 14 条）下 **13/13 全部匹配成功**，一一命中 id 1-13。
- id=14 为测试占桩（name 字段即字符串 "14"，中国船舶715所），无对应包，不导入基线。
- ID 与历史 catalog 全量重映射（例：am_bellhop_kylin_lib_IOA 旧 id=16 → 新 id=1），
  升级后 route_key 随之变化，需写入发布说明。
- 匹配字段语义：name / model_version（去 V/v 前缀）/ function_type / theory / institution / operating_system；
  包内 theory 为单元素数组（`["RAYS"]`），按现行 ExtractFieldValue 语义取首元素；
  model_info.json 的 `_memo` 注明"列表表示可多选/没有限制"。
- institution 按研制单位区分（声学所/中山大学/中安/中海潮/哈工程），6 字段区分度有效。
- 基线无包的 5 条旧记录（wb_range、_check、wb、-1、kraken_ioa）已随新 catalog 消失，无需决策。

## 已关闭的 Phase 2 验收问题

- HOST-01 已由 `ModelHostWorkerRegistrationTest` 关闭：真实 `dcp_model_host` 子进程连接真实 Worker
  `PluginRegService`，Worker 完成反向 Handshake 后写入 `PluginRuntimeDirectory`；ModelHost 退出后注册记录被清理。
- REG-05 已覆盖五个可变身份字段逐项不匹配和多字段同时不匹配，确认返回完整、稳定顺序的结构化差异。

## 2026-07-29 `adfdbad` 提交后复审

- Standards 硬问题：`model-manager-ctl` 使用未引用的组合参数；新增 C++ 实现存在直接 include 缺失；部分内部
  函数未按仓库规则写中文 Doxygen。
- Standards 设计判断：ModelLoader 同时承担 JSON 解析、路径/ELF、动态加载、ABI 和并发控制，属于
  Divergent Change；Phase 2R 已拆为 ModelPackageParser、SharedLibraryHandle、ModelExecutionRuntime 三个深模块，
  ModelLoader 仅保留组合职责。
- 已关闭：REG-05 五字段差异矩阵及 HOST-01 真实注册全链路均已补齐并纳入回归测试。
- 当前未提交的 config/Docker/install/stop/dev 修改是 Phase 4/5 的半成品；不能在 Phase 2 收口提交中混入，且
  现有内容仍保留 `plugins/model_manager/` 等过渡目录，必须按 Phase 5 最终结构重新审查。

## 2026-07-28 Phase 1/2 代码评审结论

- Phase 1 的生成器没有严格校验 ID 全集为 1-13，数量校验还是可选项；DATA-03 仅抽查 1、5、13。
- DCP-PDB-0104 与 Phase 5 存在阶段冲突：Phase 1 声称正式包只有 plugin.db，但旧 Catalog/ZIP 清理由 Phase 5 承担。
- 当前工作区已经进入 Phase 2，测试 CMake 仍引用已删除的 ModelManager 路径，Debug 配置失败。
- ModelRegistry 忽略 SQLite bind/exec/step 错误；ModelLoader 对错误 JSON 字段类型缺少异常边界。
- RegistrationHelper 的九参数接口形成数据泥团，并存在 int64 pluginId 未检查窄化到 int32 catalog_id。
- `version` 与 `model_version` 分别表示运行协议版本和模型身份版本，方案需要明确两者不是同一领域字段。
- 现有 model_info 样本中 `model_version=V1.5`、`version=V1.1`；前者参与 plugin.db 身份解析，后者被上报为
  `plugin_version` 并参与 Handshake。Phase 1R 将在类型和文档中显式区分 identityVersion/runtimeVersion。
- 终审发现 ModelLoader 原先允许 `dynamic_link_lib_name` 通过绝对路径、父目录或符号链接逃逸模型包；同时，
  glibc 不保证运行期修改 `LD_LIBRARY_PATH` 会影响后续 `dlopen`。Phase 1R 已将算法库严格约束在模型包 `lib/`
  内，并拒绝 `ld_library_path`，要求第三方算法库使用基于 `$ORIGIN` 的 RUNPATH 声明传递依赖。
- Phase 2 兼容字段 `catalog_id` 仍为 int32；权威 plugin_id 超界检查必须发生在 `brpc::Server::Start` 前，
  不能等监听成功后构造注册请求时再失败。现已暴露统一兼容性判定并在监听前调用。

## 2026-07-29 最终双轴复审关闭项

- Spec 复审指出正式验收缺少真实 ModelHost 的 Standalone/Distributed 进程链路、Worker 重启恢复、运行库
  创建时机、ctl verify 遍历和历史关键词自动扫描；均已扩展到既有 E2E/scripts 测试，没有新增泛化测试框架。
- Standards 复审指出控制脚本只凭 PID 与 `kill -0` 可能误认复用 PID；现逐 argv 精确验证宿主路径、模型目录和
  supervisor 脚本路径后才执行跳过、状态展示或终止，并在 TERM 等待后的 KILL 前再次验证身份。
- Standards 复审指出权威表探测把 SQLite 查询失败当成表不存在；现使用 absent/present/error 三态结果，错误时
  保留 SQLite 诊断并拒绝打开数据库。
- Spec 复核指出 Worker 重启后直接等待模型存在可能命中 Master 旧快照；现先等待旧模型目录项消失，再启动
  Worker 并等待 ModelHost 重新注册，确保 DIST-03 验收观测到完整状态迁移。

## 2026-07-29 插件身份术语结论

- 正式身份概念只有持久身份 `plugin_id`、调度路由 `route_key`、运行实例 `instance_id`。
- `model_info.json` 不分配持久身份；ModelRegistry 通过六个身份字段匹配 `plugin.db` 后读取 `plugin_id`。
- `plugin_type` 是分类而非身份；摘要、文件名和编号区间均不得承担插件身份语义。
- 传统 PluginHost 尚未接入权威数据库，只能视为兼容路径，不能作为后续插件类型的身份设计模板。

## 2026-07-29 插件术语终审发现

- `plugin_info.id` 改为 `plugin_info.plugin_id` 属于持久 Schema 变更，继续使用 user_version=1 会让旧数据库通过
  版本检查后在查询阶段失败；正式版本必须提升为 v2，并显式拒绝 v1。
- `ModelIdentity`、`identityVersion` 和 `PluginRouteIdentity` 会让代码继续形成额外身份词汇；前两者分别收敛为
  直接 `pluginId` 结果和 `modelVersion`，后者按真实用途命名为 `PluginInstanceSnapshot`。
- `PluginInstanceSnapshot` 只承载后台 RPC 的乐观并发条件，不是对外协议字段，也不构成新的身份概念。

## 2026-07-29 外部 Catalog 与配置模板影响域

- `config/PROPOGATION.json` 是外部提供的 Catalog，`d554927` 原始字段为 `models[].id` 与
  `datas[].model_id`；它不属于 DCP 正式协议，不能反向改名。
- 运行时、打包和安装均不读取该 Catalog；`plugin.db` 由 `plugin_schema.sql + plugin_data.sql` 生成。
- `dcp.yaml` 中所有高级策略字段均由 Options 提供生产默认值，加载器使用 `YamlReader::Fill`，字段缺失时保留默认值。
- 模板应保留部署拓扑和常用运维项，移除数据库固定路径、白名单、租约、重试、超时、队列和容量等默认参数展示。

## 2026-07-29 旧 HTTP 同步计算兼容影响域

- 当前 REST 映射删除了 `/api/dcp/v1/jobs/calculate`，因此请求会被 `/api/dcp/v1/jobs/*` 错误路由到查询接口。
- 当前 `WorkerDirectory` 已维护实时 `plugin_id -> route_key` 模型描述，但 `ModelIndex::ResolveModel` 尚未接入实现。
- 旧版本曾将数值 `id` 直接拼接为 `model/<id>`；当前恢复应通过实时模型索引解析，避免绕过插件存在性与路由事实。
- 用户要求的旧请求是扁平 JSON（`id` 与算法参数同级），不是后来短暂使用的 `input_payload` envelope。
- 兼容字段 `id` 只允许存在于 HTTP Adapter 输入边界；转发前剥离，内部继续只使用 `plugin_id` 和 `route_key`。

## 2026-07-29 安装前缀与遗留卸载影响域

- 当前现场 `/usr/local/bin/dcpctl -> /opt/bin/dcpctl`，DCP 被直接铺到 `/opt`；`/opt/containerd` 是非 DCP 内容。
- 安装脚本把 `--prefix` 直接作为最终目录且不拒绝共享系统目录，传 `/opt` 即写入 `/opt/bin`、`/opt/lib`。
- `b1a3f6c` 删除 `install_manifest.txt` 并将卸载改为 `rm -rf PREFIX`；安全检查因而正确拒绝 `/opt`。
- 官方文档与 Docker 布局均以 `/opt/dcp` 为最终目录；修复需兼容调用方已显式传 `/opt/dcp` 的形式。
- 现存错误安装没有权威文件清单，不能自动递归删除共享前缀；只能按已核实的 DCP 相对路径精确清理。

## 2026-07-29 dcpctl 注册态 plugin_id 展示影响域

- `dcpctl status` 的插件表由 `dcp-model-ctl status` 生成，无需修改 dcpctl 的服务状态逻辑。
- 成功注册记录的权威本地来源是 `data/plugin_runtime.db`；必须同时匹配当前 ModelHost 的 `instance_id` 与监听端点，避免端口复用时命中旧实例。
- `model_info.json` 不包含 `plugin_id`，离线 `--verify` 的解析结果也不能代表已经向 Worker 注册成功。
