"""DCP 与安装 SDK 消费者共用的第三方版本、链接选项及 C++ ABI。"""

REQUIRES = (
    "brpc/1.18.0",
    "protobuf/6.33.5",
    "gflags/2.2.2",
    "openssl/3.0.14",  # 3.0.x ABI 兼容，soname libssl.so.3 不变。
    "leveldb/1.23",
    "yaml-cpp/0.8.0",
    "zlib/1.3.2",
    "nlohmann_json/3.12.0",
    "spdlog/1.14.0",
    "sqlite3/3.45.0",
    "stduuid/1.2.3",
)

DEFAULT_OPTIONS = {
    "*/*:shared": True,
    "abseil/*:shared": False,
    "abseil/*:fPIC": True,  # 静态对象也会链接进 protobuf/brpc 共享库。
    "gflags/*:nothreads": False,
    "leveldb/*:with_crc32c": False,
    "leveldb/*:with_snappy": False,
}

OVERRIDES = ("abseil/20260107.1",)
TEST_REQUIRES = ("gtest/1.14.0",)
LIBCXX = "libstdc++11"
