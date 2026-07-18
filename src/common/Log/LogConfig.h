/**
 * @file LogConfig.h
 * @brief 日志配置与初始化接口
 *
 * 仅需打日志的 TU 包含 log/Log.h（宏）；需要配置日志的入口（各进程 main）包含本头，
 * 调用 dcp::log::Init() 一次，退出前调用 dcp::log::Shutdown() 优雅落盘。
 *
 * 本头不依赖 spdlog（实现封闭在 LogConfig.cpp），各进程配置 Adapter 可直接持有。
 *
 * 日志文件路径由各进程 main 按进程类型固定传入（如 ./logs/master.log），不进配置——
 * master/worker/standalone 各写独立文件，避免共用同一文件交错。等级/大小/份数/终端
 * 开关由 dcp.yaml 的 logging 段配置，便于运维。
 */
#ifndef DCP_COMMON_LOG_LOG_CONFIG_H
#define DCP_COMMON_LOG_LOG_CONFIG_H

#include <cstddef>
#include <string>

namespace dcp {
class YamlReader;
}

namespace dcp::log {

/**
 * @brief 日志配置（运维可经 dcp.yaml 的 logging 段调整）
 *
 * 文件输出始终启用（filePath 由 main 固定传入）；console 默认关闭——已落文件后
 * 终端输出主要用于前台调试，需时经 yaml 设 console: true 开启。
 */
struct LogConfig
{
    std::string level = "INFO";              ///< 等级：DEBUG/INFO/WARN/ERROR（大小写不敏感）
    std::size_t maxSize = 50 * 1024 * 1024;  ///< 单文件最大字节数
    std::size_t maxFiles = 5;                ///< 保留归档份数（0=不保留备份，超出 maxSize 仍会截断当前文件）
    bool console = false;                    ///< 是否同时输出终端（默认仅文件）
};

/**
 * @brief 初始化全局日志
 *
 * 进程启动时调用一次（内部 once_flag 守卫，重复调用安全）。按 filePath 创建滚动文件
 * sink（父目录不存在则创建），console=true 时追加彩色终端 sink，组合为 spdlog 默认
 * logger。宿主与插件 .so 经 shared spdlog 共享同一全局状态。
 *
 * @param config   日志配置（等级/大小/份数/终端开关）
 * @param filePath 日志文件路径，由 main 按进程类型固定传入（如 "./logs/master.log"）
 */
void Init(const LogConfig& config, const std::string& filePath);

/**
 * @brief 优雅退出：flush 全部 logger 并释放 spdlog 资源
 *
 * 进程退出前调用，确保缓冲日志落盘。全局操作，测试勿调。
 */
void Shutdown();

/**
 * @brief 从基础 YAML Reader 读取通用日志配置
 * @param reader 已加载的 YAML Reader
 * @return 日志配置
 * @throws std::runtime_error 配置类型或取值无效时抛出
 */
LogConfig LoadLogConfig(const YamlReader& reader);

}  // namespace dcp::log

#endif  // DCP_COMMON_LOG_LOG_CONFIG_H
