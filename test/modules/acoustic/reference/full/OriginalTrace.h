#ifndef DCP_ACOUSTIC_ORIGINAL_TRACE_H
#define DCP_ACOUSTIC_ORIGINAL_TRACE_H

#include <string>

struct AcousticModelParam;
struct ObsDataParam;
namespace Query {
class AcModelQuery;
}

/** 原目录执行适配，只重定位根，保持文件名及来源判断。 */
std::string OriginalDataRoot();
std::string OriginalOutputRoot();
std::string OriginalConfigRoot();
unsigned int OriginalThreadBudget();
void RecordParsed(
    const AcousticModelParam& parameters, int source, int arrayMode, double arrayAngle, const ObsDataParam* observation
);
void RecordQuery(const Query::AcModelQuery& query, double*** values);
void RecordQuery(const Query::AcModelQuery& query, double** values);
void RecordQuery(const Query::AcModelQuery& query, float** values);
void RecordResult(
    const std::string& role, double*** values, const double* minimumValues, const double* distanceKm,
    const int* depthCounts, int directionCount, int rangeCount
);
void RecordProgress(double progress, const std::string& message, const std::string& result);
void RecordPhysicalInput(const std::string& path);

#endif
