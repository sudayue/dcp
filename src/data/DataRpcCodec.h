/** @brief 数据 v7 失败适配，不进入数据存储目标。 */
#ifndef DCP_DATA_DATA_RPC_CODEC_H
#define DCP_DATA_DATA_RPC_CODEC_H
#include "DataFailure.h"
#include "data_v7.pb.h"
namespace dcp::data {
void WriteFailure(const DataFailure& failure, v7::DataError* error);
DataFailure ReadFailure(const v7::DataError& error);
}  // namespace dcp::data
#endif
