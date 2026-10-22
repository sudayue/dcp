#include "StartupIdentity.h"

#include <cerrno>
#include <cstdlib>
#include <stdexcept>
#include <system_error>

#include "infra/identity/Uuid.h"

namespace dcp::process {
std::optional<std::string> TakeInitialInstanceId()
{
    const char* value = std::getenv("DCP_INSTANCE_ID");
    if (value == nullptr) {
        return std::nullopt;
    }
    std::string identity(value);
    if (unsetenv("DCP_INSTANCE_ID") != 0) {
        throw std::system_error(errno, std::generic_category(), "移除启动实例身份失败");
    }
    if (!IsValidUuid(identity)) {
        throw std::invalid_argument("DCP_INSTANCE_ID 必须是规范化小写 UUID v4");
    }
    return identity;
}
}  // namespace dcp::process
