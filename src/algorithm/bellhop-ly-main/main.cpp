#include <iostream>
#include <Eigen/Dense>
#include <vector>
using Eigen::MatrixXd;
#include "test.h"


int main(int argc, char* argv[])
{   
    // 检查参数数量
    if (argc < 2) {
        std::cerr << "用法: " << argv[0] << " <文件名> [-json|-env]" << std::endl;
        return 1; // 返回错误码
    }
    // 获取输入的文件名
    std::string filename = argv[1];
    // 查找最后一个点号的位置
    size_t lastDotPos = filename.find_last_of('.');
    // 判断是否有后缀，并提取不带后缀的文件名
    std::string baseFilename; // 不带后缀的文件名
    std::string fileType;
    if (lastDotPos == std::string::npos || lastDotPos == 0 || lastDotPos == filename.length() - 1) {
        // 没有有效后缀，检查是否指定了输入类型
        if (argc < 3) {
            std::cerr << "错误: 没有后缀时需要指定输入类型 (-json 或 -env)" << std::endl;
            return 1;
        }
        baseFilename = filename;
        if (std::string(argv[2]) == "-json") {
            fileType = "json";
        } else if (std::string(argv[2]) == "-env") {
            fileType = "env";
        } else {
            std::cerr << "错误: 无效的输入类型，必须是 -json 或 -env" << std::endl;
            return 1;
        }
    } else {
        // 已有后缀，截取到点之前的部分
        baseFilename = filename.substr(0, lastDotPos);
        std::string extension = filename.substr(lastDotPos + 1);
        if (extension == "json") {
            fileType = "json";
        } else if (extension == "env") {
            fileType = "env";
        } else {
            std::cerr << "错误: 不支持的文件后缀，必须是 .json 或 .env" << std::endl;
            return 1;
        }
    }
    // 补充相应后缀用于读取文件
    std::string inputFilename;
    if (fileType == "json") {
        inputFilename = baseFilename + ".json";
    } else if (fileType == "env") {
        inputFilename = baseFilename + ".env";
    }
    // // 初始化接口并运行
    bhc_interface interface;
    if (fileType == "json") {
        interface.from_json(inputFilename); // 读取 JSON 文件
    } else if (fileType == "env") {
        // 假设存在 from_env 方法用于读取 .env 文件
        interface.from_env(inputFilename); 
    }
    int numThreads = interface.getNumThreads(); // 获取线程数
    ThreadPool threadPool(numThreads); // 实例化线程池
    interface.setThreadPool(threadPool); // 设置线程池
    interface.run(); // 运行
    // 导出结果，传入不带后缀的文件名
    interface.export_result(baseFilename);
    return 0;
}