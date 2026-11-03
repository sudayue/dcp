#include "RuntimeCompatibility.h"

#include <nlohmann/json.hpp>

#include "RuntimeBuildInfo.h"

namespace dcp {
nlohmann::json DescribeRuntimeCompatibility()
{
    return {
        {"dcp_version", runtime_build::kDcpVersion},
        {"rpc_version", runtime_build::kRpcVersion},
        {"system", runtime_build::kSystem},
        {"arch", runtime_build::kArch}
    };
}
}  // namespace dcp
