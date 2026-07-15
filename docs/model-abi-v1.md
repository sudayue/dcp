# ZIP 模型纯 C ABI v1

## 接口

新模型动态库应包含 [DcpModelApi.h](../src/plugins/sdk/DcpModelApi.h)，导出 `DcpGetModelApiV1`，并在 `model_info.json` 中声明：

```json
{
  "calc_func_signature": "dcp_model_api_v1",
  "calc_function_name": "DcpGetModelApiV1",
  "max_concurrency": 1,
  "max_queue_depth": 64,
  "max_payload_bytes": 16777216,
  "max_result_bytes": 33554432
}
```

获取器返回静态生命周期的 `DcpModelApiV1` 函数表。宿主加载时验证 `abi_version`、`struct_size` 以及 `execute`、`free_result`、`health_check` 三个必需函数。

`execute` 的输入内存只在调用期间有效。输出由模型分配，成功或失败时均应通过输出参数准确返回地址和长度；宿主使用同一函数表的 `free_result` 释放，避免跨 DSO 混用分配器。所有函数都不得让 C++ 异常越过纯 C ABI。

## 兼容与弃用

`string_ref` 和 `cstr` 仍保留一个迁移周期，加载时会输出弃用告警：

- `string_ref` 依赖相同编译器、libstdc++ major、`_GLIBCXX_USE_CXX11_ABI` 和 C++17 构建选项，不是稳定 ABI。
- `cstr` 仍假定算法使用与宿主兼容的 `malloc/free`。

新模型不得再使用这两个旧签名。未知 ABI、版本不兼容、结构尺寸不足或缺少必需函数都会在服务启动前拒绝加载。

`IPlugin` 模式虽然使用 C 链接工厂函数，但对象本身仍包含 C++ 虚表、`std::string` 和 `std::vector`。它只支持与宿主使用相同 GCC major、libstdc++ major、C++17、目标架构及 `_GLIBCXX_USE_CXX11_ABI` 值构建的插件，不作为跨工具链 ABI。需要跨工具链发布时应使用本页的纯 C 函数表模式。

## 并发与资源限制

模型默认 `max_concurrency=1`，框架串行调用第三方算法。只有模型明确可重入时才可提高并发数；等待数达到 `max_queue_depth` 后新请求立即失败。

宿主在进入动态库前检查输入大小，并在复制结果前检查输出大小。PluginHost 对 `IPlugin` 采用相同的默认串行、队列、输入和结果限制。算法异常会转换成插件错误响应，不会越过 RPC 服务边界。

RPC `timeout_ms` 限制调用方等待时间，无法安全中断已经进入第三方本地代码的线程。DCP 将每个插件放在独立进程中；对不可信或可能永久阻塞的算法，部署系统必须配置进程级超时、健康探测和自动重启。不要尝试在线程内强制取消 C/C++ 算法。

## 迁移步骤

1. 在模型工程中包含 SDK 头并实现 v1 函数表。
2. 保留旧导出符号，同时新增 `DcpGetModelApiV1`。
3. 将测试环境的 `calc_func_signature` 切换到 `dcp_model_api_v1`，验证输入、输出、健康检查和释放路径。
4. 发布新动态库和 `model_info.json`。
5. 确认不再出现旧 ABI 弃用日志后，在下一兼容版本删除旧导出。
