/**
 * @file BellhopPluginMain.cpp
 * @brief Bellhop 插件进程入口
 *
 * 由 PluginProcessLauncher 以固定参数拉起：
 * --listen_endpoint=localhost:0 --startup_notify_fd=<管道写端> --manifest_path=<包根>
 *
 * RunPluginMain 封装标准启动流程：加载 manifest → 构造服务 → 注册 brpc →
 * 动态端口绑定 → 通知父进程 → 阻塞服务。
 */

#include "BellhopPluginService.h"
#include "plugin/PluginMainHelper.h"

int main(int argc, char* argv[]) {
    return dcp::RunPluginMain<dcp::BellhopPluginServiceImpl>(argc, argv);
}
