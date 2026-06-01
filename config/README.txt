安装:
  ./scripts/install.sh --package <package>.tar.gz --prefix /opt/dcp

启动:
  /opt/dcp/bin/start.sh       # 本机 Master + Worker（默认）
  /opt/dcp/bin/start.sh m     # 仅 Master
  /opt/dcp/bin/start.sh w     # 仅 Worker
  /opt/dcp/bin/start.sh s     # Standalone

停止:
  /opt/dcp/bin/stop.sh

卸载:
  ./scripts/uninstall.sh --prefix /opt/dcp
