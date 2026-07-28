# DCP Model 插件与插件数据库整体整改可执行计划

*基于当前最新源码的文件级实施方案、测试设计与验收清单*

| 项目版本 | 1.0.0 |
| --- | --- |
| 源码分支 | 2.1.1 |
| 源码提交 | 51c780a |
| 审查输入 | dcp.tar.gz（2026-07-28） |
| 方案状态 | 已确认 / 可执行 |
| 修订记录 | 2026-07-28 评审修订：基线重核至 51c780a；Normalizer 职责任务化（DCP-PDB-0203）；新增 verify 离线预检（DCP-PDB-0207）；基线数据以当前 PROPOGATION.json 为准（13 条正式模型，id=14 测试占桩不导入），ID 全量以当前 catalog 为准 |
| 编制日期 | 2026-07-28 |

适用范围：Model 插件身份数据库化、ModelHost 重命名、协议字段统一、运行数据库整改、打包部署与测试。

# 目录

- 1. 方案摘要与已确认决策
- 2. 当前代码基线与问题定位
- 3. 目标架构、目录和数据流
- 4. 范围边界与非目标
- 5. 数据库设计与 Git 基线数据
- 6. ModelHost 身份解析与注册链路
- 7. 协议、领域模型与命名整改
- 8. plugin_runtime.db 运行数据整改
- 9. 打包、安装、启动与 systemd 整改
- 10. 分阶段可执行任务清单
- 11. 测试用例设计
- 12. 发布、升级、回滚与风险控制
- 13. 最终验收与 Definition of Done
- 附录 A：文件级变更索引
- 附录 B：验收命令集

# 1. 方案摘要与已确认决策

> 最终目标：将 Model 插件的身份来源从外部 PROPOGATION.json 动态匹配，切换为 DCP 自主管理的 data/plugin.db；
> Model 插件启动前查询得到统一 plugin_id，并以 plugin_id 完成 Worker 注册、Master 快照和模型展示。

## 1.1 已确认决策

| 编号 | 决策 | 结果 |
| --- | --- | --- |
| D-01 | 正式模型宿主命名 | dcp_model_manager → dcp_model_host |
| D-02 | 模型控制脚本命名 | model-manager-ctl → dcp-model-ctl |
| D-03 | 正式模型目录 | plugins/model_manager/ → plugins/models/ |
| D-04 | 权威插件数据库 | data/plugin.db；保存 plugin_info、model_info |
| D-05 | Worker 运行数据库 | data/plugin_runtime.db；由 Worker/Standalone 首次启动创建 |
| D-06 | Git 管理资产 | resources/db/plugin_schema.sql 与 resources/db/plugin_data.sql |
| D-07 | 外部 JSON 处理 | PROPOGATION.json 仅作为离线转换来源，不进入正式运行链路 |
| D-08 | 正式包内容 | 仅携带生成后的 data/plugin.db；SQL 源文件不进入 staging、tar.gz 或安装目录 |
| D-09 | 模型身份 | 统一使用 plugin_id；Model 插件必须 plugin_id > 0 |
| D-10 | 当前范围 | 暂不实现新增、卸载、启停、import API；仅保留后续扩展边界 |
| D-11 | 源码插件与 demo_model | 正式包排除；未来通过 package.sh --test 单独处理 |
| D-12 | ZIP | 当前不直接管理 ZIP；模型需预先解压到 plugins/models/installed/ |

## 1.2 最终数据库职责

```text
data/
├── plugin.db           # 插件权威信息：静态身份和类型扩展信息
└── plugin_runtime.db   # Worker 运行信息：实例、路由、端点与诊断数据
```

- plugin.db 由 Master/Standalone 侧的插件管理能力读取；本次 ModelHost 只读查询。
- plugin_runtime.db 由 Worker/Standalone 管理，可删除重建，不参与插件 ID 分配。
- 两个数据库不得通过单复数命名区分，也不得互相替代。

# 2. 当前代码基线与问题定位

## 2.1 当前实现链路

```text
config/PROPOGATION.json
    ↓ --catalog
src/plugins/ModelManager/Loader/ModelLoader.cpp
    ↓ 动态遍历字段并匹配 model_info.json
catalog_id
    ↓ RegistrationHelper
Worker PluginRegistry
    ↓ PluginMetadataStore
data/plugins.db
    ↓ Worker snapshot
Master WorkerDirectory / ModelIndex
```

| 级别/编号 | 问题 | 影响 | 当前位置 |
| --- | --- | --- | --- |
| P0-01 | Model 身份由外部 JSON 控制 | ModelLoader 动态读取 PROPOGATION.json；外部字段变化会改变匹配规则。 | ModelLoader.cpp、ModelManagerMain.cpp |
| P0-02 | 生产 ID 可能为 -1 或身份不可控 | 当前历史链路广泛使用 catalog_id=-1；生产环境还可能部署旧二进制或 Host 类型数据。 | RegistrationHelper、PluginHostMain、WorkerDirectory |
| P0-03 | 配置发布路径不一致 | 发布包配置在 conf/dcp.yaml，但分布式启动未统一传 --config。 | scripts/deploy/start.sh |
| P0-04 | 分布式模型注册端点可能错误 | model-manager-ctl 从 standalone.port 推导注册地址，分布式应注册到 Worker RPC。 | scripts/deploy/model-manager-ctl |
| P0-05 | 打包仍携带历史 ZIP/Catalog 逻辑 | package.sh 打包 PROPOGATION.json、extract-plugins.sh、zips/。 | scripts/build/package.sh |
| P1-01 | 组件命名与职责不符 | dcp_model_manager 实际是单模型宿主。 | src/plugins/ModelManager/ |
| P1-02 | Worker 数据库语义不清 | plugins.db 只是运行描述缓存，但名称像权威插件库。 | PluginMetadataStore.cpp、dcp.yaml |
| P1-03 | 运行表无法正确表示多实例 | 当前 route_key 为主键，同路由多实例可能互相覆盖。 | PluginMetadataStore.cpp |
| P1-04 | 数据库旧数据可能覆盖实时快照 | WorkerComponent 查询中存在持久化描述回填实时信息的风险。 | WorkerComponent.* |
| P1-05 | catalog_id 历史概念全链路扩散 | 两个 Proto、Master、Worker、Standalone、测试均使用 catalog_id。 | src/common/Protocol、src/master、src/worker、test |

## 2.2 当前源码证据摘要

- `src/plugins/ModelManager/ModelManagerMain.cpp` 强制要求 `--catalog`，并从 `ModelLoader::GetCatalogId()` 获取身份。
- `src/plugins/ModelManager/Loader/ModelLoader.h` 内含 `m_catalogId = -1` 和 `GetCatalogId()`。
- `src/common/Protocol/WorkerPlugin/plugin_registration.proto` 字段为 `int32 catalog_id = 2`。
- `src/common/Protocol/MasterWorker/worker_control.proto` 字段为 `int32 catalog_id = 3`。
- `config/dcp.yaml` 仍配置 `plugin_database_path: data/plugins.db` 与 `plugin.catalog_path`。
- `scripts/build/package.sh` 仍创建 `plugins/model_manager/{bin,conf,data,logs,models,zips}`。
- 当前 PROPOGATION.json 含 14 条 models 数据（id=14 为测试占桩）；顶层还包含 freqs、datas、bathy_depths。
- 基线已重核至 51c780a：上述 package.sh 相关断言仍然成立；config/ 现仅剩 PROPOGATION.json 与 dcp.yaml。
- package.sh 的 `_package_docs` 仍引用已被 51c780a 删除的 `config/README.txt`
  （有 `-f` 守卫不报错，属残留引用，整改时一并清理）。

## 2.3 生产环境 ID=-1 的排查结论

> 必须先区分：Host 类型插件历史上明确上报 catalog_id=-1；当前最新 ModelManager 在提供 Catalog 且未匹配时会拒绝启动。
> 因此生产“全部为 -1”不能仅凭现象断定为单一代码缺陷，需同时核对插件类型、二进制版本和旧运行数据库。

```text
sqlite3 <install-prefix>/data/plugins.db \
  'SELECT route_key, type, catalog_id, plugin_version, updated_at FROM plugins ORDER BY route_key;'
```

- 若 type=host 且 catalog_id=-1：属于历史语义，但展示层不应把该字段称为通用插件 ID。
- 若 type=model 且 catalog_id=-1：优先检查安装包是否复制了旧 dcp_model_manager/Worker，以及旧 plugins.db 是否残留。

# 3. 目标架构、目录和数据流

## 3.1 最终安装目录

```text
<install-prefix>/
├── bin/
│   ├── dcp_master
│   ├── dcp_worker
│   ├── dcp_standalone
│   ├── dcpctl
│   └── dcp-plugins
├── conf/
│   └── dcp.yaml
├── data/
│   ├── plugin.db
│   └── plugin_runtime.db        # 首次运行后创建
└── plugins/
    └── models/
        ├── bin/
        │   ├── dcp_model_host
        │   └── dcp-model-ctl
        ├── installed/
        │   ├── model_a/
        │   │   ├── model_info.json
        │   │   └── lib/
        │   │       └── libmodel_a.so
        │   └── model_b/
        ├── logs/
        └── run/
```

## 3.2 目标启动与身份数据流

```text
dcp-model-ctl
    ↓ 启动参数：--model_dir、--plugin_db、--rpc、--register_to
dcp_model_host
    ↓ ModelLoader：读取/校验 model_info.json，加载 .so
    ↓ ModelRegistry：只读查询 data/plugin.db
plugin_info.id（plugin_id > 0）
    ↓ route_key = model/<plugin_id>
Worker PluginRegistry
    ↓ plugin_runtime.db（按实例持久化诊断数据）
Worker Snapshot
    ↓ plugin_id
Master ModelIndex / ListModels
```

## 3.3 源码目标目录

```text
src/plugins/ModelHost/
├── CMakeLists.txt
├── ModelHostMain.cpp
├── ModelHostService.h
├── ModelHostService.cpp
├── RegistrationHelper.h
├── RegistrationHelper.cpp
├── Loader/
│   ├── ModelLoader.h
│   └── ModelLoader.cpp
└── Registry/
    ├── ModelRegistry.h
    └── ModelRegistry.cpp

resources/db/
├── plugin_schema.sql
└── plugin_data.sql
```

# 4. 范围边界与非目标

## 4.1 本次必须完成

- Git 中建立 plugin_schema.sql 和 plugin_data.sql，并在打包阶段生成包含 13 条基线 Model 信息的 plugin.db。
- ModelManager/ModelLoader 去除 Catalog JSON 解析，新增 ModelRegistry 查询 plugin.db。
- 正式命名与目录统一：ModelHost、dcp_model_host、dcp-model-ctl、plugins/models/。
- 全链路将 catalog_id 改为 plugin_id，Model 注册必须大于零。
- 将 data/plugins.db 改为 data/plugin_runtime.db，并修正多实例存储语义。
- 重构 package.sh、install.sh、start.sh、stop.sh、dcp.service 和 dcp-plugins。
- 增加完整单元、组件、打包、安装、Standalone 和 Distributed 测试。

## 4.2 当前明确不做

- Model 插件新增、卸载、启用、禁用、上传或安装 API。
- `dcp-model-ctl import`、`export`、`register`、`uninstall` 命令实现。
- ZIP 上传、解压和安装事务。
- 源码插件正式打包与 dcp_plugin_host 正式部署。
- demo_model 正式打包；仅预留后续 `--test`。
- 完整数据库迁移框架；本次 plugin.db 为首个 Schema 版本。
- 修改历史拼写 `PROPOGATION`；仅移除文件依赖，不改业务枚举值。
> 范围控制：不要在本次整改中顺手实现插件生命周期管理。Schema 只保留当前读取和未来扩展所需的最小字段。

# 5. 数据库设计与 Git 基线数据

## 5.1 plugin_schema.sql

```text
PRAGMA foreign_keys = ON;

BEGIN IMMEDIATE;

CREATE TABLE plugin_info (
    id          INTEGER PRIMARY KEY AUTOINCREMENT
                CHECK (id > 0),
    type        TEXT NOT NULL
                CHECK (length(trim(type)) > 0),
    name        TEXT NOT NULL
                CHECK (length(trim(name)) > 0),
    version     TEXT NOT NULL
                CHECK (length(trim(version)) > 0),
    enabled     INTEGER NOT NULL DEFAULT 1
                CHECK (enabled IN (0, 1)),
    created_at  TEXT NOT NULL
                DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),
    updated_at  TEXT NOT NULL
                DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),
    UNIQUE (type, name, version)
);

CREATE TABLE model_info (
    plugin_id         INTEGER PRIMARY KEY,
    function_type     TEXT NOT NULL
                      CHECK (length(trim(function_type)) > 0),
    theory            TEXT NOT NULL DEFAULT '',
    institution       TEXT NOT NULL DEFAULT '',
    operating_system  TEXT NOT NULL DEFAULT '',
    FOREIGN KEY (plugin_id)
        REFERENCES plugin_info(id)
        ON DELETE CASCADE
);

CREATE INDEX idx_plugin_info_type ON plugin_info(type);
CREATE INDEX idx_plugin_info_enabled ON plugin_info(enabled);

PRAGMA user_version = 1;
COMMIT;
```

> 连接级要求：`PRAGMA foreign_keys = ON` 是连接级设置。
> ModelRegistry 和未来插件数据库管理组件每次打开 SQLite 连接后都必须执行，不能只依赖建库 SQL。

## 5.2 plugin_data.sql

- 只保存经过 DCP 审核的插件基线数据，不定义 Schema。
- 首批导入当前 PROPOGATION.json 的 13 条正式 models（id 1-13）；
  id=14 为测试占桩，不导入。ID 全量以当前 catalog 为准，不兼容历史 catalog 的旧 ID。
- 不导入 freqs、datas、bathy_depths；这些不是插件身份数据。
- 版本统一去掉前导 V/v，例如 V1.4 → 1.4。
- SQL 使用显式 ID，保证不同环境中同一模型获得同一 plugin_id。
```text
BEGIN IMMEDIATE;

INSERT INTO plugin_info (id, type, name, version, enabled)
VALUES (1, 'model', 'am_bellhop_kylin_lib_IOA', '1.5', 1);

INSERT INTO model_info (
    plugin_id, function_type, theory, institution, operating_system)
VALUES (
    1, 'PROPOGATION', 'RAYS', '中国科学院声学所', 'KYLIN_10_SP1');

-- 其余 12 条按同一格式生成。
COMMIT;
```

## 5.3 生成与校验工具

- 新增 `scripts/build/generate_plugin_db.py`，仅使用 Python 标准库 sqlite3。
- 输入：plugin_schema.sql、plugin_data.sql；输出：指定 staging 目录中的 data/plugin.db。
- 脚本先生成临时文件，全部校验通过后使用原子 rename 写入目标路径。
- SQL 文件不复制到 staging，不进入 tar.gz，不进入安装目录。
```text
python3 scripts/build/generate_plugin_db.py \
  --schema resources/db/plugin_schema.sql \
  --data resources/db/plugin_data.sql \
  --output build/dist-stage/data/plugin.db
```

| 编号 | 生成阶段校验 |
| --- | --- |
| V-DB-01 | PRAGMA integrity_check 返回 ok |
| V-DB-02 | PRAGMA foreign_key_check 返回零行 |
| V-DB-03 | PRAGMA user_version = 1 |
| V-DB-04 | plugin_info 中 type=model 的数量 = 13 |
| V-DB-05 | 所有 Model 都有 model_info |
| V-DB-06 | 不存在孤立 model_info |
| V-DB-07 | 所有 ID > 0 且与当前 catalog 的 id 1-13 一致 |
| V-DB-08 | 不存在重复 type/name/version |
| V-DB-09 | 数据库中不存在 catalog_id 字段 |

## 5.4 现阶段升级行为

- 新安装：目标 data/plugin.db 不存在时，复制包内完整数据库。
- 升级安装：目标 data/plugin.db 已存在时，不覆盖。
- 本次不实现自动合并 Git 基线数据；未来由 dcp-model-ctl import/update 处理。
> 已知限制：在 `dcp-model-ctl` 数据更新能力完成前，已有生产环境不会自动吸收新版本 `plugin_data.sql` 中新增的模型记录。
> 该限制需写入发布说明，不能通过覆盖数据库规避。

# 6. ModelHost 身份解析与注册链路

## 6.1 ModelLoader 职责收敛

- 删除：BenchmarkModel / BenchmarkCatalog
- 删除：ParseBenchmarkCatalog()
- 删除：MatchSingleModel()
- 删除：ExtractModelField()
- 删除：m_catalogId
- 删除：GetCatalogId()
- 删除：Load(modelDir, catalogPath) 的 catalogPath 参数
- 保留：model_info.json 解析、字段规范化、模型库加载、ABI 检查、算法列表、metadata digest、执行与健康检查。

## 6.2 新增 ModelRegistry

```text
struct ModelIdentity {
    std::int64_t pluginId = 0;
};

struct ModelResolutionResult {
    ModelResolutionStatus status;
    std::optional<ModelIdentity> identity;
    std::vector<ModelFieldDifference> differences;
    std::string message;
};

class ModelRegistry {
public:
    explicit ModelRegistry(std::string databasePath);

    ModelResolutionResult Resolve(const ModelPackageInfo& modelInfo) const;
};
```

- 使用 `SQLITE_OPEN_READONLY` 打开 plugin.db；数据库不存在时不能自动创建空库。
- 打开后检查 `PRAGMA user_version`，当前只接受版本 1。
- 使用预编译语句和参数绑定，禁止拼接 model_info.json 字段形成 SQL。
- 查询到 0 条、禁用记录或 Schema 不兼容时拒绝启动。
- 查询结果的 plugin_id 必须大于 0。
- 字段规范化（Normalizer）：Resolve 查询前对 name/version/function_type/theory/institution/operating_system
  统一执行规范化——去除首尾空白、版本号去除前导 V/v。
  规范化函数由 ModelRegistry 提供并被 `--verify` 模式复用，保证离线校验与运行时行为一致；
  plugin_data.sql 基线数据按规范化后的形式落库；多值列表字段（如 theory）按现行语义取首元素；
  name 不做大小写折叠（SQLite TEXT 比较默认大小写敏感）。
- 输入字段来源：ModelLoader 解析 model_info.json 时同步暴露未规范化的原始 6 字段（新增 ModelPackageInfo 结构），
  GetModelName() 返回的规范化展示名不得用于匹配。
- 版本语义必须分离：`model_version` 是 plugin.db 身份匹配使用的 `identityVersion`；顶层 `version` 是
  ModelHost 注册与 Handshake 上报的 `runtimeVersion/plugin_version`。两者不得复用同一变量或隐式互相覆盖。
- Resolve 使用结构化结果区分数据库不可用、Schema 不兼容、查询失败、未登记、禁用、字段不匹配和非法 ID；
  不使用 `optional + error*` 混合表达失败，也不为诊断重复打开数据库。
```text
SELECT p.id
FROM plugin_info AS p
JOIN model_info AS m ON m.plugin_id = p.id
WHERE p.type = 'model'
  AND p.enabled = 1
  AND p.name = ?
  AND p.version = ?
  AND m.function_type = ?
  AND m.theory = ?
  AND m.institution = ?
  AND m.operating_system = ?;
```

## 6.3 ModelHostMain 启动顺序

1. 解析 CLI；一次性 `--input` 模式允许不传 `--plugin_db`。
1. 服务/注册模式必须传 `--plugin_db`。
1. ModelLoader 加载模型包。
1. ModelRegistry 查询并获得 plugin_id。
1. 只有身份解析成功后才启动 RPC 服务。
1. 生成 `route_key = model/<plugin_id>`。
1. 向 Worker 注册并维持租约。
> 关键顺序：未知或禁用模型必须在 RPC 端口对外监听前失败，避免短暂暴露无合法身份的服务。

## 6.4 启动参数

```text
dcp_model_host \
  --model_dir <prefix>/plugins/models/installed/model_a \
  --plugin_db <prefix>/data/plugin.db \
  --rpc 0.0.0.0:8721 \
  --register_to 127.0.0.1:8720
```

- 删除 `--catalog`。
- `dcp-model-ctl` 仅传递路径和运行参数，不直接执行 SQLite 查询。

## 6.5 离线校验模式（--verify）

- dcp_model_host 增加 `--verify` 模式：仅执行 ModelLoader 加载与 ModelRegistry 解析，
  输出 model_dir、解析到的 plugin_id，或逐字段差异（哪个字段不匹配、实际值与基线值），随后退出；
  不监听 RPC、不注册 Worker。
- `dcp-model-ctl verify` 遍历 `plugins/models/installed/*/`，逐模型调用 `--verify` 并汇总；
  任一模型解析失败时以非零退出码结束。
- 用途：升级切换前预检（发现基线未覆盖或字段不一致的模型）、安装后自检、生产排障。

# 7. 协议、领域模型与命名整改

## 7.1 Proto 字段

| 文件 | 消息 | 当前 | 目标 |
| --- | --- | --- | --- |
| plugin_registration.proto | PluginCompatibilityMetadata | int32 catalog_id = 2 | int64 plugin_id = 2 |
| worker_control.proto | PluginDescriptor | int32 catalog_id = 3 | int64 plugin_id = 3 |

- 保留字段编号，wire tag 不变；当前 ID 在 int32 范围内，滚动升级期间仍建议 Master/Worker/Host 同版本发布。
- 所有领域对象使用 `std::int64_t pluginId`。

## 7.2 C++ 命名清理

| 当前名称 | 目标名称 |
| --- | --- |
| catalogId / m_catalogId | pluginId / m_pluginId |
| GetCatalogId() | GetPluginId() |
| catalog_id() | plugin_id() |
| modelId（表示统一插件身份时） | pluginId |
| ModelManagerService | ModelHostService |
| ModelManagerMain.cpp | ModelHostMain.cpp |
| src/plugins/ModelManager | src/plugins/ModelHost |
| dcp_model_manager | dcp_model_host |
| model-manager-ctl | dcp-model-ctl |
| plugins/model_manager | plugins/models |

## 7.3 Worker 校验规则

- plugin_type=model：plugin_id > 0、model_info 非空、route_key 必须等于 model/<plugin_id>。
- plugin_type=host：本次保持预留兼容，不套用 Model 的正数 ID 规则，但正式包不启动 Host。
- Worker 快照、Master ModelIndex 和 ListModels 内部都使用 plugin_id。

# 8. plugin_runtime.db 运行数据整改

## 8.1 配置与文件名

```text
worker:
  plugin_runtime_database_path: "data/plugin_runtime.db"

standalone:
  plugin_runtime_database_path: "data/plugin_runtime.db"
```

- 删除 `plugin_database_path: data/plugins.db`。
- 同步调整 WorkerConfig、StandaloneConfig、默认常量和测试 fixture。

## 8.2 建议运行表

```text
CREATE TABLE plugin_runtime (
    instance_id          TEXT PRIMARY KEY,
    route_key            TEXT NOT NULL,
    plugin_id            INTEGER NOT NULL DEFAULT 0,
    rpc_endpoint         TEXT NOT NULL,
    plugin_version       TEXT NOT NULL DEFAULT '',
    metadata_digest      TEXT NOT NULL DEFAULT '',
    model_info_json      TEXT NOT NULL DEFAULT '',
    algorithms_json      TEXT NOT NULL DEFAULT '[]',
    plugin_type          TEXT NOT NULL DEFAULT '',
    updated_at           TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE INDEX idx_plugin_runtime_route_key
    ON plugin_runtime(route_key);
```

- 主键改为 instance_id，允许同一个 route_key 存在多个实例。
- Upsert、Delete 均按 instance_id 操作。
- 运行数据库不决定插件是否已登记，也不能向 ModelHost 提供 plugin_id。
- Schema 不兼容时允许备份后重建；不得影响 plugin.db。

## 8.3 实时状态优先

- Worker 对 Master 的快照只使用 PluginRuntimeDirectory 的实时内存状态。
- plugin_runtime.db 仅用于诊断、重启排查或后续恢复实验，不得覆盖实时 endpoint、instance_id、lease 状态。

# 9. 打包、安装、启动与 systemd 整改

## 9.1 package.sh

- 本小节已按 51c780a 重核：`_package_model_manager` 仍打包 PROPOGATION.json、extract-plugins.sh、zips/，
  下列整改条目不变。
- 用法说明改为“Master + Worker + ModelHost 运行环境”，不再宣称 PluginHost 或 ZIP 自动发现。
- 增加 `generate_plugin_db.py` 调用，在 staging/data/ 生成 plugin.db。
- `_package_model_manager` 改为 `_package_models`。
- 打包 `build/<mode>/bin/dcp_model_host` 和 `scripts/deploy/dcp-model-ctl`。
- 创建 plugins/models/{bin,installed,logs,run}。
- 删除 PROPOGATION.json、extract-plugins.sh、zips/、model_manager/conf、sqlite3 CLI 打包逻辑。
- 依赖扫描加入 dcp_model_host；正式构建缺失时直接失败。
- 保留未来 `--test` 设计，但本次不实现 demo_model 正式内容。
- 清理 `_package_docs` 对已删除的 `config/README.txt` 的残留引用（51c780a 已删除该文件）。

## 9.2 install.sh

- 从包安装时复制 plugins/models/bin 和必要空目录。
- 新安装：复制 data/plugin.db。
- 升级：若目标 plugin.db 已存在，跳过覆盖并输出明确提示。
- 不复制、不预创建 plugin_runtime.db；只确保 data/ 可写。
- 从构建树安装与从发布包安装两条路径必须行为一致。

## 9.3 start.sh / stop.sh

- Master、Worker、Standalone 均显式传 `--config=<prefix>/conf/dcp.yaml`。
- Standalone 和 Distributed 都将 Model 进程管理纳入同一启动/停止生命周期。
- 删除所有 extract-plugins.sh 调用。
- Distributed 模式明确把 Worker RPC endpoint 传给 dcp-model-ctl；不得读取 standalone.port。
- 停止逻辑匹配 plugins/models/bin/dcp_model_host。

## 9.4 dcp-model-ctl

- 扫描 `plugins/models/installed/*/model_info.json`。
- PID 放 `plugins/models/run/`，日志放 `plugins/models/logs/`。
- 启动前验证 plugin.db、dcp_model_host、model_info.json 和模型动态库目录。
- 当前支持 start/stop/status/restart/verify；verify 为离线预检（见 6.5），import/register/uninstall 留作后续。
- 模型身份解析失败时采用有上限、带间隔的重试，避免高速重启循环。

## 9.5 systemd

- 删除 dcp.service 中的 ExecStartPre=extract-plugins.sh。
- 安装时按 Standalone/Distributed 模式生成正确 ExecStart，不再固定 `-s`。
- systemd 只调用 dcpctl/start.sh 统一入口，避免脚本与 unit 各维护一套生命周期。

# 10. 分阶段可执行任务清单

> 执行原则：每个 Phase 独立提交并保持可构建、可测试。
> 不得将数据库、协议、目录重命名和部署脚本一次性合并为无法审查的超大提交。

| 阶段 | 主题 | 目标 | 依赖 |
| --- | --- | --- | --- |
| Phase 0 | 基线冻结与诊断 | 建立变更前可复现基线，记录生产 -1 数据类型。 | 无 |
| Phase 1 | 数据库基线与打包生成 | 生成 Git 可审查的 plugin.db 基线。 | Phase 0 |
| Phase 2 | ModelHost 与 ModelRegistry | 用 plugin.db 替换 Catalog JSON 匹配。 | Phase 1 |
| Phase 3 | 协议与全链路 plugin_id | 清理 catalog_id 并同步 Master/Worker。 | Phase 2 |
| Phase 4 | plugin_runtime.db | 重命名并修正运行数据库多实例语义。 | Phase 3 |
| Phase 5 | 打包部署与目录收口 | 正式包和两种部署模式切换到新结构。 | Phase 1-4 |
| Phase 6 | 完整测试与历史清理 | 通过所有自动化验收，删除历史依赖。 | Phase 1-5 |

## Phase 0 - 基线冻结与诊断

| 任务 ID | 优先级 | 实施内容 | 主要文件 | 完成标准 |
| --- | --- | --- | --- | --- |
| DCP-PDB-0001 | P0 | 保存当前构建、单测、Standalone/Distributed 冒烟结果 | build.sh、scripts/run_tests.sh | 基线日志可复现；失败项单独记录 |
| DCP-PDB-0002 | P0 | 采集生产 plugins.db 中 route_key/type/catalog_id | 运维 SQL | 区分 host=-1、model=-1 与旧数据 |
| DCP-PDB-0003 | P0 | 记录生产二进制 SHA256 与版本 | dcp_master/dcp_worker/dcp_model_manager | 确认是否部署当前提交产物 |

## Phase 1 - 数据库基线与生成

| 任务 ID | 优先级 | 实施内容 | 主要文件 | 完成标准 |
| --- | --- | --- | --- | --- |
| DCP-PDB-0101 | P0 | 新增 plugin_schema.sql | resources/db/plugin_schema.sql | Schema v1 可重复创建新库 |
| DCP-PDB-0102 | P0 | 将 13 条正式 models 转换为 plugin_data.sql（剔除 id=14 测试占桩） | config/PROPOGATION.json → resources/db/plugin_data.sql | ID 1-13 和标准化字段经审查 |
| DCP-PDB-0103 | P0 | 新增 generate_plugin_db.py | scripts/build/ | 原子生成并完成结构/业务校验 |
| DCP-PDB-0104 | P0 | package.sh 在两种 staging 中生成 plugin.db | scripts/build/package.sh | 生成 data/plugin.db；本阶段包仍是迁移中间产物，不用于正式发布 |
| DCP-PDB-0105 | P1 | 新增 DB 生成测试 | test/scripts 或 Python unittest | 错误 Schema/数据会阻止打包 |

## Phase 2 - ModelHost 与身份解析

| 任务 ID | 优先级 | 实施内容 | 主要文件 | 完成标准 |
| --- | --- | --- | --- | --- |
| DCP-PDB-0201 | P0 | ModelManager 目录和目标重命名 | src/plugins/CMakeLists.txt、ModelManager/ | 生成 dcp_model_host，无旧目标 |
| DCP-PDB-0202 | P0 | ModelLoader 删除 Catalog 职责 | Loader/ModelLoader.* | 接口不再接受 catalogPath，无 Catalog 解析代码；暴露原始 6 字段供 ModelRegistry 使用 |
| DCP-PDB-0203 | P0 | 新增 ModelRegistry（含字段规范化 Normalizer） | Registry/ModelRegistry.* | 只读查询，返回唯一正数 plugin_id；规范化规则统一（trim、版本去 V/v 前缀），Resolve 与 --verify 共用 |
| DCP-PDB-0204 | P0 | ModelHostMain 增加 --plugin_db | ModelHostMain.cpp | 服务模式缺参数失败；本地 input 模式兼容 |
| DCP-PDB-0205 | P0 | RegistrationHelper 使用 plugin_id | RegistrationHelper.* | route_key=model/<plugin_id> |
| DCP-PDB-0206 | P0 | 新增 ModelRegistry/ModelHost 测试 | test/plugins/ | 未知、禁用、版本不匹配均拒绝 |
| DCP-PDB-0207 | P0 | ModelHost 增加 --verify 离线校验模式 | ModelHostMain.cpp | 单模型输出 plugin_id 或逐字段差异；未知/禁用/字段不匹配时非零退出；不监听 RPC、不注册 |

## Phase 3 - 协议与全链路 ID

| 任务 ID | 优先级 | 实施内容 | 主要文件 | 完成标准 |
| --- | --- | --- | --- | --- |
| DCP-PDB-0301 | P0 | Proto 字段改为 int64 plugin_id | 两个 proto | 保留字段号，重新生成代码 |
| DCP-PDB-0302 | P0 | Worker 注册校验 plugin_id | PluginRegistry、PluginRegService | Model ID<=0 或 route 不一致时拒绝 |
| DCP-PDB-0303 | P0 | Worker 快照使用 plugin_id | WorkerComponent、SnapshotState | 快照不再包含 catalog_id |
| DCP-PDB-0304 | P0 | Master ModelIndex 使用 plugin_id | WorkerDirectory、ModelIndex | ListModels 的 id 来源统一 |
| DCP-PDB-0305 | P1 | 清理 Standalone/测试变量命名 | StandaloneApp、tests | 无 catalogId 历史变量 |

## Phase 4 - 运行数据库

| 任务 ID | 优先级 | 实施内容 | 主要文件 | 完成标准 |
| --- | --- | --- | --- | --- |
| DCP-PDB-0401 | P0 | 配置改名为 plugin_runtime_database_path | dcp.yaml、Worker/Standalone Config | 默认路径 data/plugin_runtime.db |
| DCP-PDB-0402 | P0 | PluginMetadataStore 表改为按 instance_id | PluginMetadataStore.* | 同 route 多实例不覆盖 |
| DCP-PDB-0403 | P0 | 保存/删除接口改为实例级 | WorkerComponent、回调链 | 删除一个实例不影响其他实例 |
| DCP-PDB-0404 | P1 | 取消持久化数据覆盖实时快照 | WorkerComponent.* | Master 只看到实时实例 |
| DCP-PDB-0405 | P1 | 旧 plugins.db 处理 | 启动逻辑/发布说明 | 不迁移，运行缓存可重建 |

## Phase 5 - 打包部署

| 任务 ID | 优先级 | 实施内容 | 主要文件 | 完成标准 |
| --- | --- | --- | --- | --- |
| DCP-PDB-0501 | P0 | package.sh 切换 plugins/models | package.sh | 新目录完整，旧目录不存在 |
| DCP-PDB-0502 | P0 | 重命名并改造 dcp-model-ctl | scripts/deploy/ | 传 --plugin_db 与明确 register_to；调用 Host 的 --verify 遍历 installed 模型并汇总 |
| DCP-PDB-0503 | P0 | 改造 dcp-plugins 代理路径 | scripts/deploy/dcp-plugins | 指向 plugins/models/bin/dcp-model-ctl；白名单放行 verify |
| DCP-PDB-0504 | P0 | install.sh 保护 plugin.db | scripts/deploy/install.sh | 升级不覆盖生产 DB |
| DCP-PDB-0505 | P0 | start.sh 显式传 config/endpoint | scripts/deploy/start.sh | 两种模式均正确加载配置和注册 Worker |
| DCP-PDB-0506 | P0 | stop.sh/systemd 清理旧路径 | stop.sh、dcp.service | 无 ZIP/Catalog 历史启动逻辑 |
| DCP-PDB-0507 | P1 | 更新 README/架构/部署文档 | README、docs、scripts README | 文档与正式目录一致 |

## Phase 6 - 测试与清理

| 任务 ID | 优先级 | 实施内容 | 主要文件 | 完成标准 |
| --- | --- | --- | --- | --- |
| DCP-PDB-0601 | P0 | 新增包内容自动检查 | scripts/test/test_package.sh | 必需/禁止文件全部验证 |
| DCP-PDB-0602 | P0 | 新增临时前缀安装升级测试 | test/scripts/ | plugin.db 保留，runtime DB 运行时创建 |
| DCP-PDB-0603 | P0 | Standalone 冒烟 | test/scripts/ | Model ID 正数并注册成功 |
| DCP-PDB-0604 | P0 | Distributed 冒烟 | test/scripts/ | ModelHost 注册 Worker，Master 可发现 |
| DCP-PDB-0605 | P0 | 历史关键词扫描 | CI 脚本 | 正式代码无 catalog/旧命名残留 |
| DCP-PDB-0606 | P1 | 输出升级说明和已知限制 | release notes | 明确已有 DB 不自动合并基线 |

## 10.1 推荐提交拆分

| 提交 | 建议标题 | 覆盖阶段 |
| --- | --- | --- |
| Commit 1 | database: add plugin schema, baseline data and generator | Phase 1 |
| Commit 2 | model-host: replace catalog matching with plugin registry lookup | Phase 2 |
| Commit 3 | protocol: rename catalog id to plugin id across master and worker | Phase 3 |
| Commit 4 | worker: rename and fix plugin runtime database | Phase 4 |
| Commit 5 | deploy: package and install model host with plugin database | Phase 5 |
| Commit 6 | test: add database, package, install and e2e coverage | Phase 6 |
| Commit 7 | docs: remove legacy catalog and model manager descriptions | Phase 6 |

# 11. 测试用例设计

## 11.1 测试命名规则

- 采用短名称：ResolveKnownModel、RejectUnknownModel、KeepMultipleInstances。
- 测试 ID 用分层前缀：DB、DATA、REG、LOAD、HOST、WORKER、RUNTIME、MASTER、PACKAGE、INSTALL、STANDALONE、DIST。
- 每个测试只验证一个主要行为，避免超长函数名和混合断言。
| ID | 名称 | 核心断言 |
| --- | --- | --- |
| DB-01 | CreatePluginDb | 执行 Schema 后只存在 plugin_info/model_info，版本为 1 |
| DB-02 | RejectOrphanModel | 不存在 plugin_info 时插入 model_info 失败 |
| DB-03 | RejectInvalidId | ID=0 或负数插入失败 |
| DB-04 | RejectDuplicatePlugin | 重复 type/name/version 插入失败 |
| DB-05 | CascadeDeleteModel | 删除 plugin_info 时 model_info 级联删除 |
| DATA-01 | LoadPluginData | Schema 与基线 SQL 可完整执行 |
| DATA-02 | CheckModelCount | 严格等于 13 |
| DATA-03 | KeepLegacyIds | 代表性 ID 1、5、13 与当前 catalog 一致 |
| DATA-04 | CheckDatabaseIntegrity | integrity_check=ok 且无外键错误 |
| REG-01 | ResolveKnownModel | 已登记、enabled 的模型返回正确 plugin_id |
| REG-02 | RejectUnknownModel | 未登记模型返回错误且不产生 0/-1 |
| REG-03 | RejectDisabledModel | enabled=0 时拒绝 |
| REG-04 | ResolveNormalizedVersion | V1.4 与数据库 1.4 可匹配 |
| REG-05 | RejectFieldMismatch | function_type/theory/institution/os 任一不匹配即拒绝 |
| REG-06 | RejectMissingDatabase | 只读打开不存在路径失败，不自动建库 |
| REG-07 | RejectInvalidSchema | 缺少表或 user_version 不支持时拒绝 |
| REG-08 | ResolveNormalizedFields | 字段首尾空白差异仍可匹配（Normalizer 生效） |
| LOAD-01 | LoadWithoutIdentity | ModelLoader 不暴露 ID 接口 |
| LOAD-02 | RunWithoutPluginDb | 本地 --input 模式不要求 plugin.db |
| LOAD-03 | RequirePluginDbForService | 服务模式缺 --plugin_db 时失败 |
| HOST-01 | StartKnownModel | ModelHost 注册 plugin_id 与 model/<id> |
| HOST-02 | StopBeforeRpcOnUnknownModel | 未知模型在监听 RPC 前退出 |
| HOST-03 | KeepPluginDbUnchanged | ModelHost 只读，不修改 plugin.db |
| HOST-04 | VerifyInstalledModels | --verify 对已登记模型输出 plugin_id 并成功退出；未知/字段不一致模型输出差异字段并非零退出 |
| WORKER-01 | AcceptModelPlugin | 合法 plugin_id/route 注册成功 |
| WORKER-02 | RejectInvalidModelId | plugin_id<=0 时拒绝 |
| WORKER-03 | RejectMismatchedRoute | plugin_id=1、route=model/2 时拒绝 |
| WORKER-04 | AcceptHostCompatibility | Host 预留类型不套用 Model 规则 |
| RUNTIME-01 | CreateRuntimeDb | 首次打开创建 plugin_runtime 表 |
| RUNTIME-02 | KeepMultipleInstances | 同 route_key 两个 instance 均保留 |
| RUNTIME-03 | UpdateOneInstance | 更新一个实例不影响另一个 |
| RUNTIME-04 | DeleteOneInstance | 删除一个实例不影响另一个 |
| RUNTIME-05 | IgnoreRuntimeIdentity | 运行库记录不能使未知插件变为已登记 |
| MASTER-01 | IndexModelByPluginId | 快照以 plugin_id 建立模型索引 |
| MASTER-02 | RejectConflictingModelRoute | 同 ID 映射不同 route 时冲突 |
| MASTER-03 | KeepModelReplicas | 同模型多实例均可调度，定义只展示一次 |
| PACKAGE-01 | CheckReleaseContents | 包含 plugin.db、ModelHost 和 ctl |
| PACKAGE-02 | RejectLegacyContents | 不含 JSON/SQL/ZIP/旧命名/runtime DB |
| PACKAGE-03 | CheckPackagedPluginDb | 包内数据库完整且 13 条 Model |
| PACKAGE-04 | ExcludeDemoModel | 正式包不含 demo_model/dcp_plugin_host |
| INSTALL-01 | InstallFreshPackage | 新安装生成正确目录和 plugin.db |
| INSTALL-02 | PreservePluginDbOnUpgrade | 重复安装不覆盖业务记录 |
| INSTALL-03 | CreateRuntimeDbOnStart | 运行库只在 Worker/Standalone 启动后创建 |
| STANDALONE-01 | StartStandaloneModels | Standalone 完成模型注册，ID>0 |
| STANDALONE-02 | IgnoreUnknownInstalledModel | 未知模型失败但核心进程保持运行 |
| DIST-01 | RegisterModelToWorker | 分布式注册目标为 Worker RPC |
| DIST-02 | DiscoverModelFromWorker | Master 经 Worker 快照发现模型 |
| DIST-03 | RestoreAfterWorkerRestart | Worker 重启后模型重新注册并恢复 |

## 11.2 CI 执行顺序

1. SQL Schema 与基线数据校验。
1. C++ 单元测试：ModelLoader、ModelRegistry、Worker、Master。
1. ModelHost → Worker 组件测试。
1. Worker → Master 集成测试。
1. 正式包生成和包内容检查。
1. 临时前缀新安装/升级测试。
1. dcp-model-ctl verify 离线预检全部 installed 模型。
1. Standalone 冒烟。
1. Distributed 冒烟。
1. 历史关键词扫描。

## 11.3 阶段测试门槛

| 阶段 | 发布门槛 |
| --- | --- |
| Phase 1 | DB-01~05、DATA-01~04 全通过 |
| Phase 2 | REG-01~08、LOAD-01~03、HOST-01~04 全通过 |
| Phase 3 | WORKER-01~04、MASTER-01~03 全通过 |
| Phase 4 | RUNTIME-01~05 全通过 |
| Phase 5 | PACKAGE-01~04、INSTALL-01~03 全通过 |
| Phase 6 | STANDALONE、DIST 与历史关键词扫描全通过 |

# 12. 发布、升级、回滚与风险控制

## 12.1 发布顺序

1. 先在 CI 生成并审查 plugin.db 内容。
1. 在隔离环境安装新包，验证 13 条模型 ID。
1. 运行 dcp-model-ctl verify 校验全部 installed 模型可解析；存在差异时先修正 plugin_data.sql 或模型包，再继续切换。
1. 先验证 Standalone，再验证 Distributed。
1. 分布式环境同步升级 Master、Worker、dcp_model_host 和 Proto 生成代码。
1. 生产切换前备份旧安装目录、旧 plugins.db 和模型目录。
1. 启动后核对 ModelHost 日志、Worker 注册、Master ListModels 和 plugin_runtime.db。

## 12.2 升级保护

- 安装前备份 `<prefix>/data/plugin.db`，即使安装脚本设计为不覆盖。
- 旧 `plugins.db` 作为运行缓存不迁移；保留备份用于排障，确认新系统稳定后删除。
- 不自动删除旧 `plugins/model_manager/`；安装成功后由明确清理步骤移走，避免回滚无文件。
- Model 目录迁移建议先复制到 `plugins/models/installed/`，验证成功后再清理旧目录。
- ID 重映射：plugin_id 全量以当前 catalog 为准，与历史 catalog 的旧 ID 不兼容；
  升级后 route_key（model/<plugin_id>）随之变化，依赖旧模型 ID 的外部系统需同步调整。

## 12.3 回滚方案

| 步骤 | 操作 |
| --- | --- |
| R-01 | 停止新版本 DCP 与 dcp_model_host |
| R-02 | 恢复旧 bin/conf/scripts 和 plugins/model_manager 目录 |
| R-03 | 恢复旧 data/plugins.db（如需复现旧运行状态） |
| R-04 | 新 data/plugin.db 保留但旧版本不读取；不得删除以免丢失后续数据 |
| R-05 | 启动旧版本并验证旧 Catalog 链路 |
| R-06 | 记录回滚原因，禁止在未分析前反复覆盖数据库 |

## 12.4 主要风险

| 级别 | 风险 | 后果 | 控制措施 |
| --- | --- | --- | --- |
| 高 | Model 信息字段与基线 SQL 不一致 | ModelHost 无法解析 ID | 统一 Normalizer（DCP-PDB-0203）；切换前运行 dcp-model-ctl verify 离线预检（DCP-PDB-0207） |
| 高 | 包内新数据库覆盖生产 plugin.db | 丢失后续动态数据 | install.sh 默认保留；安装前备份；增加升级测试 |
| 高 | 分布式注册地址仍指向 Master | 模型无法注册 Worker | start.sh 显式传 Worker endpoint；DIST-01 自动验证 |
| 中 | Proto 混合版本 | 字段语义混乱 | 同步发布；保留字段号；限制 ID 在 int32 范围内直至完成升级 |
| 中 | 旧目录与新目录并存 | 脚本启动错误二进制 | 绝对路径；安装后检查进程 cmdline；最终清理旧目录 |
| 中 | 已有生产 DB 不自动吸收新 Git 基线 | 新模型在升级环境不可用 | 当前发布说明明确；verify 可现场列出不可解析模型及差异字段；后续优先实现 dcp-model-ctl import/update |
| 低 | SQL 文件与生成 DB 不一致 | 包内容不可追踪 | CI 每次从 Git SQL 重建，不提交二进制 DB 到源码仓库 |

# 13. 最终验收与 Definition of Done

- □ 正式源码和脚本中不再读取 PROPOGATION.json。
- □ `rg` 在正式代码中找不到 catalog_id、catalogId、GetCatalogId、m_catalogId、--catalog、catalog_path。
- □ 构建目标为 dcp_model_host，正式控制脚本为 dcp-model-ctl。
- □ 正式目录为 plugins/models/；不存在 plugins/model_manager/。
- □ 包内存在 data/plugin.db，含 13 条经审核的 Model 基线。
- □ 包内不存在 plugin_schema.sql、plugin_data.sql、PROPOGATION.json、extract-plugins.sh、zips/、plugin_runtime.db。
- □ ModelHost 服务模式启动前从 plugin.db 获得 plugin_id > 0。
- □ 未知、禁用或信息不一致模型不能监听 RPC 或注册 Worker。
- □ dcp-model-ctl verify 对全部 installed 模型通过，或输出可解释的逐字段差异。
- □ Worker 拒绝 plugin_id<=0 或 route_key 不匹配的 Model。
- □ plugin_runtime.db 按 instance_id 保存，多实例不覆盖。
- □ Master 使用 plugin_id 建立 ModelIndex，ListModels 返回正确正数 ID。
- □ 新安装复制 plugin.db；升级安装保留已有 plugin.db。
- □ Standalone 与 Distributed 自动化冒烟均通过。
- □ 全部测试用例和历史关键词扫描进入 CI。
- □ 发布说明记录“已有 plugin.db 暂不自动合并新 Git 基线”的限制。

## 13.1 进度跟踪模板

| 任务 ID | 阶段 | 优先级 | 状态 | 负责人/提交 | 任务 |
| --- | --- | --- | --- | --- | --- |
| DCP-PDB-0001 | Phase 0 | P0 | 未开始 |  | 保存当前构建、单测、Standalone/Distributed 冒烟结果 |
| DCP-PDB-0002 | Phase 0 | P0 | 未开始 |  | 采集生产 plugins.db 中 route_key/type/catalog_id |
| DCP-PDB-0003 | Phase 0 | P0 | 未开始 |  | 记录生产二进制 SHA256 与版本 |
| DCP-PDB-0101 | Phase 1 | P0 | 未开始 |  | 新增 plugin_schema.sql |
| DCP-PDB-0102 | Phase 1 | P0 | 未开始 |  | 将 13 条正式 models 转换为 plugin_data.sql（剔除 id=14 测试占桩） |
| DCP-PDB-0103 | Phase 1 | P0 | 未开始 |  | 新增 generate_plugin_db.py |
| DCP-PDB-0104 | Phase 1 | P0 | 未开始 |  | package.sh 生成 plugin.db |
| DCP-PDB-0105 | Phase 1 | P1 | 未开始 |  | 新增 DB 生成测试 |
| DCP-PDB-0201 | Phase 2 | P0 | 未开始 |  | ModelManager 目录和目标重命名 |
| DCP-PDB-0202 | Phase 2 | P0 | 未开始 |  | ModelLoader 删除 Catalog 职责 |
| DCP-PDB-0203 | Phase 2 | P0 | 未开始 |  | 新增 ModelRegistry（含字段规范化 Normalizer） |
| DCP-PDB-0204 | Phase 2 | P0 | 未开始 |  | ModelHostMain 增加 --plugin_db |
| DCP-PDB-0205 | Phase 2 | P0 | 未开始 |  | RegistrationHelper 使用 plugin_id |
| DCP-PDB-0206 | Phase 2 | P0 | 未开始 |  | 新增 ModelRegistry/ModelHost 测试 |
| DCP-PDB-0207 | Phase 2 | P0 | 未开始 |  | ModelHost 增加 --verify 离线校验模式 |
| DCP-PDB-0301 | Phase 3 | P0 | 未开始 |  | Proto 字段改为 int64 plugin_id |
| DCP-PDB-0302 | Phase 3 | P0 | 未开始 |  | Worker 注册校验 plugin_id |
| DCP-PDB-0303 | Phase 3 | P0 | 未开始 |  | Worker 快照使用 plugin_id |
| DCP-PDB-0304 | Phase 3 | P0 | 未开始 |  | Master ModelIndex 使用 plugin_id |
| DCP-PDB-0305 | Phase 3 | P1 | 未开始 |  | 清理 Standalone/测试变量命名 |
| DCP-PDB-0401 | Phase 4 | P0 | 未开始 |  | 配置改名为 plugin_runtime_database_path |
| DCP-PDB-0402 | Phase 4 | P0 | 未开始 |  | PluginMetadataStore 表改为按 instance_id |
| DCP-PDB-0403 | Phase 4 | P0 | 未开始 |  | 保存/删除接口改为实例级 |
| DCP-PDB-0404 | Phase 4 | P1 | 未开始 |  | 取消持久化数据覆盖实时快照 |
| DCP-PDB-0405 | Phase 4 | P1 | 未开始 |  | 旧 plugins.db 处理 |
| DCP-PDB-0501 | Phase 5 | P0 | 未开始 |  | package.sh 切换 plugins/models |
| DCP-PDB-0502 | Phase 5 | P0 | 未开始 |  | 重命名并改造 dcp-model-ctl（含 verify 预检） |
| DCP-PDB-0503 | Phase 5 | P0 | 未开始 |  | 改造 dcp-plugins 代理路径（放行 verify） |
| DCP-PDB-0504 | Phase 5 | P0 | 未开始 |  | install.sh 保护 plugin.db |
| DCP-PDB-0505 | Phase 5 | P0 | 未开始 |  | start.sh 显式传 config/endpoint |
| DCP-PDB-0506 | Phase 5 | P0 | 未开始 |  | stop.sh/systemd 清理旧路径 |
| DCP-PDB-0507 | Phase 5 | P1 | 未开始 |  | 更新 README/架构/部署文档 |
| DCP-PDB-0601 | Phase 6 | P0 | 未开始 |  | 新增包内容自动检查 |
| DCP-PDB-0602 | Phase 6 | P0 | 未开始 |  | 新增临时前缀安装升级测试 |
| DCP-PDB-0603 | Phase 6 | P0 | 未开始 |  | Standalone 冒烟 |
| DCP-PDB-0604 | Phase 6 | P0 | 未开始 |  | Distributed 冒烟 |
| DCP-PDB-0605 | Phase 6 | P0 | 未开始 |  | 历史关键词扫描 |
| DCP-PDB-0606 | Phase 6 | P1 | 未开始 |  | 输出升级说明和已知限制 |

# 附录 A：文件级变更索引

| 动作 | 路径 | 说明 |
| --- | --- | --- |
| 新增 | resources/db/plugin_schema.sql | Schema v1 |
| 新增 | resources/db/plugin_data.sql | 13 条 Model 基线 |
| 新增 | scripts/build/generate_plugin_db.py | 生成和校验 plugin.db |
| 重命名 | src/plugins/ModelManager/ → ModelHost/ | 组件职责统一 |
| 新增 | src/plugins/ModelHost/Registry/ModelRegistry.* | 插件身份只读查询 |
| 修改 | src/plugins/ModelHost/Loader/ModelLoader.* | 删除 Catalog 职责 |
| 修改 | src/common/Protocol/WorkerPlugin/plugin_registration.proto | plugin_id |
| 修改 | src/common/Protocol/MasterWorker/worker_control.proto | plugin_id |
| 修改 | src/worker/PluginManager/PluginRegistry.* | 注册校验 |
| 修改 | src/worker/PluginManager/PluginMetadataStore.* | plugin_runtime.db / instance 主键 |
| 修改 | src/worker/WorkerApp.*、Config | 配置键和持久化回调 |
| 修改 | src/standalone/StandaloneApp.*、Config | 配置键和 plugin_id |
| 修改 | src/master/Worker/WorkerDirectory.* | ModelIndex 使用 plugin_id |
| 修改 | src/master/Application/Model/ModelIndex.h | 领域命名 |
| 重命名 | scripts/deploy/model-manager-ctl → dcp-model-ctl | 控制脚本（含 verify 离线预检） |
| 修改 | scripts/deploy/dcp-plugins | 新路径 |
| 修改 | scripts/build/package.sh | DB 生成、新目录、删除 ZIP/Catalog、清理 README.txt 残留引用 |
| 修改 | scripts/deploy/install.sh | 新安装/升级 DB 保护 |
| 修改 | scripts/deploy/start.sh、stop.sh | 配置、endpoint、新路径 |
| 修改 | scripts/deploy/dcp.service | 删除解压和固定模式 |
| 修改 | config/dcp.yaml | plugin_runtime_database_path，删除 catalog_path |
| 删除 | config/PROPOGATION.json | 转为 Git SQL 基线后删除运行依赖 |
| 修改 | test/plugins、test/worker、test/master、test/standalone | 新增/调整测试 |
| 新增 | test/scripts/test_package.sh | 包和安装测试 |

# 附录 B：验收命令集

## B.1 历史名称扫描

```text
rg -n \
  'dcp_model_manager|model-manager-ctl|plugins/model_manager|catalog_id|catalogId|GetCatalogId|'\
  'm_catalogId|--catalog|catalog_path|PROPOGATION\.json|extract-plugins\.sh' \
  src scripts config resources test
```

## B.2 包内容检查

```text
tar -tzf build/dist/<package>.tar.gz | sort

# 必须存在
tar -tzf <package>.tar.gz | grep -E 'data/plugin.db|plugins/models/bin/dcp_model_host|plugins/models/bin/dcp-model-ctl'

# 必须不存在
if tar -tzf <package>.tar.gz | grep -E \
  'PROPOGATION|plugin_schema.sql|plugin_data.sql|model_manager|extract-plugins|/zips/|plugin_runtime.db'; then
  exit 1
fi
```

## B.3 数据库检查

```text
sqlite3 data/plugin.db 'PRAGMA integrity_check;'
sqlite3 data/plugin.db 'PRAGMA foreign_key_check;'
sqlite3 data/plugin.db 'PRAGMA user_version;'
sqlite3 data/plugin.db "SELECT COUNT(*) FROM plugin_info WHERE type='model';"
sqlite3 data/plugin.db "SELECT id,name,version FROM plugin_info ORDER BY id;"
```

## B.4 运行进程检查

```text
ps -ef | grep -E 'dcp_(master|worker|standalone|model_host)' | grep -v grep

# 确认 ModelHost 参数
tr '\0' ' ' < /proc/<pid>/cmdline

# 运行数据库实例检查
sqlite3 data/plugin_runtime.db \
  'SELECT instance_id,route_key,plugin_id,rpc_endpoint,plugin_type FROM plugin_runtime ORDER BY route_key,instance_id;'
```

—— 文档结束 ——
