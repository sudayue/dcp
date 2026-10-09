# Sanitizer 范围与上游保留对象

使用 ASan/UBSan 检查受影响求解、环境、完整声学Workflow、结果存储及插件生命周期路径。
默认保留 `detect_leaks=1` 和 `halt_on_error=1`。

`BrpcLeak.supp` 只匹配 brpc 1.17.0 的 `brpc::Server::StartInternal`。
其 `server.cpp:919-926` 已标注池分配的有意保留，`Server::Join:1322-1332`
解释停止后仍存活的 bthread 可能访问池，所以销毁内部条目但不释放池对象。
当前 Conan 共享库未用 Sanitizer 构建，上游泄漏注解没有抑制这些对象；首次宿主测试
报告 1408 bytes / 16 allocations。抑制文件保留该明确边界，不关闭 DCP 对象泄漏检查。

仓库根目录执行时，将 `LSAN_OPTIONS` 的 `suppressions` 指向本文件旁的
`BrpcLeak.supp` 绝对路径，并保留 `print_suppressions=1`；日志必须列出实际匹配数量。
不能用宽泛的 `operator new`、整个依赖目录或 `detect_leaks=0` 替代。


4.0专项在独立build/asan使用address,undefined，在build/tsan使用thread，二者不混用。
ASan/UBSan覆盖实际HTTP/RPC三拓扑、嵌套/取消、生产者DataRef、最终下载与宿主退出尾部。
TSan通过范围为生产者存储、最终结果存储、环境读会话与插件执行4个目标。
最终结果存储的低FD用例需要多线程进程fork，TSan不支持该场景；该用例在普通和ASan运行中保留。
Workflow和TaskCoordinator尝试运行后出现未插桩brpc/bthread同步报告，保留原始失败日志，
不把这些目标计为TSan通过，不新增抑制。
Conan依赖未插桩，bthread栈切换不属于TSan完整覆盖范围；不据此宣称整个RPC调度均已检查。


## 4.0 迁移阶段命令（历史）

先由正式Debug构建生成Conan工具链；两个Sanitizer目录互相独立，依赖本身未重新插桩。

```bash
cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/build/debug/conan_toolchain.cmake" -DBUILD_TESTING=ON \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined \
  -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=address,undefined
cmake --build build/asan -j4 --target dcp_platform dcp_acoustic dcp_plugin_probe \
  dcp_m1_plugin_fixture dcp_environment_fixture_tool dcp_acoustic_result_consumer \
  dcp_common_data_rpc_test dcp_master_job_result_store_test dcp_plugin_workflow_runtime_test \
  dcp_plugin_runtime_rpc_test dcp_plugin_host_lifecycle_test dcp_platform_execution_lifecycle_test \
  dcp_platform_task_coordinator_test dcp_acoustic_workflow_test
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
LSAN_OPTIONS="suppressions=$PWD/test/sanitizers/BrpcLeak.supp:print_suppressions=1" \
ctest --test-dir build/asan --output-on-failure \
  -R '^dcp_(common_data_rpc|master_job_result_store|plugin_workflow_runtime|plugin_runtime_rpc|plugin_host_lifecycle|platform_execution_lifecycle|platform_task_coordinator|acoustic_workflow|platform_(data|m1|cancellation|nested)_(same_instance|cross_plugin|remote)|acoustic_calculation_(same_instance|separate_operations|remote))_test$'

cmake -S . -B build/tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/build/debug/conan_toolchain.cmake" -DBUILD_TESTING=ON \
  '-DCMAKE_CXX_FLAGS=-fsanitize=thread -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=thread
cmake --build build/tsan -j4 --target dcp_environment_reader_test dcp_plugin_runtime_test \
  dcp_plugin_workflow_runtime_test dcp_platform_task_coordinator_test \
  dcp_common_producer_data_store_test dcp_master_job_result_store_test
TSAN_OPTIONS=halt_on_error=1 \
GTEST_FILTER=-JobResultStoreTest.RetainedSmallResultsDoNotExhaustLowFileDescriptorLimit \
ctest --test-dir build/tsan --output-on-failure \
  -R '^dcp_(environment_reader|plugin_runtime|common_producer_data_store|master_job_result_store)_test$'
```

原始6目标TSan尝试在stage8-tsan-tests.log，支持范围4目标在stage8-tsan-supported.log；
ASan构建与23目标测试分别在stage8-asan-build.log和stage8-asan-tests.log，均位于build/verification。

## 架构收口固定快照（2026-10-08）

源码1f98e85在build/consolidation-validation独立配置address,undefined与thread，保持上述
泄漏检测和错误即停，ASan仅沿用既有BrpcLeak.supp。ASan/UBSan27/27覆盖两跳RPC错误、
声学预算/业务失败、TaskService端口异常与退出顺序、NodeSession、App真实尾部，以及M1、
DataRef、嵌套/取消和完整声学三拓扑；日志snapshot-asan-final-tests.log。

TSan只选择新NodeSession的标准线程同步消费者，两项实际用例均通过，halt_on_error=1，无抑制：

```bash
TSAN_OPTIONS=halt_on_error=1 \
build/tsan/test/worker/dcp_worker_node_session_test --gtest_filter='NodeSessionSynchronizationTest.*'
```

该选择验证初始登记中Stop、并发Stop、报告尾部等待、dirty通知及停止后拒绝Start，
不调用共享WorkerService目录来冒称未插桩bthread同步已受检。独立快照的完整配置、构建目标、
选择和退出码保存在build/verification/consolidation/snapshot-commands.jsonl；TSan日志为
snapshot-tsan-final-tests.log。原工作区并行修改导致的ASan重编译失败仍保留，不计为通过。

## 2026-10-09 全仓模块整改

当前目标和目录按新模块分类，复用 build/asan 中已有 address,undefined 配置。
`cmake --build build/asan -j2` 构建受影响的数据、Job/Task、插件及实际进程链目标；
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1，UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1，
LSAN_OPTIONS 使用现有 BrpcLeak.supp 的绝对路径并保持 print_suppressions=1。
首轮选定 30 项全部通过（54.76 秒）；最终结果修复后的复验以 docs/verification.md 本轮记录为准。
具体选择与原始日志为 build/full-module-asan-build.log、build/full-module-asan-tests.log。
没有新增抑制，不把未插桩共享依赖或既有 TSan 历史结果计为本轮覆盖。
