# plugins — 公共插件框架

本目录只维护 framework：作者接口、执行、登记会话和进程装配，不包含具体算法。
具体实现由独立 Git 仓库提供，通过根目录 plugins/acoustic、plugins/model 可选 submodule 集成。
SDK 维护入口位于 sdk/，通过 CMake 的 plugin_sdk 安装组件提供，直接导出现有公共入口和必要支持目标。
开发、独立构建与新插件接入见 [插件开发](../../docs/plugin-development.md)。
