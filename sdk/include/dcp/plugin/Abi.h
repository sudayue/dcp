#ifndef DCP_PLUGIN_ABI_H
#define DCP_PLUGIN_ABI_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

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
    DCP_PLUGIN_LOG_ERROR = 5,
    DCP_PLUGIN_DESCRIPTION = 6
};

/* 仅在调用期间、同一线程使用。发布描述通过 emit 同步移交，不保存回调。 */
typedef void (*dcp_plugin_emit)(void* user, uint32_t kind, dcp_plugin_bytes text);

enum
{
    DCP_PLUGIN_CHILD_SUCCEEDED = 0,
    DCP_PLUGIN_CHILD_INVALID_ARGUMENT = 1,
    DCP_PLUGIN_CHILD_NOT_FOUND = 2,
    DCP_PLUGIN_CHILD_UNAVAILABLE = 3,
    DCP_PLUGIN_CHILD_FAILED = 4,
    DCP_PLUGIN_CHILD_TIMEOUT = 5,
    DCP_PLUGIN_CHILD_TRANSPORT_FAILURE = 6,
    DCP_PLUGIN_CHILD_INSTANCE_MISMATCH = 7,
    DCP_PLUGIN_CHILD_INTERNAL = 8,
    DCP_PLUGIN_CHILD_CANCELLED = 9,
    DCP_PLUGIN_CHILD_STOPPING = 10,
    DCP_PLUGIN_CHILD_NOT_DISPATCHED = 11
};
enum
{
    DCP_PLUGIN_COLLECT_ALL = 0,
    DCP_PLUGIN_STOP_PENDING = 1,
    DCP_PLUGIN_CHILD_NOT_STARTED = 1,
    DCP_PLUGIN_CHILD_MAY_CONTINUE = 2,
    DCP_PLUGIN_CHILD_HAS_EXTERNAL_CODE = 4
};

typedef struct dcp_plugin_child_result
{
    uint32_t code;
    uint32_t flags;
    uint32_t encoding; /* 成功时为 DCP_PLUGIN_JSON 等编码值。 */
    int32_t external_code;
    dcp_plugin_bytes output;
    dcp_plugin_bytes message;
    dcp_plugin_bytes diagnostics;
    dcp_plugin_bytes plugin_id;
    dcp_plugin_bytes version;
    dcp_plugin_bytes operation;
    dcp_plugin_bytes instance_id;
} dcp_plugin_child_result;

typedef struct dcp_plugin_children
{
    dcp_plugin_bytes plugin_id;
    dcp_plugin_bytes operation;
    uint64_t count;
    uint32_t window;
    uint32_t on_failure;
    void* user;
    /* 输入必须保持到下一次 workflow 回调或 invoke 返回。 */
    int32_t (*prepare)(void* user, uint64_t index, dcp_plugin_bytes* input);
    /* 结果借用到本回调返回。未派发项也经 consume 送达。 */
    int32_t (*consume)(void* user, uint64_t index, const dcp_plugin_child_result* result);
} dcp_plugin_children;

typedef struct dcp_plugin_progress
{
    dcp_plugin_bytes stage;
    uint64_t completed;
    uint64_t total;
} dcp_plugin_progress;

typedef struct dcp_plugin_workflow
{
    dcp_plugin_bytes request_id;
    dcp_plugin_bytes task_id;
    dcp_plugin_bytes root_task_id;
    /* 同步借用父执行栈。等待期间宿主让出活动槽，并继承父期限与取消。 */
    int32_t (*invoke)(void* call_user, const dcp_plugin_children* children);
    int32_t (*progress)(void* call_user, const dcp_plugin_progress* progress);
} dcp_plugin_workflow;

typedef struct dcp_plugin_call
{
    uint32_t struct_size;
    uint32_t output_encoding;
    dcp_plugin_bytes operation;
    dcp_plugin_bytes input; /* 只借用 size 字节，直到 release_input 或 execute 返回。 */
    uint64_t max_result_bytes;
    uint64_t thread_quota;
    void* user;
    int32_t (*should_stop)(void* user);
    void (*release_input)(void* user);
    dcp_plugin_emit emit;
    void (*set_external_code)(void* user, int32_t code);
    void* input_owner; /* 由同一插件的可选输入接收能力创建，随输入借用一起失效。 */
    const dcp_plugin_workflow* workflow; /* 须先检查 struct_size。仅借用到 execute 返回。 */
} dcp_plugin_call;

/* 调用结构只读取 struct_size 完整覆盖的字段。 */
#define DCP_PLUGIN_FIELD_END(type, field) (offsetof(type, field) + sizeof(((type*)0)->field))
enum
{
    DCP_PLUGIN_CALL_V1_SIZE = DCP_PLUGIN_FIELD_END(dcp_plugin_call, set_external_code),
    DCP_PLUGIN_INPUT_STREAM = 1, /* data 覆盖预留长度，或用 append 交付追加后的完整视图。 */
    DCP_PLUGIN_INPUT_RESTORE = 2 /* 从冷存储恢复，data 可写且覆盖预留长度。 */
};

typedef struct dcp_plugin_input
{
    void* owner;
    char* data;
    int32_t (*append)(void* owner, dcp_plugin_bytes chunk, dcp_plugin_bytes* input);
} dcp_plugin_input;

/* 宿主零初始化并传入表容量。插件回报实现大小，只写调用方提供的空间。
 * 回调同步执行且不得跨 C ABI 抛出异常。destroy 由宿主在排空输入、执行及结果后调用，
 * 调用期间动态库保持加载。release 与 close_input 可能在传输线程调用。 */
typedef struct dcp_plugin_api
{
    uint32_t struct_size;
    int32_t (*create)(dcp_plugin_bytes configuration, dcp_plugin_instance** instance, dcp_plugin_emit emit, void* user);
    int32_t (*describe)(dcp_plugin_instance* instance, dcp_plugin_emit emit, void* user);
    int32_t (*initialize)(dcp_plugin_instance* instance, uint64_t execution_slots, dcp_plugin_emit emit, void* user);
    int32_t (*execute)(dcp_plugin_instance* instance, const dcp_plugin_call* call, dcp_plugin_buffer* output);
    int32_t (*drain)(dcp_plugin_instance* instance, uint64_t remaining_ns);
    void (*destroy)(dcp_plugin_instance* instance);
    int32_t (*open_input)(uint64_t length, uint32_t mode, dcp_plugin_input* input);
    void (*close_input)(void* owner);
} dcp_plugin_api;

enum
{
    DCP_PLUGIN_API_V1_SIZE = DCP_PLUGIN_FIELD_END(dcp_plugin_api, destroy)
};

/* provided 的 struct_size 是本次实现可读的完整长度。 */
static inline int32_t dcp_plugin_publish_api(dcp_plugin_api* caller, const dcp_plugin_api* provided)
{
    if (!caller || !provided || caller->struct_size < DCP_PLUGIN_API_V1_SIZE ||
        provided->struct_size < DCP_PLUGIN_API_V1_SIZE) {
        return DCP_PLUGIN_INVALID_INPUT;
    }
    const uint32_t capacity = caller->struct_size;
    memcpy(caller, provided, capacity < provided->struct_size ? capacity : provided->struct_size);
    return DCP_PLUGIN_OK;
}

typedef int32_t (*dcp_plugin_entry_fn)(dcp_plugin_api* api);

#ifdef __cplusplus
}
#endif
#endif
