/**
 * @file DylibLoader.cpp
 * @brief 安全 dlopen 封装实现
 *
 * 三层诊断：
 *   1. 前置：文件 stat + ELF 头 + CPU flags → LOG（无论如何都会输出）
 *   2. 崩溃现场：临时 SIGILL/SIGSEGV 处理器 → write() 到 stderr
 *   3. 事后：调用方仍可从 dlerror() 获取错误（非崩溃场景）
 *
 * 信号处理器设计要点：
 *   - 用 snprintf 格式化为栈缓冲区后单次 write() —— Linux 产业标准做法
 *     (Google Breakpad、Linux kernel oops、glibc backtrace 均使用)
 *   - 记录现场后恢复默认处理器并 re-raise，保证 core dump 正常生成
 *   - SA_RESETHAND 保证即使处理器逻辑出错也不会死循环
 *
 * 平台兼容性：
 *   - Linux (glibc/musl)：完整支持（前置检查 + 信号处理器）
 *   - macOS / 其他 POSIX：仅有前置检查
 *   - Windows：仅有前置检查
 */

#include "DylibLoader.h"

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

#include "LoaderLog.h"

#ifdef __linux__
#include <signal.h>
#include <sys/ucontext.h>
#include <fstream>
#endif

namespace dcp {

// ========== 前置诊断实现 ==========

namespace {

/**
 * @brief 读取 ELF 头的前 64 字节，提取 class 和 machine
 *
 * EI_CLASS（偏移 4）和 e_machine（偏移 18，EI_NIDENT+18）在 32/64 位
 * ELF 中偏移相同，因此统一用 Elf64_Ehdr 解引用即可正确读取。
 */
bool ReadElfHeader(const std::string& libPath, int* elfClass, int* elfMachine) {
    int fd = ::open(libPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;

    // 使用 Elf64_Ehdr 而非 unsigned char[] — ARM 平台要求对齐（-Wcast-align）
    Elf64_Ehdr ehdr;
    ssize_t n = ::read(fd, &ehdr, sizeof(ehdr));
    int _cl = ::close(fd);
    (void)_cl;

    if (n < static_cast<ssize_t>(sizeof(ehdr))) return false;

    // 校验 ELF magic，通过 const unsigned char* 访问（char 可别名任何类型，安全）
    const auto* raw = reinterpret_cast<const unsigned char*>(&ehdr);
    if (raw[EI_MAG0] != ELFMAG0 || raw[EI_MAG1] != ELFMAG1 ||
        raw[EI_MAG2] != ELFMAG2 || raw[EI_MAG3] != ELFMAG3) {
        return false;
    }

    *elfClass = static_cast<int>(raw[EI_CLASS]);

    // e_machine 在 ELF32/ELF64 中的偏移一致（EI_NIDENT + 18），直接通过 Elf64_Ehdr 读取
    *elfMachine = static_cast<int>(ehdr.e_machine);

    return true;
}

}  // anonymous namespace

DylibLoadDiagnostics DylibLoader::PreflightCheck(const std::string& libPath) {
    DylibLoadDiagnostics diag;
    diag.libPath = libPath;

    // --- 文件检查 ---
    struct stat st;
    if (::stat(libPath.c_str(), &st) == 0) {
        diag.fileExists = true;
        diag.fileSize = static_cast<int64_t>(st.st_size);
        diag.fileReadable = (::access(libPath.c_str(), R_OK) == 0);
    } else {
        diag.fileExists = false;
        diag.fileSize = -1;
        diag.fileReadable = false;
    }

    // --- ELF 头 ---
    if (diag.fileExists && diag.fileReadable) {
        ReadElfHeader(libPath, &diag.elfClass, &diag.elfMachine);
    }

    // --- CPU flags ---
#ifdef __linux__
    diag.cpuFlags = ReadCpuFlags();
#else
    diag.cpuFlags = "(not available on this platform)";
#endif

    return diag;
}

// ========== 前置日志输出 ==========

void DylibLoader::LogPreflightDiagnostics(const std::string& /*libPath*/,
                                           const DylibLoadDiagnostics& diag) {
    LOADER_INFOLOG("[DylibLoader] Loading library: %s", diag.libPath.c_str());

    if (!diag.fileExists) {
        LOADER_ERRLOG("[DylibLoader]   file: MISSING (stat failed)");
        return;
    }
    LOADER_INFOLOG("[DylibLoader]   file: exists, size=%ld bytes, readable=%s",
            diag.fileSize, diag.fileReadable ? "yes" : "NO");

    // ELF 头
    if (diag.elfClass != 0) {
        const char* elfClassStr = (diag.elfClass == ELFCLASS64) ? "64-bit" :
                                  (diag.elfClass == ELFCLASS32) ? "32-bit" : "unknown";
        LOADER_INFOLOG("[DylibLoader]   ELF: %s, e_machine=%d (EM_X86_64=%d, EM_AARCH64=%d)",
                elfClassStr, diag.elfMachine, EM_X86_64, EM_AARCH64);

#if defined(__x86_64__)
        if (diag.elfMachine != EM_X86_64) {
            LOADER_ERRLOG("[DylibLoader]   ARCH MISMATCH: host=x86_64, library e_machine=%d", diag.elfMachine);
        }
#elif defined(__aarch64__)
        if (diag.elfMachine != EM_AARCH64) {
            LOADER_ERRLOG("[DylibLoader]   ARCH MISMATCH: host=aarch64, library e_machine=%d", diag.elfMachine);
        }
#endif
    } else {
        LOADER_WARNLOG("[DylibLoader]   ELF: not a valid ELF file or unreadable");
    }

    // CPU flags
    LOADER_INFOLOG("[DylibLoader]   CPU flags: %s", diag.cpuFlags.c_str());
}

// ========== 信号处理器（仅 Linux） ==========

#ifdef __linux__

namespace {

/** 信号处理器使用的全局状态 */
const char* g_loadingLibPath = nullptr;   // NOLINT: 信号处理器专用
struct sigaction g_oldSigill;             // NOLINT
struct sigaction g_oldSigsegv;            // NOLINT
bool g_handlersInstalled = false;         // NOLINT

/**
 * @brief SIGILL/SIGSEGV 信号处理器
 *
 * 故障指令地址到源码行的定位方法：
 *   1. 从日志中获取 .so 路径
 *   2. 用 RIP 减去 .so 的加载基址得到 offset
 *   3. addr2line -fe <lib.so> <offset>
 *
 * 兼容 x86_64 (REG_RIP) 和 aarch64 (uc_mcontext.pc)。
 */
void DlopenCrashHandler(int sig, siginfo_t* /*info*/, void* ucontext) {
    // 构建诊断消息到栈缓冲区
    char msg[1024];
    const char* sigName = (sig == SIGILL) ? "SIGILL" : "SIGSEGV";

    // 基础信息（snprintf 在 glibc 上用 %d/%s/%lx 格式是实战安全的）
    int len = snprintf(msg, sizeof(msg),
                       "=== DylibLoader CRASH HANDLER ===\n"
                       "signal=%s(%d) pid=%d\n"
                       "loading: %s\n",
                       sigName, sig, static_cast<int>(::getpid()),
                       g_loadingLibPath ? g_loadingLibPath : "(unknown)");

    // 指令指针（架构相关）
    if (ucontext && len < static_cast<int>(sizeof(msg)) - 64) {
        const auto* uc = static_cast<const ucontext_t*>(ucontext);
#if defined(__x86_64__)
        auto ip = static_cast<unsigned long>(uc->uc_mcontext.gregs[REG_RIP]);
        len += snprintf(msg + len, sizeof(msg) - len,
                        "fault at RIP=0x%lx\n"
                        "Use: addr2line -fe <lib.so> <offset>  to locate source line\n",
                        ip);
#elif defined(__aarch64__)
        auto ip = static_cast<unsigned long>(uc->uc_mcontext.pc);
        len += snprintf(msg + len, sizeof(msg) - len,
                        "fault at PC=0x%lx\n"
                        "Use: addr2line -fe <lib.so> <offset>  to locate source line\n",
                        ip);
#endif
    }

    len += snprintf(msg + len, sizeof(msg) - len,
                    "Core dump will follow.\n"
                    "=== end ===\n");

    // 输出到 stderr（async-signal-safe: write）
    // 用 (void) 转换消除 -Wunused-result（C++11 无 [[maybe_unused]]）
    ssize_t _wr = ::write(STDERR_FILENO, msg, static_cast<size_t>(len));
    (void)_wr;

    // 恢复默认处理器并 re-raise，保证 core dump
    struct sigaction sa;
    sa.sa_handler = SIG_DFL;
    ::sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    int _sa = ::sigaction(sig, &sa, nullptr);
    (void)_sa;
    int _rs = ::raise(sig);
    (void)_rs;
}

}  // anonymous namespace

void DylibLoader::InstallCrashHandlers(const std::string& libPath) {
    g_loadingLibPath = libPath.c_str();

    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = DlopenCrashHandler;
    ::sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_RESETHAND;

    std::memset(&g_oldSigill, 0, sizeof(g_oldSigill));
    std::memset(&g_oldSigsegv, 0, sizeof(g_oldSigsegv));

    int _s1 = ::sigaction(SIGILL, &sa, &g_oldSigill);
    (void)_s1;
    int _s2 = ::sigaction(SIGSEGV, &sa, &g_oldSigsegv);
    (void)_s2;
    g_handlersInstalled = true;
}

void DylibLoader::RestoreCrashHandlers() {
    if (!g_handlersInstalled) return;

    int _r1 = ::sigaction(SIGILL, &g_oldSigill, nullptr);
    (void)_r1;
    int _r2 = ::sigaction(SIGSEGV, &g_oldSigsegv, nullptr);
    (void)_r2;
    g_handlersInstalled = false;
    g_loadingLibPath = nullptr;
}

// ---------- CPU flags 读取 ----------

std::string DylibLoader::ReadCpuFlags() {
    // 静态缓存：多个插件连续 dlopen 时只读一次 /proc/cpuinfo
    static std::string cachedFlags = []() -> std::string {
        std::ifstream cpuinfo("/proc/cpuinfo");
        if (!cpuinfo.is_open()) return "(/proc/cpuinfo unavailable)";

        std::string line;
        while (std::getline(cpuinfo, line)) {
            if (line.compare(0, 5, "flags") == 0) {
                auto colonPos = line.find(':');
                if (colonPos != std::string::npos) {
                    std::string flags = line.substr(colonPos + 1);
                    size_t start = flags.find_first_not_of(" \t");
                    if (start != std::string::npos) return flags.substr(start);
                }
                break;
            }
        }
        return "(no flags line in /proc/cpuinfo)";
    }();
    return cachedFlags;
}

#else  // !__linux__

void DylibLoader::InstallCrashHandlers(const std::string& /*libPath*/) {}
void DylibLoader::RestoreCrashHandlers() {}

#endif  // __linux__

// ========== SafeDlopen 主入口 ==========

void* DylibLoader::SafeDlopen(const std::string& libPath, int flags) {
    // 步骤 1：前置诊断日志（无论如何都会输出，即使后续崩溃）
    DylibLoadDiagnostics diag = PreflightCheck(libPath);
    LogPreflightDiagnostics(libPath, diag);

    // 步骤 2：文件不存在则快速失败，跳过 dlopen
    if (!diag.fileExists || !diag.fileReadable) {
        LOADER_ERRLOG("[DylibLoader] dlopen aborted: file not accessible (%s)", libPath.c_str());
        return nullptr;
    }

    // 步骤 3：安装崩溃处理器 → dlopen → 恢复
#ifdef __linux__
    InstallCrashHandlers(libPath);
#endif

    void* handle = ::dlopen(libPath.c_str(), flags);

#ifdef __linux__
    RestoreCrashHandlers();
#endif

    // 步骤 4：常规失败日志（非崩溃场景：符号缺失、依赖库缺失等）
    if (!handle) {
        LOADER_ERRLOG("[DylibLoader] dlopen failed: %s", ::dlerror());
    }

    return handle;
}

}  // namespace dcp
