# src/plugins — 具体插件进程

| 目录 | 程序 | 职责 |
|---|---|---|
| Builtin/acoustic_tl | dcp_acoustic_tl | 声场业务编解码与内存 TL 求解 |
| External/Model | dcp_model | 原 model_info.json + lib/ 格式校验、动态库 ABI 调用 |

每个插件有自己的 Main、执行器和 CMake 目标，统一使用 platform/plugin 的宿主与 Runtime。
Builtin/External 仅表示来源，执行协议和身份合同相同。
新增内置插件建立 Builtin 下的新子目录；外部包格式接入建立 External 下的专门子目录。
Worker 不依赖这些目标，也不负责创建进程。
