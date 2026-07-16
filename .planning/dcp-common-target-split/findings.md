# 调研记录

## 初始结论

- `dcp_common` 当前同时编译配置、鉴权、指标和四组 proto，并公开传播 brpc、yaml-cpp、OpenSSL 与 `dl`。
- `dcp_log` 已是独立目标，可以直接保留。
- `kBrpcProtocol` 位于 `AppConfig.h`，导致只需要 RPC 协议默认值的注册、Worker 通道代码依赖整个配置接口；应迁入中性的运行时默认值头文件。
- 物理目录无需随 CMake 目标立即调整，先用构建边界验证职责划分。
- `.planning/.active_plan` 和 `plugin-result-struct` 是用户已有的未提交工作，本任务使用独立目录记录且不修改活动计划指针。

## 待确认依赖

- `scheduler.pb.h`、`MasterWorkerControl.pb.h` 等生成头存在相互引用，`dcp_protocol` 需同时公开构建根与 `Proto` 生成目录。
- `PluginRequestAuth.h` 公开 proto 类型，`PluginMetrics.h` 公开 bvar 类型，因此 `dcp_runtime_support` 公开依赖 `dcp_protocol` 与 brpc；OpenSSL 仅为实现依赖。
- `AppConfig.h` 公开 `LogConfig`，因此 `dcp_config` 公开依赖 `dcp_log`；yaml-cpp 只出现在实现中。
- Master、Worker 的公开头直接暴露配置、proto 和 brpc 类型，相关目标需公开链接配置、协议、运行时支持及 brpc。
- `dcp_external_includes` 是旧聚合目标的宽泛系统 include 入口；新目标先依靠各导入目标传播精确 include，最终由完整构建验证。

## 双轴审查

- 规范审查发现 `WorkerSchedulerClient.cpp` include 分组不符合仓库顺序，已修正。
- 规范与规格审查都指出 Master/Worker 测试仍声明统一宽依赖，已按测试直接 include 收窄。
- 规格审查指出 `DcpDependencies.cmake` 遗留 `dcp_common` 注释；确认宽泛的 `dcp_external_includes` 已无消费者后一起删除。
- 未发现架构方案遗漏、越界修改或错误实现。
- 复审确认原发现均已解决；额外发现新增依赖指南仍引用已删除的宽泛 include 目标，已改为 owning target 直接依赖规则。
