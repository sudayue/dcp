# Sanitizer 验证范围

使用 ASan/UBSan 检查当前 Bellhop 受控原核、BTL1、公共输入支持和插件生命周期。
旧自有声学原核、完整声学 Workflow、Proto 对照与其诊断目标已经删除。
当前测试名以重新配置后的 CTest 清单为准；不能运行旧二进制作为当前源码证据。

`BrpcLeak.supp` 只匹配 brpc 1.17.0 的 `brpc::Server::StartInternal`。
其 `server.cpp:919-926` 标注池分配的有意保留，`Server::Join:1322-1332`
说明停止后仍存活的 bthread 可能访问池。Conan 共享依赖未重新插桩，抑制不包含 DCP 对象。
保留 `detect_leaks=1`、`halt_on_error=1` 和 `print_suppressions=1`，日志必须列出实际匹配数量。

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

ASan/UBSan 与 TSan 使用不同构建目录。Conan 依赖未插桩，bthread 栈切换和 brpc 同步不属于
TSan 的完整覆盖范围；未运行或出现第三方同步诊断的目标不能计为通过。
实际命令、结果与未覆盖范围记录在 [实施记录](../../docs/prepared-field-implementation.md)
和 [验证记录](../../docs/verification.md)。
