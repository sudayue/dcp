/**
 * @file LogConfig.cpp
 * @brief 日志初始化实现 — 终端 + 滚动文件 sink，可选 gzip 归档
 *
 * 重依赖（spdlog sinks / filesystem / zlib）封闭于此，LogConfig.h 仅暴露配置与接口。
 *
 * 归档压缩：spdlog 原生 rotating_file_sink 不支持压缩，本文件实现
 * CompressingRotatingFileSink。编译期 DCP_LOG_GZIP_ENABLED（CMake 检测到 zlib
 * 链接时定义）开启 gzip 归档：当前文件超限 → 压缩为 filename.1.gz，旧 .gz 顺次
 * 上移，超出 maxFiles 的最老 .gz 删除。未定义时退化为明文轮转（filename.1/.2…）。
 */
#include "LogConfig.h"

#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>
#include <vector>

#include <spdlog/spdlog.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#ifdef DCP_LOG_GZIP_ENABLED
#include <zlib.h>
#endif

namespace dcp::log {
namespace detail {

/**
 * @brief 支持归档压缩的滚动文件 sink（std::mutex 线程安全）
 *
 * 轮转：当前文件达 maxSize → 关闭 → 归档链上移 → 当前文件归档为 .1（gzip 或明文）
 * → 新开当前文件。maxFiles 控制保留份数，最老的超额归档删除。
 */
class CompressingRotatingFileSink : public spdlog::sinks::base_sink<std::mutex> {
public:
    CompressingRotatingFileSink(const std::string& filename, std::size_t maxSize, std::size_t maxFiles)
        : m_filename(filename)
        , m_maxSize(maxSize)
        , m_maxFiles(maxFiles)
    {
        OpenFile();
    }

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override
    {
        spdlog::memory_buf_t formatted;
        this->formatter_->format(msg, formatted);
        m_file.write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
        m_currentSize += formatted.size();
        if (m_maxSize > 0 && m_maxFiles > 0 && m_currentSize >= m_maxSize) {
            Rotate();
        }
    }

    void flush_() override
    {
        m_file.flush();
    }

private:
    void OpenFile()
    {
        m_file.open(m_filename, std::ios::app);
        m_currentSize = FileSize(m_filename);
    }

    void Rotate()
    {
        m_file.close();
        std::error_code errorCode;
        // 删除最老的归档，其余顺次上移
        std::filesystem::remove(ArchiveName(m_maxFiles), errorCode);
        for (std::size_t i = m_maxFiles - 1; i >= 1; --i) {
            std::string source = ArchiveName(i);
            std::string destination = ArchiveName(i + 1);
            if (std::filesystem::exists(source, errorCode)) {
                std::filesystem::rename(source, destination, errorCode);
            }
        }
#ifdef DCP_LOG_GZIP_ENABLED
        // 当前文件压缩为 .1.gz 后删除原文件
        GzipFile(m_filename, ArchiveName(1));
        std::filesystem::remove(m_filename, errorCode);
#else
        // 明文轮转：当前文件重命名为 .1
        std::filesystem::rename(m_filename, ArchiveName(1), errorCode);
#endif
        OpenFile();
    }

    /// 归档文件名：gzip 模式 filename.N.gz，明文模式 filename.N
    std::string ArchiveName(std::size_t index) const
    {
        std::string name = m_filename + "." + std::to_string(index);
#ifdef DCP_LOG_GZIP_ENABLED
        name += ".gz";
#endif
        return name;
    }

#ifdef DCP_LOG_GZIP_ENABLED
    /// 用 zlib 将 sourcePath 压缩为 gzip 格式 destinationPath
    void GzipFile(const std::string& sourcePath, const std::string& destinationPath)
    {
        gzFile gzipOutput = gzopen(destinationPath.c_str(), "wb");
        if (!gzipOutput) {
            return;
        }
        std::ifstream inputFile(sourcePath, std::ios::binary);
        if (inputFile) {
            std::vector<char> readBuffer(64 * 1024);
            while (inputFile.read(readBuffer.data(), static_cast<std::streamsize>(readBuffer.size()))
                   || inputFile.gcount() > 0) {
                std::streamsize bytesRead = inputFile.gcount();
                if (bytesRead > 0) {
                    gzwrite(gzipOutput, readBuffer.data(), static_cast<unsigned>(bytesRead));
                }
            }
        }
        gzclose(gzipOutput);
    }
#endif

    static std::size_t FileSize(const std::string& filePath)
    {
        std::error_code errorCode;
        auto size = std::filesystem::file_size(filePath, errorCode);
        return errorCode ? 0 : static_cast<std::size_t>(size);
    }

    std::string m_filename;
    std::size_t m_maxSize;
    std::size_t m_maxFiles;
    std::ofstream m_file;
    std::size_t m_currentSize = 0;
};

}  // namespace detail

namespace {

/// 等级字符串 → spdlog level（大小写不敏感，无法识别回退 INFO）
spdlog::level::level_enum ParseLevel(const std::string& levelStr)
{
    std::string upperStr;
    upperStr.reserve(levelStr.size());
    for (char ch : levelStr) {
        upperStr.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
    if (upperStr == "DEBUG") {
        return spdlog::level::debug;
    }
    if (upperStr == "INFO") {
        return spdlog::level::info;
    }
    if (upperStr == "WARN" || upperStr == "WARNING") {
        return spdlog::level::warn;
    }
    if (upperStr == "ERROR") {
        return spdlog::level::err;
    }
    return spdlog::level::info;
}

}  // namespace

void Init(const LogConfig& config, const std::string& filePath)
{
    static std::once_flag onceFlag;
    std::call_once(onceFlag, [&]() {
        const spdlog::level::level_enum logLevel = ParseLevel(config.level);

        std::vector<spdlog::sink_ptr> sinks;
        if (config.console) {
            sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
        }
        if (!filePath.empty()) {
            // 父目录不存在则创建
            std::filesystem::path logPath(filePath);
            if (logPath.has_parent_path()) {
                std::error_code errorCode;
                std::filesystem::create_directories(logPath.parent_path(), errorCode);
            }
            sinks.push_back(std::make_shared<detail::CompressingRotatingFileSink>(
                filePath, config.maxSize, config.maxFiles));
        }

        if (sinks.empty()) {
            // console=false 且 filePath 空：无 sink，保留 spdlog 默认 stdout logger 仅设等级
            spdlog::set_level(logLevel);
            return;
        }

        auto logger = std::make_shared<spdlog::logger>("dcp", sinks.begin(), sinks.end());
        logger->set_level(logLevel);
        logger->flush_on(spdlog::level::err);
        spdlog::set_default_logger(logger);
        spdlog::flush_every(std::chrono::seconds(3));
    });
}

void Shutdown()
{
    spdlog::shutdown();
}

}  // namespace dcp::log
