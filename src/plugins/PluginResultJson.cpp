/**
 * @file PluginResultJson.cpp
 * @brief 插件 JSON object 结果与 protobuf Struct 的转换实现
 */

#include "PluginResultJson.h"

#include <google/protobuf/util/json_util.h>

namespace dcp {

bool ParsePluginResultJson(const std::string& resultJson, google::protobuf::Struct* result)
{
    if (result == nullptr || resultJson.empty()) {
        return false;
    }

    google::protobuf::Struct parsedResult;
    const auto parseStatus = google::protobuf::util::JsonStringToMessage(resultJson, &parsedResult);
    if (!parseStatus.ok()) {
        return false;
    }

    result->Swap(&parsedResult);
    return true;
}

}  // namespace dcp
