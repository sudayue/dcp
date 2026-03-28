/**
 * @file BellhopPluginMain.cpp
 * @brief Bellhop 插件进程入口
 */

#include <iostream>

#include <brpc/server.h>
#include <gflags/gflags.h>

#include "BellhopPluginService.h"

DEFINE_string(listen_endpoint, "127.0.0.1:0", "Plugin service listen endpoint");

int main(int argc, char* argv[]) {
    gflags::ParseCommandLineFlags(&argc, &argv, true);

    brpc::Server server;
    dcp::BellhopPluginServiceImpl service;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        std::cerr << "[DCP] failed to add bellhop plugin service" << std::endl;
        return 1;
    }

    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    if (server.Start(FLAGS_listen_endpoint.c_str(), &options) != 0) {
        std::cerr << "[DCP] failed to start bellhop plugin server on "
                  << FLAGS_listen_endpoint << std::endl;
        return 1;
    }

    server.RunUntilAskedToQuit();
    return 0;
}
