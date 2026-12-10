// SPDX-License-Identifier: Apache-2.0
//
// The netCDF chunk cache a stream's file is opened with
// (ufs-community/CECE#202). netCDF gives every chunked variable of an open
// file a cache of the library's default size at open time, 64 MiB in common
// builds, and the driver keeps its files open: at real inventory sizes the
// filled caches were about 1 GiB resident on every rank. The driver now opens
// its files inside a NetcdfDefaultChunkCache scope sized by
// driver.netcdf_chunk_cache_bytes. These tests hold the scope's contract (the
// default is changed, a file opened inside takes it, the default is put back)
// and the setting's parse.

#include <gtest/gtest.h>
#include <netcdf.h>
#include <unistd.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "cece/cece_driver_facade.hpp"
#include "cece/cece_netcdf_chunk_cache.hpp"

namespace cece {

// Test-only access to the private YAML -> StreamConfig resolution (the friend
// the facade declares for tests/test_stream_config_resolution.cpp).
struct StreamConfigTestAccess {
    static void Resolve(const std::filesystem::path& config_file, std::unordered_map<std::string, StreamConfig>& out_configs,
                        std::filesystem::path& out_gridspec_file) {
        CeceDriverOrchestrator::ResolveStreamConfigsFromFile(config_file, out_configs, out_gridspec_file);
    }
};

}  // namespace cece

namespace {

using cece::io::NetcdfDefaultChunkCache;

/// netCDF's process-wide default chunk cache size right now.
std::size_t default_cache_bytes() {
    std::size_t bytes = 0;
    std::size_t slots = 0;
    float preemption = 0.0F;
    EXPECT_EQ(nc_get_chunk_cache(&bytes, &slots, &preemption), NC_NOERR);
    return bytes;
}

/// A file with one deflated variable in 16 KiB chunks, as an inventory's field is stored.
std::filesystem::path write_chunked_file(const std::string& tag) {
    const auto path = std::filesystem::temp_directory_path() / ("cece_chunk_cache_" + tag + "_" + std::to_string(getpid()) + ".nc");
    int file_id = -1;
    bool ok = nc_create(path.c_str(), NC_CLOBBER | NC_NETCDF4, &file_id) == NC_NOERR;
    int dims[3] = {-1, -1, -1};
    int var = -1;
    if (ok) {
        ok = nc_def_dim(file_id, "time", 2, &dims[0]) == NC_NOERR && nc_def_dim(file_id, "lat", 64, &dims[1]) == NC_NOERR &&
             nc_def_dim(file_id, "lon", 64, &dims[2]) == NC_NOERR;
    }
    if (ok) {
        const std::size_t chunks[3] = {1, 64, 64};
        ok = nc_def_var(file_id, "emis", NC_FLOAT, 3, dims, &var) == NC_NOERR && nc_def_var_chunking(file_id, var, NC_CHUNKED, chunks) == NC_NOERR &&
             nc_def_var_deflate(file_id, var, 0, 1, 1) == NC_NOERR && nc_enddef(file_id) == NC_NOERR;
    }
    if (ok) {
        const std::vector<float> values(2 * 64 * 64, 1.5F);
        ok = nc_put_var_float(file_id, var, values.data()) == NC_NOERR;
    }
    if (file_id >= 0 && nc_close(file_id) != NC_NOERR) ok = false;
    if (!ok) {
        std::filesystem::remove(path);
        return {};
    }
    return path;
}

/// The chunk cache size netCDF gave variable `emis` of a file it has just opened; 0 on any error.
std::size_t cache_bytes_of_opened_variable(const std::filesystem::path& path) {
    int file_id = -1;
    if (nc_open(path.c_str(), NC_NOWRITE, &file_id) != NC_NOERR) return 0;
    int var = -1;
    std::size_t bytes = 0;
    std::size_t slots = 0;
    float preemption = 0.0F;
    const bool ok = nc_inq_varid(file_id, "emis", &var) == NC_NOERR && nc_get_var_chunk_cache(file_id, var, &bytes, &slots, &preemption) == NC_NOERR;
    (void)nc_close(file_id);
    return ok ? bytes : 0;
}

struct TempYaml {
    std::string path;
    explicit TempYaml(const std::string& text)
        : path((std::filesystem::temp_directory_path() / ("cece_chunk_cache_" + std::to_string(getpid()) + ".yaml")).string()) {
        std::ofstream(path) << text;
    }
    ~TempYaml() {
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

TEST(NetcdfChunkCacheTest, TheScopeSetsTheDefaultAndPutsItBack) {
    const std::size_t before = default_cache_bytes();
    ASSERT_NE(before, 123456U);
    {
        const NetcdfDefaultChunkCache scope(123456);
        EXPECT_TRUE(scope.active());
        EXPECT_EQ(scope.previous_bytes(), before);
        EXPECT_EQ(default_cache_bytes(), 123456U);
    }
    EXPECT_EQ(default_cache_bytes(), before);
}

TEST(NetcdfChunkCacheTest, ZeroIsASizeAndANegativeValueChangesNothing) {
    const std::size_t before = default_cache_bytes();
    {
        const NetcdfDefaultChunkCache scope(0);
        EXPECT_TRUE(scope.active());
        EXPECT_EQ(default_cache_bytes(), 0U);
    }
    EXPECT_EQ(default_cache_bytes(), before);
    {
        const NetcdfDefaultChunkCache scope(cece::io::kKeepNetcdfChunkCache);
        EXPECT_FALSE(scope.active());
        EXPECT_EQ(default_cache_bytes(), before);
    }
    EXPECT_EQ(default_cache_bytes(), before);
}

TEST(NetcdfChunkCacheTest, AFileOpenedInsideTheScopeTakesItsCacheAndALaterFileDoesNot) {
    const auto path = write_chunked_file("open");
    ASSERT_FALSE(path.empty());
    const std::size_t library_default = cache_bytes_of_opened_variable(path);
    ASSERT_GT(library_default, 65536U) << "netCDF's default chunk cache is expected to be larger than the test's";
    {
        const NetcdfDefaultChunkCache scope(65536);
        EXPECT_EQ(cache_bytes_of_opened_variable(path), 65536U);
    }
    EXPECT_EQ(cache_bytes_of_opened_variable(path), library_default);
    std::filesystem::remove(path);
}

TEST(NetcdfChunkCacheTest, TheDriverSettingDefaultsToOneMebibyteOnEveryStreamVariable) {
    const TempYaml fixture(yaml_with_driver("  amio_prefetch_depth: 1\n"));
    std::unordered_map<std::string, cece::StreamConfig> configs;
    std::filesystem::path gridspec;
    cece::StreamConfigTestAccess::Resolve(fixture.path, configs, gridspec);
    ASSERT_EQ(configs.size(), 2U);
    EXPECT_EQ(cece::io::kDefaultNetcdfChunkCacheBytes, 1048576);
    for (const auto& entry : configs) EXPECT_EQ(entry.second.netcdf_chunk_cache_bytes, 1048576) << entry.first;
}

TEST(NetcdfChunkCacheTest, TheDriverSettingIsReadAndValidated) {
    for (const int value : {0, 4096, -1}) {
        const TempYaml fixture(yaml_with_driver("  netcdf_chunk_cache_bytes: " + std::to_string(value) + "\n"));
        std::unordered_map<std::string, cece::StreamConfig> configs;
        std::filesystem::path gridspec;
        cece::StreamConfigTestAccess::Resolve(fixture.path, configs, gridspec);
        ASSERT_EQ(configs.size(), 2U);
        for (const auto& entry : configs) EXPECT_EQ(entry.second.netcdf_chunk_cache_bytes, value) << entry.first;
    }
    const TempYaml invalid(yaml_with_driver("  netcdf_chunk_cache_bytes: -2\n"));
    std::unordered_map<std::string, cece::StreamConfig> configs;
    std::filesystem::path gridspec;
    EXPECT_THROW(cece::StreamConfigTestAccess::Resolve(invalid.path, configs, gridspec), std::invalid_argument);
}

}  // namespace
