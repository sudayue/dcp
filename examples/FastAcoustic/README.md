# 普通 HTTP 消费者

此示例以一次 HTTP v4 POST 直接提交原物理 JSON，同步等待并校验 BTL1 完整 TL 场。
计算地址统一为 `/api/dcp/v4/plugins/dcp.acoustic/calculate`；服务端按插件的唯一公共合同执行。
它只使用 Python 3 标准库，不引用 DCP 头文件、库、protobuf 或第三方 Python 包。

```sh
python3 HttpClientMain.py \
    --endpoint http://127.0.0.1:8710 \
    --input Request.json --output Result.btl \
    --timeout-ms 120000
```

输入字段和数值原样下发，`Request.json` 是示例的输入来源；实际 FastAcoustic 调用直接传内存 JSON。
包内 `Request.json` 可直接用于上面的命令，表示 1 km 水平边界、100 m 水深、3 × 5 接收网格。
原接口的 `Box.r` 单位是 km，`Box.z`、`RecvRange`、`RecvDepth` 和边界 `Shape.Distance` 的单位是 m；
发射角 `Angles.Start/End` 单位是度。本样本的 `Box.r=1.0`，接收距离为 100 至 900 m。
标准输出为一行 JSON，记录维度、字节数及调用端各阶段耗时。
`call_ms` 包含请求发送、排队、求解及完整响应接收；单次插件求解耗时从服务端内部日志读取。
成功响应为 HTTP 200、`application/octet-stream`、精确 `Content-Length` 和 BTL1 正文。
业务客户端只使用标准 HTTP 字段与 BTL1 自有头，不依赖内部任务或发布回执。
失败或超时不自动重提；关闭连接由服务端取消内部 Job。
取消通知与算法实际退出分别处理，客户端不调用额外的 Job 查询、结果或取消接口。示例一次处理一个断面；实际调用端多个同步调用
由 CalTL 方位循环与进程共享窗口控制总量。

输入上限为 60 MiB，错误正文上限为 64 KiB，结果上限为 32 MiB；最多 4,000,000 个网格点，实际线程数为 1 至 8。
请求、完整响应接收和解码共用总期限；
网络请求还有关闭 socket 的看门狗，慢速正文不能靠持续发送少量数据延长期限。
客户端不跟随重定向，不读取代理环境变量。完整结果通过标准正文长度、BTL1 头、网格容量与有限数值校验后，
才以同目录临时文件替换输出。

安装包中本目录可直接运行，无需 Conan、CMake 或生成业务协议代码。测试使用
`python3 -I -S HttpClientMain.py ...` 验证隔离的标准库运行方式。
