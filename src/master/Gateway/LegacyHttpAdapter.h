/**
 * @file LegacyHttpAdapter.h
 * @brief 旧 plugin_id / id envelope 兼容 HTTP 适配器
 *
 * 收口所有基于 plugin_id 的旧 HTTP/RPC 作业请求解析与 route_key 解析。核心
 * MasterHttpGateway 新路径不持有 plugin_id 知识。外部调用方切到 route_key 后，
 * 本模块随 LegacyRouteResolver 一并删除（2.2）。
 */

#ifndef DCP_MASTER_GATEWAY_LEGACY_HTTP_ADAPTER_H
#define DCP_MASTER_GATEWAY_LEGACY_HTTP_ADAPTER_H

#include <string>

#include <brpc/controller.h>

#include "MasterHttp.pb.h"

namespace dcp {

class LegacyRouteResolver;

/** @brief 旧 HTTP 兼容路由解析错误类型 */
enum class LegacyRouteError
{
    kInvalidArgument,
    kNotFound,
    kConflict,
};

/** @brief 旧 HTTP/RPC 请求解析为 route_key 的结果 */
struct LegacyRouteResolution
{
    bool ok = false;
    std::string routeKey;
    std::string payloadJson;
    LegacyRouteError error = LegacyRouteError::kInvalidArgument;
    std::string errorMessage;
};

/**
 * @brief 旧 plugin_id/id envelope 兼容 HTTP 适配器
 */
class LegacyHttpAdapter
{
public:
    explicit LegacyHttpAdapter(LegacyRouteResolver* legacyResolver);

    /**
     * @brief 解析旧 HTTP/RPC 作业请求为 route_key + payload
     * @param controller brpc 控制器（HTTP 时解析 body/URL wildcard；RPC 时为空）
     * @param request RPC 作业请求（非 HTTP 时取 route_target）
     * @return 解析结果，ok=true 时 routeKey/payloadJson 有效
     */
    LegacyRouteResolution TryResolveLegacy(brpc::Controller* controller, const dcp::v1::JobRequest& request) const;

private:
    LegacyRouteResolver* m_legacyResolver = nullptr;  ///< 借用 MasterApp/StandaloneApp 持有的兼容解析器，不参与所有权
};

}  // namespace dcp

#endif  // DCP_MASTER_GATEWAY_LEGACY_HTTP_ADAPTER_H
