#include <array>
#include <exception>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "AcousticHttpBridge.h"
#include "DcpFastAcoustic.h"

int main(int argc, char** argv)
{
    if (argc != 3) {
        return 2;
    }
    const std::string mode = argv[2];
    if (mode == "bridge-timeout" || mode == "bridge-large") {
        std::ifstream file(argv[1]);
        acoustic_http_bridge::HttpRequestOptions options;
        options.url = "http://127.0.0.1:8710/api/dcp/v4/plugins/dcp.acoustic/calculate";
        options.maxResponseBytes = 32 * 1024 * 1024;
        options.requestTimeoutMs = mode == "bridge-timeout" ? 50 : 2000;
        const auto started = std::chrono::steady_clock::now();
        const auto response = acoustic_http_bridge::post_json(options, nlohmann::json::parse(file).dump());
        if (mode == "bridge-large") {
            return response.transportOk && response.body.size() == 8 * 1024 * 1024 + 1 ? 0 : 1;
        }
        return !response.transportOk && std::chrono::steady_clock::now() - started < std::chrono::seconds(1) ? 0 : 1;
    }
    const bool failureExpected = std::string(argv[2]) == "failure";
    const auto call = [&] {
        std::array<double, 8> field;
        field.fill(-999);
        int depths = -7;
        int ranges = -8;
        try {
            const auto code = DcpFastAcoustic(argv[1], field.data(), depths, ranges, "", "", 0);
            if (failureExpected || code != 0 || depths != 2 || ranges != 3 || field[6] != -999 || field[7] != -999) {
                return false;
            }
            for (std::size_t index = 0; index < 6; ++index) {
                if (field[index] != 10.0 + index) {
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
    if (std::string(argv[2]) == "parallel") {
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
