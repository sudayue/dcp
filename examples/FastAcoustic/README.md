# 普通 HTTP 消费者

此示例直接提交原物理 JSON，按 HTTP v4 查询 Job、下载并校验 BTL1 完整 TL 场。
它只使用 Python 3 标准库，不引用 DCP 头文件、库、protobuf 或第三方 Python 包。

```sh
python3 HttpClientMain.py \
    --endpoint http://127.0.0.1:8710 \
    --input Request.json --output Result.btl \
    --timeout-ms 120000 --poll-ms 100
```

输入字段和数值原样下发，`Request.json` 是示例的输入来源；实际 FastAcoustic 调用直接传内存 JSON。
包内 `Request.json` 可直接用于上面的命令，表示 1 km 水平边界、100 m 水深、3 × 5 接收网格。
原接口的 `Box.r` 单位是 km，`Box.z`、`RecvRange`、`RecvDepth` 和边界 `Shape.Distance` 的单位是 m；
发射角 `Angles.Start/End` 单位是度。本样本的 `Box.r=1.0`，接收距离为 100 至 900 m。
标准输出为一行 JSON，记录 Job/request 关联、维度、字节数及调用端各阶段耗时。
`wait_ms` 包含排队、求解和轮询；插件求解时间从相同 `request_id` 的日志读取。
提交失败不自动重提，已接纳请求失败时尽力取消。示例一次处理一个断面；实际调用端多个同步调用
由 CalTL 方位循环与进程共享窗口控制总量。

输入上限为 60 MiB，元数据上限为 64 KiB，结果上限为 32 MiB。请求、轮询和解码共用总期限；
网络请求还有关闭 socket 的看门狗，慢速正文不能靠持续发送少量数据延长期限。
失败取消使用独立的一秒期限，返回不代表算法已退出。客户端不跟随重定向，不读取代理环境变量。
完整结果通过长度、关联回执、BTL1 头与有限数值校验后，才以同目录临时文件替换输出。

安装包中本目录可直接运行，无需 Conan、CMake 或生成业务协议代码。测试使用
`python3 -I -S HttpClientMain.py ...` 验证隔离的标准库运行方式。
