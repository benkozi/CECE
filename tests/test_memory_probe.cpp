// SPDX-License-Identifier: Apache-2.0
// CECE — Chemical Emissions Coupling Engine
// The memory probe and its [MEM] debug record (CECE#202).
//
// The probe reads the kernel's VmRSS (resident now) and VmHWM (the most ever
// resident). The tests pin the parsing, the record's text, that a record is
// written only at the debug level, and, on Linux, the property the probe
// exists for: memory taken and given back shows in hwm and not in rss.
// Record capture goes through helm/LOGS (CeceLogger::AddStreamSink).

#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "cece/cece_logger.hpp"
#include "cece/cece_memory_probe.hpp"

namespace cece {
namespace {

constexpr long kBlockKb = 128L * 1024L;

class MemoryProbeTest : public ::testing::Test {
   protected:
    void SetUp() override {
        saved_level_ = CeceLogger::GetInstance().GetLogLevel();
        capture_ = std::make_unique<std::ostringstream>();
        CeceLogger::GetInstance().AddStreamSink(*capture_);
    }

    void TearDown() override {
        CeceLogger::GetInstance().SetLogLevel(saved_level_);
        // The capture stream stays alive: the logger keeps a pointer to it.
        leaked_.push_back(std::move(capture_));
    }

    LogLevel saved_level_ = LogLevel::INFO;
    std::unique_ptr<std::ostringstream> capture_;
    static inline std::vector<std::unique_ptr<std::ostringstream>> leaked_;
};

TEST_F(MemoryProbeTest, ParsesResidentAndPeakFromProcStatusText) {
    std::istringstream status(
        "Name:\tfv3.exe\n"
        "VmPeak:\t 6105408 kB\n"
        "VmSize:\t 5970000 kB\n"
        "VmHWM:\t 2385684 kB\n"
        "VmRSS:\t 1217536 kB\n"
        "RssAnon:\t 1100000 kB\n"
        "Threads:\t1\n");
    const MemorySample sample = ParseProcStatus(status);
    EXPECT_EQ(sample.rss_kb, 1217536);
    EXPECT_EQ(sample.hwm_kb, 2385684);
}

TEST_F(MemoryProbeTest, MissingLinesReadAsMinusOne) {
    std::istringstream status("Name:\tfv3.exe\nThreads:\t1\nVmRSS:\tnot-a-number kB\n");
    const MemorySample sample = ParseProcStatus(status);
    EXPECT_EQ(sample.rss_kb, -1);
    EXPECT_EQ(sample.hwm_kb, -1);
}

TEST_F(MemoryProbeTest, RecordTextIsFixed) {
    const MemorySample sample{1217536, 2385684};
    EXPECT_EQ(FormatMemoryRecord("plan end stream=CEDS_NO src=3600x1800", sample, "2026-12-08T15:04:05.678Z"),
              "[MEM] plan end stream=CEDS_NO src=3600x1800 rss=1217536 KB hwm=2385684 KB t=2026-12-08T15:04:05.678Z");
}

TEST_F(MemoryProbeTest, TimestampIsUtcIso8601WithMilliseconds) {
    const std::regex shape(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3}Z$)");
    EXPECT_TRUE(std::regex_match(UtcTimestamp(), shape)) << UtcTimestamp();
}

TEST_F(MemoryProbeTest, NoRecordBelowTheDebugLevel) {
    CeceLogger::GetInstance().SetLogLevel(LogLevel::INFO);
    EXPECT_FALSE(MemoryLoggingEnabled());
    LogMemory("memory-probe marker: quiet");
    EXPECT_EQ(capture_->str().find("[MEM]"), std::string::npos) << capture_->str();
}

TEST_F(MemoryProbeTest, OneRecordAtTheDebugLevel) {
    CeceLogger::GetInstance().SetLogLevel(LogLevel::DEBUG);
    EXPECT_TRUE(MemoryLoggingEnabled());
    LogMemory("memory-probe marker: loud");
    const std::string text = capture_->str();
    const std::regex record(R"(\[MEM\] memory-probe marker: loud rss=-?[0-9]+ KB hwm=-?[0-9]+ KB t=[0-9T:.\-]+Z)");
    EXPECT_TRUE(std::regex_search(text, record)) << text;
}

#ifdef __linux__

TEST_F(MemoryProbeTest, ReadsThisProcessOnLinux) {
    const MemorySample sample = SampleMemory();
    EXPECT_GT(sample.rss_kb, 0);
    EXPECT_GE(sample.hwm_kb, sample.rss_kb);
}

// What the probe is for: a block that is taken and given back raises the
// peak and leaves the resident figure where it was. An end-of-run reading of
// resident memory misses it; the two records around it do not.
TEST_F(MemoryProbeTest, ATransientBlockShowsInPeakAndNotInResident) {
    const MemorySample before = SampleMemory();
    MemorySample held;
    {
        std::vector<char> block(static_cast<std::size_t>(kBlockKb) * 1024U, 0);
        volatile char* bytes = block.data();
        for (std::size_t offset = 0; offset < block.size(); offset += 4096U) {
            bytes[offset] = 1;
        }
        held = SampleMemory();
        EXPECT_GE(held.rss_kb - before.rss_kb, kBlockKb * 9 / 10);
        EXPECT_GE(held.hwm_kb, held.rss_kb);
    }
    const MemorySample after = SampleMemory();
    EXPECT_GE(after.hwm_kb, held.hwm_kb);
    EXPECT_LE(after.rss_kb, held.rss_kb - kBlockKb * 9 / 10);
    EXPECT_GE(after.hwm_kb - after.rss_kb, kBlockKb * 9 / 10);
}

#else

TEST_F(MemoryProbeTest, ReadsMinusOneWithoutProc) {
    const MemorySample sample = SampleMemory();
    EXPECT_EQ(sample.rss_kb, -1);
    EXPECT_EQ(sample.hwm_kb, -1);
}

#endif

}  // namespace
}  // namespace cece
