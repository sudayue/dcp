/**
 * @file PluginVerify.h
 * @brief 宿主进程 --verify 离线校验的统一输出合同
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_VERIFY_H
#define DCP_PLUGINS_CORE_PLUGIN_VERIFY_H

#include <string>
#include <vector>

#include "common/Plugin/PluginIdentity.h"

namespace dcp::plugin {

/** @brief 结构化字段差异（diff. 输出行） */
struct VerifyFieldDifference
{
    std::string fieldName;
    std::string actualValue;
    std::string baselineValue;
};

/**
 * @class PluginVerifyOutput
 * @brief --verify 输出合同的单点实现
 *
 * 成功合同（返回 0 由调用方决定）：
 *   <dirField>=<packageDir>
 *   plugin_id=<id>
 *   route_key=<routeKey>
 *
 * 失败合同（packageDir 为空时省略首行，对应宿主缺配置场景）：
 *   <dirField>=<packageDir>
 *   verify=FAILED
 *   error=<message>            （message 非空时）
 *   diff.<field>: actual=<a> baseline=<b>   （逐条）
 *
 * 输出格式由 test/scripts/test_*_host_cli.py 固化，修改需同步测试。
 */
class PluginVerifyOutput
{
public:
    PluginVerifyOutput(const char* dirFieldName, std::string packageDir);

    /** @brief 输出成功合同（plugin_id 与 route_key 由身份派生） */
    void PrintSuccess(const PluginKey& key) const;

    /** @brief 输出失败合同（message 可空，differences 可空） */
    void PrintFailure(const std::string& message, const std::vector<VerifyFieldDifference>& differences) const;

private:
    const char* m_dirFieldName;
    std::string m_packageDir;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_VERIFY_H
