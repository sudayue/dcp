/**
 * @file PortUtils.h
 * @brief 测试用端口分配工具
 *
 * 为测试夹具分配空闲回环端口，避免并行测试端口冲突。header-only，无需修改 CMake。
 *
 * @section port_utils_constraint 为何测试需要独立端口探针
 *
 * 生产侧（host/worker）已统一为 `bind :0 + listen_address()` readback 取真实端口——
 * Start 之后读回，无需预先知道端口号。测试夹具则相反：需要把端口号塞进配置
 * （如 `masterOpts.port = port`）后再调 Start()，即 Start 之前就要拿到端口；此时
 * server 尚未起来，没有实例可 readback，故用临时 socket 探测一个空闲端口。
 *
 * 此外 MasterApp 当前不暴露实际监听端口（无 readback/端口 getter），master 测试
 * 无法配 `port=0` 后读回，只能预先选定端口。worker 测试理论上可配 `:0` 走 readback，
 * 但为与 master 夹具一致，统一用本工具。注意：本工具是测试夹具的输入选择，并非
 * 端口绑定的另一套实现——真正绑定仍走生产 MasterApp::Start / WorkerApp::Start。
 *
 * @section port_utils_future 后续改进点
 *
 * 若给 MasterApp 增加端口暴露接口（如 `GetListenPort()` 返回 listen_address().port），
 * 即可让 master/worker 测试夹具都改为 `port=0 → Start → 读回实际端口 → 用真实端口
 * 通信`，与生产完全同路径，并覆盖 worker `:0`→内核分配→readback→注册真实地址 的动态
 * 分支。届时可删除本文件——全仓库再无临时 socket 端口探针。
 */

#ifndef DCP_TEST_COMMON_INTEGRATION_PORT_UTILS_H
#define DCP_TEST_COMMON_INTEGRATION_PORT_UTILS_H

#include <mutex>
#include <unordered_set>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace dcp {
namespace test {

/**
 * @brief 分配一个空闲的回环端口
 *
 * 创建临时 socket 绑定端口 0 取得系统分配的端口号后立即释放。
 * @return 端口号，失败返回 -1
 */
inline int AllocateAvailablePort()
{
    static std::mutex allocatedPortsMutex;
    static std::unordered_set<int> allocatedPorts;
    constexpr int kMaxAllocationAttempts = 128;

    std::lock_guard<std::mutex> lock(allocatedPortsMutex);
    for (int attempt = 0; attempt < kMaxAllocationAttempts; ++attempt) {
        const int socketDescriptor = socket(AF_INET, SOCK_STREAM, 0);
        if (socketDescriptor < 0) {
            return -1;
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;

        if (bind(socketDescriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
            close(socketDescriptor);
            return -1;
        }

        socklen_t addressLength = sizeof(address);
        if (getsockname(socketDescriptor, reinterpret_cast<sockaddr*>(&address), &addressLength) != 0) {
            close(socketDescriptor);
            return -1;
        }

        const int port = ntohs(address.sin_port);
        close(socketDescriptor);
        if (allocatedPorts.insert(port).second) {
            return port;
        }
    }
    return -1;
}

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_COMMON_INTEGRATION_PORT_UTILS_H
