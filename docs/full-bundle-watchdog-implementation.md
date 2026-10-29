# DCP 1.6.1 全量交付与单看门狗实施记录

## 可恢复监督实施（2026-10-29，主体完成，保留已知问题）

目标：受管原生进程拥有运行描述、冻结配置、管理端口和 console；看门狗异常退出后核验接管，
在线状态零描述子进程，配置变化独立展示。manual/systemd 同时覆盖；正常 stop/restart 语义保持。
非目标：恢复已退出进程中的任务、重放请求、无中断接管旧版进程、部署或发布用户环境。
接口：版本化本机管理协议与运行记录，CLI JSON 仅增字段，公共 RPC/HTTP/算法 ABI 不变。

阶段与验收：
1. 原生运行记录、控制端口、初始化授权、独立 console 与三个正式入口：已实现，三个正式程序构建通过。
2. 持久监督意图、预算、接管与停止/维护恢复：已实现，真实恢复矩阵、角色维护提交前/后恢复与安全强杀负例通过。
3. 在线统一 IPC、运行描述复用与配置变化提示：已实现，28 真实 Model 的在线 CLI 中位 0.130 秒，P95 0.168 秒；真实 daemon 内计数描述调用为零。
4. 独立 systemd scope、升级/卸载、消费者与真实故障验收：已完成，最终包的隔离真实 systemd 接管、正常停止、manual 迁移/升级及整套卸载通过。

风险与验收：逐启动边界注入崩溃；核验 PID/tick/boot/namespace/程序身份，旧代不能控制新代；
SIGKILL 看门狗后业务 PID/UUID、日志和在途任务保持；同组资源未排空不得启动新代；
旧内核不支持安全强杀时明确失败。真实 systemd 需单独验收，不用 mock 结果代替。
保留实施前已有 20 个文件改动；Linux Git 状态为准，不处理 Windows 呈现的执行权限差异。

证据在 `build/verification/status-1029/`：相关消费者 21/21；最终生命周期与状态 5/5，包含 25 个真实恢复场景；
完整安装/组件消费 2/2；`systemd-final/report.json` 为真实隔离验收；`online-benchmark-measured.json` 为 15 次端到端样本。
最终 Release 包 SHA-256 为 `a1ed002ba6b777d37b2e3353cb125e9b57bcf53b29abd100b3f3fae90bc2cc7b`。
旧内核负例通过 seccomp 让真实工具的 pidfd_open 返回 ENOSYS；未在旧内核、aarch64 或 Python 3.7.9 实机上复验。
部署脚本的 Python 3.7 语法及现有兼容回归通过。本轮未部署或发布用户环境；首次升级必须完整停旧启新。
已退出任务与请求不恢复。当前设计以 architecture/reference 和模块 README 为准，下述为前一阶段的历史实施记录。

剩余事项（P2）：所有业务进程均已退出时，手动 `watchdog start` 将监督记录设置为 daemon_stopped，
后续恢复会跳过旧监督状态，可能同时重置已耗尽的启动预算。自动异常恢复的预算保留已验证，
但该手动入口尚不符合“只有显式 restart 才解除耗尽”的约定；须区分正常停止与异常退出后继续启动，补齐入口级回归。

## 目标与边界

统一全量包，默认 combined + 三组件安装，声学默认实例运行；Model 宿主待实际模型导入。
systemd 仅监督 root 的 dcp-watchdog.service；看门狗独立管理所有原生子进程。
公开管理通过 dcpctl/本机 Unix socket，提供显式 manual 模式。保持 HTTP calculate、RPC、Model ABI 和算法。
当前 VERSION 使用 1.6.1；上线时再更新 2.0.0。本次不部署用户环境或发布；验收完成后按用户明确指令提交。

## 阶段与验收

1. 全量包/index、安装状态、首次配置、文件/DB/卸载回滚：已实现，36 项合同回归通过。
2. 单看门狗、真实 READY、有限重启、IPC、原生配置辅助：已实现，34 项监督回归通过。
3. dcpctl 角色/组件/实例管理、单服务安装与升级：已实现，14 项部署回归及实际包消费通过。
4. Debug/Release、实际全量包消费及隔离 systemd：两模式正式构建通过；Release 完整 113/113，
   Debug 完整 112/113 后 Model 进程目标单独复验 1/1 通过。真实 systemd 及最终文档冻结包复验完成。

首次启动失败保留已提交安装文件并报错；升级保留管理员配置和启用/卸载意图。
组件重装必须指定匹配当前平台完整包的 source，不缓存完整包。
角色切换先校验候选、停止/取消并排空旧代，成功退出后才改配置；启动失败恢复部署配置，不恢复任务。
启动阶段各 60 秒、初始总 120 秒；异常重启间隔 3 秒、300 秒内最多三次启动，显式 restart 重置预算。
关闭先通知 Platform 关闭准入、再停止插件、等真实尾部；正常维护停止不触发自动重启。

## 当前协作与验证事实

工作区有并行离线环境/构建改动，必须保留。共享 README、reference、test/CMakeLists 仅作本任务局部修改。
完整包实际消费已覆盖默认声学、真实默认端口冲突收尾、角色启动失败恢复、Model 原包导入计算、
combined/control+execution/多执行节点、在线定向组件装卸、卸载保留配置随 RPC 地址迁移、升级保留禁用/卸载/manual。
真实 Ubuntu 26.04 Docker/systemd 验收已通过唯一服务/root/notify/开机启用、默认 calculate、
两次 3 秒自动重启、第三次启动拒绝、显式 restart 恢复、systemctl 整组停止，以及 systemd→manual 和无旗标升级保留模式。
该验收使用独占私有 cgroup、无网络容器，未操作宿主服务。最终文档冻结后两模式完整包均重新生成，
安装消费再次通过，最终 Release 的真实 systemd + manual 全部行为也再次通过，容器已回收。
LLVM18 格式 20 文件和实际依赖门禁两配置通过；9 个生产编译单元的等效 tidy 通过，保留 19 条提示。
官方 tidy 入口因当前 CMakeCache 不含编译器字段在前置检查退出 2，等效检查核对了真实 CMake 编译器元数据和编译数据库。
早期失败证据保留：systemd WorkingDirectory 引号、维护回滚未等待退避、旧单元模板断言和 /tmp 容量不足均已处理。
仅回收日志明确指向且无活跃受管进程的三个本轮失败消费目录，诊断另存；其他临时目录与缓存保持。
所有最终证据记录在 build/verification/full-bundle-watchdog/，未执行的检查不得写为通过。

## 最终产物与验收

- Release：`build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz`，SHA-256
  `710d11ea9b118402010f2f6fd34db21c0e9e548f76e3b0738918613700095acd`。
- Debug：`build/dist/dcp-1.6.1-linux-x86_64-debug.tar.gz`，SHA-256
  `5241c039459e7880b825fd066ab0571b2320675b12d275e8465964f4e32ea577`。
- `./scripts/build/package.sh release/debug` 后
  `python3 test/scripts/test_component_packages.py --build-dir build/<mode> --reuse-packages` 两模式退出 0；
  `release-frozen-consumer.log`、`debug-frozen-consumer.log`。
- 最终 Release 真实 systemd 复验退出 0，`systemd-release-frozen/report.json`、journal 和容器身份记录；
  归档 SHA 与包索引 SHA 已交叉核对，自动重启间隔实际为 3.238/3.334 秒。

本次所有计划内行为已完成，HTTP calculate、RPC、Model ABI 和算法保持；未部署用户现有环境，提交已由用户明确授权。
Debug 完整运行的单次 Model 时序失败及定向复验、官方 tidy 前置失败及等效检查均保留，不写成一次全量零失败。
未覆盖 aarch64 实机、跨机器实网、其他系统/Python 组合、全仓 tidy 或新 Sanitizer。
