// SPDX-License-Identifier: Apache-2.0
//
// The two driver settings that decide what AMIO keeps in memory between a
// stream's reads (ufs-community/CECE#202):
//
//   driver.amio_prefetch_depth          the records AMIO stages ahead of the
//                                       one being read, per stream variable;
//                                       0 turns look-ahead off
//   driver.amio_staging_max_idle_bytes  the storage AMIO keeps on staging
//                                       buffers nobody holds, per open file;
//                                       -1 (the default) keeps all, 0 frees a
//                                       buffer when its read is done
//
// With depth 1 a stream variable kept one window-sized record staged for the
// whole run, and a released buffer kept its storage: at real inventory sizes
// about 0.45 GiB on every rank. These tests hold the settings' parse in both
// parsers, the manifest CECE hands AMIO, the handle key, and a read of a real
// file through AMIO with look-ahead off and nothing kept idle.

#include <amio/amio.h>
#include <gtest/gtest.h>
#include <mpi.h>
#include <netcdf.h>
#include <unistd.h>

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "cece/cece_config.hpp"
#include "cece/cece_driver_facade.hpp"

namespace cece {

// Test-only access to the private YAML -> StreamConfig resolution and the
// manifest builder (the friend the facade declares for
// tests/test_stream_config_resolution.cpp).
struct StreamConfigTestAccess {
    static void Resolve(const std::filesystem::path& config_file, std::unordered_map<std::string, StreamConfig>& out_configs,
                        std::filesystem::path& out_gridspec_file) {
        CeceDriverOrchestrator::ResolveStreamConfigsFromFile(config_file, out_configs, out_gridspec_file);
    }
    static std::string Manifest(const StreamConfig& cfg) {
        return CeceDriverOrchestrator::BuildManifestContent(cfg, cfg.data_model);
    }
};

// Test-only access to the private HandleKey (the friend the facade declares
// for tests/test_handle_key_properties.cpp).
struct HandleKeyTestAccess {
    static std::string Key(const StreamConfig& cfg) {
        return CeceDriverOrchestrator::HandleKey(cfg);
    }
};

}  // namespace cece

namespace {

struct TempFile {
    std::string path;
    TempFile(const std::string& tag, const std::string& text)
        : path((std::filesystem::temp_directory_path() / ("cece_amio_memory_" + std::to_string(getpid()) + "_" + tag)).string()) {
        if (!text.empty()) std::ofstream(path) << text;
    }
    ~TempFile() {
        std::filesystem::remove(path);
    }
};

std::string yaml_with_driver(const std::string& driver_lines) {
    return "driver:\n" + driver_lines +
           "cece_data:\n"
           "  streams:\n"
           "    - name: \"S\"\n"
           "      file: \"/tmp/s.nc\"\n"
           "      variables:\n"
           "        - \"A\"\n"
           "        - \"B\"\n";
}

std::unordered_map<std::string, cece::StreamConfig> resolve(const std::string& driver_lines) {
    const TempFile fixture("resolve.yaml", yaml_with_driver(driver_lines));
    std::unordered_map<std::string, cece::StreamConfig> configs;
    std::filesystem::path gridspec;
    cece::StreamConfigTestAccess::Resolve(fixture.path, configs, gridspec);
    return configs;
}

std::string resolve_error(const std::string& driver_lines) {
    try {
        (void)resolve(driver_lines);
    } catch (const std::invalid_argument& error) {
        return error.what();
    }
    return "(accepted)";
}

std::string parse_config_error(const std::string& driver_lines) {
    const TempFile fixture("parse.yaml", "driver:\n" + driver_lines);
    try {
        (void)cece::ParseConfig(fixture.path);
    } catch (const std::invalid_argument& error) {
        return error.what();
    }
    return "(accepted)";
}

TEST(AmioReadMemorySettingsTest, ALookAheadDepthOfZeroIsAcceptedAndReachesTheManifest) {
    const auto configs = resolve("  amio_prefetch_depth: 0\n");
    ASSERT_EQ(configs.size(), 2U);
    for (const auto& entry : configs) {
        EXPECT_EQ(entry.second.amio_prefetch_depth, 0) << entry.first;
        EXPECT_NE(cece::StreamConfigTestAccess::Manifest(entry.second).find("prefetch:\n  depth: 0\n"), std::string::npos) << entry.first;
    }
    // The default is unchanged.
    for (const auto& entry : resolve("")) EXPECT_EQ(entry.second.amio_prefetch_depth, 2) << entry.first;
}

TEST(AmioReadMemorySettingsTest, ANegativeLookAheadDepthIsRejected) {
    EXPECT_EQ(resolve_error("  amio_prefetch_depth: -1\n"), "driver.amio_prefetch_depth must be >= 0; got -1.");
}

TEST(AmioReadMemorySettingsTest, TheIdleBoundDefaultsToKeepAllAndStaysOutOfTheManifest) {
    const auto configs = resolve("");
    ASSERT_EQ(configs.size(), 2U);
    for (const auto& entry : configs) {
        EXPECT_EQ(entry.second.amio_staging_max_idle_bytes, -1) << entry.first;
        EXPECT_EQ(cece::StreamConfigTestAccess::Manifest(entry.second).find("max_idle_bytes"), std::string::npos) << entry.first;
    }
    // -1 written out means the same.
    for (const auto& entry : resolve("  amio_staging_max_idle_bytes: -1\n")) {
        EXPECT_EQ(entry.second.amio_staging_max_idle_bytes, -1) << entry.first;
        EXPECT_EQ(cece::StreamConfigTestAccess::Manifest(entry.second).find("max_idle_bytes"), std::string::npos) << entry.first;
    }
}

TEST(AmioReadMemorySettingsTest, TheIdleBoundIsReadValidatedAndWrittenToTheManifest) {
    for (const int value : {0, 4194304}) {
        const auto configs = resolve("  amio_staging_max_idle_bytes: " + std::to_string(value) + "\n");
        ASSERT_EQ(configs.size(), 2U);
        for (const auto& entry : configs) {
            EXPECT_EQ(entry.second.amio_staging_max_idle_bytes, value) << entry.first;
            const std::string manifest = cece::StreamConfigTestAccess::Manifest(entry.second);
            // Inside the staging_pool block, after the slot ceiling.
            EXPECT_NE(manifest.find("  max_buffer_count: 64\n  max_idle_bytes: " + std::to_string(value) + "\nworker_pool:\n"), std::string::npos)
                << manifest;
        }
    }
    EXPECT_EQ(resolve_error("  amio_staging_max_idle_bytes: -2\n"),
              "driver.amio_staging_max_idle_bytes must be >= 0, or -1 to keep all idle staging storage; got -2.");
}

TEST(AmioReadMemorySettingsTest, TheIdleBoundIsPartOfTheHandleKey) {
    cece::StreamConfig a;
    a.input_file_path = "/tmp/s.nc";
    cece::StreamConfig b = a;
    EXPECT_EQ(cece::HandleKeyTestAccess::Key(a), cece::HandleKeyTestAccess::Key(b));
    b.amio_staging_max_idle_bytes = 0;
    // Two configs with different manifests never share an open AMIO handle.
    EXPECT_NE(cece::StreamConfigTestAccess::Manifest(a), cece::StreamConfigTestAccess::Manifest(b));
    EXPECT_NE(cece::HandleKeyTestAccess::Key(a), cece::HandleKeyTestAccess::Key(b));
}

TEST(AmioReadMemorySettingsTest, TheConfigParserReadsTheSameTwoSettings) {
    {
        const TempFile fixture("config.yaml", "driver:\n  amio_prefetch_depth: 0\n  amio_staging_max_idle_bytes: 0\n");
        const cece::CeceConfig parsed = cece::ParseConfig(fixture.path);
        EXPECT_EQ(parsed.driver_config.amio_prefetch_depth, 0);
        EXPECT_EQ(parsed.driver_config.amio_staging_max_idle_bytes, 0);
    }
    {
        const TempFile fixture("config.yaml", "driver:\n  timestep_seconds: 3600\n");
        const cece::CeceConfig parsed = cece::ParseConfig(fixture.path);
        EXPECT_EQ(parsed.driver_config.amio_prefetch_depth, 2);
        EXPECT_EQ(parsed.driver_config.amio_staging_max_idle_bytes, -1);
    }
    EXPECT_EQ(parse_config_error("  amio_prefetch_depth: -1\n"), "driver.amio_prefetch_depth must be >= 0; got -1.");
    EXPECT_EQ(parse_config_error("  amio_staging_max_idle_bytes: -2\n"),
              "driver.amio_staging_max_idle_bytes must be >= 0, or -1 to keep all idle staging storage; got -2.");
}

/// A file with variable `emis(time, lat, lon)`, 3 records of 8 x 16 floats; value = 100 * record + cell index.
bool write_three_records(const std::string& path) {
    int file_id = -1;
    bool ok = nc_create(path.c_str(), NC_CLOBBER | NC_NETCDF4, &file_id) == NC_NOERR;
    int dims[3] = {-1, -1, -1};
    int var = -1;
    if (ok) {
        ok = nc_def_dim(file_id, "time", NC_UNLIMITED, &dims[0]) == NC_NOERR && nc_def_dim(file_id, "lat", 8, &dims[1]) == NC_NOERR &&
             nc_def_dim(file_id, "lon", 16, &dims[2]) == NC_NOERR && nc_def_var(file_id, "emis", NC_FLOAT, 3, dims, &var) == NC_NOERR &&
             nc_enddef(file_id) == NC_NOERR;
    }
    if (ok) {
        std::vector<float> values(3 * 8 * 16);
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = static_cast<float>(100 * (i / 128) + (i % 128));
        const std::size_t start[3] = {0, 0, 0};
        const std::size_t count[3] = {3, 8, 16};
        ok = nc_put_vara_float(file_id, var, start, count, values.data()) == NC_NOERR;
    }
    if (file_id >= 0 && nc_close(file_id) != NC_NOERR) ok = false;
    return ok;
}

// The manifest CECE builds for look-ahead off and nothing kept idle is one AMIO
// accepts, and every record read through it, whole or as a row window, is the
// file's. This is the path a stream read takes (a worker thread fetches the
// record on demand; the view is released after the copy).
TEST(AmioReadMemorySettingsTest, AFileIsReadCorrectlyWithLookAheadOffAndNothingKeptIdle) {
    const TempFile file("records.nc", "");
    ASSERT_TRUE(write_three_records(file.path));

    cece::StreamConfig cfg;
    cfg.input_file_path = file.path;
    cfg.data_model = "enhanced";
    cfg.amio_worker_threads = 1;
    cfg.amio_staging_buffer_count = 2;
    cfg.amio_staging_buffer_capacity_bytes = 64;  // smaller than a record: the buffer grows to the read
    cfg.amio_prefetch_depth = 0;
    cfg.amio_staging_max_idle_bytes = 0;
    const std::string manifest = cece::StreamConfigTestAccess::Manifest(cfg);

    // As the driver opens an input file: serially, on this process alone.
    amio_set_parent_communicator(MPI_Comm_c2f(MPI_COMM_SELF));
    amio_core_handle core = nullptr;
    amio_dataset_handle dataset = nullptr;
    amio_status_t rc = amio_init_from_string(manifest.c_str(), "yaml", &core);
    ASSERT_EQ(rc, AMIO_OK) << amio_strerror(rc) << "\n" << manifest;
    rc = amio_open_dataset_from_string(core, manifest.c_str(), "yaml", AMIO_MODE_READ, &dataset);
    ASSERT_EQ(rc, AMIO_OK) << amio_strerror(rc) << "\n" << manifest;

    // Records out of order, twice over: nothing depends on a look-ahead window.
    for (const int record : {1, 0, 2, 2, 0}) {
        amio_view_handle view = nullptr;
        rc = amio_read(dataset, "emis", record, nullptr, &view);
        ASSERT_EQ(rc, AMIO_OK) << "record " << record << ": " << amio_strerror(rc);
        const void* data = nullptr;
        std::size_t bytes = 0;
        ASSERT_EQ(amio_view_data(view, &data, &bytes), AMIO_OK);
        ASSERT_EQ(bytes, 128U * sizeof(float));
        std::vector<float> values(128);
        std::memcpy(values.data(), data, bytes);
        for (std::size_t i = 0; i < values.size(); ++i) ASSERT_EQ(values[i], static_cast<float>(100 * record + static_cast<int>(i))) << record;
        EXPECT_EQ(amio_release_view(view), AMIO_OK);
    }

    // A window of rows 2..4 (the rows a rank's block needs) of record 1.
    amio_bbox_t bbox{};
    bbox.rank = 2;
    bbox.offsets[0] = 2;
    bbox.offsets[1] = 0;
    bbox.extents[0] = 3;
    bbox.extents[1] = 16;
    bbox.strides[0] = 1;
    bbox.strides[1] = 1;
    amio_view_handle view = nullptr;
    rc = amio_read(dataset, "emis", 1, &bbox, &view);
    ASSERT_EQ(rc, AMIO_OK) << amio_strerror(rc);
    const void* data = nullptr;
    std::size_t bytes = 0;
    ASSERT_EQ(amio_view_data(view, &data, &bytes), AMIO_OK);
    ASSERT_EQ(bytes, 48U * sizeof(float));
    std::vector<float> window(48);
    std::memcpy(window.data(), data, bytes);
    for (std::size_t i = 0; i < window.size(); ++i) ASSERT_EQ(window[i], static_cast<float>(100 + 32 + static_cast<int>(i)));
    EXPECT_EQ(amio_release_view(view), AMIO_OK);

    EXPECT_EQ(amio_close(dataset), AMIO_OK);
    EXPECT_EQ(amio_finalize(core), AMIO_OK);
}

}  // namespace
