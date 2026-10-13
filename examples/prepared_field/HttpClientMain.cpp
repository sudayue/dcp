/** @brief 普通 HTTP 断面消费者示例；仅依赖 cpp-httplib、JSON 与 STL，不链接 DCP 库。 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr std::size_t kMetadataBytes = 64 * 1024;
constexpr std::size_t kInputBytes = 60 * 1024 * 1024;
constexpr std::size_t kResultBytes = 32 * 1024 * 1024;
constexpr std::size_t kHeaderBytes = 32;
constexpr std::uint64_t kMaxCells = 4000000;
constexpr const char* kOperation = "solve_prepared_field";

struct Options
{
    std::string endpoint;
    std::string inputPath;
    std::string outputPath;
    int timeoutMs = 120000;
    int pollMs = 100;
};

struct HttpReply
{
    int status;
    httplib::Headers headers;
    std::string body;
};

struct Field
{
    std::uint32_t NRz;
    std::uint32_t NRr;
    std::uint32_t NumThreads;
    std::vector<double> TLout;
};

Options ParseOptions(int argc, char** argv)
{
    Options options;
    for (int index = 1; index < argc; index += 2) {
        if (index + 1 >= argc) {
            throw std::runtime_error("参数缺少值");
        }
        const std::string key = argv[index];
        const std::string value = argv[index + 1];
        if (key == "--endpoint") {
            options.endpoint = value;
        } else if (key == "--input") {
            options.inputPath = value;
        } else if (key == "--output") {
            options.outputPath = value;
        } else if (key == "--timeout-ms") {
            options.timeoutMs = std::stoi(value);
        } else if (key == "--poll-ms") {
            options.pollMs = std::stoi(value);
        } else {
            throw std::runtime_error("未知参数：" + key);
        }
    }
    if (options.endpoint.rfind("http://", 0) != 0 || options.inputPath.empty() || options.outputPath.empty() ||
        options.timeoutMs <= 0 || options.pollMs <= 0) {
        throw std::runtime_error(
            "需要 --endpoint http://HOST:PORT --input REQUEST.json --output RESULT.btl；期限必须为正"
        );
    }
    return options;
}

std::string ReadInput(const std::string& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    if (!input || length <= 0 || static_cast<std::uint64_t>(length) > kInputBytes) {
        throw std::runtime_error("输入 JSON 文件不可读、为空或超过 60 MiB");
    }
    std::string bytes(static_cast<std::size_t>(length), '\0');
    input.seekg(0);
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!input || !Json::accept(bytes)) {
        throw std::runtime_error("输入不是完整合法 JSON");
    }
    return bytes;
}

void SetDeadline(httplib::Client& client, Clock::time_point deadline)
{
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    if (remaining <= 0) {
        throw std::runtime_error("等待远端求解超时");
    }
    client.set_connection_timeout(std::chrono::milliseconds(std::min<std::int64_t>(5000, remaining)));
    client.set_read_timeout(std::chrono::milliseconds(remaining));
    client.set_write_timeout(std::chrono::milliseconds(remaining));
    client.set_max_timeout(static_cast<std::time_t>(remaining));
}

HttpReply Call(
    httplib::Client& client, const std::string& method, const std::string& path, const std::string& body,
    std::size_t maximum
)
{
    std::string bytes;
    const auto receive = [&](const char* data, std::size_t size) {
        if (size > maximum - bytes.size()) {
            return false;
        }
        bytes.append(data, size);
        return true;
    };
    const httplib::Headers headers;
    const auto response = method == "POST" ? client.Post(path, headers, body, "application/json", receive)
                                           : client.Get(path, headers, receive);
    if (!response) {
        throw std::runtime_error("HTTP 请求失败或响应超过读取额度：" + httplib::to_string(response.error()));
    }
    return {response->status, response->headers, std::move(bytes)};
}

std::string Header(const HttpReply& reply, const std::string& name)
{
    const auto found = reply.headers.find(name);
    return found == reply.headers.end() ? std::string{} : found->second;
}

void CheckIdentity(const Json& body, const Json& accepted)
{
    for (const auto* key : {"job_id", "request_id", "plugin_id", "version", "package_digest", "operation"}) {
        if (body.at(key) != accepted.at(key)) {
            throw std::runtime_error("Job 状态与接纳回执关联不一致");
        }
    }
}

bool IsJobId(const std::string& value)
{
    if (value.size() != 36) {
        return false;
    }
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (value[index] != '-') {
                return false;
            }
        } else if (!((value[index] >= '0' && value[index] <= '9') || (value[index] >= 'a' && value[index] <= 'f'))) {
            return false;
        }
    }
    return true;
}

std::uint64_t ReadUnsigned(const std::string& bytes, std::size_t offset, std::size_t width)
{
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index) {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (index * 8U);
    }
    return value;
}

Field DecodeField(const std::string& bytes)
{
    static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559, "BTL1 需要 IEEE754 binary64");
    if (bytes.size() < kHeaderBytes || bytes.size() > kResultBytes || bytes.compare(0, 4, "BTL1") != 0 ||
        ReadUnsigned(bytes, 4, 2) != 1 || ReadUnsigned(bytes, 6, 2) != kHeaderBytes ||
        ReadUnsigned(bytes, 20, 2) != 1 || ReadUnsigned(bytes, 22, 2) != 0) {
        throw std::runtime_error("BTL1 头不完整或不支持");
    }
    Field field{
        static_cast<std::uint32_t>(ReadUnsigned(bytes, 8, 4)),
        static_cast<std::uint32_t>(ReadUnsigned(bytes, 12, 4)),
        static_cast<std::uint32_t>(ReadUnsigned(bytes, 16, 4)),
        {}
    };
    const auto cells = static_cast<std::uint64_t>(field.NRz) * field.NRr;
    if (field.NRz == 0 || field.NRr == 0 || field.NumThreads == 0 || cells > kMaxCells ||
        ReadUnsigned(bytes, 24, 8) != cells * 8 || bytes.size() != kHeaderBytes + cells * 8) {
        throw std::runtime_error("BTL1 网格、线程数或完整场长度无效");
    }
    field.TLout.resize(static_cast<std::size_t>(cells));
    for (std::size_t index = 0; index < field.TLout.size(); ++index) {
        const auto bits = ReadUnsigned(bytes, kHeaderBytes + index * 8, 8);
        std::memcpy(&field.TLout[index], &bits, 8);
        if (!std::isfinite(field.TLout[index])) {
            throw std::runtime_error("BTL1 场含非有限数值");
        }
    }
    return field;
}

double ElapsedMs(Clock::time_point start, Clock::time_point end)
{
    return std::chrono::duration<double, std::milli>(end - start).count();
}

Json Solve(const Options& options)
{
    const auto started = Clock::now();
    const auto input = ReadInput(options.inputPath);
    const auto inputReady = Clock::now();
    const auto deadline = started + std::chrono::milliseconds(options.timeoutMs);
    httplib::Client client(options.endpoint);
    client.set_follow_location(false);
    client.set_keep_alive(true);
    std::string jobPath;
    try {
        SetDeadline(client, deadline);
        const auto reply =
            Call(client, "POST", std::string("/api/dcp/v4/plugins/dcp.acoustic/") + kOperation, input, kMetadataBytes);
        if (reply.status != 202) {
            throw std::runtime_error("DCP 未接纳断面：HTTP " + std::to_string(reply.status) + " " + reply.body);
        }
        const auto submitted = Clock::now();
        const auto accepted = Json::parse(reply.body);
        const auto jobId = accepted.at("job_id").get<std::string>();
        if (!IsJobId(jobId)) {
            throw std::runtime_error("接纳回执的 Job ID 无效；不会重复提交");
        }
        // 只由已验证 UUID 派生本 endpoint 的路径；已知 Job 在后续身份失败时也尽力取消。
        jobPath = "/api/dcp/v4/jobs/" + jobId;
        if (accepted.at("plugin_id") != "dcp.acoustic" || accepted.at("operation") != kOperation) {
            throw std::runtime_error("接纳回执的执行身份无效；不会重复提交");
        }
        if (accepted.at("status_url") != jobPath || accepted.at("result_url") != jobPath + "/result") {
            throw std::runtime_error("接纳回执的结果地址无效");
        }
        Json status;
        for (;;) {
            SetDeadline(client, deadline);
            const auto stateReply = Call(client, "GET", jobPath, {}, kMetadataBytes);
            if (stateReply.status != 200) {
                throw std::runtime_error("查询 Job 失败：HTTP " + std::to_string(stateReply.status));
            }
            status = Json::parse(stateReply.body);
            CheckIdentity(status, accepted);
            const auto state = status.at("state").get<std::string>();
            if (state == "succeeded") {
                break;
            }
            if (state != "queued" && state != "running") {
                throw std::runtime_error("远端求解未成功：" + status.dump());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(options.pollMs));
        }
        const auto ready = Clock::now();
        const auto resultSize = status.at("result_size").get<std::size_t>();
        if (status.at("result_encoding") != "binary" || resultSize > kResultBytes || resultSize < kHeaderBytes ||
            status.at("result_expired").get<bool>()) {
            throw std::runtime_error("成功结果的编码、容量或有效期无效");
        }
        for (const auto* key : {"plugin_id", "version", "package_digest", "operation"}) {
            if (status.at("execution_receipt").at(key) != accepted.at(key)) {
                throw std::runtime_error("成功结果的执行回执与接纳发布不一致");
            }
        }
        SetDeadline(client, deadline);
        const auto result = Call(client, "GET", jobPath + "/result", {}, resultSize);
        if (result.status != 200 || result.body.size() != resultSize ||
            Header(result, "Content-Type") != "application/octet-stream" ||
            Header(result, "DCP-Result-Encoding") != "binary" ||
            Header(result, "DCP-Result-Size") != std::to_string(resultSize) ||
            Header(result, "DCP-Request-Id") != accepted.at("request_id").get<std::string>() ||
            Header(result, "DCP-Plugin-Id") != accepted.at("plugin_id").get<std::string>() ||
            Header(result, "DCP-Plugin-Version") != accepted.at("version").get<std::string>() ||
            Header(result, "DCP-Package-Digest") != accepted.at("package_digest").get<std::string>() ||
            Header(result, "DCP-Operation") != kOperation ||
            Header(result, "DCP-Plugin-Instance-Id") !=
                status.at("execution_receipt").at("plugin_instance_id").get<std::string>()) {
            throw std::runtime_error("结果长度或执行回执与成功状态不一致");
        }
        const auto downloaded = Clock::now();
        const auto field = DecodeField(result.body);
        const auto decoded = Clock::now();
        std::ofstream output(options.outputPath, std::ios::binary | std::ios::trunc);
        output.write(result.body.data(), static_cast<std::streamsize>(result.body.size()));
        output.close();
        if (!output) {
            throw std::runtime_error("结果文件保存失败");
        }
        return {
            {"job_id", jobId},
            {"request_id", accepted.at("request_id")},
            {"NRz", field.NRz},
            {"NRr", field.NRr},
            {"NumThreads", field.NumThreads},
            {"input_bytes", input.size()},
            {"result_bytes", resultSize},
            {"input_read_ms", ElapsedMs(started, inputReady)},
            {"submit_ms", ElapsedMs(inputReady, submitted)},
            {"wait_ms", ElapsedMs(submitted, ready)},
            {"download_ms", ElapsedMs(ready, downloaded)},
            {"decode_ms", ElapsedMs(downloaded, decoded)},
            {"total_ms", ElapsedMs(started, decoded)}
        };
    } catch (...) {
        if (!jobPath.empty()) {
            // 取消是尽力请求；返回不表示算法已退出。提交丢失回执时绝不盲目重提。
            client.set_max_timeout(1000);
            client.set_read_timeout(1);
            client.set_write_timeout(1);
            try {
                static_cast<void>(Call(client, "POST", jobPath + "/cancel", {}, kMetadataBytes));
            } catch (...) {
            }
        }
        throw;
    }
}

}  // namespace

int main(int argc, char** argv)
{
    try {
        std::cout << Solve(ParseOptions(argc, argv)).dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << Json{{"error", error.what()}}.dump() << '\n';
        return 1;
    }
}
