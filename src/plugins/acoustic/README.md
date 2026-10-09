# 完整声学插件

一个dcp.acoustic发布提供calculate（Workflow/Public）和solve_section（Compute/Internal）。
实例的enabled_operations可以启用任一子集；只有calculate需要datasets清单。
求解实例不读取环境文件，客户端只通过HTTP提交完整JSON并下载计算protobuf v1。

calculate借用宿主WorkflowContext，按窗口惰性准备、编码与消费。每方位环境只读一次，
两角色都通过物理检查和编码后才能派发。子调用经过本机平台的内部RPC，等待时归还activity；
没有HTTP子Job、轮询或客户端SDK依赖。结果按原槽位校验，失败不返回部分成功。
每次计算只有一个声学准备对象，创建时冻结数据身份并完成环境/结果容量估算；对象自身在方位读取前后复核，工作流在角色编码后、结果接收和最终汇总/编码边界继续复核。

准备前估计环境、编码/窗口与传输峰值，准备后核对真实capacity及编码长度。
输入默认64MiB、结果峰值默认256MiB、窗口4；完整编码只分配一个最终字节缓冲。
calculate输入16MiB/结果256MiB，solve_section输入64MiB/结果32MiB；宿主与实例覆盖取较小值。

配置示例为config/plugins/acoustic/example.yaml。datasets指定dataset_id、path、layout，
可显式指定value_variable、longitude_variable、latitude_variable、depth_variable、time_variable。
path相对配置文件，其余公共路径相对启动目录。布局只允许DirectSoundSpeed/GEBCO，
请求仅传ID/timeIndex，底质为显式业务值。inspect输出完整发布，verify仅核验静态发布；
describe_config核验实例配置及启用calculate所需数据，不启动监听。

test/plugins/acoustic/system/test_calculation_http.py验证三拓扑Single/ACT/MIX、重复方位、
实际回执、大结果和正常排空；test/plugins/acoustic/unit/AcousticWorkflowTest.cpp覆盖首错、
资源预算和跨方位文件变化。冻结参考由原求解器科学矩阵维护，不重新录制。
