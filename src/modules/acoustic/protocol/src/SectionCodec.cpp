#include <algorithm>
#include <cmath>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "CodecEnums.h"
#include "CodecValues.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic {
namespace {
using namespace codec_detail;

const VerticalArray* ActualArray(const SectionInput& input)
{
    if (input.solver.verticalArray.enabled) {
        return &input.solver.verticalArray.actual;
    }
    return nullptr;
}

void CheckInput(const SectionInput& input)
{
    CheckSource(input.frequency, input.sourceDepth, ActualArray(input));
    CheckSolver(input.solver.settings);
    CheckGridSpecification(input.grid);
    (void)EncodeEnum(input.solver.surfaceBoundary);
    (void)EncodeEnum(input.solver.bottomBoundary);
    (void)EncodeEnum(input.solver.absorptionModel);
    (void)EncodeEnum(input.solver.attenuationUnit);
    const auto& sound = input.medium.soundSpeed;
    CheckAxis(sound.range, true);
    CheckAxis(sound.depth);
    const auto columns = std::max(std::size_t{1}, sound.range.size());
    RequireCapacity(sound.depth.size() <= kMaxSectionGridCells / columns, "声学 v2 声速场容量超限");
    Require(sound.depth.size() >= 2 && sound.speed.size() == columns * sound.depth.size(), "声学 v2 声速场维度无效");
    for (const double speed : sound.speed) {
        // 与物理输入合同一致：二维来源保留有限非正值，一维剖面要求正声速。
        Require(std::isfinite(speed) && (!sound.range.empty() || speed > 0), "声学 v2 声速非有限或一维声速非正");
    }
    const auto& bathymetry = input.medium.bathymetry;
    CheckAxis(bathymetry.range, true);
    Require(
        !bathymetry.waterDepth.empty() &&
            bathymetry.waterDepth.size() == std::max(std::size_t{1}, bathymetry.range.size()),
        "声学 v2 地形轴与水深数量不一致"
    );
    for (const double depth : bathymetry.waterDepth) {
        Require(std::isfinite(depth) && depth >= 0, "声学 v2 水深非有限或为负");
    }
    CheckAxis(input.medium.bottomRange, true);
    Require(
        input.medium.bottomMaterials.size() == std::max(std::size_t{1}, input.medium.bottomRange.size()),
        "声学 v2 底质轴与材料数量不一致"
    );
    for (const auto& material : input.medium.bottomMaterials) {
        Require(
            std::isfinite(material.compressionalSpeed) && material.compressionalSpeed > 0 &&
                std::isfinite(material.compressionalAttenuation) && material.compressionalAttenuation >= 0 &&
                std::isfinite(material.shearSpeed) && material.shearSpeed >= 0 &&
                std::isfinite(material.shearAttenuation) && material.shearAttenuation >= 0 &&
                std::isfinite(material.density) && material.density > 0,
            "声学 v2 显式材料值无效"
        );
    }
}

void WriteMaterial(WireWriter& output, const BottomMaterial& value)
{
    output.Message(1, [&](WireWriter& nested) {
        nested.Double(1, value.compressionalSpeed);
        nested.Double(2, value.compressionalAttenuation);
    });
    output.Message(2, [&](WireWriter& nested) {
        nested.Double(1, value.shearSpeed);
        nested.Double(2, value.shearAttenuation);
    });
    output.Double(3, value.density);
}

BottomMaterial ReadMaterial(std::string_view bytes)
{
    BottomMaterial value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1 || field.number == 2) {
            const bool compressional = field.number == 1;
            WireReader wave(field.bytes);
            WireField property;
            while (wave.Next(property)) {
                if (property.number == 1) {
                    if (compressional) {
                        value.compressionalSpeed = DoubleValue(property.scalar);
                    } else {
                        value.shearSpeed = DoubleValue(property.scalar);
                    }
                } else if (property.number == 2) {
                    if (compressional) {
                        value.compressionalAttenuation = DoubleValue(property.scalar);
                    } else {
                        value.shearAttenuation = DoubleValue(property.scalar);
                    }
                }
            }
        } else if (field.number == 3) {
            value.density = DoubleValue(field.scalar);
        }
    }
    return value;
}

void WriteMedium(WireWriter& output, const SectionInput& input)
{
    const auto& medium = input.medium;
    output.Message(1, [&](WireWriter& sound) {
        sound.Message(1, [&](WireWriter& grid) {
            grid.Doubles(1, medium.soundSpeed.range);
            grid.Doubles(2, medium.soundSpeed.depth);
        });
        sound.Doubles(2, medium.soundSpeed.speed);
    });
    output.Message(2, [&](WireWriter& bathymetry) {
        bathymetry.Doubles(1, medium.bathymetry.range);
        bathymetry.Doubles(2, medium.bathymetry.waterDepth);
    });
    output.Message(3, [&](WireWriter& bottom) {
        bottom.Doubles(1, medium.bottomRange);
        for (const auto& material : medium.bottomMaterials) {
            bottom.Message(2, [&](WireWriter& nested) { WriteMaterial(nested, material); });
        }
    });
    output.Message(4, [&](WireWriter& attenuation) {
        attenuation.UInt(1, EncodeEnum(input.solver.attenuationUnit));
        attenuation.UInt(2, EncodeEnum(input.solver.absorptionModel));
    });
    output.Message(5, [&](WireWriter& boundaries) {
        boundaries.UInt(1, EncodeEnum(input.solver.surfaceBoundary));
        boundaries.UInt(2, EncodeEnum(input.solver.bottomBoundary));
        // 当前准备合同唯一维护该值为已准备声速场末层；不取地形最大值或传播箱体。
        boundaries.Double(3, medium.soundSpeed.depth.back());
    });
}

void ReadSound(std::string_view bytes, SoundSpeedField& value)
{
    value.speed.reserve(DoubleCount(bytes, 2));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            value.range.reserve(DoubleCount(field.bytes, 1));
            value.depth.reserve(DoubleCount(field.bytes, 2));
            WireReader grid(field.bytes);
            WireField property;
            while (grid.Next(property)) {
                if (property.number == 1) {
                    AppendDoubles(property, value.range);
                } else if (property.number == 2) {
                    AppendDoubles(property, value.depth);
                }
            }
        } else if (field.number == 2) {
            AppendDoubles(field, value.speed);
        }
    }
}

void ReadBathymetry(std::string_view bytes, WaterDepthProfile& value)
{
    value.range.reserve(DoubleCount(bytes, 1));
    value.waterDepth.reserve(DoubleCount(bytes, 2));
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            AppendDoubles(field, value.range);
        } else if (field.number == 2) {
            AppendDoubles(field, value.waterDepth);
        }
    }
}

void ReadBottom(std::string_view bytes, AcousticMedium& value)
{
    value.bottomRange.reserve(DoubleCount(bytes, 1));
    std::size_t materials = 0;
    WireReader count(bytes);
    WireField field;
    while (count.Next(field)) {
        if (field.number == 2) {
            ++materials;
        }
    }
    value.bottomMaterials.reserve(materials);
    WireReader reader(bytes);
    while (reader.Next(field)) {
        if (field.number == 1) {
            AppendDoubles(field, value.bottomRange);
        } else if (field.number == 2) {
            value.bottomMaterials.push_back(ReadMaterial(field.bytes));
        }
    }
}

void ReadMedium(std::string_view bytes, SectionInput& value)
{
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            ReadSound(field.bytes, value.medium.soundSpeed);
        } else if (field.number == 2) {
            ReadBathymetry(field.bytes, value.medium.bathymetry);
        } else if (field.number == 3) {
            ReadBottom(field.bytes, value.medium);
        } else if (field.number == 4) {
            WireReader attenuation(field.bytes);
            WireField property;
            while (attenuation.Next(property)) {
                if (property.number == 1) {
                    value.solver.attenuationUnit = DecodeAttenuationUnit(property.scalar);
                } else if (property.number == 2) {
                    value.solver.absorptionModel = DecodeAbsorptionModel(property.scalar);
                }
            }
        } else if (field.number == 5) {
            WireReader boundaries(field.bytes);
            WireField property;
            while (boundaries.Next(property)) {
                if (property.number == 1) {
                    value.solver.surfaceBoundary = DecodeSurfaceBoundary(property.scalar);
                } else if (property.number == 2) {
                    value.solver.bottomBoundary = DecodeBottomBoundary(property.scalar);
                }
            }
            // HALF_SPACE 深度已在无分配预检中与实际声速末层精确核对；数值接口沿用同一准备规则。
        }
    }
}

void WriteInput(WireWriter& output, const SectionInput& value)
{
    output.Message(1, [&](WireWriter& nested) {
        WriteSource(nested, value.frequency, value.sourceDepth, ActualArray(value));
    });
    output.Message(2, [&](WireWriter& nested) { WriteMedium(nested, value); });
    output.Message(3, [&](WireWriter& nested) { WriteGridSpecification(nested, value.grid); });
    output.Message(4, [&](WireWriter& nested) { WriteSolver(nested, value.solver.settings); });
}

SectionInput ReadInput(std::string_view bytes)
{
    SectionInput value;
    WireReader reader(bytes);
    WireField field;
    while (reader.Next(field)) {
        if (field.number == 1) {
            auto source = ReadSource(field.bytes);
            value.frequency = source.frequency;
            value.sourceDepth = source.depth;
            value.solver.verticalArray.enabled = source.array.has_value();
            if (source.array) {
                value.solver.verticalArray.actual = std::move(*source.array);
            }
        } else if (field.number == 2) {
            ReadMedium(field.bytes, value);
        } else if (field.number == 3) {
            value.grid = ReadGridSpecification(field.bytes);
        } else if (field.number == 4) {
            value.solver.settings = ReadSolver(field.bytes);
        }
    }
    return value;
}

std::size_t TaskCapacity(const SectionTask& value)
{
    const auto& medium = value.input.medium;
    const auto doubles = medium.soundSpeed.range.capacity() + medium.soundSpeed.depth.capacity() +
                         medium.soundSpeed.speed.capacity() + medium.bathymetry.range.capacity() +
                         medium.bathymetry.waterDepth.capacity() + medium.bottomRange.capacity() +
                         value.input.solver.verticalArray.actual.elementDepths.capacity();
    return sizeof(value) + doubles * sizeof(double) + medium.bottomMaterials.capacity() * sizeof(BottomMaterial) +
           PreparationCapacity(value.preparation);
}

void CheckResult(const SectionResult& value)
{
    CheckKey(value.key);
    CheckSource(value.source);
    CheckSolver(value.effectiveSolver);
    CheckPreparation(value.preparation);
    CheckField(value.field);
    Require(
        value.field.data && !value.field.data->grid.depths.empty() && value.field.statistics.displayThreshold,
        "声学 v2 实际断面结果没有完整成功声场或显示统计"
    );
}

template <class TValue, class TRead, class TCheck, class TCapacity>
std::variant<TValue, SectionCodecFailure> DecodeSection(
    std::string_view bytes, const DecodeOptions& requested, const TRead& read, const TCheck& check,
    const TCapacity& capacity
)
{
    try {
        static_assert(std::is_same_v<TValue, SectionTask> || std::is_same_v<TValue, SectionResult>);
        constexpr bool kTask = std::is_same_v<TValue, SectionTask>;
        constexpr auto kBody = kTask ? 10U : 11U;
        constexpr auto kFrameLimit = kTask ? kMaxSectionMessageBytes : kMaxSectionResultBytes;
        constexpr auto kMemoryLimit = kTask ? kMaxSectionDecodePeakBytes : kMaxSectionResultDecodePeakBytes;
        const auto options = ResolveOptions(requested, kFrameLimit, kMemoryLimit);
        const auto receiveSize = options.receivedCapacity == 0 ? bytes.size() : options.receivedCapacity;
        const auto message = Preflight(bytes, kBody, options, sizeof(TValue));
        auto result = read(message);
        check(result);
        CheckPeak(receiveSize, capacity(result), options.memoryLimit);
        return result;
    } catch (const codec_detail::CapacityFailure& failure) {
        return SectionCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::length_error& failure) {
        return SectionCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::bad_alloc&) {
        return SectionCodecFailure{"内存不足", CodecFailureCode::kCapacity};
    } catch (const std::invalid_argument& failure) {
        return SectionCodecFailure{failure.what()};
    } catch (const std::runtime_error& failure) {
        return SectionCodecFailure{failure.what()};
    }
}
}  // namespace

std::variant<std::string, SectionCodecFailure> SectionCodec::EncodeTask(
    const SectionTask& value, std::size_t maximumSize
)
{
    try {
        RequireCapacity(maximumSize > 0 && maximumSize <= kMaxSectionMessageBytes, "声学 v2 任务发布预算无效");
        CheckKey(value.key);
        CheckInput(value.input);
        CheckPreparation(value.preparation);
        return Encode(maximumSize, [&](WireWriter& output) {
            output.UInt(1, 2);
            output.Message(10, [&](WireWriter& task) {
                task.Message(1, [&](WireWriter& key) { WriteKey(key, value.key); });
                task.Message(2, [&](WireWriter& input) { WriteInput(input, value.input); });
                task.Message(3, [&](WireWriter& preparation) { WritePreparation(preparation, value.preparation); });
            });
        });
    } catch (const codec_detail::CapacityFailure& failure) {
        return SectionCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::length_error& failure) {
        return SectionCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::bad_alloc&) {
        return SectionCodecFailure{"内存不足", CodecFailureCode::kCapacity};
    } catch (const std::invalid_argument& failure) {
        return SectionCodecFailure{failure.what()};
    } catch (const std::runtime_error& failure) {
        return SectionCodecFailure{failure.what()};
    }
}

std::variant<SectionTask, SectionCodecFailure> SectionCodec::DecodeTask(
    std::string_view bytes, const DecodeOptions& options
)
{
    return DecodeSection<SectionTask>(
        bytes, options,
        [](std::string_view message) {
            SectionTask value;
            WireReader reader(message);
            WireField field;
            while (reader.Next(field)) {
                if (field.number == 1) {
                    value.key = ReadKey(field.bytes);
                } else if (field.number == 2) {
                    value.input = ReadInput(field.bytes);
                } else if (field.number == 3) {
                    value.preparation = ReadPreparation(field.bytes);
                }
            }
            return value;
        },
        [](const SectionTask& value) {
            CheckKey(value.key);
            CheckInput(value.input);
            CheckPreparation(value.preparation);
        },
        TaskCapacity
    );
}

std::variant<std::string, SectionCodecFailure> SectionCodec::EncodeResult(
    const SectionResult& value, std::size_t maximumSize
)
{
    try {
        RequireCapacity(maximumSize > 0 && maximumSize <= kMaxSectionResultBytes, "声学 v2 结果发布预算无效");
        CheckResult(value);
        return Encode(maximumSize, [&](WireWriter& output) {
            output.UInt(1, 2);
            output.Message(11, [&](WireWriter& result) {
                result.Message(1, [&](WireWriter& key) { WriteKey(key, value.key); });
                result.Message(2, [&](WireWriter& source) { WriteSource(source, value.source); });
                result.Message(3, [&](WireWriter& solver) { WriteSolver(solver, value.effectiveSolver); });
                result.Message(4, [&](WireWriter& field) { WriteField(field, value.field); });
                result.Message(5, [&](WireWriter& preparation) { WritePreparation(preparation, value.preparation); });
            });
        });
    } catch (const codec_detail::CapacityFailure& failure) {
        return SectionCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::length_error& failure) {
        return SectionCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::bad_alloc&) {
        return SectionCodecFailure{"内存不足", CodecFailureCode::kCapacity};
    } catch (const std::invalid_argument& failure) {
        return SectionCodecFailure{failure.what()};
    } catch (const std::runtime_error& failure) {
        return SectionCodecFailure{failure.what()};
    }
}

std::variant<SectionResult, SectionCodecFailure> SectionCodec::DecodeResult(
    std::string_view bytes, const DecodeOptions& options
)
{
    return DecodeSection<SectionResult>(
        bytes, options,
        [](std::string_view message) {
            SectionResult value;
            WireReader reader(message);
            WireField field;
            while (reader.Next(field)) {
                if (field.number == 1) {
                    value.key = ReadKey(field.bytes);
                } else if (field.number == 2) {
                    value.source = ReadSource(field.bytes);
                } else if (field.number == 3) {
                    value.effectiveSolver = ReadSolver(field.bytes);
                } else if (field.number == 4) {
                    value.field = ReadField(field.bytes);
                } else if (field.number == 5) {
                    value.preparation = ReadPreparation(field.bytes);
                }
            }
            return value;
        },
        CheckResult,
        [](const SectionResult& value) {
            return sizeof(value) + SourceCapacity(value.source) + FieldCapacity(value.field) +
                   PreparationCapacity(value.preparation);
        }
    );
}
}  // namespace dcp::acoustic
