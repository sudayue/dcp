#ifndef DCP_PLUGIN_FRAMEWORK_EXECUTION_ABI_PLUGIN_H
#define DCP_PLUGIN_FRAMEWORK_EXECUTION_ABI_PLUGIN_H

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json_fwd.hpp>

#include "HostedExecution.h"

namespace dcp::plugin {
class InputSnapshotWriter;
struct AbiPluginInstance;

/** @brief 具体 ABI 代次，拥有实例，并将动态库生命周期延伸至最后一个外部缓冲。 */
class AbiPlugin final : public PluginPublication
{
public:
    AbiPlugin(
        std::shared_ptr<AbiPluginInstance> instance, const nlohmann::json& description,
        std::filesystem::path snapshot = {}
    );
    AbiPlugin(
        std::shared_ptr<AbiPluginInstance> instance, PluginPublication publication, std::filesystem::path snapshot = {}
    );
    ~AbiPlugin();

    bool InitializeResources(const PluginExecutionConfig& config, std::string& error);
    bool DrainResourcesUntil(std::chrono::steady_clock::time_point deadline);
    bool HasNativeInput() const noexcept;
    payload::PayloadReceiver BeginNativeInput(std::size_t length) const;
    std::optional<storage::FileFailure> RestoreNativeInput(payload::Payload& payload) const;
    RuntimeOutcome Execute(HostedCall& call);

private:
    struct Input;
    std::unique_ptr<Input> OpenInput(std::size_t length, uint32_t mode) const;

    std::shared_ptr<AbiPluginInstance> m_instance;
    std::filesystem::path m_snapshotPath;
    std::unique_ptr<InputSnapshotWriter> m_snapshot;
};
}  // namespace dcp::plugin

#endif
