/**
 * @file PluginConstants.h
 * @brief 插件子系统共享常量定义
 *
 * 集中管理 Worker、PluginHost 与插件进程之间
 * 使用的协议版本号与错误码常量，消除硬编码魔数与三方不一致风险。
 *
 * 错误码分段：
 *   0        — 成功
 *   2001     — 业务层错误（通用兜底）
 *   2002~2004 — 业务层错误细分（保留给插件侧使用）
 *   4001     — Handshake 协议版本不匹配
 *   4004     — 未知算法 / 算法未注册
 *   4005     — 缺少必要参数（保留给插件侧使用）
 *   7001     — 传输层错误（brpc 失败 / 进程不可用）
 */

#ifndef DCP_COMMON_PLUGIN_CONSTANTS_H
#define DCP_COMMON_PLUGIN_CONSTANTS_H

namespace dcp {

/** Worker 与插件进程约定的协议版本号，变更需双方同步 */
constexpr int kPluginProtocolVersion = 2;

// ===== 错误码 =====

/** 成功 */
constexpr int kPluginErrorOk = 0;

/** 业务层错误（算法执行返回非零，通用兜底） */
constexpr int kPluginErrorBusinessError = 2001;

// 以下错误码保留给插件侧使用，框架内部不直接引用：
/** 算法输入错误（JSON 解析失败、参数不合法等，通常不可重试） */
constexpr int kPluginErrorAlgorithmInput = 2002;
/** 算法运行时错误（执行异常、线程池创建失败等） */
constexpr int kPluginErrorAlgorithmRuntime = 2003;
/** 算法输出错误（导出失败、输出文件缺失等） */
constexpr int kPluginErrorAlgorithmOutput = 2004;

/** Handshake 协议版本不匹配 */
constexpr int kPluginErrorProtocolMismatch = 4001;

/** 未知算法 / 算法未注册（统一使用 4004，与插件侧 proto 响应一致） */
constexpr int kPluginErrorUnknownAlgorithm = 4004;

// 以下错误码保留给插件侧使用，框架内部不直接引用：
/** 缺少必要参数 */
constexpr int kPluginErrorMissingParam = 4005;

/** 传输层错误（brpc 失败 / 插件进程不可用） */
constexpr int kPluginErrorTransportError = 7001;

/** 内部错误（通用兜底，对应 HTTP 500） */
constexpr int kPluginErrorInternal = 500;
/** 插件注册失败（model_id 冲突或 Worker 拒绝） */
constexpr int kPluginErrorRegistrationFailure = 409;
/** 插件未找到（对应 HTTP 404） */
constexpr int kPluginErrorPluginNotFound = 404;

// ===== 回环地址前缀 =====

/** 本地回环地址前缀（插件进程绑定和自注册使用） */
constexpr const char* kLoopbackPrefix = "127.0.0.1:";

// ===== Plugin SDK 版本 =====
// 接口不兼容变更时递增 Major，新增向后兼容功能时递增 Minor

constexpr int kPluginSdkVersionMajor = 1;
constexpr int kPluginSdkVersionMinor = 0;

// ===== 运行时默认值 =====
// 以下常量是该文件的唯一定义点，避免跨文件重复硬编码

/** 插件默认执行超时（毫秒） */
constexpr int64_t kDefaultPluginTimeoutMs = 120000;

/** brpc 默认 RPC 协议名（baidu_std），Master/Worker/Plugin 间通用，非插件专属 */
constexpr const char* kBrpcProtocol = "baidu_std";

// ===== 插件进程间通信超时（Worker ↔ Plugin） =====

/** 通用插件连接超时（毫秒） */
constexpr int kPluginConnectTimeoutMs = 3000;
/** Handshake 单次 RPC 超时（毫秒），故意设短以快速检测不可达进程 */
constexpr int kPluginHandshakeRpcTimeoutMs = 500;
/** Handshake 总等待窗口（毫秒） */
constexpr int kPluginHandshakeWindowMs = 3000;
/** 插件进程重启间隔（毫秒） */
constexpr int kPluginRestartWaitMs = 100;
/** 跨线程协调超时（毫秒） */
constexpr int kPluginThreadCoordTimeoutMs = 10000;

// ===== Master ↔ Worker 通信超时 =====

/** Master 连接 Worker 超时（毫秒） */
constexpr int kMasterConnectTimeoutMs = 1000;
/** Master 调用 Worker RPC 超时（毫秒） */
constexpr int kMasterRpcTimeoutMs = 3000;
/** Master ↔ Worker RPC 最大重试次数 */
constexpr int kMasterMaxRetry = 3;
/** Master 探测 Worker 健康检查超时（毫秒） */
constexpr int kMasterHealthCheckTimeoutMs = 500;

// ===== 插件注册超时 =====

/** 插件自注册到 Worker 的重试次数 */
constexpr int kPluginRegistrationRetryCount = 5;
/** 插件自注册单次 RPC 超时（毫秒） */
constexpr int kPluginRegistrationRpcTimeoutMs = 3000;

// kDefaultMaxCompletedJobs 定义在 config/AppConfig.h

// ===== 安装路径常量（由安装结构固定，唯一定义点） =====

/** 插件运行目录 */
constexpr const char* kPluginDir = "./plugins";

/** ZIP 插件包存放目录 */
constexpr const char* kPluginZipDir = "./plugin_zips";

/** PluginHost 可执行文件路径（library 模式插件需要） */
constexpr const char* kPluginHostPath = "./libexec/dcp_plugin_host";

/** 通用 wrapper .so 路径（ZIP 解压时写入 plugin.yaml 的 library 字段） */
constexpr const char* kGenericPluginSoPath = "./lib/libdcp_generic_plugin.so";

/** Master workers.list 命名服务文件路径 */
constexpr const char* kWorkersListPath = "./config/workers.list";

/** dcp.yaml 统一配置文件候选路径 */
constexpr const char* kDcpConfigPaths[] = {
    "./config/dcp.yaml",
    "/opt/dcp/conf/dcp.yaml",
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_CONSTANTS_H
