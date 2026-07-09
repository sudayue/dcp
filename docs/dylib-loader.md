# ModelLoader — 安全 dlopen 与崩溃诊断

`ModelLoader`（`src/plugins/ModelManager/Loader/ModelLoader.cpp`）在加载预编译算法 `.so` 时内联了多层诊断，解决
**「dlopen 崩溃 → 无任何日志 → 无法定位」**的死角问题。该功能原由已删除的 `DylibLoader` 类提供，现直接编入 `ModelLoader`。

## 问题背景

`dlopen(lib.so, RTLD_NOW)` 在加载时立即解析全部符号并执行 `.init_array` 中的构造函数。
如果 `.so` 编译时启用了当前 CPU 不支持的指令集扩展（如 AVX-512），CPU 会触发 `SIGILL`，
内核直接终止进程。此时 `dlopen` **之后的任何日志代码都不会执行**。

常见触发场景：
- 在新款 CPU 上以 `-march=native` 编译，部署到旧款 CPU（如 Xeon E5 系列无 AVX2）
- WSL2 虚拟化环境下部分 SIMD 指令未被完整暴露
- 交叉编译工具链生成了错误的 `-march` 默认值

## 三层诊断

```
ModelLoader::Load(libPath)
│
├── ① 前置检查（必执行，无论如何都会输出）
│     CheckLibArchCompatible → ELF 头（class, machine）+ CPU flags（/proc/cpuinfo）
│     输出到 LOG(INFO)，崩溃前已落盘
│
├── ② 安装临时 SIGILL/SIGSEGV 处理器（仅 Linux）
│     仅 dlopen 调用期间存活，完成后立即恢复
│     崩溃时 write() 库路径 + 故障地址到 stderr
│     恢复默认信号行为，core dump 正常生成
│
├── ③ ::dlopen()
│
├── ④ 恢复原始信号处理器
│
└── ⑤ dlerror() 输出（常规失败场景）
```

### 诊断输出示例

**正常加载（前置日志）**：

```
INFOLOG [ModelLoader] Loading library: /opt/dcp/plugins/bellhop/lib/libalgo.so
INFOLOG [ModelLoader]   file: exists, size=2456789 bytes, readable=yes
INFOLOG [ModelLoader]   ELF: 64-bit, e_machine=62 (EM_X86_64=62, EM_AARCH64=183)
INFOLOG [ModelLoader]   CPU flags: avx avx2 fma sse4_2 bmi1 bmi2 ...
```

**架构不匹配**：

```
ERRLOG [ModelLoader]   ARCH MISMATCH: host=x86_64, library e_machine=183
```

**SIGILL 崩溃（stderr）**：

```
=== ModelLoader CRASH HANDLER ===
signal=SIGILL(4) pid=12345
loading: /opt/dcp/plugins/bellhop/lib/libalgo.so
fault at RIP=0x7f123456789a
Use: addr2line -fe <lib.so> <offset>  to locate source line
Core dump will follow.
=== end ===
```

## 诊断函数

### CheckLibArchCompatible

在 `dlopen` 前调用，读取 ELF 头并与当前 CPU 架构比对：

```cpp
#include "plugins/ModelManager/Loader/ModelLoader.h"

bool ok = dcp::plugin::ModelLoader::CheckLibArchCompatible(libPath);
```

- 读取 ELF header 的 `e_ident[EI_CLASS]`（32/64 位）和 `e_machine`（EM_X86_64=62, EM_AARCH64=183）
- 与当前架构比对，不匹配时输出 `ERRLOG` 并返回 `false`
- 所有诊断日志在 `dlopen` 前落盘，崩溃不影响诊断可见性

### 诊断结构体字段

`CheckLibArchCompatible` 通过 `ReadElfHeader` 读取的信息：

| 字段 | 类型 | 说明 |
|------|------|------|
| `libPath` | `std::string` | 库路径 |
| `fileSize` | `int64_t` | 文件大小（字节），-1 表示 stat 失败 |
| `fileExists` | `bool` | 文件是否存在 |
| `fileReadable` | `bool` | 文件是否可读 |
| `elfClass` | `int` | ELF class：1=32位, 2=64位 |
| `elfMachine` | `int` | e_machine：62=EM_X86_64, 183=EM_AARCH64 |
| `cpuFlags` | `std::string` | 当前 CPU 指令集标志（空格分隔） |

## 调用方

`ModelLoader::Load()` 内部直接完成 dlopen，调用方只需指定算法 `.so` 路径：

```cpp
// src/plugins/ModelManager/Loader/ModelLoader.cpp
void* handle = ::dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
```

dlopen 前后插入 `CheckLibArchCompatible` 前置诊断 + 临时 SIGILL/SIGSEGV 处理器，
崩溃诊断自动生效，无需额外适配。

## 设计要点

| 决策 | 原因 |
|------|------|
| 信号处理器在 dlopen 前安装、后立即恢复 | 生命周期 <100ms，不影响其他代码路径 |
| 信号处理器使用 `snprintf` + `write()` | `snprintf`（`%d`/`%s`/`%lx`）在 glibc 上是实战安全的；`write()` 是 POSIX async-signal-safe |
| `SA_RESETHAND` | 即使处理器自身出错，下次信号直接走默认行为，不会死循环 |
| 信号处理器中恢复默认后 `raise()` | 保证 core dump 正常生成，运维侧不受影响 |
| CPU flags 用静态变量缓存 | 多个插件连续 dlopen 时只读一次 `/proc/cpuinfo` |
| `#ifdef __linux__` 隔离信号处理器 | macOS/Windows 仅有前置诊断，无信号处理器 |
| 无需 CMake option | 信号处理器只在 dlopen 瞬间存活，零性能影响，无兼容性风险 |

## 故障排查流程

```
dlopen 失败
│
├─ 有 ERRLOG "dlopen failed: ..."
│   → 常规失败（符号缺失、依赖库缺失等），看 dlerror() 即可
│
├─ 有前置日志 "Loading library" 但之后直接 SIGILL
│   → stderr 上有 CRASH HANDLER 输出，用 RIP + addr2line 定位问题指令
│
└─ 无任何日志
    → 崩溃发生在 ModelLoader 代码之前（不太可能）
    → 检查 core dump：gdb <binary> <core> → bt
```

**从 RIP 定位源码行**：

```bash
# 从 stderr 上获取 RIP 值，减去 .so 加载基址（可用 pmap <pid> 查看）
offset=$((RIP - BASE_ADDR))
addr2line -fe /path/to/lib.so $offset
```
