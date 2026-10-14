# Sanitizer 验证范围

使用 ASan/UBSan 检查当前 Bellhop 受控原核、BTL1、公共输入支持和插件生命周期。
旧自有声学原核、完整声学 Workflow、Proto 对照与其诊断目标已经删除。
当前测试名以重新配置后的 CTest 清单为准；不能运行旧二进制作为当前源码证据。

`BrpcLeak.supp` 只匹配 brpc 1.18.0 的 `brpc::Server::StartInternal`，保持同一条抑制规则。
其 `server.cpp:930-944` 标注池分配的有意保留，`Server::Join:1337-1347`
说明停止后仍存活的 bthread 可能访问池。Conan 共享依赖未重新插桩，抑制不包含 DCP 对象。
保留 `detect_leaks=1`、`halt_on_error=1` 和 `print_suppressions=1`，日志必须列出实际匹配数量。

北向 HTTP 使用 brpc 1.18.0 普通服务注册和渐进接收，api/status 在同一个 HTTP Server 登记，客户端 URI 不变。
接收状态、同步或异步读取结束、超时与停止竞争、接收预留/正文预算、入口回调唯一完成权、
下载 FileLease/ProgressiveAttachment 和 Stop/Join 实际尾部回收属于本次新增的 ASan/UBSan 验证范围。
本轮独立构建并运行 HTTP API server/service、application 和 combined lifecycle，4/4 通过；
最后新增接收截止时间竞争用例后，API server 的 28 个用例再次通过。
实际日志及抑制匹配数见 [HTTP 验证记录](../../docs/verification.md#2026-10-14http-v4-普通服务注册与渐进接收)，
既有声学专项结果不作为新 HTTP API 或生命周期通过的证据。

下面是当前专项的运行方式，命令本身不代表已经通过。先使用 `./scripts/build.sh debug`
准备工具链，再配置独立 Sanitizer 构建树：

```bash
cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/build/debug/conan_toolchain.cmake" -DBUILD_TESTING=ON \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined \
  -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=address,undefined
cmake --build build/asan -j2 --target dcp_fast_acoustic_core_test \
  dcp_fast_acoustic_thread_pool_test dcp_fast_acoustic_result_test \
  dcp_fast_acoustic_executor_test dcp_plugin_json_input_test dcp_plugin_input_snapshot_writer_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS="suppressions=$PWD/test/sanitizers/BrpcLeak.supp:print_suppressions=1" \
ctest --test-dir build/asan --output-on-failure --parallel 1 \
  -R '^(dcp_fast_acoustic_(core|thread_pool|result|executor)_test|dcp_plugin_(json_input|input_snapshot_writer)_test)$'
```

HTTP 专项另行构建并运行，不能用上述声学测试替代：

```bash
cmake --build build/asan -j2 --target dcp_platform_api_server_test dcp_platform_api_service_test \
  dcp_platform_application_test dcp_platform_application_combined_lifecycle_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS="suppressions=$PWD/test/sanitizers/BrpcLeak.supp:print_suppressions=1" \
ctest --test-dir build/asan --output-on-failure --parallel 1 \
  -R '^dcp_platform_(api_(server|service)|application(_combined_lifecycle)?)_test$'
```

ASan/UBSan 与 TSan 使用不同构建目录。Conan 依赖未插桩，bthread 栈切换和 brpc 同步不属于
TSan 的完整覆盖范围；未运行或出现第三方同步诊断的目标不能计为通过。
实际命令、结果与未覆盖范围记录在 [实施记录](../../docs/prepared-field-implementation.md)
和 [验证记录](../../docs/verification.md)。
