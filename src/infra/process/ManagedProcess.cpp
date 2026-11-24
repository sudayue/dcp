#include "ManagedProcess.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "ConsoleCapture.h"
#include "ProcessIdentity.h"
#include "infra/crypto/Sha256.h"
#include "infra/file/UniqueFileDescriptor.h"

namespace dcp::process {
namespace {
using Json = nlohmann::json;
using file::UniqueFileDescriptor;
constexpr std::size_t kRecordLimit = 64U * 1024U;

std::string ReadText(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("无法读取受管运行输入：" + path.string());
    }
    std::string result;
    std::array<char, 4096> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        result.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
        if (result.size() > kRecordLimit) {
            throw std::runtime_error("受管运行输入超过 64 KiB");
        }
    }
    if (input.bad()) {
        throw std::runtime_error("受管运行输入读取失败");
    }
    return result;
}

void WriteRecord(const std::filesystem::path& path, const Json& record)
{
    const auto data = record.dump() + "\n";
    if (data.size() > kRecordLimit) {
        throw std::runtime_error("受管运行记录超过 64 KiB");
    }
    const auto temporary = path.string() + "." + std::to_string(::getpid()) + ".tmp";
    UniqueFileDescriptor file(::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (file.Get() < 0) {
        throw std::runtime_error("无法创建受管运行记录");
    }
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto count = ::write(file.Get(), data.data() + offset, data.size() - offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            throw std::runtime_error("受管运行记录写入失败");
        }
        offset += static_cast<std::size_t>(count);
    }
    if (::fsync(file.Get()) != 0 || ::rename(temporary.c_str(), path.c_str()) != 0) {
        throw std::runtime_error("受管运行记录发布失败");
    }
    UniqueFileDescriptor directory(::open(path.parent_path().c_str(), O_DIRECTORY | O_CLOEXEC));
    if (directory.Get() < 0 || ::fsync(directory.Get()) != 0) {
        throw std::runtime_error("受管运行目录同步失败");
    }
}

void SendReply(int socket, const Json& value)
{
    const auto data = value.dump() + "\n";
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto count = ::send(socket, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return;
        }
        offset += static_cast<std::size_t>(count);
    }
}
}  // namespace

struct ManagedProcess::Impl
{
    Impl(const std::filesystem::path& path, const std::filesystem::path& configPath)
    {
        launch = Json::parse(ReadText(path));
        if (launch.at("version") != 1 ||
            launch.at("prefix").get<std::string>() != std::filesystem::current_path().string()) {
            throw std::runtime_error("受管启动记录版本或安装根不匹配");
        }
        const auto directory = std::filesystem::canonical(path.parent_path());
        recordPath = directory / "process.json";
        const auto snapshot = directory / "config.yaml";
        if (std::filesystem::canonical(configPath) != snapshot) {
            throw std::runtime_error("受管进程必须使用本次不可变配置快照");
        }
        if (crypto::Sha256::Calculate(ReadText(snapshot)) != launch.at("config_sha256")) {
            throw std::runtime_error("受管配置快照摘要不匹配");
        }
        lock = UniqueFileDescriptor(
            ::open((directory.parent_path() / "process.lock").c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600)
        );
        if (lock.Get() < 0 || ::flock(lock.Get(), LOCK_EX | LOCK_NB) != 0) {
            throw std::runtime_error("实例已有受管进程，拒绝重复初始化");
        }
        const auto identity = ReadCurrentProcessIdentity();
        struct stat executable
        {
        };
        if (::stat("/proc/self/exe", &executable) != 0) {
            throw std::runtime_error("无法核验本次程序身份");
        }
        auto boot = ReadText("/proc/sys/kernel/random/boot_id");
        while (!boot.empty() && (boot.back() == '\n' || boot.back() == '\r')) {
            boot.pop_back();
        }
        if (launch.at("boot_id") != boot) {
            throw std::runtime_error("受管启动记录属于另一次系统启动");
        }
        state = {
            {"version", 1},
            {"generation_id", launch.at("generation_id")},
            {"prefix", launch.at("prefix")},
            {"name", launch.at("name")},
            {"kind", launch.at("kind")},
            {"boot_id", boot},
            {"pid_namespace", std::filesystem::read_symlink("/proc/self/ns/pid").string()},
            {"pid", identity.pid},
            {"start_ticks", std::to_string(identity.startTicks)},
            {"uid", ::geteuid()},
            {"executable", std::filesystem::read_symlink("/proc/self/exe").string()},
            {"executable_device", executable.st_dev},
            {"executable_inode", executable.st_ino},
            {"phase", "waiting"},
            {"description", Json::object()},
            {"exit_code", nullptr},
            {"control", launch.at("control")},
            {"config", launch.at("source_config")},
            {"config_sha256", launch.at("config_sha256")}
        };
        console = std::make_unique<ConsoleCapture>(launch.at("console").get<std::string>());
        const auto address = launch.at("control").get<std::string>();
        sockaddr_un endpoint{};
        endpoint.sun_family = AF_UNIX;
        if (address.size() < 2 || address.front() != '@' || address.size() >= sizeof(endpoint.sun_path)) {
            throw std::runtime_error("受管控制地址非法");
        }
        std::memcpy(endpoint.sun_path + 1, address.data() + 1, address.size() - 1);
        server = UniqueFileDescriptor(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
        if (server.Get() < 0 ||
            ::bind(
                server.Get(), reinterpret_cast<const sockaddr*>(&endpoint),
                static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + address.size())
            ) != 0 ||
            ::listen(server.Get(), 8) != 0) {
            throw std::runtime_error("无法建立受管控制端口");
        }
        WriteRecord(recordPath, state);
        worker = std::thread(&Impl::Serve, this);
    }

    ~Impl()
    {
        stopping = true;
        if (worker.joinable()) {
            worker.join();
        }
    }

    void WaitAuthorization()
    {
        std::unique_lock<std::mutex> guard(mutex);
        if (!changed.wait_for(guard, std::chrono::seconds(120), [this] { return authorized || stopRequested; }) ||
            !authorized) {
            state["phase"] = "failed";
            state["error"] = "未在初始期限内获得受管初始化授权";
            WriteRecord(recordPath, state);
            throw std::runtime_error("未在初始期限内获得受管初始化授权");
        }
    }

    void Serve() noexcept
    {
        while (!stopping) {
            pollfd descriptor{server.Get(), POLLIN, 0};
            if (::poll(&descriptor, 1, 100) <= 0) {
                continue;
            }
            UniqueFileDescriptor connection(::accept4(server.Get(), nullptr, nullptr, SOCK_CLOEXEC));
            if (connection.Get() < 0) {
                continue;
            }
            try {
                ucred peer{};
                socklen_t size = sizeof(peer);
                if (::getsockopt(connection.Get(), SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 ||
                    (peer.uid != 0 && peer.uid != ::geteuid())) {
                    continue;
                }
                timeval timeout{1, 0};
                static_cast<void>(::setsockopt(connection.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
                static_cast<void>(::setsockopt(connection.Get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)));
                std::string data;
                std::array<char, 4096> buffer{};
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                while (!stopping && std::chrono::steady_clock::now() < deadline && data.size() <= kRecordLimit &&
                       data.find('\n') == std::string::npos) {
                    const auto count = ::recv(connection.Get(), buffer.data(), buffer.size(), 0);
                    if (count <= 0) {
                        break;
                    }
                    data.append(buffer.data(), static_cast<std::size_t>(count));
                }
                const bool hasCompleteRecord = !data.empty() && data.back() == '\n';
                if (data.size() > kRecordLimit || !hasCompleteRecord) {
                    continue;
                }
                const auto request = Json::parse(data);
                if (request.at("version") != 1 || request.at("generation_id") != launch.at("generation_id")) {
                    SendReply(connection.Get(), {{"ok", false}, {"error", "管理代次或版本不匹配"}});
                    continue;
                }
                const auto operation = request.at("operation").get<std::string>();
                bool terminate = false;
                Json reply;
                {
                    std::unique_lock<std::mutex> guard(mutex);
                    if (operation == "activate" && !stopRequested) {
                        authorized = true;
                        changed.notify_all();
                    } else if (operation == "stop") {
                        terminate = !std::exchange(stopRequested, true);
                        if (!commandHandler) {
                            stopping = true;
                        }
                        changed.notify_all();
                    } else if (operation != "query") {
                        const auto handler = commandHandler;
                        guard.unlock();
                        if (!handler || !handler(operation, request)) {
                            SendReply(connection.Get(), {{"ok", false}, {"error", "受管操作非法或当前不可用"}});
                            continue;
                        }
                        guard.lock();
                    }
                    reply = {{"ok", true}, {"result", state}};
                }
                SendReply(connection.Get(), reply);
                if (terminate) {
                    static_cast<void>(::kill(::getpid(), SIGTERM));
                }
            } catch (const std::exception&) {
                try {
                    SendReply(connection.Get(), {{"ok", false}, {"error", "受管请求无效"}});
                } catch (...) {
                    // 丢弃本次失败回复并释放连接；已确认的生命周期状态仍生效。
                    continue;
                }
            }
        }
    }

    Json launch;
    Json state;
    std::filesystem::path recordPath;
    UniqueFileDescriptor lock;
    UniqueFileDescriptor server;
    std::unique_ptr<ConsoleCapture> console;
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> stopping{false};
    bool authorized = false;
    bool stopRequested = false;
    CommandHandler commandHandler;
    std::thread worker;
};

ManagedProcess::ManagedProcess(const std::filesystem::path& configPath)
{
    const auto* path = std::getenv("DCP_MANAGED_LAUNCH");
    if (path != nullptr && *path != '\0') {
        m_impl = std::make_unique<Impl>(path, configPath);
        m_impl->WaitAuthorization();
    }
}

ManagedProcess::~ManagedProcess() = default;

void ManagedProcess::Describe(nlohmann::json description, std::optional<std::string_view> declaredName)
{
    if (m_impl) {
        std::lock_guard<std::mutex> guard(m_impl->mutex);
        if (declaredName && *declaredName != m_impl->launch.at("name").get_ref<const std::string&>()) {
            throw std::invalid_argument("受管进程声明名称与启动记录不一致");
        }
        m_impl->state["description"] = std::move(description);
        m_impl->state["phase"] = "initializing";
        WriteRecord(m_impl->recordPath, m_impl->state);
    }
}

void ManagedProcess::Running(std::string instanceId)
{
    if (m_impl) {
        std::lock_guard<std::mutex> guard(m_impl->mutex);
        m_impl->state["phase"] = "running";
        m_impl->state["instance_id"] = instanceId;
        m_impl->state["description"]["instance_id"] = std::move(instanceId);
        WriteRecord(m_impl->recordPath, m_impl->state);
    }
}

void ManagedProcess::PublishInstanceId(std::string_view instanceId)
{
    if (m_impl) {
        std::lock_guard<std::mutex> guard(m_impl->mutex);
        m_impl->state["instance_id"] = instanceId;
        WriteRecord(m_impl->recordPath, m_impl->state);
    }
}

void ManagedProcess::SetCommandHandler(CommandHandler handler)
{
    if (m_impl) {
        std::lock_guard<std::mutex> guard(m_impl->mutex);
        m_impl->commandHandler = std::move(handler);
    }
}

void ManagedProcess::Finish(int exitCode) noexcept
{
    try {
        if (m_impl) {
            std::lock_guard<std::mutex> guard(m_impl->mutex);
            m_impl->state["phase"] = "exited";
            m_impl->state["exit_code"] = exitCode;
            WriteRecord(m_impl->recordPath, m_impl->state);
        }
    } catch (const std::exception& error) {
        std::cerr << "受管退出记录未能发布：" << error.what() << '\n';
    } catch (...) {
        std::cerr << "受管退出记录未能发布：未知异常\n";
    }
}
}  // namespace dcp::process
