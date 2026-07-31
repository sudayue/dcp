/**
 * @file StructJson.cpp
 * @brief protobuf Struct 与 JSON 文本的转换实现
 */

#include "StructJson.h"

#include <google/protobuf/util/json_util.h>

namespace dcp {

std::string StructToJsonString(const google::protobuf::Struct& structValue)
{
    std::string json;
    const auto status = google::protobuf::util::MessageToJsonString(structValue, &json);
    if (!status.ok()) {
        return "{}";
    }
    return json;
}

bool ParseJsonToStruct(const std::string& json, google::protobuf::Struct* structValue)
{
    if (structValue == nullptr) {
        return false;
    }
    if (json.empty()) {
        return true;
    }
    google::protobuf::Struct parsed;
    const auto status = google::protobuf::util::JsonStringToMessage(json, &parsed);
    if (!status.ok()) {
        return false;
    }
    structValue->Swap(&parsed);
    return true;
}

}  // namespace dcp
