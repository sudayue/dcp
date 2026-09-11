#include "BlockingPlugin.h"

#include <condition_variable>
#include <fstream>
#include <mutex>

#include <nlohmann/json.hpp>

namespace {
/** @brief 写入进入标记后永久阻塞，由宿主进程退出回收 */
void Hang(const std::string& input)
{
    const auto payload = nlohmann::json::parse(input);
    std::ofstream(payload.at("marker").get<std::string>()) << "算法已进入";
    std::mutex mutex;
    std::condition_variable condition;
    std::unique_lock<std::mutex> lock(mutex);
    condition.wait(lock, [] { return false; });
}
}  // namespace

int dcp::BlockingPlugin::Execute(const ExecutionContext& context, ExecutionResult*)
{
    Hang(context.payloadJson);
    return 0;
}

extern "C" int SolveBlocking(const std::string& input, std::string&)
{
    Hang(input);
    return 0;
}

DCP_EXPORT_PLUGIN(BlockingPlugin)
