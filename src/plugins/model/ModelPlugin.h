#ifndef DCP_PLUGINS_MODEL_MODEL_PLUGIN_H
#define DCP_PLUGINS_MODEL_MODEL_PLUGIN_H

#include <memory>
#include <optional>
#include <string>

#include "ModelPackage.h"
#include "plugins/framework/api/Plugin.h"
#include "plugins/framework/api/PluginExecutor.h"

namespace dcp::plugin {
class ModelLibrary;

/**
 * @brief 外部 Model 的完整插件实体。
 * @note 发布身份由入口核验；本对象拥有冻结的发布属性、业务执行和实际调用尾部所需动态库。
 *       构造不加载动态库，初始化失败仍保留本代对象，重新启动须构造新对象。
 */
class ModelPlugin final : public Plugin, public PluginExecutor
{
public:
    ModelPlugin(ModelPackage package, PluginRelease release, std::string displayName);
    ~ModelPlugin() override;

    /** @brief 在宿主已拥有本对象后加载包内动态库；失败填写中文原因。 */
    bool InitializeResources(const PluginExecutionConfig& configuration, std::string& error) override;
    /** @brief 校验 JSON、期限和实际 ABI 结果；动态库的所有权覆盖同步外部调用。 */
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;

private:
    std::optional<ModelPackage> m_pendingPackage;
    std::unique_ptr<ModelLibrary> m_library;
};
}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_MODEL_MODEL_PLUGIN_H
