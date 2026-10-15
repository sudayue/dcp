# DCP 1.6.1 全量交付与单看门狗实施记录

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
