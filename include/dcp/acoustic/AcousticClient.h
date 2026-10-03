#ifndef DCP_ACOUSTIC_ACOUSTIC_CLIENT_H
#define DCP_ACOUSTIC_ACOUSTIC_CLIENT_H

#include <functional>
#include <memory>
#include <variant>

#include "CalculationError.h"
#include "ClientOptions.h"
#include "Export.h"
#include "Progress.h"
#include "TlRequest.h"
#include "TlResult.h"

namespace dcp::acoustic {
using CalculateOutcome = std::variant<TlResult, CalculationError>;
using ProgressCallback = std::function<void(const Progress&)>;

/** @brief 调用方进程中的 C++ 库对象；所有 TL 求解通过 DCP 插件完成。 */
class DCP_ACOUSTIC_API AcousticClient final
{
public:
    explicit AcousticClient(ClientOptions options);
    ~AcousticClient();
    AcousticClient(const AcousticClient&) = delete;
    AcousticClient& operator=(const AcousticClient&) = delete;
    /** @brief 阻塞直到全部完成或失败收敛结束。
     * @param request 返回前必须保持有效且不被并发修改。
     * @param progress 可空；在调用线程串行执行，返回后不再调用；异常转换为 CallbackFailed。
     * @return 全部完成为自有 TlResult，否则为 CalculationError。分配失败等系统异常正常传播。
     * @note 同对象并发或回调重入返回 Busy；活动调用期间不得销毁本对象。
     * 总期限结束后，已接纳的服务端算法仍可能继续执行；SDK 不隐式重试或强制取消。
     */
    CalculateOutcome Calculate(const TlRequest& request, ProgressCallback progress = {});

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_CLIENT_H
