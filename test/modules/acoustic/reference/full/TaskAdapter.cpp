#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include "OriginalTrace.h"
#include "TaskClient.h"

TaskClient::TaskClient(const std::string& serverIp, const std::string& serverPort, const std::string& id)
    : ip(serverIp)
    , port(serverPort)
    , savePrePath(OriginalOutputRoot() + id + "/")
    , taskId(id)
{
}

TaskInfo TaskClient::getTaskInfo()
{
    const char* input = std::getenv("DCP_ORIGINAL_TASK_JSON");
    if (!input) {
        throw std::runtime_error("原参考任务 JSON 路径未配置");
    }
    std::ifstream stream(input);
    if (!stream) {
        throw std::runtime_error("原参考任务 JSON 无法读取");
    }
    TaskInfo task;
    task.id = taskId;
    task.parameters.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return task;
}

bool TaskClient::updateTask(const std::string&, const std::string&, const std::string&, int, const std::string&)
{
    return true;
}

bool TaskClient::uploadFile(const std::vector<std::string>&)
{
    return true;
}

bool TaskClient::sendTaskResult(const std::string&)
{
    return true;
}

bool TaskClient::createCoordination(const std::string&, const std::string&)
{
    return true;
}

void UploadFileRes(TaskClient, std::string) {}

void UploadFileRes(TaskClient, std::vector<std::string>) {}

void uploadRunningStatus(TaskClient, double progress, std::string message, std::string result)
{
    RecordProgress(progress, message, result);
}
