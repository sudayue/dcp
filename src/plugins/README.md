# src/plugins — 具体插件进程

| 目录 | 程序 | 职责 |
|---|---|---|
| Builtin/acoustic_tl | dcp_acoustic_tl | 声场业务编解码与内存 TL 求解 |
| Builtin/acoustic | dcp_acoustic | 完整calculate工作流与内部solve_section；只启用求解无需环境文件 |
| External/Model | dcp_model | 原 model_info.json + lib/ 格式校验、动态库 ABI 调用 |

每个插件有自己的 Main、执行器和 CMake 目标，统一使用 platform/plugin 的宿主与 Runtime。
Builtin/External 仅表示来源，执行协议和身份合同相同。
新增内置插件建立 Builtin 下的新子目录；外部包格式接入建立 External 下的专门子目录。
Worker 不依赖这些目标，也不负责创建进程。


声场执行器只做 operation/schema 校验、任务解码、最低结果空间检查、
`TlSolver::Solve(std::move(task.input), control)`、失败映射与结果编码。
它在移动输入前保留频率和源深度，并将身份与准备记录原样带回；编码后还检查实际字节预算。
执行器不接触引擎参数、Eigen 或工作内存公式。输入错误/输入转换容量不足映射 InvalidArgument，
计算容量/数值错误映射 ExecutionFailed，取消由外围期限映射 Timeout 或 Unavailable。
Runtime 的真实执行槽仍保留到算法及完成回调尾部结束。

## 声场正式链路回归

新完整声学链由普通HTTP客户端与仅链接生成protobuf的结果消费者覆盖，包含同实例activity=1、
同节点分离操作和control+两个execution三拓扑。Single/ACT/MIX、原序重复方位、逐点dB平均、
实际实例回执、64KiB以上最终结果、正常排空均有真实进程验证。calculate不调用内部HTTP提交/轮询。
下面的旧SDK消费者暂作为迁移期回归保留，⑦阶段转换后删除。

内置声场插件由已安装 SDK 的 Standalone 和 distributed 消费测试覆盖。
后者实际运行消费者、Master、Worker 与独立插件；默认使用合成 NetCDF，不依赖全球数据。
显式真实数据入口缺文件即失败。脚本按插件、Worker、Master 逆序停止，任何强制终止或异常退出均失败。
正式 E2E 同时检查 PCHIP 请求之后的进程存活、失败映射、超时后的真实槽保留及停止排空；
一次性通知由通用插件 runtime/host 生命周期测试共同覆盖。
用法见 [接口参考](../../docs/reference.md)，实际验证见 [验证记录](../../docs/verification.md)。
