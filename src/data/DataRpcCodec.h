/** @brief 数据 v6 失败适配，不进入数据存储目标。 */
#ifndef DCP_DATA_DATA_RPC_CODEC_H
#define DCP_DATA_DATA_RPC_CODEC_H
#include "BlobStore.h"
#include "DataFailure.h"
#include "data_v6.pb.h"
namespace dcp::data {
void WriteFailure(const DataFailure& failure, v6::DataError* error);
DataFailure ReadFailure(const v6::DataError& error);
DataFailure StorageFailure(const BlobFailure& failure);
}  // namespace dcp::data
#endif
