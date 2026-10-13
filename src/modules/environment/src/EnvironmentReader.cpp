
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <string>
#include <utility>

#include <netcdf.h>
#include <sys/stat.h>

#include "environment/Environment.h"
#include "sampling/NativeSectionSampling.h"

namespace dcp::environment {
namespace {
std::mutex& NetcdfMutex()
{
    static std::mutex mutex;
    return mutex;
}
constexpr std::size_t kMaxAxisSize = 131072;
constexpr std::size_t kMaxAttributeSize = 2048;

class ReadError final : public std::runtime_error
{
public:
    ReadError(EnvironmentReadCode code, std::string message)
        : std::runtime_error(std::move(message))
        , m_code(code)
    {
    }
    EnvironmentReadCode Code() const noexcept { return m_code; }

private:
    EnvironmentReadCode m_code;
};

void Check(int status, const std::string& action, EnvironmentReadCode code = EnvironmentReadCode::kInvalidDataset)
{
    if (status != NC_NOERR) {
        throw ReadError(code, action + ": " + nc_strerror(status));
    }
}

class NcFile
{
public:
    explicit NcFile(const std::string& path)
    {
        const std::lock_guard<std::mutex> guard(NetcdfMutex());
        Check(nc_open(path.c_str(), NC_NOWRITE, &m_id), "无法打开所选环境文件", EnvironmentReadCode::kIoError);
    }
    ~NcFile()
    {
        const std::lock_guard<std::mutex> guard(NetcdfMutex());
        nc_close(m_id);
    }
    NcFile(const NcFile&) = delete;
    NcFile& operator=(const NcFile&) = delete;
    int Id() const noexcept { return m_id; }

private:
    int m_id = -1;
};

std::string Fingerprint(const std::string& path)
{
    struct stat info
    {
    };
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        throw ReadError(EnvironmentReadCode::kIoError, "环境数据必须是可读的普通文件");
    }
    return std::to_string(info.st_dev) + ":" + std::to_string(info.st_ino) + ":" + std::to_string(info.st_size) + ":" +
           std::to_string(info.st_mtim.tv_sec) + ":" + std::to_string(info.st_mtim.tv_nsec) + ":" +
           std::to_string(info.st_ctim.tv_sec) + ":" + std::to_string(info.st_ctim.tv_nsec);
}

std::vector<double> NumericAttribute(int file, int variable, const char* name)
{
    std::size_t size = 0;
    const int status = nc_inq_attlen(file, variable, name, &size);
    if (status == NC_ENOTATT) {
        return {};
    }
    Check(status, "读取数值属性长度失败");
    if (size == 0 || size > 8) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "数值属性维度无效");
    }
    std::vector<double> values(size);
    Check(nc_get_att_double(file, variable, name, values.data()), "读取数值属性失败");
    return values;
}

std::string TextAttribute(int file, int variable, const char* name)
{
    std::size_t size = 0;
    nc_type type = NC_NAT;
    const int status = nc_inq_att(file, variable, name, &type, &size);
    if (status == NC_ENOTATT) {
        return {};
    }
    Check(status, "读取文本属性长度失败");
    if (type != NC_CHAR || size > kMaxAttributeSize) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "文本属性类型或长度不受支持");
    }
    std::string result(size, '\0');
    if (size > 0) {
        Check(nc_get_att_text(file, variable, name, result.data()), "读取文本属性失败");
    }
    return result;
}

struct Axis
{
    int dimension = -1;
    std::vector<double> values;
};

Axis ReadAxis(int file, const std::string& name, std::size_t minimumSize)
{
    int variable = -1;
    Check(nc_inq_varid(file, name.c_str(), &variable), "缺少所选坐标变量 " + name);
    int count = 0;
    Check(nc_inq_varndims(file, variable, &count), "读取坐标维度失败");
    if (count != 1) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "坐标变量必须为一维");
    }
    Axis result;
    Check(nc_inq_vardimid(file, variable, &result.dimension), "读取坐标维度编号失败");
    std::size_t size = 0;
    Check(nc_inq_dimlen(file, result.dimension, &size), "读取坐标维度长度失败");
    if (size < minimumSize || size > kMaxAxisSize) {
        throw ReadError(EnvironmentReadCode::kCapacity, "坐标轴长度超出支持边界");
    }
    result.values.resize(size);
    Check(nc_get_var_double(file, variable, result.values.data()), "读取坐标轴失败");
    const bool ascending = result.values.front() <= result.values.back();
    for (std::size_t index = 0; index < size; ++index) {
        if (!std::isfinite(result.values[index]) ||
            (index > 0 && ((ascending && result.values[index] <= result.values[index - 1]) ||
                           (!ascending && result.values[index] >= result.values[index - 1])))) {
            throw ReadError(EnvironmentReadCode::kInvalidDataset, "坐标轴必须有限且严格单调");
        }
    }
    return result;
}

struct Metadata
{
    DatasetInfo info;
    std::vector<std::size_t> dimensions;
    std::size_t longitudePosition = 0;
    std::size_t latitudePosition = 0;
    std::size_t depthPosition = 0;
    std::size_t timePosition = 0;
    bool depthReversed = false;
    std::vector<double> missing;
    double scale = 1.0;
    double offset = 0.0;
    std::string quantity;
    std::size_t cacheSize = 0;  ///< 此份元数据占用的估算容量，单位字节。
};

std::size_t DimensionPosition(const std::vector<int>& dimensions, int dimension)
{
    const auto found = std::find(dimensions.begin(), dimensions.end(), dimension);
    if (found == dimensions.end() || std::count(dimensions.begin(), dimensions.end(), dimension) != 1) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "业务变量未使用所选坐标维度");
    }
    return static_cast<std::size_t>(found - dimensions.begin());
}

void CheckUnits(DatasetLayout layout, const std::string& units)
{
    bool valid = false;
    switch (layout) {
        case DatasetLayout::kGebco:
            valid = units == "m" || units == "meters" || units == "metres";
            break;
        case DatasetLayout::kDirectSoundSpeed:
            valid = units.empty() || units == "m/s" || units == "m s-1" || units == "meters per second";
            break;
        case DatasetLayout::kWoaTemperature:
            valid = units == "degrees_celsius" || units == "degree_Celsius" || units == "Celsius";
            break;
        case DatasetLayout::kWoaSalinity:
            valid = units == "1" || units == "psu";
            break;
        default:
            break;
    }
    if (!valid) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "变量单位与所选数据布局合同不一致");
    }
}

Metadata LoadMetadata(int file, const DatasetSpec& spec, const std::string& fingerprint)
{
    Metadata result;
    result.info.fingerprint = fingerprint;
    auto longitude = ReadAxis(file, spec.selection.longitudeVariable, 2);
    auto latitude = ReadAxis(file, spec.selection.latitudeVariable, 2);
    const auto layout = spec.layout;
    const bool elevation = layout == DatasetLayout::kGebco;
    const bool timed = layout == DatasetLayout::kWoaTemperature || layout == DatasetLayout::kWoaSalinity;
    int variable = -1;
    Check(nc_inq_varid(file, spec.valueVariable.c_str(), &variable), "缺少所选业务变量");
    int count = 0;
    nc_type type = NC_NAT;
    Check(nc_inq_varndims(file, variable, &count), "读取业务变量维度失败");
    Check(nc_inq_vartype(file, variable, &type), "读取业务变量类型失败");
    int requiredCount = 3;
    if (elevation) {
        requiredCount = 2;
    } else if (timed) {
        requiredCount = 4;
    }
    if (count != requiredCount || type == NC_CHAR || type == NC_STRING || type >= NC_FIRSTUSERTYPEID) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "业务变量的数值类型或维度与布局不一致");
    }
    std::vector<int> dimensions(static_cast<std::size_t>(count));
    Check(nc_inq_vardimid(file, variable, dimensions.data()), "读取业务变量维度编号失败");
    result.longitudePosition = DimensionPosition(dimensions, longitude.dimension);
    result.latitudePosition = DimensionPosition(dimensions, latitude.dimension);
    result.info.longitude = std::move(longitude.values);
    result.info.latitude = std::move(latitude.values);
    if (!elevation) {
        auto depth = ReadAxis(file, spec.selection.depthVariable, 2);
        result.depthPosition = DimensionPosition(dimensions, depth.dimension);
        result.depthReversed = depth.values.front() > depth.values.back();
        if (result.depthReversed) {
            std::reverse(depth.values.begin(), depth.values.end());
        }
        if (depth.values.front() < 0.0 || depth.values.back() > 100000.0) {
            throw ReadError(EnvironmentReadCode::kInvalidDataset, "深度坐标不符合正向米单位合同");
        }
        const auto units = TextAttribute(
            file,
            [&]() {
                int depthVariable = -1;
                Check(nc_inq_varid(file, spec.selection.depthVariable.c_str(), &depthVariable), "缺少深度变量");
                return depthVariable;
            }(),
            "units"
        );
        if (!units.empty() && units != "m" && units != "meters" && units != "metres") {
            throw ReadError(EnvironmentReadCode::kInvalidDataset, "深度坐标单位必须为米");
        }
        result.info.depth = std::move(depth.values);
    }
    if (timed) {
        const auto time = ReadAxis(file, spec.selection.timeVariable, 1);
        result.timePosition = DimensionPosition(dimensions, time.dimension);
        result.info.timeCount = time.values.size();
    }
    std::vector<std::size_t> positions{result.longitudePosition, result.latitudePosition};
    if (!elevation) {
        positions.push_back(result.depthPosition);
    }
    if (timed) {
        positions.push_back(result.timePosition);
    }
    std::sort(positions.begin(), positions.end());
    if (std::adjacent_find(positions.begin(), positions.end()) != positions.end()) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "坐标轴必须与业务变量维度一一对应");
    }
    if (spec.selection.timeIndex >= result.info.timeCount) {
        throw ReadError(EnvironmentReadCode::kInvalidInput, "所选时间记录不存在");
    }
    for (int dimension : dimensions) {
        std::size_t length = 0;
        Check(nc_inq_dimlen(file, dimension, &length), "读取数据维度长度失败");
        result.dimensions.push_back(length);
    }
    const auto units = TextAttribute(file, variable, "units");
    CheckUnits(layout, units);
    result.quantity = spec.quantity;
    if (units.empty() && layout == DatasetLayout::kDirectSoundSpeed) {
        result.quantity += ".layout_convention";
    }
    result.missing = NumericAttribute(file, variable, "_FillValue");
    if (result.missing.empty()) {
        switch (type) {
            case NC_BYTE:
                result.missing.push_back(NC_FILL_BYTE);
                break;
            case NC_SHORT:
                result.missing.push_back(NC_FILL_SHORT);
                break;
            case NC_INT:
                result.missing.push_back(NC_FILL_INT);
                break;
            case NC_UBYTE:
                result.missing.push_back(NC_FILL_UBYTE);
                break;
            case NC_USHORT:
                result.missing.push_back(NC_FILL_USHORT);
                break;
            case NC_UINT:
                result.missing.push_back(NC_FILL_UINT);
                break;
            case NC_INT64:
                result.missing.push_back(static_cast<double>(NC_FILL_INT64));
                break;
            case NC_UINT64:
                result.missing.push_back(static_cast<double>(NC_FILL_UINT64));
                break;
            case NC_FLOAT:
                result.missing.push_back(NC_FILL_FLOAT);
                break;
            case NC_DOUBLE:
                result.missing.push_back(NC_FILL_DOUBLE);
                break;
            default:
                break;
        }
    }
    const auto missing = NumericAttribute(file, variable, "missing_value");
    result.missing.insert(result.missing.end(), missing.begin(), missing.end());
    const auto scale = NumericAttribute(file, variable, "scale_factor");
    const auto offset = NumericAttribute(file, variable, "add_offset");
    if (scale.size() > 1 || offset.size() > 1) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "缩放属性必须为标量");
    }
    if (!scale.empty()) {
        result.scale = scale.front();
    }
    if (!offset.empty()) {
        result.offset = offset.front();
    }
    if (!std::isfinite(result.scale) || !std::isfinite(result.offset) || result.scale == 0.0) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "缩放属性无效");
    }
    result.cacheSize = sizeof(Metadata) + sizeof(double) * (result.info.longitude.size() + result.info.latitude.size() +
                                                            result.info.depth.size());
    return result;
}

std::vector<double> ReadValues(
    int file, const DatasetSpec& spec, const Metadata& metadata, const GeographicSamples& samples, std::size_t maxValues
)
{
    const bool elevation = spec.layout == DatasetLayout::kGebco;
    const std::size_t depths = elevation ? 1 : metadata.info.depth.size();
    if (samples.range.size() > maxValues / depths) {
        throw ReadError(EnvironmentReadCode::kCapacity, "环境断面的数值数量超出预算");
    }
    const std::size_t ranges = samples.range.size();
    std::vector<double> result(depths * ranges);
    std::vector<double> column(depths);
    int variable = -1;
    {
        const std::lock_guard<std::mutex> guard(NetcdfMutex());
        Check(nc_inq_varid(file, spec.valueVariable.c_str(), &variable), "读取业务变量编号失败");
    }
    std::vector<std::size_t> start(metadata.dimensions.size(), 0);
    std::vector<std::size_t> count(metadata.dimensions.size(), 1);
    if (!elevation) {
        count[metadata.depthPosition] = depths;
    }
    if (spec.layout == DatasetLayout::kWoaTemperature || spec.layout == DatasetLayout::kWoaSalinity) {
        start[metadata.timePosition] = spec.selection.timeIndex;
    }
    // 同一栅格列只读取和转换一次；索引引用本次结果，缓存受输出点数预算约束。
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> columns;
    for (std::size_t range = 0; range < ranges; ++range) {
        const auto key = std::make_pair(samples.longitudeIndices[range], samples.latitudeIndices[range]);
        const auto [found, inserted] = columns.emplace(key, range);
        if (!inserted) {
            for (std::size_t depth = 0; depth < depths; ++depth) {
                result[depth * ranges + range] = result[depth * ranges + found->second];
            }
            continue;
        }
        start[metadata.longitudePosition] = samples.longitudeIndices[range];
        start[metadata.latitudePosition] = samples.latitudeIndices[range];
        {
            const std::lock_guard<std::mutex> guard(NetcdfMutex());
            Check(nc_get_vara_double(file, variable, start.data(), count.data(), column.data()), "读取局部剖面失败");
        }
        if (metadata.depthReversed) {
            std::reverse(column.begin(), column.end());
        }
        for (std::size_t depth = 0; depth < depths; ++depth) {
            const double raw = column[depth];
            if (!std::isfinite(raw) ||
                std::find(metadata.missing.begin(), metadata.missing.end(), raw) != metadata.missing.end()) {
                result[depth * ranges + range] = std::numeric_limits<double>::quiet_NaN();
            } else {
                result[depth * ranges + range] = raw * metadata.scale + metadata.offset;
            }
        }
    }
    return result;
}

enum class NativeKind
{
    kGlobalSound,
    kRegionalSound,
    kBathymetry,
    kCompressionalSpeed,
    kAttenuation,
    kDensity
};

/** @brief 规划分配前预留；缓存命中同样计入会话继续保活的元数据。 */
class PlanningBudget
{
public:
    explicit PlanningBudget(std::size_t maximum)
        : m_maximum(maximum)
    {
    }
    void Charge(std::size_t size)
    {
        if (size > m_maximum - m_used) {
            throw ReadError(EnvironmentReadCode::kCapacity, "原环境规划资源超过输入预算");
        }
        m_used += size;
    }
    void ChargeArray(std::size_t count, std::size_t elementSize)
    {
        if (elementSize != 0 && count > (m_maximum - m_used) / elementSize) {
            throw ReadError(EnvironmentReadCode::kCapacity, "原环境规划数组超过输入预算");
        }
        Charge(count * elementSize);
    }
    std::size_t Used() const noexcept { return m_used; }

private:
    std::size_t m_maximum;
    std::size_t m_used = 0;
};

const char* NativeVariable(NativeKind kind)
{
    switch (kind) {
        case NativeKind::kGlobalSound:
            return "sp_array";
        case NativeKind::kRegionalSound:
            return "SVEL";
        case NativeKind::kBathymetry:
            return "elevation";
        case NativeKind::kCompressionalSpeed:
            return "SSS";
        case NativeKind::kAttenuation:
            return "ALPHA";
        case NativeKind::kDensity:
            return "SD";
    }
    throw ReadError(EnvironmentReadCode::kInvalidInput, "原环境数据类型无效");
}

const char* NativeQuantity(NativeKind kind)
{
    switch (kind) {
        case NativeKind::kGlobalSound:
        case NativeKind::kRegionalSound:
            return "sound_speed.m_per_s";
        case NativeKind::kBathymetry:
            return "water_depth.m";
        case NativeKind::kCompressionalSpeed:
            return "bottom.sound_speed.m_per_s";
        case NativeKind::kAttenuation:
            return "bottom.attenuation.raw";
        case NativeKind::kDensity:
            return "bottom.density.g_per_cm3";
    }
    throw ReadError(EnvironmentReadCode::kInvalidInput, "原环境数据类型无效");
}

bool IsNativeSound(NativeKind kind)
{
    return kind == NativeKind::kGlobalSound || kind == NativeKind::kRegionalSound;
}

Axis ReadNativeAxis(int file, const char* name, PlanningBudget& budget)
{
    int variable = -1;
    int dimension = -1;
    int rank = 0;
    std::size_t size = 0;
    Check(nc_inq_varid(file, name, &variable), "原环境缺少坐标变量");
    Check(nc_inq_varndims(file, variable, &rank), "原环境坐标维度读取失败");
    if (rank != 1) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "原环境坐标必须为一维");
    }
    Check(nc_inq_vardimid(file, variable, &dimension), "原环境坐标维度编号读取失败");
    Check(nc_inq_dimlen(file, dimension, &size), "原环境坐标长度读取失败");
    if (size < 2 || size > kMaxAxisSize) {
        throw ReadError(EnvironmentReadCode::kCapacity, "原环境坐标长度超出支持边界");
    }
    budget.ChargeArray(size, sizeof(double));
    auto axis = ReadAxis(file, name, 2);
    if (axis.values.front() >= axis.values.back()) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "原格式坐标必须按实际升序布局提供");
    }
    return axis;
}

Metadata LoadNativeMetadata(int file, NativeKind kind, const std::string& fingerprint, PlanningBudget& budget)
{
    budget.Charge(sizeof(Metadata) + fingerprint.size() + 128);
    const bool lowerCase = kind == NativeKind::kGlobalSound || kind == NativeKind::kBathymetry;
    auto longitude = ReadNativeAxis(file, lowerCase ? "lon" : "LON", budget);
    auto latitude = ReadNativeAxis(file, lowerCase ? "lat" : "LAT", budget);
    Metadata result;
    result.info.fingerprint = fingerprint;
    result.info.longitude = std::move(longitude.values);
    result.info.latitude = std::move(latitude.values);
    const bool sound = IsNativeSound(kind);
    std::vector<int> expectedDimensions;
    if (sound) {
        auto depth = ReadNativeAxis(file, lowerCase ? "depth" : "DEPTH", budget);
        result.depthPosition = 0;
        result.info.depth = std::move(depth.values);
        expectedDimensions.push_back(depth.dimension);
    }
    result.latitudePosition = expectedDimensions.size();
    expectedDimensions.push_back(latitude.dimension);
    result.longitudePosition = expectedDimensions.size();
    expectedDimensions.push_back(longitude.dimension);
    int variable = -1;
    int rank = 0;
    nc_type type = NC_NAT;
    Check(nc_inq_varid(file, NativeVariable(kind), &variable), "原环境缺少业务变量");
    Check(nc_inq_varndims(file, variable, &rank), "原环境业务维数读取失败");
    Check(nc_inq_vartype(file, variable, &type), "原环境业务存储类型读取失败");
    nc_type expectedType = NC_FLOAT;
    if (kind == NativeKind::kGlobalSound) {
        expectedType = NC_DOUBLE;
    } else if (kind == NativeKind::kBathymetry) {
        expectedType = NC_SHORT;
    }
    if (rank != static_cast<int>(expectedDimensions.size()) || type != expectedType) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "原环境业务变量类型或维序不符");
    }
    std::vector<int> dimensions(expectedDimensions.size());
    Check(nc_inq_vardimid(file, variable, dimensions.data()), "原环境业务维序读取失败");
    if (dimensions != expectedDimensions) {
        throw ReadError(EnvironmentReadCode::kInvalidDataset, "原环境变量必须保持完整固定维序");
    }
    result.quantity = NativeQuantity(kind);
    // 原格式读取原始值；不套用 generic CF 的 fill、scale、offset 或单位变换。
    result.cacheSize = sizeof(Metadata) + result.info.fingerprint.capacity() + result.quantity.capacity() +
                       sizeof(double) * (result.info.longitude.capacity() + result.info.latitude.capacity() +
                                         result.info.depth.capacity());
    return result;
}

struct NativeSource
{
    std::unique_ptr<NcFile> file;
    std::shared_ptr<const Metadata> metadata;
    NativeKind kind;
    SourceRecord record;
};

}  // namespace

struct EnvironmentReader::Impl
{
    class ReadSession;
    explicit Impl(EnvironmentReaderOptions input)
        : options(input)
    {
    }
    struct CacheEntry
    {
        std::shared_ptr<const Metadata> metadata;
        std::uint64_t used = 0;
    };
    EnvironmentReaderOptions options;
    std::map<std::string, CacheEntry> cache;
    std::size_t cacheSize = 0;  ///< 本 Reader 已缓存元数据的总容量，单位字节。
    std::uint64_t sequence = 0;

    std::shared_ptr<const Metadata> GetMetadata(int file, const DatasetSpec& spec, const std::string& fingerprint)
    {
        const std::lock_guard<std::mutex> guard(NetcdfMutex());
        const auto& selection = spec.selection;
        const std::string key = selection.path + '\0' + spec.valueVariable + '\0' + selection.longitudeVariable + '\0' +
                                selection.latitudeVariable + '\0' + selection.depthVariable + '\0' +
                                selection.timeVariable + '\0' + std::to_string(static_cast<int>(spec.layout));
        auto found = cache.find(key);
        if (found != cache.end()) {
            if (found->second.metadata->info.fingerprint == fingerprint) {
                if (selection.timeIndex >= found->second.metadata->info.timeCount) {
                    throw ReadError(EnvironmentReadCode::kInvalidInput, "所选时间记录不存在");
                }
                found->second.used = ++sequence;
                return found->second.metadata;
            }
            cacheSize -= found->second.metadata->cacheSize;
            cache.erase(found);
        }
        auto metadata = std::make_shared<const Metadata>(LoadMetadata(file, spec, fingerprint));
        if (options.maxCacheEntries > 0 && metadata->cacheSize <= options.maxCacheSize) {
            while (!cache.empty() && (cache.size() >= options.maxCacheEntries ||
                                      cacheSize > options.maxCacheSize - metadata->cacheSize)) {
                const auto oldest =
                    std::min_element(cache.begin(), cache.end(), [](const auto& left, const auto& right) {
                        return left.second.used < right.second.used;
                    });
                cacheSize -= oldest->second.metadata->cacheSize;
                cache.erase(oldest);
            }
            cache.emplace(key, CacheEntry{metadata, ++sequence});
            cacheSize += metadata->cacheSize;
        }
        return metadata;
    }
    std::shared_ptr<const Metadata> GetNativeMetadata(
        int file, const std::string& path, NativeKind kind, const std::string& fingerprint, PlanningBudget& budget
    )
    {
        const std::lock_guard<std::mutex> guard(NetcdfMutex());
        const std::string key = "native:" + std::to_string(static_cast<int>(kind)) + '\0' + path;
        auto found = cache.find(key);
        if (found != cache.end()) {
            if (found->second.metadata->info.fingerprint == fingerprint) {
                budget.Charge(found->second.metadata->cacheSize);
                found->second.used = ++sequence;
                return found->second.metadata;
            }
            cacheSize -= found->second.metadata->cacheSize;
            cache.erase(found);
        }
        auto metadata = std::make_shared<const Metadata>(LoadNativeMetadata(file, kind, fingerprint, budget));
        if (options.maxCacheEntries > 0 && metadata->cacheSize <= options.maxCacheSize) {
            while (!cache.empty() && (cache.size() >= options.maxCacheEntries ||
                                      cacheSize > options.maxCacheSize - metadata->cacheSize)) {
                const auto oldest =
                    std::min_element(cache.begin(), cache.end(), [](const auto& left, const auto& right) {
                        return left.second.used < right.second.used;
                    });
                cacheSize -= oldest->second.metadata->cacheSize;
                cache.erase(oldest);
            }
            cache.emplace(key, CacheEntry{metadata, ++sequence});
            cacheSize += metadata->cacheSize;
        }
        return metadata;
    }
};

struct SectionEnvironmentSession::Impl
{
    std::unique_ptr<NativeSource> sound;
    std::unique_ptr<NativeSource> bathymetry;
    std::unique_ptr<NativeSource> compressionalSpeed;
    std::unique_ptr<NativeSource> attenuation;
    std::unique_ptr<NativeSource> density;
    std::vector<std::unique_ptr<NativeSource>> selectionResources;
    std::vector<SourceRecord> sources;
    std::vector<SourceRecord> frozenSources;
    std::vector<SectionEnvironmentPlan> plans;
    std::size_t planningSize = 0;
    std::size_t maxValues = 0;

    void Verify() const
    {
        for (const auto& source : frozenSources) {
            bool unchanged = false;
            try {
                unchanged = Fingerprint(source.path) == source.fingerprint;
            } catch (const ReadError&) {
                // 已冻结文件消失或变得不可访问也属于本次选择变化，不退回初次打开的IoError。
                unchanged = false;
            }
            if (!unchanged) {
                throw ReadError(EnvironmentReadCode::kDatasetChanged, "原环境冻结选择或数据资源发生变化");
            }
        }
    }
    std::vector<double> ReadValues(const NativeSource& source, const NativeSectionSampling& sampling) const
    {
        const bool soundSource = IsNativeSound(source.kind);
        const auto depths = soundSource ? source.metadata->info.depth.size() : 1U;
        const auto points = sampling.labelRange.size();
        if (points > maxValues / depths) {
            throw ReadError(EnvironmentReadCode::kCapacity, "原环境单方向矩阵超过读取容量");
        }
        double initialValue = 0.0;
        if (source.kind == NativeKind::kCompressionalSpeed) {
            initialValue = 1600.0;
        } else if (source.kind == NativeKind::kAttenuation) {
            initialValue = static_cast<double>(0.80F);
        } else if (source.kind == NativeKind::kDensity) {
            initialValue = static_cast<double>(1.80F);
        }
        // 原缓冲先初始化；被原负索引分支写入的单元仍明确为NaN，不能把它当作未写尾部。
        std::vector<double> values(points * depths, initialValue);
        std::vector<double> column(depths);
        std::map<std::pair<std::ptrdiff_t, std::ptrdiff_t>, std::size_t> readColumns;
        int variable = -1;
        {
            const std::lock_guard<std::mutex> guard(NetcdfMutex());
            Check(nc_inq_varid(source.file->Id(), NativeVariable(source.kind), &variable), "原业务变量读取失败");
        }
        for (std::size_t point = 0; point < points; ++point) {
            const auto latitude = sampling.latitudeIndices[point];
            const auto longitude = sampling.longitudeIndices[point];
            if (latitude < 0 || longitude < 0) {
                for (std::size_t depth = 0; depth < depths; ++depth) {
                    values[depth * points + point] = std::numeric_limits<double>::quiet_NaN();
                }
                continue;
            }
            const auto [previous, inserted] = readColumns.emplace(std::make_pair(latitude, longitude), point);
            if (!inserted) {
                for (std::size_t depth = 0; depth < depths; ++depth) {
                    values[depth * points + point] = values[depth * points + previous->second];
                }
                continue;
            }
            std::vector<std::size_t> start{static_cast<std::size_t>(latitude), static_cast<std::size_t>(longitude)};
            std::vector<std::size_t> count{1, 1};
            if (soundSource) {
                start.insert(start.begin(), 0);
                count.insert(count.begin(), depths);
            }
            {
                const std::lock_guard<std::mutex> guard(NetcdfMutex());
                Check(
                    nc_get_vara_double(source.file->Id(), variable, start.data(), count.data(), column.data()),
                    "原环境索引剖面读取失败"
                );
            }
            for (std::size_t depth = 0; depth < depths; ++depth) {
                values[depth * points + point] = column[depth];
            }
        }
        return values;
    }
    EnvironmentSection Read(std::size_t directionIndex) const
    {
        if (directionIndex >= plans.size()) {
            throw ReadError(EnvironmentReadCode::kInvalidInput, "原环境方向索引不存在");
        }
        Verify();
        const auto& plan = plans[directionIndex];
        EnvironmentSection result;
        result.soundSpeed.range = plan.soundSpeed.labelRange;
        result.soundSpeed.depth = sound->metadata->info.depth;
        result.soundSpeed.speed = ReadValues(*sound, plan.soundSpeed);
        const auto points = result.soundSpeed.range.size();
        const auto depths = result.soundSpeed.depth.size();
        result.validSoundDepthCounts.resize(points, depths);
        // 原 FIO 首负或NaN截断；global只按NaN截断。无缺测时global负值保留，不用CF政策替换。
        for (std::size_t point = 0; point < points; ++point) {
            std::size_t limit = depths;
            for (std::size_t depth = 0; depth < depths; ++depth) {
                const double value = result.soundSpeed.speed[depth * points + point];
                if (std::isnan(value) || (sound->kind == NativeKind::kRegionalSound && value < 0.0)) {
                    limit = depth;
                    break;
                }
            }
            result.validSoundDepthCounts[point] = limit;
            const auto previous = limit == 0 ? 0 : limit - 1;
            for (std::size_t depth = limit; depth < depths; ++depth) {
                auto& value = result.soundSpeed.speed[depth * points + point];
                value = result.soundSpeed.speed[previous * points + point];
                if (std::isnan(value) || value < 0.0) {
                    value = 1500.0;
                }
            }
        }
        result.bathymetry.range = plan.bathymetry.labelRange;
        result.bathymetry.waterDepth = ReadValues(*bathymetry, plan.bathymetry);
        for (auto& elevation : result.bathymetry.waterDepth) {
            if (elevation > -10.0) {
                elevation = 0.0;
            }
            elevation = std::abs(elevation);
        }
        result.materials.range = result.bathymetry.range;
        const auto append = [](std::vector<float>& target, std::vector<double> values) {
            target.reserve(values.size());
            for (const auto value : values) {
                target.push_back(static_cast<float>(value));
            }
        };
        append(result.materials.compressionalSpeed, ReadValues(*compressionalSpeed, plan.compressionalSpeed));
        append(result.materials.attenuation, ReadValues(*attenuation, plan.attenuation));
        append(result.materials.density, ReadValues(*density, plan.density));
        Verify();
        return result;
    }
};

SectionEnvironmentSession::SectionEnvironmentSession(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
SectionEnvironmentSession::SectionEnvironmentSession(SectionEnvironmentSession&&) noexcept = default;
SectionEnvironmentSession& SectionEnvironmentSession::operator=(SectionEnvironmentSession&&) noexcept = default;
SectionEnvironmentSession::~SectionEnvironmentSession() = default;
std::size_t SectionEnvironmentSession::PlanningSize() const noexcept
{
    return m_impl ? m_impl->planningSize : 0;
}
std::size_t SectionEnvironmentSession::SectionCount() const noexcept
{
    return m_impl ? m_impl->plans.size() : 0;
}
const SectionEnvironmentPlan* SectionEnvironmentSession::Plan(std::size_t directionIndex) const noexcept
{
    return m_impl && directionIndex < m_impl->plans.size() ? &m_impl->plans[directionIndex] : nullptr;
}
std::variant<EnvironmentSection, EnvironmentReadFailure> SectionEnvironmentSession::ReadSection(std::size_t index) const
{
    if (!m_impl) {
        return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "已移动的原环境会话不能读取"};
    }
    try {
        return m_impl->Read(index);
    } catch (const ReadError& failure) {
        return EnvironmentReadFailure{failure.Code(), failure.what()};
    }
}
std::optional<EnvironmentReadFailure> SectionEnvironmentSession::VerifySources() const
{
    if (!m_impl) {
        return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "已移动的原环境会话不能复核"};
    }
    try {
        m_impl->Verify();
        return std::nullopt;
    } catch (const ReadError& failure) {
        return EnvironmentReadFailure{failure.Code(), failure.what()};
    }
}
const std::vector<SourceRecord>& SectionEnvironmentSession::Sources() const noexcept
{
    static const std::vector<SourceRecord> empty;
    return m_impl ? m_impl->sources : empty;
}
const std::vector<SourceRecord>& SectionEnvironmentSession::FrozenSources() const noexcept
{
    static const std::vector<SourceRecord> empty;
    return m_impl ? m_impl->frozenSources : empty;
}

/** @brief 一次读取持有文件和只读元数据；NetCDF API 与元数据缓存使用短同步边界，采样和数值转换在锁外。 */
class EnvironmentReader::Impl::ReadSession
{
public:
    ReadSession(Impl& owner, const DatasetSpec& spec)
        : m_owner(owner)
        , m_spec(spec)
        , m_fingerprint(Fingerprint(spec.selection.path))
        , m_file(spec.selection.path)
        , m_metadata(owner.GetMetadata(m_file.Id(), spec, m_fingerprint))
    {
    }
    DatasetInfo Inspect() const
    {
        VerifyIdentity();
        return m_metadata->info;
    }
    std::variant<EnvironmentReadResult, EnvironmentReadFailure> ReadSection(
        const GeographicSection& section, SamplingRule rule
    )
    {
        auto sampled = SampleSection(m_metadata->info, section, rule, m_owner.options.maxSamples);
        if (const auto* failure = std::get_if<EnvironmentReadFailure>(&sampled)) {
            return *failure;
        }
        auto samples = std::get<GeographicSamples>(std::move(sampled));
        auto values = ReadValues(m_file.Id(), m_spec, *m_metadata, samples, m_owner.options.maxValues);
        VerifyIdentity();
        EnvironmentField field;
        switch (m_spec.layout) {
            case DatasetLayout::kGebco:
                field = ElevationSection{std::move(samples.range), std::move(values)};
                break;
            case DatasetLayout::kDirectSoundSpeed:
                field = SoundSpeedSection{std::move(samples.range), m_metadata->info.depth, std::move(values)};
                break;
            case DatasetLayout::kWoaTemperature:
                field = TemperatureSection{std::move(samples.range), m_metadata->info.depth, std::move(values)};
                break;
            case DatasetLayout::kWoaSalinity:
                field = SalinitySection{std::move(samples.range), m_metadata->info.depth, std::move(values)};
                break;
            default:
                return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "不支持的数据布局"};
        }
        return EnvironmentReadResult{
            std::move(field),
            {m_spec.selection.datasetId, m_metadata->quantity, m_fingerprint, m_spec.selection.timeIndex,
             m_spec.selection.path}
        };
    }

private:
    void VerifyIdentity() const
    {
        if (Fingerprint(m_spec.selection.path) != m_fingerprint) {
            throw ReadError(EnvironmentReadCode::kDatasetChanged, "数据文件在读取期间被替换或修改");
        }
    }
    Impl& m_owner;
    const DatasetSpec& m_spec;
    const std::string m_fingerprint;
    const NcFile m_file;
    const std::shared_ptr<const Metadata> m_metadata;
};

EnvironmentReader::EnvironmentReader(EnvironmentReaderOptions options)
    : m_impl(std::make_unique<Impl>(options))
{
}
EnvironmentReader::~EnvironmentReader() = default;

std::variant<DatasetInfo, EnvironmentReadFailure> EnvironmentReader::Inspect(const DatasetSpec& spec)
{
    try {
        return Impl::ReadSession(*m_impl, spec).Inspect();
    } catch (const ReadError& error) {
        return EnvironmentReadFailure{error.Code(), error.what()};
    }
}

std::variant<EnvironmentReadResult, EnvironmentReadFailure> EnvironmentReader::ReadSection(
    const DatasetSpec& spec, const GeographicSection& section, SamplingRule rule
)
{
    try {
        return Impl::ReadSession(*m_impl, spec).ReadSection(section, rule);
    } catch (const ReadError& error) {
        return EnvironmentReadFailure{error.Code(), error.what()};
    }
}

std::variant<SectionEnvironmentSession, EnvironmentReadFailure> EnvironmentReader::OpenSections(
    const SectionEnvironmentRequest& request, std::size_t maxPlanningSize
)
{
    try {
        if (request.soundSpeed.path.empty() || request.bathymetry.path.empty() ||
            request.soundSpeed.path.size() > 4096 || request.bathymetry.path.size() > 4096 ||
            request.soundSpeed.path.find('\0') != std::string::npos ||
            request.bathymetry.path.find('\0') != std::string::npos ||
            request.resourceRoot.find('\0') != std::string::npos || request.soundSpeed.datasetId.size() > 256 ||
            request.bathymetry.datasetId.size() > 256 || request.soundSpeed.datasetId.find('\0') != std::string::npos ||
            request.bathymetry.datasetId.find('\0') != std::string::npos || request.resourceRoot.size() > 4096 ||
            request.soundSpeed.timeIndex != 0 || request.bathymetry.timeIndex != 0 || request.calendarMonth == 0 ||
            request.calendarMonth > 12 || request.bearings.empty() ||
            request.bearings.size() > m_impl->options.maxSamples || !std::isfinite(request.longitude) ||
            std::abs(request.longitude) > 360.0 || !std::isfinite(request.latitude) ||
            std::abs(request.latitude) > 90.0 || !std::isfinite(request.queryRange) || request.queryRange <= 0.0 ||
            request.queryRange > 10000000.0 || !std::isfinite(request.frequency) || request.frequency <= 0.0 ||
            (request.soundSpeedLayout != SoundSpeedLayout::kGlobalDepthLatLon &&
             request.soundSpeedLayout != SoundSpeedLayout::kRegionalDepthLatLon) ||
            !std::all_of(request.bearings.begin(), request.bearings.end(), [](double bearing) {
                return std::isfinite(bearing);
            })) {
            return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "原环境工况、月份或数据选择无效"};
        }
        PlanningBudget budget(maxPlanningSize);
        budget.Charge(sizeof(SectionEnvironmentSession::Impl));
        auto session = std::make_unique<SectionEnvironmentSession::Impl>();
        session->maxValues = m_impl->options.maxValues;
        // 路径和身份有界且先预留；每条记录同时可能出现在实际来源与冻结选择列表。
        budget.Charge(12 * sizeof(SourceRecord) + 6 * sizeof(NativeSource));
        budget.ChargeArray(
            12, request.soundSpeed.path.size() + request.bathymetry.path.size() + request.resourceRoot.size() +
                    request.soundSpeed.datasetId.size() + request.bathymetry.datasetId.size() + 512
        );
        session->sources.reserve(5);
        session->frozenSources.reserve(6);
        session->selectionResources.reserve(1);
        const auto openSource = [&](const std::string& inputPath, NativeKind kind, const std::string& datasetId) {
            auto source = std::make_unique<NativeSource>();
            source->record.path = std::filesystem::absolute(inputPath).lexically_normal().string();
            source->record.fingerprint = Fingerprint(source->record.path);
            source->kind = kind;
            source->file = std::make_unique<NcFile>(source->record.path);
            source->metadata = m_impl->GetNativeMetadata(
                source->file->Id(), source->record.path, kind, source->record.fingerprint, budget
            );
            source->record.datasetId =
                datasetId.empty() ? std::filesystem::path(inputPath).filename().string() : datasetId;
            source->record.quantity = NativeQuantity(kind);
            return source;
        };
        session->bathymetry =
            openSource(request.bathymetry.path, NativeKind::kBathymetry, request.bathymetry.datasetId);
        NativeKind soundKind = NativeKind::kGlobalSound;
        if (request.soundSpeedLayout == SoundSpeedLayout::kRegionalDepthLatLon) {
            soundKind = NativeKind::kRegionalSound;
        }
        session->sound = openSource(request.soundSpeed.path, soundKind, request.soundSpeed.datasetId);
        const auto choose = [&](const NativeSource& source, double queryDistance) {
            auto chosen = detail::ChooseNativeSampling(
                source.metadata->info, request.longitude, request.latitude, queryDistance, m_impl->options.maxSamples
            );
            if (const auto* failure = std::get_if<EnvironmentReadFailure>(&chosen)) {
                throw ReadError(failure->code, failure->message);
            }
            return std::get<detail::NativeSamplingShape>(chosen);
        };
        const auto bathymetryShape = choose(*session->bathymetry, request.queryRange / 1000.0);
        auto soundShape = choose(*session->sound, request.queryRange / 1000.0);
        const std::filesystem::path resourceRoot =
            request.resourceRoot.empty() ? std::filesystem::absolute(request.bathymetry.path).parent_path()
                                         : std::filesystem::absolute(request.resourceRoot);
        const auto fallbackPath = (resourceRoot / ("sp_" + std::to_string(request.calendarMonth) + ".nc")).string();
        const auto allCovered = [&](const NativeSource& source, const detail::NativeSamplingShape& shape) {
            return std::all_of(request.bearings.begin(), request.bearings.end(), [&](double bearing) {
                return detail::NativeSectionCovered(
                    source.metadata->info, request.longitude, request.latitude, bearing, shape
                );
            });
        };
        if (soundKind == NativeKind::kRegionalSound && !allCovered(*session->sound, soundShape)) {
            // 原非显式构造器带着区域已调整距离重新进入全球采样，全部方向都改用同一来源。
            const auto adjustedRange = soundShape.queryDistance;
            session->selectionResources.push_back(std::move(session->sound));
            session->sound = openSource(fallbackPath, NativeKind::kGlobalSound, {});
            soundShape = choose(*session->sound, adjustedRange);
        }
        if (!allCovered(*session->sound, soundShape)) {
            throw ReadError(EnvironmentReadCode::kOutsideCoverage, "原声速完整工况超出全球来源覆盖");
        }
        const std::string month = (request.calendarMonth < 10 ? "0" : "") + std::to_string(request.calendarMonth);
        constexpr std::array<int, 14> kFrequencies{50,   100,  200,  400,  500,  800,   1000,
                                                   1600, 2000, 3200, 5000, 6400, 10000, 12800};
        int selectedFrequency = kFrequencies.front();
        for (const auto frequency : kFrequencies) {
            // 等距保留较低档，与原 find_closest 的严格小于分支一致。
            if (std::abs(frequency - request.frequency) < std::abs(selectedFrequency - request.frequency)) {
                selectedFrequency = frequency;
            }
        }
        const auto materialRoot = resourceRoot / "SedimetData";
        session->compressionalSpeed = openSource(
            (materialRoot / "SSS" / ("9999" + month + "99999999_GLOBAL_from101_HJ_SSS.nc")).string(),
            NativeKind::kCompressionalSpeed, {}
        );
        session->attenuation = openSource(
            (materialRoot / "SSA-Recalculate" /
             ("9999" + month + "99999999_GLOBAL_from101_HJ_SSA_freq" + std::to_string(selectedFrequency) + ".nc"))
                .string(),
            NativeKind::kAttenuation, {}
        );
        session->density = openSource(
            (materialRoot / "SD" / "20250730000000_GLOBAL_from101_HJ_SSD.nc").string(), NativeKind::kDensity, {}
        );
        for (const auto* source :
             {session->sound.get(), session->bathymetry.get(), session->compressionalSpeed.get(),
              session->attenuation.get(), session->density.get()}) {
            session->sources.push_back(source->record);
            session->frozenSources.push_back(source->record);
        }
        for (const auto& source : session->selectionResources) {
            session->frozenSources.push_back(source->record);
        }
        if (soundKind == NativeKind::kRegionalSound && session->selectionResources.empty() &&
            std::filesystem::exists(fallbackPath)) {
            // 潜在回退资源参与冻结，却不冒充已经用于数组的实际声速来源；不读取无用的大矩阵。
            session->frozenSources.push_back(SourceRecord{
                std::filesystem::path(fallbackPath).filename().string(), NativeQuantity(NativeKind::kGlobalSound),
                Fingerprint(fallbackPath), 0, std::filesystem::absolute(fallbackPath).lexically_normal().string()
            });
        }
        budget.ChargeArray(request.bearings.size(), sizeof(SectionEnvironmentPlan));
        // 四个double轴加两个有符号索引；每个材料显式借用地形点数和地理距离。
        constexpr auto kSampleSize = 4 * sizeof(double) + 2 * sizeof(std::ptrdiff_t);
        budget.ChargeArray(request.bearings.size(), soundShape.pointCount * kSampleSize);
        budget.ChargeArray(request.bearings.size(), bathymetryShape.pointCount * kSampleSize * 4);
        session->plans.reserve(request.bearings.size());
        for (const auto bearing : request.bearings) {
            SectionEnvironmentPlan plan;
            plan.soundSpeed = detail::SampleNativeSection(
                session->sound->metadata->info, request.longitude, request.latitude, bearing, soundShape
            );
            plan.bathymetry = detail::SampleNativeSection(
                session->bathymetry->metadata->info, request.longitude, request.latitude, bearing, bathymetryShape
            );
            plan.compressionalSpeed = detail::SampleNativeSection(
                session->compressionalSpeed->metadata->info, request.longitude, request.latitude, bearing,
                bathymetryShape
            );
            plan.attenuation = detail::SampleNativeSection(
                session->attenuation->metadata->info, request.longitude, request.latitude, bearing, bathymetryShape
            );
            plan.density = detail::SampleNativeSection(
                session->density->metadata->info, request.longitude, request.latitude, bearing, bathymetryShape
            );
            plan.soundDepthCount = session->sound->metadata->info.depth.size();
            plan.maximumSoundDepth = session->sound->metadata->info.depth.back();
            session->plans.push_back(std::move(plan));
        }
        session->planningSize = budget.Used();
        session->Verify();
        return SectionEnvironmentSession(std::move(session));
    } catch (const ReadError& error) {
        return EnvironmentReadFailure{error.Code(), error.what()};
    } catch (const std::filesystem::filesystem_error& error) {
        return EnvironmentReadFailure{EnvironmentReadCode::kIoError, error.what()};
    }
}
}  // namespace dcp::environment
