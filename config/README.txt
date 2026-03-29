DCP release package: ${PACKAGE_NAME}

Contents:
- master/: dcp_master and runtime libraries
- worker/: dcp_worker, plugin package, runtime libraries
- config/: default gflags config
- scripts/deploy/: local install/start/stop/status scripts

Quick start after deploy:
  ./scripts/deploy/start_cluster.sh