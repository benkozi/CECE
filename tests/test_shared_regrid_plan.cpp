// SPDX-License-Identifier: Apache-2.0
//
// One regrid plan for streams whose files carry the same source grid
// (ufs-community/CECE#202). A plan used to be cached per file, so twelve
// inventories on one 0.1 degree grid built twelve identical plans on every
// rank. build_regrid_plan now takes a cache keyed by what a plan is computed
// from, without the file's name, and returns a copy of a published plan on a
// hit. These tests hold the contract: what is shared, what is not, and that a
// shared plan refers to the same weight arrays as the plan it came from.

#include <amio/amio.h>
#include <gtest/gtest.h>
#include <mpi.h>
#include <netcdf.h>
#include <unistd.h>

#include <Kokkos_Core.hpp>
#include <filesystem>
#include <string>
#include <vector>

#include "cece/cece_grid_geometry.hpp"
#include "cece/cece_regridder_utils.hpp"

extern "C" void amio_set_parent_communicator(MPI_Fint comm);

namespace {

constexpr int kSourceNx = 72;  // 5 degree cells
constexpr int kSourceNy = 36;
constexpr int kBlockNx = 6;  // a 3 degree host block, corners 10..28 E, 20..32 N
constexpr int kBlockNy = 4;

/// A global rectilinear inventory with 1-D `lon`/`lat` centers and no bounds, as the
/// HTAP, CEDS, QFED and MEGAN files are; `lat_scale` moves every latitude center.
std::filesystem::path write_inventory(const std::string& tag, double lat_scale = 1.0) {
    const auto path = std::filesystem::temp_directory_path() / ("cece_shared_plan_" + tag + "_" + std::to_string(getpid()) + ".nc");
    int file_id = -1;
    bool ok = nc_create(path.c_str(), NC_CLOBBER | NC_NETCDF4, &file_id) == NC_NOERR;
    int lon_dim = -1, lat_dim = -1, lon_var = -1, lat_var = -1;
    if (ok) ok = nc_def_dim(file_id, "lon", kSourceNx, &lon_dim) == NC_NOERR && nc_def_dim(file_id, "lat", kSourceNy, &lat_dim) == NC_NOERR;
    if (ok) {
        ok = nc_def_var(file_id, "lon", NC_DOUBLE, 1, &lon_dim, &lon_var) == NC_NOERR &&
             nc_def_var(file_id, "lat", NC_DOUBLE, 1, &lat_dim, &lat_var) == NC_NOERR &&
             nc_put_att_text(file_id, lon_var, "units", sizeof("degrees_east") - 1, "degrees_east") == NC_NOERR &&
             nc_put_att_text(file_id, lat_var, "units", sizeof("degrees_north") - 1, "degrees_north") == NC_NOERR && nc_enddef(file_id) == NC_NOERR;
    }
    if (ok) {
        std::vector<double> lon(kSourceNx), lat(kSourceNy);
        for (int i = 0; i < kSourceNx; ++i) lon[i] = (i + 0.5) * (360.0 / kSourceNx);
        for (int j = 0; j < kSourceNy; ++j) lat[j] = (-90.0 + (j + 0.5) * (180.0 / kSourceNy)) * lat_scale;
        ok = nc_put_var_double(file_id, lon_var, lon.data()) == NC_NOERR && nc_put_var_double(file_id, lat_var, lat.data()) == NC_NOERR;
    }
    if (file_id >= 0 && nc_close(file_id) != NC_NOERR) ok = false;
    if (!ok) {
        std::filesystem::remove(path);
        return {};
    }
    return path;
}

/// One inventory file open through AMIO, as the driver opens a stream's file.
struct Inventory {
    std::filesystem::path path;
    amio_core_handle core{nullptr};
    amio_dataset_handle dataset{nullptr};

    explicit Inventory(const std::string& tag, double lat_scale = 1.0) : path(write_inventory(tag, lat_scale)) {
        if (path.empty()) return;
        const auto manifest = std::string("backend: netcdf4\npath: ") + path.string() +
                              "\ndata_model: enhanced\nstaging_pool:\n  buffer_count: 2\n  buffer_capacity_bytes: 1048576\nworker_pool:\n"
                              "  threads: 1\nprefetch:\n  depth: 1\n  read_timeout_s: 30\nstaging_timeout_ms: 30000\n";
        amio_set_parent_communicator(MPI_Comm_c2f(MPI_COMM_SELF));
        if (amio_init_from_string(manifest.c_str(), "yaml", &core) != AMIO_OK) return;
        if (amio_open_dataset_from_string(core, manifest.c_str(), "yaml", AMIO_MODE_READ, &dataset) != AMIO_OK) {
            amio_finalize(core);
            core = nullptr;
            dataset = nullptr;
        }
    }
    ~Inventory() {
        if (dataset) amio_close_dataset(dataset);
        if (core) amio_finalize(core);
        if (!path.empty()) std::filesystem::remove(path);
    }
    Inventory(const Inventory&) = delete;
    Inventory& operator=(const Inventory&) = delete;
};

/// The destination the weather-model coupling gives CECE: one host block with its true corners.
struct Block {
    std::vector<double> lon, lat, corner_lon, corner_lat;
    explicit Block(double west = 10.0) {
        for (int i = 0; i < kBlockNx; ++i) lon.push_back(west + 1.5 + 3.0 * i);
        for (int j = 0; j < kBlockNy; ++j) lat.push_back(21.5 + 3.0 * j);
        for (int j = 0; j <= kBlockNy; ++j) {
            for (int i = 0; i <= kBlockNx; ++i) {
                corner_lon.push_back(west + 3.0 * i);
                corner_lat.push_back(20.0 + 3.0 * j);
            }
        }
    }
};

cece::io::GeometrySettings midpoint_source() {
    cece::io::GeometrySettings settings;
    settings.reconstruction = cece::io::ReconstructionModel::RectilinearMidpoint;
    return settings;
}

/// build_regrid_plan as the driver calls it for a host block.
bool build(const Inventory& inventory, const Block& block, const std::string& method, cece::io::RegridPlan& plan,
           cece::io::SharedRegridPlans* shared) {
    return cece::io::build_regrid_plan(inventory.dataset, kBlockNx, kBlockNy, block.lon, block.lat, method, 0, kBlockNy, "", "", plan,
                                       midpoint_source(), {}, &block.corner_lon, &block.corner_lat, shared);
}

std::vector<double> apply(const cece::io::RegridPlan& plan) {
    std::vector<double> source(static_cast<std::size_t>(kSourceNx) * kSourceNy);
    for (std::size_t k = 0; k < source.size(); ++k) source[k] = 1.0 + 0.001 * static_cast<double>(k % 97);
    std::vector<double> mapped;
    EXPECT_TRUE(cece::io::apply_regrid_plan(plan, 0, false, source.data(), kSourceNx, kSourceNy, kBlockNx, mapped));
    return mapped;
}

}  // namespace

TEST(SharedRegridPlanTest, KeyIgnoresNothingButTheFile) {
    cece::io::GridGeometry source;
    source.nx = 4;
    source.ny = 2;
    source.revision = 1234;
    const auto settings = midpoint_source();
    const auto key = cece::io::shared_regrid_plan_key(source, settings, "consd", 0, 8, "destination");
    EXPECT_EQ(key, cece::io::shared_regrid_plan_key(source, settings, "consd", 0, 8, "destination"));

    auto other = source;
    other.revision = 1235;
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(other, settings, "consd", 0, 8, "destination"));
    other = source;
    other.nx = 8;
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(other, settings, "consd", 0, 8, "destination"));
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, settings, "nn", 0, 8, "destination"));
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, settings, "consd", 1, 8, "destination"));
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, settings, "consd", 0, 7, "destination"));
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, settings, "consd", 0, 8, "another destination"));

    auto changed = settings;
    changed.reconstruction = cece::io::ReconstructionModel::None;
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, changed, "consd", 0, 8, "destination"));
    changed = settings;
    changed.gridspec_file = "grid_spec.nc";
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, changed, "consd", 0, 8, "destination"));
    changed = settings;
    changed.longitude_variable = "longitude";
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, changed, "consd", 0, 8, "destination"));
    changed = settings;
    changed.same_order_declared = true;
    EXPECT_NE(key, cece::io::shared_regrid_plan_key(source, changed, "consd", 0, 8, "destination"));
}

TEST(SharedRegridPlanTest, DestinationFingerprintTracksCentersCornersGridspecAndSettings) {
    const Block block;
    const cece::io::GeometrySettings settings;
    const auto fingerprint =
        cece::io::regrid_destination_fingerprint(kBlockNx, kBlockNy, block.lon, block.lat, "", settings, &block.corner_lon, &block.corner_lat);
    EXPECT_EQ(fingerprint,
              cece::io::regrid_destination_fingerprint(kBlockNx, kBlockNy, block.lon, block.lat, "", settings, &block.corner_lon, &block.corner_lat));

    const Block moved(13.0);
    EXPECT_NE(fingerprint,
              cece::io::regrid_destination_fingerprint(kBlockNx, kBlockNy, moved.lon, moved.lat, "", settings, &moved.corner_lon, &moved.corner_lat));
    // The same centers with other corners: another destination.
    EXPECT_NE(fingerprint,
              cece::io::regrid_destination_fingerprint(kBlockNx, kBlockNy, block.lon, block.lat, "", settings, &moved.corner_lon, &block.corner_lat));
    EXPECT_NE(fingerprint, cece::io::regrid_destination_fingerprint(kBlockNx, kBlockNy, block.lon, block.lat, "", settings, nullptr, nullptr));
    EXPECT_NE(fingerprint, cece::io::regrid_destination_fingerprint(kBlockNx, kBlockNy, block.lon, block.lat, "grid_spec.nc", settings,
                                                                    &block.corner_lon, &block.corner_lat));
    auto changed = settings;
    changed.reconstruction = cece::io::ReconstructionModel::RectilinearMidpoint;
    EXPECT_NE(fingerprint,
              cece::io::regrid_destination_fingerprint(kBlockNx, kBlockNy, block.lon, block.lat, "", changed, &block.corner_lon, &block.corner_lat));
}

TEST(SharedRegridPlanTest, PublishRefusesAnEmptyKeyAndAnUnbuiltPlan) {
    cece::io::SharedRegridPlans shared;
    cece::io::RegridPlan plan;
    EXPECT_FALSE(cece::io::publish_shared_regrid_plan(shared, "key", plan));
    plan.built = true;
    EXPECT_FALSE(cece::io::publish_shared_regrid_plan(shared, "", plan));
    EXPECT_TRUE(shared.plans.empty());
    EXPECT_TRUE(cece::io::publish_shared_regrid_plan(shared, "key", plan));
    EXPECT_EQ(shared.plans.size(), 1u);
}

// The case of the issue: a second file with the same grid takes the first file's plan.
TEST(SharedRegridPlanTest, SecondFileOnTheSameGridReusesThePublishedPlan) {
    const Inventory first("first"), second("second");
    ASSERT_TRUE(first.dataset && second.dataset) << "could not write or open the inventory files";
    const Block block;
    cece::io::SharedRegridPlans shared;

    cece::io::RegridPlan first_plan;
    ASSERT_TRUE(build(first, block, "consd", first_plan, &shared));
    EXPECT_FALSE(shared.last_reused);
    ASSERT_FALSE(shared.last_key.empty());
    EXPECT_EQ(shared.last_key.find(first.path.filename().string()), std::string::npos) << "the shared key must not name the file";
    ASSERT_GT(first_plan.matrix.nnz(), 0u);
    const std::string first_key = shared.last_key;
    ASSERT_TRUE(cece::io::publish_shared_regrid_plan(shared, first_key, first_plan));

    cece::io::RegridPlan second_plan;
    ASSERT_TRUE(build(second, block, "consd", second_plan, &shared));
    EXPECT_EQ(shared.last_key, first_key);
    EXPECT_TRUE(shared.last_reused) << "the second file carries the same grid: its plan must be the published one";
    ASSERT_TRUE(second_plan.built);
    EXPECT_EQ(second_plan.file_nx, kSourceNx);
    EXPECT_EQ(second_plan.file_ny, kSourceNy);
    EXPECT_EQ(second_plan.src_j0, first_plan.src_j0);
    EXPECT_EQ(second_plan.src_rows, first_plan.src_rows);
    EXPECT_EQ(second_plan.source_geometry_revision, first_plan.source_geometry_revision);
    ASSERT_EQ(second_plan.matrix.nnz(), first_plan.matrix.nnz());
    // The same arrays, not equal ones: this is the memory the change saves.
    EXPECT_EQ(second_plan.matrix.csr_values().data(), first_plan.matrix.csr_values().data());
    EXPECT_EQ(second_plan.matrix.col_idx().data(), first_plan.matrix.col_idx().data());
    EXPECT_EQ(apply(second_plan), apply(first_plan));
}

// Publication is the owner's decision (the driver publishes after every rank accepted its plan).
TEST(SharedRegridPlanTest, NothingIsReusedBeforeAPlanIsPublished) {
    const Inventory first("unpublished_first"), second("unpublished_second");
    ASSERT_TRUE(first.dataset && second.dataset);
    const Block block;
    cece::io::SharedRegridPlans shared;
    cece::io::RegridPlan first_plan, second_plan;
    ASSERT_TRUE(build(first, block, "consd", first_plan, &shared));
    ASSERT_TRUE(build(second, block, "consd", second_plan, &shared));
    EXPECT_FALSE(shared.last_reused);
    EXPECT_TRUE(shared.plans.empty());
    EXPECT_NE(second_plan.matrix.csr_values().data(), first_plan.matrix.csr_values().data());
}

TEST(SharedRegridPlanTest, AnotherGridMethodDestinationOrTagIsNotReused) {
    const Inventory first("mismatch_first"), same("mismatch_same"), scaled("mismatch_scaled", 0.99);
    ASSERT_TRUE(first.dataset && same.dataset && scaled.dataset);
    const Block block;
    cece::io::SharedRegridPlans shared;
    cece::io::RegridPlan first_plan;
    ASSERT_TRUE(build(first, block, "consd", first_plan, &shared));
    const std::string first_key = shared.last_key;
    ASSERT_TRUE(cece::io::publish_shared_regrid_plan(shared, first_key, first_plan));

    cece::io::RegridPlan plan;
    // The same dimensions, other latitudes.
    ASSERT_TRUE(build(scaled, block, "consd", plan, &shared));
    EXPECT_FALSE(shared.last_reused);
    EXPECT_NE(shared.last_key, first_key);
    // The same grid, another method.
    ASSERT_TRUE(build(same, block, "nn", plan, &shared));
    EXPECT_FALSE(shared.last_reused);
    EXPECT_NE(shared.last_key, first_key);
    // The same grid and method, another block.
    const Block moved(13.0);
    ASSERT_TRUE(build(same, moved, "consd", plan, &shared));
    EXPECT_FALSE(shared.last_reused);
    EXPECT_NE(shared.last_key, first_key);
    // The same call under another destination tag (the driver's destination revision).
    shared.destination_tag = "another destination revision";
    ASSERT_TRUE(build(same, block, "consd", plan, &shared));
    EXPECT_FALSE(shared.last_reused);
    EXPECT_NE(shared.last_key, first_key);
}

// Without a cache the build is what it was, and a shared plan carries the same weights as a plan built alone.
TEST(SharedRegridPlanTest, ASharedPlanEqualsAPlanBuiltAlone) {
    const Inventory first("alone_first"), second("alone_second");
    ASSERT_TRUE(first.dataset && second.dataset);
    const Block block;
    cece::io::SharedRegridPlans shared;
    cece::io::RegridPlan first_plan, shared_plan, alone;
    ASSERT_TRUE(build(first, block, "consd", first_plan, &shared));
    ASSERT_TRUE(cece::io::publish_shared_regrid_plan(shared, shared.last_key, first_plan));
    ASSERT_TRUE(build(second, block, "consd", shared_plan, &shared));
    ASSERT_TRUE(build(second, block, "consd", alone, nullptr));
    ASSERT_EQ(alone.matrix.nnz(), shared_plan.matrix.nnz());
    EXPECT_EQ(alone.src_j0, shared_plan.src_j0);
    EXPECT_EQ(alone.src_rows, shared_plan.src_rows);
    EXPECT_EQ(apply(alone), apply(shared_plan));
}
