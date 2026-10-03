/** @brief 插件消费者测试使用的 JSON 请求构造，不参与生产装配。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_REQUEST_H
#define DCP_TEST_SUPPORT_PLUGIN_REQUEST_H

#include <string>
#include <utility>

#include "common/Execution/ExecutionContract.h"

namespace dcp::test {

inline execution_contract::ExecutionRequest MakePluginRequest(std::string data)
{
    return {
        "test-request", "model.invoke", {"model.json", 1, execution_contract::PayloadEncoding::kJson, std::move(data)}
    };
}

}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_PLUGIN_REQUEST_H
