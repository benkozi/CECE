/**
 * @file cece_log_level.cpp
 * @brief The run's log level, from the environment and the configuration.
 */

#include "cece/cece_log_level.hpp"

#include <cctype>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace cece {

std::optional<LogLevel> ParseLogLevel(std::string_view name) {
    std::string lowered;
    lowered.reserve(name.size());
    for (const char ch : name) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            continue;
        }
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (lowered == "debug") return LogLevel::DEBUG;
    if (lowered == "info") return LogLevel::INFO;
    if (lowered == "warning") return LogLevel::WARNING;
    if (lowered == "error") return LogLevel::ERROR;
    return std::nullopt;
}

std::optional<LogLevel> ResolveLogLevel(const char* env_value, int config_debug_level) {
    if (env_value != nullptr && env_value[0] != '\0') {
        const std::optional<LogLevel> level = ParseLogLevel(env_value);
        if (!level.has_value()) {
            throw std::invalid_argument(std::string(kLogLevelEnvVar) + "='" + env_value +
                                        "' is not a log level; use debug, info, warning or error (or unset it)");
        }
        return level;
    }
    if (config_debug_level > 0) {
        return LogLevel::DEBUG;
    }
    return std::nullopt;
}

std::optional<LogLevel> ApplyLogLevel(int config_debug_level) {
    const std::optional<LogLevel> level = ResolveLogLevel(std::getenv(kLogLevelEnvVar), config_debug_level);
    if (level.has_value()) {
        CeceLogger::GetInstance().SetLogLevel(*level);
    }
    return level;
}

}  // namespace cece
