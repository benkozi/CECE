// SPDX-License-Identifier: Apache-2.0
//
// A regrid plan whose weights are relative to the source window they use
// (ufs-community/CECE#202). The weights of a host block reference a small
// rectangle of the source grid, but the matrix was numbered over the whole
// grid: every rank then held a record buffer of the whole grid for each read
// and, in every plan, two arrays with one entry per source cell.
// make_plan_window_relative renumbers the columns over the window, so the
// record a plan applies to and its per-source-cell arrays have the window's
// size. These tests hold the contract: the window, the renumbering, that the
// mapped field is the same number for number, how a read is cut to the window
// and how its values reach the plan's record.

#include <amio/amio.h>
#include <gtest/gtest.h>
#include <mpi.h>
#include <netcdf.h>
#include <unistd.h>

#include <Kokkos_Core.hpp>
#include <array>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "cece/cece_grid_geometry.hpp"
#include "cece/cece_regridder_utils.hpp"

extern "C" void amio_set_parent_communicator(MPI_Fint comm);

namespace {

using cece::io::RegridPlan;

// ---------------------------------------------------------------------------
// Plans assembled by hand: every number is known without AXIS.
// ---------------------------------------------------------------------------

constexpr int kHandNx = 8;  // source columns
constexpr int kHandNy = 6;  // source rows
constexpr int kHandCells = kHandNx * kHandNy;

struct Entry {
    int dst;
    int j;
    int i;
    double weight;
};

/// A plan over the whole 8 x 6 source grid with two destination cells in one row.
/// frac_a(c) = c + 0.5 and area_a(c) = 2 c, so a cut of them is recognisable.
RegridPlan hand_plan(const std::vector<Entry>& entries) {
    const std::size_t nnz = entries.size();
    Kokkos::View<double*, Kokkos::HostSpace> values("hand_values", nnz);
    Kokkos::View<axis::index_t*, Kokkos::HostSpace> rows("hand_rows", nnz), cols("hand_cols", nnz);
    for (std::size_t k = 0; k < nnz; ++k) {
        values(k) = entries[k].weight;
        rows(k) = static_cast<axis::index_t>(entries[k].dst);
        cols(k) = static_cast<axis::index_t>(entries[k].j * kHandNx + entries[k].i);
    }
    Kokkos::View<double*, Kokkos::HostSpace> frac_a("hand_frac_a", kHandCells), area_a("hand_area_a", kHandCells), frac_b("hand_frac_b", 2),
        area_b("hand_area_b", 2);
    for (int c = 0; c < kHandCells; ++c) {
        frac_a(c) = c + 0.5;
        area_a(c) = 2.0 * c;
    }
    frac_b(0) = 0.75;
    frac_b(1) = 1.0;
    area_b(0) = 3.0;
    area_b(1) = 4.0;

    RegridPlan plan;
    plan.matrix = axis::solver::InterpolationMatrix<Kokkos::HostSpace>(values, rows, cols, frac_a, frac_b, area_a, area_b, kHandCells, 2);
    plan.matrix.to_csr();
    plan.j0 = 0;
    plan.j1 = 1;
    plan.file_nx = kHandNx;
    plan.file_ny = kHandNy;
    plan.built = true;
    return plan;
}

/// Weights that use source rows 2..3 and columns 3..5.
const std::vector<Entry> kBlockEntries{{0, 2, 3, 0.25}, {0, 2, 4, 0.25}, {0, 3, 3, 0.5}, {1, 2, 5, 0.1}, {1, 3, 4, 0.2}, {1, 3, 5, 0.7}};

std::vector<double> whole_field(int levels = 1) {
    std::vector<double> field(static_cast<std::size_t>(levels) * kHandCells);
    for (std::size_t k = 0; k < field.size(); ++k) field[k] = 1.0 + 1.5 * static_cast<double>(k) + 0.001 * static_cast<double>((k * 7) % 13);
    return field;
}

std::array<double, 2> by_hand(const std::vector<Entry>& entries, const std::vector<double>& field) {
    std::array<double, 2> mapped{0.0, 0.0};
    for (const auto& e : entries) mapped[static_cast<std::size_t>(e.dst)] += e.weight * field[static_cast<std::size_t>(e.j * kHandNx + e.i)];
    return mapped;
}

/// Rows [j0, j0 + rows) x columns [i0, i0 + cols) of every level of a whole-grid field.
std::vector<double> cut(const std::vector<double>& field, int levels, int j0, int rows, int i0, int cols, int nx = kHandNx, int ny = kHandNy) {
    std::vector<double> part;
    for (int level = 0; level < levels; ++level)
        for (int j = j0; j < j0 + rows; ++j)
            for (int i = i0; i < i0 + cols; ++i) part.push_back(field[(static_cast<std::size_t>(level) * ny + j) * nx + i]);
    return part;
}

// ---------------------------------------------------------------------------
// A plan built by build_regrid_plan from a file, and records read through AMIO.
// ---------------------------------------------------------------------------

constexpr int kSourceNx = 72;  // 5 degree cells
constexpr int kSourceNy = 36;
constexpr int kBlockNx = 6;  // a 3 degree host block, corners 10..28 E, 20..32 N
constexpr int kBlockNy = 4;

/// A global rectilinear inventory with 1-D `lon`/`lat` centers and `emis(time, lat, lon)`,
/// two records of floats: value = 10000 * record + cell index.
std::filesystem::path write_inventory() {
    const auto path = std::filesystem::temp_directory_path() / ("cece_window_plan_" + std::to_string(getpid()) + ".nc");
    int file_id = -1;
    bool ok = nc_create(path.c_str(), NC_CLOBBER | NC_NETCDF4, &file_id) == NC_NOERR;
    int time_dim = -1, lon_dim = -1, lat_dim = -1, lon_var = -1, lat_var = -1, emis_var = -1;
    if (ok)
        ok = nc_def_dim(file_id, "time", NC_UNLIMITED, &time_dim) == NC_NOERR && nc_def_dim(file_id, "lat", kSourceNy, &lat_dim) == NC_NOERR &&
             nc_def_dim(file_id, "lon", kSourceNx, &lon_dim) == NC_NOERR;
    if (ok) {
        const int emis_dims[3] = {time_dim, lat_dim, lon_dim};
        ok = nc_def_var(file_id, "lon", NC_DOUBLE, 1, &lon_dim, &lon_var) == NC_NOERR &&
             nc_def_var(file_id, "lat", NC_DOUBLE, 1, &lat_dim, &lat_var) == NC_NOERR &&
             nc_def_var(file_id, "emis", NC_FLOAT, 3, emis_dims, &emis_var) == NC_NOERR &&
             nc_put_att_text(file_id, lon_var, "units", sizeof("degrees_east") - 1, "degrees_east") == NC_NOERR &&
             nc_put_att_text(file_id, lat_var, "units", sizeof("degrees_north") - 1, "degrees_north") == NC_NOERR && nc_enddef(file_id) == NC_NOERR;
    }
    if (ok) {
        std::vector<double> lon(kSourceNx), lat(kSourceNy);
        for (int i = 0; i < kSourceNx; ++i) lon[i] = (i + 0.5) * (360.0 / kSourceNx);
        for (int j = 0; j < kSourceNy; ++j) lat[j] = -90.0 + (j + 0.5) * (180.0 / kSourceNy);
        std::vector<float> emis(2 * static_cast<std::size_t>(kSourceNx) * kSourceNy);
        const std::size_t cells = static_cast<std::size_t>(kSourceNx) * kSourceNy;
        for (std::size_t k = 0; k < emis.size(); ++k) emis[k] = static_cast<float>(10000 * (k / cells) + (k % cells));
        const std::size_t start[3] = {0, 0, 0};
        const std::size_t count[3] = {2, static_cast<std::size_t>(kSourceNy), static_cast<std::size_t>(kSourceNx)};
        ok = nc_put_var_double(file_id, lon_var, lon.data()) == NC_NOERR && nc_put_var_double(file_id, lat_var, lat.data()) == NC_NOERR &&
             nc_put_vara_float(file_id, emis_var, start, count, emis.data()) == NC_NOERR;
    }
    if (file_id >= 0 && nc_close(file_id) != NC_NOERR) ok = false;
    if (!ok) {
        std::filesystem::remove(path);
        return {};
    }
    return path;
}

/// The inventory open through AMIO, as the driver opens a stream's file.
struct Inventory {
    std::filesystem::path path;
    amio_core_handle core{nullptr};
    amio_dataset_handle dataset{nullptr};

    Inventory() : path(write_inventory()) {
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
    Block() {
        for (int i = 0; i < kBlockNx; ++i) lon.push_back(11.5 + 3.0 * i);
        for (int j = 0; j < kBlockNy; ++j) lat.push_back(21.5 + 3.0 * j);
        for (int j = 0; j <= kBlockNy; ++j) {
            for (int i = 0; i <= kBlockNx; ++i) {
                corner_lon.push_back(10.0 + 3.0 * i);
                corner_lat.push_back(20.0 + 3.0 * j);
            }
        }
    }
};

/// build_regrid_plan as the driver calls it for a host block.
bool build(const Inventory& inventory, const Block& block, const std::string& method, RegridPlan& plan) {
    cece::io::GeometrySettings source;
    source.reconstruction = cece::io::ReconstructionModel::RectilinearMidpoint;
    return cece::io::build_regrid_plan(inventory.dataset, kBlockNx, kBlockNy, block.lon, block.lat, method, 0, kBlockNy, "", "", plan, source, {},
                                       &block.corner_lon, &block.corner_lat, nullptr);
}

/// Record `record` of `emis` as doubles: the whole record for a null `bbox`, else that part of it.
bool read_record(const Inventory& inventory, int record, const amio_bbox_t* bbox, std::vector<double>& values) {
    amio_view_handle view = nullptr;
    if (amio_read(inventory.dataset, "emis", record, bbox, &view) != AMIO_OK) return false;
    const void* data = nullptr;
    std::size_t bytes = 0;
    bool ok = amio_view_data(view, &data, &bytes) == AMIO_OK && bytes % sizeof(float) == 0;
    if (ok) {
        std::vector<float> raw(bytes / sizeof(float));
        std::memcpy(raw.data(), data, bytes);
        values.assign(raw.begin(), raw.end());
    }
    amio_release_view(view);
    return ok;
}

}  // namespace

// The core of the change: the same weights over the cells of the window alone.
TEST(WindowRelativePlanTest, HandBuiltWeightsBecomeRelativeToTheWindowTheyUse) {
    RegridPlan plan = hand_plan(kBlockEntries);
    const std::vector<double> field = whole_field();
    const auto expected = by_hand(kBlockEntries, field);

    // As assembled: numbered over the whole grid, applied to a record of the whole grid.
    EXPECT_FALSE(plan.window_relative);
    EXPECT_EQ(plan.record_cells(), static_cast<std::size_t>(kHandCells));

    ASSERT_TRUE(cece::io::make_plan_window_relative(plan));
    EXPECT_TRUE(plan.window_relative);
    EXPECT_EQ(plan.src_j0, 2);
    EXPECT_EQ(plan.src_rows, 2);
    EXPECT_EQ(plan.src_i0, 3);
    EXPECT_EQ(plan.src_cols, 3);
    EXPECT_EQ(plan.record_j0(), 2);
    EXPECT_EQ(plan.record_rows(), 2);
    EXPECT_EQ(plan.record_i0(), 3);
    EXPECT_EQ(plan.record_cols(), 3);
    EXPECT_EQ(plan.record_cells(), 6u);
    // The source grid the window is a part of is unchanged.
    EXPECT_EQ(plan.file_nx, kHandNx);
    EXPECT_EQ(plan.file_ny, kHandNy);

    // The matrix is over the window's six cells; nothing in it has the whole grid's size.
    ASSERT_TRUE(plan.matrix.is_csr());
    EXPECT_EQ(plan.matrix.n_src(), 6u);
    EXPECT_EQ(plan.matrix.n_dst(), 2u);
    ASSERT_EQ(plan.matrix.nnz(), kBlockEntries.size());
    for (std::size_t k = 0; k < plan.matrix.nnz(); ++k) {
        EXPECT_LT(plan.matrix.col_idx()(k), 6);
        EXPECT_LT(plan.matrix.factor_col()(k), 6);
    }
    ASSERT_EQ(plan.matrix.frac_a().extent(0), 6u);
    ASSERT_EQ(plan.matrix.area_a().extent(0), 6u);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 3; ++i) {
            const int whole = (2 + j) * kHandNx + (3 + i);
            EXPECT_EQ(plan.matrix.frac_a()(j * 3 + i), whole + 0.5) << j << "," << i;
            EXPECT_EQ(plan.matrix.area_a()(j * 3 + i), 2.0 * whole) << j << "," << i;
        }
    }
    // What belongs to the destination is as it was.
    ASSERT_EQ(plan.matrix.frac_b().extent(0), 2u);
    EXPECT_EQ(plan.matrix.frac_b()(0), 0.75);
    EXPECT_EQ(plan.matrix.area_b()(1), 4.0);

    // A record of the window maps to the same numbers as the whole record did.
    const std::vector<double> window = cut(field, 1, 2, 2, 3, 3);
    std::vector<double> mapped;
    ASSERT_TRUE(cece::io::apply_regrid_plan_to_record(plan, window.data(), window.size(), 2, mapped));
    ASSERT_EQ(mapped.size(), 2u);
    EXPECT_DOUBLE_EQ(mapped[0], expected[0]);
    EXPECT_DOUBLE_EQ(mapped[1], expected[1]);

    // apply_regrid_plan still takes the whole grid's record, as doubles or floats.
    std::vector<double> from_whole;
    ASSERT_TRUE(cece::io::apply_regrid_plan(plan, 0, false, field.data(), kHandNx, kHandNy, 2, from_whole));
    ASSERT_EQ(from_whole.size(), 2u);
    EXPECT_EQ(from_whole[0], mapped[0]);
    EXPECT_EQ(from_whole[1], mapped[1]);

    std::vector<float> two_records(2 * static_cast<std::size_t>(kHandCells));
    for (std::size_t k = 0; k < two_records.size(); ++k) two_records[k] = static_cast<float>(3 * k + 1);
    std::vector<double> second_record(two_records.begin() + kHandCells, two_records.end());
    const auto expected_float = by_hand(kBlockEntries, second_record);
    std::vector<double> from_float;
    ASSERT_TRUE(cece::io::apply_regrid_plan(plan, kHandCells, true, two_records.data(), kHandNx, kHandNy, 2, from_float));
    ASSERT_EQ(from_float.size(), 2u);
    EXPECT_DOUBLE_EQ(from_float[0], expected_float[0]);
    EXPECT_DOUBLE_EQ(from_float[1], expected_float[1]);

    // A record of another size is refused, not read past its end.
    EXPECT_FALSE(cece::io::apply_regrid_plan_to_record(plan, field.data(), field.size(), 2, mapped));
}

TEST(WindowRelativePlanTest, AWindowOfWholeRowsKeepsEveryColumn) {
    // Rows 1..2, and columns 0 and 7: the smallest interval of columns is the whole width.
    const std::vector<Entry> entries{{0, 1, 0, 0.5}, {0, 2, 7, 0.5}, {1, 1, 4, 1.0}};
    RegridPlan plan = hand_plan(entries);
    const std::vector<double> field = whole_field();
    const auto expected = by_hand(entries, field);

    ASSERT_TRUE(cece::io::make_plan_window_relative(plan));
    EXPECT_EQ(plan.src_j0, 1);
    EXPECT_EQ(plan.src_rows, 2);
    EXPECT_EQ(plan.src_i0, 0);
    EXPECT_EQ(plan.src_cols, kHandNx);
    EXPECT_EQ(plan.matrix.n_src(), 16u);

    const std::vector<double> window = cut(field, 1, 1, 2, 0, kHandNx);
    std::vector<double> mapped;
    ASSERT_TRUE(cece::io::apply_regrid_plan_to_record(plan, window.data(), window.size(), 2, mapped));
    ASSERT_EQ(mapped.size(), 2u);
    EXPECT_DOUBLE_EQ(mapped[0], expected[0]);
    EXPECT_DOUBLE_EQ(mapped[1], expected[1]);
}

TEST(WindowRelativePlanTest, APlanThatUsesTheWholeGridOrHasNoWeightsIsLeftAlone) {
    // The first and the last source cell: the window is the grid.
    const std::vector<Entry> entries{{0, 0, 0, 1.0}, {1, kHandNy - 1, kHandNx - 1, 1.0}};
    RegridPlan plan = hand_plan(entries);
    EXPECT_FALSE(cece::io::make_plan_window_relative(plan));
    EXPECT_FALSE(plan.window_relative);
    EXPECT_EQ(plan.matrix.n_src(), static_cast<std::size_t>(kHandCells));
    EXPECT_EQ(plan.record_cells(), static_cast<std::size_t>(kHandCells));
    // The window is recorded all the same: reads use it.
    EXPECT_EQ(plan.src_j0, 0);
    EXPECT_EQ(plan.src_rows, kHandNy);
    const std::vector<double> field = whole_field();
    const auto expected = by_hand(entries, field);
    std::vector<double> mapped;
    ASSERT_TRUE(cece::io::apply_regrid_plan_to_record(plan, field.data(), field.size(), 2, mapped));
    ASSERT_EQ(mapped.size(), 2u);
    EXPECT_DOUBLE_EQ(mapped[0], expected[0]);
    EXPECT_DOUBLE_EQ(mapped[1], expected[1]);

    RegridPlan empty = hand_plan({});
    EXPECT_FALSE(cece::io::make_plan_window_relative(empty));
    EXPECT_FALSE(empty.window_relative);

    RegridPlan unbuilt = hand_plan(kBlockEntries);
    unbuilt.built = false;
    EXPECT_FALSE(cece::io::make_plan_window_relative(unbuilt));
    EXPECT_FALSE(unbuilt.window_relative);
    EXPECT_EQ(unbuilt.matrix.n_src(), static_cast<std::size_t>(kHandCells));
}

TEST(WindowRelativePlanTest, AnIdentityPlanIsRelativeToItsBandsRows) {
    RegridPlan plan;
    plan.identity = true;
    plan.built = true;
    plan.j0 = 2;
    plan.j1 = 4;
    plan.file_nx = kHandNx;
    plan.file_ny = kHandNy;

    ASSERT_TRUE(cece::io::make_plan_window_relative(plan));
    EXPECT_TRUE(plan.window_relative);
    EXPECT_EQ(plan.src_j0, 2);
    EXPECT_EQ(plan.src_rows, 2);
    EXPECT_EQ(plan.src_i0, 0);
    EXPECT_EQ(plan.src_cols, kHandNx);
    EXPECT_EQ(plan.record_cells(), static_cast<std::size_t>(2 * kHandNx));

    const std::vector<double> field = whole_field();
    const std::vector<double> band = cut(field, 1, 2, 2, 0, kHandNx);
    std::vector<double> mapped;
    ASSERT_TRUE(cece::io::apply_regrid_plan_to_record(plan, band.data(), band.size(), kHandNx, mapped));
    EXPECT_EQ(mapped, band);
    std::vector<double> from_whole;
    ASSERT_TRUE(cece::io::apply_regrid_plan(plan, 0, false, field.data(), kHandNx, kHandNy, kHandNx, from_whole));
    EXPECT_EQ(from_whole, band);
}

TEST(WindowRelativePlanTest, AReadIsCutToThePlansWindow) {
    RegridPlan plan = hand_plan(kBlockEntries);
    ASSERT_TRUE(cece::io::make_plan_window_relative(plan));

    // emis(lev, lat, lon): every level, the window's rows and columns.
    amio_shape_t shape{};
    shape.rank = 3;
    shape.extents[0] = 4;
    shape.extents[1] = kHandNy;
    shape.extents[2] = kHandNx;
    amio_bbox_t bbox{};
    ASSERT_TRUE(cece::io::plan_read_window(plan, shape, bbox));
    EXPECT_EQ(bbox.rank, 3);
    EXPECT_EQ(bbox.offsets[0], 0);
    EXPECT_EQ(bbox.extents[0], 4);
    EXPECT_EQ(bbox.offsets[1], 2);
    EXPECT_EQ(bbox.extents[1], 2);
    EXPECT_EQ(bbox.offsets[2], 3);
    EXPECT_EQ(bbox.extents[2], 3);
    for (int d = 0; d < 3; ++d) EXPECT_EQ(bbox.strides[d], 1);
    for (int d = 3; d < AMIO_MAX_RANK; ++d) {
        EXPECT_EQ(bbox.offsets[d], 0);
        EXPECT_EQ(bbox.extents[d], 0);
    }

    // A variable on another grid is read whole.
    shape.extents[1] = kHandNy + 1;
    amio_bbox_t untouched{};
    untouched.rank = 7;
    EXPECT_FALSE(cece::io::plan_read_window(plan, shape, untouched));
    EXPECT_EQ(untouched.rank, 7);
    shape.extents[1] = kHandNy;
    shape.rank = 1;
    EXPECT_FALSE(cece::io::plan_read_window(plan, shape, untouched));

    // A plan numbered over the whole grid with a row window (the state before this change, and a
    // second-order plan now): its rows, every column.
    RegridPlan rows_only = hand_plan(kBlockEntries);
    rows_only.src_j0 = 2;
    rows_only.src_rows = 2;
    shape.rank = 2;
    shape.extents[0] = kHandNy;
    shape.extents[1] = kHandNx;
    amio_bbox_t rows_bbox{};
    ASSERT_TRUE(cece::io::plan_read_window(rows_only, shape, rows_bbox));
    EXPECT_EQ(rows_bbox.rank, 2);
    EXPECT_EQ(rows_bbox.offsets[0], 2);
    EXPECT_EQ(rows_bbox.extents[0], 2);
    EXPECT_EQ(rows_bbox.offsets[1], 0);
    EXPECT_EQ(rows_bbox.extents[1], kHandNx);

    // No window at all: the whole record.
    RegridPlan no_window = hand_plan(kBlockEntries);
    EXPECT_FALSE(cece::io::plan_read_window(no_window, shape, untouched));
}

TEST(WindowRelativePlanTest, ValuesReadReachThePlansRecord) {
    RegridPlan plan = hand_plan(kBlockEntries);
    ASSERT_TRUE(cece::io::make_plan_window_relative(plan));
    constexpr int kLevels = 2;
    const std::vector<double> field = whole_field(kLevels);
    const std::vector<double> expected = cut(field, kLevels, 2, 2, 3, 3);
    ASSERT_EQ(expected.size(), 12u);

    // Read with the plan's window: the values are the record. They are moved, not copied.
    {
        std::vector<double> values = expected;
        const double* storage = values.data();
        std::vector<double> record;
        ASSERT_TRUE(cece::io::fill_plan_record(plan, kLevels, 2, 2, 3, 3, std::move(values), record));
        EXPECT_EQ(record, expected);
        EXPECT_EQ(record.data(), storage);
    }
    // Read whole (a backend without windowed reads): the window is cut out.
    {
        std::vector<double> record;
        ASSERT_TRUE(cece::io::fill_plan_record(plan, kLevels, 0, kHandNy, 0, kHandNx, std::vector<double>(field), record));
        EXPECT_EQ(record, expected);
    }
    // Read as whole rows of a larger window.
    {
        std::vector<double> record;
        ASSERT_TRUE(cece::io::fill_plan_record(plan, kLevels, 1, 4, 0, kHandNx, cut(field, kLevels, 1, 4, 0, kHandNx), record));
        EXPECT_EQ(record, expected);
    }
    // Values that do not cover the window, or whose count is not the block's, are refused.
    {
        std::vector<double> record;
        EXPECT_FALSE(cece::io::fill_plan_record(plan, kLevels, 3, 1, 3, 3, cut(field, kLevels, 3, 1, 3, 3), record));
        EXPECT_FALSE(cece::io::fill_plan_record(plan, kLevels, 2, 2, 4, 2, cut(field, kLevels, 2, 2, 4, 2), record));
        EXPECT_FALSE(cece::io::fill_plan_record(plan, kLevels, 2, 2, 3, 3, std::vector<double>(11, 0.0), record));
        EXPECT_FALSE(cece::io::fill_plan_record(plan, 0, 2, 2, 3, 3, std::vector<double>(), record));
    }

    // A plan numbered over the whole grid: the rows read go to their places in a record of the
    // whole grid, and the cells that were not read are zero.
    {
        RegridPlan whole = hand_plan(kBlockEntries);
        whole.src_j0 = 2;
        whole.src_rows = 2;
        std::vector<double> record;
        ASSERT_TRUE(cece::io::fill_plan_record(whole, kLevels, 2, 2, 0, kHandNx, cut(field, kLevels, 2, 2, 0, kHandNx), record));
        ASSERT_EQ(record.size(), field.size());
        for (int level = 0; level < kLevels; ++level) {
            for (int j = 0; j < kHandNy; ++j) {
                for (int i = 0; i < kHandNx; ++i) {
                    const std::size_t k = (static_cast<std::size_t>(level) * kHandNy + j) * kHandNx + i;
                    EXPECT_EQ(record[k], (j == 2 || j == 3) ? field[k] : 0.0) << level << "," << j << "," << i;
                }
            }
        }
    }
}

// build_regrid_plan returns the plan already relative to the window of the block.
TEST(WindowRelativePlanTest, APlanBuiltForABlockIsRelativeToTheBlocksWindow) {
    const Inventory inventory;
    ASSERT_TRUE(inventory.dataset) << "could not write or open the inventory file";
    const Block block;

    for (const std::string method : {"consd", "nn"}) {
        SCOPED_TRACE(method);
        RegridPlan plan;
        ASSERT_TRUE(build(inventory, block, method, plan));
        ASSERT_TRUE(plan.built);
        EXPECT_TRUE(plan.window_relative);
        // The block spans 20..32 N and 10..28 E on 5 degree cells: rows 22..24 and columns 2..5,
        // and no more than a cell of margin around them.
        EXPECT_GE(plan.src_j0, 21);
        EXPECT_LE(plan.src_j0 + plan.src_rows, 26);
        EXPECT_GE(plan.src_i0, 1);
        EXPECT_LE(plan.src_i0 + plan.src_cols, 7);
        EXPECT_GT(plan.src_rows, 0);
        EXPECT_GT(plan.src_cols, 0);
        const std::size_t window_cells = static_cast<std::size_t>(plan.src_rows) * plan.src_cols;
        EXPECT_EQ(plan.record_cells(), window_cells);
        EXPECT_EQ(plan.matrix.n_src(), window_cells);
        EXPECT_EQ(plan.matrix.frac_a().extent(0), window_cells);
        EXPECT_EQ(plan.matrix.area_a().extent(0), window_cells);
        EXPECT_EQ(plan.file_nx, kSourceNx);
        EXPECT_EQ(plan.file_ny, kSourceNy);

        // The record the driver reads: the window of record 1, through AMIO.
        amio_shape_t shape{};
        shape.rank = 2;
        shape.extents[0] = kSourceNy;
        shape.extents[1] = kSourceNx;
        amio_bbox_t bbox{};
        ASSERT_TRUE(cece::io::plan_read_window(plan, shape, bbox));
        std::vector<double> window_values;
        ASSERT_TRUE(read_record(inventory, 1, &bbox, window_values));
        ASSERT_EQ(window_values.size(), window_cells);
        // It is the file's: value = 10000 * record + cell index.
        for (int j = 0; j < plan.src_rows; ++j)
            for (int i = 0; i < plan.src_cols; ++i)
                ASSERT_EQ(window_values[static_cast<std::size_t>(j) * plan.src_cols + i],
                          10000.0 + (plan.src_j0 + j) * kSourceNx + (plan.src_i0 + i));
        std::vector<double> record;
        ASSERT_TRUE(cece::io::fill_plan_record(plan, 1, plan.src_j0, plan.src_rows, plan.src_i0, plan.src_cols, std::move(window_values), record));
        std::vector<double> from_window;
        ASSERT_TRUE(cece::io::apply_regrid_plan_to_record(plan, record.data(), record.size(), kBlockNx, from_window));

        // The same field as from the whole record, number for number.
        std::vector<double> whole_values;
        ASSERT_TRUE(read_record(inventory, 1, nullptr, whole_values));
        ASSERT_EQ(whole_values.size(), static_cast<std::size_t>(kSourceNx) * kSourceNy);
        std::vector<double> from_whole;
        ASSERT_TRUE(cece::io::apply_regrid_plan(plan, 0, false, whole_values.data(), kSourceNx, kSourceNy, kBlockNx, from_whole));
        ASSERT_EQ(from_window.size(), static_cast<std::size_t>(kBlockNx) * kBlockNy);
        EXPECT_EQ(from_window, from_whole);

        // And a sensible one: every block cell lies between the smallest and largest value of the window.
        const double lowest = 10000.0 + plan.src_j0 * kSourceNx + plan.src_i0;
        const double highest = 10000.0 + (plan.src_j0 + plan.src_rows - 1) * kSourceNx + (plan.src_i0 + plan.src_cols - 1);
        for (const double value : from_window) {
            EXPECT_GE(value, lowest);
            EXPECT_LE(value, highest);
        }
    }
}

// A second-order conservative plan reconstructs the field from neighbouring source cells, which
// its reconstruction indexes over the whole grid. It keeps the whole grid's numbering and a row
// window for its reads, as before. (build_regrid_plan refuses second order for a rectilinear
// inventory, so the plan is assembled by hand.)
TEST(WindowRelativePlanTest, APlanWithALinearReconstructionKeepsARecordOfTheWholeGrid) {
    const std::size_t nnz = kBlockEntries.size();
    Kokkos::View<double*, Kokkos::HostSpace> values("linear_values", nnz), frac_a("linear_frac_a", kHandCells), area_a("linear_area_a", kHandCells),
        frac_b("linear_frac_b", 2), area_b("linear_area_b", 2);
    Kokkos::View<axis::index_t*, Kokkos::HostSpace> rows("linear_rows", nnz), cols("linear_cols", nnz);
    for (std::size_t k = 0; k < nnz; ++k) {
        values(k) = kBlockEntries[k].weight;
        rows(k) = static_cast<axis::index_t>(kBlockEntries[k].dst);
        cols(k) = static_cast<axis::index_t>(kBlockEntries[k].j * kHandNx + kBlockEntries[k].i);
    }
    RegridPlan plan;
    plan.matrix = axis::solver::InterpolationMatrix<Kokkos::HostSpace>(values, rows, cols, frac_a, frac_b, area_a, area_b, kHandCells, 2);
    axis::solver::LinearReconstruction<Kokkos::HostSpace> reconstruction;
    reconstruction.enabled = true;
    reconstruction.moments = Kokkos::View<double* [2], Kokkos::HostSpace>("linear_moments", nnz);
    plan.matrix.set_linear_reconstruction(std::move(reconstruction));
    plan.matrix.to_csr();
    plan.j0 = 0;
    plan.j1 = 1;
    plan.file_nx = kHandNx;
    plan.file_ny = kHandNy;
    plan.built = true;
    ASSERT_TRUE(plan.matrix.has_linear_reconstruction());

    EXPECT_FALSE(cece::io::make_plan_window_relative(plan));
    EXPECT_FALSE(plan.window_relative);
    EXPECT_EQ(plan.matrix.n_src(), static_cast<std::size_t>(kHandCells));
    EXPECT_EQ(plan.record_cells(), static_cast<std::size_t>(kHandCells));
    // Its reads are still cut to the rows the weights use, every column.
    EXPECT_EQ(plan.src_j0, 2);
    EXPECT_EQ(plan.src_rows, 2);
    EXPECT_EQ(plan.src_cols, 0);
    amio_shape_t shape{};
    shape.rank = 2;
    shape.extents[0] = kHandNy;
    shape.extents[1] = kHandNx;
    amio_bbox_t bbox{};
    ASSERT_TRUE(cece::io::plan_read_window(plan, shape, bbox));
    EXPECT_EQ(bbox.offsets[0], 2);
    EXPECT_EQ(bbox.extents[0], 2);
    EXPECT_EQ(bbox.offsets[1], 0);
    EXPECT_EQ(bbox.extents[1], kHandNx);
}
