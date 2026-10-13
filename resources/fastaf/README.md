# Bellhop 固定源码原核

本目录保存原始 fastAfModel 闭包：src 全量（18 个 cpp 与内部头）、include 五头、根 FastAcoustic.h/cpp。
原始快照不修改；SourceManifest.json 对每个文件与受控补丁固定 SHA256。DCP 构建通过
scripts/build/prepare_fastaf_source.py 验证闭包和补丁原位置，生成 build/external/fastaf/source，
随后 dcp_fastaf_bellhop_core 仅链接 Eigen、nlohmann/json、Threads。不依赖 Global 继续存在。

相同输入重复生成保持输出时间戳。源码缺失、额外文件、SHA 不符、补丁上下文偏移、输出被修改、
非受管输出或符号链接均失败。新的源码版本应整体更新闭包、固定补丁及清单，不能容忍 fuzz。

## 受控入口

FastAcousticLocal(const nlohmann::json&, ThreadPool&, const FastAcousticControl&) 接收已解析的物理配置。
string 重载仅用于独立调用。结果拥有 NRz、NRr、NumThreads、TLout；TLout 是 depth-major double64，
保留原 float 声强、高斯平滑与 float TL 转 double 的顺序，不裁剪为 160 dB。

输入字段保留原拼写（含 Boudnary、Box.r/z、is_Velocity）。Angles 输入单位为度，run 预处理后才是弧度；Box.r 输入为 km，Box.z/RecvRange/RecvDepth 为 m。
本期为单频矩形 Coherent/Incoherent/SemiCoherent TL；Cerveny C 仅允许 Fill/Minimum/WKB。
RAM/KRAKENC/HFM 根入口不进入此 DCP 原核目标。请求 NumThreads 正整数按常驻池 Size 限幅，结果反馈实际值。

maxWorkBytes 包含输入 DOM、物理/Eigen 模型、压力/可选振速、阵列合成、TL/平滑临时值与编码预留。
string 重载还扣正文 capacity；插件已解析入口应先扣正文容量。上限不是进程 RSS；固定线程栈另计。
计数上限为 TL 4000000 点、源 4096、声线 1000000；等距向量在生成前计入预算。

## 生命周期与补丁

实例拥有常驻 ThreadPool；每次调用独立 bhc_interface、参数、输出与控制。TaskGroup 等待本次任务：
全 future get 收集异常、部分提交失败排空、真实 callable 捕获释放后才完成。future shared state 不持有 callable。
取消及截止在任务边界、长追迹循环和后处理检查，失败不返回部分场。Close 停止准入；
DrainUntil 超时不授权释放对象，析构仍最终 join。Start/Stop 的宿主串行化由插件负责。

安全补丁修正 PCHIP 端点索引和工作矩阵初始化、小网格高斯镜像、指向性端点区间。
无效物理数组/坐标/反射系数和容量越界在受控入口拒绝。上述修复可能改变旧错误结果；
数值对照应使用同样安全修复的参考原核。参考工具独立写 BTL1，用于核对服务端编码与数值输出。

原目录没有独立 LICENSE，来源说明见 licenses/NOTICE.md；保留源文件原有作者说明。
