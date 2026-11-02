# 普通 HTTP 消费者

此示例以一次 HTTP v4 POST 直接提交原物理 JSON，同步等待并校验紧凑binary或JSON的TL结果。
计算地址统一为 `/api/dcp/v4/plugins/dcp.acoustic/calculate`；服务端按插件的唯一公共合同执行。
它只使用 Python 3 标准库，不引用 DCP 头文件、库、protobuf 或第三方 Python 包。

```sh
python3 HttpClientMain.py \
    --endpoint http://127.0.0.1:8710 \
    --input Request.json --output Result.tar \
    --timeout-ms 120000
```

输入字段和数值原样下发，`Request.json` 是示例的输入来源；实际 FastAcoustic 调用直接传内存 JSON。
包内 `Request.json` 可直接用于上面的命令，表示 1 km 水平边界、100 m 水深、3 × 5 接收网格。
原接口的 `Box.r` 单位是 km，`Box.z`、`RecvRange`、`RecvDepth` 和边界 `Shape.Distance` 的单位是 m；
发射角 `Angles.Start/End` 单位是度。本样本的 `Box.r=1.0`，接收距离为 100 至 900 m。
标准输出为一行 JSON，记录维度、字节数及调用端各阶段耗时；实际线程数仅记录在服务端日志。
`call_ms` 包含请求发送、排队、求解及完整响应接收；单次插件求解耗时从服务端内部日志读取。
成功响应为 HTTP 200、与Accept匹配的`application/octet-stream`或`application/json`正文；HTTP/1.1 使用唯一的精确
`Content-Length` 或标准 `Transfer-Encoding: chunked` 分帧，不同时发送二者。
请求Content-Type均为application/json；--format binary/json对应Accept。客户端只使用标准HTTP字段，不依赖内部任务或发布回执。
紧凑binary没有公共包头/目录；按实际提交请求及固定profile解码。TL为深度主序binary64、dB，3×5样例正文恰好120B。
失败或超时不自动重提；关闭连接由服务端取消内部 Job。
取消通知与算法实际退出分别处理，客户端不调用额外的 Job 查询、结果或取消接口。示例一次处理一个断面；实际调用端多个同步调用
由 CalTL 方位循环与进程共享窗口控制总量。

输入上限为 60 MiB，错误正文上限为 64 KiB，结果上限为 256 MiB；无额外 TL 值数量限制。HTTP 接收另受平台 4 MiB 上限约束。
实际线程数由服务端 max_running 及执行配额决定（默认池大小 8，无 8 的硬上限）并记录到服务端日志。
请求、完整响应接收和解码共用总期限；
网络请求还有关闭 socket 的看门狗，慢速正文不能靠持续发送少量数据延长期限。
客户端不跟随重定向，不读取代理环境变量。完整结果通过标准分帧、实际总字节额度、关联请求的布局、网格容量与有限数值校验后，
才以同目录临时文件整体替换输出。binary输出为标准TAR，内含result.bin及request.json（实际提交快照、operation、profile与rawRequest），避免正文/请求错配；JSON按原文保存.json。

本源码目录可直接运行，无需 Conan、CMake 或生成业务协议代码；正式运行包不携带开发示例。测试使用
`python3 -I -S HttpClientMain.py ...` 验证隔离的标准库运行方式。

## Global 风格 C++ 调用端适配

本目录 DcpFastAcoustic.h/.cpp 接收五个实际参数：JSON 文件路径、TL 缓冲、深度数引用、距离数引用和输出模式。
两个未使用的文件名/计数标签占位已删除；调用使用 `DcpFastAcoustic(path, tl, depths, ranges, 0)`。
声明和定义都直接可读；后续可纳入 Global 的 FastAcoustic.h/.cpp，再显式替换目标 Bellhop 调用。
本轮不修改正式 Global 调用点，原 RAM/KRAKENC 继续本地执行。

示例复用外部 AcousticHttpBridge.h/.cpp 的 post_json，固定访问同机 127.0.0.1:8710；
不引入新的 HTTP 库、SDK、重试、回退或线程池。文件由 nlohmann/json 解析再 dump，字段和值保持，
不承诺原文件字节原样；关联请求的固定布局、完整长度、容量及请求网格全部通过后才回填。
C++ 示例通过独立 codec 校验完整结构及 TL 有限值，不创建中间 TL 数组；
小端机器校验结构后整块复制到调用方缓冲区，
大端机器按小端逐值转换。正文可能未按 double 对齐，读取使用 memcpy，不将字节指针强转成 double 指针。
所有 binary64 位模式均固定占 8 字节，NaN/Inf 不会改变字段长度或使后续值错位。
调用者必须按同一 JSON 的网格分配足够 double；原指针签名不能独立验证真实容量。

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

同一calculate操作按Accept返回binary或JSON。ResultParts 缺失时只返回对应模式主要结果；显式非空列表替换默认集合。
FullResultClient.py 按模式选择其支持的结果与 coordinates，不改变 RunType、不额外求解。
例如单频混响场可选择 `["tl", "events", "coordinates"]`，普通 TL 模式不能请求混响事件。
详见 docs/prepared-field-protocol.md。
```sh
python3 FullResultClient.py --endpoint http://127.0.0.1:8710 \
    --input Request.json --output Result.tar --format binary --max-bytes 268435456
tar -xf Result.tar
python3 -c 'import json;json.dump(json.load(open("request.json"))["request"],open("actual-request.json","w"))'
cmake --build build/release --target dcp_fast_acoustic_full_result_example
build/release/test/FastAcoustic/dcp_fast_acoustic_full_result_example result.bin actual-request.json
```

FullResultClient.py 显式选择按模式支持的 ResultParts，AcousticResult.py 仅使用标准库独立解码；C++ 示例只链接 codec 和 JSON。
两者按实际发送请求检查固定布局、维度与完整长度，保留 NaN/复数与原有效记录顺序；终端只显示有界摘要。
客户端 max-bytes 默认 256 MiB，与插件固定发布额度一致；调用者可降低客户端消费额度。
不会把未知、损坏或截断包写成成功结果；不保留旧BTL1/BAC1或带目录DAR1分支。

HTTP 消费者同时接受唯一 Content-Length 或 chunked，拒绝两者并存。两种分帧均独立限制实际累计字节和绝对期限，完整解码成功后才原子替换输出；不会因响应丢失重新提交计算。

外部适配验证入口 `test/FastAcoustic/system/run_external_acoustic_tests.py` 在证据目录写入真实
`compile_commands.json`，保留各自有 C++ 消费者的 C++20 编译器、include 和告警参数。
静态分析可以追加该真实数据库，例如
`python3 scripts/verify.py tidy --compile-db <证据目录> examples/FastAcoustic/DcpFastAcoustic.cpp`；
外部桥实现仍由其所有者维护，不纳入自有源码选择。
