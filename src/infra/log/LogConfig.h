/**
 * @file LogConfig.h
 * @brief 日志配置与初始化接口
 *
 * 仅需打日志的 TU 包含 log/Log.h（宏）；需要配置日志的入口（各进程 main）包含本头，
 * 调用 dcp::log::Init() 一次，退出前调用 dcp::log::Shutdown() 优雅落盘。
 *
 * 本头不依赖 spdlog（实现封闭在 LogConfig.cpp），各进程配置 Adapter 可直接持有。
 *
 * 日志文件路径由各进程部署配置提供，避免实例共用同一文件。YAML 的 logging 段只读取
 * level/console，供用户选择诊断等级和终端输出；滚动大小与归档份数使用代码默认策略。
 */
#ifndef DCP_INFRA_LOG_LOG_CONFIG_H
#define DCP_INFRA_LOG_LOG_CONFIG_H

#include <cstddef>
#include <string>

namespace dcp {
class YamlReader;
}

namespace dcp::log {

/**
 * @brief 日志初始化参数；YAML 仅开放 level/console，滚动策略供代码装配与测试使用
 *
 * 文件输出始终启用（filePath 由进程装配传入）；console 默认关闭——已落文件后
 * 终端输出主要用于前台调试，需时经 yaml 设 console: true 开启。
 */
struct LogConfig
{
    std::string level = "INFO";              ///< 等级：DEBUG/INFO/WARN/ERROR（大小写不敏感）
    std::size_t maxSize = 50 * 1024 * 1024;  ///< 代码固定单文件最大字节数，测试可注入
    std::size_t maxFiles = 5;                ///< 代码固定保留归档份数，测试可注入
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
 * @param filePath 日志文件路径，由进程部署配置提供
 * @throws std::runtime_error 等级不受支持时抛出
 */
void Init(const LogConfig& config, const std::string& filePath);
/** @brief 校验日志设置并为启动诊断建立控制台输出，此时尚未创建实例文件。 */
void InitStartup(const LogConfig& config);

/**
 * @brief 优雅退出：flush 全部 logger 并释放 spdlog 资源
 *
 * 进程退出前调用，确保缓冲日志落盘。全局操作，测试勿调。
 */
void Shutdown();

/**
 * @brief 从 YAML 的 logging 段读取诊断等级和终端开关，保留代码中的滚动策略
 * @param reader 已加载的 YAML Reader
 * @return 日志配置
 * @throws std::runtime_error 配置类型或取值无效时抛出
 */
LogConfig LoadLogConfig(const YamlReader& reader);

}  // namespace dcp::log

#endif  // DCP_INFRA_LOG_LOG_CONFIG_H
