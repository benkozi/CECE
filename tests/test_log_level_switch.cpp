// SPDX-License-Identifier: Apache-2.0
// CECE — Chemical Emissions Coupling Engine
// The run's log level from CECE_LOG_LEVEL and cece_data.debug_level (CECE#202).
//
// A coupled run cannot call SetLogLevel, so the level is read where every
// launch path passes: cece_run_log_setup. These tests pin
//  * the names and their precedence (the environment over the configuration),
//  * that an unset switch leaves the logger exactly as it was,
//  * that an unknown value is an error naming the variable, raised by the
//    resolver and never by cece_run_log_setup (which cannot report failure),
//  * that with debug on a CECE_LOG_DEBUG record actually reaches a sink.
// Record capture goes through helm/LOGS (CeceLogger::AddStreamSink).

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "cece/cece_log_level.hpp"
#include "cece/cece_logger.hpp"

extern "C" void cece_run_log_setup(const char* config_path, int path_len);

namespace cece {
namespace {

class LogLevelSwitchTest : public ::testing::Test {
   protected:
    void SetUp() override {
        saved_level_ = CeceLogger::GetInstance().GetLogLevel();
        if (const char* value = std::getenv(kLogLevelEnvVar)) {
            saved_env_ = value;
        }
        unsetenv(kLogLevelEnvVar);
        CeceLogger::GetInstance().SetLogLevel(LogLevel::INFO);
        capture_ = std::make_unique<std::ostringstream>();
        CeceLogger::GetInstance().AddStreamSink(*capture_);
    }

    void TearDown() override {
        CeceLogger::GetInstance().SetLogLevel(saved_level_);
        if (saved_env_.has_value()) {
            setenv(kLogLevelEnvVar, saved_env_->c_str(), 1);
        } else {
            unsetenv(kLogLevelEnvVar);
        }
        for (const std::string& path : files_) {
            std::remove(path.c_str());
        }
        // The capture stream stays alive: the logger keeps a pointer to it.
        leaked_.push_back(std::move(capture_));
    }

    /// A configuration file holding only cece_data.debug_level.
    std::string ConfigWithDebugLevel(int debug_level) {
        const std::string path = ::testing::TempDir() + "cece_log_level_switch_" + std::to_string(debug_level) + "_" +
                                 ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".yaml";
        std::ofstream file(path);
        file << "cece_data:\n  debug_level: " << debug_level << "\n";
        files_.push_back(path);
        return path;
    }

    bool Captured(const std::string& text) const {
        return capture_->str().find(text) != std::string::npos;
    }

    LogLevel saved_level_ = LogLevel::INFO;
    std::optional<std::string> saved_env_;
    std::vector<std::string> files_;
    std::unique_ptr<std::ostringstream> capture_;
    static inline std::vector<std::unique_ptr<std::ostringstream>> leaked_;
};

TEST_F(LogLevelSwitchTest, ParsesTheFourNamesInAnyCase) {
    EXPECT_EQ(ParseLogLevel("debug"), LogLevel::DEBUG);
    EXPECT_EQ(ParseLogLevel("INFO"), LogLevel::INFO);
    EXPECT_EQ(ParseLogLevel("Warning"), LogLevel::WARNING);
    EXPECT_EQ(ParseLogLevel(" error\n"), LogLevel::ERROR);
    EXPECT_EQ(ParseLogLevel("verbose"), std::nullopt);
    EXPECT_EQ(ParseLogLevel("1"), std::nullopt);
    EXPECT_EQ(ParseLogLevel(""), std::nullopt);
}

TEST_F(LogLevelSwitchTest, UnsetAsksForNothing) {
    EXPECT_EQ(ResolveLogLevel(nullptr, 0), std::nullopt);
    EXPECT_EQ(ResolveLogLevel("", 0), std::nullopt);
}

TEST_F(LogLevelSwitchTest, ConfigurationDebugLevelAboveZeroMeansDebug) {
    EXPECT_EQ(ResolveLogLevel(nullptr, 1), LogLevel::DEBUG);
    EXPECT_EQ(ResolveLogLevel(nullptr, 3), LogLevel::DEBUG);
    EXPECT_EQ(ResolveLogLevel(nullptr, -1), std::nullopt);
}

TEST_F(LogLevelSwitchTest, EnvironmentWinsOverConfiguration) {
    EXPECT_EQ(ResolveLogLevel("debug", 0), LogLevel::DEBUG);
    EXPECT_EQ(ResolveLogLevel("error", 1), LogLevel::ERROR);
    EXPECT_EQ(ResolveLogLevel("info", 1), LogLevel::INFO);
}

TEST_F(LogLevelSwitchTest, UnknownValueIsAnErrorNamingTheVariable) {
    try {
        ResolveLogLevel("verbose", 1);
        FAIL() << "an unknown level was accepted";
    } catch (const std::invalid_argument& error) {
        const std::string what = error.what();
        EXPECT_NE(what.find("CECE_LOG_LEVEL"), std::string::npos) << what;
        EXPECT_NE(what.find("verbose"), std::string::npos) << what;
    }
}

TEST_F(LogLevelSwitchTest, ApplyLeavesTheLoggerAloneWhenUnset) {
    CeceLogger::GetInstance().SetLogLevel(LogLevel::WARNING);
    EXPECT_EQ(ApplyLogLevel(0), std::nullopt);
    EXPECT_EQ(CeceLogger::GetInstance().GetLogLevel(), LogLevel::WARNING);
}

TEST_F(LogLevelSwitchTest, ApplyLeavesTheLoggerAloneOnAnUnknownValue) {
    setenv(kLogLevelEnvVar, "loud", 1);
    EXPECT_THROW(ApplyLogLevel(0), std::invalid_argument);
    EXPECT_EQ(CeceLogger::GetInstance().GetLogLevel(), LogLevel::INFO);
}

TEST_F(LogLevelSwitchTest, DebugRecordsAreDroppedByDefault) {
    const std::string config = ConfigWithDebugLevel(0);
    cece_run_log_setup(config.c_str(), 0);
    EXPECT_EQ(CeceLogger::GetInstance().GetLogLevel(), LogLevel::INFO);
    CECE_LOG_DEBUG("log-level-switch marker: default");
    EXPECT_FALSE(Captured("log-level-switch marker: default"));
}

TEST_F(LogLevelSwitchTest, EnvironmentTurnsDebugRecordsOnThroughTheRunLogSetup) {
    setenv(kLogLevelEnvVar, "DEBUG", 1);
    const std::string config = ConfigWithDebugLevel(0);
    cece_run_log_setup(config.c_str(), 0);
    EXPECT_EQ(CeceLogger::GetInstance().GetLogLevel(), LogLevel::DEBUG);
    CECE_LOG_DEBUG("log-level-switch marker: environment");
    EXPECT_TRUE(Captured("log-level-switch marker: environment"));
}

TEST_F(LogLevelSwitchTest, ConfigurationTurnsDebugRecordsOnThroughTheRunLogSetup) {
    const std::string config = ConfigWithDebugLevel(1);
    cece_run_log_setup(config.c_str(), 0);
    EXPECT_EQ(CeceLogger::GetInstance().GetLogLevel(), LogLevel::DEBUG);
    CECE_LOG_DEBUG("log-level-switch marker: configuration");
    EXPECT_TRUE(Captured("log-level-switch marker: configuration"));
}

TEST_F(LogLevelSwitchTest, EnvironmentQuietsAConfigurationThatAsksForDebug) {
    setenv(kLogLevelEnvVar, "error", 1);
    const std::string config = ConfigWithDebugLevel(1);
    cece_run_log_setup(config.c_str(), 0);
    EXPECT_EQ(CeceLogger::GetInstance().GetLogLevel(), LogLevel::ERROR);
    CECE_LOG_DEBUG("log-level-switch marker: quieted");
    EXPECT_FALSE(Captured("log-level-switch marker: quieted"));
}

TEST_F(LogLevelSwitchTest, RunLogSetupDoesNotThrowOnAnUnknownValue) {
    // The setup is called from Fortran and returns nothing: the error is
    // raised by ApplyLogLevel where the simulation is created.
    setenv(kLogLevelEnvVar, "loud", 1);
    const std::string config = ConfigWithDebugLevel(1);
    EXPECT_NO_THROW(cece_run_log_setup(config.c_str(), 0));
    EXPECT_EQ(CeceLogger::GetInstance().GetLogLevel(), LogLevel::INFO);
}

}  // namespace
}  // namespace cece
