# 仅用于隔离验收：容器自己的 systemd 为 PID 1，不共享宿主服务目录或 cgroup 命名空间。
ARG BASE_IMAGE=ubuntu:26.04
FROM ${BASE_IMAGE}
ENV container=docker
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
       systemd systemd-sysv dbus python3 libstdc++6 ca-certificates \
    && apt-get clean \
    && rm -rf /var/lib/apt/lists/*
STOPSIGNAL SIGRTMIN+3
CMD ["/sbin/init"]
