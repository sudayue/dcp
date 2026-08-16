/**
 * @file MasterHttpProtocolAdapter.cpp
 * @brief Master 北向 HTTP 合同的 protobuf 适配层实现
 */

#include "MasterHttpProtocolAdapter.h"

namespace dcp {

dcp::common::v2::Plugin::Type ToProtoPluginType(PluginType type) noexcept
{
    switch (type) {
        case PluginType::kModel:
            return dcp::common::v2::Plugin::MODEL;
        case PluginType::kHost:
            return dcp::common::v2::Plugin::HOST;
    }
    return dcp::common::v2::Plugin::UNSPECIFIED;
}

}  // namespace dcp
