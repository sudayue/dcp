# DCP 插件 SDK

作者接口为 `<dcp/plugin/Abi.h>`。`find_package(DcpPluginAbi CONFIG REQUIRED)`
提供 `dcp::plugin_abi`，只传播 C 头的包含路径。插件用自己的配方准备算法及第三方依赖。

动态库导出 `dcp_plugin_entry_v1`，用 `dcp_plugin_publish_api` 按宿主容量写入函数表并报告插件实现长度。
宿主只读取 `struct_size` 完整覆盖的字段，必需前缀结束于 `destroy`。`describe` 发布
`DCP_PLUGIN_DESCRIPTION`。`open_input` 与 `close_input` 可成对提供，供算法逐块追加输入或按长度直接恢复原生表示。
执行正文按字节借用，结果发送或丢弃后归还缓冲。宿主在输入、结果、算法全部排空后销毁实例并卸载动态库。

有子调用需求的插件使用 `call.workflow`。该扩展按表长读取，按窗口惰性产生输入，在消费回调内处理完成的子结果。
窗口、取消、期限和实际回执由宿主统一管理。

子调用用 `UNAVAILABLE` 表示输运失败、实例已变或未派发。具体原因在诊断中，
是否已开始及是否仍可能执行由 `NOT_STARTED` 和 `MAY_CONTINUE` 表达。

ABI v1 只允许在有 `struct_size` 协商的结构尾部追加可选字段，原有字段的布局和语义固定。
其他结构保持原布局。不兼容的变更使用新的 `dcp_plugin_entry_v2` 入口。

Acoustic、Model 安装组件分别交付 `plugin.json`、`lib/` 下的动态库及作者维护的 `config/plugin.json`，
共用 `bin/dcp_plugin_host`。清单的 `configuration` 指向必须随包保存的 JSON 对象。`identity` 指定内建身份或 Model 目录匹配，`snapshot` 指定是否保留输入快照。实例 YAML 保留部署参数，
可在 `plugin_config` 中覆盖业务默认值。合并时，嵌套对象递归合并，其他类型整体替换。
宿主将最终 JSON 交给 `create`，字段由插件校验。
静态清单中的 `identity` 可为 `builtin` 或 `model`，默认 `builtin`。`snapshot` 默认关闭。
动态发布描述中的 `host` 可声明 `default_timeout_s`、`timeout_overridable`、
`threads_per_execution` 和 `instance_overridable`。清单及策略中的未知字段会被拒绝。

在安装根运行 `bin/dcp_plugin_host --package=plugins/acoustic --inspect` 可查看包默认发布声明。inspect 拒绝实例配置，实例发布与有效部署参数通过 describe_config 查询。
启动时用 `--config` 指定实例 YAML，用 `--package` 或 YAML 的 `package` 指定插件包。
Model 实例的 `plugin_config.model_dir` 指向含 `model_info.json` 和 `lib/` 的外部算法包。

## 安装作者头

~~~sh
DCP_OFFLINE=1 ./scripts/build.sh release --sdk-only
cmake --install build/release --prefix /opt/dcp-sdk --component plugin_abi
~~~

在插件 CMake 中使用 `DcpPluginAbi` 和 `dcp::plugin_abi`。独立构建和打包参见 [插件开发](../docs/plugin-development.md)。
