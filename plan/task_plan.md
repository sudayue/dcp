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

## 4. 阶段状态

| 阶段 | 主题 | 状态 |
| --- | --- | --- |
| Phase 0 | 基线冻结与诊断（DCP-PDB-0001~0003） | 本地完成；生产采集待回填 |
| Phase 1 | 数据库基线与打包生成（0101~0105） | 完成 |
| Phase 1R | 评审整改与阶段收口 | 完成 |
| Phase 2 | ModelHost 与 ModelRegistry（0201~0207） | 核心实现及阶段测试完成；HOST-01 全进程注册验收待补 |
| Phase 3 | 协议与全链路 plugin_id（0301~0305） | 未开始 |
| Phase 4 | plugin_runtime.db 整改（0401~0405） | 未开始 |
| Phase 5 | 打包部署与目录收口（0501~0507） | 未开始 |
| Phase 6 | 完整测试与历史清理（0601~0606） | 未开始 |

> 每 Phase 完成标准、建议提交拆分见方案文档 §10、§10.1；阶段测试门槛见 §11.3。
> 每 Phase 必须：构建通过（`./scripts/build.sh`）、全量测试通过（`./scripts/run_tests.sh`）、clang-format、无新增警告。

## 4.1 Phase 1R - 评审整改与阶段收口

1. 修正数据库生成器的固定数量与 ID 全集校验，并增加失败测试。
2. 修复 ModelHost 重命名后的 CMake 测试路径，恢复可构建状态。
3. 收敛 ModelRegistry 的 SQLite RAII/错误模型，捕获模型 JSON 类型错误。
4. 用注册输入结构替代九参数接口，检查 Phase 2 的 int64 到 int32 兼容边界。
5. 增加 ModelRegistry、RegistrationHelper 与 ModelHost CLI 的阶段测试。
6. 修正文档中的阶段依赖和当前状态，完成格式化、构建、全量测试与代码复审。

## 5. 范围边界（违者停止并请示）

- 不实现模型新增/卸载/启停/import/export API；不实现 ZIP 管理；不动 PROPOGATION 拼写。
- 正式包排除源码插件与 demo_model。
- plugin.db 为首个 Schema 版本（user_version=1），不实现迁移框架。
- 额外发现的问题先记录到 findings.md，由用户确认后再处理。

## 6. 遇到的错误

| 错误 | 尝试次数 | 解决方案 |
| --- | --- | --- |
| e2e 冒烟相对路径失败：`build/debug/src/master/dcp_master: No such file or directory`（脚本 cd 到 RUNTIME_ROOT 后相对 --build-dir 失效；standalone 同样原因静默 exit=1） | 1 | 传绝对路径 `--build-dir "$PWD/build/debug"` 重跑 |
| Phase 2 重命名后 CMake 仍引用 `src/plugins/ModelManager/Loader/ModelLoader.cpp` | 1 | Phase 1R 更新测试目标到 ModelHost，并补齐新公共接口测试 |
| 清理 ModelHostService 未使用成员时补丁受格式化后上下文变化影响 | 2 | 缩小补丁上下文后应用 |
| plugin suite 中 RegistrationSessionTest 两例无法监听 `127.0.0.1:0`，同测试稍早通过 | 1 | 单独重跑并检查残留进程/测试隔离；不重复整套命令 |
| 新增 ModelLoader 安全测试的 JSON fixture 多写一个引号，导致用例在路径校验前失败 | 1 | 修正 fixture 后重跑，确认绝对路径、符号链接越界和环境恢复均实际命中目标分支 |
