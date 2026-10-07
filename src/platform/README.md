# 统一 Platform 节点

`PlatformApp` 直接装配控制与执行组件；一个程序通过配置选择三种部署角色。
不组合或链接旧 MasterApp/WorkerApp/StandaloneApp，不在 Platform 进程中加载算法。

| 角色 | 运行能力 |
|---|---|
| combined | HTTP/Job/节点目录 + 插件登记/租约/转发；本地 TaskService 直接派发 |
| control | HTTP/Job/节点目录；通过 RPC 向执行节点派发 |
| execution | 向 control_endpoint 登记，上报完整插件描述，承接插件登记与执行 |

`core/task/TaskTree` 是纯值核心，按一个根请求维护任务作用域、冻结发布、子任务深度与数量。
同步、UUID 颁发、节点选择与 RPC 接线在外围；TaskTree 当前尚未接入生产派发。
作用域关闭仅撤销创建子调用的权限，不表示远端算法或完成回调已经排空。

生命周期串行化并支持重启，每次启动更换节点进程 UUID。启动失败逆序回滚；停止先关闭
HTTP/Job 和执行准入，再排空任务与 RPC，停止本地/远程报告，最后停止目录和投影。
combined 的节点报告直接调用目录并定期更新租约，不建立本机 Master→Worker 回环 RPC。

目前使用 HTTP v2/RPC v4 Compute 链，正式工作流、子任务 RPC 和声学产物切换在继续实施。
详见 `docs/remediation/platform-4.0-functional.md`，测试入口为 `--suite platform`。

正式组件仅由 dcp_platform_core/runtime/rpc/app 编译；对应 core/runtime/rpc/app 目录。
旧 App/配置装配及 master/worker/standalone 程序已移除。安装、打包和启停只使用 platform，
配置为 conf/platform.yaml；插件/SDK 产物在后续声学迁移阶段切换。
