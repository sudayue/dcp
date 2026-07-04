/**
 * @file DylibLoader.h
 * @brief 安全 dlopen 封装 — 前置诊断 + SIGILL 捕获
 *
 * 解决问题：dlopen 加载编译指令集不兼容的 .so 时，SIGILL 直接杀死进程，
 * 原有 ERRLOG 永远无法执行。本类在 dlopen 前后插入：
 *   1. 文件存在性 / ELF 头 / CPU flags 前置日志（无论如何都会输出）
 *   2. 临时 SIGILL/SIGSEGV 处理器（捕获崩溃现场写诊断信息后恢复默认行为）
 *
 * 使用边界：
 *   - 编译进插件 .so（libdcp_generic_plugin.so 及 dcp_configure_plugin 构建的各插件 .so）
 *   - 调用方：GenericDylibPlugin::Initialize()
 *   - 不在 dcp_common 中
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_LOADER_DYLIB_LOADER_H
#define DCP_PLUGIN_MODEL_MANAGER_LOADER_DYLIB_LOADER_H

#include <dlfcn.h>
#include <string>

namespace dcp {

/**
 * @brief dlopen 前置诊断结果
 */
struct DylibLoadDiagnostics {
    std::string libPath;       ///< .so 绝对路径
    int64_t    fileSize = 0;   ///< 文件大小（字节），-1 表示 stat 失败
    bool       fileExists = false;
    bool       fileReadable = false;
    int        elfClass = 0;   ///< ELF class：1=32位, 2=64位 (ELFCLASS32/ELFCLASS64)
    int        elfMachine = 0; ///< e_machine：62=EM_X86_64, 183=EM_AARCH64
    std::string cpuFlags;      ///< 当前 CPU 指令集标志（空格分隔，来自 /proc/cpuinfo）
};

/**
 * @brief 安全 dlopen 工具类
 *
 * 所有 dlopen 调用方均通过 SafeDlopen() 间接加载，获得前置诊断和崩溃捕获能力。
 */
class DylibLoader {
public:
    /**
     * @brief 安全 dlopen
     *
     * 执行顺序：
     *   1. 输出前置诊断日志（文件信息、ELF 头、CPU flags）
     *   2. 安装临时 SIGILL/SIGSEGV 处理器
     *   3. 调用 ::dlopen()
     *   4. 恢复原始信号处理器
     *
     * @param libPath .so 绝对路径
     * @param flags   dlopen 标志，默认 RTLD_NOW | RTLD_LOCAL
     * @return dlopen 句柄，失败返回 nullptr（调用方仍需检查）
     */
    static void* SafeDlopen(const std::string& libPath, int flags = RTLD_NOW | RTLD_LOCAL);

    /**
     * @brief 仅执行前置诊断（不调用 dlopen）
     *
     * 适用于调用方想在加载前自行判断兼容性的场景。
     */
    static DylibLoadDiagnostics PreflightCheck(const std::string& libPath);

private:
    /** 输出前置诊断日志（内部调用 PreflightCheck 并写入 LOG） */
    static void LogPreflightDiagnostics(const std::string& libPath, const DylibLoadDiagnostics& diag);

#ifdef __linux__
    /** 安装临时 SIGILL/SIGSEGV 处理器 */
    static void InstallCrashHandlers(const std::string& libPath);
    /** 恢复原始 SIGILL/SIGSEGV 处理器 */
    static void RestoreCrashHandlers();
    /** 读取 /proc/cpuinfo 的 flags 行并缓存 */
    static std::string ReadCpuFlags();
#endif
};

}  // namespace dcp

#endif  // DCP_PLUGIN_MODEL_MANAGER_LOADER_DYLIB_LOADER_H
