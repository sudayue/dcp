# DylibLoader — 安全 dlopen 与崩溃诊断

`DylibLoader` 是 `dcp_common` 提供的工具类，封装 `dlopen` 调用，在插件 `.so` 加载前后插入多层诊断，解决
**「dlopen 崩溃 → 无任何日志 → 无法定位」**的死角问题。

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
DylibLoader::SafeDlopen(libPath)
│
├── ① 前置检查（必执行，无论如何都会输出）
│     文件 stat → ELF 头（class, machine）→ CPU flags（/proc/cpuinfo）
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
INFOLOG [DylibLoader] Loading library: /opt/dcp/plugins/bellhop/lib/libalgo.so
INFOLOG [DylibLoader]   file: exists, size=2456789 bytes, readable=yes
INFOLOG [DylibLoader]   ELF: 64-bit, e_machine=62 (EM_X86_64=62, EM_AARCH64=183)
INFOLOG [DylibLoader]   CPU flags: avx avx2 fma sse4_2 bmi1 bmi2 ...
```

**架构不匹配**：

```
ERRLOG [DylibLoader]   ARCH MISMATCH: host=x86_64, library e_machine=183
```

**SIGILL 崩溃（stderr）**：

```
=== DylibLoader CRASH HANDLER ===
signal=SIGILL(4) pid=12345
loading: /opt/dcp/plugins/bellhop/lib/libalgo.so
fault at RIP=0x7f123456789a
Use: addr2line -fe <lib.so> <offset>  to locate source line
Core dump will follow.
=== end ===
```

## API

### SafeDlopen

```cpp
#include "plugin/DylibLoader.h"

// 与 ::dlopen() 签名兼容，仅增加诊断逻辑
void* handle = dcp::DylibLoader::SafeDlopen(libPath, RTLD_NOW | RTLD_LOCAL);
if (!handle) {
    // DylibLoader 已输出 dlerror()，调用方可追加业务日志
    ERRLOG("load failed: %s (%s)", libPath.c_str(), dlerror());
    return;
}
```

默认 flags 为 `RTLD_NOW | RTLD_LOCAL`，与项目中原有 `dlopen` 调用行为一致。

### PreflightCheck

仅诊断不加载，适用于加载前自行判断的场景：

```cpp
auto diag = dcp::DylibLoader::PreflightCheck(libPath);
// diag.fileExists, diag.elfClass, diag.elfMachine, diag.cpuFlags ...
```

返回的 `DylibLoadDiagnostics` 结构体字段：

| 字段 | 类型 | 说明 |
|------|------|------|
| `libPath` | `std::string` | 库路径 |
| `fileSize` | `int64_t` | 文件大小（字节），-1 表示 stat 失败 |
| `fileExists` | `bool` | 文件是否存在 |
| `fileReadable` | `bool` | 文件是否可读 |
| `elfClass` | `int` | ELF class：1=32位, 2=64位 |
| `elfMachine` | `int` | e_machine：62=EM_X86_64, 183=EM_AARCH64 |
| `cpuFlags` | `std::string` | 当前 CPU 指令集标志（空格分隔） |

## 调用方适配

已有两个调用方完成适配（各改一行）：

**GenericDylibPlugin（standalone 模式）**：

```cpp
// src/common/plugin/GenericDylibPlugin.cpp — Initialize()
// 改前：m_dlHandle = dlopen(libPath.c_str(), RTLD_NOW | RTLD_LOCAL);
// 改后：
m_dlHandle = DylibLoader::SafeDlopen(libPath, RTLD_NOW | RTLD_LOCAL);
```

**PluginRuntimeDylib（standalone 模式批量加载）**：

```cpp
// src/common/plugin/runtime/PluginRuntimeDylib.cpp — LoadSinglePlugin()
void* handle = DylibLoader::SafeDlopen(manifest.libraryPath, RTLD_NOW | RTLD_LOCAL);
```

将来新增的 `dlopen` 调用方遵循同样模式即可自动获得诊断能力。

## 独立诊断脚本

`bin/dcp-diag-so.sh` 可在**不启动 DCP 进程**的情况下对 `.so` 做 ISA 兼容性审计：

```bash
# 完整诊断
bin/dcp-diag-so.sh /path/to/libalgo.so

# 仅查看当前 CPU 支持的指令集
bin/dcp-diag-so.sh --cpu-only
```

输出包含三部分：
1. **ELF 头**：class、machine、是否匹配当前架构
2. **ISA 指令集统计**：objdump 反汇编后按 AVX/AVX2/AVX512/FMA 等分组计数
3. **兼容性结论**：CPU 支持 vs .so 需求，不兼容时给出明确的 FATAL 提示

```bash
# 部署到生产环境后，用此命令诊断现场机器上已有的 .so：
find /opt/dcp/plugins -name "*.so" -exec bin/dcp-diag-so.sh {} \;
```

脚本依赖 `readelf` 和 `objdump`（通常由 `binutils` 包提供）。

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
│   → 运行 bin/dcp-diag-so.sh <lib.so> 检查 ISA 兼容性
│
└─ 无任何日志
    → 崩溃发生在 DylibLoader 代码之前（不太可能）
    → 检查 core dump：gdb <binary> <core> → bt
```

**从 RIP 定位源码行**：

```bash
# 从 stderr 上获取 RIP 值，减去 .so 加载基址（可用 pmap <pid> 查看）
offset=$((RIP - BASE_ADDR))
addr2line -fe /path/to/lib.so $offset
```
