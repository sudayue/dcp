/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file DcpModelApi.h
 * @brief ZIP 模型动态库稳定纯 C ABI v1
 */

#ifndef DCP_PLUGINS_SDK_DCP_MODEL_API_H
#define DCP_PLUGINS_SDK_DCP_MODEL_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
    DCP_MODEL_ABI_VERSION_1 = 1
};

/** @brief 模型动态库向宿主暴露的 v1 函数表 */
typedef struct DcpModelApiV1
{
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t flags;
    int (*execute)(const uint8_t* input, size_t input_size, uint8_t** output, size_t* output_size);
    void (*free_result)(uint8_t* output, size_t output_size);
    int (*health_check)(void);
} DcpModelApiV1;

/** @brief 函数表获取器签名；动态库应导出 DcpGetModelApiV1 */
typedef const DcpModelApiV1* (*DcpGetModelApiV1Function)(void);

#ifdef __cplusplus
}
#endif

#endif  // DCP_PLUGINS_SDK_DCP_MODEL_API_H
