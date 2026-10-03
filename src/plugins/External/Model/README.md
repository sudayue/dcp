# 外部 Model 接入

本模块接入既定的 `model_info.json + lib/` 包，不向模型元数据加入 DCP 身份字段。

- `ModelPackage` 读取外部名称、版本、函数 ABI、容量和算法路径，计算全包 SHA-256。
- `ModelLibrary` 独占动态库，支持 `string_ref` 与 `cstr`；隔离异常并释放 `malloc/strdup` 输出。
- `ModelExecutor` 将模型调用适配到平台执行合同。

包摘要使用 `dcp.model.package.v1` 域标识，按相对文件名排序，逐个写入 8 字节大端文件名长度、
文件名、8 字节大端文件长度和原始文件内容。时间、权限和绝对安装路径不参与摘要。
文件符号链接必须指向包内文件，目录符号链接需要在打包时展开。发布包在运行时保持只读。

当前 P2 子阶段仍使用原身份和 v2 装配入口；统一身份、执行接口和 `dcp_model` 启动入口将在同阶段替换，
不能将本次模块拆分作为 P2 已完成的证据。完整目标见 [声场集成计划](../../../../docs/acoustic-integration-plan.md)。
