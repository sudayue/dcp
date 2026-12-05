#ifndef DCP_PLUGIN_INPUT_H
#define DCP_PLUGIN_INPUT_H

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

#include "Types.h"

namespace dcp::plugin {
class PluginExecutionContext;

/** @brief 输入边界失败，携带可直接转换为执行失败的原因；不依赖具体算法异常。 */
class JsonInputError final : public std::runtime_error
{
public:
    JsonInputError(execution_contract::ExecutionCode code, const std::string& message);
    const execution_contract::ExecutionCode code;
};

/** @brief 一次解析 JSON，拒绝超过 64 层的输入，并周期检查取消和截止。
 * @param input 调用期间借用的完整 JSON 原文，不包括正文自身的容量。
 * @param context 借用执行期限和停止查询，不保存至返回之后。
 * @return 拥有的 JSON 值；不限制根节点类型或业务字段。
 * @throws JsonInputError 语法、深度、取消、期限或内存分配失败。
 */
nlohmann::json ParseJsonInput(std::string_view input, const PluginExecutionContext& context);
/** @brief 用 SDK 的有界快照策略在实例专属目录保存原始正文。失败只告警。 */
class InputSnapshotWriter final
{
public:
    explicit InputSnapshotWriter(const std::filesystem::path& directory);
    ~InputSnapshotWriter();
    InputSnapshotWriter(const InputSnapshotWriter&) = delete;
    InputSnapshotWriter& operator=(const InputSnapshotWriter&) = delete;

    /** @brief 有界复制原始正文，按编码生成扩展名；关闭、无效编码、额度或分配失败时返回 false。
     * 不解析、不重新序列化正文；调用返回后不再借用输入。
     */
    bool TrySubmit(
        const std::string& requestId, const std::string& inputData, execution_contract::PayloadEncoding encoding
    ) noexcept;
    /** @brief 关闭接纳、丢弃未开始项并等待当前 IO；超时保留线程及对象，允许再次等待。 */
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    friend struct InputSnapshotAccess;
    struct Impl;
    explicit InputSnapshotWriter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::plugin

#endif
