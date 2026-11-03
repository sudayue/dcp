# plugins — 插件子系统

framework 提供作者接口、统一执行入口、登记会话与进程装配；FastAcoustic 与 model 是正式独立插件实现，
分别生成 dcp_plugin_acoustic 与 dcp_plugin_model 进程。
源码按具体插件业务和加载器组织；公共合同不维护 Builtin/External 来源分类。

具体执行器依赖作者接口与领域实现，具体 Main 选择加载器并调用 PluginHostApp。
ModelPackage/ModelLibrary 维护 model_info.json+lib/ 及既有 string_ref/cstr ABI，通用框架不解析 Model 包。
Model 包的 function_type 必填，结合外部名称匹配预置 SQL 生成的 plugin.db，版本独立确定运行发布；目录提供 model_id/plugin_id。
实际导入名确定运行实例，运维生成端口和独立缓存、日志，不预写 Model 实例 YAML，也不手工指定模型身份。
Platform 与框架不互相链接实现，框架不链接声学/环境；当前不安装通用插件 SDK。


运维 import/export 仅迁移 Model，每个所选实例一个 `dcp_plugin_model_<实例名>_v<版本>.tar.gz`。
普通 Model 导入按 `name小写_function_type小写` 自动命名，`model_version` 缺失默认 1.0，不再回退 version；
原始元数据不改写。Model 重复导入由客户端确认后分配编号，每个 plugin_id 跨版本最多 16 份。
export --all 只选择 Model，--type model 保留为兼容写法；内置声学仍通过 DCP 全量包及既有组件流程管理，
声学实例导出和声学迁移包导入明确拒绝。
导出默认进入安装根/exports/的时间戳目录；完整命令和事务约束见 docs/reference.md。
