/** @brief 宿主的登记/完整直接交付来源替身；正式拓扑由 PlatformApp 集成测试覆盖。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_AUTHORIZATION_TEST_NODE_H
#define DCP_TEST_SUPPORT_PLUGIN_AUTHORIZATION_TEST_NODE_H

#include <filesystem>
#include <memory>
#include <string>

#include "DirectDeliveryNode.h"
#include "contracts/ExecutionCall.h"

namespace dcp::test {
inline const std::string kAuthorizationNodeId = "11111111-1111-4111-8111-111111111111";

class PluginAuthorizationTestNode final
{
public:
    PluginAuthorizationTestNode()
        : m_directory(std::filesystem::temp_directory_path() / ("dcp-host-source-" + GenerateUuidV4()))
        , m_files(CreateFiles(m_directory))
        , m_streams(std::make_shared<TaskStream>(TaskStreamOptions{m_files}))
        , m_node(m_streams, kAuthorizationNodeId)
    {
    }
    ~PluginAuthorizationTestNode()
    {
        m_node.Close();
        m_streams->Close();
        RequireTestDrain(m_streams->WaitDrained(std::chrono::seconds(3)), "授权测试节点独占流");
        RequireTestDrain(m_node.WaitDrained(std::chrono::milliseconds(0)), "授权测试节点回调捕获");
        std::filesystem::remove_all(m_directory);
    }
    std::string Endpoint() const { return m_node.Endpoint(); }
    /** @brief 拥有原始输入，返回的是已完整接收的唯一结果未来值；每次调用只发布一次。 */
    std::future<TaskOutcome> Publish(execution_contract::ExecutionAssignment metadata, std::string bytes)
    {
        m_node.result = std::make_shared<std::promise<TaskOutcome>>();
        auto result = m_node.result->get_future();
        m_node.Publish(std::move(metadata), std::move(bytes));
        return result;
    }
    /** @brief 结果确认通道仅保留元数据；等待它结束后才能复用单项测试来源。 */
    bool WaitReported(int previousReports)
    {
        return m_node.Wait([&] { return m_node.reports.load() > previousReports; });
    }
    int ReportCount() const { return m_node.reports.load(); }

private:
    static std::shared_ptr<storage::FileStore> CreateFiles(const std::filesystem::path& directory)
    {
        storage::FileStoreOptions options;
        options.directory = directory;
        options.minFreeSize = 0;
        return std::make_shared<storage::FileStore>(options);
    }
    std::filesystem::path m_directory;
    std::shared_ptr<storage::FileStore> m_files;
    std::shared_ptr<TaskStream> m_streams;
    DirectDeliveryNode m_node;
};
}  // namespace dcp::test
#endif
