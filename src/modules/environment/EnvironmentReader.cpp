#include "EnvironmentReader.h"

#include <algorithm>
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
        throw ReadError(code, action + "：" + nc_strerror(status));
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
    std::size_t cacheBytes = 0;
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
    const auto layout = spec.selection.layout;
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
    result.info.longitudeDeg = std::move(longitude.values);
    result.info.latitudeDeg = std::move(latitude.values);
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
        result.info.depthM = std::move(depth.values);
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
    result.cacheBytes =
        sizeof(Metadata) +
        sizeof(double) * (result.info.longitudeDeg.size() + result.info.latitudeDeg.size() + result.info.depthM.size());
    return result;
}

std::vector<double> ReadValues(
    int file, const DatasetSpec& spec, const Metadata& metadata, const GeographicSamples& samples, std::size_t maxValues
)
{
    const bool elevation = spec.selection.layout == DatasetLayout::kGebco;
    const std::size_t depths = elevation ? 1 : metadata.info.depthM.size();
    if (samples.rangeM.size() > maxValues / depths) {
        throw ReadError(EnvironmentReadCode::kCapacity, "环境断面的数值数量超出预算");
    }
    const std::size_t ranges = samples.rangeM.size();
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
    if (spec.selection.layout == DatasetLayout::kWoaTemperature ||
        spec.selection.layout == DatasetLayout::kWoaSalinity) {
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
    std::size_t cacheBytes = 0;
    std::uint64_t sequence = 0;

    std::shared_ptr<const Metadata> GetMetadata(int file, const DatasetSpec& spec, const std::string& fingerprint)
    {
        const std::lock_guard<std::mutex> guard(NetcdfMutex());
        const auto& selection = spec.selection;
        const std::string key = selection.path + '\0' + spec.valueVariable + '\0' + selection.longitudeVariable + '\0' +
                                selection.latitudeVariable + '\0' + selection.depthVariable + '\0' +
                                selection.timeVariable + '\0' + std::to_string(static_cast<int>(selection.layout));
        auto found = cache.find(key);
        if (found != cache.end()) {
            if (found->second.metadata->info.fingerprint == fingerprint) {
                if (selection.timeIndex >= found->second.metadata->info.timeCount) {
                    throw ReadError(EnvironmentReadCode::kInvalidInput, "所选时间记录不存在");
                }
                found->second.used = ++sequence;
                return found->second.metadata;
            }
            cacheBytes -= found->second.metadata->cacheBytes;
            cache.erase(found);
        }
        auto metadata = std::make_shared<const Metadata>(LoadMetadata(file, spec, fingerprint));
        if (options.maxCacheEntries > 0 && metadata->cacheBytes <= options.maxCacheBytes) {
            while (!cache.empty() && (cache.size() >= options.maxCacheEntries ||
                                      cacheBytes > options.maxCacheBytes - metadata->cacheBytes)) {
                const auto oldest =
                    std::min_element(cache.begin(), cache.end(), [](const auto& left, const auto& right) {
                        return left.second.used < right.second.used;
                    });
                cacheBytes -= oldest->second.metadata->cacheBytes;
                cache.erase(oldest);
            }
            cache.emplace(key, CacheEntry{metadata, ++sequence});
            cacheBytes += metadata->cacheBytes;
        }
        return metadata;
    }
};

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
        switch (m_spec.selection.layout) {
            case DatasetLayout::kGebco:
                field = ElevationSection{std::move(samples.rangeM), std::move(values)};
                break;
            case DatasetLayout::kDirectSoundSpeed:
                field = SoundSpeedSection{std::move(samples.rangeM), m_metadata->info.depthM, std::move(values)};
                break;
            case DatasetLayout::kWoaTemperature:
                field = TemperatureSection{std::move(samples.rangeM), m_metadata->info.depthM, std::move(values)};
                break;
            case DatasetLayout::kWoaSalinity:
                field = SalinitySection{std::move(samples.rangeM), m_metadata->info.depthM, std::move(values)};
                break;
            default:
                return EnvironmentReadFailure{EnvironmentReadCode::kInvalidInput, "不支持的数据布局"};
        }
        return EnvironmentReadResult{
            std::move(field),
            {m_spec.selection.datasetId, m_metadata->quantity, m_fingerprint, m_spec.selection.timeIndex}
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
}  // namespace dcp::environment
