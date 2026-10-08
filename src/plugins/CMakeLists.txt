# 具体插件程序；通用运行框架由 platform/plugin 提供。
link_libraries(dcp::warnings)
add_subdirectory(External/Model)
add_subdirectory(Builtin/acoustic_tl)
add_subdirectory(Builtin/acoustic)
