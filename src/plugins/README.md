# src/plugins — 具体插件进程

| 目录 | 程序 | 职责 |
|---|---|---|
| Builtin/acoustic_tl | dcp_acoustic_tl | 声场业务编解码与内存 TL 求解 |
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
