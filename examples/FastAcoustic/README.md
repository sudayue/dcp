# 普通 HTTP 消费者

此示例以一次 HTTP v4 POST 直接提交原物理 JSON，同步等待并校验标准 CBOR 的 TL 结果。
计算地址统一为 `/api/dcp/v4/plugins/dcp.acoustic/calculate`；服务端按插件的唯一公共合同执行。
Python要求≥3.8，通过requirements.txt固定cbor2==5.6.5；不引用DCP库、原核、Eigen或插件框架。

Ubuntu26.04 / Python3.14.4的本轮验证使用cbor2 5.6.5纯Python后端，实际安装件为`py3-none-any` wheel；下面显式设置`CBOR2_BUILD_C_EXTENSION=0`，复现本轮后端选择。该开关在源码构建时关闭C扩展。5.6.5的默认源码构建会检测平台并尝试`optional=True`的C扩展；这里不以隐式编译回退作为验证证据，也未验证Python3.14的C后端。

```sh
CBOR2_BUILD_C_EXTENSION=0 python3 -m pip install -r requirements.txt
python3 HttpClientMain.py \
    --endpoint http://127.0.0.1:8710 \
    --input Request.json --output Result.cbor \
    --timeout-ms 120000
```

输入字段和数值原样下发，`Request.json` 是示例的输入来源；实际 FastAcoustic 调用直接传内存 JSON。
包内 `Request.json` 可直接用于上面的命令，表示 1 km 水平边界、100 m 水深、3 × 5 接收网格。
原接口的 `Box.r` 单位是 km，`Box.z`、`RecvRange`、`RecvDepth` 和边界 `Shape.Distance` 的单位是 m；
发射角 `Angles.Start/End` 单位是度。本样本的 `Box.r=1.0`，接收距离为 100 至 900 m。
标准输出为一行 JSON，记录维度、字节数及调用端各阶段耗时；实际线程数仅记录在服务端日志。
`call_ms` 包含请求发送、排队、求解及完整响应接收；单次插件求解耗时从服务端内部日志读取。
成功响应为 HTTP 200、`application/cbor` 正文；HTTP/1.1 使用唯一的精确
`Content-Length` 或标准 `Transfer-Encoding: chunked` 分帧，不同时发送二者。
请求 Content-Type 为 application/json，Accept 固定为 application/cbor。客户端只使用标准HTTP字段，不依赖内部任务或发布回执。
正文根为format/runType/parts，profile为acoustic_cbor_v1。TL携带实际shape与RFC8746 float64 typed array，按深度主序表示dB；解码不依赖请求网格。
失败或超时不自动重提；关闭连接由服务端取消内部 Job。
取消通知与算法实际退出分别处理，客户端不调用额外的 Job 查询、结果或取消接口。示例一次处理一个断面；实际调用端多个同步调用
由 CalTL 方位循环与进程共享窗口控制总量。

输入上限为 60 MiB，错误正文上限为 64 KiB，结果上限为 256 MiB；无额外 TL 值数量限制。HTTP 接收另受平台 4 MiB 上限约束。
实际线程数由服务端 max_running 及执行配额决定（默认池大小 8，无 8 的硬上限）并记录到服务端日志。
请求、完整响应接收和解码共用总期限；
网络请求还有关闭 socket 的看门狗，慢速正文不能靠持续发送少量数据延长期限。
客户端不跟随重定向，不读取代理环境变量。完整结果通过标准分帧、实际总字节额度、CBOR结构、实际shape与数值数组长度校验后，
才以同目录临时文件替换输出。`.cbor`保留响应原字节；`<输出路径>.request.json`另存提交快照、operation、profile与rawRequest用于复现。失败保留原结果文件，不交付部分正文。

本源码目录可直接运行，无需 Conan、CMake 或生成业务协议代码；正式运行包不携带开发示例。安装固定依赖后运行HTTP合同测试；cbor2支持C扩展与纯Python后端，报告记录实际后端。

## Global 风格 C++ 调用端适配

本目录 DcpFastAcoustic.h/.cpp 接收五个实际参数：JSON 文件路径、TL 缓冲、深度数引用、距离数引用和输出模式。
两个未使用的文件名/计数标签占位已删除；调用使用 `DcpFastAcoustic(path, tl, depths, ranges, 0)`。
声明和定义都直接可读；后续可纳入 Global 的 FastAcoustic.h/.cpp，再显式替换目标 Bellhop 调用。
本轮不修改正式 Global 调用点，原 RAM/KRAKENC 继续本地执行。

示例复用外部 AcousticHttpBridge.h/.cpp 的 post_json，固定访问同机 127.0.0.1:8710；
不引入新的 HTTP 库、SDK、重试、回退或线程池。文件由 nlohmann/json 解析再 dump，字段和值保持，
不承诺原文件字节原样。C++适配从CBOR正文实际shape取得维度，完整结构及数值长度通过后才回填。
独立读取目标 `dcp_fast_acoustic_cbor_reader` 通过 `AcousticResultCbor.h` 的 `Decode(bytes)` 借用正文视图，
依赖TinyCBOR，不链接原核、Eigen或插件框架。数值按RFC8746标签与小端定义读取，不复制C++结构体布局。
调用者仍须为指针签名提供足够double容量，输出深度数与距离数来自实际正文。

外部桥不进入 DCP 默认构建。显式验收入口如下，路径变量应指向实际已有依赖：

```sh
python3 test/FastAcoustic/system/run_external_acoustic_tests.py \
  --global-root /home/ss/workspace/Global/models/fastAfModel \
  --json-include "$JSON_INCLUDE" \
  --build-dir build/release --output build/verification/external-acoustic-final
```

缺少桥、JSON 头或正式程序即失败，不静默跳过。先用正式测试入口构建 fast_acoustic 套件以生成参考工具。
固定端口被现有服务占用时，使用独立网络命名空间运行上述命令（unshare --user --map-root-user --net，
命名空间内先 ip link set lo up），不要停止现有服务。
入口会重编译适配和两个消费者，运行 HTTP 错误/协议边界，再运行 combined 与 control/execution 真进程测试。
外部桥保留既有诊断；DCP 适配及消费者按 C++20、-Wall -Wextra -Werror 编译。
它不代替 Scjs 的环境准备及最终文件业务验收。

## 完整结果消费者

calculate 仅返回 CBOR；显式请求 Accept: application/json 或 application/octet-stream 返回 406，且不触发求解。ResultParts 缺失时只返回对应模式主要结果；显式非空列表替换默认集合。
FullResultClient.py 按模式选择其支持的结果与 coordinates，不改变 RunType、不额外求解。
例如单频混响场可选择 `["tl", "events", "coordinates"]`，普通 TL 模式不能请求混响事件。
详见 docs/prepared-field-protocol.md。
```sh
python3 FullResultClient.py --endpoint http://127.0.0.1:8710 \
    --input Request.json --output Result.cbor --max-bytes 268435456
cmake --build build/release --target dcp_fast_acoustic_full_result_example
build/release/test/FastAcoustic/dcp_fast_acoustic_full_result_example Result.cbor
```

FullResultClient.py显式选择按模式支持的ResultParts。AcousticResult.py的`decode_result(bytes, deadline=None)`
使用标准cbor2返回线上形状的dict，parts仍为具名map，typed arrays为array.array，不构造全量行记录。
`iter_records`按需惰性读取列，`tl_field`从实际shape提取TL，`summarize`输出
`{format,runType,parts:[{name,status,count,shape?}]}`；C++完整结果示例输出相同摘要。
两者保留NaN、复数、负零与记录顺序，按正文读取状态及分组；终端只显示有界摘要。
客户端max-bytes默认256MiB，调用者可降低。未知、损坏、尾随或截断正文不保存为成功结果，生产不识别旧raw/BTL1/BAC1/DAR1。

HTTP 消费者同时接受唯一 Content-Length 或 chunked，拒绝两者并存。两种分帧均独立限制实际累计字节和绝对期限，完整解码成功后才原子替换输出；不会因响应丢失重新提交计算。

外部适配验证入口 `test/FastAcoustic/system/run_external_acoustic_tests.py` 在证据目录写入真实
`compile_commands.json`，保留各自有 C++ 消费者的 C++20 编译器、include 和告警参数。
静态分析可以追加该真实数据库，例如
`python3 scripts/verify.py tidy --compile-db <证据目录> examples/FastAcoustic/DcpFastAcoustic.cpp`；
外部桥实现仍由其所有者维护，不纳入自有源码选择。

2026-11-05，本次CBOR迁移的Python HTTP合同38场与完整结果7场通过；7组独立夹具3391个截断前缀全部拒绝。C++外部五参适配保留原Global桥，隔离CMake以C++17编译外部桥、C++20及-Werror编译独立reader与两消费者，18个真实桥HTTP协议测试通过；独立网络命名空间中的combined和control/execution各14场通过原核TL对照（1e-3dB）、错误保输出与并发恢复，全部进程正常退出。证据在`build/verification/cbor-phase1-20261105/external-protocol`；此范围不包括Global正式业务调用点替换、Model或正式部署升级。
