#ifndef DCP_MODULES_ACOUSTIC_CODEC_SECTION_WIRE_FIELDS_H
#define DCP_MODULES_ACOUSTIC_CODEC_SECTION_WIRE_FIELDS_H

#include <vector>

#include "acoustic/Contract/Provenance.h"
#include "acoustic/Contract/SolverParameters.h"
#include "acoustic_section_v1.pb.h"

namespace dcp::acoustic::wire_fields {
/** @brief 两种声学协议共用的字段转换；非法业务值抛出invalid_argument，仅在codec边界捕获。 */
void EncodeSolver(const SolverParameters& value, v1::SolverParameters* output);
SolverParameters DecodeSolver(const v1::SolverParameters& value);
void EncodeProvenance(
    const std::vector<DataSourceRecord>& value, google::protobuf::RepeatedPtrField<v1::DataSourceRecord>* output
);
std::vector<DataSourceRecord> DecodeProvenance(const google::protobuf::RepeatedPtrField<v1::DataSourceRecord>& value);
}  // namespace dcp::acoustic::wire_fields
#endif
