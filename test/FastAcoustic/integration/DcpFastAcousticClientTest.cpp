#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "AcousticHttpBridge.h"
#include "DcpFastAcoustic.h"

namespace {
std::string testEndpoint;
}

// 隔离测试编译的消费者仅替换桥调用符号；实际HTTP解析和网络期限仍由原桥执行。
namespace acoustic_http_bridge {
HttpResponse PostJsonAtTestEndpoint(const HttpRequestOptions& options, const std::string& body)
{
    auto request = options;
    request.url = testEndpoint;
    return post_json(request, body);
}
}  // namespace acoustic_http_bridge

int main(int argc, char** argv)
{
    if (argc != 4) {
        return 2;
    }
    const std::string mode = argv[2];
    testEndpoint = argv[3];
    if (mode == "capacity") {
        constexpr std::size_t kCells = 4000001;
        std::vector<double> field(kCells + 1, -999);
        int depths = -7;
        int ranges = -8;
        try {
            const auto code = DcpFastAcoustic(argv[1], field.data(), depths, ranges, 0);
            if (code != 0 || depths != 1 || ranges != static_cast<int>(kCells) || field.back() != -999) {
                return 1;
            }
            for (std::size_t index = 0; index < kCells; ++index) {
                if (field[index] != 42.5) {
                    return 1;
                }
            }
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (mode == "bridge-timeout" || mode == "bridge-large") {
        std::ifstream file(argv[1]);
        acoustic_http_bridge::HttpRequestOptions options;
        options.url = testEndpoint;
        options.maxResponseBytes = 32 * 1024 * 1024;
        options.requestTimeoutMs = mode == "bridge-timeout" ? 50 : 2000;
        const auto started = std::chrono::steady_clock::now();
        const auto response = acoustic_http_bridge::post_json(options, nlohmann::json::parse(file).dump());
        if (mode == "bridge-large") {
            return response.transportOk && response.body.size() == 8 * 1024 * 1024 + 1 ? 0 : 1;
        }
        return !response.transportOk && std::chrono::steady_clock::now() - started < std::chrono::seconds(1) ? 0 : 1;
    }
    std::array<double, 6> expected{10, 11, 12, 13, 14, 15};
    if (mode == "binary64") {
        expected = {
            -0.0,
            -42.5,
            std::numeric_limits<double>::max(),
            std::numeric_limits<double>::min(),
            std::numeric_limits<double>::denorm_min(),
            1.0 / 3.0
        };
    }
    const bool failureExpected = mode == "failure";
    const bool smallerShape = mode == "actual-shape";
    const auto expectedCount = smallerShape ? std::size_t{3} : expected.size();
    const auto call = [&] {
        std::array<double, 8> field;
        field.fill(-999);
        int depths = -7;
        int ranges = -8;
        try {
            const auto code = DcpFastAcoustic(argv[1], field.data(), depths, ranges, 0);
            if (failureExpected || code != 0 || depths != (smallerShape ? 1 : 2) || ranges != 3) {
                return false;
            }
            if (std::memcmp(field.data(), expected.data(), expectedCount * sizeof(double)) != 0) {
                return false;
            }
            for (auto index = expectedCount; index < field.size(); ++index) {
                if (field[index] != -999) {
                    return false;
                }
            }
            return true;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            if (!failureExpected || depths != -7 || ranges != -8) {
                return false;
            }
            for (const auto value : field) {
                if (value != -999) {
                    return false;
                }
            }
            return true;
        }
    };
    if (mode == "parallel") {
        std::array<int, 8> results{};
        std::vector<std::thread> threads;
        for (std::size_t index = 0; index < results.size(); ++index) {
            threads.emplace_back([&, index] { results[index] = call(); });
        }
        for (auto& thread : threads) {
            thread.join();
        }
        for (const auto result : results) {
            if (!result) {
                return 1;
            }
        }
        return 0;
    }
    return call() ? 0 : 1;
}
