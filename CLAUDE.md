# CLAUDE.md

本文件用于约束在本仓库中的代码修改。当前项目为 C++17 + brpc + CMake/Ninja 的分布式计算平台。

## 构建、测试与打包

所有操作通过 `scripts/` 下的正式入口执行，不直接调用底层 CMake、Ninja 或 CTest：

```bash
./scripts/build.sh debug
./scripts/build.sh release
./scripts/build.sh clean

./scripts/run_tests.sh debug
./scripts/run_tests.sh debug --suite master
./scripts/run_tests.sh debug --suite worker --regex task
./scripts/run_tests.sh release --suite system --list
./scripts/run_tests.sh debug --xml

./scripts/build/package.sh distributed release
./scripts/build/package.sh standalone release
```

测试 suite 从当前 CTest 标签动态生成。模块集合包括 `smoke/common/master/worker/bellhop/plugin/standalone/scripts`，层级集合包括 `unit/integration/system`；多个 suite 取并集，`--regex` 再取交集。

## 当前架构

```text
Client --HTTP--> Master --brpc--> Worker --brpc--> Plugin Process
```

- `dcp_master`：`MasterApp` 装配 HTTP、Job、Worker 会话和 RuntimeDb 运维投影。
- `dcp_worker`：`WorkerApp` 装配 `PluginService`、`TaskService`、`MasterSession` 和两个 RPC 边界。
- `dcp_model_host`：加载 `model_info.json + lib/*.so`，按动态函数名调用 `string_ref` 或 `cstr` 模型入口。
- `dcp_plugin_host`：加载 `plugin.yaml + IPlugin .so`。
- `dcp_standalone`：同进程组合正式 `MasterApp` 与 `WorkerApp`，仍走 localhost RPC，不维护本地任务旁路。

Plugin Process 由部署系统管理并主动向 Worker 注册；Worker 不扫描、解压或拉起插件。Master 不直接管理 Plugin Process。

## 关键模块

```text
src/common/       Proto、配置、日志、身份与网络工具
src/master/       HTTP、Job、Worker 会话、RuntimeDb
src/worker/       Plugin 注册/租约/路由、Task、MasterSession
src/plugins/      内部合同、统一 Runtime、身份解析、Model/Host 宿主
src/standalone/   正式 MasterApp + WorkerApp 组合根
```

依赖方向：

```text
common <- master
common <- worker
common <- plugins
master + worker <- standalone
```

Worker 产品代码不得依赖 `dcp_master_core`；Master 不依赖 Worker 或 Plugin 宿主实现。跨模块依赖只允许出现在 Standalone 组合根和明确的集成测试中。

## Plugin 合同

- `plugin.db` 使用 Schema v4，只保存静态身份：`plugin_id/plugin_type/name/package_version/enabled`。
- `plugin_runtime.db` 是 Master/Standalone 的单向运维投影，不参与任务路由。
- `PluginIdentityResolver` 是读取静态身份与版本诊断的唯一数据库边界。
- `PluginRuntime` 统一同步/异步执行，所有请求共享 `maxRunning/maxQueued`，终态记录和结果字节有界。
- `RegistrationSession` 主动注册、续租、Worker 重启后重注册，并在停止时注销。
- Worker 的 `PluginDirectory` 是实时实例、租约和路由的唯一权威；租约或健康失效必须触发完整移除事务。

## 生命周期约束

- App 的 `Start/Stop` 必须串行化、幂等并支持失败回滚。
- 组件按依赖顺序启动，按逆序停止。
- 回调在构造期固定，在内部锁外调用并隔离异常。
- endpoint 必须在启动前固定；生产发布地址不得使用动态端口或不可反连通配地址。
- Standalone 先启动 Master 控制面，再启动 Worker，Worker 注册成功后才发布 ready。

## 编码规范

- C++17，4 空格，行宽 120，中文注释。
- 类型/函数 PascalCase，局部变量 camelCase，成员 `m_` 前缀，枚举值 `k` 前缀。
- 公开模块保持小而稳定；优先拆私有函数，不为未知实现创建 Manager/Factory/Interface。
- 禁止裸指针拥有资源、C 风格数组和宏常量。
- Proto 只停留在 RPC 边界，核心业务类型保持 proto-free。
- Include 顺序：对应头文件、标准库、第三方、项目头文件。
- 默认 `-Wall -Wextra -Wpedantic -Werror`；生成 Proto 源可单独关闭 `-Werror`，生产核心目标不得整体豁免。
- Commit 格式：`<type>(<scope>): <中文描述>`，不写 AI Agent 署名或生成记录。

更完整的现行说明见 `README.md`、`docs/architecture.md`、`docs/reference.md` 和各模块 README。
