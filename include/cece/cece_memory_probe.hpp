/**
 * @file cece_memory_probe.hpp
 * @brief Resident and peak memory of this process, and a debug record that carries them.
 *
 * For diagnosing memory per MPI rank in a run (CECE#202). The numbers are the
 * kernel's: VmRSS (resident now) and VmHWM (the most ever resident) of
 * /proc/self/status, in KB. VmHWM never falls, so the difference of two
 * records' hwm is what a stretch of code added to the process's peak, and the
 * difference of their rss is what it left resident.
 *
 * A record is one line, written on every rank when the log level is debug
 * (cece_log_level.hpp) and costing nothing otherwise:
 *
 *   [MEM] <label> rss=<n> KB hwm=<n> KB t=<UTC time, ISO 8601 with milliseconds>
 *
 * The time is in the record because the logger adds none.
 */

#ifndef CECE_MEMORY_PROBE_HPP
#define CECE_MEMORY_PROBE_HPP

#include <istream>
#include <string>
#include <string_view>

namespace cece {

/// One reading. A value is -1 where it could not be read (no /proc, as on macOS).
struct MemorySample {
    long rss_kb = -1;  ///< VmRSS: resident now
    long hwm_kb = -1;  ///< VmHWM: the most ever resident
};

/// Read VmRSS and VmHWM from text in the format of /proc/self/status.
MemorySample ParseProcStatus(std::istream& status);

/// This process's reading, from /proc/self/status.
MemorySample SampleMemory();

/// The record's text for a reading: "[MEM] <label> rss=<n> KB hwm=<n> KB t=<iso_time>".
std::string FormatMemoryRecord(std::string_view label, const MemorySample& sample, std::string_view iso_time);

/// The current UTC time as YYYY-MM-DDTHH:MM:SS.mmmZ.
std::string UtcTimestamp();

/// Whether LogMemory would write: the logger's level is debug.
bool MemoryLoggingEnabled();

/**
 * @brief Write one [MEM] debug record for this rank. Does nothing, and reads
 *        nothing, unless the log level is debug.
 * @param label What the reading is of, e.g. "plan begin stream=CEDS_NO".
 */
void LogMemory(std::string_view label);

}  // namespace cece

#endif  // CECE_MEMORY_PROBE_HPP
