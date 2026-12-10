/**
 * @file cece_memory_probe.cpp
 * @brief Resident and peak memory of this process, and a debug record that carries them.
 */

#include "cece/cece_memory_probe.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

#include "cece/cece_logger.hpp"

namespace cece {

namespace {

/// The integer after `key` on a "/proc/self/status" line ("VmRSS:    1234 kB"), or -1.
long ValueAfter(const std::string& line, std::string_view key) {
    if (line.compare(0, key.size(), key) != 0) {
        return -1;
    }
    std::istringstream rest(line.substr(key.size()));
    long value = -1;
    if (!(rest >> value) || value < 0) {
        return -1;
    }
    return value;
}

}  // namespace

MemorySample ParseProcStatus(std::istream& status) {
    MemorySample sample;
    std::string line;
    while (std::getline(status, line)) {
        if (const long rss = ValueAfter(line, "VmRSS:"); rss >= 0) {
            sample.rss_kb = rss;
        } else if (const long hwm = ValueAfter(line, "VmHWM:"); hwm >= 0) {
            sample.hwm_kb = hwm;
        }
    }
    return sample;
}

MemorySample SampleMemory() {
    std::ifstream status("/proc/self/status");
    if (!status.is_open()) {
        return MemorySample{};
    }
    return ParseProcStatus(status);
}

std::string FormatMemoryRecord(std::string_view label, const MemorySample& sample, std::string_view iso_time) {
    std::string record = "[MEM] ";
    record.append(label);
    record += " rss=" + std::to_string(sample.rss_kb) + " KB hwm=" + std::to_string(sample.hwm_kb) + " KB t=";
    record.append(iso_time);
    return record;
}

std::string UtcTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm utc{};
    gmtime_r(&seconds, &utc);
    char text[40];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min,
                  utc.tm_sec, static_cast<int>(millis));
    return text;
}

bool MemoryLoggingEnabled() {
    return CeceLogger::GetInstance().GetLogLevel() == LogLevel::DEBUG;
}

void LogMemory(std::string_view label) {
    if (!MemoryLoggingEnabled()) {
        return;
    }
    CeceLogger::GetInstance().LogDebug(FormatMemoryRecord(label, SampleMemory(), UtcTimestamp()));
}

}  // namespace cece
