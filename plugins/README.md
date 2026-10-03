# plugins — 安装后插件布局说明

具体插件源码位于 src/plugins；仓库根的 plugins 不再保存旧 IPlugin/Host 示例。
安装根中的 plugins 是运行产物布局：

~~~text
plugins/acoustic_tl/bin/dcp_acoustic_tl + lib/
plugins/model/bin/dcp_model + lib/
~~~

外部原 Model 包导入 models/<目录名>，不混入框架程序和运行依赖。
实例配置位于 conf/plugins/<组件>/<实例名>.yaml。
源码、运行产物和模型包归属见 [reference.md](../docs/reference.md)。
