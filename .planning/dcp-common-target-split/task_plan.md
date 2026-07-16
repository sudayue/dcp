# dcp_common CMake 职责拆分计划

## 目标

在不移动现有源码目录、不提前细拆执行层的前提下，将聚合目标 `dcp_common` 替换为职责明确的
`dcp_protocol`、`dcp_config`、`dcp_runtime_support`，保留现有 `dcp_log`，并让各消费者只声明直接依赖。

## 边界

- 保留 `src/common` 当前物理目录结构。
- 四组共享 proto 暂时统一归入 `dcp_protocol`。
- 配置解析归入 `dcp_config`。
- 请求鉴权、指标和共享运行时头文件归入 `dcp_runtime_support`。
- 不新增 `dcp_base`、`dcp_execution` 等更细目标。
- 不修改用户已有的 `.planning/.active_plan` 和其他未提交文件。

## 阶段

- [x] 阶段 1：盘点现有源文件、公开头文件和消费者的直接依赖。
- [x] 阶段 2：定义新 CMake 目标，迁移跨层运行时常量。
- [x] 阶段 3：迁移生产目标与测试目标，移除 `dcp_common`。
- [x] 阶段 4：执行格式化、完整构建与完整测试。
- [x] 阶段 5：按规范与需求双轴审查，修正并完成提交准备。

## 验收标准

- CMake 中不存在 `dcp_common` 目标或链接引用。
- 新目标只公开自身头文件要求的依赖，私有实现依赖不向下游传播。
- 现有测试按实际职责链接新目标，并继续覆盖配置、模型与指标行为。
- `./scripts/build.sh` 和 `./scripts/run_tests.sh` 全部通过，无新增编译警告。

## 错误记录

| 时间 | 问题 | 处理 |
|---|---|---|
| 2026-07-17 | 初次读取 UUID 头时误用 `Utils/Uuid.h` | 通过 `rg --files` 定位到 `Uuid/Uuid.h`，未改动代码 |
| 2026-07-17 | 初次假定 ResultJson 有独立子目录 CMake | 通过目标搜索定位到 `src/plugins/CMakeLists.txt` |
| 2026-07-17 | 首次完整构建时 `RemoteJobExecutorTest` 找不到 `plugins/PluginConstants.h` | 测试直接使用插件 SDK 头，补充 `dcp::plugin_sdk` 直接依赖 |
| 2026-07-17 | 第二次完整构建时四个 Master 测试找不到 `nlohmann/json.hpp` | 测试直接解析 JSON，补充 `nlohmann_json` 直接依赖 |
| 2026-07-17 | 第三次完整构建时插件元数据测试找不到 `sqlite3.h` | 该测试直接调用 SQLite，补充 `SQLite::SQLite3` 直接依赖 |
| 2026-07-17 | 首次补 SQLite 时匹配到相同链接行的首个测试 | 立即检查行号并将依赖移到插件元数据测试，未执行错误构建 |
| 2026-07-17 | 第四次完整构建时注册会话测试找不到 brpc 头 | 测试直接实现 brpc 服务，补充 `dcp::brpc` 直接依赖 |
| 2026-07-17 | 沙箱内暂存失败，`.git/index.lock` 只读 | 按已批准的 `git add` 权限在沙箱外暂存限定文件 |
| 2026-07-17 | 合并审查修正的首次补丁因 include 上下文不匹配而未应用 | 读取文件当前内容后拆成三个小补丁成功应用 |
