#ifndef DCP_PLUGIN_ABI_H
#define DCP_PLUGIN_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dcp_plugin_instance dcp_plugin_instance;

/* 借用字节。空值允许 data 为空。非空值在本次同步调用期间有效。 */
typedef struct dcp_plugin_bytes
{
    const char* data;
    uint64_t size;
} dcp_plugin_bytes;

/* 生产者转移唯一所有权。release 可在宿主线程调用，回调期间动态库保持加载。 */
typedef struct dcp_plugin_buffer
{
    dcp_plugin_bytes bytes;
    void* owner;
    void (*release)(void* owner);
} dcp_plugin_buffer;

enum
{
    DCP_PLUGIN_OK = 0,
    DCP_PLUGIN_INVALID_INPUT = 1,
    DCP_PLUGIN_FAILED = 2,
    DCP_PLUGIN_UNAVAILABLE = 3,
    DCP_PLUGIN_STOPPED = 4,
    DCP_PLUGIN_INTERNAL = 5
};
enum
{
    DCP_PLUGIN_JSON = 1,
    DCP_PLUGIN_PROTOBUF = 2,
    DCP_PLUGIN_BINARY = 3,
    DCP_PLUGIN_CBOR = 4
};
enum
{
    DCP_PLUGIN_MESSAGE = 1,
    DCP_PLUGIN_DIAGNOSTICS = 2,
    DCP_PLUGIN_LOG_INFO = 3,
    DCP_PLUGIN_LOG_WARNING = 4,
    DCP_PLUGIN_LOG_ERROR = 5
};

/* 仅在调用期间、同一线程使用。发布描述通过 emit 同步移交，不保存回调。 */
typedef void (*dcp_plugin_emit)(void* user, uint32_t kind, dcp_plugin_bytes text);

typedef struct dcp_plugin_call
{
    uint32_t struct_size;
    uint32_t output_encoding;
    dcp_plugin_bytes operation;
    dcp_plugin_bytes input; /* data[size] 可读且为 NUL，NUL 不计入正文。 */
    uint64_t max_result_bytes;
    uint64_t thread_quota;
    void* user;
    int32_t (*should_stop)(void* user);
    void (*release_input)(void* user);
    dcp_plugin_emit emit;
    void (*set_external_code)(void* user, int32_t code);
    void* input_owner; /* 由同一插件的可选输入接收能力创建，随输入借用一起失效。 */
} dcp_plugin_call;

/* 函数表由宿主零初始化并设置 struct_size；入口只写已提供的字段。 */
typedef struct dcp_plugin_api
{
    uint32_t struct_size;
    int32_t (*create)(dcp_plugin_bytes configuration, dcp_plugin_instance** instance, dcp_plugin_emit emit, void* user);
    int32_t (*describe)(dcp_plugin_instance* instance, dcp_plugin_emit emit, void* user);
    int32_t (*initialize)(dcp_plugin_instance* instance, uint64_t execution_slots, dcp_plugin_emit emit, void* user);
    int32_t (*execute)(dcp_plugin_instance* instance, const dcp_plugin_call* call, dcp_plugin_buffer* output);
    int32_t (*drain)(dcp_plugin_instance* instance, uint64_t remaining_ns);
    void (*destroy)(dcp_plugin_instance* instance);
    /* 可选输入接收能力；全部提供或全部为空。宿主完成长度校验后逐块追加。 */
    void* (*begin_input)(uint64_t length);
    int32_t (*append_input)(void* owner, dcp_plugin_bytes chunk);
    dcp_plugin_bytes (*view_input)(void* owner);
    void (*destroy_input)(void* owner);
    char* (*resize_input)(void* owner, uint64_t length); /* 冷正文直接读入；不能超过预留长度。 */
} dcp_plugin_api;

typedef int32_t (*dcp_plugin_entry_fn)(dcp_plugin_api* api);

#ifdef __cplusplus
}
#endif
#endif
