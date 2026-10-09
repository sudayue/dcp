dcp_add_script_test(NAME dcp_tools_plugin_probe_test
    COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_plugin_probe.py
        --probe $<TARGET_FILE:dcp_plugin_probe>
    MODULE tools LAYER integration BUILD_TARGETS dcp_plugin_probe TIMEOUT 15)
