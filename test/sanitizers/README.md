# Sanitizer 范围与上游保留对象

使用 ASan/UBSan 检查受影响求解、环境、SDK、结果存储及插件生命周期路径。
默认保留 `detect_leaks=1` 和 `halt_on_error=1`。

`BrpcLeak.supp` 只匹配 brpc 1.17.0 的 `brpc::Server::StartInternal`。
其 `server.cpp:919-926` 已标注池分配的有意保留，`Server::Join:1322-1332`
解释停止后仍存活的 bthread 可能访问池，所以销毁内部条目但不释放池对象。
当前 Conan 共享库未用 Sanitizer 构建，上游泄漏注解没有抑制这些对象；首次宿主测试
报告 1408 bytes / 16 allocations。抑制文件保留该明确边界，不关闭 DCP 对象泄漏检查。

仓库根目录执行时，将 `LSAN_OPTIONS` 的 `suppressions` 指向本文件旁的
`BrpcLeak.supp` 绝对路径，并保留 `print_suppressions=1`；日志必须列出实际匹配数量。
不能用宽泛的 `operator new`、整个依赖目录或 `detect_leaks=0` 替代。
