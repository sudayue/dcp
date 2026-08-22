/**
 * @file PluginVerify.cpp
 * @brief 宿主进程 --verify 离线校验的统一输出合同实现
 */

#include "PluginVerify.h"

#include <cstdio>
#include <utility>

namespace dcp::plugin {

PluginVerifyOutput::PluginVerifyOutput(const char* dirFieldName, std::string packageDir)
    : m_dirFieldName(dirFieldName), m_packageDir(std::move(packageDir))
{
}

void PluginVerifyOutput::PrintSuccess(const PluginKey& key) const
{
    if (!m_packageDir.empty()) {
        fprintf(stdout, "%s=%s\n", m_dirFieldName, m_packageDir.c_str());
    }
    fprintf(stdout, "plugin_id=%lld\n", static_cast<long long>(key.id));
    fprintf(stdout, "route_key=%s\n", MakeRouteKey(key).c_str());
    fflush(stdout);
}

void PluginVerifyOutput::PrintFailure(const std::string& message,
                                      const std::vector<VerifyFieldDifference>& differences) const
{
    if (!m_packageDir.empty()) {
        fprintf(stdout, "%s=%s\n", m_dirFieldName, m_packageDir.c_str());
    }
    fprintf(stdout, "verify=FAILED\n");
    if (!message.empty()) {
        fprintf(stdout, "error=%s\n", message.c_str());
    }
    for (const auto& difference : differences) {
        fprintf(stdout, "diff.%s: actual=%s baseline=%s\n", difference.fieldName.c_str(),
                difference.actualValue.c_str(), difference.baselineValue.c_str());
    }
    fflush(stdout);
}

}  // namespace dcp::plugin
