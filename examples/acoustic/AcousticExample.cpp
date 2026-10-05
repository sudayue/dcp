#include <iostream>
#include <string>
#include <variant>

#include <dcp/acoustic/AcousticClient.h>

int main(int argc, char** argv)
{
    if (argc != 4) {
        std::cerr << "用法：acoustic_example http://127.0.0.1:8710 声速文件 地形文件\n";
        return 2;
    }
    dcp::acoustic::ClientOptions options;
    options.endpoint = argv[1];
    dcp::acoustic::TlRequest request;
    request.calculation.longitudeDeg = 150.0;
    request.calculation.latitudeDeg = 30.0;
    request.calculation.frequencyHz = 500.0;
    request.calculation.sources = dcp::acoustic::SingleSource{100.0};
    request.calculation.bearingsDeg = {90.0};
    request.calculation.maxRangeM = 5000.0;
    request.calculation.rangeStepM = 500.0;
    request.calculation.depthStepM = 200.0;
    request.environment.soundSpeed.path = argv[2];
    request.environment.soundSpeed.datasetId = "selected-sound-speed";
    request.environment.bathymetry.path = argv[3];
    request.environment.bathymetry.datasetId = "selected-bathymetry";
    // 示例底质须根据实际场景替换；接口不会提供隐式默认底质。
    request.environment.bottomMaterials = {{1600.0, 0.5, 0.0, 0.0, 1.8}};
    dcp::acoustic::AcousticClient client(options);
    const auto outcome = client.Calculate(request);
    if (const auto* failure = std::get_if<dcp::acoustic::CalculationError>(&outcome)) {
        std::cerr << failure->message << '\n';
        return 1;
    }
    const auto& section = std::get<dcp::acoustic::TlResult>(outcome).sections.front();
    std::cout << "完成：" << section.depthM.size() << " 深度点 × " << section.rangeM.size()
              << " 距离点，最小 TL=" << section.minTlDb << " dB\n";
    return 0;
}
