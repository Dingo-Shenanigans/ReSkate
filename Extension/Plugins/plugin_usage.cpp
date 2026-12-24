// Writes the plugins' costs to a CSV file beside ReSkate.log.
#include "plugin_usage.h"
#include "Engine/Core/Log/logging.h"
#include <fstream>

namespace dingosdk::plugin_usage {
std::filesystem::path write_csv() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    const auto path = logging::status().directory / std::format("plugins-{:04}{:02}{:02}-{:02}{:02}{:02}.csv", now.wYear, now.wMonth,
        now.wDay, now.wHour, now.wMinute, now.wSecond);
    std::ofstream file(path, std::ios::binary);
    file << csv(*latest());
    file.close();
    return file ? path : std::filesystem::path{};
}
}
