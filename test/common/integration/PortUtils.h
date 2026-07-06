/**
 * @file PortUtils.h
 * @brief 测试用端口分配工具
 *
 * 为测试夹具分配空闲回环端口，避免并行测试端口冲突。header-only，无需修改 CMake。
 */

#ifndef DCP_TEST_COMMON_INTEGRATION_PORT_UTILS_H
#define DCP_TEST_COMMON_INTEGRATION_PORT_UTILS_H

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
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    socklen_t len = sizeof(addr);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        close(fd);
        return -1;
    }

    const int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_COMMON_INTEGRATION_PORT_UTILS_H
